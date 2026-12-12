# Review of an unattended level recipe (read only)

An unattended Opus job wrote route steps (or a planner recipe) for one level task of the co-op test bots. If you say
merge, it goes live at once: it is written into `tools/bot/tasks/<map>.route.json` (or the planner's memory), and the
unattended bots play it with nobody watching. Be strict.

The job's goal: the two bots (host and guest) do this task **as a player would, on foot**. The script checks already
passed: only steps of this task changed, no jump/fire/skip step, no fallback or setup, console commands only `bot_*`,
the task's own until checks kept. Two headless proof runs each ended with the task done and no SHORTCUT, PLANNED JUMP
or RESUME event during its steps.

## Anti-goals: any of these is a "do not merge"
- a teleport, noclip, cheat, or firing a targetname instead of pressing the real switch, in any form;
- steps that make the task count as done without doing it (an until that holds anyway, a wait for something that
  would happen without the bots, a check of the wrong entity or objective);
- a proof that passed by luck: timings or positions so tight that a normal run will miss them; steps that only work
  because of where an earlier shortcut put the bots;
- steps unrelated to getting this task done (what a player needs on the way to it, such as killing the guards or
  pressing the switch that unlocks its door, is fine), or steps that break the route after it (bots left in a place
  the next steps cannot walk on from);
- a note that hides a real co-op bug behind a work-around: the route must not step around a door or script that
  works in single player but not in co-op.

For a reorder (the task moved after another task, needs adjusted): check that the new place is the one a player
reaches the task from, that no other task now depends on something done after it, and that the tasks between the old
and the new place can really be done before it (not only by an earlier teleport).

## What to write
Findings ranked by severity (Critical, Important, Minor), each with the step and why it matters. Check the steps
against the entities (`input/ents.jsonl`: real positions, then the waypoints), the walkthrough (`input/walkthrough.md`)
and the proof runs' events (`proof1/`, `proof2/`: each state folder's live.json names its run folder). Then the last line, exactly one of:

VERDICT: merge
VERDICT: do not merge

followed by nothing else ("merge" here means: goes live). Say merge only if there is no Critical or Important finding.
