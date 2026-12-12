#!/usr/bin/env python3
"""One Opus job for a stuck spot the local moves could not solve (the unstick plan, Task 5). The autopilot starts it
one at a time; a person can too.

  jobrunner.py [--claude <path>] [--dry-run] [--case <map>:<key>]

1. Pick the oldest Opus case (jobs.pick_case), unless a pause is on (Claude was unavailable).
2. Reproduce it for free: the proof route (jobs.proof_route) on the current bot-app. A bot that gets through makes
   the case "not reproducible", and no job is spent.
3. A worktree from bot (wt/jobs/<id>, branch unstick/<id>), configured and built.
4. Opus (claude -p, the user's login, no API key) fixes the C++ bot code there and commits.
5. Checks by script: the diff's files, no anti-goal lines, build + install + codesign, CoopTests, and the proof
   route again on the worktree's own install.
6. A Fable review, read only, ending with VERDICT: merge or VERDICT: do not merge.

Exit 0: "ready to merge" (the autopilot merges it). Exit 1: failed, not reproducible, or nothing to do.
The job file is bot-state/unstick/jobs/<id>.json; the day file bot-state/unstick/jobs/day.json counts jobs and
reviews per day for the dashboard and holds the pause. There is no money or daily limit.
"""
import argparse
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
from common import ROOT, RUNS_DIR, STATE_DIR, alert, journal, locked, now, read_json, write_json  # noqa: E402
import jobs  # noqa: E402
import unstick  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
BOT = f"{ROOT}/wt/bot"
JOBS_WT = f"{ROOT}/wt/jobs"
APP = f"{ROOT}/bot-app/JediOutcast/openjo_sp.arm64.app"
GAME_LIB = f"{APP}/Contents/MacOS/OpenJK/jospgamearm64.dylib"
# Claude in a job writes only in its working directories (the worktree, its state folder); the user's own settings
# (advisor model, plugins, skills, hooks) never load into a job
SETTINGS = json.dumps({"permissions": {"blockWritesOutsideWorkingDirectories": True}})
DEAD_PUSH = "nopush://blocked-by-jobrunner"
PROOF_PASSES = 2        # the proof after the change: this many runs, every one must pass
UNSTICK_DIR = f"{STATE_DIR}/unstick"
JOBS_DIR = f"{UNSTICK_DIR}/jobs"
DAY = f"{JOBS_DIR}/day.json"
OPUS = "claude-opus-5-5"
FABLE = "claude-fable-5-2"
JOB_PORTS = range(29450, 29491, 10)      # this plan's ports are 29400-29490; jobs take the upper half
NO_CHANGE = "Opus committed no change"
OPUS_SECONDS = 3 * 3600
REVIEW_SECONDS = 3600
PATH = f"{os.path.expanduser('~')}/.local/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"
# only words Claude Code and the API use for these states: a job wrongly read as "unavailable" is never spent and
# would come back every hour
UNAVAILABLE = re.compile(r"usage limit|rate limit|rate_limit|quota exceeded|credit balance|overloaded_error|"
                         r"not logged in|please run /login|invalid api key|oauth token has expired|"
                         r"ENOTFOUND|ECONNREFUSED|ECONNRESET|ETIMEDOUT|fetch failed|getaddrinfo|"
                         r"unable to connect to api", re.I)


def log(text):
    print(f"[{now()}] {text}", flush=True)


def sh(cmd, cwd=None, timeout=None, env=None):
    """(exit code, output) of a command; a timeout is exit 124."""
    try:
        done = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout,
                              env=dict(os.environ, PATH=PATH, **(env or {})))
        return done.returncode, done.stdout + done.stderr
    except subprocess.TimeoutExpired as error:
        return 124, f"timed out after {timeout} s: {(error.stdout or b'')[-2000:]!r}"
    except OSError as error:
        return 127, str(error)


# ------------------------------------------------------------ state files

def stores():
    out = {}
    for path in glob.glob(f"{UNSTICK_DIR}/*.json"):
        name = os.path.basename(path)[:-5]
        if name.startswith("semif") or name.endswith(".tmp"):
            continue
        data = read_json(path, {}) or {}
        if isinstance(data, dict):
            out[name] = data
    return out


def all_jobs():
    out = {}
    for path in glob.glob(f"{JOBS_DIR}/*.json"):
        data = read_json(path) or {}
        if isinstance(data, dict) and data.get("id") and data.get("key"):
            out[data["id"]] = data
    return out


def set_case(mapname, key, **fields):
    """Changes one case in bot-state/unstick/<map>.json under its lock (the supervisors merge around it)."""
    path = f"{UNSTICK_DIR}/{mapname}.json"
    with locked(path):
        data = read_json(path, {}) or {}
        case = data.setdefault(key, unstick.new_case())
        case.update(fields)
        write_json(path, data)
        return case


def count_day(field):
    with locked(DAY):
        day = read_json(DAY, {}) or {}
        today = day.setdefault(time.strftime("%Y-%m-%d"), {"jobs": 0, "reviews": 0})
        today[field] = today.get(field, 0) + 1
        write_json(DAY, day)


def pause(hours=1, why="Claude unavailable"):
    """A time pause: the later of the one already on and this one."""
    with locked(DAY):
        day = read_json(DAY, {}) or {}
        until = time.time() + hours * 3600
        if until > (day.get("pause_until") or 0):
            day["pause_until"], day["pause_why"] = until, why
        write_json(DAY, day)


def hold(why):
    """Holds every Opus job until a person removes "hold" from day.json: nothing in the code ever clears it."""
    with locked(DAY):
        day = read_json(DAY, {}) or {}
        day["hold"] = {"why": why, "at": now()}
        write_json(DAY, day)
    journal("dev", f"Opus jobs held: {why}")


def check_brake():
    """The loop brake: after jobs.BRAKE spent jobs in a row that merged nothing, the hold. True when set now."""
    with locked(DAY):
        day = read_json(DAY, {}) or {}
        ids = jobs.brake(all_jobs(), day.get("braked", []))
        if not ids:
            return False
        day["braked"] = day.get("braked", []) + ids
        why = f"{len(ids)} Opus jobs in a row merged nothing ({', '.join(ids)})"
        day["hold"] = {"why": why, "at": now()}
        write_json(DAY, day)
    alert(f"Opus jobs held: {why}")
    return True


def fingerprint():
    """What a job must never change: tools/bot's code and routes, bot-app's game library, wt/bot's HEAD and status."""
    files = sorted(p for p in glob.glob(f"{HERE}/*.py") + glob.glob(f"{HERE}/route-tools/*.py")
                   + glob.glob(f"{HERE}/routes/*") + glob.glob(f"{HERE}/jobs/*") if os.path.isfile(p))
    tools = hashlib.sha256()
    for path in files:
        tools.update(path.encode())
        with open(path, "rb") as f:
            tools.update(f.read())
    try:
        with open(GAME_LIB, "rb") as f:
            lib = hashlib.sha256(f.read()).hexdigest()
    except OSError:
        lib = None
    return {"tools/bot": tools.hexdigest(), "bot-app's game library": lib,
            "wt/bot HEAD": sh(["git", "-C", BOT, "rev-parse", "HEAD"])[1].strip(),
            "wt/bot status": hashlib.sha256(sh(["git", "-C", BOT, "status", "--porcelain"])[1].encode()).hexdigest()}


def no_push_env(repo):
    """git config by environment (GIT_CONFIG_COUNT/KEY/VALUE) for a job: every remote's push URL, and any URL
    typed on a command line, point at a URL that does not exist."""
    code, out = sh(["git", "-C", repo, "remote"])
    remotes = out.split() if not code else []       # not a git folder (a recipe job's): no remotes
    pairs = [(f"remote.{name}.pushurl", DEAD_PUSH) for name in remotes]
    pairs += [(f"url.{DEAD_PUSH}/.pushInsteadOf", prefix)
              for prefix in ("https://", "http://", "ssh://", "git://", "git@", "file://", "/", "~")]
    env = {"GIT_CONFIG_COUNT": str(len(pairs))}
    for n, (key, value) in enumerate(pairs):
        env[f"GIT_CONFIG_KEY_{n}"], env[f"GIT_CONFIG_VALUE_{n}"] = key, value
    return env


def descendants(pid):
    """Every process under pid (children, their children, ...), from ps."""
    children = {}
    for line in sh(["ps", "-A", "-o", "pid=,ppid="])[1].split("\n"):
        parts = line.split()
        if len(parts) == 2 and parts[0].isdigit() and parts[1].isdigit():
            children.setdefault(int(parts[1]), []).append(int(parts[0]))
    found, todo = [], [pid]
    while todo:
        for child in children.get(todo.pop(), []):
            if child not in found:
                found.append(child)
                todo.append(child)
    return found


class Job:
    def __init__(self, args, mapname, key, case):
        self.args = args
        self.map, self.key, self.case = mapname, key, case
        base = jobs.job_id(mapname, key)
        taken = all_jobs()
        self.id = base if base not in taken else f"{base}-{sum(1 for j in taken if j.startswith(base)) + 1}"
        self.file = f"{JOBS_DIR}/{self.id}.json"
        self.data = {"id": self.id, "map": mapname, "key": key, "state": "reproducing", "branch": None,
                     "worktree": None, "usage": None, "review": None, "proof_before": None, "proof_after": None,
                     "started": now(), "ended": None, "why": None, "side": case.get("side", "host")}

    def save(self, **fields):
        self.data.update(fields)
        if not self.args.dry_run:
            write_json(self.file, self.data)

    def end(self, state, why, spent=True, case_status=None):
        self.save(state=state, why=why, ended=now(), spent=spent)
        log(f"job {self.id}: {state}" + (f": {why}" if why else ""))
        if self.args.dry_run:
            return
        spent_jobs = len(jobs.spent_jobs(all_jobs(), self.key))
        status = case_status or ("needs a person" if spent_jobs >= jobs.SPOT_LIMIT else "open")
        set_case(self.map, self.key, status=status, jobs=spent_jobs, lastJob=self.id)
        if state not in ("ready to merge",):
            journal("dev", f"Opus job {self.id} {state}" + (f": {why}" if why else ""), job=self.id)
            self.remove_worktree()
        check_brake()

    def remove_worktree(self):
        """A job that will not be merged keeps its branch (for a person), not its worktree and build."""
        path = self.data.get("worktree")
        if path and os.path.isdir(path):
            code, out = sh(["git", "-C", BOT, "worktree", "remove", "--force", path])
            self.save(worktree_removed=not code)
            if code:
                log(f"removing the worktree {path} failed: {out[-300:]}")

    # ------------------------------------------------------------ proof runs

    def free_port(self):
        for port in JOB_PORTS:
            code, out = sh(["lsof", "-nP", f"-i:{port}"])
            if not out.strip():
                return port
        return JOB_PORTS[0]

    def app_copy(self):
        """A private copy of bot-app's game (6 MB), taken under the merge lock: the proof run never holds up a
        bot-app refresh (which waits until no game runs from bot-app)."""
        dest = f"{JOBS_DIR}/{self.id}-app/openjo_sp.arm64.app"
        shutil.rmtree(os.path.dirname(dest), ignore_errors=True)
        os.makedirs(os.path.dirname(dest))
        with locked(f"{STATE_DIR}/merge.lock"):
            code, out = sh(["ditto", APP, dest])
        if code:
            raise RuntimeError(f"copying bot-app failed: {out[-300:]}")
        return dest

    def proof(self, app, name):
        """The proof route on `app`: {"passed", "run", "events", "result", "reached"}."""
        route_file = f"{JOBS_DIR}/{self.id}-proof.json"
        write_json(route_file, {"map": self.map, "kind": "route", "proof": self.key,
                                "steps": jobs.proof_route(self.case, self.data["side"])})
        state_dir = f"{JOBS_DIR}/{self.id}-{name}-state"
        shutil.rmtree(state_dir, ignore_errors=True)
        for sub in ("nav", "links"):            # the fleet's memory of the level, so the walk plans as theirs does
            src = f"{STATE_DIR}/{sub}/{self.map}.json"
            if os.path.exists(src):
                os.makedirs(f"{state_dir}/{sub}", exist_ok=True)
                shutil.copyfile(src, f"{state_dir}/{sub}/{self.map}.json")
        os.makedirs(state_dir, exist_ok=True)
        env = {"BOT_STATE_DIR": state_dir, "BOT_LANE": "0"}
        cmd = [sys.executable, f"{HERE}/supervisor.py", "--map", self.map, "--until-map", self.map, "--route",
               route_file, "--port", str(self.free_port()), "--max-minutes", "8", "--app", app]
        log(f"proof run ({name}): {' '.join(cmd)}")
        code, out = sh(cmd, env=env, timeout=12 * 60)
        live = read_json(f"{state_dir}/live.json", {}) or {}
        run_dir = live.get("runDir") or ""
        events = []
        try:
            with open(f"{run_dir}/events.jsonl") as f:
                events = [json.loads(line) for line in f if line.strip()]
        except (OSError, ValueError):
            pass
        texts = [e.get("text", "") for e in events]
        results = [t for t in texts if t.startswith(f"map {self.map}:")]
        result = results[-1] if results else ""
        reached = any(t.startswith("step 3/3") for t in texts)
        passed = jobs.proof_passed(texts, result)
        reproduced = jobs.reproduced(texts, self.key, self.data["side"])
        return {"passed": passed, "run": live.get("run"), "runDir": run_dir, "result": result, "reached": reached,
                "reproduced": reproduced,
                "events": [t for t in texts if re.match(r"(PLANNED JUMP|SHORTCUT|UNSTUCK|STILL STUCK|step |map |"
                                                       r"(host|guest)[: ])", t)][-60:],
                "exit": code}

    # ------------------------------------------------------------ the worktree

    def worktree(self):
        branch = f"unstick/{self.id}"
        path = f"{JOBS_WT}/{self.id}"
        os.makedirs(JOBS_WT, exist_ok=True)
        code, out = sh(["git", "-C", BOT, "worktree", "add", path, "-b", branch, "bot"])
        if code:
            return None, f"git worktree add failed: {out[-500:]}"
        self.save(branch=branch, worktree=path, base=sh(["git", "-C", path, "rev-parse", "HEAD"])[1].strip())
        # a fresh configure with wt/bot's options (a copied build/ would build and install wt/bot itself)
        options = []
        for line in open(f"{BOT}/build/CMakeCache.txt"):
            if re.match(r"^Build[A-Za-z0-9]+:BOOL=", line) or line.startswith("CMAKE_BUILD_TYPE:"):
                name, value = line.strip().split("=", 1)
                options.append(f"-D{name}={value}")
        code, out = sh(["cmake", "-S", path, "-B", f"{path}/build", "-G", "Ninja", f"-DCMAKE_INSTALL_PREFIX={path}/install"]
                       + options, timeout=900)
        if code:
            return None, f"configure failed: {out[-800:]}"
        why = self.build(path)
        return (path, None) if not why else (None, why)

    def build(self, path):
        """Build, install into the worktree, codesign. None, or why it failed."""
        steps = [["cmake", "--build", f"{path}/build"],
                 ["cmake", "--install", f"{path}/build", "--prefix", f"{path}/install"],
                 ["codesign", "--force", "--deep", "-s", "-", f"{path}/install/JediOutcast/openjo_sp.arm64.app"]]
        for cmd in steps:
            code, out = sh(cmd, timeout=3600)
            if code:
                return f"{cmd[0]} {cmd[1]} failed: {out[-1500:]}"
        return None

    # ------------------------------------------------------------ Claude

    def claude(self, prompt, model, tools, cwd, extra, out_file, timeout, env=None):
        """Runs claude -p with the user's login (no API key, no other server). (result dict or None, why)."""
        claude_env = {k: v for k, v in os.environ.items() if k not in ("ANTHROPIC_API_KEY", "ANTHROPIC_BASE_URL")}
        claude_env.update(PATH=PATH, **no_push_env(cwd), **(env or {}))
        cmd = [self.args.claude, "-p", prompt, "--model", model, "--output-format", "json", "--strict-mcp-config",
               "--no-session-persistence", "--setting-sources", "project", "--settings", SETTINGS] + extra + [
               "--allowedTools"] + tools
        try:
            # its own session: a timeout kills its whole process group, never the fleet's
            proc = subprocess.Popen(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                    env=claude_env, stdin=subprocess.DEVNULL, start_new_session=True)
        except OSError as error:
            return None, f"Claude unavailable: {error}"
        try:
            out, err = proc.communicate(timeout=timeout)
            code = proc.returncode
        except subprocess.TimeoutExpired:
            killed = self.kill_tree(proc, cwd)
            try:
                out, err = proc.communicate(timeout=30)
            except subprocess.TimeoutExpired:
                out, err = "", "(no output after the kill)"
            with open(out_file, "w") as f:
                f.write((out or "") + "\n--- stderr ---\n" + (err or ""))
            usage = None
            try:
                usage = self.usage(json.loads(out.strip().splitlines()[-1])) if out and out.strip() else None
            except (ValueError, IndexError, AttributeError):
                pass
            self.save(killed=killed, **({"timeout_usage": usage} if usage else {}))
            return None, f"{model} took over {timeout // 60} min (killed pids {killed})"
        with open(out_file, "w") as f:
            f.write(out + ("\n--- stderr ---\n" + err if err else ""))
        try:
            result = json.loads(out.strip().splitlines()[-1]) if out.strip() else None
        except (ValueError, IndexError):
            result = None
        if result is None or code or result.get("is_error"):
            text = (result or {}).get("result") or ""
            status = (result or {}).get("api_error_status")
            if status in (401, 403, 429, 500, 502, 503, 529) or UNAVAILABLE.search(f"{text}\n{err}\n{out[-2000:]}"):
                return None, "Claude unavailable: " + (str(status or "") + " " + (text or err or out)[-300:]).strip()
            return None, f"{model} ended with an error (exit {code}): {(text or err or out)[-500:]}"
        return result, None

    def kill_tree(self, proc, cwd):
        """Claude's process group, every process under it, and any game or supervisor started from the job's
        worktree or job files (left behind by a parent that died): recorded and killed by pid."""
        pids = {proc.pid, *descendants(proc.pid)}
        for mark in (f"{cwd}/", f"{JOBS_DIR}/{self.id}-"):
            pids |= {int(p) for p in sh(["pgrep", "-f", mark])[1].split() if p.isdigit()}
        pids -= {os.getpid(), os.getppid()}
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except OSError:
            pass
        for pid in pids:
            try:
                os.kill(pid, signal.SIGTERM)
            except OSError:
                pass
        deadline = time.time() + 15
        alive = set(pids)
        while alive and time.time() < deadline:
            time.sleep(1)
            for pid in list(alive):
                if pid == proc.pid and proc.poll() is not None:
                    alive.discard(pid)          # ended (a zombie until reaped answers kill 0)
                    continue
                try:
                    os.kill(pid, 0)
                except OSError:
                    alive.discard(pid)
        for pid in alive:
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
        log(f"job {self.id}: killed pids {sorted(pids)}" + (f" ({sorted(alive)} by SIGKILL)" if alive else ""))
        return sorted(pids)

    def usage(self, result):
        keep = ("total_cost_usd", "usage", "modelUsage", "num_turns", "duration_ms", "duration_api_ms")
        return {k: result.get(k) for k in keep if k in result}

    # ------------------------------------------------------------ the brief

    def log_lines(self):
        """±20 lines of the stuck bot's log around its stucks at this spot, in the case's last runs."""
        side = self.case.get("side", "host")
        cell = self.key.split(":", 1)[1].split(">")[0]
        out = []
        for run in list(self.case.get("runs", []))[-3:]:
            path = f"{RUNS_DIR}/{run}/{side}.log"
            try:
                lines = open(path, errors="replace").read().split("\n")
            except OSError:
                continue
            for i, line in enumerate(lines):
                m = re.search(r"stuck at (-?\d+) (-?\d+) (-?\d+)", line)
                if m and unstick.spot_key("", [int(v) for v in m.groups()], [0, 0, 0]).split(":")[1].split(">")[0] == cell:
                    out.append(f"--- {run}/{side}.log, line {i + 1} ---")
                    out += lines[max(0, i - 20):i + 21]
                    break
        return "\n".join(out)[-12000:] or "(no log lines found for this spot in the kept runs)"

    def movement_rules(self):
        try:
            text = open(f"{BOT}/docs/superpowers/plans/2026-12-07-movement.md").read()
        except OSError:
            return ""
        start = text.find("### Task 1")
        stop = text.find("### Task 2", start)
        return text[start:stop] if start >= 0 else ""

    def earlier_jobs(self):
        """The jobs before this one at the same spot (jobs.same_spot): why each ended, what Opus said, the review."""
        earlier = sorted((j for j in jobs.spent_jobs(all_jobs(), self.key) if j.get("id") != self.id),
                         key=lambda j: j.get("started") or "")
        if not earlier:
            return ""
        parts = ["## Earlier Opus jobs at this spot: do not repeat what did not work"]
        for j in earlier:
            parts.append(f"### {j['id']} ({j.get('key')}): {j.get('state')}\n"
                         f"- Why it ended: {j.get('why') or 'not recorded'}\n"
                         f"- What Opus said:\n{(j.get('opus_said') or 'nothing recorded')[-2000:]}\n"
                         f"- The review: {(j.get('review') or 'none')[-2000:]}")
        return "\n".join(parts) + "\n"

    def brief(self, port, proof_file, state_dir, proof):
        rules = open(f"{HERE}/jobs/opus-rules.md").read()
        case = {k: v for k, v in self.case.items() if k != "history"}
        case["history"] = self.case.get("history", [])[-20:]
        return f"""{rules}

## This job: {self.id}
- Map {self.map}, spot {self.key}; the stuck bot is the {self.data['side']}.
- Look-ahead kind at the stuck: {self.case.get('kind') or 'none seen'}. Statuses: {self.case.get('statuses')}.
- Your port: {port}. Your BOT_STATE_DIR (already set): {state_dir}.
- The proof route (use it as --route with --map {self.map}): {proof_file}
- The autopilot's proof run on the current build, before you: run {proof.get('run')} ({proof.get('runDir')}),
  result "{proof.get('result')}". Its events:
{chr(10).join('    ' + e for e in proof.get('events', [])[-30:])}

{self.earlier_jobs()}
## The case (bot-state/unstick/{self.map}.json)
```json
{json.dumps(case, indent=1)[:8000]}
```

## The stuck bot's log around its stucks here
```
{self.log_lines()}
```

## Plan 2's movement rules (the pure rules in code/coop/coop_move*)
{self.movement_rules()}
"""

    # ------------------------------------------------------------ the job

    def run(self):
        try:
            return self.steps()
        except Exception as error:      # a broken runner must not leave the spot marked "job" for ever
            import traceback
            traceback.print_exc()
            self.end("failed", f"the job runner broke: {type(error).__name__}: {error}")
            return 1

    def steps(self):
        args = self.args
        self.save()
        if not args.dry_run:
            set_case(self.map, self.key, status="job", lastJob=self.id)
            journal("dev", f"Opus job {self.id} starts: reproducing the stuck at {self.map} "
                           f"{' '.join(str(round(c)) for c in self.case.get('where10s') or [])}", job=self.id)
        before = self.proof(self.app_copy(), "before")
        self.save(proof_before=before)
        if before["passed"]:
            self.end("not reproducible", "the bot walked through on the current build", spent=False,
                     case_status="not reproducible")
            return 1
        if not before["reproduced"]:
            # not a STILL STUCK in the case's cell: nothing for Opus to fix here, and no job spent
            cell = self.key.split(":", 1)[1].split(">")[0]
            why = (f"the proof run did not end in a STILL STUCK at {self.map}:{cell} "
                   f"({before['result'] or 'no result'}; run {before.get('run')})")
            self.end("not reproduced", why, spent=False, case_status="needs a person")
            if not args.dry_run:
                set_case(self.map, self.key, why=why)
            return 1
        if args.dry_run:
            print(self.brief(29470, f"{JOBS_DIR}/{self.id}-proof.json", f"{JOBS_DIR}/{self.id}-opus-state", before))
            return 1
        self.save(state="working")
        path, why = self.worktree()
        if why:
            self.end("failed", why)
            return 1
        opus_state = f"{JOBS_DIR}/{self.id}-opus-state"
        os.makedirs(opus_state, exist_ok=True)
        port = self.free_port()
        prompt = self.brief(port, f"{JOBS_DIR}/{self.id}-proof.json", opus_state, before)
        with open(f"{JOBS_DIR}/{self.id}-brief.md", "w") as f:
            f.write(prompt)
        count_day("jobs")
        # no bare Edit/Write: acceptEdits lets Opus edit in its working directories only
        tools = ["Read", "Glob", "Grep", "Bash(cmake:*)", "Bash(ninja:*)", "Bash(codesign:*)",
                 "Bash(git status:*)", "Bash(git diff:*)", "Bash(git add:*)", "Bash(git commit:*)", "Bash(git log:*)",
                 "Bash(git show:*)", "Bash(python3:*)", "Bash(ls:*)", "Bash(grep:*)", "Bash(tail:*)", "Bash(head:*)",
                 "Bash(build/CoopTests:*)", "Bash(./build/CoopTests:*)"]
        extra = ["--permission-mode", "acceptEdits", "--add-dir", opus_state,
                 "--disallowedTools", "Bash(git push:*)", "Bash(rm:*)",
                 "Bash(pkill:*)", "Bash(killall:*)", "Bash(kill:*)", "Bash(git merge:*)", "Bash(git checkout:*)",
                 "Bash(git reset:*)", "Bash(git rebase:*)"]
        guard = fingerprint()
        self.save(fingerprint=guard)
        result, why = self.claude(prompt, OPUS, tools, path, extra, f"{JOBS_DIR}/{self.id}-opus.out", OPUS_SECONDS,
                                  env={"BOT_STATE_DIR": opus_state, "BOT_LANE": "0"})
        changed = [part for part, value in fingerprint().items() if guard.get(part) != value]
        if changed:
            text = (f"Opus job {self.id}: {', '.join(changed)} changed while it ran (outside its worktree; "
                    f"a person may have changed it too): the job fails")
            alert(text, job=self.id)
            self.end("failed", text)
            return 1
        if why:
            if why.startswith("Claude unavailable"):
                pause(1)
                self.end("failed", why, spent=False)
            else:
                self.end("failed", why)
            return 1
        self.save(usage=self.usage(result), opus_said=(result.get("result") or "")[-3000:], state="checking")
        why = self.check(path)
        if why == NO_CHANGE:
            # the spec: a fix that needs a supervisor or route change ends as "needs a person", with Opus's words
            said = (result.get("result") or "").strip().split("\n")[-1][:600]
            self.end("failed", f"{NO_CHANGE}: {said}", case_status="needs a person")
            set_case(self.map, self.key, why=f"Opus: {said}")
            return 1
        if why:
            self.end("failed", why)
            return 1
        self.save(state="reviewing")
        return self.review(path, before)

    def check(self, path):
        """The script checks before any review. None, or why the job failed."""
        code, out = sh(["git", "-C", path, "diff", "--no-renames", "--name-only", "bot...HEAD"])
        changed = [p for p in out.split("\n") if p.strip()]
        if code:
            return f"git diff failed: {out[-300:]}"
        if not changed:
            return NO_CHANGE
        outside = jobs.diff_allowed(changed)
        if outside:
            return "the diff touches files outside the bot code: " + ", ".join(outside)
        loose = [p for p in sh(["git", "-C", path, "status", "--porcelain"])[1].split("\n") if p.strip()]
        if loose:
            return "uncommitted or untracked files left in the worktree: " + ", ".join(loose[:5])
        diff = sh(["git", "-C", path, "diff", "--no-renames", "bot...HEAD"])[1]
        bad = jobs.anti_goal_lines(diff)
        if bad:
            return "anti-goal lines in the diff (teleport, arrival radius or noclip): " + " | ".join(bad[:5])
        why = self.build(path)
        if why:
            return why
        code, out = sh([f"{path}/build/CoopTests"], timeout=600)
        failed = [line for line in out.split("\n") if line.startswith("[FAIL]")]
        self.save(tests=out.strip().split("\n")[-1] if out.strip() else f"exit {code}")
        if any(re.match(r"\[FAIL\] (move|bot)", line) for line in failed) or (code and not failed):
            return "the unit tests failed: " + (", ".join(failed) or out[-300:])
        # the supervisor's headless copy is remade only when the binary is newer: an older build's copy would be proved
        shutil.rmtree(f"{path}/install/JediOutcast/openjo_sp-headless.app", ignore_errors=True)
        afters = []
        for n in range(PROOF_PASSES):
            afters.append(self.proof(f"{path}/install/JediOutcast/openjo_sp.arm64.app", f"after{n + 1}"))
            self.save(proof_after=afters[-1], proof_afters=afters)
            if not afters[-1]["passed"]:
                after = afters[-1]
                return (f"the proof run still stuck on pass {n + 1} of {PROOF_PASSES} ({after['result'] or 'no result'}; "
                        f"run {after.get('run')})")
        return None

    def review(self, path, before):
        head = sh(["git", "-C", path, "rev-parse", "HEAD"])[1].strip()
        self.save(reviewed=head)            # the autopilot merges this commit, not the branch
        diff = sh(["git", "-C", path, "diff", "--no-renames", "bot...HEAD"])[1]
        files = sh(["git", "-C", path, "diff", "--no-renames", "--name-only", "bot...HEAD"])[1].split()
        cut = (f"\nThe diff is cut: {len(diff)} characters, shown up to 60000. Read the rest in the changed files "
               f"themselves: {', '.join(files)}.\n" if len(diff) > 60000 else "")
        log_text = sh(["git", "-C", path, "log", "--format=%h %s%n%n%b", "bot..HEAD"])[1]
        case = {k: v for k, v in self.case.items() if k != "history"}
        prompt = f"""{open(f"{HERE}/jobs/review-brief.md").read()}

## The case ({self.map}, {self.key})
```json
{json.dumps(case, indent=1)[:6000]}
```

## The proof run before the change (run {before.get('run')}): {before.get('result')}
{chr(10).join(before.get('events', [])[-20:])}

## The proof run after the change (run {self.data['proof_after'].get('run')}): {self.data['proof_after'].get('result')}
{chr(10).join(self.data['proof_after'].get('events', [])[-30:])}

## What Opus said
{self.data.get('opus_said', '')[-2000:]}

## The commits
{log_text[-4000:]}

## The diff (bot...HEAD); the worktree is your current directory, read any file you need
{cut}```diff
{diff[:60000]}
```
"""
        count_day("reviews")
        result, why = self.claude(prompt, FABLE, ["Read", "Glob", "Grep"], path, ["--permission-mode", "plan"],
                                  f"{JOBS_DIR}/{self.id}-review.out", REVIEW_SECONDS)
        if why:
            if why.startswith("Claude unavailable"):
                pause(1)
            self.end("failed", "the review did not run: " + why, spent=not why.startswith("Claude unavailable"))
            return 1
        text = result.get("result") or ""
        usage = dict(self.data.get("usage") or {})
        usage["review"] = self.usage(result)
        self.save(review=text, usage=usage)
        said = jobs.verdict(text)
        if sh(["git", "-C", path, "rev-parse", "HEAD"])[1].strip() != head:
            self.end("failed", "the worktree's HEAD changed during the review")
            return 1
        if said == "merge":
            self.end("ready to merge", None, case_status="job")
            journal("dev", f"Opus job {self.id} is ready to merge (Fable says merge)", job=self.id)
            return 0
        reasons = text.strip().split("\n")[-12:]
        self.end("failed", "Fable says " + (said or "nothing clear") + ": " + " ".join(reasons)[-600:])
        return 1


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--claude", default=os.path.expanduser("~/.local/bin/claude"))
    parser.add_argument("--dry-run", action="store_true", help="stop after the reproduction and print the brief")
    parser.add_argument("--case", default=None, help="<map>:<key> instead of the oldest Opus case")
    args = parser.parse_args()
    args.claude = os.path.abspath(args.claude) if os.path.exists(args.claude) else args.claude
    os.makedirs(JOBS_DIR, exist_ok=True)
    if not args.case and check_brake():
        log("nothing to do: the loop brake set the hold")
        return 1
    day = read_json(DAY, {}) or {}
    if not args.case and not jobs.can_start(day, time.time()):
        log("nothing to do: " + (f"held ({day['hold'].get('why')})" if day.get("hold") else
                                 f"paused ({day.get('pause_why') or 'Claude was unavailable'})"))
        return 1
    found = stores()
    if args.case:
        mapname = args.case.split(":", 1)[0]
        pick = (mapname, args.case) if args.case in found.get(mapname, {}) else None
        if not pick:
            log(f"no case {args.case}")
            return 1
    else:
        pick = jobs.pick_case(found, all_jobs())
    if not pick:
        log("nothing to do: no Opus case")
        return 1
    mapname, key = pick
    case = found[mapname][key]
    if not case.get("where10s") or not case.get("goal"):
        set_case(mapname, key, status="needs a person", why="the case has no place or goal to prove it from")
        log(f"case {key} has no where10s or goal: needs a person")
        return 1
    return Job(args, mapname, key, case).run()


if __name__ == "__main__":
    sys.exit(main())
