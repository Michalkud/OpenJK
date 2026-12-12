import os
import sys
import tempfile
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import jobs  # noqa: E402
import unstick  # noqa: E402


def opus(key, first=0.0):
    cases = {}
    for n, run in enumerate(("a", "b", "c")):
        unstick.record(cases, key, "jump", False, "semif", run, at=first + n)
    return dict(cases[key], where10s=[0, 0, 0], goal=[100, 0, 0], radius=48, side="guest")


class JobsTest(unittest.TestCase):
    def test_pause_only(self):
        now = time.time()
        self.assertTrue(jobs.can_start({}, now))
        self.assertFalse(jobs.can_start({"pause_until": now + 3600}, now))
        self.assertTrue(jobs.can_start({"pause_until": now - 10}, now))
        self.assertTrue(jobs.can_start({"2026-12-08": {"jobs": 500, "reviews": 500}}, now))

    def test_pick_case_skips_spent_and_reopened(self):
        old, new, reopened = "m:1,1,0>2,2,0", "m:5,5,0>6,6,0", "n:1,1,0>2,2,0"
        stores = {"m": {old: opus(old, first=10), new: opus(new, first=20)},
                  "n": {reopened: dict(opus(reopened, first=1), reopened=True)}}
        self.assertEqual(jobs.pick_case(stores, {}), ("m", old))
        spent = {"j1": {"key": old, "state": "failed"}, "j2": {"key": old, "state": "kept"}}
        self.assertEqual(jobs.pick_case(stores, spent), ("m", new))
        # a job Claude never ran (unavailable) does not count
        unavailable = {"j1": {"key": old, "state": "failed", "spent": False}, "j2": {"key": old, "state": "failed"}}
        self.assertEqual(jobs.pick_case(stores, unavailable), ("m", old))
        stores["m"][new]["status"] = "needs a person"
        self.assertIsNone(jobs.pick_case(stores, spent))

    def test_job_id(self):
        self.assertEqual(jobs.job_id("kejim_post", "kejim_post:70,10,-9>72,12,-9"), "kejim_post-70-10--9-72-12--9")

    def test_proof_route_shape(self):
        route = jobs.proof_route(opus("m:1,1,0>2,2,0"), "guest")
        self.assertEqual([s["do"] for s in route], ["jump", "wait", "goto"])
        self.assertEqual(route[0]["at"], [0, 0, 0])
        self.assertTrue(route[2]["noshortcut"])
        self.assertEqual(route[2]["radius"], 48)
        self.assertEqual(route[2]["at"], [100, 0, 0])
        self.assertEqual(route[2]["who"], "guest")

    def test_proof_fails_on_shortcut_or_jump(self):
        # the supervisor's own lines: save_map_result's event when every step was done and when one failed
        done = "map kejim_post: failed the route ended without leaving the map"
        stopped = "map kejim_post: failed stopped at step 3: proof: walk to the stuck goal with no shortcut"
        start = "PLANNED JUMP guest: to [1, 2, 3]"
        self.assertFalse(jobs.proof_passed([start, "SHORTCUT guest: jumps to [4, 5, 6] (walk stuck)"], done))
        self.assertTrue(jobs.proof_passed([start, "step 3/3: proof", "guest: arrived at 4 5 6 after 900 ms"], done))
        self.assertFalse(jobs.proof_passed([start, "guest: arrived ...", "PLANNED JUMP guest: to [4, 5, 6]"], done))
        self.assertFalse(jobs.proof_passed([start, "guest: arrived ..."], stopped))
        self.assertFalse(jobs.proof_passed([start], ""))
        self.assertFalse(jobs.proof_passed(["guest: arrived ..."], done))       # never put at the start

    def test_diff_allowed(self):
        self.assertEqual(jobs.diff_allowed(["codeJK2/game/g_coop_bot.cpp", "code/coop/coop_move.cpp",
                                            "tests/coop/test_move.cpp"]), [])
        self.assertEqual(jobs.diff_allowed(["codeJK2/game/g_coop_bot.cpp", "tools/bot/supervisor.py",
                                            "codeJK2/game/g_coop_life.cpp"]),
                         ["tools/bot/supervisor.py", "codeJK2/game/g_coop_life.cpp"])

    def test_anti_goal_lines(self):
        diff = ("+++ b/codeJK2/game/g_coop_bot.cpp\n"
                "+\tVectorCopy( spot, self->currentOrigin );\n"
                "+\tgi.SendConsoleCommand( \"setviewpos 1 2 3\" );\n"
                "+\tbot.goalRadius = 96;\n"
                "-\tsetviewpos removed\n"
                "+\tif ( level.time > bot.crouchUntil ) {\n")
        found = jobs.anti_goal_lines(diff)
        self.assertEqual(len(found), 3)
        self.assertEqual(jobs.anti_goal_lines("+\tbot.crouchUntil = level.time + 100;\n"), [])

    def test_verdict_last_line(self):
        self.assertEqual(jobs.verdict("findings\nVERDICT: do not merge\nmore\nVERDICT: merge\n"), "merge")
        self.assertEqual(jobs.verdict("VERDICT: merge\n**VERDICT: do not merge** (teleports)"), "do not merge")
        self.assertIsNone(jobs.verdict("looks fine to me"))

    def test_run_hours(self):
        with tempfile.TemporaryDirectory() as root:
            run = os.path.join(root, "20261208-010000-123")
            os.makedirs(run)
            open(os.path.join(run, "host.log"), "w").close()
            start = jobs.run_start(run)
            os.utime(os.path.join(run, "host.log"), (start + 5400, start + 5400))
            self.assertAlmostEqual(jobs.run_hours([run, os.path.join(root, "nothing")]), 1.5)

    def test_watch_verdict(self):
        base = {"hours": 30, "stucks": 30, "crashes": 0}
        self.assertEqual(jobs.watch_verdict(base, {"hours": 10, "stucks": 100, "crashes": 9}), "wait")
        self.assertEqual(jobs.watch_verdict(base, {"hours": 30, "stucks": 30, "crashes": 0}), "keep")
        self.assertEqual(jobs.watch_verdict(base, {"hours": 30, "stucks": 46, "crashes": 0}), "revert")
        self.assertEqual(jobs.watch_verdict(base, {"hours": 30, "stucks": 30, "crashes": 1}), "revert")


if __name__ == "__main__":
    unittest.main()
