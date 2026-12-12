"""The roam's cut after 2 unreached goals, and no goal of one level sent on another (valley's cutscene)."""
import os
import sys
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402

ROAM = [{"do": "goto"}] * 6 + [{"do": "skip"}]


class RoamCut(unittest.TestCase):
    def test_two_unreached_goals_end_the_roam(self):
        self.assertEqual(supervisor.roam_cut([False, False], 1, ROAM), 6)

    def test_a_reached_goal_keeps_the_roam(self):
        self.assertIsNone(supervisor.roam_cut([True, False], 1, ROAM))
        self.assertIsNone(supervisor.roam_cut([False, True], 1, ROAM))
        self.assertIsNone(supervisor.roam_cut([False], 0, ROAM))
        # judged once, on the first 2 goals: later misses never cut
        self.assertIsNone(supervisor.roam_cut([True, False, False], 2, ROAM))

    def test_nothing_to_cut(self):
        self.assertIsNone(supervisor.roam_cut([False, False], 1, [{"do": "goto"}, {"do": "goto"}, {"do": "skip"}]))
        self.assertIsNone(supervisor.roam_cut([False, False], 1, [{"do": "goto"}] * 4))     # no exit step


class RoamCap(unittest.TestCase):
    def test_cap_drops_the_rest_for_the_exit(self):
        self.assertEqual(supervisor.roam_capped(600, 600, 3, ROAM), 6)
        self.assertEqual(supervisor.roam_capped(2966, 600, 0, ROAM), 6)

    def test_no_cap_before_time_or_when_off(self):
        self.assertIsNone(supervisor.roam_capped(599, 600, 3, ROAM))
        self.assertIsNone(supervisor.roam_capped(5000, 0, 3, ROAM))          # --roam-cap 0: off

    def test_the_exit_itself_and_routes_without_one(self):
        self.assertIsNone(supervisor.roam_capped(900, 600, 6, ROAM))         # already at the exit
        self.assertIsNone(supervisor.roam_capped(900, 600, 2, [{"do": "goto"}] * 4))     # no exit step to take

    def test_option(self):
        import subprocess
        out = subprocess.run([sys.executable, supervisor.__file__, "--help"], capture_output=True, text=True).stdout
        self.assertIn("--roam-cap", out)
        self.assertIn("0: no cap", " ".join(out.split()))


class LevelChange(unittest.TestCase):
    def fake(self, current):
        sent, said = [], []
        side = types.SimpleNamespace(name="host", state={"map": current, "goal": {"status": "stuck"}, "health": 100},
                                     send=sent.append, origin=lambda: [0, 0, 0])
        sup = types.SimpleNamespace(map="valley", host=side, guest=side, walk_sides=[], tick=lambda: None,
                                    wait=lambda seconds: None, event=lambda text, kind="info": said.append(text),
                                    near=lambda s, point, radius: False)
        sup.left_map = lambda: supervisor.Supervisor.left_map(sup)
        sup.unstick = lambda *a: self.fail("no stuck case on another level")
        return sup, side, sent, said

    def test_left_map(self):
        sup, _, _, _ = self.fake("valley")
        self.assertFalse(sup.left_map())
        sup.host.state["map"] = "yavin_temple"
        self.assertTrue(sup.left_map())
        sup.host.state = None
        self.assertFalse(sup.left_map())

    def test_walk_ends_when_the_level_changed(self):
        sup, side, sent, said = self.fake("yavin_temple")
        ok = supervisor.Supervisor.go(sup, [side], [-932, -942, -62], 72, 25, allow_shortcut=False)
        self.assertFalse(ok)
        self.assertEqual([c for c in sent if c.startswith("bot_goto")], [])

    def test_walk_ends_when_the_level_changes_during_it(self):
        sup, side, sent, said = self.fake("valley")
        sup.tick = lambda: side.state.update(map="yavin_temple")     # the cutscene's level change
        ok = supervisor.Supervisor.go(sup, [side], [-932, -942, -62], 72, 25, allow_shortcut=False)
        self.assertFalse(ok)
        self.assertEqual(len([c for c in sent if c.startswith("bot_goto")]), 1)       # sent while still in valley
        self.assertTrue(any("the level changed to yavin_temple" in s for s in said))

    def test_no_stuck_case_on_another_level(self):
        sup, side, _, _ = self.fake("yavin_temple")
        self.assertFalse(supervisor.Supervisor.unstick(sup, side, [-932, -942, -62], 72, "stuck"))


if __name__ == "__main__":
    unittest.main()
