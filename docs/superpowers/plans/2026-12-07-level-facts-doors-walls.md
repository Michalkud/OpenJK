# Level facts, doors and walls: implementation plan (plan 1 of 4)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The bots know every door's state and whether they can open it, never plan through a door they cannot open,
name the door or wall that stops them instead of pushing for 9 seconds, and each level gets a facts sheet built from
its map file and scripts.

**Architecture:** The door decision is a pure function in the co-op library (`code/coop/`, unit-tested like
`coop_owner`). The bot body (`g_coop_bot.cpp`) scans the level's doors, closes waypoint links a door it cannot open
blocks, slides along walls, and reports doors and blocks in its state file. A Python module (`tools/bot/facts.py`)
merges the entity lump, the decoded level scripts and a live dump into `bot-state/facts/<map>.json` for the planner
(plan 3).

**Tech Stack:** C++ (JK2 SP game module, CMake/Ninja), Python 3.11 stdlib (`unittest`), the existing supervisor.

**Spec:** `docs/superpowers/specs/2026-12-07-level-facts-design.md` (approved 2026-12-07). Sections implemented here:
"Sources of facts", "What the facts hold", "In the bot body". Movement is plan 2; route planner, learning and the
dashboard view are plan 3; weapon, fire-mode and Force choice is plan 4.

## Global Constraints

- Work in a new worktree: `git -C ~/jedi-coop/wt/bot worktree add ../level-facts -b level-facts bot`. Never build or install into `wt/bot` or `~/jedi-coop/bot-app`: the unattended autopilot runs from `bot-app`.
- Build: `cmake --build build && cmake --install build`, then **always** `codesign --force --deep -s - install/JediOutcast/openjo_sp.arm64.app`. Configure as in `tools/bot/README.md`, with `-DBuildCoopTests=ON`.
- Game runs only through `tools/bot/supervisor.py`, each with its own `--port` (29400-29490 belong to this plan), its own `BOT_STATE_DIR` in the scratchpad, and `--app <worktree>/install/JediOutcast/openjo_sp.arm64.app`. Never start the game binary directly, never open a window, never kill by process name.
- Tests: write each task's tests, but **do not run test suites while implementing** (project rule). Builds, `py_compile` and bot reproduction runs are allowed. All tests (`ctest` co-op suite and `python3 -m unittest discover tools/bot/tests`) run once at the end (Task 7).
- `tools/bot/` is not in git and is live: the autopilot starts `supervisor.py` for every level. Every edit to a live `.py` file is written to `<file>.new`, checked with `python3 -m py_compile`, then moved into place. Old behaviour stays the default when the new fields are absent (old builds).
- No image understanding; facts come from map data, scripts and game state (spec, Non-goals).
- Every shortcut stays logged; the planner/bot never works around a co-op bug: host/guest disagreement is a bug record.
- Commits: `bot: <what is true now>` + short body + `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. No push. Merge into `bot` only after a Fable review.
- Plain words in logs and events (the user reads the dashboard): "blocked by door 315 (locked: a security panel opens it)", not flag numbers alone.

## Review Focus

1. **Door halves (team).** A two-part door is one door: its state and verdict come from the team master, and either half blocking a link counts. Test in Task 1 (`door_team_slave_uses_master`) and checked live in Task 3.
2. **Doors that open while the bot waits.** A link closed by a door must reopen as soon as the door opens or unlocks (script, partner, panel) without a level restart: the door table is re-read every plan, not cached as a verdict. Task 3 run checks a script-opened door.
3. **Moving doors and lifts.** A door mid-move is neither "open" nor a wall; the bot waits instead of re-planning in a loop. Task 1 test `door_moving_is_wait`.
4. **Guest side.** On the guest, host doors are replicas: the verdict must use the replicated spawnflags/svFlags/moverState and never act on a replica (no `use` of a replica). Task 3 runs host and guest both.
5. **No route at all.** When every route is closed by doors, the bot must not freeze silently: it plans with doors ignored, walks to the first blocking door and reports it. Task 3 test run on kejim_base's locked keydoor1.

---

### Task 1: The door rule (pure, unit-tested)

**Files:**
- Create: `code/coop/coop_door.h`, `code/coop/coop_door.cpp`
- Create: `tests/coop/test_door.cpp`
- Modify: `tests/coop/CMakeLists.txt` (add `test_door.cpp` and `${CoopDir}/coop_door.cpp`), the game module's CMake source list (add `code/coop/coop_door.cpp` where `coop_owner.cpp` is listed for the JK2 SP game)

**Interfaces:**
- Produces:
```cpp
// mover flags (g_mover.cpp): FORCE_ACTIVATE 2, LOCKED 16, GOODIE 32, PLAYER_USE 64; SVF_INACTIVE 0x2
typedef enum { COOP_DOOR_OPEN, COOP_DOOR_MOVING, COOP_DOOR_APPROACH, COOP_DOOR_USE, COOP_DOOR_SHOOT, COOP_DOOR_FORCE,
               COOP_DOOR_NEED_KEY, COOP_DOOR_LOCKED, COOP_DOOR_INACTIVE, COOP_DOOR_FIRED_ONLY } coopDoorVerdict_t;
typedef struct {
    int spawnflags, svFlags;
    int moverState;          // 0 POS1 (closed), 1 POS2 (open), 2 1TO2, 3 2TO1 (g_mover.cpp moverState_t order)
    int startOpen;           // MOVER_START_ON style doors: POS1 is open
    int hasTouchTrigger;     // a trigger_door owned by the team master exists
    int health;              // > 0: shootable
    int hasGoodieKey;        // this player carries INV_GOODIE_KEY
    int canForcePush;        // this player has Force push or pull
} coopDoorInput_t;
coopDoorVerdict_t CoopDoor_Verdict( const coopDoorInput_t *in );
int CoopDoor_Passable( coopDoorVerdict_t v );   // 1: the bot can get through now (open, moving, or opens by its own action)
const char *CoopDoor_Words( coopDoorVerdict_t v ); // plain words, e.g. "locked: something else unlocks it"
```
Order of checks: open/moving first; then inactive, locked, goodie without key; then the ways it opens (touch trigger → APPROACH, PLAYER_USE → USE, health → SHOOT, FORCE_ACTIVATE → FORCE if `canForcePush`, else FIRED_ONLY). Passable: OPEN, MOVING, APPROACH, USE, SHOOT, FORCE.

- [ ] **Step 1: Write the tests in `tests/coop/test_door.cpp`** (style of `test_owner.cpp`, `COOP_TEST`/`CHECK_EQ`):
  `door_open_is_open` (moverState 1 → OPEN), `door_moving_is_wait` (2 and 3 → MOVING, passable),
  `door_touch_opens` (closed, hasTouchTrigger → APPROACH), `door_locked_blocks` (spawnflags 16 + trigger → LOCKED, not passable),
  `door_inactive_blocks` (svFlags 2 → INACTIVE), `door_goodie_needs_key` (32, no key → NEED_KEY; with key + trigger → APPROACH),
  `door_use_and_shoot` (64 → USE; health 50 → SHOOT), `door_force_needs_power` (2 without power → FIRED_ONLY, with → FORCE),
  `door_targetname_only_is_fired` (closed, no trigger, no flags, no health → FIRED_ONLY),
  `door_start_open_pos1_is_open` (startOpen 1, moverState 0 → OPEN), `door_words_never_null` (every verdict has words).
  The team rule (Review Focus 1) is the caller's: `door_team_slave_uses_master` belongs in Task 3's live check, not here.
- [ ] **Step 2: Implement `coop_door.cpp`** to the interface above.
- [ ] **Step 3: Build** (`cmake --build build`): CoopTests and the game module compile. Do not run the tests yet.
- [ ] **Step 4: Commit** `bot: the door rule says whether a player can get through a door now, and why not`.

### Task 2: Doors and walls in the bot body

**Files:**
- Modify: `codeJK2/game/g_coop_bot.cpp` (door table, link closing, wall slide, state file, dump)

**Interfaces:**
- Consumes: `CoopDoor_Verdict`, `CoopDoor_Passable`, `CoopDoor_Words` (Task 1).
- Produces (state file `bot-<side>.json`, read by Task 4 and plan 3):
  - `"doors":[[num, verdict, moverState, locked], ...]` for every door team master (`func_door`), verdict as the enum number; `"doorWords":["open","moving",...]` once per map (index = enum).
  - `"blockDoor":{"num":N,"verdict":V,"words":"...","targetname":"..."}` or `null`: the first door on the doors-ignored route when no route exists.
  - `"blockedBy"` keeps its shape and gains `"kind":"door"|"wall"|"client"|"other"`; a wall hit sets `"kind":"wall"` with `"num":1022` (ENTITYNUM_WORLD).
  - The `bot_dump` entity lines gain `"model":"*N"` (brush model) and `"moverState":N`.
- [ ] **Step 1: Door table.** `static void Bot_ScanDoors( void )` at level start and on every `Bot_PlanPath`: for each in-use `func_door` team master, its absmin/absmax over all team members, the touch trigger (`trigger_door` whose owner is the master, as `G_FindDoorTrigger` finds it), and the `coopDoorInput_t` for *this* player (key from `client->ps.inventory[INV_GOODIE_KEY]`, Force from `ps.forcePowersKnown` push/pull). Verdicts are recomputed each scan, never cached across scans (Review Focus 2).
- [ ] **Step 2: Doors on links.** `static int Bot_DoorOnLink( const vec3_t a, const vec3_t b )` returns the door index whose current box intersects the segment a→b swept by `playerMins/playerMaxs`, else -1. In `Bot_LinkCost` (when `bot_navCosts` is on), a link whose door is not passable is closed (return the same "closed" value `Bot_LinkClosed` uses). A MOVING door adds a small wait cost, not a closure (Review Focus 3).
- [ ] **Step 3: No route → name the door.** When `Bot_PlanPath` finds nothing, plan again with doors ignored; if that finds a route, set `bot.blockDoor` to its first non-passable door, walk to the last node before it, and emit one event `blocked by door N (<words>)` (not every frame). Clear it when a route exists again.
- [ ] **Step 4: Walls.** In `Bot_ProbeAhead`, a hit on the world (`tr.entityNum == ENTITYNUM_WORLD`, not startsolid) sets `blockedBy.kind = "wall"`; steer along the wall: move direction projected on the wall plane (`tr.plane.normal`) for 400 ms, choosing the side that keeps closer to the goal. The stuck event names "a wall at x y z" instead of "nothing seen". A door hit uses the door's verdict words in the stuck event.
- [ ] **Step 5: State file and dump** fields from the Interfaces block. Replicas on the guest: read their replicated fields; never `use` a replica (Review Focus 4).
- [ ] **Step 6: Build, install, codesign.** One reproduction run: `BOT_STATE_DIR=<scratch>/t2 python3 tools/bot/supervisor.py --map kejim_base --until-map kejim_base --roam --port 29400 --max-minutes 8 --app <worktree app>`. Expected in `host.log`/`guest.log`: `blocked by door <keydoor1's number> (locked: ...)` at the locked door, and stuck events that name a door or a wall.
- [ ] **Step 7: Commit** `bot: the bots never plan through a door they cannot open, name the door or wall that stops them, and slide along walls`.

### Task 3: Live check of doors on both sides

**Files:**
- Create: `tools/bot/routes/test-doors-kejim_base.json` (a short route)

**Interfaces:**
- Consumes: Task 2's state fields.
- [ ] **Step 1: Write the route:** both players teleport (devmap prelude, as `route-tools/gen.py --from` does) next to keydoor1; wait 5 s; record both sides' `blockDoor` and the door's entry in `doors`; then fire the security panel's target with a logged `fire` step (`{"do":"fire","target":"<panel target>"}`) and wait until the door's verdict becomes passable on **both** sides; then `goto` through it.
- [ ] **Step 2: Run it** (port 29410). Expected: before the fire, both sides report the same door with verdict LOCKED; after, the link reopens without a restart and both walk through (Review Focus 2, 4). Also check a two-part door on the way (Review Focus 1): both halves are reported as one door number (the master). A side that disagrees is a bug record, not a route change.
- [ ] **Step 3: Note the results** (run folder, the lines) in the task report. Nothing to commit (routes are not in git).

### Task 4: Supervisor reads doors and walls

**Files:**
- Modify: `tools/bot/supervisor.py` (via `.new` + `py_compile`)
- Create: `tools/bot/stuckstats.py`, `tools/bot/tests/test_stuckstats.py`

**Interfaces:**
- Consumes: `blockDoor`, `blockedBy.kind`, `doors` (Task 2).
- Produces: `stuckstats.py <run-folder>...` prints a JSON object `{"door": n, "wall": n, "client": n, "nothing seen": n, "other": n, "total": n}` from the `stuck at ...` lines of `host.log`/`guest.log`; `def count_stucks(lines: list[str]) -> dict` is importable.
- [ ] **Step 1: Tests** (`unittest`): `test_counts_by_kind` (one line of each kind, old "nothing seen" lines included → each counted once), `test_ignores_other_lines`.
- [ ] **Step 2: Implement `stuckstats.py`.**
- [ ] **Step 3: Supervisor:** when a bot reports `blockDoor`, write one event per door per run (`"Kyle is blocked by door 315 (locked: a security panel opens it)"`) and add `blockDoor` to a stuck bug's detail; a step that waits on a door the bot cannot open counts as "blocked by a door", not as "stuck". Absent fields (old build): behave as now.
- [ ] **Step 4:** `py_compile` both files, move into place.

### Task 5: Level facts from the map and its scripts

**Files:**
- Create: `tools/bot/ibi.py` (ICARUS decoder, replaces `route-tools/ibidump.py`'s logic), `tools/bot/facts.py`
- Create: `tools/bot/tests/test_ibi.py`, `tools/bot/tests/test_facts.py`

**Interfaces:**
- Consumes: `bspents.entities(map) -> list[dict]` and `bspents.read_file(name) -> bytes` (existing).
- Produces:
  - `ibi.decode(data: bytes) -> list[dict]`: one dict per block `{"cmd": "use"|"kill"|"remove"|"set"|"wait"|"signal"|"waitsignal"|"affect"|"run"|"if"|"camera"|..., "args": [...], "depth": n}`; block ids as in `ibidump.py` (`19 + index` of its name list); raises `ValueError` on a missing `IBI\0` header.
  - `ibi.summary(blocks) -> dict`: `{"uses": [...], "kills": [...], "removes": [...], "sets": [[name, value], ...], "runs": [...], "affects": [...], "signals": [...], "waitsignals": [...], "camera": bool, "other": n}`; anything not listed counts in `other` (spec: a script is never mistaken for harmless).
  - `facts.build(map_name, live_dump: list[dict] | None) -> dict`, written by `facts.py <map> [--live <dump.jsonl>]` to `bot-state/facts/<map>.json`:
    `{"map", "built", "objects": [{"index", "num" (live, or null), "class", "kind", "targetname", "targets": [...], "spawnflags", "message", "scripts": {key: script}, "model", "origin", "size", "door": {...} | null}], "scripts": {name: summary}, "edges": [[from, how, to]]}`;
    `kind` ∈ door, button, panel, trigger, relay, counter, scriptrunner, key_carrier, item, lift, breakable, npc, exit, other;
    `how` ∈ "fires" (target/target2..4/opentarget/closetarget), "runs" (a `*script` key or a `run`), "uses" (script `use`), "unlocks" (panel `message` = key name ↔ NPC/item `message`), "kills", "removes".
  - Scripts reachable: every entity key ending in `script`, then every `run` inside them, transitively (cinematics included, spec "Sources of facts" 2).
  - Live merge: brush entities by `model` (`"*N"`, Task 2's dump field), point entities by `(class, targetname)` when unique, else nearest origin within 64 units.
- [ ] **Step 1: Tests.** `test_ibi.py`: a hand-built IBI byte string (header + `affect "kyle"` block + `use "door1"` + `set "SET_OBJECTIVE_SUCCEEDED" "OBJ3"` + `run "other/script"` + block end) decodes to those commands in order; `summary` lists them; an unknown block id counts in `other`; bad header raises. `test_facts.py`: a fake entity list (a `func_door` with targetname `keydoor1` spawnflags 16; a `misc_security_panel` with target `keydoor1` and message `key1`; an `NPC_Imperial` with message `key1`; a `target_scriptrunner` with `usescript`; a `target_level_change`) gives kinds door/panel/key_carrier/scriptrunner/exit and edges `panel fires keydoor1`, `NPC unlocks panel`, `scriptrunner runs <script>`; the door's `door` block repeats Task 1's flag meanings in words.
- [ ] **Step 2: Implement `ibi.py` and `facts.py`.** `route-tools/ibidump.py` then imports `ibi` (keep its CLI).
- [ ] **Step 3: Real check:** `python3 tools/bot/facts.py kejim_base` and `kejim_post`: kejim_base's facts show keydoor1 locked, the panel taking key1, the officer `ambush_io` carrying key1, and the exit fired from `cinematic3*`; kejim_post's show the three code panels and the exit door. Write the findings in the task report.

### Task 6: Before/after on the same runs

**Files:** none (runs and a report)

- [ ] **Step 1: Baseline** with the `bot` build (`wt/bot/install`): roam kejim_base and kejim_post, 8 minutes each, ports 29420/29430; `stuckstats.py` on both run folders.
- [ ] **Step 2: After** with the worktree build, same maps and minutes, ports 29440/29450.
- [ ] **Step 3: Compare.** Done means (spec): stuck events at doors and "nothing seen" fall by most of the way, and every remaining stuck names a door or a wall (`nothing seen` = 0 in the after runs). Any new bug kind in the after runs is investigated before Task 7.

### Task 7: Full tests, review, merge

- [ ] **Step 1: Run every test once:** `ctest --test-dir build --output-on-failure` (co-op suite) and `python3 -m unittest discover -s tools/bot/tests -v`. All pass.
- [ ] **Step 2: Fable review** of the branch (`git diff bot...level-facts`) plus `tools/bot/{facts,ibi,stuckstats}.py` and the supervisor change: correctness on host and guest, the Review Focus list.
- [ ] **Step 3:** Fix what the review finds, merge `level-facts` into `bot`, rebuild `wt/bot`, refresh `~/jedi-coop/bot-app` (stop the autopilot, install, codesign, start it), journal line for the dashboard.
