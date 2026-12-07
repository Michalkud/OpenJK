# Level facts and a route planner for the coop test bots

Date: 2026-12-07. Status: design, awaiting the user's approval.

## Why

Two bots (host Kyle, guest Jan) play the Jedi Outcast co-op headless so the co-op fork can be tested without
people (`tools/bot/README.md` explains the whole setup: bot body in the game, supervisor, routes, dashboard,
fleet of parallel pairs). Today a level is played either from a hand-written route (`tools/bot/routes/<map>.json`,
one exists: kejim_post) or by roaming/heading for the exit, which fails as soon as a door is shut.

The bots push into closed doors and walls: of today's stuck events 147 were at a `func_door` and 89 at "nothing
seen" (a wall: the look-ahead ignores the world). The user's requirement, in their words: "They should know that
door are closed and that there is set of actions/triggers that they need to initiate to open them." "Bot should
have meta information about door and another objects from map." Asked whether the facts should only get the
bots past doors or let them work out a level's whole route, they chose "Whole route".

Writing 25 routes by hand is slow and they go stale; the map files already say what opens what.

## Goals

1. Level facts: for every level, a machine-readable sheet of its objects and how they are wired, built from the
   map files and the level's scripts, checked against the live game.
2. The bot body knows door states, never plans through a door it cannot open itself right now, says which door
   blocks it and why, and treats walls as walls (no more silent pushing).
3. A route planner that, from the facts, works out the whole level from the exit backwards: the chain of things
   the players must do (walk into, press, shoot, defeat, pick up, use Force, ride, wait) and in what order, and
   writes it as a route the supervisor already knows how to run.
4. Learning: what was tried, what changed the world, and what finished the level is saved per level, so the next
   run (and the parallel pairs of the fleet) starts from the best known route.
5. The facts and the planned route are visible on the dashboard.

## Non-goals

- No image understanding; everything comes from map data, scripts and the game's state (an earlier user decision).
- No deep reinforcement learning. Learning here = recorded outcomes of concrete actions.
- Not a general ICARUS interpreter: the planner needs what a script opens/fires/waits for, not to run it.
- Hand-written routes stay possible and win over planned ones when present (a person's knowledge beats a guess).

## Anti-goals (would make this a failure even if it "works")

- A planned pass that silently relies on cheats: every shortcut (`use <targetname>` fired directly, `setviewpos`,
  `coop_skiplevel`) stays logged and makes the level "passed with shortcuts", never "passed".
- Fixing co-op bugs inside the bot or planner instead of in the co-op code: when host and guest disagree, that is a
  bug record, never something the planner works around.
- The planner deciding a level is done from its own belief: done means the game loaded the next level.
- Movement links made by moving the player in ways a player cannot (noclip, teleports dressed up as links).

## Movement (in scope: the user's decision, "Movement should be part of this work")

The level's waypoint graph was made for the game's NPCs and is broken into pieces even with every door open
(kejim_base: 8 pieces, start and exit in different ones; kejim_post: 11), and the hand-written kejim_post route still
takes 10-15 teleports a run. A clean pass needs the bots to move where the graph does not reach:

- Links the graph lacks, found from the level's geometry (traces against the world in the game) and from walks that
  worked: crouch passages (low doors, vents), drops (one way, safe height or not), jumps (gaps, ledges a jump
  reaches), ladders if the game has them, lifts and trains (ride from stop to stop, call them first), Force jump
  when the player has it.
- The bot body performs them: crouch while passing, jump at the edge with the right speed, wait for and ride a lift,
  step off at the stop.
- Added links are saved per level with how they are done and how often they worked, used by the planner like the
  game's own links, and shared by the fleet. Links that keep failing are dropped.
- Teleports stay as a last resort, always logged as shortcuts.

## Sources of facts

1. **Entity lump** of `maps/<map>.bsp` (in the assets pk3s; `tools/bot/bspents.py` already reads it): class,
   `targetname`, `target`/`target2..4`, `script_targetname`, `NPC_targetname`, `spawnflags`, `message` (key
   names), `health`, `wait`, `usescript`/`spawnscript`/`deathscript`/`painscript`/..., `opentarget`/`closetarget`,
   `team` (door halves), `model` (brush entities have no origin in the file).
2. **Level scripts**: every `.ibi` the level can reach, wherever it lives: `scripts/<map>/*.ibi` and any script named
   by an entity or by another script (kejim_base's exit is fired only from `scripts/cinematics/cinematic3*.ibi`). They are ICARUS block streams (`IBI\0`, version float, then blocks: block id,
   member count, flags, members as type id + size + data; ids in the engine's ICARUS sources under
   `code/icarus/` and the game's `Q3_Interface`/tokens). Decode the commands that matter for planning: `use`,
   `kill`, `remove`, `set` (locks, `SET_INACTIVE`, objective, player-lock and similar `SET_*`), `wait` and
   `waitsignal`/`signal`, `affect` (which entity the block acts on), `run` (another script), `if` on a variable,
   `camera`. Everything else is kept as "does other things" so a script is never mistaken for harmless.
3. **Live dump** from the game (`bot_dump`): real positions, sizes, states of every entity, plus waypoints.

The three are merged into `bot-state/facts/<map>.json`, rebuilt when the map file or a script changes.

## What the facts hold

Objects (each with id = entity number in the live dump, map index, class, names, position/size):

| Kind | Facts |
|---|---|
| door (`func_door`, door halves joined by `team`) | state open/closed/moving; locked; needs key; opens by: itself when approached, use, Force, shot, or only when fired; what fires it |
| button / usable / security panel | where to stand, what it fires, needs which key, once or repeatable |
| trigger area (`trigger_*`) | box, what it fires, once/multiple, needs use, players-only/NPC-only |
| relay / delay / counter / scriptrunner | what fires it, what it fires (a counter needs N firings) |
| key / item | who carries it (an NPC's `message`) or where it lies; which panel takes it |
| lift / train / moving platform | stops, what calls it |
| breakable | blocks a waypoint link or not, health |
| NPC with a role | carries a key; its death/pain/use runs a script or fires a target |
| exit (`target_level_change`) | what fires it, the trigger area or the script |
| script | what it opens, unlocks, fires, removes, waits for |

Relations form one graph: "A fires B", "script S uses B", "key K opens panel P", "door D blocks link L".

## In the bot body (game code, `codeJK2/game/g_coop_bot.cpp`)

- Knows each door's live state and whether *this* player can open it now: not locked, not inactive, and it opens by
  approach, use, Force (if the player has it) or a shot; a key door only with the key in the inventory.
- The waypoint planner closes links that cross a closed door the bot cannot open now. When no route exists, it
  plans again with doors ignored and reports the first closed door on that route: "blocked by door N".
- The look-ahead reports the world too: a wall ahead is "wall", and the bot slides along it instead of pushing.
- The state file gains a compact door list (entity number, state, locked) and the blocking door, so the supervisor
  sees changes without dumping the world.

## The route planner (supervisor side, Python, `tools/bot/`)

Works backwards from the exit, over the facts, to actions a bot can do:

1. Goal: the exit fires (a trigger area to walk into, or the script/relay chain that fires the level change).
2. For a goal, find what fires it; for each firer, its preconditions: reachable (waypoint graph with today's door
   states), doors on the way open, key in hand, enemies dead (scripts waiting on NPC deaths), a counter's other
   inputs, the objective a script checks.
3. Recurse until every leaf is an action: walk into area, press use at, shoot, defeat NPC, pick up, Force push/pull,
   ride lift to, wait for script/cutscene. Prefer the cheapest chain (walking distance plus action costs); keep the
   alternatives.
4. Emit the chain as an ordinary route (the existing step types plus the few new ones it needs, e.g. "defeat",
   "pickup", "force"), with each step's expected effect ("door 315 opens").
5. While running, after each step check the expected effect in the live state. If it did not happen: mark that
   step's assumption wrong, re-plan from the current state, try the next alternative. If no chain is left, fall back
   to exploring: try untried reachable buttons, panels and trigger areas, nearest first, watching what changes.
6. Co-op specifics: both players must reach the exit area or the level change must accept the partner as the
   game requires; some steps need one player ("host presses, guest waits"), and some doors are opened by one
   player for both. Which player does a step is chosen by distance, alternating when equal, so both sides' code
   gets exercised.

## What SemIf (the local model) decides, and what it does not

The user's rule: "Do only necessary decision making through Semif the stuff that work better with scripts do with
scripts". Facts, chains, movement, door states, retries and shortcuts are code. Until now SemIf was asked one
thing (retry or shortcut after a failed walk) and agreed with the coded rule 127 times out of 128; that call is gone.
SemIf is asked only where the facts cannot decide and a wrong guess costs a run, each time with a coded default:

- ordering the exploration candidates when no chain is known (which untried switch or area first), from their
  names and the level's objective text;
- choosing between alternative chains of equal cost when the objective text hints at one (e.g. "find the codes");
- reading a level's objective text to tell which goal a script waits for, when the script names a variable only.

## Learning

Per level, `bot-state/levels/<map>.json`: for each action tried, the state before, what changed after (doors,
objectives, entities gone, scripts started), and how long it took; the best finished chain; links and actions that
never work. The planner reads it first: a known-good chain is tried before a planned one, a known-useless action is
skipped. The fleet's pairs share it (file lock, as the other shared files). A finished planned chain is also saved
as `routes/<map>.planned.json` for a person to read; a hand-written `routes/<map>.json` still wins.

## Shown on the dashboard

A "Level facts" view: the level's doors and their openers (as the planner sees them, with live state), the planned
chain with the current step, and what learning has recorded. Plain words, no entity numbers unless asked.

## Done means

- The bot stops 9-second pushing at closed doors and walls: on the same roam runs as today, stuck events at doors
  and "nothing seen" fall by most of the way, and every remaining stuck names a door or a wall.
- kejim_base's locked door is opened by the planner's own chain (defeat the officer with key1, pick up the key,
  use the security panel), with no shortcut.
- kejim_post and kejim_base are finished by planned routes alone, as "passed", by host and guest together:
  every place on the way reached on foot (walking, crouching, dropping, jumping, riding), no teleports.
- Co-op bugs met on the way are not this work's to fix inside the planner: they are recorded and go through the
  usual fix loop (a fixing helper, a fix in the co-op code, a review). The planner's bar is that its own chain finishes
  the level; a level blocked only by a recorded bug counts as the planner's success.
- A full-campaign fleet run with planned routes, with each level's result recorded; levels it cannot finish say
  which goal it could not reach and why.

## Left to the builder

File and module layout, the exact facts JSON schema, action costs, how much of ICARUS to decode beyond the list
above, and the dashboard's layout (keep the existing dashboard style).
