#!/usr/bin/env python3
"""One level recipe job (recipes.py has the rules). The autopilot starts it one at a time; a person can too.

  reciperunner.py [--task <map>:<task>] [--force] [--claude <path>] [--source-state DIR] [--dry-run]
  reciperunner.py try <job folder>          Opus's own trial run of its answer.json (one headless run)

1. Pick a task (recipes.trigger: failed in RUN_FAILS runs, or a planner needs_person), unless the hold or a pause is
   on. --task picks one by hand (a person: no hold or brake check); --force starts it even without the trigger.
2. Reproduce it for free: the draft route up to the task, headless. A task done on foot: no job is spent.
3. Pack the input into the job folder: the task's planner decisions and memory, the task list and progress, the
   draft route, the run's events and the host and guest logs around the task, an entity dump, the walkthrough, the
   README's route-step format.
4. Opus (claude -p, jobrunner's mechanism) writes answer.json: route steps for the task, a planner recipe, or a bug
   or needs-person note. It may try its answer headless (the try command) on its own port and state folder.
5. Checks by script (recipes.validate_steps / validate_recipe), then two proof runs: each must pass the task on foot.
6. A Fable review (read only) ending with VERDICT: merge (goes live) or VERDICT: do not merge.
7. Live: the patch onto the current tools/bot/tasks/<map>.route.json (only when the task still means the same), or the
   recipe into the planner memory. Then one full run of the draft route: it is copied to routes/<map>.json only when
   that run reaches the next map and no hand-made route is there.

Files: the job bot-state/planner/recipes/jobs/<id>.json and its folder <id>/; the dashboard's status
bot-state/tasks/<map>.recipes.json; the hold bot-state/planner/recipes-day.json; every step in the journal.
"""
import argparse
import contextlib
from oscompat import fcntl
import glob
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import CAMPAIGN, ROOT, RUNS_DIR, STATE_DIR, alert, journal, locked, now, read_json, write_json  # noqa: E402
import jobrunner  # noqa: E402
import recipes  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
TASKS_DIR = f"{HERE}/tasks"
ROUTES_DIR = f"{HERE}/routes"
RECIPES = f"{STATE_DIR}/planner/recipes"
JOBS_DIR = f"{RECIPES}/jobs"
LEDGER_DIR = f"{RECIPES}/ledger"
LIVE_DIR = f"{RECIPES}/live"            # what went live, per map: a taskgen regeneration can re-apply it from here
DAY = f"{STATE_DIR}/planner/recipes-day.json"
PID_FILE = f"{RECIPES}/running.json"
SUPERVISOR = f"{HERE}/supervisor.py"
APP = jobrunner.APP
PORTS = list(range(29800, 29891, 10))   # repro, try, proof 1, proof 2, full run
OPUS_SECONDS = 2 * 3600
REVIEW_SECONDS = 3600
PROOF_MINUTES = 12
FULL_MINUTES = 30
PROOF_PASSES = 2
TRY_MINUTES = 7         # Opus's try fits one Bash call (10 min): a minute's wait for the run lock, 7 min of play
TRY_LOCK_WAIT = 60
# one helper game pair at a time on the Mac besides the main pair (memory: the planner's model): every run here,
# Opus's tries too, holds this lock (common.locked, the same call every helper makes) while it plays
RUN_LOCK = f"{ROOT}/bot-state/helper-run.lock"
LOG_LINES = 160                         # per side, around the task
NOISE = re.compile(r"Attempting write of chunk|BOT: dumped \d+ entities")


class Stopped(Exception):
    """SIGTERM: the runner is being stopped (the running supervisor is stopped first, then the job ends)."""


def stop_on_sigterm():
    def handler(*_):
        raise Stopped("the runner got SIGTERM")
    signal.signal(signal.SIGTERM, handler)


def log(text):
    print(f"[{now()}] {text}", flush=True)


def text_of(path):
    with open(path, errors="replace") as f:
        return f.read()


# ------------------------------------------------------------------ state files

def alive(pid):
    if not pid:
        return False
    args = subprocess.run(["ps", "-o", "args=", "-p", str(pid)], capture_output=True, text=True).stdout
    return "reciperunner.py" in args


def all_jobs():
    """Every recipe job; an open one whose runner is gone (killed) is closed here as failed."""
    out = {}
    for path in glob.glob(f"{JOBS_DIR}/*.json"):
        data = read_json(path) or {}
        if not (isinstance(data, dict) and data.get("id") and data.get("task")):
            continue
        if recipes.is_open(data) and data.get("runner_pid") and data["runner_pid"] != os.getpid() \
                and not alive(data["runner_pid"]):
            with locked(path):
                data = read_json(path) or data
                if recipes.is_open(data):
                    spent = any(c.get("name") == "opus" and not c.get("error") for c in data.get("calls", []))
                    data.update(state="failed", why="its runner was stopped", ended=now(), spent=spent)
                    write_json(path, data)
                    set_status(data["map"], data["task"], "failed", job=data["id"], why=data["why"])
        out[data["id"]] = data
    return out


def status_path(mapname, state_dir=None):
    return f"{state_dir or STATE_DIR}/tasks/{mapname}.recipes.json"


def set_status(mapname, task_id, status, state_dir=None, **fields):
    """The dashboard's view: bot-state/tasks/<map>.recipes.json {"map", "tasks": {task: {"status", "job", "at", ...}}}.
    Its own file: the supervisor rewrites tasks/<map>.json whole."""
    path = status_path(mapname, state_dir)
    with locked(path):
        doc = read_json(path, {}) or {}
        doc["map"] = mapname
        entry = dict((doc.setdefault("tasks", {}) or {}).get(task_id) or {})
        entry.update(status=status, at=now(), **fields)
        doc["tasks"][task_id] = entry
        write_json(path, doc)


def day():
    return read_json(DAY, {}) or {}


def pause(hours=1, why="Claude unavailable"):
    with locked(DAY):
        d = day()
        until = time.time() + hours * 3600
        if until > (d.get("pause_until") or 0):
            d["pause_until"], d["pause_why"] = until, why
        write_json(DAY, d)


def check_brake():
    """After recipes.BRAKE spent jobs in a row that put nothing live: the hold (only a person removes it)."""
    with locked(DAY):
        d = day()
        ids = recipes.brake(all_jobs(), d.get("braked", []))
        if not ids:
            return False
        d["braked"] = d.get("braked", []) + ids
        why = f"{len(ids)} recipe jobs in a row put nothing live ({', '.join(ids)})"
        d["hold"] = {"why": why, "at": now()}
        write_json(DAY, d)
    alert(f"Recipe jobs held: {why}")
    return True


def tail_jsonl(path, limit=5000):
    try:
        with open(path, errors="replace") as f:
            lines = f.read().split("\n")[-limit:]
    except OSError:
        return []
    out = []
    for line in lines:
        try:
            out.append(json.loads(line))
        except ValueError:
            pass
    return out


def scan(source=None):
    """Every map's progress into the ledger, then [(map, task, why)] of the tasks a job should start for."""
    source = source or STATE_DIR
    rows = tail_jsonl(f"{source}/planner/decisions.jsonl")
    taken = all_jobs()
    out = []
    for path in sorted(glob.glob(f"{source}/tasks/*.json")):
        mapname = os.path.basename(path)[:-5]
        if "." in mapname:
            continue            # <map>.recipes.json
        ledger_file = f"{LEDGER_DIR}/{mapname}.json"
        with locked(ledger_file):
            ledger = recipes.note_run(read_json(ledger_file, {}) or {}, read_json(path, {}) or {})
            write_json(ledger_file, ledger)
        doc = read_json(f"{TASKS_DIR}/{mapname}.json")
        memory = read_json(f"{source}/planner/{mapname}.json", {}) or {}
        for tid, why in recipes.candidates(mapname, doc, ledger, memory, rows, taken):
            out.append((mapname, tid, why))
    return out


def task_of(doc, task_id):
    return next((t for t in (doc or {}).get("tasks", []) if isinstance(t, dict) and t.get("id") == task_id), None)


def _hash(paths):
    digest = hashlib.sha256()
    for path in sorted(paths):
        if os.path.isfile(path):
            digest.update(path.encode())
            with open(path, "rb") as f:
                digest.update(f.read())
    return digest.hexdigest()


FATAL = ("this map's live route", "the recipe harness")


def fingerprint(mapname=""):
    """What a recipe job must not change. Fatal (the job fails): this map's routes/ file and the proof harness
    (recipes.py, reciperunner.py, jobs/recipe-*.md). Only an alert: the other routes, bot-app's game library and
    wt/bot's HEAD, which other helpers and the autopilot may move during a long Opus run (the proofs use a private
    copy of the game)."""
    try:
        with open(jobrunner.GAME_LIB, "rb") as f:
            lib = hashlib.sha256(f.read()).hexdigest()
    except OSError:
        lib = None
    return {"this map's live route": _hash([f"{ROUTES_DIR}/{mapname}.json"]),
            "the recipe harness": _hash([f"{HERE}/recipes.py", f"{HERE}/reciperunner.py"]
                                        + glob.glob(f"{HERE}/jobs/recipe-*.md")),
            "routes/": _hash(glob.glob(f"{ROUTES_DIR}/*")), "bot-app's game library": lib,
            "wt/bot HEAD": jobrunner.sh(["git", "-C", jobrunner.BOT, "rev-parse", "HEAD"])[1].strip()}


def clean_env(extra):
    env = {k: v for k, v in os.environ.items() if not k.startswith("BOT_PLANNER") and k not in ("BOT_LANE",)}
    env.update(PATH=jobrunner.PATH, **extra)
    return env


# ------------------------------------------------------------------ headless runs

def app_copy(dest_dir, app=APP):
    """A private copy of bot-app's game, taken under the merge lock (its headless copy is made beside it)."""
    dest = f"{dest_dir}/app/openjo_sp.arm64.app"
    if os.path.isdir(dest):
        return dest
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    with locked(f"{ROOT}/bot-state/merge.lock"):      # the autopilot's: a bot-app refresh never runs mid-copy
        code, out = jobrunner.sh(["ditto", app, dest])
    if code:
        raise RuntimeError(f"copying {app} failed: {out[-300:]}")
    return dest


def headless_run(folder, route, mapname, port, app, minutes, seed_from=None, memory=None, on_pid=None,
                 supervisor=SUPERVISOR, lock_wait=None):
    """One supervisor run of `route` in folder/state (its own BOT_STATE_DIR). memory: a planner memory for the
    planner (then on, its model unreachable: only remembered actions run). Over time: SIGTERM to the supervisor's
    pid (it stops its own games), SIGKILL after 90 s. {"run", "runDir", "final", "texts", "state", "exit"}."""
    state = f"{folder}/state"
    shutil.rmtree(state, ignore_errors=True)
    os.makedirs(state)
    for sub in ("nav", "links"):        # the level's waypoint memory, so the walk plans as the fleet's does
        src = f"{seed_from or STATE_DIR}/{sub}/{mapname}.json"
        if os.path.exists(src):
            os.makedirs(f"{state}/{sub}", exist_ok=True)
            shutil.copyfile(src, f"{state}/{sub}/{mapname}.json")
    route_file = f"{folder}/route.json"
    write_json(route_file, route)
    if lock_wait is None:
        with locked(RUN_LOCK):
            return _headless_run(folder, route_file, state, mapname, port, app, minutes, memory, on_pid, supervisor)
    with try_locked(RUN_LOCK, lock_wait) as got:
        if not got:
            return None
        return _headless_run(folder, route_file, state, mapname, port, app, minutes, memory, on_pid, supervisor)


@contextlib.contextmanager
def try_locked(path, wait):
    """common.locked's lock (the file path + ".lock"), but giving up after `wait` seconds: yields True when taken."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".lock", "a") as lock:
        deadline = time.time() + wait
        while True:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError:
                if time.time() >= deadline:
                    yield False
                    return
                time.sleep(2)
        try:
            yield True
        finally:
            fcntl.flock(lock, fcntl.LOCK_UN)


def _headless_run(folder, route_file, state, mapname, port, app, minutes, memory, on_pid, supervisor):
    env = clean_env({"BOT_STATE_DIR": state, "BOT_LANE": "0"})
    cmd = [sys.executable, supervisor, "--map", mapname, "--until-map", mapname, "--route", route_file,
           "--port", str(port), "--max-minutes", str(minutes), "--app", app]
    if memory is not None:
        write_json(f"{state}/planner/{mapname}.json", memory)
        env.update(BOT_PLANNER="1", BOT_PLANNER_URL="http://127.0.0.1:9")
        cmd.append("--planner")
    with open(f"{folder}/supervisor.out", "w") as out:
        proc = subprocess.Popen(cmd, env=env, stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
    if on_pid:
        on_pid(proc.pid)
    try:
        code = proc.wait(timeout=minutes * 60 + 240)
    except BaseException:       # over time, or this runner is being stopped: the supervisor stops its own games
        proc.send_signal(signal.SIGTERM)
        try:
            code = proc.wait(timeout=90)
        except subprocess.TimeoutExpired:
            proc.kill()
            code = proc.wait()
        if sys.exc_info()[0] is not subprocess.TimeoutExpired:
            raise
    live = read_json(f"{state}/live.json", {}) or {}
    run_dir = live.get("runDir") or ""
    texts = [e.get("text", "") for e in tail_jsonl(f"{run_dir}/events.jsonl", 100000)] if run_dir else []
    return {"run": live.get("run"), "runDir": run_dir, "final": live.get("final"), "texts": texts, "state": state,
            "exit": code}


def judge(result, mapname, task_id, first, last, total, route=None, prereqs=()):
    """The proof verdict of one headless run (prereqs: recipes.prerequisites of the task, checked in `route`)."""
    progress = read_json(f"{result['state']}/tasks/{mapname}.json", {}) or {}
    items = {i.get("id"): i.get("status") for i in (progress.get("last") or {}).get("items", [])}
    status = items.get(task_id)
    passed, why = recipes.proof_passed(result["texts"], status, first, last, total, route, items, prereqs)
    events = recipes.window(result["texts"], first, last, total)
    return {"passed": passed, "why": why, "status": status, "run": result["run"], "runDir": result["runDir"],
            "final": result["final"], "exit": result["exit"], "events": events[-60:]}


# ------------------------------------------------------------------ the input folder

def find_dump(run_dir, mapname):
    """The newest complete entity dump of the host in a run folder (the waypoints come last in a finished one)."""
    names = [f"{run_dir}/recipe-dump.jsonl", f"{run_dir}/{mapname}-host-ents.jsonl", f"{run_dir}/planner-host.jsonl",
             f"{run_dir}/teleport-host.jsonl", f"{run_dir}/tasks-probe.jsonl", f"{run_dir}/probe.jsonl"]
    names += sorted(glob.glob(f"{run_dir}/world-host-*.jsonl"), reverse=True)
    names += glob.glob(f"{run_dir}/*-host.jsonl")
    for path in names:
        try:
            with open(path, errors="replace") as f:
                lines = f.read().split("\n")
        except OSError:
            continue
        if any('"node"' in line for line in lines[-3:]) and any(line.startswith('{"num"') for line in lines[:50]):
            return path
    return None


def log_window(path, start, stop, limit=LOG_LINES):
    """The log lines between two "YYYY-MM-DD HH:MM:SS" stamps (30 s either side), without the save-chunk noise."""
    def at(line):
        m = re.match(r"(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d)", line)
        return m.group(1) if m else None
    lo = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(time.mktime(time.strptime(start, "%Y-%m-%d %H:%M:%S")) - 30))
    hi = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(time.mktime(time.strptime(stop, "%Y-%m-%d %H:%M:%S")) + 30))
    out = []
    try:
        with open(path, errors="replace") as f:
            for line in f:
                stamp = at(line)
                if stamp and lo <= stamp <= hi and not NOISE.search(line):
                    out.append(line.rstrip("\n"))
    except OSError:
        return []
    if len(out) > limit:        # the start and the end of the window: the step begins and the failure
        out = out[:limit // 3] + [f"... {len(out) - limit} lines left out ..."] + out[-(limit - limit // 3):]
    return out


def task_times(run_dir, first, last, total):
    """(start, stop) stamps of the task's steps in a run's events.jsonl, or None."""
    rows = tail_jsonl(f"{run_dir}/events.jsonl", 100000)
    start = stop = None
    for row in rows:
        text = row.get("text", "")
        if start is None and text.startswith(f"step {first + 1}/{total}:"):
            start = row.get("at")
        elif start is not None and (text.startswith(f"step {last + 2}/{total}:") or text.startswith("map ")):
            stop = row.get("at")
            break
    if start and not stop and rows:
        stop = rows[-1].get("at")
    return (start, stop) if start else None


def readme_format():
    text = text_of(f"{HERE}/README.md")
    start = text.find("## Route files")
    stop = text.find("## Task lists")
    cmds = text[text.find("Console commands the bots understand"):]
    return text[start:stop] + "\n" + cmds


def pack(folder, mapname, task_id, task, base_route, source, before, first, last):
    """The job's input files in folder/input. Returns the list of (file, what) for the brief."""
    inp = f"{folder}/input"
    os.makedirs(inp, exist_ok=True)
    files = []

    def put(name, data, what):
        path = f"{inp}/{name}"
        if isinstance(data, (dict, list)):
            write_json(path, data)
        else:
            with open(path, "w") as f:
                f.write(data or "")
        files.append((name, what))

    rows = [r for r in tail_jsonl(f"{source}/planner/decisions.jsonl", 20000)
            if r.get("map") == mapname and r.get("task") == task_id]
    put("decisions.jsonl", "\n".join(json.dumps(r) for r in rows) + ("\n" if rows else ""),
        f"the planner's {len(rows)} decisions for this task (prompt, answer, outcome)")
    memory = read_json(f"{source}/planner/{mapname}.json", {}) or {}
    put("planner-memory.json", {k: v for k, v in memory.items() if str(k).split("|")[0] == task_id},
        "the planner memory for this task: key task|door:verdict|cell, actions with ok/fail counts")
    put("tasks.json", read_json(f"{TASKS_DIR}/{mapname}.json", {}), "the level's task list (tools/bot/tasks)")
    put("progress.json", read_json(f"{source}/tasks/{mapname}.json", {}), "the task progress (last run, best)")
    put("route.json", base_route, f"the draft route (tools/bot/tasks/{mapname}.route.json) as the job started")
    put("task-steps.json", [dict(s, index=i + 1) for i, s in enumerate(base_route["steps"]) if s.get("task") == task_id],
        "this task's current steps, with their 1-based index in the route")
    walk = f"{TASKS_DIR}/walkthrough/{mapname}.md"
    put("walkthrough.md", text_of(walk) if os.path.exists(walk) else "(no walkthrough)", "the walkthrough research")
    put("route-format.md", readme_format(), "the README's route-step format and the bots' console commands")
    run_dir = before.get("runDir") or ""
    if run_dir and os.path.isdir(run_dir):
        if os.path.exists(f"{run_dir}/events.jsonl"):
            shutil.copyfile(f"{run_dir}/events.jsonl", f"{inp}/events.jsonl")
            files.append(("events.jsonl", f"the reproduction run's events (run {before.get('run')}); the task is "
                                          f"steps {first + 1}-{last + 1} of that (cut) route"))
        times = task_times(run_dir, first, last, len(before.get("route_steps") or [])) if first >= 0 else None
        if times:
            for side in ("host", "guest"):
                put(f"{side}-near.log", "\n".join(log_window(f"{run_dir}/{side}.log", *times)) + "\n",
                    f"the {side}'s log from 30 s before the task's first step to 30 s after its end")
        dump = find_dump(run_dir, mapname)
        if dump:
            shutil.copyfile(dump, f"{inp}/ents.jsonl")
            files.append(("ents.jsonl", "the host's entity dump just before the task (every live entity with its real "
                                        "position, then the waypoints)"))
    return files


# ------------------------------------------------------------------ the job

class RecipeJob(jobrunner.Job):
    """A recipe job. Reuses jobrunner.Job's claude() (its login, settings, timeouts, kill by pid) and usage()."""

    def __init__(self, args, mapname, task_id, why):
        self.args = args
        self.map, self.task_id, self.why = mapname, task_id, why
        self.id = recipes.job_id(mapname, task_id, all_jobs().keys())
        self.key = f"{mapname}:{task_id}"
        self.case = {}
        self.file = f"{JOBS_DIR}/{self.id}.json"
        self.dir = f"{JOBS_DIR}/{self.id}"
        self.data = {"id": self.id, "map": mapname, "task": task_id, "trigger": why, "state": "running",
                     "runner_pid": os.getpid(), "started": now(), "ended": None, "why": None, "usage": {}, "calls": [], "proofs": []}

    def save(self, **fields):
        self.data.update(fields)
        write_json(self.file, self.data)

    def status(self, status, **fields):
        set_status(self.map, self.task_id, status, job=self.id, **fields)

    def say(self, text):
        log(f"recipe job {self.id}: {text}")
        journal("dev", f"Recipe job {self.id} ({self.map} {self.task_id}): {text}", job=self.id)

    def end(self, state, why, spent=True, status=None):
        if self.data.get("answer_by") == "hand" and not any(c.get("name") == "opus" for c in self.data.get("calls", [])):
            spent = False           # a person's answer: no Opus spent, nothing for the limits or the brake
        self.save(state=state, why=why, ended=now(), spent=spent)
        self.status(status or state, why=why)
        self.say(f"{state}" + (f": {why}" if why else ""))
        if not self.args.dry_run:
            check_brake()

    def remove_worktree(self):
        pass

    def kill_tree(self, proc, cwd):
        return super().kill_tree(proc, cwd)

    def claude_call(self, name, prompt, model, tools, extra, timeout, env=None):
        started = time.time()
        result, why = self.claude(prompt, model, tools, self.dir, extra, f"{self.dir}/{name}.out", timeout, env=env)
        seconds = round(time.time() - started)
        call = {"name": name, "model": model, "seconds": seconds, "error": why,
                "usage": self.usage(result) if result else None}
        self.save(calls=self.data.get("calls", []) + [call])
        self.say(f"{name} ({model}) took {seconds} s" + (f": {why}" if why else ""))
        return result, why

    # -------------------------------------------------------------- runs

    def run_proof(self, name, route, first, last, port, memory=None, minutes=PROOF_MINUTES):
        folder = f"{self.dir}/{name}"
        os.makedirs(folder, exist_ok=True)
        result = headless_run(folder, route, self.map, port, self.app, minutes, seed_from=self.args.source_state,
                              memory=memory, on_pid=lambda pid: self.save(running_pid=pid, running=name),
                              supervisor=self.args.supervisor)
        verdict = judge(result, self.map, self.task_id, first, last, len(route["steps"]), route,
                        getattr(self, "prereqs", ()))
        verdict["name"] = name
        verdict["route_steps"] = route["steps"]
        self.save(running_pid=None, running=None)
        return verdict

    def run(self):
        try:
            return self.steps()
        except Stopped as error:
            spent = any(c.get("name") == "opus" and not c.get("error") for c in self.data.get("calls", []))
            self.end("failed", f"the runner was stopped ({error})", spent=spent)
            return 1
        except Exception as error:
            import traceback
            traceback.print_exc()
            self.end("failed", f"the recipe runner broke: {type(error).__name__}: {error}")
            return 1

    def steps(self):
        args = self.args
        os.makedirs(self.dir, exist_ok=True)
        self.save()
        self.status("running", why=self.why)
        self.say(f"starts ({self.why})")
        base = read_json(f"{TASKS_DIR}/{self.map}.route.json")
        doc = read_json(f"{TASKS_DIR}/{self.map}.json")
        task = task_of(doc, self.task_id)
        if not base or not task:
            self.end("failed", "no draft route or no such task in the task list", spent=False)
            return 1
        write_json(f"{self.dir}/base-route.json", base)
        old = [s for s in base["steps"] if s.get("task") == self.task_id]
        where = recipes.task_steps(base, self.task_id)
        self.save(task_snapshot=task, old_steps=old, prefix=base["steps"][:where[0]] if where else None, source_state=args.source_state, app=args.app,
                  ports=args.ports)
        write_json(f"{self.dir}/base-tasks.json", doc)
        self.doc = doc
        self.app = app_copy(self.dir, args.app)
        if args.answer:
            # a person's answer (for example from an earlier job's note): no reproduction, no Opus
            shutil.copyfile(args.answer, f"{self.dir}/answer.json")
            self.save(answer_by="hand")
            before = {"run": None, "runDir": "", "events": [], "why": "no reproduction: the answer was written by a person"}
            pack(self.dir, self.map, self.task_id, task, base, args.source_state, before, -1, -1)
            self.say(f"the answer was written by a person ({args.answer}): no Opus call")
            return self.answered(base, before, "a person")
        before = None
        self.prereqs = recipes.prerequisites(doc, self.task_id)
        if recipes.task_steps(base, self.task_id):
            route, first, last = recipes.proof_route(base, self.task_id, dump=f"{self.dir}/before/recipe-dump.jsonl")
            os.makedirs(f"{self.dir}/before", exist_ok=True)
            self.say(f"reproducing: the draft route up to the task (steps {first + 1}-{last + 1}), headless")
            before = self.run_proof("before", route, first, last, args.ports[0])
            self.save(proof_before={k: v for k, v in before.items() if k != "route_steps"})
            if before["passed"]:
                self.end("not reproducible", f"the draft route passed the task on foot (run {before['run']})",
                         spent=False)
                return 1
            if before["why"].startswith("proof invalid"):
                # the task starts where a teleport put the bots: fix the prerequisite first, no Opus on this path
                self.end("failed", f"{before['why']} (run {before['run']}): the job stops before Opus", spent=False)
                return 1
            # the dump the console step asked for is written into the folder; the run folder keeps the rest
            dump = f"{self.dir}/before/recipe-dump.jsonl"
            if os.path.exists(dump) and before.get("runDir"):
                shutil.copyfile(dump, f"{before['runDir']}/recipe-dump.jsonl")
        else:
            first = last = -1
            before = {"run": None, "runDir": "", "events": [], "why": "the draft route has no step for this task"}
        files = pack(self.dir, self.map, self.task_id, task, base, args.source_state, before, first, last)
        prompt = self.brief(task, before, files)
        with open(f"{self.dir}/brief.md", "w") as f:
            f.write(prompt)
        if args.dry_run:
            print(prompt)
            self.end("failed", "dry run: stopped before Opus", spent=False)
            return 1
        guard = fingerprint(self.map)
        # no bare Edit/Write (as jobrunner): acceptEdits lets Opus write in its working directory only
        tools = ["Read", "Glob", "Grep", f"Read(/{ROOT}/**)", "Bash(python3:*)", "Bash(ls:*)",
                 "Bash(grep:*)", "Bash(head:*)", "Bash(tail:*)", "Bash(wc:*)", "Bash(sleep:*)"]
        extra = ["--permission-mode", "acceptEdits", "--add-dir", f"{self.dir}/opus-state",
                 "--disallowedTools", "Bash(rm:*)", "Bash(pkill:*)", "Bash(killall:*)", "Bash(kill:*)",
                 "Bash(git:*)", "Bash(cmake:*)", "Bash(ninja:*)", "Bash(codesign:*)", "Bash(open:*)"]
        os.makedirs(f"{self.dir}/opus-state", exist_ok=True)
        result, why = self.claude_call("opus", prompt, jobrunner.OPUS, tools, extra, args.opus_seconds,
                                       env={"BOT_STATE_DIR": f"{self.dir}/opus-state", "BOT_LANE": "0"})
        changed = [part for part, value in fingerprint(self.map).items() if guard.get(part) != value]
        if changed:
            text = f"{', '.join(changed)} changed while Opus ran (a person or the autopilot may have changed it too)"
            fatal = [part for part in changed if part in FATAL]
            alert(f"Recipe job {self.id}: {text}" + (": the job fails" if fatal else ""), job=self.id)
            if fatal:
                self.end("failed", text)
                return 1
        if why:
            unavailable = why.startswith("Claude unavailable")
            if unavailable:
                pause(1)
            self.end("failed", why, spent=not unavailable)
            return 1
        self.save(opus_said=(result.get("result") or "")[-3000:])
        return self.answered(base, before, "Opus")

    def answered(self, base, before, by):
        """answer.json is there: a note ends the job; route steps, a reorder or a recipe go to the checks."""
        try:
            text = text_of(f"{self.dir}/answer.json")
        except OSError:
            text = None
        answer, why = recipes.parse_answer(text)
        if why:
            self.end("failed", f"{by} wrote no usable answer.json: {why}")
            return 1
        if answer.get("task", self.task_id) != self.task_id:
            self.end("failed", f"the answer is for task {answer.get('task')}, not {self.task_id}")
            return 1
        self.save(answer=answer)
        if answer["kind"] in ("bug", "needs_person"):
            note = str(answer.get("note") or "")[:2000]
            what = "a co-op bug" if answer["kind"] == "bug" else "needs a person"
            self.save(kind=answer["kind"])
            self.end("needs person", f"Opus: {what}: {note}", status="needs person")
            alert(f"Recipe job {self.id} ({self.map} {self.task_id}): Opus says {what}: {note[:300]}", job=self.id)
            return 1
        candidate, memory, why = self.candidate(answer, base)
        if why:
            self.end("failed", f"the answer fails the checks: {why}")
            return 1
        if memory is not None:
            self.save(recipe_keys=self.recipe_keys)
        return self.prove(answer, candidate, memory, before)

    def build(self, answer, route, doc):
        """(route, task list, None) with a route or reorder answer applied, or (None, None, why)."""
        if answer["kind"] == "route":
            old = [s for s in route["steps"] if s.get("task") == self.task_id]
            errors = recipes.validate_steps(answer.get("steps"), self.task_id, old)
            if errors:
                return None, None, "; ".join(errors[:6])
            patched, _, _ = recipes.apply_patch(route, self.task_id, answer["steps"], answer.get("after_task"))
            return patched, doc, None
        errors = recipes.validate_reorder(answer, doc, route)
        if errors:
            return None, None, "; ".join(errors[:6])
        patched, new_doc, _, _ = recipes.apply_reorder(route, doc, self.task_id, answer["after"], answer.get("steps"),
                                                       answer.get("needs"))
        return patched, new_doc, None

    def candidate(self, answer, base):
        """(route, memory, None) to prove, or (None, None, why)."""
        if answer["kind"] in ("route", "reorder"):
            doc = getattr(self, "doc", None) or read_json(f"{self.dir}/base-tasks.json")
            route, _, why = self.build(answer, base, doc)
            return route, None, why
        if not recipes.task_steps(base, self.task_id):
            return None, None, "a planner recipe needs a route step for the task to fail first; write route steps"
        nums = None
        dump = f"{self.dir}/input/ents.jsonl"
        if os.path.exists(dump):
            nums = {json.loads(line)["num"] for line in text_of(dump).split("\n") if line.startswith('{"num"')}
        errors = recipes.validate_recipe(answer.get("actions"), nums)
        if errors:
            return None, None, "; ".join(errors[:6])
        memory = read_json(f"{self.args.source_state}/planner/{self.map}.json", {}) or {}
        keys = [k for k in memory if str(k).split("|")[0] == self.task_id]
        if not keys:
            return None, None, ("the planner memory has no situation for this task yet (a recipe replays only where "
                                "the planner was asked before): write route steps")
        self.recipe_keys = keys
        return base, recipes.seed_memory(memory, self.task_id, keys, answer["actions"], self.id), None

    def proof_prereqs(self, answer):
        """The tasks the proof must see done on foot: the task's needs, transitively, in the task list as it would
        go live; for a reorder also the task it moves after (and that one's needs)."""
        doc = read_json(f"{self.dir}/base-tasks.json") or {}
        if answer["kind"] != "reorder":
            return recipes.prerequisites(doc, self.task_id)
        base = read_json(f"{self.dir}/base-route.json")
        new_doc = recipes.apply_reorder(base, doc, self.task_id, answer["after"], answer.get("steps"),
                                        answer.get("needs"))[1]
        return recipes.prerequisites(new_doc, self.task_id, extra=(answer["after"],))

    def prove(self, answer, candidate, memory, before):
        self.save(state="proving")
        self.status("proving")
        route, first, last = recipes.proof_route(candidate, self.task_id)
        self.prereqs = self.proof_prereqs(answer)
        self.save(proved_steps=route["steps"], prereqs=self.prereqs)   # what go_live checks the draft against
        proofs = []
        for n in range(PROOF_PASSES):
            self.say(f"proof run {n + 1} of {PROOF_PASSES}")
            proof = self.run_proof(f"proof{n + 1}", route, first, last, self.args.ports[2 + n], memory=memory)
            proofs.append({k: v for k, v in proof.items() if k != "route_steps"})
            self.save(proofs=proofs)
            self.say(f"proof run {n + 1} (run {proof['run']}): {'passed' if proof['passed'] else 'failed'}: {proof['why']}")
            if not proof["passed"]:
                self.end("failed", f"proof run {n + 1} of {PROOF_PASSES} failed (run {proof['run']}): {proof['why']}")
                return 1
        self.save(state="review")
        self.status("review")
        return self.review(answer, proofs, before)

    def review(self, answer, proofs, before):
        old = self.data.get("old_steps") or []
        prompt = f"""{text_of(f"{HERE}/jobs/recipe-review-brief.md")}

## The task ({self.map} {self.task_id}), from tools/bot/tasks/{self.map}.json
```json
{json.dumps(self.data.get('task_snapshot'), indent=1)}
```
Why the job started: {self.why}

## The task's steps before (in tools/bot/tasks/{self.map}.route.json)
```json
{json.dumps(old, indent=1)}
```

## The answer (answer.json), written by {'a person' if self.data.get('answer_by') == 'hand' else 'Opus'}
```json
{json.dumps(answer, indent=1)[:20000]}
```

## What Opus said
{self.data.get('opus_said') or '(no Opus call in this job)'}

## The reproduction before the change (run {before.get('run')}): {before.get('why')}
{chr(10).join(before.get('events', [])[-25:])}
"""
        for proof in proofs:
            prompt += (f"\n## {proof['name']} (run {proof['run']}, folder {proof['runDir']}): {proof['why']}; "
                       f"task status {proof['status']}\n" + "\n".join(proof["events"][-40:]) + "\n")
        prompt += (f"\nThe job folder (your current directory) holds input/ (what Opus saw), answer.json and the proof "
                   f"runs' state folders; read any file you need.\n")
        result, why = self.claude_call("review", prompt, jobrunner.FABLE, ["Read", "Glob", "Grep", f"Read(/{ROOT}/**)"],
                                       ["--permission-mode", "plan"], self.args.review_seconds)
        if why:
            unavailable = why.startswith("Claude unavailable")
            if unavailable:
                pause(1)
            self.end("failed", "the review did not run: " + why, spent=not unavailable)
            return 1
        text = result.get("result") or ""
        self.save(review=text)
        said = recipes.verdict(text)
        self.say(f"Fable says {said or 'nothing clear'}")
        if said != "merge":
            self.end("failed", "Fable says " + (said or "nothing clear") + ": " + " ".join(text.strip().split("\n")[-8:])[-600:])
            return 1
        return self.go_live(answer)

    def go_live(self, answer):
        if answer["kind"] == "recipe":
            path = f"{self.args.live_state}/planner/{self.map}.json"
            with locked(path):
                memory = read_json(path, {}) or {}
                keys = self.data.get("recipe_keys") or []      # the situations the proof replayed it in
                write_json(path, recipes.seed_memory(memory, self.task_id, keys, answer["actions"], self.id))
            self.keep_live(answer)
            self.end("live", None)
            self.say(f"live: the planner recipe is in {path}")
            return 0
        path = f"{TASKS_DIR}/{self.map}.route.json"
        tasks_path = f"{TASKS_DIR}/{self.map}.json"
        with locked(path), locked(tasks_path):
            current, doc_now = read_json(path), read_json(tasks_path)
            snapshot = read_json(f"{self.dir}/base-tasks.json")
            patched, new_doc, why = self.build(answer, current, doc_now) if current and doc_now else (None, None, "gone")
            same = recipes.same_task(self.data.get("task_snapshot"), task_of(doc_now, self.task_id))
            if answer["kind"] == "reorder":
                same = same and recipes.same_task(task_of(snapshot, answer["after"]), task_of(doc_now, answer["after"]))
            # the proof played the route up to the end of the task: exactly that must be what goes live
            proved = patched and recipes.proof_route(patched, self.task_id)[0]["steps"] == self.data.get("proved_steps")
            if why or not same or not proved:
                self.end("failed", "the task list or the route before the task changed while the job ran (taskgen "
                                   "regenerated them): not applied; the answer is kept in the job file"
                                   + (f" ({why})" if why else ""))
                return 1
            first, last = recipes.task_steps(patched, self.task_id)[0], recipes.task_steps(patched, self.task_id)[-1]
            writes = [(path, patched)] + ([(tasks_path, new_doc)] if answer["kind"] == "reorder" else [])
            backup = f"{ROOT}/bot-state/backup-toolsbot"
            os.makedirs(backup, exist_ok=True)
            for target, data in writes:
                name = os.path.basename(target)
                shutil.copyfile(target, f"{self.dir}/{name}.before-live")
                shutil.copyfile(target, f"{backup}/{name}.{time.strftime('%Y%m%d-%H%M%S')}.recipe-{self.id}")
                tmp = f"{target}.recipe{os.getpid()}"
                with open(tmp, "w") as f:
                    json.dump(data, f, indent=1)
                json.loads(text_of(tmp))
                os.replace(tmp, target)
        self.keep_live(answer)
        self.end("live", None)
        self.say(f"live: steps {first + 1}-{last + 1} of tools/bot/tasks/{self.map}.route.json"
                 + (f"; {self.task_id} now after {answer['after']} in tools/bot/tasks/{self.map}.json"
                    if answer["kind"] == "reorder" else ""))
        if not self.args.no_full:
            self.full_run(patched)
        return 0

    def keep_live(self, answer):
        path = f"{LIVE_DIR}/{self.map}.json"
        with locked(path):
            doc = read_json(path, {}) or {}
            if answer["kind"] == "route":
                body = {"steps": answer["steps"], "after_task": answer.get("after_task")}
            elif answer["kind"] == "reorder":       # recipes.apply_reorder(route, doc, task, after, steps, needs)
                body = {"after": answer["after"], "steps": answer.get("steps"), "needs": answer.get("needs")}
            else:
                body = {"actions": answer["actions"]}
            doc[self.task_id] = {"job": self.id, "at": now(), "kind": answer["kind"], **body}
            write_json(path, doc)

    def full_run(self, route):
        """The existing rule: the draft goes to routes/<map>.json only after a run with it reaches the next map."""
        self.say("a full run of the patched draft route (for routes/)")
        self.status("live", full="running")
        folder = f"{self.dir}/full"
        os.makedirs(folder, exist_ok=True)
        result = headless_run(folder, route, self.map, self.args.ports[4], self.app, FULL_MINUTES,
                              seed_from=self.args.source_state, on_pid=lambda pid: self.save(running_pid=pid,
                                                                                              running="full"),
                              supervisor=self.args.supervisor)
        final = result.get("final") or f"exit {result['exit']}"
        reached = final.startswith("reached ")
        dest = f"{ROUTES_DIR}/{self.map}.json"
        copied = False
        if reached and not os.path.exists(dest):
            with locked(dest):
                shutil.copyfile(f"{folder}/route.json", dest + ".recipe.tmp")
                os.replace(dest + ".recipe.tmp", dest)
            copied = True
        self.save(full={"run": result["run"], "final": final, "copied": copied}, running_pid=None, running=None)
        self.status("live", full=final + ("; copied to routes/" if copied else ""))
        self.say(f"full run {result['run']}: {final}" + ("; copied to routes/" if copied else
                 ("; routes/ already has a route: left as it is" if reached else "; not copied to routes/")))

    # -------------------------------------------------------------- the brief

    def brief(self, task, before, files):
        rules = text_of(f"{HERE}/jobs/recipe-rules.md")
        listing = "\n".join(f"- `input/{name}`: {what}" for name, what in files)
        return f"""{rules}

## This job: {self.id}
- Map {self.map}, task {self.task_id}. Why the job started: {self.why}.
- Your working directory: {self.dir}. Write `answer.json` there.
- Try an answer (one headless run, up to {TRY_MINUTES} min; give the Bash call a 600000 ms timeout):
  `python3 {HERE}/reciperunner.py try {self.dir}`
  It runs on your own port ({self.args.ports[1]}) and state folder (try1/, try2/, ... in your directory); one try
  at a time. It prints PASSED or FAILED with the reason, the task's status and the task's events.

## The task
```json
{json.dumps(task, indent=1)}
```

## The reproduction run on the current draft route (run {before.get('run')}, {before.get('runDir')})
Result: {before.get('why')}; the task's status: {before.get('status')}. Its events from the task's first step:
{chr(10).join('    ' + e for e in before.get('events', [])[-40:])}

## Your input (in {self.dir}/input)
{listing}
"""


# ------------------------------------------------------------------ Opus's try

def try_answer(folder, args):
    """One headless run of the answer in folder/answer.json on the try port: prints what the proof would say."""
    job = read_json(f"{folder}.json") or {}
    mapname, task_id = job.get("map"), job.get("task")
    base = read_json(f"{folder}/base-route.json")
    if not mapname or not base:
        print(f"no job at {folder}")
        return 2
    try:
        text = text_of(f"{folder}/answer.json")
    except OSError:
        print("write answer.json first")
        return 2
    answer, why = recipes.parse_answer(text)
    if why:
        print(why)
        return 2
    if answer["kind"] not in ("route", "recipe", "reorder"):
        print("a note is not tried; it ends the job as it is")
        return 0
    source = job.get("source_state") or args.source_state     # Opus's own BOT_STATE_DIR has no level memory
    fake = argparse.Namespace(source_state=source, dry_run=True)
    job_obj = RecipeJob.__new__(RecipeJob)
    job_obj.args, job_obj.map, job_obj.task_id, job_obj.dir = fake, mapname, task_id, folder
    candidate, memory, why = RecipeJob.candidate(job_obj, answer, base)
    if why:
        print(f"the checks refuse it: {why}")
        return 1
    route, first, last = recipes.proof_route(candidate, task_id)
    n = len(glob.glob(f"{folder}/try*")) + 1
    target = f"{folder}/try{n}"
    os.makedirs(target, exist_ok=True)
    app = app_copy(folder, job.get("app") or args.app)
    port = (job.get("ports") or args.ports)[1]
    result = headless_run(target, route, mapname, port, app, TRY_MINUTES, seed_from=source,
                          memory=memory, supervisor=args.supervisor, lock_wait=TRY_LOCK_WAIT)
    if result is None:
        print(f"busy: another helper's game run holds the shared run lock; nothing was run. Try again in a few "
              f"minutes (this is try {n}).")
        return 3
    verdict = judge(result, mapname, task_id, first, last, len(route["steps"]), route,
                    RecipeJob.proof_prereqs(job_obj, answer))
    print(f"try {n}: {'PASSED' if verdict['passed'] else 'FAILED'}: {verdict['why']}")
    print(f"task status: {verdict['status']}; run {verdict['run']}; final: {verdict['final']}")
    print(f"run folder: {verdict['runDir']} (events.jsonl, host.log, guest.log)")
    print(f"the task is steps {first + 1}-{last + 1} of {len(route['steps'])}; its events:")
    for line in verdict["events"]:
        print("   ", line)
    return 0 if verdict["passed"] else 1


# ------------------------------------------------------------------ proving the draft as it is

def task_report(route, texts, statuses):
    """[(task, status, passed, why)] for every task with steps in the (cut) route, in route order."""
    out, seen = [], []
    for step in route["steps"]:
        if step.get("task") and step["task"] not in seen:
            seen.append(step["task"])
    for tid in seen:
        where = recipes.task_steps(route, tid)
        passed, why = recipes.proof_passed(texts, statuses.get(tid), where[0], where[-1], len(route["steps"]))
        out.append((tid, statuses.get(tid), passed, why))
    return out


def prove_draft(args, mapname, task_id):
    """The draft route as it is, cut after the task, PROOF_PASSES headless runs under the run lock: does it pass the
    task on foot? Nothing is reviewed or written; every task on the way is reported (status, on foot or why not)."""
    base = read_json(f"{TASKS_DIR}/{mapname}.route.json")
    route, first, last = recipes.proof_route(base, task_id)
    folder = f"{RECIPES}/proofs/{mapname}-{task_id}-{time.strftime('%Y%m%d-%H%M%S')}"
    os.makedirs(folder, exist_ok=True)
    write_json(f"{folder}/route.json", route)
    app = app_copy(folder, args.app)
    journal("dev", f"Recipe proof of the draft {mapname} {task_id} (steps {first + 1}-{last + 1}): "
                   f"{PROOF_PASSES} runs")
    results = []
    for n in range(PROOF_PASSES):
        run = headless_run(f"{folder}/proof{n + 1}", route, mapname, args.ports[2 + n], app, PROOF_MINUTES,
                           seed_from=args.source_state, supervisor=args.supervisor)
        progress = read_json(f"{run['state']}/tasks/{mapname}.json", {}) or {}
        statuses = {i.get("id"): i.get("status") for i in (progress.get("last") or {}).get("items", [])}
        report = task_report(route, run["texts"], statuses)
        verdict = judge(run, mapname, task_id, first, last, len(route["steps"]), route,
                        recipes.prerequisites(read_json(f"{TASKS_DIR}/{mapname}.json"), task_id))
        results.append({"run": run["run"], "runDir": run["runDir"], "final": run["final"], "passed": verdict["passed"],
                        "why": verdict["why"], "tasks": report})
        write_json(f"{folder}/results.json", results)
        print(f"proof {n + 1}: run {run['run']}: {task_id} {'PASSED' if verdict['passed'] else 'FAILED'}: "
              f"{verdict['why']}", flush=True)
        for tid, status, ok, why in report:
            print(f"    {tid}: {status}; {'on foot' if ok else why}", flush=True)
        journal("dev", f"Recipe proof of the draft {mapname} {task_id}, run {run['run']}: "
                       f"{'passed on foot' if verdict['passed'] else verdict['why']}")
    return 0 if all(r["passed"] for r in results) else 1


# ------------------------------------------------------------------ main

def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("command", nargs="?", default="run", choices=("run", "try", "scan", "prove"))
    parser.add_argument("folder", nargs="?", default=None, help="try: the job folder")
    parser.add_argument("--claude", default=os.path.expanduser("~/.local/bin/claude"))
    parser.add_argument("--task", default=None, help="<map>:<task> by hand (a person: no hold or brake check)")
    parser.add_argument("--force", action="store_true", help="with --task: start even without the trigger")
    parser.add_argument("--source-state", default=STATE_DIR, help="where the progress, planner memory and "
                                                                  "decisions are read (default: BOT_STATE_DIR)")
    parser.add_argument("--live-state", default=STATE_DIR, help="whose planner memory a live recipe goes into")
    parser.add_argument("--app", default=APP)
    parser.add_argument("--port", type=int, default=PORTS[0], help="the first of 5 ports, 10 apart")
    parser.add_argument("--supervisor", default=SUPERVISOR)
    parser.add_argument("--opus-seconds", type=int, default=OPUS_SECONDS)
    parser.add_argument("--review-seconds", type=int, default=REVIEW_SECONDS)
    parser.add_argument("--no-full", action="store_true", help="skip the full run after going live")
    parser.add_argument("--dry-run", action="store_true", help="stop after the reproduction and print the brief")
    parser.add_argument("--answer", default=None, help="with --task: a person's answer.json (no reproduction, no Opus)")
    args = parser.parse_args(argv)
    args.claude = os.path.abspath(args.claude) if os.path.exists(args.claude) else args.claude
    args.ports = [args.port + 10 * n for n in range(5)]
    os.makedirs(JOBS_DIR, exist_ok=True)
    stop_on_sigterm()
    if args.command == "try":
        return try_answer(os.path.abspath(args.folder.rstrip("/")), args)
    if args.command == "prove":
        mapname, _, task_id = (args.task or "").partition(":")
        return prove_draft(args, mapname, task_id)
    if args.command == "scan":
        for found in scan(args.source_state):
            print(*found)
        return 0
    found = scan(args.source_state)
    if args.answer and not args.task:
        log("--answer needs --task")
        return 2
    if args.task:
        mapname, _, task_id = args.task.partition(":")
        why = next((w for m, t, w in found if (m, t) == (mapname, task_id)), None)
        mine = recipes.task_jobs(all_jobs(), mapname, task_id)
        if any(recipes.is_open(j) for j in mine):
            log(f"{args.task} already has an open job")
            return 1
        if not why and not args.force:
            log(f"{args.task} does not meet the trigger (use --force to start it by hand)")
            return 1
        why = why or "started by hand (--force): no trigger met"
    else:
        if check_brake():
            log("nothing to do: the brake set the hold")
            return 1
        if not recipes.can_start(day(), time.time()):
            d = day()
            log("nothing to do: " + (f"held ({d['hold'].get('why')})" if d.get("hold") else
                                     f"paused ({d.get('pause_why')})"))
            return 1
        if not found:
            log("nothing to do: no task meets the trigger")
            return 1
        for m, t, w in found[1:]:
            set_status(m, t, "queued", why=w)
        mapname, task_id, why = found[0]
    write_json(PID_FILE, {"pid": os.getpid(), "at": now(), "task": f"{mapname}:{task_id}"})
    return RecipeJob(args, mapname, task_id, why).run()


if __name__ == "__main__":
    sys.exit(main())
