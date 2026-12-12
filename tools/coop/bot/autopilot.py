#!/usr/bin/env python3
"""Keeps the bots testing with nobody at the keyboard: started by launchd (com.jedicoop.autopilot), it runs
until bot-state/STOP exists or launchd stops it.

- The main pair (lane 0, the one with sound that the dashboard shows first) roams the campaign level by level.
  When a run ends on a bug, a crash or a hang, it goes on from the next level, and after the last level from the
  first: everything that can be tested despite open bugs is tested again and again.
- A fleet of 3 more pairs plays the whole campaign over and over, alternating a roaming pass (walk every
  waypoint, fight) with a pass on routes or the exit.
- The dashboard is kept up on the local network (port 8777).
- Disk: old run folders go (not those a bug record points to); below 10 GB free everything waits.

All of it uses the game copy in ~/jedi-coop/bot-app, so builds made while developing do not disturb the runs.
Bugs land in bot-state/bugs like any other run's; nothing here changes code.

  launchctl bootout gui/$(id -u)/com.jedicoop.autopilot      stop it (or: touch ~/jedi-coop/bot-state/STOP)
"""
import contextlib
from oscompat import fcntl
import glob
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import BUGS_DIR, CAMPAIGN, LIVE, ROOT, RUNS_DIR, STATE_DIR, alert, journal, now, read_json, write_json  # noqa: E402
import jobs  # noqa: E402
import stuckstats  # noqa: E402
import unstick  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
APP = f"{ROOT}/bot-app/JediOutcast/openjo_sp.arm64.app"
STOP = f"{STATE_DIR}/STOP"
CHILDREN = f"{STATE_DIR}/autopilot-children.json"   # pids of the main pair and the fleet, for the next start
LOG = f"{STATE_DIR}/autopilot.log"
RUNS_KEEP_BYTES = 4 * 1024 ** 3        # keep at most this much in bot-runs/
MIN_FREE_BYTES = 10 * 1024 ** 3
FLEET_LANES = 3
SETTINGS = f"{STATE_DIR}/settings.json"   # a person's settings, read every loop: {"fleet_lanes": 0..3}


def setting(key, default):
    """One value from bot-state/settings.json (a person's settings, read every loop), else default."""
    try:
        with open(SETTINGS) as f:
            return json.load(f).get(key, default)
    except (OSError, ValueError, AttributeError):
        return default


def fleet_lanes():
    """How many extra pairs the fleet runs (0: only the main pair plays). bot-state/settings.json, else FLEET_LANES."""
    try:
        with open(SETTINGS) as f:
            return max(0, min(FLEET_LANES, int(json.load(f).get("fleet_lanes", FLEET_LANES))))
    except (OSError, ValueError, TypeError, AttributeError):
        return FLEET_LANES
SEMIF_DIR = f"{ROOT}/tools/semif"
BOT = f"{ROOT}/wt/bot"                      # the branch everything builds from; its build/ feeds bot-app
BOT_APP = f"{ROOT}/bot-app"
MERGE_LOCK = f"{STATE_DIR}/merge.lock"      # common.locked's file is MERGE_LOCK + ".lock"; people take it too
JOBS_DIR = f"{STATE_DIR}/unstick/jobs"
JOB_PID = f"{JOBS_DIR}/running.json"        # the jobrunner the autopilot started (it outlives an autopilot restart)
RECIPE_PID = f"{STATE_DIR}/planner/recipes/running.json"   # the reciperunner.py the autopilot started
RECIPE_DAY = f"{STATE_DIR}/planner/recipes-day.json"       # the recipe jobs' own hold (not the fix jobs' day.json)
TRAILER = "Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>"
TOOL_PATH = f"{os.path.expanduser('~')}/.local/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
SEMIF_PORT = 8778
SEMIF_MEMORY = f"{STATE_DIR}/unstick/semif-memory.json"
REFRESH = f"{STATE_DIR}/refresh-pending.json"     # a bot-app refresh not done yet: a restarted autopilot finishes it


def log(text):
    with open(LOG, "a") as f:
        f.write(f"[{now()}] {text}\n")


def port_open(port):
    with socket.socket() as s:
        s.settimeout(1)
        return s.connect_ex(("127.0.0.1", port)) == 0


def start(cmd, logname, env=None):
    return subprocess.Popen(cmd, cwd=HERE, stdout=open(f"{STATE_DIR}/{logname}", "a"), stderr=subprocess.STDOUT,
                            env=dict(os.environ, **(env or {})), start_new_session=True)


def run_size():
    total = 0
    for root, _, files in os.walk(RUNS_DIR):
        for name in files:
            try:
                total += os.path.getsize(os.path.join(root, name))
            except OSError:
                pass
    return total


def clean_runs():
    """Oldest run folders first, never one a bug record or a running supervisor points to."""
    keep = set()
    for path in glob.glob(f"{BUGS_DIR}/*.json"):
        bug = read_json(path) or {}
        if bug.get("lastRun"):
            keep.add(bug["lastRun"])
    for path in [LIVE] + glob.glob(f"{STATE_DIR}/live-*.json"):
        live = read_json(path) or {}
        if live.get("run") and not live.get("final"):
            keep.add(live["run"])
    for path in glob.glob(f"{STATE_DIR}/playbooks/*.json"):
        # the latest run of every playbook segment: a segment job's evidence
        for entry in (read_json(path) or {}).values():
            if isinstance(entry, dict) and entry.get("lastRun"):
                keep.add(entry["lastRun"])
    size = run_size()
    for run in sorted(os.listdir(RUNS_DIR)):
        if size <= RUNS_KEEP_BYTES:
            break
        if run in keep or not os.path.isdir(f"{RUNS_DIR}/{run}"):
            continue
        folder = f"{RUNS_DIR}/{run}"
        freed = sum(os.path.getsize(os.path.join(r, f)) for r, _, fs in os.walk(folder) for f in fs)
        shutil.rmtree(folder, ignore_errors=True)
        size -= freed
        log(f"removed old run {run} ({freed // 1024 // 1024} MB)")


def disk_ok():
    return shutil.disk_usage(ROOT).free > MIN_FREE_BYTES


def next_level(mapname):
    if mapname not in CAMPAIGN:
        return CAMPAIGN[0]
    return CAMPAIGN[(CAMPAIGN.index(mapname) + 1) % len(CAMPAIGN)]


class Autopilot:
    def __init__(self):
        self.main = None            # the main pair's supervisor
        # settings.json "main_start": the level the main pair starts on when the autopilot starts (a go-live restart
        # resumes a campaign pass there instead of at its first level)
        start = setting("main_start", None)
        self.main_map = start if start in CAMPAIGN else CAMPAIGN[0]
        self.fleet = None
        self.fleet_pass = 0
        self.dashboard = None
        self.stopping = False
        self.semif = None           # SemIf when this autopilot started it (it is never stopped with the children)
        self.semif_retry_at = 0
        self.semif_memory_at = 0
        self.job = None             # the running jobrunner.py
        self.recipe = None          # the running reciperunner.py (a level recipe job)
        self.recipe_scan_at = 0
        self.sw = {}                # segwriter workers: k -> (process, started, do not start before)
        self.refresh_pending = (read_json(REFRESH, {}) or {}).get("why")   # why bot-app must be refreshed first
        self.told = {}              # reason -> when it was last logged (once an hour)
        self.watch_at = 0

    def keep_dashboard(self):
        if not port_open(8777):
            self.dashboard = start([sys.executable, f"{HERE}/dashboard.py", "--host", "0.0.0.0"], "dashboard.log")
            log("dashboard started")

    def keep_semif(self):
        """SemIf (the local model the stuck bots ask) answers on port 8778: started when it does not, and restarted
        when it died. It serves every pair and is slow to load, so stopping the children leaves it running. Once an
        hour a memory line: its RSS, the Mac's free plus inactive memory, and how many headless games run.
        settings.json "semif": false keeps it off (its memory goes to the planner's bigger model); the stuck bots then
        use the fixed order of moves."""
        if setting("semif", True) is False:
            return
        if semif_answers():
            self.semif_retry_at = 0
            if time.time() - self.semif_memory_at > 3600:
                self.semif_memory_at = time.time()
                note_semif_memory()
            return
        if time.time() < self.semif_retry_at or port_open(SEMIF_PORT):
            return          # busy loading or deciding (the port is taken), or a failed start a while ago
        if self.semif and self.semif.poll() is None:
            return          # ours is still loading
        env = dict(os.environ, HF_HOME=f"{SEMIF_DIR}/hf")
        try:
            self.semif = subprocess.Popen([f"{SEMIF_DIR}/.venv/bin/python", f"{HERE}/semif_service.py"], cwd=SEMIF_DIR,
                                          stdout=open(f"{STATE_DIR}/semif.log", "a"), stderr=subprocess.STDOUT,
                                          env=env, start_new_session=True)
        except OSError as error:
            log(f"semif could not start: {error}")
            self.semif_retry_at = time.time() + 600
            return
        deadline = time.time() + 120
        while time.time() < deadline and self.semif.poll() is None and not semif_answers():
            time.sleep(2)
        if semif_answers():
            log(f"semif started (pid {self.semif.pid})")
        else:
            log(f"semif did not answer within 120 s (pid {self.semif.pid}, exit {self.semif.poll()}): trying again in 10 min")
            self.semif_retry_at = time.time() + 600

    def set_refresh(self, why):
        self.refresh_pending = why
        if why:
            write_json(REFRESH, {"why": why, "at": now()})
        else:
            try:
                os.remove(REFRESH)
            except OSError:
                pass

    def alert(self, key, text):
        """A warning in status.json's alerts and the journal (once an hour per key) and the log (always)."""
        log(text)
        if time.time() - self.told.get("alert-" + key, 0) > 3600:
            self.told["alert-" + key] = time.time()
            alert(text)

    def tell(self, key, text):
        """Logs a waiting reason once an hour."""
        if time.time() - self.told.get(key, 0) > 3600:
            self.told[key] = time.time()
            log(text)

    def keep_jobs(self):
        """One Opus job at a time (jobrunner.py), while there is an Opus case and no pause is on."""
        if self.job and self.job.poll() is None:
            return
        if self.job:
            log(f"Opus job runner ended (exit {self.job.returncode})")
            self.job = None
        if job_running() or self.refresh_pending:
            return
        day = read_json(f"{JOBS_DIR}/day.json", {}) or {}
        if not jobs.can_start(day, time.time()):
            self.tell("pause", f"Opus jobs held: {day['hold'].get('why')}" if day.get("hold") else
                      f"Opus jobs paused: {day.get('pause_why') or 'Claude was unavailable'}")
            return
        stores = {}
        for path in glob.glob(f"{STATE_DIR}/unstick/*.json"):
            name = os.path.basename(path)[:-5]
            if not name.startswith("semif"):
                stores[name] = read_json(path, {}) or {}
        if not jobs.pick_case(stores, all_jobs()):
            return
        os.makedirs(JOBS_DIR, exist_ok=True)
        self.job = start([sys.executable, f"{HERE}/jobrunner.py"], "jobrunner.log", env={"PATH": TOOL_PATH})
        write_json(JOB_PID, {"pid": self.job.pid, "at": now()})
        log(f"Opus job runner starts (pid {self.job.pid})")

    def keep_recipes(self):
        """One level recipe job at a time (reciperunner.py), while a task meets the trigger and recipes-day.json
        has no hold or pause. Its own hold: the fix jobs' hold does not stop it. Scans once a minute (the scan keeps
        the per-run failure ledger)."""
        if self.recipe and self.recipe.poll() is None:
            return
        if self.recipe:
            log(f"recipe job runner ended (exit {self.recipe.returncode})")
            self.recipe = None
        if recipe_running() or self.refresh_pending or time.time() - self.recipe_scan_at < 60:
            return
        self.recipe_scan_at = time.time()
        try:
            import recipes
            import reciperunner
            found = reciperunner.scan()
            day = read_json(RECIPE_DAY, {}) or {}
            if not recipes.can_start(day, time.time()):
                self.tell("recipe-hold", f"recipe jobs held: {day['hold'].get('why')}" if day.get("hold") else
                          f"recipe jobs paused: {day.get('pause_why')}")
                return
        except Exception as error:     # a broken recipe module must never stop the autopilot
            self.tell("recipe-error", f"recipe jobs: {type(error).__name__}: {error}")
            return
        if not found:
            return
        self.recipe = start([sys.executable, f"{HERE}/reciperunner.py"], "reciperunner.log", env={"PATH": TOOL_PATH})
        write_json(RECIPE_PID, {"pid": self.recipe.pid, "at": now()})
        log(f"recipe job runner starts (pid {self.recipe.pid}): {found[0][0]} {found[0][1]} ({found[0][2]})")

    def refresh_app(self, why):
        """bot-app from wt/bot/build, the safe way: the children stopped and every bot-app game gone, install,
        codesign, the headless copy removed; the next loop restarts the children. The caller holds the merge lock.
        False (and refresh_pending set) while games still run from bot-app."""
        self.set_refresh(why)
        self.stop_children()
        self.main = self.fleet = None       # restarted by the next loop: the main pair on the same level
        deadline = time.time() + 900        # a job's proof run on bot-app ends within 12 min
        while bot_app_busy() and time.time() < deadline:
            time.sleep(5)
        if bot_app_busy():
            self.alert("refresh-busy", f"bot-app refresh ({why}) waits: games still run from bot-app after 15 min "
                                       f"(pids {bot_app_pids()})")
            return False
        steps = [["cmake", "--install", f"{BOT}/build", "--prefix", BOT_APP],
                 ["codesign", "--force", "--deep", "-s", "-", f"{BOT_APP}/JediOutcast/openjo_sp.arm64.app"]]
        for cmd in steps:
            code, out = run_cmd(cmd, timeout=900)
            if code:
                self.alert("refresh-failed", f"bot-app refresh ({why}) failed at {cmd[0]}: {out[-400:]}")
                return False
        shutil.rmtree(f"{BOT_APP}/JediOutcast/openjo_sp-headless.app", ignore_errors=True)
        self.set_refresh(None)
        log(f"bot-app refreshed from wt/bot/build ({why}); the fleet restarts on it")
        journal("run", f"autopilot: bot-app refreshed ({why})")
        return True

    def retry_refresh(self):
        if not self.refresh_pending:
            return
        with try_lock(MERGE_LOCK) as got:
            if got:
                self.refresh_app(self.refresh_pending)
            else:
                self.tell("refresh-lock", "bot-app refresh waits for the merge lock")

    def merge_ready(self):
        """Merges one "ready to merge" job into wt/bot, builds, tests, refreshes bot-app. Waits (never forces)
        while wt/bot has uncommitted changes or someone else holds the merge lock."""
        ready = sorted((j for j in all_jobs().values() if j.get("state") == "ready to merge"),
                       key=lambda j: j.get("ended") or "")
        if not ready or self.refresh_pending:
            return
        job = ready[0]
        with try_lock(MERGE_LOCK) as got:
            porcelain = run_cmd(["git", "-C", BOT, "status", "--porcelain"])[1] if got else ""
            reason = merge_blocked(porcelain, not got) or bot_tree_problem()
            if reason:
                self.tell("merge-" + job["id"], f"Opus job {job['id']} waits to merge: {reason}")
                return
            self.merge_job(job)

    def merge_job(self, job):
        before = run_cmd(["git", "-C", BOT, "rev-parse", "HEAD"])[1].strip()
        sha = job.get("reviewed")
        message = (f"bot: merge the Opus unstick fix {job['id']}\n\nReviewed by Fable (VERDICT: merge) at "
                   f"{(sha or '')[:12]}; merged by the autopilot.\n\n{TRAILER}")
        set_job(job["id"], merge_before=before, merging_at=now())
        why = None
        if not sha:
            why = "no reviewed commit recorded: only the commit Fable reviewed is merged"
        else:
            # the commit Fable reviewed, not the branch (which could have moved since)
            code, out = run_cmd(["git", "-C", BOT, "merge", "--no-ff", "-m", message, sha])
            if code:
                run_cmd(["git", "-C", BOT, "merge", "--abort"])
                why = f"the merge failed: {out[-300:]}"
            else:
                why = build_and_test()
                if why:
                    self.undo(before, f"Opus job {job['id']}'s merge")
        if why:
            if job.get("worktree"):
                run_cmd(["git", "-C", BOT, "worktree", "remove", "--force", job["worktree"]])
            set_job(job["id"], state="failed", why=why, ended=now())
            set_case(job, status="needs a person", why=why)
            log(f"Opus job {job['id']} not merged: {why}")
            journal("dev", f"Opus job {job['id']} failed to merge: {why}", job=job["id"])
            return
        merge = run_cmd(["git", "-C", BOT, "rev-parse", "HEAD"])[1].strip()
        set_job(job["id"], state="merged", merge=merge, merged_before=before, merged_at=time.time(), why=None)
        set_case(job, status="fixed", fix=merge, fixedAt=now())
        log(f"Opus job {job['id']} merged into bot as {merge[:8]}")
        if job.get("worktree"):
            run_cmd(["git", "-C", BOT, "worktree", "remove", "--force", job["worktree"]])
        where = job["key"].split(":", 1)[1]
        journal("dev", f"Opus fixed: {job.get('side', 'a bot')} stuck at {job['map']} {where}, by {merge[:8]} "
                       f"(job {job['id']})", job=job["id"])
        self.refresh_app(f"Opus fix {job['id']}")

    def watch_merges(self):
        """Each merged Opus fix: after 30 run-hours, stucks and crashes per run-hour against the 30 run-hours
        before it; worse by half: reverted the safe way. A job file's "force": "revert" reverts at once."""
        merged = [j for j in all_jobs().values() if j.get("state") == "merged"]
        forced = [j for j in merged if j.get("force") == "revert"]
        if not forced and time.time() - self.watch_at < 3600:
            return
        if not forced:
            self.watch_at = time.time()
        for job in forced or merged:
            if job.get("force") == "revert":
                verdict, before, after = "revert", None, None
            else:
                before, after = watch_windows(job.get("merged_at", time.time()))
                verdict = jobs.watch_verdict(before, after)
                set_job(job["id"], watch={"before": before, "after": after, "at": now()})
            if verdict == "keep":
                set_job(job["id"], state="kept")
                log(f"Opus fix {job['id']} kept after {after['hours']:.0f} run-hours")
            elif verdict == "revert":
                self.revert(job, "forced by hand" if before is None else
                            f"stucks {after['stucks']} / crashes {after['crashes']} in {after['hours']:.0f} run-hours "
                            f"after, {before['stucks']} / {before['crashes']} in {before['hours']:.0f} before")

    def undo(self, before, what):
        """wt/bot back to `before` after a merge or revert that did not build or test: only when the tree is still
        clean, and by git reset --keep (it never drops a change); else left for a person, with an alert."""
        porcelain = run_cmd(["git", "-C", BOT, "status", "--porcelain"])[1]
        if porcelain.strip():
            self.alert("undo", f"wt/bot NOT reset after {what}: uncommitted changes appeared "
                               f"({', '.join(porcelain.strip().split(chr(10))[:3])}); HEAD stays, a person must look")
            return False
        code, out = run_cmd(["git", "-C", BOT, "reset", "--keep", before])
        if code:
            self.alert("undo", f"wt/bot NOT reset after {what}: git reset --keep failed: {out[-300:]}")
            return False
        run_cmd(["cmake", "--build", f"{BOT}/build"], timeout=3600)
        return True

    def revert(self, job, why):
        with try_lock(MERGE_LOCK) as got:
            porcelain = run_cmd(["git", "-C", BOT, "status", "--porcelain"])[1] if got else ""
            reason = merge_blocked(porcelain, not got) or bot_tree_problem()
            if reason:
                self.tell("revert-" + job["id"], f"reverting Opus fix {job['id']} waits: {reason}")
                return
            before = run_cmd(["git", "-C", BOT, "rev-parse", "HEAD"])[1].strip()
            code, out = run_cmd(["git", "-C", BOT, "revert", "-m", "1", "--no-commit", job["merge"]])
            if not code:
                code, out = run_cmd(["git", "-C", BOT, "commit", "-q", "-m",
                                     f"bot: revert the Opus unstick fix {job['id']}\n\n{why}\n\n{TRAILER}"])
            if code:
                run_cmd(["git", "-C", BOT, "revert", "--abort"])
                self.tell("revert-" + job["id"], f"reverting Opus fix {job['id']} failed: {out[-300:]}")
                set_job(job["id"], force=None, why=f"the revert failed: {out[-300:]}")
                set_case(job, status="needs a person", why=f"the fix {job['merge'][:8]} could not be reverted")
                return
            failed = build_and_test()
            if failed:
                self.undo(before, f"the revert of Opus fix {job['id']}")
                set_job(job["id"], force=None, why=f"the revert did not build or test: {failed}")
                log(f"reverting Opus fix {job['id']} did not build or test: {failed}")
                return
            commit = run_cmd(["git", "-C", BOT, "rev-parse", "HEAD"])[1].strip()
            set_job(job["id"], state="reverted", revert=commit, reverted_at=time.time(), force=None, why=why)
            set_case(job, status="needs a person", why=f"the fix was reverted: {why}")
            log(f"Opus fix {job['id']} reverted as {commit[:8]}: {why}")
            journal("dev", f"Opus fix {job['id']} reverted ({why}); the spot needs a person", job=job["id"])
            self.refresh_app(f"revert of Opus fix {job['id']}")

    def keep_segwriter(self):
        """settings.json "segwriter": true runs "segwriter_workers" (default 1) segment jobs side by side, each on its
        own level. A worker that ended at once (nothing to do, the budget spent) or could not reach Claude (exit 75)
        is not started again for 30 minutes."""
        if setting("segwriter", False) is not True or self.refresh_pending:
            return
        for k in range(int(setting("segwriter_workers", 1))):
            proc, started, wait_until = self.sw.get(k, (None, 0, 0))
            if proc and proc.poll() is None:
                continue
            if proc:
                # a quick end waits 30 min only when there was nothing to do or Claude was out of reach; a quick
                # replay at simulation speed (about 30 s) is work done: the next job comes 2 min later
                said = (read_json(f"{STATE_DIR}/segjobs/worker-{k}.json", {}) or {}).get("phase") or ""
                idle = said.startswith("nothing to do") or "every segment passes" in said
                quick = time.time() - started < 180 and (idle or proc.returncode == 75)
                quick = quick or proc.returncode == 75
                pause = 1800 if quick else (120 if time.time() - started < 180 else 30)
                log(f"segment worker {k} ended (exit {proc.returncode})" + (f": waiting {pause // 60} min" if pause > 30 else ""))
                wait_until = time.time() + pause
                self.sw[k] = (None, started, wait_until)
            if time.time() < wait_until:
                continue
            proc = start([sys.executable, f"{HERE}/segwriter.py", "--worker", str(k)], f"segwriter{k or ''}.log",
                         env={"PATH": TOOL_PATH})
            self.sw[k] = (proc, time.time(), 0)
            log(f"segment worker {k} starts (pid {proc.pid})")

    def segwriter_procs(self):
        return [p for p, _, _ in self.sw.values() if p]

    def keep_main(self):
        if setting("main_pair", True) is False:
            # settings.json "main_pair": false: no main pair (its games draw a picture for the dashboard's video);
            # the segment workers play at simulation speed instead
            if self.main and self.main.poll() is None:
                self.main.send_signal(signal.SIGTERM)       # its supervisor stops its own two games
                log("main pair stopped: settings.json main_pair is false")
                journal("run", "autopilot: the main pair is off (main_pair false in settings)")
            return
        if self.main and self.main.poll() is None:
            return
        if self.main:
            live = read_json(LIVE) or {}
            stopped_on = live.get("map") or self.main_map
            final = live.get("final") or f"exit {self.main.returncode}"
            # a run that ended on its own map's trouble goes on from the next level; one that reached a new
            # level (roamed out) starts there
            self.main_map = stopped_on if final.startswith("reached") else next_level(stopped_on)
            log(f"main pair ended ({final}) on {stopped_on}; next {self.main_map}")
        if os.path.exists(f"{HERE}/playbooks/{self.main_map}.json"):
            # a level with a playbook: its proven segments, strictly (no cheats), as far as they go
            self.main = start([sys.executable, f"{HERE}/playbook.py", "--map", self.main_map, "--max-minutes", "240",
                               "--app", APP], "main-pair.log")
            log(f"main pair starts on {self.main_map} (playbook)")
            return
        # the main pair plays each level's task route (its objectives, shortcuts allowed) where no hand route exists;
        # the planner only when settings.json says so
        extra = ["--task-routes"] + (["--planner"] if setting("planner", False) is True else [])
        self.main = start([sys.executable, f"{HERE}/supervisor.py", "--map", self.main_map, "--roam", *extra,
                           "--max-minutes", "240", "--app", APP], "main-pair.log")
        log(f"main pair starts on {self.main_map}")

    def keep_fleet(self):
        lanes = fleet_lanes()
        if lanes == 0:
            if self.fleet and self.fleet.poll() is None:
                self.fleet.send_signal(signal.SIGTERM)      # each lane's supervisor stops its own two games
                log("fleet stopped: settings.json fleet_lanes is 0 (only the main pair plays)")
                journal("run", "autopilot: only the main pair plays (fleet_lanes 0 in settings)")
            return
        if self.fleet and self.fleet.poll() is None:
            return
        if self.fleet:
            log(f"fleet pass {self.fleet_pass} ended")
            self.fleet_pass += 1
        roam = self.fleet_pass % 2 == 0
        cmd = [sys.executable, f"{HERE}/fleet.py", "--lanes", str(lanes), "--app", APP, "--max-minutes", "15"]
        if roam:
            cmd.append("--roam")
        self.fleet = start(cmd, "fleet.log")
        journal("run", f"autopilot: fleet pass {self.fleet_pass} over the whole campaign "
                       f"({'roaming' if roam else 'routes or exits'})")
        log(f"fleet pass {self.fleet_pass} starts ({'roam' if roam else 'routes/exits'})")

    def note_children(self):
        pids = [proc.pid for proc in (self.main, self.fleet, self.semif, self.job, self.recipe, *self.segwriter_procs())
                if proc and proc.poll() is None]
        with open(CHILDREN, "w") as f:
            json.dump(pids, f)

    def stop_children(self):
        for proc in (self.main, self.fleet):
            if proc and proc.poll() is None:
                proc.send_signal(signal.SIGTERM)       # each supervisor stops its own two games
        deadline = time.time() + 60
        for proc in (self.main, self.fleet):
            while proc and proc.poll() is None and time.time() < deadline:
                time.sleep(1)

    def run(self):
        log("autopilot starts")
        stop_leftovers()
        journal("run", "autopilot starts: the bots keep testing on their own")
        last_clean = 0
        while not self.stopping and not os.path.exists(STOP):
            self.keep_dashboard()
            self.keep_semif()
            if time.time() - last_clean > 600:
                last_clean = time.time()
                clean_runs()
            if not disk_ok():
                log("less than 10 GB free: waiting")
                self.stop_children()
                time.sleep(600)
                continue
            self.retry_refresh()
            self.merge_ready()
            self.watch_merges()
            if self.refresh_pending:
                self.note_children()
                time.sleep(30)      # no child starts on a bot-app that is about to change
                continue
            self.keep_main()
            time.sleep(20)          # the main pair loads first, then the fleet joins
            self.keep_fleet()
            if setting("segwriter", False) is True:
                self.keep_segwriter()       # the playbook segments replace the Opus fix and recipe jobs
            else:
                self.keep_jobs()
                self.keep_recipes()
            self.note_children()
            time.sleep(10)
        log("autopilot stops")
        self.stop_children()
        journal("run", "autopilot stopped")


def merge_blocked(porcelain, lock_held):
    """Why a merge into wt/bot must wait, or None. porcelain: `git status --porcelain` there; lock_held: someone
    else holds bot-state/merge.lock."""
    if lock_held:
        return "someone else holds the merge lock (bot-state/merge.lock)"
    if porcelain.strip():
        return "wt/bot has uncommitted changes: " + ", ".join(porcelain.strip().split("\n")[:3])
    return None


@contextlib.contextmanager
def try_lock(path):
    """common.locked without waiting: yields True while held, False when someone else holds it."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".lock", "a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            yield False
            return
        try:
            yield True
        finally:
            fcntl.flock(lock, fcntl.LOCK_UN)


def run_cmd(cmd, timeout=600):
    try:
        done = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout,
                              env=dict(os.environ, PATH=TOOL_PATH))
        return done.returncode, done.stdout + done.stderr
    except subprocess.TimeoutExpired:
        return 124, f"timed out after {timeout} s"
    except OSError as error:
        return 127, str(error)


def build_and_test():
    """wt/bot's build and its CoopTests: None, or why it failed (a failing move_* or bot test, or a crash)."""
    code, out = run_cmd(["cmake", "--build", f"{BOT}/build"], timeout=3600)
    if code:
        return f"the build failed: {out[-400:]}"
    code, out = run_cmd([f"{BOT}/build/CoopTests"], timeout=600)
    failed = [line for line in out.split("\n") if line.startswith("[FAIL]")]
    if any(line.startswith(("[FAIL] move", "[FAIL] bot")) for line in failed) or (code and not failed):
        return "the unit tests failed: " + (", ".join(failed) or out[-300:])
    return None


def bot_tree_problem():
    """Why wt/bot is not fit to merge into, or None: it must be on branch bot, with no merge, rebase, cherry-pick or
    revert in progress (someone may be in the middle of one)."""
    branch = run_cmd(["git", "-C", BOT, "symbolic-ref", "--short", "-q", "HEAD"])[1].strip()
    if branch != "bot":
        return f"wt/bot is not on branch bot ({branch or 'detached HEAD'})"
    git_dir = run_cmd(["git", "-C", BOT, "rev-parse", "--absolute-git-dir"])[1].strip()
    for name in ("MERGE_HEAD", "rebase-merge", "rebase-apply", "CHERRY_PICK_HEAD", "REVERT_HEAD"):
        if git_dir and os.path.exists(os.path.join(git_dir, name)):
            return f"wt/bot has a {name} in progress"
    return None


def bot_app_pids():
    return subprocess.run(["pgrep", "-f", f"{BOT_APP}/"], capture_output=True, text=True).stdout.split()


def bot_app_busy():
    return bool(bot_app_pids())


def all_jobs():
    out = {}
    for path in glob.glob(f"{JOBS_DIR}/*.json"):
        data = read_json(path) or {}
        if isinstance(data, dict) and data.get("id") and data.get("key"):
            out[data["id"]] = data
    return out


def set_job(job_id, **fields):
    path = f"{JOBS_DIR}/{job_id}.json"
    from common import locked
    with locked(path):
        data = read_json(path, {}) or {}
        data.update(fields)
        write_json(path, data)


def set_case(job, **fields):
    from common import locked
    path = f"{STATE_DIR}/unstick/{job['map']}.json"
    with locked(path):
        data = read_json(path, {}) or {}
        case = data.setdefault(job["key"], unstick.new_case())
        case.update(fields)
        write_json(path, data)


def job_running():
    """A jobrunner.py still runs (one an earlier autopilot started counts too)."""
    pid = (read_json(JOB_PID, {}) or {}).get("pid")
    if not pid:
        return False
    args = subprocess.run(["ps", "-o", "args=", "-p", str(pid)], capture_output=True, text=True).stdout
    return f"{HERE}/jobrunner.py" in args


def recipe_running():
    """A reciperunner.py still runs (one an earlier autopilot or a person started counts too)."""
    pid = (read_json(RECIPE_PID, {}) or {}).get("pid")
    if not pid:
        return False
    args = subprocess.run(["ps", "-o", "args=", "-p", str(pid)], capture_output=True, text=True).stdout
    return f"{HERE}/reciperunner.py" in args


def run_folders():
    out = []
    for name in os.listdir(RUNS_DIR) if os.path.isdir(RUNS_DIR) else []:
        start = jobs.run_start(name)
        if start is not None and os.path.exists(f"{RUNS_DIR}/{name}/host.log"):
            out.append((start, f"{RUNS_DIR}/{name}"))
    return sorted(out)


def window_counts(folders, since, until):
    stucks = 0
    for folder in folders:
        for name in ("host.log", "guest.log"):
            try:
                with open(f"{folder}/{name}", errors="replace") as f:
                    stucks += stuckstats.count_stucks(f)["total"]
            except OSError:
                pass
    crashes = 0
    for path in glob.glob(f"{BUGS_DIR}/*.json"):
        bug = read_json(path) or {}
        if bug.get("kind") != "crash" or not bug.get("firstSeen"):
            continue
        try:
            seen = time.mktime(time.strptime(bug["firstSeen"], "%Y-%m-%d %H:%M:%S"))
        except ValueError:
            continue
        if since <= seen < until:
            crashes += 1
    return {"hours": round(jobs.run_hours(folders), 2), "stucks": stucks, "crashes": crashes, "runs": len(folders)}


def watch_windows(merged_at):
    """The run folders of the 30 run-hours before a merge, and those since it, counted."""
    folders = run_folders()
    after = [f for start, f in folders if start >= merged_at]
    before, hours = [], 0.0
    for start, folder in reversed([x for x in folders if x[0] < merged_at]):
        if hours >= jobs.WATCH_HOURS:
            break
        before.append(folder)
        hours += jobs.run_hours([folder])
    since = min((jobs.run_start(f) for f in before), default=merged_at)
    return window_counts(before, since, merged_at), window_counts(after, merged_at, time.time())


def semif_answers():
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{SEMIF_PORT}/health", timeout=2) as reply:
            return bool(json.load(reply).get("ok"))
    except Exception:
        return False


def semif_pid():
    out = subprocess.run(["lsof", "-t", "-nP", f"-iTCP:{SEMIF_PORT}", "-sTCP:LISTEN"], capture_output=True, text=True).stdout
    return int(out.split()[0]) if out.split() else None


def note_semif_memory():
    """{"at", "rss_mb", "free_gb", "games"} added to bot-state/unstick/semif-memory.json (the last 500)."""
    try:
        pid = semif_pid()
        # the model sits in Metal buffers that ps's RSS leaves out: footprint's figure counts them
        foot = subprocess.run(["footprint", "-p", str(pid)], capture_output=True, text=True).stdout if pid else ""
        rss = foot.split("Footprint:")[1].split("MB")[0].strip() if "Footprint:" in foot and "MB" in foot else ""
        rss = str(int(float(rss)) * 1024) if rss.replace(".", "", 1).isdigit() else (
            subprocess.run(["ps", "-o", "rss=", "-p", str(pid)], capture_output=True, text=True).stdout.strip() if pid else "")
        vm = subprocess.run(["vm_stat"], capture_output=True, text=True).stdout
        page = int(vm.split("page size of ")[1].split()[0]) if "page size of " in vm else 16384
        pages = {line.split(":")[0].strip(): int(line.split(":")[1].strip().rstrip(".") or 0)
                 for line in vm.splitlines()[1:] if ":" in line and line.split(":")[1].strip().rstrip(".").isdigit()}
        free = (pages.get("Pages free", 0) + pages.get("Pages inactive", 0)) * page
        games = subprocess.run(["pgrep", "-f", "openjo_sp-headless.app"], capture_output=True, text=True).stdout.split()
        lines = read_json(SEMIF_MEMORY, []) or []
        lines.append({"at": now(), "rss_mb": round(int(rss) / 1024) if rss.isdigit() else None,
                      "free_gb": round(free / 1024 ** 3, 1), "games": len(games)})
        os.makedirs(os.path.dirname(SEMIF_MEMORY), exist_ok=True)
        with open(SEMIF_MEMORY + ".tmp", "w") as f:
            json.dump(lines[-500:], f, indent=1)
        os.replace(SEMIF_MEMORY + ".tmp", SEMIF_MEMORY)
    except Exception as error:      # a memory note must never stop the autopilot
        log(f"semif memory note failed: {error}")


def stop_leftovers():
    """Supervisors and a fleet an earlier autopilot left running (it was killed before it could stop them)."""
    for pid in read_json(CHILDREN, []) or []:
        try:
            args = subprocess.run(["ps", "-o", "args=", "-p", str(pid)], capture_output=True, text=True).stdout
        except OSError:
            continue
        if f"{HERE}/supervisor.py" in args or f"{HERE}/fleet.py" in args or f"{HERE}/playbook.py" in args:
            log(f"stopping pid {pid} left by an earlier autopilot")
            os.kill(pid, signal.SIGTERM)
            for _ in range(60):
                if subprocess.run(["ps", "-p", str(pid)], capture_output=True).returncode:
                    break
                time.sleep(1)


def main():
    pilot = Autopilot()

    def stop(*_):
        pilot.stopping = True
        pilot.stop_children()       # now: launchd does not wait long, and the children run in their own sessions
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    pilot.run()


if __name__ == "__main__":
    main()
