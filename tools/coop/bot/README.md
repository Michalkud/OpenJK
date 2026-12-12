# Coop test bots (xhn11 fork)

> In the repository these tools live in `tools/coop/bot/` (the text below says `tools/bot/`, the folder they run
> from on the Mac). Run files, state and the local model are not in git; neither are the walkthrough notes
> (`tasks/walkthrough/`, research from online guides) or pictures taken from the game's files.

## Where things are: one setting

| Variable | Default | What |
|---|---|---|
| `JEDI_COOP_ROOT` | `~/jedi-coop` | `bot-state/` (status, bugs, journal), `bot-runs/`, and on the Mac `xhn11-run/` and `bot-app/` |
| `BOT_STATE_DIR` | `$JEDI_COOP_ROOT/bot-state` | a scratch state folder for trial runs and tests |
| `JK2_GAMEDATA` | Windows: `D:\GOG Galaxy\Games\Star Wars Jedi Knight II - Jedi Outcast\GameData` | the game folder with the assets, `zz_coop.pk3` and the coop build (`scripts/coop/package.ps1`'s `dist\JK2Coop` copied in) |
| `BOT_APP` | Mac: `bot-app/.../openjo_sp.arm64.app`; Windows: `%JK2_GAMEDATA%\openjo_sp.x86_64.exe` | the game the bots run |

## On Windows

The dashboard, the supervisor, playbooks, the fleet and the map tools run on Windows too (Python 3.11+;
`pip install numpy pytest` for the map tools and tests). Build and package the `bot` branch first
(`powershell -ExecutionPolicy Bypass -File scripts\coop\package.ps1`) and copy `dist\JK2Coop` into the game folder.

```powershell
$env:JK2_GAMEDATA = "C:\path\to\Jedi Outcast\GameData"     # when it is not the GOG default
python tools\coop\bot\dashboard.py                             # http://127.0.0.1:8777
python tools\coop\bot\supervisor.py --map kejim_post --until-map kejim_post
```

The game windows stay hidden (`vid_hidden 1`). Mac only: `autopilot.py` (launchd), `jobrunner.py` and the
Claude jobs (`reciperunner.py`, `segwriter.py` workers), stall stack samples, `semif_service.py`/`planner_service.py`
(Apple MLX models). Without the planner service the bots use their coded defaults.

Two bots, the host as Kyle and the guest as Jan, play the Jedi Outcast campaign together on this Mac with no
window. A supervisor walks them through each map, checks the coop rules the whole time and records bugs.

| Piece | Where | What it does |
|---|---|---|
| Bot body | `wt/bot` (branch `bot`), `codeJK2/game/g_coop_bot.cpp` | Drives the machine's own player when `bot_enable 1`: walks, aims, shoots, presses, skips cutscenes. Writes its state as JSON, takes console commands from a file. |
| Frame grab | `code/rd-vanilla/tr_backend.cpp` (`r_streamFile`) | Writes the finished frame as a JPEG for the dashboard. |
| Supervisor | `tools/bot/supervisor.py` | Starts both games hidden, runs a map's route, rule checks, bug records. |
| Routes | `tools/bot/routes/<map>.json` | What has to happen on a map, in order. |
| Dashboard | `tools/bot/dashboard.py` → http://127.0.0.1:8777 | Progress, bugs, journal, live picture of both bots. |
| SemIf | `tools/bot/semif_service.py` (model in `tools/semif`) | Local model for judgement calls; every call has a coded default. |
| State | `bot-state/` | `status.json` (per map), `bugs/*.json`, `journal.jsonl`, `live.json`. |
| Runs | `bot-runs/<run>/` | Both logs, state files, entity dumps, `events.jsonl`, `decisions.jsonl`. |

## Running

```sh
python3 tools/bot/dashboard.py &                       # once
python3 tools/bot/supervisor.py --map kejim_post       # plays on through the campaign until something stops it
python3 tools/bot/supervisor.py --map X --until-map X  # one map
```

Several pairs at once (each a lane with its own port and live picture; the dashboard has a pair picker,
only the main pair, lane 0, sends sound):

```sh
python3 tools/bot/fleet.py --lanes 3                                  # every campaign level once
python3 tools/bot/fleet.py --lanes 3 --maps kejim_base --repeat 6 --roam
```

The pairs share `bot-state/` under file locks: bug records, map results and the per-level memory
`bot-state/nav/<map>.json` (waypoint links a bot got stuck on; loaded into every bot when the level starts).

Test loadout: the supervisor passes `+set coop_testLoadout 1` (off: `--no-test-loadout`), so a fresh level start gets the weapons, ammo, saber and Force the campaign carries into it (the guest: guns and ammo), from `xhn11-run/base/coop/testloadout.txt` written by `python3 tools/bot/loadout.py`.

## Playbooks (the way levels get finished)

`playbooks/<map>.json` is a level's checked way through, in short segments; `playbooks/README.md` has the format.
`playbook.py --map M` plays it with no cheats (every teleport, targetname fire, kill or skip is refused), saves after
each passed segment and starts later segments from those saves. `segwriter.py` has Claude (Opus) write or repair the
first unproven segment, try it headless (`playbook.py try`), and puts it live after two proof runs; the autopilot runs
it one job at a time when `settings.json` has `"segwriter": true` (budget `segwriter_daily_usd`, maps
`segwriter_maps`). `python3 tools/bot/segwriter.py status` shows every level. Results: `bot-state/playbooks/`, saves:
`bot-state/saves/`, jobs: `bot-state/segjobs/`.

Strict scoring everywhere: `status.json` counts every cheat command a run sent (`teleports`); a map is `passed` only
with none. Exit-only passes go to the map's `exitOnly` entry and no longer overwrite a route's or playbook's result.

## Unattended testing (autopilot)

`autopilot.py` runs as the launchd job `com.jedicoop.autopilot` (`~/Library/LaunchAgents/com.jedicoop.autopilot.plist`,
under `caffeinate -i`): the main pair roams the campaign level by level and goes on from the next level after any
bug, crash or hang; a fleet of 3 pairs plays the whole campaign over and over (a roaming pass, then a routes/exits
pass); the dashboard is kept up. It uses its own game copy `~/jedi-coop/bot-app` (refresh it with
`cmake --install build --prefix ~/jedi-coop/bot-app` + codesign), keeps `bot-runs/` under 4 GB (never a run a bug
points to) and waits while the disk has under 10 GB free. Log: `bot-state/autopilot.log`.

```sh
launchctl bootout gui/$(id -u)/com.jedicoop.autopilot                                   # stop
launchctl bootstrap gui/$(id -u) ~/Library/LaunchAgents/com.jedicoop.autopilot.plist   # start again
```

Trial runs that must not touch the real status use their own port and a scratch state folder:

```sh
BOT_STATE_DIR=/some/scratch python3 tools/bot/supervisor.py --map X --until-map X --port 29220 --route my-route.json
```

Never start the game binary directly and never kill it by name; the supervisor stops its own two processes.

## Map results

- `passed`: every route step done on foot, no bug recorded.
- `passed with shortcuts`: finished, but a bot jumped somewhere or a setup cheat was used (listed in the events).
- `finished with bugs`: reached the next map, bugs were recorded on the way.
- `transition only`: no route yet; the bots only loaded the map and left by its exit.
- `failed`: a step could not be finished, a game ended, or the two never met in the map.

## Route files

```json
{
  "map": "kejim_post",
  "setup": ["god"],
  "steps": [
    {"do": "goto", "at": [x, y, z], "radius": 64, "who": "both", "timeout": 60, "text": "to the outpost door"},
    {"do": "use", "at": [x, y, z], "look": [x, y, z], "who": "host", "until": {"type": "objective", "id": 3},
     "fallback": "some_targetname", "text": "press the door switch"},
    {"do": "wait", "until": {"type": "enemies_dead", "within": 900}, "timeout": 90},
    {"do": "wait", "seconds": 3},
    {"do": "console", "who": "host", "cmd": "give weapon_blaster"},
    {"do": "exit", "at": [x, y, z], "text": "into the exit trigger"}
  ]
}
```

- `who`: `both` (default), `host`, `guest`, or `alt` (host on even steps, guest on odd), so both sides get exercised.
- `--lead guest` (or `BOT_LEAD=guest`) on supervisor.py / playbook.py swaps `host` and `guest` in every step: the guest (the
  client) does what the route gives the host. Every level should pass both ways.
- `goto`: walks with the map's waypoints. A stuck bot retries once, then takes a logged shortcut (`setviewpos`).
- `use`: walks to `at`, looks at `look`, presses use. `until` is checked afterwards; `fallback` fires that
  targetname directly (a shortcut) if the press did nothing.
- `ride`: `{"do": "ride", "who": "both", "mover": "<targetname or entity number>", "off": [x, y, z], "timeout": 60}`.
  Each bot waits by the lift where it stands (a use press when the lift goes on use or on a trigger), walks onto its
  top, stands still while it moves, and once it has moved 32 units and stopped walks off to `off`. Any mover works,
  script-moved `func_static` lifts too. No shortcut: a bot that does not get off at `off` fails the step. Lifts
  joining two waypoints are also ridden by `goto` (RIDE links, "took a ride" in the events).
- `until` types: `camera_on`, `camera_off`, `objective` (`id`, `status` 1 = done), `enemies_dead` (`within`), `map`.
- `optional: true` lets the route go on when the step fails.
- `setup`: console commands for both bots before step 1. Each counts as a shortcut.
- A step is one thing a player has to do. Fights need no steps: the bots shoot what they see.

## Writing a route

1. `python3 tools/bot/bspents.py <map> [filter]` prints the mapper's entities: triggers, doors, `target`/`targetname`
   chains, script names, the `target_level_change`.
2. An exit-only run leaves `bot-runs/<run>/<map>-host-ents.jsonl`: every live entity with its real position and
   size (brush entities have no origin in the map file), plus all waypoints.
3. Follow the chain backwards from the exit: what opens it, what that needs, and so on to the start.
4. Run it, read `events.jsonl`, fix the step that failed, repeat.

## Task lists

`python3 tools/bot/taskgen.py <map>|--all` writes `tasks/<map>.json` (what a player must do on the level, in order,
each with a `done` check and a confidence: script, entity, walkthrough or guess) and the draft route
`tasks/<map>.route.json` (steps carry `"task"`). It follows the wiring back from the level change and every objective
(facts.py, the level scripts), orders by the newest dump's waypoints, and adds `tasks/walkthrough/<map>.md` steps it
could not match. A draft goes to `routes/` only after a run with it (`--route`) reaches the next map. The supervisor
loads `tasks/<map>.json` on every map, routed or roamed (`tasklist.py`): `"tasks"` in live.json, progress (last run,
best per task) in `bot-state/tasks/<map>.json`.

Console commands the bots understand: `bot_goto x y z [radius]`, `bot_look x y z | off`,
`bot_tap use|attack|alt|force|jump|crouch [msec]`, `bot_stop`, `bot_weapon n`, `bot_dump file`, `bot_badlink a b n`, `bot_ride <entity|targetname> x y z`. Cvars: `bot_enable`, `bot_navCosts`, `bot_deadPress`,
`bot_fight`, `bot_fightRange`, `bot_skipcin`. Game cheats work on both sides under `devmap`: `setviewpos x y z yaw`,
`god`, `notarget`, `give`, `use <targetname>` (host), `coop_skiplevel` (host).

### Test runs on the dashboard

A run with its own `BOT_STATE_DIR` (a trial, a fix agent's test) leaves a pointer in `bot-state/ext-states/` (common.py). The dashboard lists its heartbeat as a pair named "Test, host/guest leads :port" (lanes 100000+), with live pictures. When the pair on screen stops, the page switches to one that plays until the viewer picks a pair.
