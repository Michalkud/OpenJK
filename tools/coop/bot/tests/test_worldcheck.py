import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import worldcheck  # noqa: E402


def move(kind, time=0, duration=0, base=(0, 0, 0), delta=(0, 0, 0)):
    return {"type": kind, "time": time, "duration": duration, "base": list(base), "delta": list(delta)}


def ent(center, time=None, pos=None, origin=None, num=50, classname="func_static", targetname="", script=None):
    e = {"num": num, "classname": classname, "targetname": targetname, "center": list(center),
         "origin": list(origin if origin is not None else center), "size": [10, 10, 10], "eType": 4}
    if time is not None:
        e["time"] = time
    if pos is not None:
        e["pos"] = pos
    if script is not None:
        e["scriptName"] = script
    return e


class EvaluateTest(unittest.TestCase):
    def test_stationary_and_interpolate_stay_at_base(self):
        for kind in (worldcheck.TR_STATIONARY, worldcheck.TR_INTERPOLATE):
            self.assertEqual(worldcheck.evaluate(move(kind, 100, 0, (1, 2, 3), (50, 0, 0)), 5000), [1, 2, 3])

    def test_linear(self):
        tr = move(worldcheck.TR_LINEAR, 1000, 0, (0, 0, 0), (1000, -200, 0))
        self.assertEqual(worldcheck.evaluate(tr, 1500), [500, -100, 0])
        self.assertEqual(worldcheck.evaluate(tr, 900), [-100, 20, 0])     # before the start: backwards

    def test_linear_stop_holds_at_both_ends(self):
        tr = move(worldcheck.TR_LINEAR_STOP, 1000, 2000, (0, 0, 0), (100, 0, 0))
        self.assertEqual(worldcheck.evaluate(tr, 500), [0, 0, 0])
        self.assertEqual(worldcheck.evaluate(tr, 2000), [100, 0, 0])
        self.assertEqual(worldcheck.evaluate(tr, 9000), [200, 0, 0])

    def test_nonlinear_stop(self):
        tr = move(worldcheck.TR_NONLINEAR_STOP, 0, 2000, (0, 0, 0), (100, 0, 0))
        self.assertEqual(worldcheck.evaluate(tr, 0), [0, 0, 0])
        self.assertAlmostEqual(worldcheck.evaluate(tr, 1000)[0], 2 * 100 * 0.7071068, places=3)
        self.assertAlmostEqual(worldcheck.evaluate(tr, 5000)[0], 200, places=3)     # held at the end

    def test_sine(self):
        tr = move(worldcheck.TR_SINE, 0, 4000, (10, 0, 0), (0, 0, 64))
        self.assertAlmostEqual(worldcheck.evaluate(tr, 1000)[2], 64, places=3)
        self.assertAlmostEqual(worldcheck.evaluate(tr, 3000)[2], -64, places=3)
        self.assertEqual(worldcheck.evaluate(tr, 1000)[0], 10)

    def test_gravity(self):
        tr = move(worldcheck.TR_GRAVITY, 0, 0, (0, 0, 100), (0, 0, 0))
        self.assertAlmostEqual(worldcheck.evaluate(tr, 1000)[2], 100 - 400, places=3)


class MismatchTest(unittest.TestCase):
    def test_fast_mover_dumped_at_different_times_agrees(self):
        # ns_streets dual_pod1: the same move, the guest's dump 46 ms earlier, 134 units apart
        tr = move(worldcheck.TR_NONLINEAR_STOP, 31050, 5000, (-320, -2672, 1752), (-8, 1873.6, -33.6))
        host_at = worldcheck.evaluate(tr, 31450)
        guest_at = worldcheck.evaluate(tr, 31404)
        host = ent(host_at, 31450, tr)
        guest = ent(guest_at, 31404, tr)
        self.assertGreater(worldcheck.dist(host["center"], guest["center"]), 40)
        self.assertIsNone(worldcheck.mover_mismatch(host, guest))
        self.assertLess(worldcheck.dist(worldcheck.moved_to(guest, 31450), host_at), 0.01)

    def test_brush_offset_is_kept(self):
        # a brush entity: its centre is away from its origin; only the move is added
        tr = move(worldcheck.TR_LINEAR, 0, 0, (0, 0, 0), (2000, 0, 0))
        host = ent((600, 50, 0), 250, tr, origin=(500, 0, 0))
        guest = ent((500, 50, 0), 200, tr, origin=(400, 0, 0))
        self.assertEqual(worldcheck.moved_to(guest, 250), [600, 50, 0])
        self.assertIsNone(worldcheck.mover_mismatch(host, guest))

    def test_old_tram_case_same_move_different_place_is_a_mismatch(self):
        # artus_detention before cc6c13d7: the guest held the host's (resting) move, its tram stood at spawn
        tr = move(worldcheck.TR_STATIONARY, 0, 0, (-1112, 4344, 648))
        host = ent((-1112, 4344, 648), 23300, tr)
        guest = ent((-2040, 4344, 648), 23308, tr)
        self.assertAlmostEqual(worldcheck.mover_mismatch(host, guest), 928, places=3)

    def test_host_moving_guest_standing_is_a_mismatch(self):
        host = ent((1000, 0, 0), 1000, move(worldcheck.TR_LINEAR, 0, 0, (0, 0, 0), (1000, 0, 0)))
        guest = ent((0, 0, 0), 1000, move(worldcheck.TR_STATIONARY, 0, 0, (0, 0, 0)))
        self.assertAlmostEqual(worldcheck.mover_mismatch(host, guest), 1000, places=3)

    def test_missing_time_falls_back_to_centres(self):
        tr = move(worldcheck.TR_LINEAR, 0, 0, (0, 0, 0), (2000, 0, 0))
        host = ent((600, 0, 0), None, tr)     # an old game build: no "time"
        guest = ent((500, 0, 0), 200, tr)
        self.assertAlmostEqual(worldcheck.mover_mismatch(host, guest), 100, places=3)
        self.assertEqual(worldcheck.moved_to(ent((5, 6, 7)), 1000), [5, 6, 7])
        self.assertIsNone(worldcheck.mover_mismatch(ent((0, 0, 0)), ent((40, 0, 0))))   # 40 is not over the limit
        self.assertEqual(worldcheck.mover_mismatch(ent((0, 0, 0)), ent((41, 0, 0))), 41)


class NameTest(unittest.TestCase):
    def test_script_name_and_number(self):
        h = ent((0, 0, 0), 10, move(0), num=859, script="dual_pod1")
        self.assertEqual(worldcheck.record_name(h, (-323, -1937)), ("func_static-dual_pod1-859", "dual_pod1"))

    def test_targetname_when_no_script_name(self):
        h = ent((0, 0, 0), 10, move(0), num=12, targetname="lift1", script="")
        self.assertEqual(worldcheck.record_name(h, (5, 6)), ("func_static-lift1-12", "lift1"))

    def test_position_when_unnamed_or_old_build(self):
        h = ent((0, 0, 0), 10, move(0), num=12, script="")
        self.assertEqual(worldcheck.record_name(h, (-323.7, -1937.2)), ("func_static--323_-1937", ""))
        old = ent((0, 0, 0), num=12, targetname="lift1")       # no scriptName field: today's name
        self.assertEqual(worldcheck.record_name(old, (5, 6)), ("func_static-lift1-5_6", "lift1"))


if __name__ == "__main__":
    unittest.main()
