# Jedi Academy co-op: the fast campaign smoke test

`tools/ja/smoke.py` checks, for every campaign map, that a host and a guest can get the level to its exit and
that the guest follows the host to the next map. It needs no bot and no window. The whole campaign, with the host
driving and then with the guest driving (68 runs), takes about 10 minutes on an M4 Pro with 8 runs at once.

## Running it

```
ninja -C build-ja && ninja -C build-ja install
codesign --force --deep -s - install-ja/JediAcademy/openjk_sp.arm64.app
python3 tools/ja/smoke.py $PWD/install-ja/JediAcademy/openjk_sp.arm64.app            # whole campaign, both drivers
python3 tools/ja/smoke.py <app> hoth2 kor1 --drive guest --jobs 4                      # some maps, one driver
```

- `<app>` is any installed build that has `code/game/g_coop_test.cpp` (another worktree's install works: the
  script copies the app to its work directory and marks the copy as a background app; it never writes into the
  app you give it).
- `--drive host|guest|both`: who does the actions. `both` (default) makes two runs per map.
- `--jobs N` (default 6): runs at once. Each run is two game processes of about 200 MB.
- `--late-guest`: the guest joins only after the exit fired (for the maps that leave by themselves).
- `--speed N` (default 8): `timescale`. `--speed 1` runs at real time (to check a failure seen at 8x).
- `--timeout`, `--idle`, `--settle`, `--patience`, `--retries`: the time limits (see `--help`).
- `--work DIR` (default `$TMPDIR/ja-smoke`): `results.json`, and per run `runs/<map>-<driver>/` with `host.log`,
  `guest.log`, `host-t/events.log`, `guest-t/events.log` and `result.json` (every action and its answer). The
  homepaths (configs, saves) are deleted after each run unless `--keep`.
- `JA_SMOKE_PORTS=29730-29759` moves the port range; `JA_SMOKE_EXTRA="+set g_ICARUSDebug 4"` adds game arguments
  (script and spawn messages in the logs).
- What the map data does not tell is in `EXTRA` / `DROP` in `routes.py` (ops `move`: step out of a camera view,
  `goto`: stand beside an entity).
- `--fire`: a plumbing check only: the host fires the exit's targetname itself (never counts as a real pass).
- Ports 29500-29599, one per run (`--port N`: 30 ports from N, for runs beside each other).
- `--drive solo`: the same route in single player, to tell a route limit from a co-op bug.

The route data is in `tools/ja/routes/<map>.json`; `python3 tools/ja/routes.py` writes it again from the game
data (`routes.py --show <map>` prints a route with the reason for each action). Set `JA_GAMEDATA` if the game data
is not in `/Users/michalkudrnac/jedi-coop/ja-data/GameData`.

## How it works

1. **Route data (offline).** `routes.py` reads each map's entities (BSP) and every ICARUS script the map can reach
   (`.ibi` in the pk3s) and walks backwards from each `target_level_change` (and, for kor2, the script that starts
   the closing credits): who fires an entity (target keys, `NPC_target`, a script's `use`, a common script's
   `use $get(SET_PARMn)`), who runs a script (`usescript`, `deathscript`, `painscript`, `run`, a script handing a
   script to an entity), who switches an inactive trigger on (`target_activate`, `set SET_INACTIVE false`), who
   spawns an NPC that has to die, and which script declares a variable another script counts with. It stops at
   what a player does: **touch** a trigger, **use** something (a switch, a panel, a Force-push/pull `func_static`),
   **kill** an NPC or break a breakable. The actions are sorted deepest first.
2. **Test commands in the game** (`code/game/g_coop_test.cpp`, off unless the cvar `coop_test_dir` is set):
   `coop_test touch|use|kill|dump|god|var|fire`. `touch` puts our player into the trigger's box for 0.4 s (no kill
   box, facing the trigger, pressing use or attack if the trigger wants it); `use` and `kill` go through the same
   code as a player's use and damage, so a guest's actions reach the host by the co-op forwarding (the guest's
   touch counts on the host through the host's puppet of the guest, as in play). `dump` writes the live entities.
   Events (`ready`, `partner`, `exit`, each action's result) go to `<coop_test_dir>/events.log`, flushed per line.
   The game keeps `timescale` at `coop_test_speed` and turns drawing off (`r_norefresh`).
3. **The runner** starts the host (`+coop_host +devmap <map>`), starts the guest as soon as the host is in the map,
   sends console commands on the processes' standard input, and gives both god mode. Then, on a fresh dump of the
   host's entities each time, it does the first action of the route that can be done now (the entity is there, a
   trigger is active, an NPC is alive), waits `--settle` game seconds, and so on. It waits out cutscenes, gives a
   deeper action `--patience` game seconds to become possible before a shallower one, and when nothing can be done
   waits `--idle` seconds and allows everything once more (`--retries` rounds).
4. **Pass**: the host's `exit <map>` event (from `target_level_change_use`) and, for a map change, `ready <map> role
   guest` from the guest in the next map. For the menu exits (`+ingameMissionSelect` and the other academy menus)
   the guest side is **not** checked (the runner reports it). For kor2 the pass is `COOP: the end credits run` in
   the host log.

Videos: a video stands the world still and sets timescale 1. The runner sets `coop_videoMax 1` (the world goes on
after 1 s) and the game module puts timescale back, so a video ends in a moment. Before the guest is in, the runner
also sends `timescale` on the host's console.

## What a pass proves, and what it does not

A pass proves, with a host and a guest connected: the level's scripted chain from the route's actions to the exit
runs in co-op (triggers fire for the driver, scripts run, the counters count, NPCs spawn and die where the route
needs them), the exit fires on the host with nobody dead, and for a level change the guest loads the next map and
gets into the host's world. With the guest driving, every action went through the co-op forwarding (puppet touch,
forwarded use, forwarded hit).

It does **not** prove:

- that the level can be **walked**: the driver teleports. Geometry, doors that must open to pass, jumps, lifts,
  vehicles, swimming, fights and Force puzzles are not tested (a Force push/pull target is simply used).
- that every objective works: the route is the **shortest** chain the map data allows. Where the exit trigger is
  active from the start (t1_inter, t2_trip, ...), touching it is the whole test.
- that the route is the designers' one: the extraction is a heuristic. Some chains go through data it does not read
  (a script variable compared with a parm, an entity fired by code), and then the run fails with "stuck" although
  a player could finish the map. See "harness limits" in the result.
- the guest side of the mission select exits: not checked.
- anything about the second player's view: cutscenes, the HUD, sound, the end screen.
- behaviour at real speed: a run at `--speed 8` can fail where a player at 1x would not (and the other way round).
  Check a failure with `--speed 1` before calling it a co-op bug.

## Reading a failure

The reason names the actions nearest the exit and their state on the host when the run gave up:

- `absent`: the entity is not in the world (an NPC never spawned, a trigger_once already used).
- `inactive`: a trigger that something still has to switch on.
- `touched, did not fire`: the driver stood in a trigger_once and it is still there. With the guest driving and the
  host driving fine, this is a co-op bug. `PLAYERONLY` in the note means the trigger is marked player-only
  (spawnflag 1): `Touch_Multi` accepts only entity 0, the host's own player, never the guest's puppet.
- `there`: the action was done (see `result.json`) and nothing followed: a script waits for something the route
  does not know.

The note `the host's puppet of the guest was N units away` means the guest's teleport did not move its puppet on
the host (vehicles, a scripted player).

Classification rule used in the report: works host-driven and fails guest-driven = co-op bug (until shown
otherwise); fails both ways = harness or route limit until shown otherwise.
