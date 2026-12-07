# Getting stuck bots moving: a local model first, then Sonnet

## Why

The bots test the co-op by playing the campaign unattended. When a bot cannot walk to the next point of its route,
the supervisor today jumps once, sends the goal again, and then teleports the bot there ("shortcut"). A shortcut keeps
the test going, but nobody learns why the bot was stuck, the same spot is teleported past on every run, and the
campaign is never finished on foot.

The user wants the bots to get better on their own, also after the user's Claude tokens run out:

- **First, a local model** picks the bot's next move when it is stuck. It is free and keeps working with no tokens.
- **Then Sonnet**, when the local moves keep failing at the same spot, changes the bot's logic, and the change goes
  live after an automatic Fable review.

Game-playing models that work from screen pixels (NitroGen and similar) were looked at and ruled out: the bots run
headless and play from map data, so there is no screen to look at, and those models need an NVIDIA GPU.

## Decisions the user made

- Sonnet may change the bot's code in its own branch. It must show the stuck spot passed on foot, then Fable reviews
  automatically. The change is merged and goes live only if Fable says merge. ("Code + auto review")
- Sonnet is not limited by money or a daily count. It runs here, through the `claude` command logged in to the user's
  account, and uses the user's tokens (not an API key).
- The local model: start with SemIf's Qwen3.5-4B (already loaded, no extra memory), measure it, and switch to a bigger
  model (Qwen3.6-27B, about 17 GB) only if the 4B is weak.
- Order: the local model first, then Sonnet.

## Goals

1. A stuck bot tries sensible moves before any teleport, and a move that worked at a spot is reused there next time.
2. Spots the local moves cannot solve reach Sonnet with everything needed to fix them, without a person.
3. Every attempt, local or Sonnet, is recorded, so the dashboard shows which spots are solved, by what, and what it
   cost.
4. The numbers show whether the 4B model is good enough.

## Non-goals

- No screen images and no vision models.
- Sonnet does not touch the co-op engine code (snapshots, replicas, scripts, saves). Crashes and desyncs stay in the
  normal bug path, which a person-driven session handles.
- No pushing to any remote, ever.
- No training or fine-tuning of the local model.

## Anti-goals: these would make it a failure even if it "works"

- A "fix" that passes by teleporting, adding a shortcut step, widening the arrival radius, or loosening a route's
  checks. The fix must make the bot walk there.
- A bad automatic merge spoiling the unattended runs with nobody noticing.
- Jobs spent again and again on the same spot.
- The local model slowing every run down: it is asked only when a bot is stuck, never every tick.

## How it works

### 1. Stuck cases

A **stuck case** is a bot that fails to reach a route point after the existing single retry (jump plus goto again)
while following a route. Its **spot** is the map plus the bot's position rounded to a 64-unit grid, plus the goal
rounded the same way. Roaming keeps today's behaviour (a roam just picks another point) but still records the case,
so roam stucks feed the counts too.

Cases are kept in `bot-state/unstick/<map>.json`, shared by all pairs and runs (locked like the nav memory).

### 2. The local step (inside the run)

When a case starts, the supervisor:

1. **Checks memory.** If a move has worked at this spot before, it tries that move first, without asking any model.
2. **Otherwise asks the local model.** It builds a short text: where the bot is and wants to go, what the look-ahead
   says is in the way (plan 2's probe words: a wall, a ledge, a low ceiling, a gap, a door with its reason), the
   heights involved, nearby lifts, doors and links, and the moves already tried here. It asks SemIf through the
   existing `decide()` with a fixed list of moves.
3. **Runs the chosen move as a script** and checks it: the move worked if the bot arrives, or gets at least 48 units
   closer to the goal, within 8 seconds.

At most 3 moves per case. Then the run falls back to today's shortcut, so a run is never held up.

**The moves** (each is a short script of existing bot commands, mostly from plan 2):

- jump toward the goal
- crouch and walk on
- walk off the ledge (drop)
- ride the nearest lift (`bot_ride`)
- press use (a button, panel or door in front)
- back up 64 units and walk again
- give up this link and plan around it (plan 2's link memory)
- wait 5 seconds (a door, a lift or the partner may be on the way)
- let the partner go first

**Model versus no model.** Every 5th case uses a fixed coded order of moves instead of the model. This is the
control: the model earns its place only if it gets bots unstuck more often than the coded order. `decisions.jsonl`
already logs the question, the choice and the probabilities; each record also gets the outcome.

**Switching models.** After 50 decisions by the model, the numbers are compared. If the model's unstuck rate is not
clearly above the control's, the dashboard says "the local model is weak", and the switch to Qwen3.6-27B is put to
the user with the numbers. That switch needs an Ollama update, a 17 GB download, and the fleet reduced to one pair
while the model runs, so it is not automatic.

### 3. The Sonnet step (outside the runs)

A spot becomes a **Sonnet case** when the local moves failed there in at least 3 different runs, or when every move
on the list has failed there.

The supervisor writes the case to `bot-state/unstick/cases/<id>.json`:
- the spot;
- the moves tried and their outcomes;
- the bot state at each stuck;
- the log lines around it;
- the run folders.

The autopilot runs Sonnet jobs, one at a time, alongside the fleet:

1. **No spending limit.** Jobs run one at a time, as long as there are cases. At most 2 jobs per spot, ever, so one
   spot cannot loop; after that the spot is marked "needs a person". If Claude is unavailable (tokens used up, or no
   network), the job waits an hour and the case stays open.
2. **Work.** A fresh worktree from `bot`, branch `unstick/<id>`. The job is
   `claude -p --model sonnet` (the user's login, no API key), given a brief containing:
   - the case file;
   - the rules in `fix-rules.md` (headless only, kill by pid, ports from a range kept for jobs);
   - the scope: bot logic and its data only:
     - `g_coop_bot*.cpp`;
     - `code/coop/coop_move*`;
     - `tools/bot/` movement and route code;
     - route and link data.

   Sonnet must leave the case's route checks, the arrival radius rules and the shortcut logic as they are. It must
   end with a headless run that walks the spot without a shortcut, and must name the run.
   - **Tools:** restricted to file reading and editing, plus Bash for building, running the supervisor and running
     tests. `git push` is refused.
3. **Check by script.** Before any review, the autopilot checks:
   - the diff touches only the allowed files;
   - it builds;
   - the affected unit tests pass;
   - the named run's log shows the bot arriving at the spot's goal with no shortcut event.

   Any failure ends the job as "failed", and the branch is kept for a person.
4. **Review.** A Fable review: `claude -p --model fable`, read only, given the diff, the case and the anti-goals
   above. It must end with a line `VERDICT: merge` or `VERDICT: do not merge`, with reasons.
5. **Merge and go live.** Only on `VERDICT: merge`:
   - the autopilot takes `bot-state/merge.lock` (person-driven sessions take the same lock when they merge);
   - it merges the branch into `bot`;
   - it builds and runs the affected tests again;
   - it refreshes `bot-app` the safe way, with its own fleet stopped first: install, sign, remove the headless copy,
     restart.

   If anything fails after the merge, the merge is reverted, and the spot and the branch are marked for a person.
6. **Record.** A journal line on the dashboard ("Sonnet fixed: Jan stuck under the kejim_post vent, by …"), and the
   case closed with the commit. If the spot comes back after a fix, it is reopened; a reopened spot is never sent to
   Sonnet again.

### 4. Dashboard

A "Stuck spots" panel:
- each spot, with its map and place;
- how often it was hit;
- its status: solved by a remembered move, by the model, by Sonnet, open, or needs a person;
- Sonnet jobs with their state;
- today's job count;
- the local model's unstuck rate against the control.

## Constraints

- Plan 2 (movement) must be merged first: this design uses its probe words, crouch, drop, jump and ride, and link
  memory.
- SemIf rule from the user: only real decisions go to the model. Anything a script can do (remembered moves, checks,
  job bookkeeping, merges) is done by script.
- Tests are headless only; never open game windows; never kill processes by name.
- Commits end with the project's Co-Authored-By line. Nothing is ever pushed.

## Settled after the builder check (Claude's calls; the user can overrule any)

1. **Sonnet's scope is C++ bot code in git only.** That means `codeJK2/game/g_coop_bot*.cpp`, `code/coop/coop_move*`
   and `tests/coop/` for their tests. `tools/bot/` is live and not in git, and `supervisor.py` holds the shortcut logic
   the anti-goals protect, so Sonnet does not edit the Python tools, routes or link data. Every safety step (worktree,
   file check, diff review, merge, revert) then works on git. A fix that needs a supervisor or route change ends as
   "needs a person", with Sonnet's explanation.
2. **The autopilot builds the proof run, not Sonnet.** The case records the bot's position 10 seconds before the
   stuck. The proof route:
   1. jumps both bots there;
   2. walks to the stuck goal with `noshortcut` and no other jump steps;
   3. passes only on arrival within the route's radius, and only with no jump or shortcut after the start.

   Before any Sonnet job, the autopilot runs this route on the current build, which costs nothing. If the bot gets
   through, the case is "not reproducible from here" and no job is spent. Campaign state the jump cannot rebuild is a
   reason for such a case.
3. **Roaming gets the local moves too.** Up to 3 moves, then the roam gives up on that point as today. This is where
   most stucks happen, so it feeds the comparison. A roam case can become a Sonnet case like a route case, and the
   proof run filters out goals that are really unreachable.
4. **A live fix is watched.** For the next 30 run-hours after a merge, the stucks per run-hour and the crashes per
   run-hour are compared with the 30 run-hours before it (the same maps where possible). If either is worse by more
   than half, the autopilot reverts the merge the same safe way, and both the spot and the fix are marked for a
   person.
5. **Merging happens in `wt/bot`, the branch everything builds from.** Its build folder `wt/bot/build` feeds
   `bot-app`. The autopilot merges only when `wt/bot` is clean and it holds `bot-state/merge.lock`; otherwise the job
   waits as "ready to merge". Person-driven sessions (Claude) take the same lock when they merge or refresh
   `bot-app`, and this plan adds that rule to the shared fix rules.
6. **Which failures open a case:**
   - **Stuck, late, or unreachable:** go to the local moves.
   - **Unreachable:** a gap in the graph. It skips the jump retry but may become a Sonnet case, because plan 2's link
     code is where such gaps are fixed.
   - **A door that stays blocked with a reason** (locked, needs a key, "something else opens it"): this stays in the
     bug path and never becomes a Sonnet case. It is a script or co-op matter.
7. **SemIf is kept running by the autopilot.** Today it was started by hand. The autopilot starts it if it isn't
   answering, and restarts it if it dies. Before the comparison counts, a check records its memory next to the
   running fleet. Decisions that fell back to the default (service away or slow) are counted apart, not as model
   decisions.

## Left to the builder

- The exact wording of the state text and of each move's description for SemIf.
- The 48-unit and 8-second success test, the 64-unit spot grid, and the "clearly above the control" margin: starting
  values, to be tuned from the logs.
- The job port range, and how the autopilot schedules jobs around the fleet.
- The dashboard panel's layout, within the existing dashboard style.
