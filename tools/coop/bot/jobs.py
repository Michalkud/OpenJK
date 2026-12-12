"""The rules of the Opus step (the unstick plan, Task 4): pure functions, no processes and no files.

A spot the local moves cannot solve (unstick.opus_case) gets an Opus job: jobrunner.py reproduces it with a proof
route, lets Opus change the C++ bot code in its own worktree, checks the change by script, runs the proof again and
has Fable review it. The autopilot merges a "ready to merge" job, watches it, and reverts it when things get worse.
"""
import datetime
import os
import re

import unstick

SPOT_LIMIT = 2          # jobs per spot, ever: a loop guard, not a budget
WATCH_HOURS = 30        # run-hours compared before and after a merge
WORSE = 1.5             # stucks or crashes per run-hour this many times the rate before: revert
ALLOWED = ("codeJK2/game/g_coop_bot", "code/coop/coop_move", "tests/coop/test_move")
SPENT = ("ready to merge", "failed", "merged", "reverted", "kept", "working", "checking", "reviewing")


BRAKE = 3               # spent jobs in a row that merge nothing: the hold
NO_MERGE = ("failed", "reverted")


def can_start(day, now):
    """False while a person's hold is on (day["hold"]: only a person removes it) or a pause runs (Claude was
    unavailable). There is no daily count or money cap."""
    day = day or {}
    if day.get("hold"):
        return False
    return not day.get("pause_until") or day["pause_until"] <= now


def cells(key):
    """(map, origin cell, goal cell) of a spot key "map:x,y,z>x,y,z"."""
    mapname, _, spot = (key or "").partition(":")
    origin, _, goal = spot.partition(">")
    return mapname, origin, goal


def same_spot(a, b):
    """One spot for the job limit: the same map and the same origin cell or the same goal cell (a roam's goals
    from one place, or one goal from several places, share their jobs)."""
    (ma, oa, ga), (mb, ob, gb) = cells(a), cells(b)
    return ma == mb and (oa == ob or ga == gb)


def spent_jobs(jobs, key):
    """The jobs that count against a spot: not those Claude never ran (unavailable) or that found nothing to fix."""
    return [j for j in (jobs or {}).values()
            if j.get("key") and same_spot(j["key"], key) and j.get("spent", j.get("state") in SPENT)]


def brake(jobs, counted=()):
    """The ids of the last BRAKE ended, spent jobs not counted before when none of them merged anything (all
    failed or reverted), else None. counted: the ids an earlier brake used (day["braked"])."""
    done = sorted((j for j in (jobs or {}).values() if j.get("ended") and j.get("id") not in set(counted or ())
                   and j.get("spent", j.get("state") in SPENT)), key=lambda j: j.get("started") or "")
    last = done[-BRAKE:]
    if len(last) == BRAKE and all(j.get("state") in NO_MERGE for j in last):
        return [j["id"] for j in last]
    return None


def _first_seen(case):
    stamps = [e.get("at") for e in case.get("history", []) if isinstance(e.get("at"), (int, float))]
    return case.get("firstSeen") or (min(stamps) if stamps else float("inf"))


def pick_case(stores, jobs):
    """(map, key) of the oldest Opus case whose spot has had fewer than SPOT_LIMIT jobs, never a reopened one."""
    found = []
    for mapname, cases in (stores or {}).items():
        for key, case in (cases or {}).items():
            if case.get("reopened") or not unstick.opus_case(case):
                continue
            if len(spent_jobs(jobs, key)) >= SPOT_LIMIT:
                continue
            found.append((_first_seen(case), mapname, key))
    if not found:
        return None
    _, mapname, key = min(found, key=lambda f: (f[0] if isinstance(f[0], (int, float)) else float("inf"), f[1], f[2]))
    return mapname, key


def job_id(mapname, key):
    """File- and branch-safe: kejim_post:70,10,-9>72,12,-9 gives kejim_post-70-10--9-72-12--9."""
    spot = key.split(":", 1)[1] if key.startswith(mapname + ":") else key
    return f"{mapname}-" + spot.replace(",", "-").replace(">", "-").replace(":", "-")


def proof_route(case, side):
    """The autopilot's proof: the stuck bot is put where it was 10 s before the stuck, then walks to the stuck goal
    with no shortcut. Only that bot jumps (two players put on one point would stand inside each other)."""
    return [
        {"do": "jump", "who": side, "at": case["where10s"], "text": "proof: back to where the bot was 10 s before"},
        {"do": "wait", "seconds": 2},
        {"do": "goto", "who": side, "at": case["goal"], "radius": case.get("radius", 64), "noshortcut": True,
         "timeout": 90, "text": "proof: walk to the stuck goal with no shortcut"},
    ]


def proof_passed(events, result_line):
    """True when the route was finished (the map result says the route ended, not that it stopped at a step) and
    no SHORTCUT comes at all and no PLANNED JUMP after the first one (the start)."""
    if not result_line or "stopped at step" in result_line or "route ended without leaving the map" not in result_line:
        return False
    jumps = 0
    for text in events or []:
        if text.startswith("SHORTCUT"):
            return False
        if text.startswith("PLANNED JUMP"):
            jumps += 1
            if jumps > 1:
                return False
    return jumps == 1


def reproduced(events, key, side):
    """The stuck is reproduced only by a STILL STUCK of the stuck bot in the case's own cell on its own map."""
    mapname, origin, _ = cells(key)
    return any(t.startswith(f"STILL STUCK {side} at {mapname}:{origin}>") for t in events or [])


def diff_allowed(paths):
    """The changed paths outside Opus's scope. Empty: the diff is allowed."""
    return [p for p in paths or [] if p and not p.startswith(ALLOWED)]


ANTI_GOAL = re.compile(
    r"setviewpos|TeleportPlayer|G_SetOrigin|SetClientOrigin|ArriveRadius|goalRadius\s*(?:\*=|\+=|=)|noclip"
    # a vector written into an origin: VectorCopy(src, ...origin), VectorSet(...origin, x, y, z), VectorAdd/MA into it
    # (the name must be exactly origin, currentOrigin or trBase: the bot's own lastOrigin memory is fine)
    r"|Vector(?:Copy|Add|Subtract|MA|Scale)\s*\([^;]*,\s*[\w.>\[\]-]*?(?<![A-Za-z0-9_])(?:origin|currentOrigin|trBase)\s*\)"
    r"|VectorSet\s*\(\s*[\w.>\[\]-]*?(?<![A-Za-z0-9_])(?:origin|currentOrigin|trBase)\s*,"
    # one coordinate of an origin changed: origin[2] += 8, ps.origin[0] = x (not ==)
    r"|(?<![A-Za-z0-9_])(?:origin|currentOrigin|trBase)\s*\[\s*\w+\s*\]\s*(?:[-+*/]?=)(?!=)", re.I)


def anti_goal_lines(diff):
    """Added lines of a unified diff that look like an anti-goal (a teleport, a changed arrival radius, noclip):
    the job fails on any; a person can look at a false alarm in the kept branch."""
    return [line[1:].strip() for line in (diff or "").splitlines()
            if line.startswith("+") and not line.startswith("+++") and ANTI_GOAL.search(line)]


def verdict(text):
    """"merge" or "do not merge" from the last line starting with VERDICT:, None without one. "merge" must be the
    whole value (markdown and a final full stop aside): "VERDICT: merge after ..." is not a merge. A value that
    starts with "do not merge" is one, whatever follows (a wrong reading can only keep a fix out)."""
    found = None
    for line in (text or "").splitlines():
        line = line.strip().strip("*_`#> ").strip()
        if line.upper().startswith("VERDICT:"):
            value = line[len("VERDICT:"):].strip().strip("*_`").strip().rstrip(".").strip().lower()
            found = "do not merge" if value.startswith("do not merge") else ("merge" if value == "merge" else None)
    return found


def run_start(run_dir):
    """The start time in a run folder's name (YYYYMMDD-HHMMSS-...), None when it has none."""
    name = os.path.basename(os.path.normpath(run_dir))
    try:
        return datetime.datetime.strptime(name[:15], "%Y%m%d-%H%M%S").timestamp()
    except ValueError:
        return None


def run_hours(run_dirs):
    """Run-hours: per run, the last change of its host.log minus the start in the folder's name."""
    total = 0.0
    for run_dir in run_dirs or []:
        start = run_start(run_dir)
        try:
            end = os.path.getmtime(os.path.join(run_dir, "host.log"))
        except OSError:
            continue
        if start is not None and end > start:
            total += (end - start) / 3600
    return total


def watch_verdict(before, after):
    """"wait" until WATCH_HOURS run-hours after the merge, then "revert" when stucks or crashes per run-hour exceed
    WORSE times the rate before (a zero rate before counts as 0.5 per 30 hours), else "keep"."""
    if after.get("hours", 0) < WATCH_HOURS:
        return "wait"
    for field in ("stucks", "crashes"):
        hours = before.get("hours", 0)
        rate_before = before.get(field, 0) / hours if hours > 0 and before.get(field, 0) > 0 else 0.5 / WATCH_HOURS
        if after.get(field, 0) / after["hours"] > WORSE * rate_before:
            return "revert"
    return "keep"
