# The bots' jump model: developer manual

Status 2026-12-12. Branch `jumplab`. The network is trained and exported. **Nothing in the game calls it yet.** The
in-game work was planned and then paused after Task 1 had started.

This is the entry point. It says what exists, how the pieces fit, and where to start. It links to the deeper documents
instead of copying them:

| Document | What it holds |
|---|---|
| [jumping-model.md](jumping-model.md) | The design. Sections 3a–3g are the in-game architecture; 3e (navmesh + off-mesh connections) is the user's decided design; 4 is calibration and testing; 6 is the task order |
| [jump-physics.md](jump-physics.md) | The game's jump rules per usercmd, with `file:line`. The C++ simulator follows this file |
| [../superpowers/plans/2026-12-12-jump-ingame.md](../superpowers/plans/2026-12-12-jump-ingame.md) | The 18-task implementation plan, with the "Controller rulings" at the top |

Some statements in those three documents are out of date. Section 9 lists them. Where they disagree with this manual,
the code decides, and this manual was checked against the code.

---

## 1. What exists today

### 1.1 Models

> **Models table. Add a row for every model you export or keep.** The numbers are on the validation set at the
> best epoch. Validation is kejim_base, a map no model has trained on. acc = feasibility accuracy; recall = of the
> jumps the teacher can do, how many the network says it can do; precision = of the jumps the network says it can do,
> how many the teacher can do.

| Name | File | Trained on | Best epoch | Val acc | Recall | Precision | Notes |
|---|---|---|---|---|---|---|---|
| `all-maps-best.pt` | `tools/coop/jumplab/models/all-maps-best.pt` | all 38 training maps (the farm's full run, 466,356 candidates), 1,766,968 rows | 110 | 97.31% | 92.9% | 92.5% | Validated on kejim_base, which it never saw. **This is the model in `code/coop/coop_jumpmodel.h`** (`COOPJUMP_MODEL_HASH 0x11a31cdf84b620a8`, parity 9.5e-6). Run `~/jedi-coop/jumplab/run-game` (second run), stopped at epoch 185 of 300 because validation no longer improved. Yaw class right 93%; hold within 50 ms 86%. Its data predates the −484 drop rule (105fe3a7) |
| `maps-partial-best.pt` | `tools/coop/jumplab/models/maps-partial-best.pt` | kejim_post + the first artus maps, 161,280 rows | 58 | 96.99% | 91.6% | 92.4% | Validated on kejim_base, which it never saw. Was the header's model until `all-maps-best.pt` (`COOPJUMP_MODEL_HASH 0xfb889a0928b011e2`). From the first run in `~/jedi-coop/jumplab/run-game`. Yaw class right 92.8%; hold within 25 ms 79.7% |
| `kejim_post-best.pt` | `tools/coop/jumplab/models/kejim_post-best.pt` | kejim_post only, 101,744 rows | 53 | 97.0% | 90.9% | 92.6% | From an earlier run in `~/jedi-coop/jumplab/run-kejim`. That folder's `best.pt` now comes from a later run (epoch 59) and is a different file |

All are 24→128→128→128→10 MLPs (`train.Net`), trained with the game physics of `sim.py` (8 ms frames, 50 ms
decisions, D1–D7 modelled). The physics has **not** been calibrated against the real game yet (section 4).

### 1.2 Files

| File | What it is | State |
|---|---|---|
| `code/coop/coop_jumpmodel.h` | Generated header: mu/sd, the four layers, the class tables, `COOPJUMP_MODEL_TRAINED 1`, `COOPJUMP_MODEL_FRAME_MS 8`, `COOPJUMP_MODEL_HASH`, 32 golden rows. Large; read only the first 15 lines and the `#define`s | Committed. Not included by any game file |
| `code/coop/coop_jumpmodel_eval.h` | The C++ forward pass, `CoopJump_ModelEval( raw[24], out[10] )`. Header-only, `static inline`, compiled only under `#if COOPJUMP_MODEL_TRAINED` | Committed. Not used by the game |
| `tools/coop/jumplab/export_model.py` | Checkpoint → header | Works |
| `tools/coop/jumplab/parity_test.cpp` | Checks the C++ forward pass against torch on the golden rows | Passes: largest difference 2.9e-6 (limit 1e-4) |
| `tools/coop/jumplab/jk2v.py` | A direct port of the game's vertical jump rules. The **test oracle** for the C++ simulator (expected numbers in plan Tasks 2–3) | Works |
| `tools/coop/jumplab/proto/sim.py` | Box levels, features, the torch jump simulator, the teacher | Game physics (its docstring lists what is modelled) |
| `tools/coop/jumplab/proto/gamesim.py` | The same on real maps: BSP brushes, pieces, candidates, `game_label` | Used by the farm |
| `tools/coop/jumplab/proto/train.py`, `farm.py`, `serve.py`, `viewer/` | Training, the data farm, the viewers | Running on the Mac when this was written |

### 1.3 What does not exist yet

- No game code includes `coop_jumpmodel.h` or calls `CoopJump_ModelEval`.
- No C++ jump simulator (`coop_jump.{h,cpp}`), no C++ features, no executor, no jump links.
- No off-mesh connections, no jump flags in the navmesh, no per-bot Detour filter.
- No bot walks navmesh paths. Bots still plan over NPC waypoints plus `BotLinks`.
- None of these cvars or commands: `bot_navmesh`, `bot_jumpplan`, `bot_jumpTrace`, `coop_jumplinks`,
  `coop_jumplinksSearch`, `coop_jumplinksBudget`, `coop_jumplinks_dump`, `coop_navmeshPoint`.
- Partial and **not committed**: plan Task 1 in the separate worktree `wt/jumpgame` (branch `jumpgame`):
  `code/coop/coop_jump.h`, `code/coop/coop_jumpworld.cpp`, `tests/coop/test_jump.cpp`, `tests/coop/test_levels.h`,
  plus edits to `coop_navgeom`, `coop_navmesh`, the test harness and the CMake files. Do not rely on it. See 6.2.

---

## 2. Using it with the bots

One bot, from level start to a landed jump. Each table says where the step goes in the code and whether it exists.
"Exists" cites the current code; "Planned" names the plan task. File names without a path are in `codeJK2/game/`.

### 2.1 Level load: from navmesh to jump connections

The navmesh is built on a worker thread. Today it builds walking polygons only.

| Step | Code touch point | Status |
|---|---|---|
| Parse the BSP, build the tiles | `G_CoopNavWorker` (`g_coop_nav.cpp:56`), `CoopNav_Build` call at `g_coop_nav.cpp:70` | Exists |
| Make the mesh on the main thread | `G_CoopNavReady` → `CoopNav_CreateMesh` (`g_coop_nav.cpp:99-100`) | Exists |
| Keep each tile's poly and detail mesh for a second pass (`keepSources`) | `coop_navmesh.{h,cpp}` | Planned, Task 9 |
| Collision world for the simulator from the same geometry (`CoopNav_LevelGeometry` → `CoopJump_BrushesFromGeometry`) | `code/coop/coop_jumpworld.cpp` | Planned, Task 1 (partial in `wt/jumpgame`) |
| Candidates: pairs of navmesh pieces within jump reach, up to 4 takeoff spots each | `CoopJumpLinks_Candidates` in `code/coop/coop_jumplinks.cpp` | Planned, Task 10 |
| Features for each candidate, **raw** (section 3.1) | `CoopJump_Features` in `code/coop/coop_jumpfeat.cpp` | Planned, Task 8 |
| `CoopJump_ModelEval` per Force level, lowest first; the first with p > 0.5 is the proposal | `CoopJump_NetPropose` (Task 8), using `coop_jumpmodel_eval.h` (exists) | Eval exists; loop planned |
| Verify the proposal with the C++ simulator (six variants, the target piece, no damage, no hazard, not near a patch; again at 8 and 20 ms) | `CoopJump_Verify` | Planned, Task 11 |
| Verified plans become Detour off-mesh connections (second `dtCreateNavMeshData` pass); flags walk 1, crouch 2, JUMP 4, JUMP_UNKNOWN 8, FORCE1..3 16/32/64; areas JUMP0..3 = 3..6 | `CoopNav_AddOffMesh` (Task 9), called from the worker (Task 12) | Planned |
| Cache: plans and flags with the tiles. `COOPNAV_VERSION` 3 → 4 (`code/coop/coop_navmesh.h:11`); the model hash, sim version and feature version in the cache key | `coop_navmesh.cpp`, `g_coop_nav.cpp` | Planned, Tasks 9 and 12 |
| Main thread: recheck each plan with `gi.trace` (sees patches, movers, entities), a few per frame; clear `JUMP_UNKNOWN` or the flags | `G_CoopNavFrame` (`g_coop_nav.cpp:252`) | Planned, Task 12 |
| Tile size 64 → 176 cells (704 units), so every jump end lies in a neighbour tile | `cfg->tileSize` (`code/coop/coop_navmesh.cpp:27`) | Planned, Task 9 (ruling) |

Without a trained header (`COOPJUMP_MODEL_TRAINED 0`) the code must still build, and no connections are made.

### 2.2 Planning: the bot's route

| Step | Code touch point | Status |
|---|---|---|
| The bot's Force level | `Bot_ForceLevel` = `ps.forcePowerLevel[FP_LEVITATION]` (`g_coop_bot.cpp:821`) | Exists |
| A per-bot Detour filter: include walk, crouch, JUMP; **exclude** `FORCEk` for every k above the bot's level, and `JUMP_UNKNOWN`. Detour passes a polygon when `(flags & include) != 0 && (flags & exclude) == 0`, so a Force limit must use exclude bits | `CoopNav_FilterForForce` | Planned, Task 9 |
| The default filter (the guide line) must exclude JUMP \| JUMP_UNKNOWN. Today it includes `0xffff` and excludes 0 | `CoopNav_CreateMesh` (`code/coop/coop_navmesh.cpp:767-768`) | Change planned, Task 9 |
| Route query with its own path buffer; returns corners with an off-mesh mark and the connection's `userId` | `CoopNav_FindRoute` | Planned, Task 9 |
| `Bot_Plan`: after the "direct" check, if `bot_navmesh 1` and the mesh is ready, take a FULL route (no closed door on it). Otherwise fall through to the waypoint planner `Bot_PlanPath` | `Bot_Plan` (`g_coop_bot.cpp:1223`), `Bot_PlanPath` (`g_coop_bot.cpp:1100`) | Both exist (waypoints only); the navmesh branch is planned, Task 13 |
| The waypoint planner stays as the fallback: maps without a mesh, doors, lifts, ladders | `Bot_PlanPath`, `BotLinks` (`g_coop_botlinks.cpp`) | Exists |

`bot_navmesh` defaults to 0 (ruling). The default becomes 1 only after the real-map runs of Task 17 pass on host and
guest (Task 18).

### 2.3 Following the route

| Step | Code touch point | Status |
|---|---|---|
| Walk the straight-path corners | `CoopRoute_Steer` in `code/coop/coop_route.cpp`; used by `Bot_SteerPoint` (`g_coop_bot.cpp:2077`) when `bot.how` is `mesh` | Planned, Task 13 |
| A corner marked `DT_STRAIGHTPATH_OFFMESH_CONNECTION` is the run-up start. Look up the plan by `userId` (`G_CoopNavJumpPlan(userId)`) | `coop_route.cpp`, `g_coop_nav.cpp` | Planned, Tasks 12–14 |

### 2.4 The jump itself

**Why per usercmd.** `Bot_Think` runs once per server frame (50 ms). `G_Coop_BotUserCmd` (`g_coop_bot.cpp:3599`) is
called for every usercmd (8 ms), and today it only copies the stored `cmdForward/Right/Up`, buttons and angles. The
executor moves into that hook, so holds and releases are not rounded to 50 ms by `level.time`.

**Phases** ([jumping-model.md 3f](jumping-model.md); the plan's names in brackets):

| Phase | What it writes into the usercmd | Ends |
|---|---|---|
| RUNUP (`EXEC_RUNUP`) | yaw = plan yaw (aim-line yaw + yaw offset). forwardmove = `round(127·speed/250)`. rightmove 0 (the plan allows a small lateral correction, ±32, before the press). A standing plan stands still first (speed < 10) | Feet within 8 of the takeoff along the line and speed within max(10%, 15): press. More than 16 past the takeoff without a press: FAILED |
| Press usercmd | upmove 127, rightmove **0**, forwardmove **≥ 0**, yaw exactly the plan yaw | — |
| AIR_HOLD (`EXEC_HOLD`) | upmove 127; yaw kept; forwardmove = the **run-up stick** `round(127·speed/250)` (0 when standing), rightmove 0 | Release (upmove 0) when time since the press ≥ holdMs, or feet z ≥ releaseZ |
| AIR_TURN (`EXEC_AIR`) | From turnMs after the press (steered plans): yaw toward the aim point; the same stick | Landing |
| LANDED | — | On the ground after leaving it. On the target piece (same piece, z within 18) → crossed |
| FAILED | — | Timeout (holdMs + 2 s in the air, or 5 s overall), death, or a landing elsewhere |

**The air stick is the run-up stick.** The game's air wish speed is the stick's length in command units (127 at full
stick), not the run speed ([jump-physics.md 2.7](jump-physics.md)). The network was trained with exactly this stick
(`sim.stick(s)` = `round(127·s/250)`, kept in the air). Full stick in the air after a slow run-up adds 20–300 units of
reach that the model never saw.

**Hold timing.** The training simulator decides "hold or release" and "turn now" only on 50 ms boundaries counted
from the press (`sim.DECIDE_MS`), because that is what the bot can do today. A per-usercmd executor can release
sooner. Round the network's hold to the nearest whole 50 ms step, at least 50 (`train.check`: `max(50, round(h/50)·50)`), and let the
C++ simulator, which calls the executor itself (plan Task 3), verify the timing the executor really uses.

**Press rules** ([jump-physics.md 2.5.1](jump-physics.md)). forwardmove < 0 on the press gives a backflip. rightmove ≠ 0
near a wall at Force ≥ 2 gives a wall-run or wall-flip. Pressing again in the air can give a wall-flip. So: press with
f ≥ 0 and r = 0, and never press twice.

**Around the executor:**

| Rule | Code touch point | Status |
|---|---|---|
| The executor overrides forwardmove, rightmove, upmove, yaw; buttons 0; weapon kept | `G_Coop_BotUserCmd` → `Bot_JumpUserCmd` | Hook exists; executor planned, Tasks 3–4 |
| Today's jump hop: `bot.jumpUntil` 200 ms, or 1500 ms with release at the far node's z + 8. Links without a plan keep it | `Bot_PerformHop`, `case COOP_LINK_JUMP` (`g_coop_bot.cpp:2178`, `2210`) | Exists |
| Pit guard off during a planned jump: `Bot_Leaping()` must return true while the executor runs | `Bot_Leaping` (`g_coop_bot.cpp:2511`), guard at `g_coop_bot.cpp:3525`, `Bot_LandsInPit` (`:629`) | Exists; the `botJump.active` term is planned, Task 4 |
| `bot.faceMoveUntil` covers the whole jump, so an enemy does not turn the view in the air. Today a hop sets 300 ms | `g_coop_bot.cpp:2204` | Exists (300 ms); whole-jump cover planned, Task 4 |
| Force points: needed level above the bot's → never (replan, uncounted); points too low → wait up to 6 s | `CoopJump_PlanUsable` | Planned, Tasks 3 and 14 |
| Partner in the way at the takeoff or landing: wait up to 3 s | `CoopMove_StraightInWay` (`code/coop/coop_move.cpp:560`, used by `bot_straight`) | Helper exists; use planned, Task 14 |

### 2.5 After the jump

| Outcome | What happens | Code touch point | Status |
|---|---|---|---|
| Landed on the target piece | Note a success, go on with the corner after the connection's end | `G_CoopNavJumpNote(id, 1)`, `CoopRoute_Crossed` | Planned, Tasks 12–14 |
| Landed elsewhere, or FAILED | Note a failure, replan (`Bot_Plan`) | `G_CoopNavJumpNote(id, 0)` | Planned, Task 14 |
| Death, or an enemy during the jump | Not counted | — | Planned, Task 14 |
| Dropping a connection | After `fail >= 3 && fail > 2·ok`, the connection's flags become 0 | `CoopMove_LinkDropped` (`code/coop/coop_move.cpp:65`), today used for `BotLinks` via `CoopMove_LinkUsable` | Rule exists; off-mesh use planned, Task 9 |

### 2.6 Stuck: live query

When the goal becomes `BOT_GOAL_STUCK` or `BOT_GOAL_NOPATH` (`g_coop_bot.cpp:36-37`) with `bot_navmesh 1`: build up to
64 candidates from where the bot stands, propose and verify with the `gi.trace` world (≤ 3 ms per frame), run the first
verified plan, then replan. Nothing is stored. Planned, Task 15 (`CoopJumpLinks_FromPoint`). Today's off-graph
fallback is `BotLinks_FromPoint` (`g_coop_bot.cpp:1242`).

### 2.7 Cvars and commands for testing with bots

Always host **and** guest; tests run headless only (`tools/xhn11/loopback-test.sh`), never a game window. The guest
plays Jan, who has Force 0 in co-op.

| Name | What it does | Status |
|---|---|---|
| `bot_pitGuard 0` | Lets the bot go off ledges. Needed for calibration runs ([jump-physics.md 6](jump-physics.md)) | Exists (`g_coop_bot.cpp:280`) |
| `bot_straight`, `bot_straightTrace 1` | Straight runs and jumps with a per-server-frame trace (STRACE) | Exist |
| `bot_navmesh 0/1` | Bots walk navmesh routes | Planned, Task 13 |
| `bot_jumpplan <runFrom xyz> <takeoff xyz> <aim xyz> <speed> <holdMs> <releaseZ> <yaw> <turnMs> <force> [fp <n>]`; `bot_jumpplan here <speed> <holdMs> <yaw> <force> [turnMs] [fp <n>]`; `bot_jumpplan link <userId>` | Runs one plan with the executor and logs `BOT: jump …` with the simulator's prediction | Planned, Tasks 4 and 14 |
| `bot_jumpTrace 1` | One `JTRACE` line per usercmd while a plan runs | Planned, Task 4 |
| `bot_jumpcal_spot`, `bot_jumpcal_drop` | Calibration helpers | Planned, Task 5 |
| `coop_jumplinks 1`, `coop_jumplinksBudget 900` | Build jump links at level load, time budget in ms | Planned, Task 12 |
| `coop_jumplinksSearch 1` | Dev only: a simulator-checked search proposes instead of the network. Default 0, never on in a release | Planned, Tasks 11–12 |
| `coop_jumplinks_dump` | One line per connection | Planned, Task 12 |

### 2.8 First milestone: one bot, one network-proposed jump

Reachable before any navmesh work:

1. Plan Tasks 1–3: the jump world, the per-usercmd pmove port, the executor and `CoopJump_Simulate`. Unit-test them
   against `jk2v.py` numbers.
2. Plan Task 4: `bot_jumpplan` and `bot_jumpTrace` in the game.
3. Get one proposal from the network. C++ features arrive only with Task 8, so do it in Python first: a short script
   (to write; not in git with coordinates) loads the map with `gamesim.load_game_level`, picks the candidate whose
   takeoff is nearest the bot, runs `train.propose` with `all-maps-best.pt`, and prints a `bot_jumpplan` line
   (yaw = aim-line yaw + the yaw offset; hold rounded to 50 ms).
4. Run it headless, host and guest, with `bot_pitGuard 0` and `bot_jumpTrace 1`. Pass: the bot lands on the target
   piece, and the event's apex is within 4 of `pred`.

Coordinates are read at run time only. They never go into git.

---

## 3. The network's contract

Exact enough to implement from. The Python reference is `train.propose` and `train.check`.

### 3.1 Inputs: 24 floats, raw

`CoopJump_ModelEval` normalises by itself: `x = (raw − kJumpMu) / kJumpSd` (`coop_jumpmodel_eval.h`). **Pass raw
features.** Do not normalise them first. The four one-hot columns have mu 0 and sd 1 in the header (checked), so they
pass through unchanged.

All values are in game units divided by 256. z0 is the takeoff's feet z. `dir` is the unit horizontal direction from
the takeoff to the aim point. A "column" is the player's 32×32 footprint (±16) around a point.

| Index | Name | Definition (box levels, `sim.candidates`) | On game levels (`gamesim.game_candidates`, what the current model saw) |
|---|---|---|---|
| 0 | dist | Jump: horizontal distance from the takeoff to the nearest point of the target rectangle. Drop: the constant 16 | Distance to the nearest target raster cell − 4 (half a cell), ≥ 0. Drop: 16 |
| 1 | dz | Target top − takeoff top | Surface z of the aim cell − surface z of the takeoff cell |
| 2 | landDepth | From the target's point nearest the takeoff, + 0.5·dir, how far along dir stays inside the target; max 400. Drop: the same from takeoff + 16.5·dir | Along the takeoff→aim line: from where it first gets onto the target, how far it stays on (4-unit steps, max 400). Drop: from takeoff + 16.5·dir, looking 112 ahead |
| 3 | runup | How far back along −dir stays on the takeoff piece; capped at 400 (`min(runup, 400)` in `features`) | The same by marching the takeoff piece's raster in 4-unit steps |
| 4–11 | obstacle heights | At t = (k + 0.5)/8, k = 0..7, along takeoff→aim: the highest top − z0 of solids overlapping the column whose bottom − z0 < 72 and whose top − z0 < 600. −256 if none. Clamped to [−256, 600] | The same, where a brush's top and bottom are the z range of the brush inside the column |
| 12–19 | ceiling heights | At the same points: the lowest bottom − z0 of solids overlapping the column whose bottom − z0 > 8. 512 if none, capped at 512 | The same, on brushes |
| 20–23 | Force level | One-hot: slot L = 1.0 for the Force level L being asked about, the other three 0.0 | Same |

**Quirk kept for parity:** a solid whose top is 600 or more above z0 is ignored by the obstacle profile. A tall wall
is therefore invisible to the network. The simulator check catches the jumps this breaks. Fix it at a retrain and bump
the feature version.

**Candidate geometry on game levels** (what the C++ candidates must imitate, [jumping-model.md 3b](jumping-model.md)):
pieces are 8-unit rasters of standable faces (normal z ≥ 0.7, the box fits); takeoff cells are at least 16 inside the
takeoff piece and not over the target; the aim is the target cell nearest the takeoff that is at least 40 inside;
spots are the cell nearest the target's middle, nearest a random target cell, nearest the target, and one random
within 260, merged within 24, at most 4 per pair. Drops start 12–20 in from the edge (96 apart), aim 64 out
(16 + `DROP_OUT` 48), and need a target surface 8–484 below (300 until commit 105fe3a7: the shipped models were
trained on drops to 300 only; the next data run includes drops to 484).

### 3.2 Outputs: 10 floats, and the decode

| Index | Output | Decode |
|---|---|---|
| 0 | feasibility logit | p = sigmoid(out0); "can do" when p > 0.5 |
| 1 | hold / 1000 | holdMs = max(0, out1·1000). Round to a multiple of 50, at least 50 (`train.check`) |
| 2 | speed / 250 | speed = clamp(out2·250, 0, 250) |
| 3–7 | yaw class logits | Over `kJumpYaws` = {0, −50, −25, +25, +50} degrees from the aim line. Keep the best and the second best |
| 8–9 | turn class logits | Over `kJumpTurns` = {150, 350} ms after takeoff. Used only when the yaw is not 0 |

Yaw offsets rotate counter-clockwise for positive values (`sim.rot`), the same sense as the game's yaw.

### 3.3 The proposal rule and the Force-level loop

`train.propose`, per candidate:

1. For L = 0, 1, 2, 3: features with one-hot L → `CoopJump_ModelEval`.
2. The **lowest L with p > 0.5** is the proposal. Use its hold, speed, best and second-best yaw, and turn class.
3. None above 0.5: no jump.

At level load, ask all four levels; the connection's FORCE flag then hides it from bots below that level. An
optional speed-up (plan Task 8): skip a level when dz is above its highest rise.

### 3.4 Network proposes, simulator verifies

Every proposal is simulated before use. `train.check` tries six variants in order and keeps the first that lands:

1. the plan;
2. hold − 50 ms (at least 50);
3. hold + 50 ms;
4. speed × 0.9;
5. speed × 1.1 (max 250);
6. the second-best yaw.

A landing counts when it is on the target piece (feet within 1 of its surface, at least 8 of the 32-wide box on it),
with no fall damage. Nothing lands: the jump is refused.

Why: the network is wrong on about 3% of rows, and wrong in both directions. Unchecked, a false "can do" sends the bot
into a pit. Checked, a network mistake costs at most a missed jump, never a failed one. **Keep this rule in the game.**
The game version adds: the target piece is a navmesh piece, no hazard, not within 32 of a patch, and the accepted plan
must also land at 8 and 20 ms frames (plan Task 11).

### 3.5 What a training row means

One row per (candidate, Force level). Labels come from brute force (`sim.teacher_rows`, `teacher_label`;
`gamesim.game_label` on real maps): every reachable speed of `SPEEDS` {0, 88.6, 169.3, 250} (stick 0, 45, 86, 127;
only speeds reachable on the run-up), height holds `CLEARS` (release once the feet are 12, 40 or 90 over the target,
or at the first 50 ms decision, so jump is held for one server frame), and the steers `STEERS` (straight, or yaw ±25/±50 then turn at 150/350 ms; moving jumps only).

- Y = `[feasible, holdMs, speed, margin, yaw, turnMs]`. margin is stored but not trained on.
- Of the tries that work at that level, the label is the first by: shortest hold (Force 0 counts as 0), then smallest
  |yaw| (straight first), then slowest, then largest margin.
- holdMs is the time jump was really held, in whole 50 ms server frames.
- "Lowest Force level" is **not** part of the label. It is applied when proposing (3.3).

Constants that define the data (`sim.py`): `FRAME_MS` 8, `MAX_FRAMES` 380, `DECIDE_MS` 50, `FP0` 100, `MARGIN` 8,
`REACH` 600, `DROP_OUT` 48, fall damage from `max(128, H) + 100` below the takeoff.

### 3.6 Loss, normalisation and checkpoints (`train.py`)

- **Loss:** BCE(feasible) + 2·L1(hold/1000) + L1(speed/250) + 0.5·CE(yaw class; the target is the nearest value in
  `YAWS`) + 0.3·CE(turn class; class 1 when turnMs > 200). Every term after the BCE uses feasible rows only; the turn
  term uses steered rows (yaw ≠ 0) only.
- **Validation loss** is BCE + 2·L1 hold + L1 speed, with no yaw or turn term. It picks `best.pt`.
- **Normalisation:** mu and sd are the mean and the std + 1e-3 of the training rows loaded at the start of the run.
  The four one-hot columns are forced to mu 0, sd 1. Rows taken in later by `--grow` use the same mu and sd.
- **Checkpoint:** a dict `{state, mu, sd, epoch, valLoss, acc, trainRows, time}`. Load it with
  `torch.load(path, map_location="cpu", weights_only=False)` (mu and sd are numpy arrays). The state keys are
  `f.0`, `f.2`, `f.4`, `f.6` (`.weight` and `.bias`); weights are [out, in].
- **Optimiser:** AdamW, lr 3e-3, weight decay 1e-4; OneCycle, or warm-up plus cosine with `--grow`; batch 4096.

---

## 4. The physics the C++ simulator must follow

Port from [jump-physics.md](jump-physics.md), not from `sim.py`. `sim.py` moves axis by axis against boxes; the game
uses swept slides. The essentials:

| Rule | Value | jump-physics.md |
|---|---|---|
| One Pmove per usercmd, about 8 ms (`com_maxfps` 125); no sub-steps | `COOPJUMP_FRAME_MS 8` until calibration row C6 says otherwise | 2, 3 |
| Bot decisions today every 50 ms (server frame); the executor per usercmd changes that | — | 3 |
| Press frame: vz = 225, then the Force push runs on the same frame: 225 + S/10 at Force ≥ 1 | S = {225, 420, 590, 840} | 2.5, 2.11 |
| Hold: vz = 225 + (H − cur)/H · S/10 while held and cur < H; above 32 it needs Force points | H = {32, 96, 192, 384} | 2.5 |
| Apex cap at Force ≥ 1: vz = 0 once z − zstart + vz·dt ≥ H, held or not | — | 2.7 |
| Air control in stick units: wishspeed = hypot(f, r), ×1.35 against the velocity, accel 4 | — | 2.7 |
| Ground: friction 6, stop speed 100, accel 12, wishspeed 250·max(\|f\|, \|r\|)/127 | — | 2.6 |
| Fall damage from the drop below the takeoff only: none below `max(128, H) + 100` = 228/228/292/484 | — | 2.9 |
| Step-up 18, also for a falling body in the air | `STEPSIZE` 18 | 2.8 |
| Force points: 5 drained per 150 ms of level time while held above 32; regen +1 per 150 ms | — | 2.2 |
| `forceJumpZStart` / `jumpZStart` tested for truth: an origin z of exactly 0.0 turns off the cap and the fall rule | — | 2.9 |

**Test oracle.** `tools/coop/jumplab/jk2v.py` is a direct port of the vertical rules. The reference numbers are in
[jump-physics.md 4](jump-physics.md) and as test assertions in plan Tasks 2–3 (for example full-hold apexes 31.64 /
95.18 / 190.53 / 383.37). If a port disagrees, find the broken rule; do not change the number.

**Calibration comes before trust.** Nothing has been compared with the real game yet. Plan Tasks 5–6 run C1–C8 on host
and guest. Pass: landing within 8 horizontally and apex within 4 on ≥ 95% of plans per side, and every fall-damage row
exact. Each fix bumps `COOPJUMP_SIM_VERSION` and gets a `calib_*` test, then the same fix goes into `sim.py` and the
model is retrained.

---

## 5. The in-game architecture on one page

Detail: [jumping-model.md 3a–3g](jumping-model.md) and the plan.

```
level load, navmesh worker thread (no gi.*)
  pass 1: today's tile build, keeping poly + detail meshes
  pieces = mesh components (off-mesh polys skipped); candidates between pieces (geometry only)
  per candidate: raw features -> CoopJump_ModelEval L = 0..3 -> lowest p > 0.5 -> proposal
  verify with the C++ sim against brushes (6 variants; target piece; no damage/hazard/patch; 8 and 20 ms)
  pass 2: dtCreateNavMeshData again for the tiles that hold a connection's start vertex
  cache with the tiles (COOPNAV_VERSION 4; key includes model hash, sim version, feature version)
main thread, a few per frame
  recheck each plan with gi.trace -> clear JUMP_UNKNOWN, or flags 0
bot
  Detour route with its own filter -> straight-path corners
  off-mesh corner -> plan by userId -> executor per usercmd in G_Coop_BotUserCmd
  crossed -> next corner;  failed -> count, drop after 3 and > 2x successes, replan
  stuck -> live query from where it stands
```

| Item | Value |
|---|---|
| Connection | start = the plan's run-up start, end = the landing; radius 32; one-way; `userId` = index into the plan table |
| Flags | walk 1, crouch 2, `JUMP` 4, `JUMP_UNKNOWN` 8, `FORCE1` 16, `FORCE2` 32, `FORCE3` 64 |
| Areas and costs | `COOPNAV_AREA_JUMP0..3` = 3..6, costs {1.5, 3, 4.5, 6} |
| Per-bot filter | include walk \| crouch \| JUMP; exclude `JUMP_UNKNOWN` and `FORCEk` for k above the bot's level |
| Default filter (guide line) | exclude JUMP \| JUMP_UNKNOWN |
| Tiles | 176 cells (704 units); Detour links an off-mesh end only in the start tile or its 8 neighbours. Drops (far tile, vertex cap, outside) are counted |
| Budget | 900 ms at level load; a cache hit adds nothing |
| Fallback | No trained model, or links off: no connections; the waypoint planner as today |

---

## 6. Implementation order

### 6.1 The plan's tasks

From [the plan](../superpowers/plans/2026-12-12-jump-ingame.md). Rulings: tile size 176 cells (704 units);
`bot_navmesh` default 0 until Task 17 passes; `coop_jumplinksSearch` is dev-only; tests run once at the end (Task 18),
except Task 6's calibration runs.

| Task | One line | Implements |
|---|---|---|
| 1 | Test harness filter, `test_levels.h`, the jump world: box sweep against brushes (`CM_TraceThroughBrush` port), patches, hazards, map gravity | jumping-model 3a (collision) |
| 2 | `CoopJump_Step`: the per-usercmd pmove port | 3a; jump-physics 2 |
| 3 | Plan, executor state machine, `CoopJump_Simulate` through the executor | 3a, 3f |
| 4 | The executor in the game per usercmd; `bot_jumpplan`, `bot_jumpTrace`, the event line | 3f, 4.1 |
| 5 | Calibration tools: `bot_jumpcal_*`, `gamejump.py`, `CoopJumpLab sim` | 4.1 |
| 6 | Calibration C1–C8 on host and guest; fix the port; record results in jump-physics.md section 7 | 4.2 |
| 7 | Model header handling, forward pass in the game, decode, parity tests | 3c |
| 8 | Features in C++ against a Python fixture (gated: Python features final) | 3b |
| 9 | Detour: off-mesh connections (two-pass), flags, areas, route query, cache v4 | 3e.3 |
| 10 | Jump candidates between navmesh pieces | 3d step 2, 3e.1 |
| 11 | Propose, verify, budget; verified plans become connections | 3d steps 3–5, 3e.2 |
| 12 | Jump links in the game: worker pass 2, cache key, main-thread recheck, `coop_jumplinks_dump` | 3d steps 6–8 |
| 13 | Bots walk navmesh routes behind `bot_navmesh`; waypoints as fallback | 3e "what this needs first" |
| 14 | The executor at off-mesh corners; failure counts | 3e.4, 3f |
| 15 | Live jump queries when stuck | 3g |
| 16 | Jump arcs in the N view | 6 (task 10) |
| 17 | Real maps, host and guest; C9; level-start timing | 4.4 |
| 18 | Full suite, Windows build, Fable review, push to `fork` | 6 (task 10) |

### 6.2 How to resume the paused plan

The plan runs with `superpowers:subagent-driven-development` in `wt/jumpgame` (branch `jumpgame`). Its ledger is
`wt/jumpgame/.superpowers/sdd/2026-12-12-jump-ingame/progress.md`. The last entry says Task 1 was paused mid-task with
uncommitted work; `task-1-brief.md` beside it is Task 1's brief.

1. In `wt/jumpgame`, review the uncommitted Task 1 files (1.3). Finish them as Task 1, or discard them. Do not use a
   bare `git stash`: the stash is shared between worktrees.
2. Merge `jumplab` into `jumpgame` first. `jumpgame` does not contain commit 5c5ac0ae, so it lacks the trained header,
   the export changes and this manual.
3. Before Tasks 3, 7, 8 and 10, read section 9: the plan has rows that disagree with the trained model.
4. Add a ledger line when you resume, then continue from Task 1.

---

## 7. Retrain and re-export

Run from `tools/coop/jumplab/proto/` with `python3.11` (torch 2.6). Outputs live in `~/jedi-coop/jumplab/`, never in
git.

| Path | Contents |
|---|---|
| `~/jedi-coop/jumplab/data-game/` | Game-level data: `train-game-<map>-NNN.npz`, `val-game-kejim_base-NNN.npz`, `gamelevel-<map>.pkl.z` (map geometry and candidates), `game-<map>-done.json` (finished blocks) |
| `~/jedi-coop/jumplab/data-kejim/` | Symlinks to the kejim_post and kejim_base files (the kejim-only run) |
| `~/jedi-coop/jumplab/data-max/` | Box-level data; `val.npz` is the source of the golden rows |
| `~/jedi-coop/jumplab/run-game/`, `run-kejim/` | Runs: `progress.json`, `epoch-NNN.json`, `game-epoch-NNN.json`, `ckpt-NNN.pt`, `model.pt`, `best.pt`, `start-train.sh` |

**1. The farm** (labels game levels; workers download `sim.py`, `gamesim.py`, `gamelevel.py` from the coordinator):

```sh
# coordinator on the Mac; --val-game maps go to val-game-*.npz only, and are made first
python3.11 farm.py serve --data ~/jedi-coop/jumplab/data-game --run ~/jedi-coop/jumplab/run-game --port 8793 \
    --game kejim_post,artus_detention,artus_mine,... --val-game kejim_base
# a worker on the Mac
python3.11 farm.py work http://127.0.0.1:8793 --procs 13 --gpus 0 --priority low
# a worker on another PC (Python 3.10+, numpy, torch; CUDA if present)
curl -o farm.py http://<mac>:8793/farm.py
python farm.py work http://<mac>:8793 [--cpu 50] [--gpu 100] [--priority below_normal]
```

Worker settings live in `farm_settings.json` beside the worker's `farm.py` and are re-read after every batch.

**2. Training** (`--grow` takes in new `train*.npz` files before each epoch; `val*.npz` in `--data` is the validation
set; mu/sd come from the files present at the start):

```sh
nice python3.11 train.py --no-showcase --run ~/jedi-coop/jumplab/run-game --data ~/jedi-coop/jumplab/data-game \
    --epochs 200 --grow
nice python3.11 train.py --no-showcase --run ~/jedi-coop/jumplab/run-kejim --data ~/jedi-coop/jumplab/data-kejim \
    --epochs 60 --grow --game-show kejim_post
```

- `--no-showcase` skips the box-level showcase, for game-level runs.
- `--game-show MAP` checks the network's jumps on a sample of MAP's candidates every epoch (`--game-show-n`, default
  300) with the brush simulator, and writes `game-epoch-NNN.json` for the 3D view.
- Every epoch writes `ckpt-NNN.pt` and `model.pt`. `best.pt` is the epoch with the lowest validation loss. Export
  `best.pt`.

**3. Watching** (the viewers serve `viewer/`):

```sh
python3.11 serve.py --run ~/jedi-coop/jumplab/run-game --port 8792
python3.11 serve.py --run ~/jedi-coop/jumplab/run-kejim --port 8795
```

The hub is **http://127.0.0.1:8792/hub.html**. Its tabs: training on all maps (8792), training on kejim_post only
(8795), the network learning on kejim_post in 3D (8795 `gamelevel.html?mode=network`), jumps in 3D (8792
`gamelevel.html`), and the computers (the farm dashboard on 8793).

**4. Export and check** (from the repository root):

```sh
python3.11 tools/coop/jumplab/export_model.py --model ~/jedi-coop/jumplab/run-game/best.pt \
    --val ~/jedi-coop/jumplab/data-max/val.npz --out code/coop/coop_jumpmodel.h --name "<which run, which data>"
c++ -O2 -std=c++11 -I code/coop tools/coop/jumplab/parity_test.cpp -o /tmp/jumpparity && /tmp/jumpparity
# expect: 32 golden rows, largest difference ... -> OK
cp ~/jedi-coop/jumplab/run-game/best.pt tools/coop/jumplab/models/<name>.pt
```

Then add a row to the Models table (1.1).

**Versions.** Changing the features or the physics changes every label.

- Start a new `--data` directory (or remove its shards and `game-*-done.json`). Never mix data from two versions in
  one run.
- Retrain from scratch and re-export. `COOPJUMP_MODEL_HASH` changes by itself.
- A feature change also needs a feature version bump on both sides (planned in Task 7; see section 9) and an updated
  C++ `CoopJump_Features`.
- A physics change is made first in the C++ port (`COOPJUMP_SIM_VERSION`++), then in `sim.py`/`gamesim.py`.

---

## 8. Rules and pitfalls

### 8.1 Rules

- **No game-derived data in git.** The fork is public. Level geometry, per-map jump lists, coordinates, the farm's
  `.npz` and `.pkl.z` files, and `~/jedi-coop/jumplab/gamelevels/` stay local. Test fixtures are synthetic or tiny and
  hand-made.
- **Golden rows come from synthetic box data**: `--val ~/jedi-coop/jumplab/data-max/val.npz`. The current header's
  golden rows were made this way.
- **Calibrate before trusting.** Until plan Task 6 passes on host and guest, no simulator number (Python or C++) is
  known to match the game.
- **The network proposes; the simulator verifies.** Never run an unverified proposal.
- **Every bot test runs as host and as guest**, headless.

### 8.2 Known gaps

| Gap | Effect |
|---|---|
| doom_detention is skipped by the farm: one brush has more planes than the last tier (64) (`gamesim.py:134`) | No data from that map |
| Movers and doors are not in the brush simulator | Labels ignore them. In the game the `gi.trace` recheck covers them |
| A landing on a slope too steep to stand on (normal z < 0.7) counts as a failure | Some real landings are labelled "cannot" |
| Training candidates come from rasterised BSP surfaces; game candidates will come from navmesh polygons (eroded by the radius, 20) | The C++ features must reproduce the training ones: real edges, not mesh edges ([jumping-model.md 3b](jumping-model.md)). The Task 8 fixture should come from the same candidate code the model was trained on |
| `train.check` and the training simulator change inputs only every 50 ms | A per-usercmd executor can release up to 50 ms sooner; the C++ verify decides |
| The shipped models were trained without game-level drops deeper than 300 (fixed in `gamesim.py` by 105fe3a7) | Retrain on new data before relying on Force 3 drops of 300–484 |
| Special jumps, per-map gravity, crouch in the air, the origin-z-0 quirk are not in the Python simulator ([jump-physics.md 5](jump-physics.md) rows 8, 12, 15, 16) | The C++ port must handle gravity and the z-0 quirk; the executor avoids special jumps |
| The tall-wall quirk in the obstacle profile (3.1) | Tall walls are invisible to the network |

---

## 9. Where the other documents are out of date

Checked against the code on 2026-12-12. Fix these in the docs or the plan when you touch them.

| Where | It says | The code says |
|---|---|---|
| jumping-model.md 2.2, 2.4, 2.6 | 16 ms frames; no push on the press frame; `MAX_IMPACT` 700; speeds 90/170; hold within one 16 ms frame | `sim.py`: `FRAME_MS` 8, `DECIDE_MS` 50, push on the press frame, fall damage from the drop below the takeoff (`hurt_rule`), `SPEEDS` 88.6/169.3 |
| jumping-model.md 2.7 | Variants hold ± 1 frame | `train.check`: ± 50 ms (one server frame) |
| jumping-model.md 3c | `export_model.py --model RUN/model.pt --out …`; `COOPJUMP_MODEL_FRAME_MS 16` | `--val` is required; export `best.pt`; the header says 8 |
| jumping-model.md 2.1 | `gamesim.py` work "in progress" | Done; the farm uses it |
| jump-physics.md header, section 4 | jk2v.py in a scratchpad path; "sim" columns | `tools/coop/jumplab/jk2v.py`. The "sim" columns describe `sim.py` before the D1–D7 fixes |
| Plan, Spec line | "Do NOT port from `sim.py`: it has the seven known errors D1–D7" | `sim.py` now models them. Still port from jump-physics.md: `sim.py` uses axis moves, not slides |
| Plan Task 7 | `static_assert` on `COOPJUMP_MODEL_FEATURE_VERSION` | `export_model.py` writes no feature version yet; add it to the exporter. (The plan now says to keep the trained header, 105fe3a7) |
| Plan Tasks 8 and 10 (body text) | Port `sim.candidates`' rectangle metrics; aim = nearest mesh point pushed 20 toward the poly centre | The trained model used `gamesim.game_candidates`: raster cells, aim = nearest cell ≥ 40 inside, dist − 4, 4-unit marches (3.1). Both tasks now carry a note that the Python rules win (105fe3a7) |
| Reach and dz limits | `sim.py`: gap 600, dz +420/−484. jumping-model.md 3e and plan Task 10: 650, +400/−480 | `gamesim.py`: `REACH_G` 620, +420, −484 (since 105fe3a7) |
| `jumpgame` branch | — | Lacks commit 5c5ac0ae (the trained header). Merge `jumplab` first |

---

## 10. Open questions only the game can settle

[jump-physics.md 6](jump-physics.md) lists them with the smallest test for each: Q1 the real Pmove msec on host and
guest; Q2 whether special jumps can fire for the headless bot; Q3 the press-frame push; Q4 the apex cap and the hold
curve; Q5 the fall rule per Force level; Q6 air control; Q7 the air step-up; Q8 where the press lands in the server
frame; Q9 the Force level and points the bot really has (Jan has none; Luke copies Kyle); Q10 `g_gravity` and
`g_speed` per map. Plan Tasks 5–6 answer them; record the results in jump-physics.md section 7.
