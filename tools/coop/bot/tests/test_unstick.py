import copy
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import unstick  # noqa: E402

# the game's own door words (state "doorWords", coop_door.cpp CoopDoor_Words)
USE_KEY_DOOR = {"num": 40, "verdict": 3, "words": "closed: opens with the use key", "targetname": "d1"}
LOCKED_DOOR = {"num": 41, "verdict": 7, "words": "locked: something else unlocks it", "targetname": "d2"}


def never(_options):
    raise AssertionError("ask must not be called")


class UnstickTest(unittest.TestCase):
    def test_spot_key_grid(self):
        self.assertEqual(unstick.spot_key("m", [127, -1, 0], [64, 63, 70]), "m:1,-1,0>1,0,1")

    def test_opens_case(self):
        for status in ("stuck", "unreachable", "late"):
            self.assertTrue(unstick.opens_case(status, None), status)
        self.assertFalse(unstick.opens_case("arrived", None))
        self.assertFalse(unstick.opens_case("blocked", {"words": "locked: something else unlocks it"}))
        self.assertTrue(unstick.opens_case("blocked", {"words": ""}))
        # the real strings: a use-key door is exactly what the use move is for; "key" in it is no reason
        self.assertTrue(unstick.opens_case("blocked", USE_KEY_DOOR))
        self.assertFalse(unstick.opens_case("blocked", LOCKED_DOOR))
        self.assertFalse(unstick.opens_case("blocked", {"verdict": 6, "words": "locked: needs a key"}))

    def test_switch_door_is_no_reason(self):
        # verdict 10: the bot presses the switch beside it, so it is not a door "no move of ours opens"
        self.assertFalse(unstick.door_reason({"num": 217, "verdict": 10, "words": "closed: a use switch by it opens it"}))
        self.assertTrue(unstick.door_reason({"num": 219, "verdict": 9, "words": "closed: a switch, trigger or script elsewhere opens it"}))

    def test_opus_worthy_never_for_door_reason(self):
        for status in ("stuck", "unreachable", "late", "blocked"):
            self.assertFalse(unstick.opus_worthy(status, LOCKED_DOOR), status)
            self.assertFalse(unstick.opus_worthy(status, {"words": "switched off: a script turns it on"}), status)
        self.assertTrue(unstick.opus_worthy("stuck", None))
        self.assertTrue(unstick.opus_worthy("blocked", USE_KEY_DOOR))

    def test_remembered_move_first(self):
        result = unstick.next_move({"crouch": {"ok": 2, "fail": 0}}, "wall", [], False, never)
        self.assertEqual(result, ("crouch", "remembered"))

    def test_remembered_move_dropped_when_failing(self):
        asked = []

        def ask(options):
            asked.append(options)
            return "jump", "semif"
        result = unstick.next_move({"crouch": {"ok": 1, "fail": 2}}, "wall", [], False, ask)
        self.assertEqual(result, ("jump", "semif"))
        self.assertEqual(len(asked), 1)
        self.assertIn("crouch", asked[0])

    def test_control_uses_coded_order(self):
        self.assertEqual(unstick.next_move({}, "ledge", ["jump"], True, never), ("back_up", "control"))

    def test_control_every_fifth_case(self):
        self.assertEqual([n for n in range(10) if unstick.is_control(n)], [4, 9])

    def test_three_moves_max(self):
        self.assertIsNone(unstick.next_move({}, "wall", ["jump", "back_up", "crouch"], False, never))

    def test_offered_moves_only(self):
        # a move the spot does not offer (no mover near: no ride) is neither remembered nor asked about
        asked = []

        def ask(options):
            asked.append(set(options))
            return "wait", "semif"
        result = unstick.next_move({"ride": {"ok": 5, "fail": 0}}, "wall", [], False, ask, offered=["wait", "jump"])
        self.assertEqual(result, ("wait", "semif"))
        self.assertEqual(asked, [{"wait", "jump"}])

    def test_success_needs_progress_and_life(self):
        self.assertTrue(unstick.moved_on(300, 251, False, False))
        self.assertFalse(unstick.moved_on(300, 260, False, False))
        self.assertFalse(unstick.moved_on(300, 100, False, True))
        self.assertTrue(unstick.moved_on(300, 300, True, False))

    def test_record_and_merge(self):
        key = "m:1,1,0>2,2,0"
        start = unstick.record({}, key, "jump", False, "semif", "r0", at=1)
        disk = copy.deepcopy(start)
        run_a = copy.deepcopy(start)
        run_b = copy.deepcopy(start)
        unstick.record(run_a, key, "jump", False, "semif", "ra", at=2)
        unstick.record(run_a, key, "crouch", True, "semif", "ra", at=3)
        unstick.record(run_b, key, "jump", False, "control", "rb", at=4)
        disk = unstick.merge_cases(disk, start, run_a)
        disk = unstick.merge_cases(disk, start, run_b)
        case = disk[key]
        self.assertEqual(case["moves"]["jump"], {"ok": 0, "fail": 3})
        self.assertEqual(case["moves"]["crouch"], {"ok": 1, "fail": 0})
        self.assertEqual(sorted(case["runs"]), ["r0", "ra", "rb"])
        self.assertEqual(len(case["history"]), 4)

    def test_merge_keeps_status_set_elsewhere(self):
        key = "m:1,1,0>2,2,0"
        before = unstick.record({}, key, "jump", False, "semif", "r0", at=1)
        disk = copy.deepcopy(before)
        disk[key]["status"] = "job"             # the job runner took the spot meanwhile
        after = unstick.record(copy.deepcopy(before), key, "wait", False, "semif", "r1", at=2)
        self.assertEqual(unstick.merge_cases(disk, before, after)[key]["status"], "job")

    def test_record_reopens_fixed(self):
        key = "m:1,1,0>2,2,0"
        cases = {key: dict(unstick.new_case(), status="fixed")}
        unstick.record(cases, key, "jump", True, "remembered", "r9")
        self.assertTrue(cases[key]["reopened"])
        self.assertFalse(unstick.opus_case(cases[key]))

    def test_opus_case_three_runs(self):
        key = "m:1,1,0>2,2,0"
        cases = {}
        for run in ("a", "b", "c"):
            unstick.record(cases, key, "jump", False, "semif", run)
        self.assertTrue(unstick.opus_case(cases[key]))
        with_ok = copy.deepcopy(cases)
        unstick.record(with_ok, key, "crouch", True, "semif", "c")
        self.assertFalse(unstick.opus_case(with_ok[key]))
        self.assertFalse(unstick.opus_case(dict(cases[key], status="needs a person")))
        self.assertFalse(unstick.opus_case(dict(cases[key], noOpus="door")))
        two = {}
        for run in ("a", "b"):
            unstick.record(two, key, "jump", False, "semif", run)
        self.assertFalse(unstick.opus_case(two[key]))

    def test_rates_weak(self):
        def batch(n, ok, **extra):
            return [dict({"outcome": i < ok}, **extra) for i in range(n)]
        control = batch(10, 2, control=True, source="control")
        self.assertTrue(unstick.rates(batch(50, 10, source="semif") + control)["weak"])
        self.assertFalse(unstick.rates(batch(50, 25, source="semif") + control)["weak"])
        self.assertIsNone(unstick.rates(batch(49, 49, source="semif") + control)["weak"])
        counted = unstick.rates(batch(3, 1, source="default") + control)
        self.assertEqual(counted["fallback"], {"n": 3, "ok": 1})
        self.assertEqual(counted["model"], {"n": 0, "ok": 0})
        # a remembered move in a control case is not the coded order; a proof run's records count nowhere
        left_out = unstick.rates(batch(5, 5, control=True, source="remembered") + batch(4, 0, source="semif", proof=True)
                                 + control)
        self.assertEqual(left_out["control"], {"n": 10, "ok": 2})
        self.assertEqual(left_out["model"], {"n": 0, "ok": 0})

    def test_state_text_short(self):
        state = {"origin": [100, 200, 0], "goal": {"status": "stuck", "falls": 1},
                 "blockedBy": {"num": 1022, "classname": "worldspawn", "targetname": "", "kind": "low ceiling"},
                 "blockDoor": USE_KEY_DOOR, "hop": {"kind": "crouch", "from": 3, "to": 4}}
        nearby = {"movers": [{"num": 70 + i, "classname": "func_plat" * 20, "dist": 100} for i in range(30)],
                  "partner": "x" * 2000}
        text = unstick.state_text(state, [400, 200, 64], ["jump", "back_up"] * 100, nearby)
        self.assertLessEqual(len(text), 1200)
        self.assertIn("in the way", text)
        self.assertIn("low ceiling", text)


if __name__ == "__main__":
    unittest.main()
