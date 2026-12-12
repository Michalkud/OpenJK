# Level playbooks

One file per level, `playbooks/<map>.json`: the checked way through the level, split into short segments.
`playbook.py` plays it with **no cheats**. Teleports (`setviewpos`), firing a targetname (`use <name>`), `coop_hurt`,
`coop_skiplevel`, `give`, `god`, `noclip`, `notarget` and `npc` are refused by the game sides, so a segment passes only
when the two bots really did it.

## File

```json
{
  "map": "doom_detention",
  "segments": [
    {
      "id": "s01_hangar",
      "text": "out of the hangar to the first lift",
      "steps": [
        {"do": "goto", "at": [x, y, z], "radius": 64, "timeout": 60, "text": "to the hangar door"},
        {"do": "use", "at": [x, y, z], "look": [x, y, z], "who": "host", "until": {"type": "ent", "num": 123, "from": [x, y, z], "by": 32}},
        {"do": "ride", "mover": "hangarlift1", "off": [x, y, z], "timeout": 60}
      ],
      "done": {"type": "near", "at": [x, y, z], "within": 128},
      "timeout": 400
    }
  ]
}
```

- `id`: `[a-z0-9_]{1,24}`, unique. The host saves the game as `pb_<map>_<id>` after the segment passes, and the next
  segment starts from that save. **Changing a segment invalidates the saves of every segment after it**, which then
  have to pass again. Change the first failing segment only.
- `done`: a game state that proves the segment's job is done. Use a real effect: an objective's status, a door or lift
  that moved (`ent` with `from`/`by`), an NPC gone, both bots `near` a place past the obstacle. Not "a step ran".
- A `done` that already holds where the segment starts (for example `near` its own start) proves nothing and
  passes at once. Make it something only the segment's work can make true.
- `timeout`: seconds for the whole segment (default 600). Keep segments short: **one obstacle or one room**, under
  about 3 minutes of play. A trial plays for at most 6 minutes, including about 1.5 minutes of start-up and loading.
- Only the last segment may end the level: `"done": {"type": "map_changed"}` (or `game_end` on yavin_final).

## Steps

Every step can have `who` (`both` is the default, or `host`, `guest`, `alt`), `text`, `optional: true` (the segment
goes on if it fails), and `until` (a condition checked afterwards, `until_timeout` seconds, default 10).

| Step | Fields | What the bots do |
|---|---|---|
| `goto` | `at`, `radius` (64), `timeout` (60) | Walk there on the level's waypoints and measured links (jumps, drops, crouches, lifts). Fights on the way happen by themselves. |
| `use` | `at`, `look`, `radius` (40), `after` (1.0) | Walk to `at`, look at `look`, press use. |
| `wait` | `seconds` or `until` + `timeout` | Wait. |
| `ride` | `mover` (targetname or entity number), `off`, `timeout` | Wait for the lift, ride it, walk off at `off`. |
| `exit` | `at` | Walk into the level-change trigger (the last segment). |
| `force` | `power`, `look`, `times` (1), `after` (1.0) | Look at `look`, then use a Force power. Powers: `push`, `pull`, `speed`, `heal`, `grip`, `mindtrick`. Push, pull, grip and mind trick need the target in view within range; speed lasts a few seconds (give the next `goto` right after). |
| `attack` | `look`, `alt`, `msec` (300), `times`, `until`, `timeout` (10) | Look at `look` and fire or swing (`alt`: alt-fire, or a saber throw with the saber out). With `until` it repeats until the condition holds. Use it for grates, glass, switches you shoot, and targets. |
| `look` | `look` ([x, y, z] or `"off"`) | Aim only. |
| `weapon` | `n` | Select a weapon: 1 saber, 2 Bryar, 3 blaster, 4 disruptor, 5 bowcaster, 6 repeater, 7 DEMP2, 8 flechette, 9 rocket launcher, 10 thermal, 11 trip mine, 12 det pack. |
| `tap` | `button` (`use`, `attack`, `alt`, `force`, `jump`, `crouch`), `msec` (200) | Hold a button for a moment. |
| `console` | `cmd` | One allowed command (below), e.g. `bot_fight 0`, `bot_straight x y z jump`, `bot_straight x y z gap 3 runup x y z`. |

Not allowed: `jump`, `fire`, `kill_npc`, `skip`, `fallback`, any cheat command, and `;`, quotes or line breaks in a
command. `console` takes only these verbs: `bot_fight`, `bot_straight`, `bot_look`, `bot_stop`, `bot_goto`, `bot_tap`,
`bot_weapon`, `weapon` and the six `force_*` commands.

`bot_straight x y z [walk|crouch|drop|jump|gap [seconds] [runup x y z]]` walks a straight line off the waypoints
(with a running jump for `gap`). Use it where the waypoints do not go.

## Conditions (`until`, `done`)

| Type | Fields | True when |
|---|---|---|
| `objective` | `id`, `status` (1 = done) | The host's objective has that status. |
| `ent` | `num` plus one of `gone`, `from` + `by`, `at` + `within`, `flag_clear`, `svflag_clear`, `contents`, and optionally `classname` | Checked on a fresh entity dump of the host's. `from`/`by`: its centre moved that far (a door opened, a lift came). `gone`: freed or broken. |
| `near` | `at`, `within` (96), `who` | Those bots stand within `within` of `at`. |
| `enemies_dead` | `within` (900) | No live enemy is that close to either bot. |
| `camera_on` / `camera_off` | | A cutscene is running or over. |
| `health_above` | `value`, `who` | Health above the value. |
| `map` / `map_changed` / `game_end` | `map` | The level changed (to that map), or the game ended. |
| `all` / `any` | `of`: a list of conditions | All of them, or any of them. |

Entity numbers come from the dump at the segment's start (`seg-<id>-start-host.jsonl` in the run folder). They are
stable for one level within a build, but prefer `near` and `objective` where they prove enough.

## Playing it

```sh
python3 tools/bot/playbook.py --map doom_detention                        # the whole playbook, results kept
python3 tools/bot/playbook.py --map doom_detention --segment s03_x --only # one segment from its start save
python3 tools/bot/playbook.py try --map doom_detention --segment s03_x --playbook /path/to/draft.json
```

`try` plays 8 times faster with no drawing (`--sim 8`, the default; `--sim 0` for normal speed). Every time in a
playbook (`timeout`, `after`, `wait`, `done_timeout`) is in game seconds: the runner counts them from the game's own
clock. A segment that only works fast fails the second proof run, which plays at normal speed. 8x is a little
rougher (more deaths, two bots shoving at one point can push one off a ledge): if a step fails in a way that looks
like that, check it once with `--sim 0` before changing the segment, and give the two bots room at narrow spots.

Starting saves can be switched off (`"playbook_saves": false` in bot-state/settings.json; off now: loading a co-op
save mid-level breaks the guest with `CM_AdjustAreaPortalState: negative reference count`). Then every run starts
at the level start and plays the earlier segments as its lead-in; a `try --segment X` takes a little longer. `try` is one strict trial (no results written, saves only in its own state folder). It waits up to 60 s for the game
lock and prints the segment verdict, the bots' end state, the last 80 events and the run folder.

Results: `bot-state/playbooks/<map>.json` (per segment: status, why, passes, fails, streak, hash). Saves:
`bot-state/saves/<map>/`. `status.json` shows `"segments": "k/n passed"`; the map is `passed` only when every
segment passed in one run that left the level with 0 cheat commands.

## Facts measured 2026-12-09

- A host `save`/`load` mid-level in coop works: the guest rejoins in about 13 s, both bots within 70 units of where
  the save was made, objectives as saved (kejim_post probe).
- `force_speed`, `force_throw` (push), `force_pull`, `force_grip` and `force_distract` (mind trick) work on both host
  and guest when they have the power (the test loadout gives the campaign's Force from yavin_trial on). The state
  reports `forcePower` (points left) and `forceActive` (FP_* bits running).
