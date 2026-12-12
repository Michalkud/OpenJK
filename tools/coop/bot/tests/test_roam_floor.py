import glob
import os
import sys
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402
import unstick  # noqa: E402

ASSETS = glob.glob(os.path.join(os.environ.get("JEDI_COOP_ROOT", os.path.expanduser("~/jedi-coop")), "xhn11-run/base/assets*.pk3"))


@unittest.skipUnless(ASSETS, "needs the game's assets (xhn11-run/base)")
class RoamFloorTest(unittest.TestCase):
    def test_mid_air_waypoint_is_no_goal(self):
        said = []
        fake = types.SimpleNamespace(map="artus_mine", event=lambda text, kind="info": said.append(text))
        stood = [3635, -2785, 1196]          # where a bot stood (run 20261208-005822-48146)
        mid_air = [272, -1216, 1080]         # waypoint 186: rock about 800 units below (the first Opus job)
        self.assertEqual(supervisor.Supervisor.grounded(fake, [stood, mid_air], os.devnull), [stood])
        self.assertTrue(any("1 of 2 waypoints have no floor" in s for s in said))

    def test_unreadable_map_keeps_every_waypoint(self):
        said = []
        fake = types.SimpleNamespace(map="no_such_map", event=lambda text, kind="info": said.append(text))
        points = [[0, 0, 0], [64, 64, 64]]
        self.assertEqual(supervisor.Supervisor.grounded(fake, points, os.devnull), points)
        self.assertTrue(said)

    def test_roam_starts_from_nearest_waypoint_with_floor(self):
        import json
        import tempfile
        # 0-1: a mid-air island right by the host; 2-4: a floor connected among itself, a bit further away
        graph = [{"node": 0, "origin": [0, 0, 500], "edges": [1]}, {"node": 1, "origin": [10, 0, 500], "edges": [0]},
                 {"node": 2, "origin": [400, 0, 0], "edges": [3]}, {"node": 3, "origin": [800, 0, 0], "edges": [2, 4]},
                 {"node": 4, "origin": [1200, 0, 0], "edges": [3]}]
        with tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False) as dump:
            dump.write("".join(json.dumps(n) + "\n" for n in graph))
        self.addCleanup(os.unlink, dump.name)
        fake = types.SimpleNamespace(map="m", event=lambda text, kind="info": None,
                                     host=types.SimpleNamespace(state={"origin": [0, 0, 480]}),
                                     grounded=lambda points, dump: [p for p in points if p[2] == 0])
        goals = [s["at"] for s in supervisor.Supervisor.roam_route(fake, dump.name)["steps"] if s["do"] == "goto"]
        self.assertEqual(goals, [[400, 0, 0], [800, 0, 0], [1200, 0, 0]])

    def test_far_goals_are_kept(self):
        import json
        import tempfile
        # the host stands 3000+ units from the nearest waypoint with floor (artus_mine's spawn, or yavin_canyon's
        # open ground, which the bots do walk): the goals stay; play_map's roam_cut ends a roam that reaches none
        graph = [{"node": 0, "origin": [3000, 0, 0], "edges": [1]}, {"node": 1, "origin": [3400, 0, 0], "edges": [0]}]
        with tempfile.NamedTemporaryFile("w", suffix=".jsonl", delete=False) as dump:
            dump.write("".join(json.dumps(n) + "\n" for n in graph))
        self.addCleanup(os.unlink, dump.name)
        fake = types.SimpleNamespace(map="m", event=lambda text, kind="info": None,
                                     host=types.SimpleNamespace(state={"origin": [0, 0, 0]}),
                                     grounded=lambda points, dump: points)
        steps = supervisor.Supervisor.roam_route(fake, dump.name)["steps"]
        self.assertEqual([s["do"] for s in steps], ["goto", "goto", "skip"])

    def test_not_a_real_goal_never_goes_to_opus(self):
        cases = {}
        for run in ("a", "b", "c"):
            unstick.record(cases, "m:1,1,0>2,2,0", "jump", False, "semif", run)
        case = cases["m:1,1,0>2,2,0"]
        self.assertTrue(unstick.opus_case(case))
        self.assertFalse(unstick.opus_case(dict(case, status="not a real goal")))


if __name__ == "__main__":
    unittest.main()
