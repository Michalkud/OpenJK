"""Strict scoring (supervisor.cheat_word, strict sides), the playbook format (playbook.validate, hashes, saves) and the
segment writer's choices (segwriter.pick, kept_prefix, changed_ids). No game."""
import json
import os
import sys
import tempfile
import unittest

STATE = tempfile.mkdtemp(prefix="pbtest-")
os.environ["BOT_STATE_DIR"] = STATE
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402
import playbook as PB  # noqa: E402
import segwriter  # noqa: E402

# Point every state path at the scratch folder by hand: under pytest another test module may have imported common
# first, with the real bot-state (the environment variable above is then too late). Never write the real state.
PB.RESULTS_DIR, PB.SAVES_DIR, PB.REAL_SAVES_DIR = f"{STATE}/playbooks", f"{STATE}/saves", f"{STATE}/saves"
PB.PLAYBOOK_DIR = f"{STATE}/playbook-files"
segwriter.JOBS_DIR = f"{STATE}/segjobs"
segwriter.DAY, segwriter.BLOCKED = f"{STATE}/segjobs/day.json", f"{STATE}/segjobs/blocked.json"
segwriter.SETTINGS = f"{STATE}/settings.json"
segwriter.alert = lambda *a, **k: None

P = [100, 200, 0]


def seg(sid, steps=None, done=None):
    return {"id": sid, "text": sid, "steps": steps if steps is not None else [{"do": "goto", "at": P}],
            "done": done or {"type": "near", "at": P, "within": 96}}


def book(*segs):
    return {"map": "testmap", "segments": list(segs)}


class Strict(unittest.TestCase):
    def test_cheat_words(self):
        self.assertEqual(supervisor.cheat_word("setviewpos 1 2 3 0"), "setviewpos")
        self.assertEqual(supervisor.cheat_word("use door1"), "use")
        self.assertEqual(supervisor.cheat_word("coop_skiplevel"), "coop_skiplevel")
        self.assertEqual(supervisor.cheat_word("  GIVE all"), "give")
        for play in ("bot_tap use 200", "force_throw", "load pb_x_s1", "save pb_x_s1", "bot_goto 1 2 3", ""):
            self.assertIsNone(supervisor.cheat_word(play), play)

    def test_strict_side_refuses_cheats(self):
        side = supervisor.Side("host", tempfile.mkdtemp())
        side.strict = True
        side.send("setviewpos 1 2 3 0")
        side.send("bot_goto 1 2 3")
        self.assertEqual(side.pending, ["bot_goto 1 2 3"])
        self.assertEqual(side.refused, ["setviewpos 1 2 3 0"])
        self.assertEqual(side.cheats, [])

    def test_strict_side_refuses_a_second_command(self):
        side = supervisor.Side("host", tempfile.mkdtemp())
        side.strict = True
        for sneaky in ("bot_ride lift; setviewpos 1 2 3 0", "bot_fight 0\nsetviewpos 1 2 3", 'bot_look "1 2 3"'):
            side.send(sneaky)
        self.assertEqual(side.pending, [])
        self.assertEqual(len(side.refused), 3)

    def test_loose_side_counts_cheats(self):
        side = supervisor.Side("guest", tempfile.mkdtemp())
        side.send("use lift1")
        side.send("bot_stop")
        self.assertEqual(side.cheats, ["use lift1"])
        self.assertEqual(side.pending, ["use lift1", "bot_stop"])


class Format(unittest.TestCase):
    def test_good_playbook(self):
        pb = book(seg("s01_a", [{"do": "force", "power": "push", "look": P},
                                {"do": "attack", "look": P, "until": {"type": "ent", "num": 5, "gone": True}},
                                {"do": "console", "cmd": "bot_fight 0"}]),
                  seg("s02_b", done={"type": "map_changed"}))
        self.assertEqual(PB.validate(pb), [])

    def test_rejects_cheats_and_mistakes(self):
        bad = [
            book(seg("s01", [{"do": "jump", "at": P}])),
            book(seg("s01", [{"do": "console", "cmd": "give all"}])),
            book(seg("s01", [{"do": "console", "cmd": "bot_fight 0; setviewpos 1 2 3"}])),
            book(seg("s01", [{"do": "use", "at": P, "fallback": "door1"}])),
            book(seg("s01"), seg("s01")),
            book(seg("S01")),
            book({"id": "s01", "steps": []}),
            book(seg("s01", done={"type": "map_changed"}), seg("s02")),
            book(seg("s01", [{"do": "force", "power": "lightning"}])),
            book(seg("s01", done={"type": "all", "of": []})),
            book(seg("s01", [{"do": "console", "cmd": "bot_dump /Users/x/playbooks/testmap.json"}])),
            book(seg("s01", [{"do": "console", "cmd": "bot_enable 0"}])),
            book(seg("s01", [{"do": "console", "cmd": "bot_fight 0\nsetviewpos 1 2 3"}])),
            book(seg("s01", [{"do": "ride", "mover": "lift; setviewpos 1 2 3 0", "off": P}])),
            book(seg("s01", [{"do": "goto", "at": P, "radius": "64; god"}])),
        ]
        for pb in bad:
            self.assertTrue(PB.validate(pb), json.dumps(pb))

    def test_hash_depends_on_earlier_segments_only(self):
        a = book(seg("s01"), seg("s02"), seg("s03"))
        h2 = PB.segment_hash(a, "s02")
        later = book(seg("s01"), seg("s02"), seg("s03", [{"do": "wait", "seconds": 2}]))
        self.assertEqual(PB.segment_hash(later, "s02"), h2)
        earlier = book(seg("s01", [{"do": "wait", "seconds": 1}]), seg("s02"), seg("s03"))
        self.assertNotEqual(PB.segment_hash(earlier, "s02"), h2)

    def test_start_falls_back_to_a_usable_save(self):
        folder = tempfile.mkdtemp()
        pb = book(seg("s01"), seg("s02"), seg("s03"))
        os.makedirs(f"{folder}/testmap")
        base = PB.kept_base(folder, pb, "s01")
        open(base + ".sav", "w").write("x")
        json.dump({"hash": PB.segment_hash(pb, "s01"), "build": "b1"}, open(base + ".json", "w"))
        self.assertEqual(PB.start_index(pb, "s02", [folder], build="b2"), 0)     # another game build: not used
        self.assertEqual(PB.start_index(pb, "s02", [folder]), 1)
        self.assertEqual(PB.start_index(pb, "s03", [folder]), 1)       # no save after s02: from s02
        changed = book(seg("s01", [{"do": "wait", "seconds": 1}]), seg("s02"), seg("s03"))
        self.assertEqual(PB.start_index(changed, "s02", [folder]), 0)  # the save is out of date

    def test_results_restart_when_a_segment_changes(self):
        folder = tempfile.mkdtemp()
        pb = book(seg("s01"))
        PB.record_result("testmap", pb, pb["segments"][0], "passed", "", "r1", folder)
        e = PB.record_result("testmap", pb, pb["segments"][0], "passed", "", "r2", folder)
        self.assertEqual((e["passes"], e["streak"]), (2, 2))
        pb2 = book(seg("s01", [{"do": "wait", "seconds": 1}]))
        e = PB.record_result("testmap", pb2, pb2["segments"][0], "failed", "x", "r3", folder)
        self.assertEqual((e["passes"], e["fails"], e["streak"]), (0, 1, 0))
        self.assertEqual(PB.summary("testmap", pb2, folder), (0, 1, "s01"))


class FakeSide:
    def __init__(self, name):
        self.name, self.state, self.sent = name, None, []

    def send(self, command):
        self.sent.append(command)


class GameClock(unittest.TestCase):
    """--sim waits count the level time of the state files (the slower side), with jumps capped."""

    def setUp(self):
        self.sup = PB.PlaybookSupervisor.__new__(PB.PlaybookSupervisor)
        self.host, self.guest = FakeSide("host"), FakeSide("guest")
        self.sup.sides, self.sup.speed, self.sup.sim_sent = [self.host, self.guest], 8.0, 0

    def look(self, now, host, guest, camera=0):
        self.host.state = {"time": host, "inCamera": camera}
        self.guest.state = {"time": guest, "inCamera": camera}
        self.sup.count_game_time(now)

    def test_counts_the_slower_side(self):
        self.look(100.0, 0, 0)
        self.assertIsNone(self.sup.game_time())            # one look is no advance yet
        self.look(100.1, 800, 700)
        self.assertAlmostEqual(self.sup.game_time(), 0.7)

    def test_jumps_are_capped_and_going_back_counts_nothing(self):
        self.look(100.0, 0, 0)
        self.look(100.1, 60000, 800)                       # a load: the level time jumps far ahead
        self.assertAlmostEqual(self.sup.game_sums["host"], 1.0)     # 0.1 s real x 8 x 1.25
        self.look(100.2, 500, 1600)                        # a reload: back in time
        self.assertAlmostEqual(self.sup.game_sums["host"], 1.0)
        self.assertAlmostEqual(self.sup.game_sums["guest"], 1.6)

    def test_timescale_set_again_outside_cutscenes(self):
        self.look(100.0, 0, 0, camera=1)
        self.assertEqual(self.host.sent, [])               # a cutscene skip runs its own timescale
        self.look(101.5, 100, 100)
        self.assertEqual(self.host.sent, ["timescale 8"])
        self.look(101.9, 200, 200)
        self.assertEqual(self.host.sent, ["timescale 8"])  # at most once a second

    def test_real_time_phase_starts_the_count_afresh(self):
        self.look(100.0, 0, 0)
        self.look(100.1, 800, 800)
        self.sup.speed = 1.0                               # loading a save: real time
        self.look(105.0, 0, 0)
        self.sup.speed = 8.0
        self.look(105.1, 9000, 9000)                       # first look after it: a new start, not an advance
        self.look(105.2, 9800, 9800)
        self.assertAlmostEqual(self.sup.game_time(), 1.6)


class Writer(unittest.TestCase):
    def setUp(self):
        os.makedirs(PB.PLAYBOOK_DIR, exist_ok=True)
        self.path = PB.playbook_path("testmap")
        self.results = f"{PB.RESULTS_DIR}/testmap.json"
        os.makedirs(PB.RESULTS_DIR, exist_ok=True)

    def tearDown(self):
        for p in (self.path, self.results):
            if os.path.exists(p):
                os.remove(p)

    def test_pick(self):
        self.assertEqual(segwriter.pick("testmap"), (None, "extend"))
        pb = book(seg("s01"), seg("s02"))
        json.dump(pb, open(self.path, "w"))
        self.assertEqual(segwriter.pick("testmap"), ("s01", "prove"))
        PB.record_result("testmap", pb, pb["segments"][0], "passed", "", "r1")
        PB.record_result("testmap", pb, pb["segments"][1], "failed", "x", "r1")
        self.assertEqual(segwriter.pick("testmap"), ("s02", "repair"))
        PB.record_result("testmap", pb, pb["segments"][1], "passed", "", "r2")
        self.assertEqual(segwriter.pick("testmap"), ("s02", "extend"))
        done = book(seg("s01"), seg("s02", done={"type": "map_changed"}))
        json.dump(done, open(self.path, "w"))
        PB.record_result("testmap", done, done["segments"][0], "passed", "", "r3")
        PB.record_result("testmap", done, done["segments"][1], "passed", "", "r3")
        self.assertEqual(segwriter.pick("testmap"), (None, "done"))
        self.assertTrue(segwriter.map_done("testmap"))

    def test_kept_prefix_and_changes(self):
        old = book(seg("s01"), seg("s02"))
        fixed = book(seg("s01"), seg("s02", [{"do": "wait", "seconds": 1}]), seg("s03"))
        self.assertTrue(segwriter.kept_prefix(old, fixed, "s02"))
        self.assertEqual(segwriter.changed_ids(old, fixed, "s02"), ["s02", "s03"])
        broke = book(seg("s01", [{"do": "wait", "seconds": 1}]), seg("s02"))
        self.assertFalse(segwriter.kept_prefix(old, broke, "s02"))
        self.assertFalse(segwriter.kept_prefix(old, book(seg("s01")), "\0"))     # extend must keep every segment
        self.assertTrue(segwriter.kept_prefix(None, book(seg("s01")), "\0"))

    def test_job_count_restarts_after_a_live_job(self):
        jobs = segwriter.JOBS_DIR
        for i, (state, target) in enumerate([("proof failed", "s02"), ("unavailable", "s02"), ("live", "s01"),
                                             ("stuck", "s02"), ("dry run", "s02")]):
            os.makedirs(f"{jobs}/j{i}", exist_ok=True)
            json.dump({"map": "testmap", "target": target, "state": state}, open(f"{jobs}/j{i}/job.json", "w"))
        earlier = segwriter.jobs_for("testmap", "s02")
        self.assertEqual([j["state"] for j in earlier], ["stuck", "dry run"])
        self.assertEqual(len([j for j in earlier if j["state"] in segwriter.COUNTED]), 1)

    def test_replays_without_result_block_the_map(self):
        self.assertFalse(segwriter.note_replay("replaymap", False))
        self.assertFalse(segwriter.note_replay("replaymap", True))        # a result resets the count
        self.assertFalse(segwriter.note_replay("replaymap", False))
        self.assertFalse(segwriter.note_replay("replaymap", False))
        self.assertTrue(segwriter.note_replay("replaymap", False))
        self.assertIn("replaymap", segwriter.blocked())

    def test_budget(self):
        segwriter.add_spend(12.5, "j1")
        segwriter.add_spend(3.0, "j2")
        self.assertEqual(segwriter.spent_today(), 15.5)


if __name__ == "__main__":
    unittest.main()
