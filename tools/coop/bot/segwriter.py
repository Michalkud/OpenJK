#!/usr/bin/env python3
"""Claude writes the level playbooks, one segment at a time, and every segment is proven in the game.

  segwriter.py [--map M] [--minutes 90] [--dry-run] [--claude PATH]     one job (the autopilot runs it again and again)
  segwriter.py status                                                    where every map stands

One job:
1. Pick the map: settings.json "segwriter_maps" (a list) or the campaign in order; the first that is not finished
   and not blocked.
2. Replay for free: the playbook from its first segment not passed (from the save before it). If it passes now,
   no Claude is spent; the next job goes on from there.
3. Otherwise Claude (Opus, claude -p) gets a job folder with draft.json (the playbook), brief.md (what to do, where
   the evidence is) and playbooks/README.md. In "repair" it fixes the first failing segment (it may split it); in
   "extend" it adds the next segments after the last passed one. It tries them headless itself
   (playbook.py try) and writes result.json.
4. Checks: the draft is valid and the segments before the target are unchanged.
5. Proof: PROOF_PASSES real runs from the first changed segment, each must pass every changed segment (results and
   saves are kept by content hash, so they count once live). Then the draft goes live (playbooks/<map>.json), unless
   the live playbook changed meanwhile.

Limits: one job at a time (a lock), settings "segwriter_daily_usd" (default 30) of Claude a day, and a segment that
failed SEGMENT_JOBS jobs is blocked (an alert; a person or a bot capability change must look at it).
Files: bot-state/segjobs/<job>/ (brief, draft, result, claude.out), bot-state/segjobs/day.json, blocked.json.
"""
import argparse
import copy
import oscompat
from oscompat import fcntl
import glob
import re
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import playbook as PB  # noqa: E402
from common import CAMPAIGN, ROOT, RUNS_DIR, STATE_DIR, alert, journal, locked, now, read_json, write_json  # noqa: E402

JOBS_DIR = f"{STATE_DIR}/segjobs"
DAY = f"{JOBS_DIR}/day.json"
BLOCKED = f"{JOBS_DIR}/blocked.json"
LOCK = f"{JOBS_DIR}/running"
SETTINGS = f"{STATE_DIR}/settings.json"
APP = f"{ROOT}/bot-app/JediOutcast/openjo_sp.arm64.app"
OPUS = "claude-opus-5-5"
SONNET = "claude-sonnet-5-5"
# worker k (--worker k, settings "segwriter_workers"): own ports, own live-<9+k>.json, own game lock slot, own job lock
WORKER = 0
RUN_PORT, TRY_PORT = 29950, 29940
LANE = 9                # its runs write live-9.json (the main pair has live.json)
HELD = []               # per-map locks this process holds (kept open until it ends)


def configure(worker):
    global WORKER, RUN_PORT, TRY_PORT, LANE, LOCK
    WORKER, RUN_PORT, TRY_PORT, LANE = worker, 29950 + 20 * worker, 29940 + 20 * worker, 9 + worker
    LOCK = f"{JOBS_DIR}/running" + (f"-{worker}" if worker else "")


def run_lock_path():
    """The helper game lock of this worker's slot (slot 0 is the one reciperunner and `playbook.py try` always used)."""
    return PB.RUN_LOCK if WORKER == 0 else f"{ROOT}/bot-state/helper-run{WORKER}.lock"


def take_map(mapname):
    """One worker per map: a non-blocking lock held until this process ends."""
    f = open(f"{JOBS_DIR}/map-{mapname}.lock", "a")
    try:
        fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        f.close()
        return False
    HELD.append(f)
    return True
PROOF_PASSES = 2
SEGMENT_JOBS = 4         # Claude jobs on one segment before the level is blocked: 2 Sonnet, then 2 Opus
SONNET_TRIES = 2         # failed Sonnet jobs on a segment before its jobs go to Opus
RUN_MINUTES = 25
COUNTED = {"rejected", "proof failed", "stuck", "needs_capability", "passed", "stale"}   # a job Claude really did
TIMEOUT_USD = 15.0          # charged for a job that timed out (no cost report comes back then)
UNAVAILABLE_EXIT = 75       # segwriter's exit when Claude could not run: the autopilot waits before the next job
CLAUDE_SETTINGS = json.dumps({"permissions": {"blockWritesOutsideWorkingDirectories": True}})
PATH = f"{os.path.expanduser('~')}/.local/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"


def log(text):
    print(f"[{now()}] {text}", flush=True)


def setting(name, default):
    return (read_json(SETTINGS, {}) or {}).get(name, default)


# ------------------------------------------------------------------ choosing the work

def blocked():
    return read_json(BLOCKED, {}) or {}


def map_done(mapname):
    pb = PB.load_playbook(mapname)
    if not pb or PB.validate(pb):
        return False
    passed, total, _ = PB.summary(mapname, pb)
    return passed == total and pb["segments"][-1]["done"].get("type") in PB.END_TYPES


def pick_map(only=None):
    maps = [only] if only else (setting("segwriter_maps", None) or CAMPAIGN)
    for mapname in maps:
        if mapname in blocked() or map_done(mapname):
            continue
        if not take_map(mapname):
            continue            # another worker has it
        return mapname
    return None


def pick(mapname):
    """(segment id or None, mode): "repair" the first segment not passed, "prove" one never played with this hash,
    "extend" after the last segment (None: no playbook yet), or (None, "done")."""
    pb = PB.load_playbook(mapname)
    if not pb:
        return None, "extend"
    results = read_json(f"{PB.RESULTS_DIR}/{mapname}.json", {}) or {}
    for seg in pb["segments"]:
        entry = results.get(seg["id"]) or {}
        if entry.get("hash") != PB.segment_hash(pb, seg["id"]):
            return seg["id"], "prove"
        if entry.get("status") != "passed":
            return seg["id"], "repair"
    if pb["segments"][-1]["done"].get("type") in PB.END_TYPES:
        return None, "done"
    return pb["segments"][-1]["id"], "extend"


def spent_today():
    day = read_json(DAY, {}) or {}
    return day.get("usd", 0.0) if day.get("date") == time.strftime("%Y-%m-%d") else 0.0


def add_spend(usd, job_id):
    with locked(DAY):
        day = read_json(DAY, {}) or {}
        if day.get("date") != time.strftime("%Y-%m-%d"):
            day = {"date": time.strftime("%Y-%m-%d"), "usd": 0.0, "jobs": []}
        day["usd"] = round(day["usd"] + (usd or 0.0), 2)
        day["jobs"].append({"job": job_id, "usd": usd, "at": now()})
        write_json(DAY, day)


def jobs_for(mapname, seg_id):
    """Claude jobs on this segment since the map's last job that went live, that did not go live: state, why and
    their notes. Only states in COUNTED count against SEGMENT_JOBS (not an outage, a kill or a dry run)."""
    out = []
    if not os.path.isdir(JOBS_DIR):
        return out
    for name in sorted(os.listdir(JOBS_DIR)):
        meta = read_json(f"{JOBS_DIR}/{name}/job.json", None)
        if not meta or meta.get("map") != mapname:
            continue
        if meta.get("state") == "live":
            out = []            # a segment went live since: older failures no longer count
            continue
        if meta.get("target") == seg_id:
            out.append({"job": name, "state": meta.get("state"), "why": meta.get("why"),
                        "notes": (read_json(f"{JOBS_DIR}/{name}/result.json", {}) or {}).get("notes")})
    return out


def note_replay(mapname, got_result):
    """Replays that ended with no segment result in a row; a third blocks the map (something outside the playbook
    is broken: the game, the save, the join). True when the map was blocked now."""
    path = f"{JOBS_DIR}/replays.json"
    with locked(path):
        doc = read_json(path, {}) or {}
        doc[mapname] = 0 if got_result else doc.get(mapname, 0) + 1
        write_json(path, doc)
        count = doc[mapname]
    if count >= 3:
        block(mapname, None, "3 replays in a row ended with no segment result (game, save or join trouble)")
        return True
    return False


def block(mapname, seg_id, why):
    with locked(BLOCKED):
        b = blocked()
        b[mapname] = {"segment": seg_id, "at": now(), "why": why}
        write_json(BLOCKED, b)
    alert(f"segwriter: {mapname} blocked: {why}")


# ------------------------------------------------------------------ game runs

SIM = 8                 # replays and the first proof run play 8x faster with no drawing (16x broke walking)


HB = {}     # this worker's heartbeat for the dashboard: bot-state/segjobs/worker-<k>.json


def phase(text=None, **fields):
    """Says what this worker does now (the dashboard's segment worker cards). Never fails the job."""
    try:
        if text is not None:
            HB.update(phase=text, since=time.time())
        HB.update(fields, worker=WORKER, pid=os.getpid(), at=time.time())
        write_json(f"{JOBS_DIR}/worker-{WORKER}.json", HB)
    except Exception:
        pass


def play(mapname, seg_id, playbook_file=None, proof=False, minutes=RUN_MINUTES, app=APP, dry_run=False, sim=SIM):
    """A real playbook run from `seg_id` (results and saves kept) under the helper run lock: the outcome list
    [(id, status, why)] and the run folder."""
    if dry_run:
        return [], ""
    cmd = [sys.executable, f"{HERE}/playbook.py", "--map", mapname, "--port", str(RUN_PORT),
           "--max-minutes", str(minutes), "--app", app] + (["--segment", seg_id] if seg_id else []) + (
           ["--playbook", playbook_file] if playbook_file else []) + (["--proof"] if proof else []) + (
           ["--sim", str(sim)] if sim else [])
    phase(run={"kind": "proof" if proof else "replay", "from": seg_id or "the level start", "sim": sim,
               "lane": LANE, "started": time.time(), "draft": bool(playbook_file)})
    env = dict(os.environ, BOT_LANE=str(LANE))
    try:
        os.remove(f"{STATE_DIR}/live-{LANE}.json")     # a run that dies at start must not report the last one's folder
    except OSError:
        pass
    env.pop("BOT_STATE_DIR", None) if STATE_DIR == f"{ROOT}/bot-state" else env.update(BOT_STATE_DIR=STATE_DIR)
    with locked(run_lock_path()):
        proc = subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                start_new_session=True)
        try:
            stdout, _ = proc.communicate(timeout=minutes * 60 + 300)
        except BaseException:       # over time, or this job is being stopped: the runner stops its own games
            import signal
            try:
                oscompat.killpg(proc.pid)
                proc.wait(90)
            except (OSError, subprocess.TimeoutExpired):
                try:
                    oscompat.killpg(proc.pid, hard=True)
                except OSError:
                    pass
            if sys.exc_info()[0] is not subprocess.TimeoutExpired:
                raise
            stdout = ""
    outcome, run_dir = [], ""
    for line in (stdout or "").splitlines():
        if line.startswith("RESULT:") and "| segments:" in line:
            try:
                import ast
                outcome = ast.literal_eval(line.split("| segments:", 1)[1].split("| bugs:")[0].strip())
            except (ValueError, SyntaxError):
                pass
    live = read_json(f"{STATE_DIR}/live-{LANE}.json", {}) or {}
    run_dir = live.get("runDir", "")
    phase(run=None, lastRun={"outcome": outcome, "dir": run_dir, "sim": sim, "proof": proof, "at": time.time()})
    return outcome, run_dir


def play_checked(mapname, seg_id, **kw):
    """play() at simulation speed; a failure there (or no result) is played once more at normal speed, from the
    failed segment, before it counts: a segment must not be repaired for what only the speed-up broke."""
    outcome, run_dir = play(mapname, seg_id, **kw)
    if kw.get("dry_run") or kw.get("sim", SIM) <= 1:
        return outcome, run_dir
    failed = next((s for s, status, _ in outcome if status != "passed"), None)
    if outcome and not failed:
        return outcome, run_dir
    phase(f"{failed or 'a run'} failed at {kw.get('sim', SIM):g}x: playing it again at normal speed")
    again, run_dir = play(mapname, failed or seg_id, **dict(kw, sim=1))     # normal speed, still no picture
    if not again:
        return [], run_dir          # the normal-speed run gave nothing: no result at all (it counts as such)
    return [o for o in outcome if o[1] == "passed" and o[0] != failed] + again, run_dir


# ------------------------------------------------------------------ the Claude job

BRIEF = """# Segment job {job}: {mode} on {map}

You write part of the playbook that two test bots (host Kyle, guest Jan) use to play the Jedi Outcast level
**{map}** in a coop build. Read `{readme}` first: it is the file format, every step and condition, and how to try.

## Your task

{task}

Edit **`{draft}`** (the playbook; a copy, not the live file). {keep_rule} A script rejects the job if a
segment you must keep differs. Keep each segment to one obstacle or one room (a trial plays at most 6 minutes
including start-up). Its `done` must prove the effect in game state, not that a step ran.

Try your segment(s) with the command below, one at a time, always with the Bash tool's `timeout` set to 600000
(a trial plays at 8x speed with no picture and usually takes 30 s to 2 min; it may wait for the game lock first):

    python3 {here}/playbook.py try --map {map} --segment <id> --playbook {draft}

`--segment <id>` starts from the save the segment before it left, or, while save loading is off (the trial says
"starting saves are off"), from the level start, playing the segments before yours first as a lead-in. To check
that a segment and the next one chain, use `--to <later id>`. A trial with an invalid file prints INVALID PLAYBOOK
without starting the game.

**Keep going: trials are cheap.** You have about {minutes} minutes; jobs that stop after one or two trials are the
most common way this fails.
- A trial that failed **before it reached your segment** (in a lead-in segment) says nothing about yours: run it
  again, or with `--sim 4` (or `--sim 0`, normal speed) if the lead-in keeps failing at 8x. Never report `stuck`
  because a lead-in failed.
- A failure in your segment: read the run's events.jsonl and the end state the trial prints, change the steps, try
  again. Expect 5 to 15 trials for a hard spot.
- Do not report `stuck` before at least 5 trials that reached your segment, each after a real change.

Stop when every segment you wrote or changed passed a trial (pass it twice if it involves a fight or a mover), or
when you are sure it cannot be done with the playbook's vocabulary. Then write **`{result}`**:

    {{"status": "passed" | "stuck" | "needs_capability",
      "segments": ["ids you added or changed"],
      "notes": "what you found: what the level needs here, what worked, what did not (the next job reads this)",
      "capability": "only for needs_capability: what the bot body cannot do (e.g. swim, hold a mover's button)"}}

No cheats exist for you: teleports, firing targetnames and kills are refused, and a segment that needs one fails.
The level designers' intended way through is what you want: the walkthrough and task list below are unverified
hints (written from guides and the map's wiring); the game is the truth.

## Evidence

{evidence}

## Useful

- `python3 {here}/bspents.py {map} [filter]`: the map's entities as the mapper placed them (targetname/target
  chains, triggers, scripts). Brush entities have no origin there; the run's entity dumps have their real centres.
- An entity dump (`*-host.jsonl` / `seg-<id>-start-host.jsonl` in a run folder): one JSON line per live entity
  (num, classname, targetname, target, center, size, spawnflags, health, ...) and one per waypoint ("node", origin,
  edges). Use `grep` on it rather than reading it whole.
- host.log / guest.log in a run folder: the game's console, with BOT: lines from the bot body.
"""


def evidence(mapname, pb, target, mode):
    lines = []
    results = read_json(f"{PB.RESULTS_DIR}/{mapname}.json", {}) or {}
    if pb:
        passed, total, first = PB.summary(mapname, pb)
        lines.append(f"- Playbook now: {total} segments, {passed} passed. Results: `{PB.RESULTS_DIR}/{mapname}.json`.")
    entry = results.get(target) if target else None
    if entry and entry.get("lastRun"):
        run = f"{RUNS_DIR}/{entry['lastRun']}"
        lines.append(f"- Latest run of `{target}`: `{run}` — {entry.get('status')}: {entry.get('why')}. "
                     f"Read its `events.jsonl` (the steps, every stuck spot, refused cheats) and `segments.jsonl`.")
        for name in (f"seg-{target}-start-host.jsonl", f"seg-{target}-end-host.jsonl"):
            if os.path.exists(f"{run}/{name}"):
                lines.append(f"- Entity dump: `{run}/{name}`.")
    if mode == "extend" and target:
        save = PB.find_save(pb, target)
        meta = read_json(save[:-4] + ".json", {}) if save else {}
        if meta:
            lines.append(f"- The new segments start where `{target}` ended: host at {meta.get('host')}, guest at "
                         f"{meta.get('guest')} (the save `{save}`).")
    if mode == "extend" and not pb:
        lines.append("- There is no playbook yet: the first segment starts at the level start (after the intro "
                     "cutscene, which the bots skip).")
    dumps = sorted(glob.glob(f"{RUNS_DIR}/*/{mapname}-host-ents.jsonl"), key=os.path.getmtime)
    if dumps:
        lines.append(f"- A whole-level entity dump from an older run (positions at that run's level start): `{dumps[-1]}`")
    for path, what in ((f"{HERE}/tasks/{mapname}.json", "task list (generated from the map's wiring and scripts)"),
                       (f"{HERE}/tasks/walkthrough/{mapname}.md", "walkthrough (from online guides, never checked)"),
                       (f"{HERE}/routes/{mapname}.json", "an older hand-checked route (it used teleports in places)"),
                       (f"{HERE}/tasks/{mapname}.route.json", "an older generated route (many of its steps failed)")):
        if os.path.exists(path):
            lines.append(f"- {what}: `{path}`")
    earlier = jobs_for(mapname, target)
    for job in earlier[-3:]:
        lines.append(f"- An earlier job on this segment ({job['job']}, {job['state']}): {job['why']}. "
                     f"Its notes: {job['notes']}")
    return "\n".join(lines)


def changed_ids(old, new, start_id):
    """Ids in `new` at or after start_id that are new or differ from `old`."""
    before = {s["id"]: s for s in (old or {}).get("segments", [])}
    ids = [s["id"] for s in new["segments"]]
    start = ids.index(start_id) if start_id in ids else 0
    return [s["id"] for s in new["segments"][start:] if before.get(s["id"]) != s]


def kept_prefix(old, new, keep_from):
    """The segments of `old` before keep_from are the first segments of `new`, unchanged."""
    if not old:
        return True
    ids = [s["id"] for s in old["segments"]]
    count = ids.index(keep_from) if keep_from in ids else len(ids)
    return new["segments"][:count] == old["segments"][:count]


def run_claude(args, job_dir, prompt, minutes, budget, model=None):
    """(why it failed or None, unavailable: bool, usd, seconds)."""
    # the user's login only (no API key), and nothing of a Claude Code session this was started from
    env = {k: v for k, v in os.environ.items() if k not in ("ANTHROPIC_API_KEY", "ANTHROPIC_BASE_URL")
           and not (k.startswith("CLAUDE") and k != "CLAUDE_CONFIG_DIR")}
    env.update(PATH=PATH, BOT_STATE_DIR=f"{job_dir}/try-state", BOT_TRY_PORT=str(TRY_PORT), BOT_APP=args.app,
               BOT_RUN_LOCK=run_lock_path(),
               BASH_DEFAULT_TIMEOUT_MS="900000", BASH_MAX_TIMEOUT_MS="900000")
    try_cmd = f"python3 {HERE}/playbook.py try"
    tools = ["Read", "Glob", "Grep", f"Read(/{ROOT}/**)", f"Bash({try_cmd}:*)", f"Bash(python3 {HERE}/bspents.py:*)",
             "Bash(ls:*)", "Bash(grep:*)", "Bash(head:*)", "Bash(tail:*)", "Bash(wc:*)", "Bash(jq:*)"]
    cmd = [args.claude, "-p", prompt, "--model", model or args.model or setting("segwriter_model", SONNET), "--output-format", "json", "--strict-mcp-config",
           "--no-session-persistence", "--setting-sources", "project", "--settings", CLAUDE_SETTINGS,
           "--permission-mode", "acceptEdits", "--max-budget-usd", f"{max(budget, 1):.2f}", "--allowedTools"] + tools
    started = time.time()
    proc = subprocess.Popen(cmd, cwd=job_dir, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env,
                            stdin=subprocess.DEVNULL, start_new_session=True)
    try:
        out, err = proc.communicate(timeout=minutes * 60)
    except subprocess.TimeoutExpired:
        import signal
        try:
            oscompat.killpg(proc.pid)
        except OSError:
            pass
        out, err = proc.communicate()
        why = f"Claude took over {minutes} min"
        timed_out = True
    else:
        why = None
        timed_out = False
    with open(f"{job_dir}/claude.out", "w") as f:
        f.write((out or "") + "\n--- stderr ---\n" + (err or ""))
    result = None
    try:
        result = json.loads(out.strip().splitlines()[-1]) if out and out.strip() else None
    except (ValueError, IndexError):
        pass
    usd = (result or {}).get("total_cost_usd") or (TIMEOUT_USD if timed_out else 0.0)
    seconds = round(time.time() - started)
    unavailable = False
    if not why and (result is None or proc.returncode or result.get("is_error")):
        text = ((result or {}).get("result") or err or out or "")[-300:]
        why = f"Claude ended with an error (exit {proc.returncode}): {text}"
        # an outage, a login or usage limit, or a run too short to have done anything: not the segment's fault
        budget_hit = "budget" in text.lower()
        unavailable = not budget_hit and (result is None or seconds < 120 or bool(
            re.search(r"usage limit|rate.?limit|overloaded|not logged in|/login|api key|ECONN|ETIMEDOUT|fetch failed",
                      text, re.I)))
    return why, unavailable, usd, seconds


def job(args):
    phase("choosing a level", map=None, job=None, mode=None, target=None, run=None)
    mapname = pick_map(args.map)
    if not mapname:
        log("nothing to do: every chosen map is finished or blocked")
        phase("nothing to do: every chosen level is finished or blocked")
        return 0
    seg_id, mode = pick(mapname)
    phase(map=mapname, mode=mode, target=seg_id)
    if mode == "done":
        phase(f"{mapname}: every segment passes")
        return 0
    pb = PB.load_playbook(mapname)
    # 1. replay for free
    build = PB.build_id(args.app)
    if pb and not PB.validate(pb) and mode == "extend" and not PB.find_save(pb, seg_id, build=build):
        mode, seg_id = "prove", pb["segments"][0]["id"]     # its end save is missing (a new build): replay first
    if pb and not PB.validate(pb) and mode in ("prove", "repair"):
        log(f"{mapname}: replaying from {seg_id} ({mode})")
        phase(f"replaying the live playbook from {seg_id} (free, no Claude)")
        outcome, run_dir = play_checked(mapname, seg_id, app=args.app, dry_run=args.dry_run)
        if not args.dry_run and note_replay(mapname, bool(outcome)):
            return 0
        journal("dev", f"Playbook {mapname} from {seg_id}: " + (", ".join(f"{i} {s}" for i, s, _ in outcome) or "no result"))
        seg_id, mode = pick(mapname)
        phase(mode=mode, target=seg_id)
        if mode == "done" and outcome and all(s == "passed" for _, s, _ in outcome):
            journal("result", f"Playbook {mapname}: every segment passed; the level is played through on foot")
            phase(f"{mapname}: every segment passes, to the exit")
            return 0
        if mode == "done":
            return 0
        # "extend" after a replay that passed: straight on to the Claude job for the next segments (a worker that
        # ends quickly waits 30 min in the autopilot)
        if mode == "prove":
            return 0        # still unplayed (the run broke off before it): the next job replays again
    elif pb and PB.validate(pb):
        alert(f"playbooks/{mapname}.json is not valid: {PB.validate(pb)[:3]}")
        return 1
    # 2. a Claude job, within the budget and the per-segment limit
    target = seg_id
    earlier = jobs_for(mapname, target)
    if len([j for j in earlier if j["state"] in COUNTED]) >= SEGMENT_JOBS:
        block(mapname, target, f"segment {target}: {SEGMENT_JOBS} Claude jobs did not put it live "
                               f"(notes in bot-state/segjobs)")
        return 0
    budget = setting("segwriter_daily_usd", 30)
    if spent_today() >= budget:
        log(f"daily budget spent ({spent_today()} of {budget} USD): no Claude job until tomorrow")
        return 0
    # Sonnet first; a segment Sonnet failed SONNET_TRIES times goes to Opus (the hard spots)
    failed = len([j for j in earlier if j["state"] in COUNTED])
    model = args.model or (OPUS if failed >= SONNET_TRIES else setting("segwriter_model", SONNET))
    job_id = f"{mapname}-{target or 'start'}-{time.strftime('%Y%m%d-%H%M%S')}"
    job_dir = f"{JOBS_DIR}/{job_id}"
    os.makedirs(f"{job_dir}/try-state", exist_ok=True)
    # the trials walk with the same learnt nav memory as the proofs (bad links, measured links, walk maps, unstick)
    for sub in ("nav", "links", "unstick"):
        src = f"{STATE_DIR}/{sub}"
        if os.path.isdir(src):
            os.makedirs(f"{job_dir}/try-state/{sub}", exist_ok=True)
            for path in glob.glob(f"{src}/{mapname}*.json"):
                shutil.copy(path, f"{job_dir}/try-state/{sub}/")
    draft = f"{job_dir}/draft.json"
    base = copy.deepcopy(pb) if pb else {"map": mapname, "segments": []}
    write_json(draft, base)
    keep_from = target if mode == "repair" else None
    if mode == "repair":
        task = (f"Segment `{target}` fails (see its latest run below). Find out why from the evidence and fix it. You "
                f"may change its steps and `done`, split it into several segments (new ids), or put new segments "
                f"before it, as long as every segment before `{target}` stays as it is.")
    elif pb:
        task = (f"Every segment up to `{target}` passes. Add the next 1 to 3 segments after it, continuing through the "
                f"level towards its exit. If the level ends after them, the last one has "
                f"`\"done\": {{\"type\": \"map_changed\"}}`.")
    else:
        task = ("There is no playbook for this level yet: write its first 1 to 3 segments from the level start. "
                "Set \"map\" to the level name.")
    keep_rule = (f"Do not change the segments before `{keep_from}`." if keep_from
                 else "Keep every existing segment as it is; add new ones after them.")
    brief = BRIEF.format(job=job_id, mode=mode, map=mapname, minutes=args.minutes, readme=f"{PB.PLAYBOOK_DIR}/README.md", task=task,
                         draft=draft, keep_rule=keep_rule, here=HERE, result=f"{job_dir}/result.json",
                         evidence=evidence(mapname, pb, target, mode))
    write_json(f"{job_dir}/job.json", {"map": mapname, "target": target, "mode": mode, "worker": WORKER, "model": model,
                                       "state": "dry run" if args.dry_run else "claude", "started": now()})
    with open(f"{job_dir}/brief.md", "w") as f:
        f.write(brief)
    journal("dev", f"Segment job {job_id}: Claude {mode}s {mapname} {target or '(start)'}", job=job_id)
    phase(f"{'Opus' if model == OPUS else 'Sonnet'} {'repairs' if mode == 'repair' else 'writes'} segments "
          f"{'from ' + target if mode == 'repair' else ('after ' + target if target else 'from the level start')}",
          job=job_id, mode=mode, target=target, map=mapname)
    if args.dry_run:
        log(f"dry run: brief at {job_dir}/brief.md")
        return 0
    why, unavailable, usd, seconds = run_claude(args, job_dir, f"Read {job_dir}/brief.md and do the job it describes.",
                                                args.minutes, min(budget - spent_today(), 50), model=model)   # no daily cap; one job still may not run away
    add_spend(usd, job_id)

    def end(state, text):
        meta = read_json(f"{job_dir}/job.json", {}) or {}
        meta.update(state=state, why=text, ended=now(), usd=usd, seconds=seconds)
        write_json(f"{job_dir}/job.json", meta)
        phase(f"job ended: {state}", run=None)
        journal("dev", f"Segment job {job_id}: {state}: {text} ({usd:.2f} USD, {seconds // 60} min)", job=job_id)
        log(f"{job_id}: {state}: {text}")
        return 0

    if unavailable:
        end("unavailable", why)
        return UNAVAILABLE_EXIT
    result = read_json(f"{job_dir}/result.json", {}) or {}
    if result.get("status") == "needs_capability":
        alert(f"segwriter: {mapname} {target or '(start)'} needs a bot capability: {result.get('capability')}")
    new = PB.load_playbook(mapname, draft)
    errors = PB.validate(new) if new else ["draft.json does not parse"]
    if errors:
        return end("rejected", f"invalid draft: {errors[:3]}" + (f" ({why})" if why else ""))
    if new.get("map") != mapname:
        return end("rejected", f"the draft's map is {new.get('map')}")
    if not kept_prefix(pb, new, keep_from or "\0"):
        return end("rejected", "segments before the target were changed")
    changed = changed_ids(pb, new, keep_from or (target or new["segments"][0]["id"]))
    if not changed:
        state = result.get("status") if result.get("status") in COUNTED else "stuck"
        return end(state, f"no segment changed ({why or 'Claude finished'}). Notes: {result.get('notes')}")
    # 3. proof: real runs of the draft from the first changed segment
    first = changed[0]
    passes = 0
    for attempt in range(PROOF_PASSES):
        # the first proof at simulation speed, the second at normal speed: nothing goes live that only works fast
        phase(f"proof {attempt + 1} of {PROOF_PASSES} of Claude's draft "
              f"({'at simulation speed' if attempt == 0 else 'at normal speed, no picture'})")
        run = play_checked if attempt == 0 else play
        outcome, run_dir = run(mapname, first, playbook_file=draft, proof=True, app=args.app,
                               sim=SIM if attempt == 0 else 1)     # 1: normal speed, no picture
        status = {i: s for i, s, _ in outcome}
        if all(status.get(i) == "passed" for i in changed):
            passes += 1
        else:
            bad = next(((i, s, w) for i, s, w in outcome if s != "passed"), None)
            return end("proof failed", f"proof run {attempt + 1} ({run_dir}): {bad or 'no result'}")
    # 4. live, unless the live playbook changed meanwhile
    live_path = PB.playbook_path(mapname)
    with locked(live_path):
        if PB.load_playbook(mapname) != pb:
            return end("stale", "the live playbook changed while the job ran")
        tmp = live_path + ".tmp"
        shutil.copy(draft, tmp)
        os.replace(tmp, live_path)
    proof_file = f"{PB.RESULTS_DIR}/{mapname}.proof.json"
    main_file = f"{PB.RESULTS_DIR}/{mapname}.json"
    with locked(main_file):
        proofs = read_json(proof_file, {}) or {}
        doc = read_json(main_file, {}) or {}
        for sid in changed:
            if (proofs.get(sid) or {}).get("hash") == PB.segment_hash(new, sid):
                doc[sid] = proofs[sid]
        write_json(main_file, doc)
    return end("live", f"segments {', '.join(changed)} proven {passes}x and live")


def status_main():
    for mapname in CAMPAIGN:
        pb = PB.load_playbook(mapname)
        if not pb:
            print(f"{mapname:18} no playbook" + (" (blocked)" if mapname in blocked() else ""))
            continue
        passed, total, first = PB.summary(mapname, pb)
        end = pb["segments"][-1]["done"].get("type") in PB.END_TYPES
        print(f"{mapname:18} {passed}/{total} passed" + ("" if end else ", not to the exit yet")
              + (f", first open {first}" if first else "") + (" (blocked)" if mapname in blocked() else ""))
    print(f"spent today: {spent_today()} USD of {setting('segwriter_daily_usd', 30)}")
    return 0


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "status":
        return status_main()
    p = argparse.ArgumentParser()
    p.add_argument("--map", default=None)
    p.add_argument("--minutes", type=int, default=90, help="Claude's time for one job")
    p.add_argument("--dry-run", action="store_true", help="write the brief, run nothing")
    p.add_argument("--claude", default=os.path.expanduser("~/.local/bin/claude"))
    p.add_argument("--app", default=APP)
    p.add_argument("--worker", type=int, default=0, help="worker number (parallel workers need different numbers)")
    p.add_argument("--model", default=None, help="Claude model (default: settings segwriter_model, else Sonnet)")
    args = p.parse_args()
    os.makedirs(JOBS_DIR, exist_ok=True)
    configure(args.worker)
    with open(LOCK + ".lock", "a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            log("another segment job runs")
            return 0
        return job(args)


if __name__ == "__main__":
    sys.exit(main())
