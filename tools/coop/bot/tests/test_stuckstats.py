import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import stuckstats  # noqa: E402

LINES = [
    "[12:00:01] BOT: stuck at 1 2 3 on the way to 4 5 6 (nav, 80 left, in the way: func_door keydoor1 (door 315: locked: something else unlocks it))",
    "[12:00:02] BOT: stuck at 1 2 3 on the way to 4 5 6 (nav, 80 left, in the way: a wall )",
    "[12:00:03] BOT: stuck at 1 2 3 on the way to 4 5 6 (direct, 80 left, in the way: nothing seen )",
    "[12:00:04] BOT: stuck at 1 2 3 on the way to 4 5 6 (nav, 80 left, in the way: player )",
    "[12:00:05] BOT: stuck at 1 2 3 on the way to 4 5 6 (nav, 80 left, in the way: func_static lift)",
    "[12:00:06] BOT: stuck at 1 2 3 on the way to 4 5 6 (nav, 80 left, in the way: func_door )",
    "[12:00:07] BOT: stuck at 1296 -1040 -8 on the way to 1312 -1092 -8 (nav, 54 left, in the way: func_door keydoor1 (door 294: locked: som",
]
PROBE_LINES = [
    "[12:00:08] BOT: stuck at 1 2 3 on the way to 4 5 6 (nav, 80 left, in the way: a ledge )",
    "[12:00:09] BOT: stuck at 1 2 3 on the way to 4 5 6 (nav, 80 left, in the way: a low ceiling )",
    "[12:00:10] BOT: stuck at 1 2 3 on the way to 4 5 6 (direct, 80 left, in the way: a gap )",
]


class CountTest(unittest.TestCase):
    def test_counts_by_kind(self):
        self.assertEqual(stuckstats.count_stucks(LINES),
                         {"door": 3, "wall": 1, "ledge": 0, "low ceiling": 0, "gap": 0, "client": 1, "nothing seen": 1,
                          "other": 1, "total": 7})

    def test_ledge_low_ceiling_gap(self):
        counts = stuckstats.count_stucks(LINES + PROBE_LINES)
        self.assertEqual((counts["ledge"], counts["low ceiling"], counts["gap"]), (1, 1, 1))
        self.assertEqual((counts["door"], counts["wall"], counts["nothing seen"], counts["total"]), (3, 1, 1, 10))

    def test_ignores_other_lines(self):
        lines = ["[12:00:00] BOT: arrived at 1 2 3 after 100 ms (1 hops)", "COOP: something", ""]
        self.assertEqual(stuckstats.count_stucks(lines)["total"], 0)


if __name__ == "__main__":
    unittest.main()
