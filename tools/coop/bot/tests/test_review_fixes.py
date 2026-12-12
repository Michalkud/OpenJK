"""Fable's review of the unstick work: the fixes (items 1-6, 8-17, 19)."""
import collections
import json
import os
import subprocess
import sys
import tempfile
import time
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import autopilot  # noqa: E402
import jobrunner  # noqa: E402
import jobs  # noqa: E402
import supervisor  # noqa: E402
import unstick  # noqa: E402


def git(repo, *args):
    return subprocess.run(["git", "-C", repo, *args], capture_output=True, text=True, check=True).stdout.strip()


def repo_on_bot(root):
    repo = os.path.join(root, "repo")
    os.makedirs(repo)
    git(repo, "init", "-q", "-b", "bot")
    git(repo, "config", "user.email", "test@example.invalid")
    git(repo, "config", "user.name", "test")
    with open(os.path.join(repo, "a.txt"), "w") as f:
        f.write("one\n")
    git(repo, "add", "a.txt")
    git(repo, "commit", "-q", "-m", "one")
    return repo


class Patch:
    """Sets module globals for one test and puts them back."""

    def __init__(self, test, module, **values):
        for name, value in values.items():
            old = getattr(module, name)
            setattr(module, name, value)
            test.addCleanup(setattr, module, name, old)


class JobsRules(unittest.TestCase):
    def test_hold_blocks_until_a_person_removes_it(self):
        now = time.time()
        self.assertFalse(jobs.can_start({"hold": {"why": "held until the user releases Opus jobs"}}, now))
        self.assertFalse(jobs.can_start({"hold": {"why": "x"}, "pause_until": now - 10}, now))
        self.assertTrue(jobs.can_start({"pause_until": now - 10}, now))

    def test_verdict_must_be_exact(self):
        self.assertIsNone(jobs.verdict("VERDICT: merge after the nits are fixed"))
        self.assertIsNone(jobs.verdict("VERDICT: merge, but"))
        self.assertIsNone(jobs.verdict("VERDICT: don't merge"))
        self.assertEqual(jobs.verdict("**VERDICT: merge**"), "merge")
        self.assertEqual(jobs.verdict("VERDICT: Merge."), "merge")
        self.assertEqual(jobs.verdict("VERDICT: do not merge."), "do not merge")
        self.assertIsNone(jobs.verdict("VERDICT: merge\nVERDICT: merge after a fix"))     # the last one counts

    def test_spot_limit_on_origin_or_goal_cell(self):
        a, b, c = "m:1,1,0>2,2,0", "m:1,1,0>9,9,0", "m:5,5,0>2,2,0"
        spent = {"j1": {"key": a, "state": "failed"}, "j2": {"key": a, "state": "failed"}}
        self.assertEqual(len(jobs.spent_jobs(spent, b)), 2)      # one origin, another roam goal
        self.assertEqual(len(jobs.spent_jobs(spent, c)), 2)      # one goal, another origin
        self.assertEqual(jobs.spent_jobs(spent, "m:5,5,0>9,9,0"), [])
        self.assertEqual(jobs.spent_jobs(spent, "n:1,1,0>2,2,0"), [])
        cases = {}
        for run in ("r1", "r2", "r3"):
            unstick.record(cases, b, "jump", False, "semif", run, at=1)
        self.assertIsNone(jobs.pick_case({"m": cases}, spent))

    def test_brake_after_three_jobs_that_merge_nothing(self):
        def job(n, state, spent=True):
            return {"id": f"j{n}", "key": f"m:{n},0,0>0,0,0", "state": state, "spent": spent,
                    "started": f"2026-12-08 0{n}:00:00", "ended": f"2026-12-08 0{n}:30:00"}
        three = {j["id"]: j for j in (job(1, "failed"), job(2, "failed"), job(3, "reverted"))}
        self.assertEqual(jobs.brake(three), ["j1", "j2", "j3"])
        self.assertIsNone(jobs.brake(three, counted=["j1", "j2", "j3"]))       # a person released: counts afresh
        with_merge = dict(three, j2=job(2, "merged"))
        self.assertIsNone(jobs.brake(with_merge))
        unspent = dict(three, j3=job(3, "failed", spent=False))
        self.assertIsNone(jobs.brake(unspent))
        running = dict(three, j4=dict(job(4, "working"), ended=None))
        self.assertEqual(jobs.brake(running), ["j1", "j2", "j3"])

    def test_anti_goal_catches_writes_into_an_origin(self):
        bad = ["+\tVectorSet( ent->client->ps.origin, 1, 2, 3 );",
               "+\tVectorCopy( spot, self->s.origin );",
               "+\tVectorCopy( spot, ent->s.pos.trBase );",
               "+\tself->client->ps.origin[2] += 8;",
               "+\torigin[2] = floor + 24;"]
        for line in bad:
            self.assertEqual(len(jobs.anti_goal_lines(line + "\n")), 1, line)
        fine = ["+\tVectorCopy( ent->currentOrigin, start );",
                "+\tif ( self->client->ps.origin[2] == floorZ ) {",
                "+\tVectorSubtract( goal, self->currentOrigin, dir );",
                "+\tVectorCopy( self->currentOrigin, bot.lastOrigin );",      # the bot's own memory (g_coop_bot.cpp)
                "+\tbot.lastOrigin[2] = 0;"]
        for line in fine:
            self.assertEqual(jobs.anti_goal_lines(line + "\n"), [], line)

    def test_reproduced_only_by_still_stuck_in_the_cell(self):
        key = "artus_mine:41,-43,18>4,-19,16"
        self.assertTrue(jobs.reproduced(["STILL STUCK guest at artus_mine:41,-43,18>4,-19,16 after jump"], key, "guest"))
        self.assertTrue(jobs.reproduced(["STILL STUCK guest at artus_mine:41,-43,18>5,-19,16 after jump"], key, "guest"))
        self.assertFalse(jobs.reproduced(["STILL STUCK guest at artus_mine:40,-43,18>4,-19,16 after jump"], key, "guest"))
        self.assertFalse(jobs.reproduced(["STILL STUCK host at artus_mine:41,-43,18>4,-19,16 after jump"], key, "guest"))
        self.assertFalse(jobs.reproduced(["STILL STUCK guest at valley:41,-43,18>4,-19,16 after jump"], key, "guest"))
        self.assertFalse(jobs.reproduced(["UNSTUCK guest: jump (semif) at artus_mine:41,-43,18>4,-19,16"], key, "guest"))


class DeadlyMoves(unittest.TestCase):
    def test_deadly_move_kept_and_merged(self):
        cases = {}
        unstick.record(cases, "k", "drop", False, "semif", "r1", at=1, died=True)
        unstick.record(cases, "k", "jump", False, "semif", "r1", at=2)
        self.assertEqual(cases["k"]["deadly"], ["drop"])
        disk = {"k": dict(unstick.new_case(), deadly=["jump"])}
        merged = unstick.merge_cases(disk, {}, cases)
        self.assertEqual(sorted(merged["k"]["deadly"]), ["drop", "jump"])


class SupervisorBits(unittest.TestCase):
    def fake(self):
        return types.SimpleNamespace(trail={}, last_hop={}, event=lambda *a: None, teleport=lambda *a: None)

    def test_trail_cleared_on_death_shortcut_and_jump(self):
        sup = self.fake()
        side = types.SimpleNamespace(name="host", state={"origin": [1, 2, 3], "health": 100}, shortcuts=0,
                                     send=lambda *a: None)
        supervisor.Supervisor.note_trail(sup, side)
        self.assertEqual(len(sup.trail["host"]), 1)
        side.state = {"origin": [1, 2, 3], "health": 0}
        supervisor.Supervisor.note_trail(sup, side)
        self.assertEqual(len(sup.trail["host"]), 0)
        sup.trail["host"] = collections.deque([(time.time(), [1, 2, 3])])
        supervisor.Supervisor.shortcut(sup, side, [9, 9, 9], "test")
        self.assertEqual(len(sup.trail["host"]), 0)

    def test_control_count_kept_across_runs(self):
        with tempfile.TemporaryDirectory() as root:
            Patch(self, supervisor, STATE_DIR=root)
            numbers = [supervisor.Supervisor.next_case_number(None) for _ in range(3)]
            self.assertEqual(numbers, [0, 1, 2])
            self.assertEqual(json.load(open(f"{root}/unstick/counters/control.json")), {"cases": 3})


class JobRunner(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp()
        self.addCleanup(subprocess.run, ["rm", "-rf", self.root])
        self.said = []
        Patch(self, jobrunner, JOBS_DIR=self.root, DAY=f"{self.root}/day.json",
              alert=lambda text, **kw: self.said.append(text), journal=lambda *a, **kw: None)

    def test_pause_takes_the_later_time(self):
        jobrunner.pause(5, "long")
        jobrunner.pause(1, "short")
        day = json.load(open(f"{self.root}/day.json"))
        self.assertGreater(day["pause_until"], time.time() + 4 * 3600)
        self.assertEqual(day["pause_why"], "long")

    def test_brake_sets_the_hold_once(self):
        for n in (1, 2, 3):
            json.dump({"id": f"j{n}", "key": f"m:{n},0,0>0,0,0", "state": "failed", "spent": True,
                       "started": f"2026-12-08 0{n}:00:00", "ended": f"2026-12-08 0{n}:10:00"},
                      open(f"{self.root}/j{n}.json", "w"))
        self.assertTrue(jobrunner.check_brake())
        day = json.load(open(f"{self.root}/day.json"))
        self.assertIn("in a row merged nothing", day["hold"]["why"])
        del day["hold"]                                  # a person releases
        json.dump(day, open(f"{self.root}/day.json", "w"))
        self.assertFalse(jobrunner.check_brake())
        self.assertEqual(len(self.said), 1)

    def test_no_push_env(self):
        repo = repo_on_bot(self.root)
        git(repo, "remote", "add", "origin", "https://example.invalid/x.git")
        env = dict(os.environ, **jobrunner.no_push_env(repo))
        run = lambda *a: subprocess.run(["git", "-C", repo, *a], capture_output=True, text=True, env=env).stdout.strip()  # noqa: E731
        self.assertEqual(run("remote", "get-url", "--push", "origin"), jobrunner.DEAD_PUSH)
        self.assertEqual(run("remote", "get-url", "origin"), "https://example.invalid/x.git")    # fetch unchanged
        git(repo, "remote", "add", "other", "git@example.invalid:x.git")
        self.assertTrue(run("remote", "get-url", "--push", "other").startswith(jobrunner.DEAD_PUSH))

    def test_fingerprint_sees_a_change(self):
        repo = repo_on_bot(self.root)
        tools = os.path.join(self.root, "tools")
        os.makedirs(f"{tools}/routes")
        open(f"{tools}/a.py", "w").write("x = 1\n")
        open(f"{tools}/routes/m.json", "w").write("{}")
        lib = os.path.join(self.root, "lib.dylib")
        open(lib, "wb").write(b"game")
        Patch(self, jobrunner, HERE=tools, GAME_LIB=lib, BOT=repo)
        first = jobrunner.fingerprint()
        self.assertEqual(first, jobrunner.fingerprint())
        open(f"{tools}/routes/m.json", "w").write('{"a": 1}')
        open(lib, "wb").write(b"game2")
        open(f"{repo}/new.txt", "w").write("x")
        changed = [k for k, v in jobrunner.fingerprint().items() if first[k] != v]
        self.assertEqual(sorted(changed), sorted(["tools/bot", "bot-app's game library", "wt/bot status"]))

    def test_kill_tree_kills_children_by_pid(self):
        proc = subprocess.Popen(["sh", "-c", "sleep 300 & sleep 300 & wait"], start_new_session=True)
        time.sleep(0.5)
        children = jobrunner.descendants(proc.pid)
        self.assertGreaterEqual(len(children), 2)
        fake = types.SimpleNamespace(id="no-such-job-xyz")
        killed = jobrunner.Job.kill_tree(fake, proc, os.path.join(self.root, "no-such-worktree"))
        proc.wait(timeout=20)
        self.assertIn(proc.pid, killed)
        for pid in children:
            self.assertIn(pid, killed)
            with self.assertRaises(OSError):
                os.kill(pid, 0)

    def test_claude_gets_settings_and_dead_push(self):
        repo = repo_on_bot(self.root)
        git(repo, "remote", "add", "origin", "https://example.invalid/x.git")
        seen = os.path.join(self.root, "seen.json")
        fake = os.path.join(self.root, "claude")
        open(fake, "w").write("#!/usr/bin/env python3\nimport json, os, sys\n"
                              f"json.dump({{'argv': sys.argv, 'git': os.environ.get('GIT_CONFIG_COUNT'), "
                              f"'key': os.environ.get('ANTHROPIC_API_KEY')}}, open({seen!r}, 'w'))\n"
                              "print(json.dumps({'result': 'ok', 'is_error': False}))\n")
        os.chmod(fake, 0o755)
        job = types.SimpleNamespace(args=types.SimpleNamespace(claude=fake), save=lambda **kw: None)
        os.environ["ANTHROPIC_API_KEY"] = "must-not-pass"
        self.addCleanup(os.environ.pop, "ANTHROPIC_API_KEY", None)
        result, why = jobrunner.Job.claude(job, "hi", "m", ["Read"], repo, [], f"{self.root}/out", 60)
        self.assertIsNone(why)
        got = json.load(open(seen))
        argv = got["argv"]
        self.assertEqual(argv[argv.index("--setting-sources") + 1], "project")
        self.assertEqual(json.loads(argv[argv.index("--settings") + 1]),
                         {"permissions": {"blockWritesOutsideWorkingDirectories": True}})
        self.assertTrue(int(got["git"]) >= 2)
        self.assertIsNone(got["key"])

    def test_earlier_jobs_in_the_brief(self):
        first = {"id": "m-1", "key": "m:1,1,0>2,2,0", "state": "failed", "spent": True, "started": "a",
                 "why": "Opus committed no change: mid-air", "opus_said": "the goal is in mid-air",
                 "review": None}
        Patch(self, jobrunner, all_jobs=lambda: {"m-1": first})
        fake = types.SimpleNamespace(key="m:1,1,0>7,7,0", id="m-2")
        text = jobrunner.Job.earlier_jobs(fake)
        self.assertIn("the goal is in mid-air", text)
        self.assertIn("Opus committed no change", text)
        self.assertEqual(jobrunner.Job.earlier_jobs(types.SimpleNamespace(key="m:9,9,0>8,8,0", id="m-3")), "")


class AutopilotGit(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp()
        self.addCleanup(subprocess.run, ["rm", "-rf", self.root])
        self.repo = repo_on_bot(self.root)
        Patch(self, autopilot, BOT=self.repo, REFRESH=f"{self.root}/refresh-pending.json",
              alert=lambda text, **kw: None, LOG=f"{self.root}/autopilot.log")

    def test_tree_must_be_on_bot_with_nothing_in_progress(self):
        self.assertIsNone(autopilot.bot_tree_problem())
        git_dir = git(self.repo, "rev-parse", "--absolute-git-dir")
        open(os.path.join(git_dir, "MERGE_HEAD"), "w").write("0" * 40)
        self.assertIn("MERGE_HEAD", autopilot.bot_tree_problem())
        os.remove(os.path.join(git_dir, "MERGE_HEAD"))
        git(self.repo, "checkout", "-q", "-b", "other")
        self.assertIn("not on branch bot", autopilot.bot_tree_problem())

    def test_undo_never_drops_a_change(self):
        pilot = autopilot.Autopilot()
        before = git(self.repo, "rev-parse", "HEAD")
        open(f"{self.repo}/a.txt", "w").write("two\n")
        git(self.repo, "commit", "-q", "-am", "two")
        open(f"{self.repo}/b.txt", "w").write("someone's work\n")         # untracked
        open(f"{self.repo}/a.txt", "a").write("uncommitted\n")            # a change
        self.assertFalse(pilot.undo(before, "a test merge"))
        self.assertNotEqual(git(self.repo, "rev-parse", "HEAD"), before)
        self.assertIn("uncommitted", open(f"{self.repo}/a.txt").read())
        git(self.repo, "checkout", "--", "a.txt")
        os.remove(f"{self.repo}/b.txt")
        self.assertTrue(pilot.undo(before, "a test merge"))
        self.assertEqual(git(self.repo, "rev-parse", "HEAD"), before)

    def test_refresh_pending_survives_a_restart(self):
        pilot = autopilot.Autopilot()
        self.assertIsNone(pilot.refresh_pending)
        pilot.set_refresh("Opus fix j1")
        self.assertEqual(autopilot.Autopilot().refresh_pending, "Opus fix j1")
        pilot.set_refresh(None)
        self.assertIsNone(autopilot.Autopilot().refresh_pending)


if __name__ == "__main__":
    unittest.main()
