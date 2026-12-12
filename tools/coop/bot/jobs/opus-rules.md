# Rules for an unattended Opus unstick job (read all)

You are fixing one **stuck spot** of the co-op test bots: a place where a bot cannot walk on to the next point and
the local moves (jump, crouch, drop, ride, use, back up, give up a link, wait, let the partner go first) failed in
several runs. Nobody is watching; your change goes live only after script checks, a proof run the autopilot makes
itself, and an automatic Fable review.

Nobody answers questions in this job: do not ask, do not wait for approval, and skip any step of a skill that needs
a person (brainstorming with the user, plan approval). The rules below are your approved plan: decide and go on.
Find the cause in the code and the logs first (systematic debugging), then fix it.

## The project
- A 2-player co-op fork of Jedi Outcast single player (xhn11/OpenJK), tested by two headless bots (host and guest).
  `~/jedi-coop/tools/bot/README.md` explains the supervisor, run folders and state files.
- You work in your own git worktree (your current directory), on your own branch. It is already built:
  `build/` (Ninja, Release, CoopTests on) and installed in `install/`.

## What you may change (anything else fails the job)
- `codeJK2/game/g_coop_bot*.cpp` and `codeJK2/game/g_coop_bot*.h` (the bot: steering, planning, links, look-ahead)
- `code/coop/coop_move*` (the pure movement rules)
- `tests/coop/test_move*.cpp` (their unit tests)
Not the co-op engine (snapshots, replicas, scripts, saves), not `tools/bot/` (live Python, not in git), not routes.
If the real fix needs something outside this list, change nothing and say so in your last message, with why.

## Anti-goals: a change that does any of these fails, even if the bot then "arrives"
- teleporting the bot (setviewpos, setting its origin), a shortcut, or a planned jump step;
- a wider arrival radius, or arriving "near enough" more loosely;
- a looser route check, or skipping the walk.
The fix must make the bot **walk** (run, crouch, jump, drop, ride) to the goal.

## Building and checking
- Build: `cmake --build build` (or `ninja -C build`). Install: `cmake --install build --prefix install`, then ALWAYS
  `codesign --force --deep -s - install/JediOutcast/openjo_sp.arm64.app`.
- Never install anywhere else: never into `~/jedi-coop/bot-app` or `~/jedi-coop/wt/bot` (the unattended fleet
  runs from them).
- Unit tests: `build/CoopTests` (all of them run; the move_* and bot tests must pass).
- Game runs only through the supervisor, headless:
  `python3 ~/jedi-coop/tools/bot/supervisor.py --map <map> --route <route file> --port <PORT>
  --max-minutes 8 --app <this worktree>/install/JediOutcast/openjo_sp.arm64.app`
  - use only the port given in your brief; your BOT_STATE_DIR is already set in your environment;
  - the proof route of this spot is given in your brief: it puts the bot where it was 10 s before the stuck and
    walks it to the goal with no shortcut. It passes when the map result says "the route ended without leaving
    the map" and no SHORTCUT event and only the one start PLANNED JUMP appear in the run's events.jsonl;
  - never start the game binary yourself, never open a window, never kill anything by name; one run at a time.

## Ending
- Commit on your branch: `bot: <what is true now>` plus a short body (cause, fix, evidence: the run folder of your
  proof run) plus `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Never push, never merge.
- End your last message with one line: what you changed and why.
