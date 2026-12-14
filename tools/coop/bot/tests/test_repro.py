import json
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import repro  # noqa: E402

LOG = """2026-12-14 10:00:00 Running Jedi Outcast Mode
2026-12-14 10:00:05 COOP: link up
2026-12-14 10:00:10 COOP: the game stands still (the guest's menu open)
continued line without a stamp
2026-12-14 10:00:20 COOP: the game goes on (no menu open)
"""


class Repro(unittest.TestCase):
    def test_every_scenario_file_is_well_formed(self):
        every = repro.scenarios()
        self.assertGreaterEqual(len(every), 5)
        for name, s in every.items():
            if name == "bespin_platform-reborn-bolts":
                continue        # the older format: steps only, no assertions yet
            self.assertEqual(repro.check_scenario(s), [], name)

    def test_steps_become_one_command_string_per_machine(self):
        s = {"map": "m", "setup": ["notarget"], "steps": [
            {"do": "wait", "seconds": 2}, {"do": "console", "who": "guest", "cmd": "coop_press 27"},
            {"do": "wait", "seconds": 0.5}, {"do": "console", "who": "host", "cmd": "kill"}]}
        self.assertEqual(repro.onworld(s, "guest"), "notarget; wait 2000; coop_press 27; wait 500")
        self.assertEqual(repro.onworld(s, "host"), "notarget; wait 2000; wait 500; kill")

    def test_plan_always_rejects_a_closed_link(self):
        s = {"map": "m", "expect": [{"who": "host", "log": "a"}, {"who": "guest", "log": "b", "within": 10}]}
        p = repro.plan(s)
        self.assertEqual(p["ExpectHost"], ["a"])
        self.assertEqual(p["ExpectGuest"], [])      # a timed rule is checked afterwards, not by the launcher
        self.assertIn("link closed", p["RejectHost"])
        self.assertIn("link closed", p["RejectGuest"])
        self.assertIn("+coop_host", p["HostArgs"])
        self.assertTrue(any(a.startswith("+coop_connect") for a in p["GuestArgs"]))

    def test_powershell_script_quotes_single_quotes(self):
        s = {"map": "m", "expect": [{"who": "host", "log": "the guest's menu"}]}
        script = repro.powershell_script(repro.plan(s))
        self.assertIn("'the guest''s menu'", script)
        self.assertIn("-Port 29190", script)

    def test_log_times_count_from_the_first_line(self):
        lines = repro.parse_log(LOG)
        self.assertEqual(lines[0][0], 0)
        self.assertEqual(lines[2][0], 10)
        self.assertEqual(lines[3], (10, "continued line without a stamp"))

    def test_evaluate_expect_within_min_and_reject(self):
        s = {"map": "m", "expect": [
            {"who": "host", "log": "stands still"},
            {"who": "host", "log": "link up", "within": 3},
            {"who": "host", "log": "goes on", "min": 2}],
            "reject": [{"who": "host", "log": "continued"}]}
        failed = repro.evaluate(s, {"host": LOG, "guest": ""})
        self.assertEqual(len(failed), 3)
        self.assertTrue(any("after 5 s" in f for f in failed))
        self.assertTrue(any("x2, found 1" in f for f in failed))
        self.assertTrue(any("must not match" in f for f in failed))
        ok = {"map": "m", "expect": [{"who": "host", "log": "stands still", "within": 10}]}
        self.assertEqual(repro.evaluate(ok, {"host": LOG, "guest": ""}), [])

    def test_evaluate_a_closed_link_fails_unless_allowed(self):
        s = {"map": "m", "expect": [{"who": "host", "log": "link up"}]}
        log = LOG + "2026-12-14 10:00:30 COOP: link closed: peer left (quit)\n"
        self.assertEqual(len(repro.evaluate(s, {"host": log, "guest": ""})), 1)
        s["allow_link_closed"] = True
        self.assertEqual(repro.evaluate(s, {"host": log, "guest": ""}), [])

    def test_a_scenario_without_expectations_is_refused(self):
        self.assertIn("no expect: a scenario must prove something", repro.check_scenario({"map": "m"}))


if __name__ == "__main__":
    unittest.main()
