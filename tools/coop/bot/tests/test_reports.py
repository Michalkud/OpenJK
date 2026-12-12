import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import kanban  # noqa: E402

RID = "20261210-131500-guest"


class Reports(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.was, kanban.REPORTS = kanban.REPORTS, self.tmp.name

    def tearDown(self):
        kanban.REPORTS = self.was
        self.tmp.cleanup()

    def report(self, rid=RID, doc=None, raw=None):
        folder = f"{self.tmp.name}/{rid}"
        os.makedirs(folder)
        with open(f"{folder}/report.json", "w") as f:
            f.write(raw if raw is not None else json.dumps(doc))
        return folder

    def test_a_report_is_one_card(self):
        folder = self.report(doc={"id": RID, "at": "2026-12-10 13:15:00", "kind": "mover", "text": "lift gone",
                                  "map": "artus_topside", "who": "Padawan", "role": "guest", "tracking": 1})
        for name, text in (("shot.jpg", "x"), ("log.txt", "COOP: a\n"), ("track.jsonl", '{"ev":"now"}\n')):
            with open(f"{folder}/{name}", "w") as f:
                f.write(text)
        card = kanban.report_cards()[f"report-{RID}"]
        self.assertEqual((card["kind"], card["who"], card["map"]), ("report-mover", "Padawan", "artus_topside"))
        self.assertEqual(kanban.plain(card), "lift gone")
        self.assertEqual(card["log"], ["COOP: a"])
        self.assertEqual(kanban.photo_path(card["photos"][0]["url"]), f"{folder}/shot.jpg")

    def test_nothing_written_still_says_the_kind(self):
        self.report(doc={"kind": "nonsense", "role": "host", "map": "valley"})
        card = kanban.report_cards()[f"report-{RID}"]
        self.assertEqual(kanban.plain(card), "Something went wrong")
        self.assertEqual((card["photos"], card["who"]), ([], "Kyle"))

    def test_half_a_report_is_no_card(self):
        os.makedirs(f"{self.tmp.name}/20261210-131501-guest")
        self.report(raw='{"id":')
        self.report("not-an-id", doc={"kind": "npc"})
        self.assertEqual(kanban.report_cards(), {})

    def test_a_picture_address_stays_in_the_reports(self):
        self.assertIsNone(kanban.photo_path("/kanban/report/../../secret.jpg"))


if __name__ == "__main__":
    unittest.main()
