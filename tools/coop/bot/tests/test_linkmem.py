import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import linkmem  # noqa: E402


class LinkMemTest(unittest.TestCase):
    def test_lines_empty_is_none(self):
        self.assertEqual(linkmem.lines({}), ["bot_link none"])
        self.assertEqual(linkmem.lines(None), ["bot_link none"])

    def test_lines_one_per_link(self):
        self.assertEqual(linkmem.lines({"3-7": {"kind": 3, "need": 0, "ok": 2, "fail": 1}}), ["bot_link 3 7 3 0 2 1"])

    def test_merge_only_changes(self):
        memory = {"1-2": {"kind": 1, "need": 0, "ok": 5, "fail": 0}, "3-7": {"kind": 3, "need": 0, "ok": 2, "fail": 1}}
        before = {"3-7": {"kind": 3, "need": 0, "ok": 2, "fail": 1}, "1-2": {"kind": 1, "need": 0, "ok": 1, "fail": 0}}
        after = {"3-7": {"kind": 3, "need": 0, "ok": 3, "fail": 1}, "1-2": {"kind": 1, "need": 0, "ok": 1, "fail": 0},
                 "8-9": {"kind": 4, "need": 1, "ok": 1, "fail": 0}}
        merged = linkmem.merge(memory, before, after)
        self.assertEqual(merged["1-2"], {"kind": 1, "need": 0, "ok": 5, "fail": 0})    # another pair's walks stay
        self.assertEqual(merged["3-7"], {"kind": 3, "need": 0, "ok": 3, "fail": 1})    # ours: one more walk
        self.assertEqual(merged["8-9"], {"kind": 4, "need": 1, "ok": 1, "fail": 0})    # learnt now
        self.assertEqual(memory["3-7"]["ok"], 2)                                         # the input is not changed

    def test_merge_adds_our_difference_to_others(self):
        memory = {"3-7": {"kind": 3, "need": 0, "ok": 10, "fail": 0}}
        merged = linkmem.merge(memory, {"3-7": {"kind": 3, "need": 0, "ok": 2, "fail": 0}},
                               {"3-7": {"kind": 3, "need": 0, "ok": 2, "fail": 1}})
        self.assertEqual(merged["3-7"], {"kind": 3, "need": 0, "ok": 10, "fail": 1})

    def test_table_from_stats(self):
        self.assertEqual(linkmem.table([[3, 7, 3, 0, 2, 1, 0], [8, 9, 4, 1, 1, 0, 1]]),
                         {"3-7": {"kind": 3, "need": 0, "ok": 2, "fail": 1},
                          "8-9": {"kind": 4, "need": 1, "ok": 1, "fail": 0}})
        self.assertEqual(linkmem.table([]), {})

    # the final review's I6: a dropped link stayed dropped for the whole fleet, forever
    def test_decay_halves_links_not_tried_for_a_day(self):
        day = 86400
        memory = {"3-7": {"kind": 3, "need": 0, "ok": 1, "fail": 6, "at": 1000},
                  "8-9": {"kind": 4, "need": 0, "ok": 4, "fail": 4, "at": 1000 + 2 * day + 5},
                  "1-2": {"kind": 1, "need": 0, "ok": 2, "fail": 0}}
        decayed = linkmem.decay(memory, 1000 + 2 * day + 10)
        self.assertEqual((decayed["3-7"]["ok"], decayed["3-7"]["fail"]), (0, 1))     # two days: a quarter
        self.assertEqual(decayed["3-7"]["at"], 1000 + 2 * day)                        # the clock keeps the rest
        self.assertEqual(decayed["8-9"], memory["8-9"])                               # tried just now
        self.assertEqual(decayed["1-2"]["at"], 1000 + 2 * day + 10)                   # no clock yet: starts now
        self.assertEqual(decayed["1-2"]["fail"], 0)
        self.assertEqual(memory["3-7"]["fail"], 6)                                     # the input is not changed

    def test_merge_stamps_the_links_this_bot_tried(self):
        memory = {"3-7": {"kind": 3, "need": 0, "ok": 2, "fail": 3, "at": 5}, "1-2": {"kind": 1, "need": 0, "ok": 1,
                                                                                      "fail": 0, "at": 5}}
        before = {"3-7": {"kind": 3, "need": 0, "ok": 2, "fail": 3}, "1-2": {"kind": 1, "need": 0, "ok": 1, "fail": 0}}
        after = {"3-7": {"kind": 3, "need": 0, "ok": 3, "fail": 3}, "1-2": {"kind": 1, "need": 0, "ok": 1, "fail": 0}}
        merged = linkmem.merge(memory, before, after, now=99)
        self.assertEqual(merged["3-7"]["at"], 99)
        self.assertEqual(merged["1-2"]["at"], 5)

    def test_lines_ignore_the_clock(self):
        self.assertEqual(linkmem.lines({"3-7": {"kind": 3, "need": 0, "ok": 2, "fail": 1, "at": 7}}),
                         ["bot_link 3 7 3 0 2 1"])


if __name__ == "__main__":
    unittest.main()
