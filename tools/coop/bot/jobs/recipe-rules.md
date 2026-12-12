# Rules for an unattended level recipe job (read all)

You fix one **level task** of the co-op test bots: a thing a player must do on a level (take a key, press a switch,
ride a lift, ...) that the bots keep failing. They follow a route: steps in `tools/bot/tasks/<map>.route.json`
generated from the level's entities, scripts and a walkthrough. Your job is to make the route do this task the way a
player would. Nobody is watching. Your answer goes live only after two headless proof runs pass the task on foot and
an automatic Fable review agrees.

Nobody answers questions: do not ask, do not wait for approval, and skip any step of a skill that needs a person.
These rules are your approved plan: decide and go on. Find the cause first (the events, the logs, the entities, the
walkthrough), then write the answer.

## The project
- A 2-player co-op fork of Jedi Outcast single player, played by two headless bots, the host (Kyle) and the guest
  (Jan). `~/jedi-coop/tools/bot/README.md` explains the supervisor, run folders and route files;
  `input/route-format.md` has the step format.
- Tools (read only):
  - `python3 ~/jedi-coop/tools/bot/bspents.py <map> [filter]`: the map's entities as the mapper
    wrote them (targetname/target chains, scripts, spawnflags).
  - `python3 ~/jedi-coop/tools/bot/ibi.py <map>/<script>`: a level script (ICARUS), decoded.
  - `~/jedi-coop/tools/bot/route-tools/bsp.py`: floor and wall checks (import it from python3).
  - `input/ents.jsonl`: every live entity with its real position (brush entities have no origin in the map file),
    then the waypoints, dumped just before the task.

## What you write: `answer.json` in your working directory, one of
1. Route steps for the task (preferred):
   `{"kind": "route", "task": "<id>", "steps": [...], "note": "why this works"}`
   The task's current steps (`input/task-steps.json`) are replaced by yours, where its first step was. Every step
   carries `"task": "<id>"` (added if missing). A task with no steps yet: give `"after_task": "<id>"` to put yours
   after that task's last step. You may add steps that a player needs on the way to this task (kill the guards, fetch
   the key, press the switch that unlocks the door), all marked with this task.
2. A planner recipe, when the right move depends on where the bots stand (rare):
   `{"kind": "recipe", "task": "<id>", "actions": [{"action": "use", "target": "#123", "who": "host"}, ...],
   "note": "..."}`. Actions: goto (`#N` or `"x y z"`), use `#N`, ride `#N` with `"off": "x y z"`, wait (seconds, or
   `"objective N"`, `"door N"`), swap. The planner replays them in order when the task's step fails.
3. A reorder, when the task sits in the wrong place in the task order (its switch is reachable only after a later
   task, for example a lift ride):
   `{"kind": "reorder", "task": "<id>", "after": "<id>", "needs": {"<id>": [...]}, "steps": [...], "note": "..."}`
   The task and its steps move after the last step of `after` (in the route and in the task list). `needs` sets the
   moved task's own needs, and may only drop the moved task from other tasks' needs. `steps` (optional) replace the
   task's steps, with the same rules as in 1. Nothing else changes.
4. A note, when no route can do it: `{"kind": "bug", "task": "<id>", "note": "..."}` for a real co-op bug (a door,
   script or objective that works in single player but not here, a desync, the guest unable to do what the host can:
   with the evidence, run folder and log lines), or `{"kind": "needs_person", "task": "<id>", "note": "..."}` for a
   limit of the bots (something they cannot do on foot) or a wrong task. Say exactly what blocks it.

## Never (the checks refuse it, and the review fails it)
- A teleport, noclip or cheat: no `jump`, `fire` or `skip` steps, no `fallback`, no `setup`, no `setviewpos`,
  `noclip`, `god`, `give`, `notarget`, `use <targetname>`, `coop_skiplevel`, `devmap`. Console steps send only
  `bot_goto`, `bot_look`, `bot_tap`, `bot_stop`, `bot_weapon`, `bot_ride`, `bot_fight`, `bot_dump`.
- Dropping or loosening the task's own `until` checks: they say the task is done. Copy each `until` object of the
  task's current steps verbatim (byte for byte) into your steps, or the checks refuse the answer.
- `checkpoint` steps (a later RESUME teleports back to them), and `exit` steps unless the task already had one.
- Changing any other task's steps, C++ code, `tools/bot` files, routes, or anything outside your working directory.
- Building, installing, or starting the game yourself.

## Trying your answer
- `python3 ~/jedi-coop/tools/bot/reciperunner.py try <your working directory>` runs the draft
  route up to the end of your task, headless, with your answer in it, exactly as the proof does (give the Bash call a
  600000 ms timeout). It prints PASSED or FAILED, why, the task's status and the task's events, and the run folder
  (events.jsonl, host.log, guest.log). The proof passes when the task ends done and no SHORTCUT, PLANNED JUMP or
  RESUME event happens during its steps. A goto with `"noshortcut": true` fails instead of teleporting; a use or exit
  step may still teleport when the walk is stuck (a SHORTCUT event), which fails the proof.
- The proof is also invalid when a task your task depends on (its `needs`, directly or through theirs; for a reorder
  also the task you move it after) was done by a shortcut in that run: "proof invalid: prerequisite tN was
  teleported". Your task then starts where a teleport put the bots, so passing it proves nothing. Do not work around
  it in your task's steps: if the prerequisite cannot be done on foot, end with a note that names it.
- A try waits while another helper's game run holds the Mac's shared run lock (only one helper pair plays at a
  time); the waiting is not your run's time.
- If a try prints "busy", another helper's run holds the lock: wait a few minutes (`sleep 120`) and try again.
- Run `try` at least once on your final answer.json before you end. Try, read the events and logs, fix, try again. Stop when one try passes twice in a row, or when you know it cannot
  pass (then write a note). One try at a time; never start the supervisor any other way.

## Ending
End your last message with one line: what you wrote and why.
