"""The rules of a level recipe job: pure functions, no processes and no files (reciperunner.py does the work).

A level task that keeps failing (RUN_FAILS runs, or a planner answer of needs_person) gets one Opus job. Opus writes
either (a) replacement or extra route steps for that task (a patch to tools/bot/tasks/<map>.route.json, by task id),
or (b) a recipe of planner menu actions (seeded into the planner memory, which replays it as remembered actions), or a
bug / needs-person note. Nothing goes live before two headless proof runs pass the task on foot and a Fable review
says merge.

Limits, as for the fix jobs (jobs.py): one open job per (map, task), SPOT_LIMIT spent jobs per (map, task) ever,
the brake (BRAKE spent jobs in a row that put nothing live set the hold), and the hold itself
(bot-state/planner/recipes-day.json "hold", which only a person removes).
"""
import json
import re

import jobs
import planner

RUN_FAILS = 3           # runs in which a task failed before a job starts
SPOT_LIMIT = 2          # spent jobs per (map, task), ever: a loop guard
BRAKE = 3               # spent jobs in a row that put nothing live: the hold
OPEN = ("queued", "running", "proving", "review")
# the dashboard status of a task's recipe job (bot-state/tasks/<map>.recipes.json)
STATUSES = OPEN + ("live", "failed", "needs person", "not reproducible")
KINDS = ("route", "recipe", "reorder", "bug", "needs_person")

STEP_DO = ("goto", "use", "wait", "ride", "console", "exit")   # no checkpoint: a later RESUME would teleport
STEP_FIELDS = {"do", "who", "at", "look", "radius", "timeout", "text", "task", "optional", "until", "until_timeout",
               "after", "seconds", "cmd", "mover", "off", "noshortcut", "load", "name"}
UNTIL_TYPES = ("camera_on", "camera_off", "objective", "enemies_dead", "map", "ent", "door")
CONSOLE_OK = ("bot_goto", "bot_look", "bot_tap", "bot_stop", "bot_weapon", "bot_ride", "bot_fight", "bot_dump")
WHO = ("both", "host", "guest", "alt")
RECIPE_ACTIONS = ("goto", "use", "ride", "wait", "swap")
# a shortcut in the proof's task window: a teleport, a fired targetname, a planned jump, a resume from a checkpoint
NOT_ON_FOOT = ("SHORTCUT", "PLANNED JUMP", "RESUME")


# ------------------------------------------------------------------ the trigger

def note_run(ledger, progress):
    """Keeps the progress file's last run (bot-state/tasks/<map>.json "last") in the ledger {run: {task: status}}:
    the progress file itself keeps only the last run and the best status, so failures are counted here."""
    last = (progress or {}).get("last") or {}
    run = last.get("run")
    if not run:
        return ledger
    ledger = dict(ledger or {})
    ledger[run] = {i["id"]: i.get("status") for i in last.get("items", []) if isinstance(i, dict) and i.get("id")}
    return ledger


def fail_runs(task_id, ledger=None, memory=None, since=None):
    """The runs in which the task failed: the ledger's (status failed or skipped at the run's end or last look) and the planner
    memory's (an action for this task that did not work). since: only runs whose id sorts after it (a run id starts
    with its start time, YYYYMMDD-HHMMSS)."""
    # skipped: a shortcut got the task's last step there, or the planner gave it up: not done on foot either
    runs = {run for run, items in (ledger or {}).items() if (items or {}).get(task_id) in ("failed", "skipped")}
    for key, case in (memory or {}).items():
        if str(key).split("|")[0] != task_id or not isinstance(case, dict):
            continue
        runs |= {h.get("run") for h in case.get("history", []) if not h.get("ok") and h.get("run")}
    runs.discard(None)
    if since:
        runs = {r for r in runs if str(r) > since}
    return sorted(runs)


def needs_person(rows, mapname, task_id, since=None):
    """The planner decisions (decisions.jsonl rows) for this task that answered needs_person."""
    return [r for r in rows or [] if r.get("map") == mapname and r.get("task") == task_id
            and (r.get("action") == "needs_person" or r.get("outcome") == "needs a person")
            and (not since or str(r.get("run") or r.get("at") or "") > since)]


def stamp(text):
    """'2026-12-08 12:22:02' -> '20261208-122202' (sorts with run ids)."""
    return re.sub(r"[^0-9]", "", text or "")[:8] + "-" + re.sub(r"[^0-9]", "", text or "")[8:14] if text else ""


def task_jobs(all_jobs, mapname, task_id):
    """The jobs of one (map, task), oldest first. Compared by map and task, never by a spot key."""
    return sorted((j for j in (all_jobs or {}).values() if j.get("map") == mapname and j.get("task") == task_id),
                  key=lambda j: j.get("started") or "")


def spent(job):
    """A job counts against the limits unless Claude never ran it (unavailable) or nothing was reproduced."""
    return job.get("spent", job.get("state") not in ("not reproducible",) + OPEN)


def is_open(job):
    return job.get("state") in OPEN and not job.get("ended")


def trigger(mapname, task_id, ledger=None, memory=None, rows=None, all_jobs=None):
    """Why a recipe job should start for this task now, or None. Not while one is open, not after SPOT_LIMIT spent
    jobs, and only on evidence newer than the last job's end."""
    mine = task_jobs(all_jobs, mapname, task_id)
    if any(is_open(j) for j in mine):
        return None
    if sum(1 for j in mine if spent(j)) >= SPOT_LIMIT:
        return None
    since = max((stamp(j.get("ended") or j.get("started")) for j in mine), default=None)
    runs = fail_runs(task_id, ledger, memory, since)
    if len(runs) >= RUN_FAILS:
        return f"failed in {len(runs)} runs ({', '.join(runs[-RUN_FAILS:])})"
    asked = needs_person(rows, mapname, task_id, since)
    if asked:
        last = asked[-1]
        return f"the planner answered needs_person (run {last.get('run')}: {(last.get('reason') or (last.get('plan') or {}).get('note') or '')[:120]})"
    return None


def candidates(mapname, tasks_doc, ledger=None, memory=None, rows=None, all_jobs=None):
    """[(task id, why)] in the task list's order."""
    out = []
    for t in (tasks_doc or {}).get("tasks", []):
        tid = t.get("id") if isinstance(t, dict) else None
        why = tid and trigger(mapname, tid, ledger, memory, rows, all_jobs)
        if why:
            out.append((tid, why))
    return out


def brake(all_jobs, counted=()):
    """The ids of the last BRAKE ended, spent jobs not counted before when none of them went live, else None."""
    done = sorted((j for j in (all_jobs or {}).values() if j.get("ended") and j.get("id") not in set(counted or ())
                   and spent(j)), key=lambda j: j.get("started") or "")
    last = done[-BRAKE:]
    if len(last) == BRAKE and all(j.get("state") != "live" for j in last):
        return [j["id"] for j in last]
    return None


def can_start(day, now):
    """The fix jobs' rule on recipes-day.json: no hold (only a person removes it), no pause running."""
    return jobs.can_start(day, now)


def job_id(mapname, task_id, taken=()):
    base = re.sub(r"[^A-Za-z0-9_-]", "-", f"{mapname}-{task_id}")
    n = 1
    while (base if n == 1 else f"{base}-{n}") in set(taken or ()):
        n += 1
    return base if n == 1 else f"{base}-{n}"


# ------------------------------------------------------------------ the route patch

def task_steps(route, task_id):
    """The indices of the route steps that carry this task."""
    return [i for i, s in enumerate((route or {}).get("steps", [])) if isinstance(s, dict) and s.get("task") == task_id]


def _strings(value):
    if isinstance(value, str):
        yield value
    elif isinstance(value, dict):
        for v in value.values():
            yield from _strings(v)
    elif isinstance(value, (list, tuple)):
        for v in value:
            yield from _strings(v)


def _point(value):
    return isinstance(value, (list, tuple)) and len(value) == 3 and all(isinstance(c, (int, float)) for c in value)


def validate_steps(steps, task_id, old_steps=()):
    """The patch's problems ([] when it may be proved). Every step must be one a player does: no jump, fire or skip
    step, no fallback, no cheat in a console command (only the bot_* commands), no teleport words anywhere, and the
    task's own until checks may not be dropped or loosened."""
    errors = []
    if not isinstance(steps, list) or not steps:
        return ["steps must be a non-empty list"]
    for n, step in enumerate(steps, 1):
        where = f"step {n}"
        if not isinstance(step, dict):
            errors.append(f"{where} is not an object")
            continue
        do = step.get("do")
        if do not in STEP_DO:
            errors.append(f"{where}: do '{do}' is not allowed (only {', '.join(STEP_DO)}; jump, fire and skip are "
                          "shortcuts)")
        extra = set(step) - STEP_FIELDS
        if "fallback" in step or "target" in step or "setup" in step:
            errors.append(f"{where}: fallback, target and setup fire things directly (shortcuts): not allowed")
        elif extra:
            errors.append(f"{where}: unknown fields {sorted(extra)}")
        if step.get("task", task_id) != task_id:
            errors.append(f"{where}: carries task {step.get('task')}, not {task_id}: only this task's steps may change")
        if step.get("who", "both") not in WHO:
            errors.append(f"{where}: who must be one of {', '.join(WHO)}")
        for field in ("at", "look", "off"):
            if field in step and not _point(step[field]):
                errors.append(f"{where}: {field} must be [x, y, z]")
        if do in ("goto", "use", "exit") and not _point(step.get("at")):
            errors.append(f"{where}: {do} needs at [x, y, z]")
        if do == "ride" and (not step.get("mover") or not _point(step.get("off"))):
            errors.append(f"{where}: ride needs mover and off")
        if do == "wait" and "seconds" not in step and not isinstance(step.get("until"), dict):
            errors.append(f"{where}: wait needs seconds or until")
        if "seconds" in step and not (isinstance(step["seconds"], (int, float)) and 0 < step["seconds"] <= 120):
            errors.append(f"{where}: seconds must be 0 to 120")
        until = step.get("until")
        if until is not None and (not isinstance(until, dict) or until.get("type") not in UNTIL_TYPES):
            errors.append(f"{where}: until type must be one of {', '.join(UNTIL_TYPES)}")
        if do == "console":
            cmd = str(step.get("cmd") or "").strip()
            words = [part.strip().split()[0] for part in re.split(r"[;\n]", cmd) if part.strip()]
            if not words or any(w not in CONSOLE_OK for w in words):
                errors.append(f"{where}: console may only send {', '.join(CONSOLE_OK)}: '{cmd}'")
        for text in _strings({k: v for k, v in step.items() if k != "text"}):
            if planner.FORBIDDEN.search(text) or re.search(r"\bnoclip|setviewpos|coop_skiplevel", text, re.I):
                errors.append(f"{where}: '{text}' is a teleport, noclip or cheat")
    if any(isinstance(s, dict) and s.get("do") == "exit" for s in steps) and \
            not any(isinstance(s, dict) and s.get("do") == "exit" for s in old_steps or []):
        errors.append("an exit step counts as done when the map changes: only where the task already had one")
    old_untils = [json.dumps(s["until"], sort_keys=True) for s in old_steps or [] if isinstance(s, dict) and s.get("until")]
    new_untils = {json.dumps(s["until"], sort_keys=True) for s in steps if isinstance(s, dict) and s.get("until")}
    lost = [u for u in old_untils if u not in new_untils]
    if lost:
        errors.append(f"the task's until checks must stay (they say the task is done): missing {', '.join(lost)}")
    return errors


def apply_patch(route, task_id, steps, after_task=None):
    """The route with the task's steps replaced by `steps` (each given "task": task_id), where its first step was.
    A task without steps: after the last step of after_task, else at the end. Returns (route, first, last) with the
    indices of the new steps."""
    out = json.loads(json.dumps(route or {}))
    old = out.get("steps", [])
    new = [dict(s, task=task_id) for s in steps]
    where = task_steps(out, task_id)
    if where:
        at = where[0]
        kept = [s for i, s in enumerate(old) if i not in set(where)]
        out["steps"] = kept[:at] + new + kept[at:]
    else:
        after = task_steps(out, after_task) if after_task else []
        at = after[-1] + 1 if after else len(old)
        out["steps"] = old[:at] + new + old[at:]
    return out, at, at + len(new) - 1


def apply_reorder(route, doc, task_id, after, steps=None, needs=None):
    """The task moved after `after`: in the route its steps (or `steps`, each given "task": task_id) go after the
    last step of `after`; in the task list (doc) its entry goes after `after`'s, and `needs` ({task: [ids]}) replaces
    those tasks' needs. Returns (route, doc, first, last) with the indices of the moved steps."""
    out = json.loads(json.dumps(route or {}))
    old = [s for s in out.get("steps", []) if isinstance(s, dict) and s.get("task") == task_id]
    new = [dict(s, task=task_id) for s in (steps if steps else old)]
    kept = [s for s in out.get("steps", []) if not (isinstance(s, dict) and s.get("task") == task_id)]
    where = task_steps({"steps": kept}, after)
    if not where:
        raise ValueError(f"the route has no step for task {after}")
    at = where[-1] + 1
    out["steps"] = kept[:at] + new + kept[at:]
    tasks_doc = json.loads(json.dumps(doc or {}))
    if tasks_doc.get("tasks"):
        moved = [t for t in tasks_doc["tasks"] if isinstance(t, dict) and t.get("id") == task_id]
        rest = [t for t in tasks_doc["tasks"] if not (isinstance(t, dict) and t.get("id") == task_id)]
        pos = next((i for i, t in enumerate(rest) if isinstance(t, dict) and t.get("id") == after), len(rest) - 1)
        tasks_doc["tasks"] = rest[:pos + 1] + moved + rest[pos + 1:]
        for t in tasks_doc["tasks"]:
            if isinstance(t, dict) and t.get("id") in (needs or {}):
                t["needs"] = list(needs[t["id"]])
    return out, tasks_doc, at, at + len(new) - 1


def validate_reorder(answer, doc, route):
    """The reorder's problems ([] when it may be proved). It moves one task after another and changes only the needs
    of the tasks involved: the moved task's own (any other task ids), and the others' only by dropping the moved
    task. Its steps, if given, pass validate_steps against the task's current steps."""
    errors = []
    task_id, after = answer.get("task"), answer.get("after")
    ids = [t.get("id") for t in (doc or {}).get("tasks", []) if isinstance(t, dict)]
    if task_id not in ids or after not in ids or task_id == after:
        return [f"task and after must be two different tasks of the list ({task_id!r}, {after!r})"]
    if not task_steps(route, after):
        errors.append(f"the route has no step for {after} to move {task_id} after")
    old = [s for s in (route or {}).get("steps", []) if isinstance(s, dict) and s.get("task") == task_id]
    if answer.get("steps"):
        errors += validate_steps(answer["steps"], task_id, old)
    elif not old:
        errors.append(f"{task_id} has no steps to move: give steps")
    extra = set(answer) - {"kind", "task", "after", "steps", "needs", "note"}
    if extra:
        errors.append(f"unknown fields {sorted(extra)}")
    needs = answer.get("needs") or {}
    if not isinstance(needs, dict):
        return errors + ["needs must be {task: [ids]}"]
    by_id = {t.get("id"): t for t in doc.get("tasks", []) if isinstance(t, dict)}
    for tid, lst in needs.items():
        if tid not in by_id or not isinstance(lst, list) or any(x not in by_id or x == tid for x in lst):
            errors.append(f"needs of {tid}: unknown task ids in {lst}")
            continue
        if tid != task_id and sorted(lst) != sorted(x for x in by_id[tid].get("needs") or [] if x != task_id):
            errors.append(f"needs of {tid}: only {task_id} may be dropped from them")
    if not errors:
        # no task may come before the moved task and still need it (move the two together instead)
        _, new_doc, _, _ = apply_reorder(route, doc, task_id, after, answer.get("steps"), needs)
        order = [t.get("id") for t in new_doc.get("tasks", []) if isinstance(t, dict)]
        early = [t.get("id") for t in new_doc["tasks"][:order.index(task_id)]
                 if isinstance(t, dict) and task_id in (t.get("needs") or [])]
        if early:
            errors.append(f"{', '.join(early)} would come before {task_id} and still need it")
    return errors


def proof_route(route, task_id, dump=None):
    """The route up to the task's last step (the proof needs no more), with a bot_dump of the host's entities just
    before the task when dump (a file path) is given. (route, first, last) as apply_patch."""
    where = task_steps(route, task_id)
    if not where:
        raise ValueError(f"the route has no step for task {task_id}")
    out = json.loads(json.dumps(route))
    steps = out["steps"][:where[-1] + 1]
    first, last = where[0], where[-1]
    if dump:
        steps.insert(first, {"do": "console", "who": "host", "cmd": f"bot_dump {dump}", "after": 1.0,
                             "text": "recipe proof: the entities before the task"})
        first, last = first + 1, last + 1
    out["steps"] = steps
    return out, first, last


def same_task(a, b):
    """The task still means the same: its title, kind and entity are unchanged (taskgen may regenerate the list)."""
    if not a or not b:
        return False
    keys = ("title", "kind")
    ent = ("classname", "targetname", "index")
    return all(a.get(k) == b.get(k) for k in keys) and all((a.get("ent") or {}).get(k) == (b.get("ent") or {}).get(k)
                                                          for k in ent)


# ------------------------------------------------------------------ the planner recipe

def validate_recipe(actions, ent_nums=None):
    """A recipe: planner menu answers, as the model writes them ({"action", "target", "who", "seconds", "off"}).
    Only goto, use, ride, wait and swap; entities as #number (in the dump when ent_nums is given); no cheats."""
    errors = []
    if not isinstance(actions, list) or not actions:
        return ["actions must be a non-empty list"]
    for n, a in enumerate(actions, 1):
        where = f"action {n}"
        if not isinstance(a, dict):
            errors.append(f"{where} is not an object")
            continue
        if a.get("action") not in RECIPE_ACTIONS:
            errors.append(f"{where}: action must be one of {', '.join(RECIPE_ACTIONS)}")
        extra = set(a) - {"action", "target", "who", "seconds", "off", "reason"}
        if extra:
            errors.append(f"{where}: unknown fields {sorted(extra)}")
        for field, value in a.items():
            if field != "reason" and planner.FORBIDDEN.search(str(value)):
                errors.append(f"{where}: '{value}' is a teleport, noclip or cheat")
        if a.get("action") in ("use", "ride"):
            num = planner._ent_ref(a.get("target"))
            if num is None:
                errors.append(f"{where}: {a.get('action')} needs target '#number'")
            elif ent_nums is not None and num not in ent_nums:
                errors.append(f"{where}: entity #{num} is not in the dump")
    return errors


def sig_of(answer):
    """The planner's signature of a recipe answer, as validate() would make it for an entity or a wait."""
    action = answer.get("action")
    target = answer.get("target")
    num = planner._ent_ref(target)
    if action in ("use", "ride") and num is not None:
        return f"{action} #{num}"
    if action == "goto" and num is not None:
        return f"goto #{num}"       # validate() makes a 64-unit cell signature; the answer is what is replayed
    if action == "wait":
        m = re.match(r"\s*(objective|door)\s*#?\s*(\d+)", str(target or ""), re.I)
        if m:
            return f"wait {m.group(1).lower()} {m.group(2)}"
        return f"wait {int(float(answer.get('seconds') or target or 0))}"
    if action == "goto":
        point = planner._xyz(target)
        return "goto " + planner._p([round(c / 64) * 64 for c in point]) if point else "goto ?"
    return str(action)


def seed_memory(memory, task_id, keys, actions, job):
    """The recipe into the planner memory (bot-state/planner/<map>.json): for each key of this task (the situations
    seen), each action with an ok count above every other action's, the first highest, so remembered() replays them in
    order. Keeps the memory's shape: {key: {"actions": {sig: {"ok", "fail", "answer"}}, "history": [...]}}."""
    out = json.loads(json.dumps(memory or {}))
    keys = [k for k in keys if str(k).split("|")[0] == task_id] or [f"{task_id}|recipe"]
    for key in keys:
        case = out.setdefault(key, {"actions": {}, "history": []})
        top = max([c.get("ok", 0) - c.get("fail", 0) for c in case["actions"].values()] + [0])
        for n, answer in enumerate(actions):
            count = case["actions"].setdefault(sig_of(answer), {"ok": 0, "fail": 0})
            count["ok"] = count.get("fail", 0) + top + len(actions) - n
            count["answer"] = {k: v for k, v in answer.items() if k != "reason"}
            count["recipe"] = job
    return out


# ------------------------------------------------------------------ the proof

def window(texts, first, last, total):
    """The events of the task's steps: from "step first+1/total" to the next step's start or the end of the map."""
    start = f"step {first + 1}/{total}:"
    stop = f"step {last + 2}/{total}:"
    out, inside = [], False
    for text in texts or []:
        if text.startswith(start):
            inside = True
        elif inside and (text.startswith(stop) or text.startswith("map ")):
            break
        if inside:
            out.append(text)
    return out


def prerequisites(doc, task_id, extra=()):
    """Every task the task depends on through its needs, directly or through theirs (and `extra`'s, for a reorder:
    the task it is moved after), nearest first."""
    by_id = {t.get("id"): t for t in (doc or {}).get("tasks", []) if isinstance(t, dict)}
    out, todo = [], list((by_id.get(task_id) or {}).get("needs") or []) + list(extra)
    while todo:
        tid = todo.pop(0)
        if tid in out or tid == task_id or tid not in by_id:
            continue
        out.append(tid)
        todo += list(by_id[tid].get("needs") or [])
    return out


def teleported_prerequisite(route, texts, statuses, prereqs):
    """The first prerequisite a shortcut helped in this run (skipped in the progress, or a SHORTCUT, PLANNED JUMP
    or RESUME during its own steps), in route order, else None."""
    steps = (route or {}).get("steps", [])
    order = {tid: min(task_steps(route, tid) or [len(steps)]) for tid in prereqs}
    for tid in sorted(prereqs, key=lambda t: order[t]):
        if (statuses or {}).get(tid) == "skipped":
            return tid
        where = task_steps(route, tid)
        if where and any(t.startswith(NOT_ON_FOOT) for t in window(texts, where[0], where[-1], len(steps))):
            return tid
    return None


def proof_passed(texts, status, first, last, total, route=None, statuses=None, prereqs=()):
    """(passed, why). Passed: the task is done in the proof's progress file and its window holds no shortcut, planned
    jump or resume (a step's until is met even after a teleport, and use and exit steps may take a shortcut). Invalid
    when a prerequisite (prerequisites()) was done by a shortcut in the run: the task then starts where a teleport put
    the bots."""
    bad = teleported_prerequisite(route, texts, statuses, prereqs) if prereqs else None
    if bad:
        return False, f"proof invalid: prerequisite {bad} was teleported"
    events = window(texts, first, last, total)
    if not events:
        return False, "the run never reached the task's first step"
    bad = [t for t in events if t.startswith(NOT_ON_FOOT)]
    if bad:
        return False, "not on foot: " + bad[0][:160]
    if status != "done":
        return False, f"the task ended {status or 'without a status'}"
    return True, "the task was done on foot"


def verdict(text):
    """"merge" (goes live) or "do not merge", from the review's last VERDICT: line (jobs.verdict)."""
    return jobs.verdict(text)


def parse_answer(text):
    """Opus's answer.json: (answer, None) or (None, why)."""
    try:
        answer = json.loads(text)
    except (TypeError, ValueError) as error:
        return None, f"answer.json is not JSON: {error}"
    if not isinstance(answer, dict) or answer.get("kind") not in KINDS:
        return None, f"answer.json needs kind, one of {', '.join(KINDS)}"
    return answer, None
