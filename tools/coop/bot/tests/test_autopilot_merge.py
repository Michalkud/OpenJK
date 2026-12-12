import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import autopilot  # noqa: E402


class MergeTest(unittest.TestCase):
    def test_merge_waits_when_dirty_or_locked(self):
        dirty = autopilot.merge_blocked(" M foo.cpp\n", False)
        self.assertIn("uncommitted changes", dirty)
        self.assertIn("lock", autopilot.merge_blocked("", True))
        self.assertIsNone(autopilot.merge_blocked("", False))

    def test_try_lock_does_not_wait(self):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "merge.lock")
            # someone else (common.locked in a person's session) holds it: an own open file, as another process
            from common import locked
            with locked(path):
                with autopilot.try_lock(path) as got:
                    self.assertFalse(got)
            with autopilot.try_lock(path) as got:
                self.assertTrue(got)


if __name__ == "__main__":
    unittest.main()
