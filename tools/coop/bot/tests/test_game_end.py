"""The end of the game (yavin_final): the end credits and the menu are the campaign's end, not a disconnect, a hang or a
failed level (fix-gameend's log lines; run 20261209-121207-87649 ended "host hung" before it)."""
import os
import sys
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402


class Lines(unittest.TestCase):
    def test_the_host_and_guest_lines(self):
        seen = supervisor.game_end_seen
        self.assertEqual(seen("host", "COOP: the end credits run, the game is over"), "ended")
        self.assertEqual(seen("host", "COOP: link closed: game finished"), "ended")
        self.assertEqual(seen("guest", "COOP: link closed: peer left (game finished)"), "ended")

    def test_outcast_then_shutdown_without_a_guest(self):
        seen = supervisor.game_end_seen
        self.assertEqual(seen("host", "CIN_PlayCinematic( video/outcast.roq )"), "outcast")
        self.assertIsNone(seen("host", "==== ShutdownGame ===="))          # every map change and reload has it
        self.assertEqual(seen("host", "==== ShutdownGame ====", outcast_seen=True), "ended")
        self.assertIsNone(seen("guest", "==== ShutdownGame ====", outcast_seen=True))

    def test_other_link_closes_are_not_the_end(self):
        seen = supervisor.game_end_seen
        self.assertIsNone(seen("host", "COOP: link closed: host left the game"))
        self.assertIsNone(seen("guest", "COOP: link closed: peer left (quit)"))
        self.assertIsNone(seen("host", 'Cvar cg_endcredits = "0", the default'))


def make():
    s = supervisor.Supervisor.__new__(supervisor.Supervisor)
    s.host, s.guest = types.SimpleNamespace(name="host"), types.SimpleNamespace(name="guest")
    s.sides = [s.host, s.guest]
    s.stopping = False
    s.bugs = []
    s.bug = lambda kind, key, title, detail, evidence=None: s.bugs.append(kind)
    s.events = []
    s.event = lambda text, kind="info": s.events.append((kind, text))
    return s


class LogLines(unittest.TestCase):
    def test_game_finished_is_no_disconnect(self):
        s = make()
        s.check_log_line(s.host, "2026-12-09 12:24:25 COOP: the end credits run, the game is over")
        self.assertTrue(s.game_end_line)
        self.assertTrue(s.game_ended)       # playbook.py's game_end condition reads this one
        s.check_log_line(s.host, "2026-12-09 12:24:36 COOP: link closed: game finished")
        s.check_log_line(s.guest, "2026-12-09 12:24:36 COOP: link closed: peer left (game finished)")
        self.assertEqual(s.bugs, [])

    def test_the_guest_line_alone_ends_it(self):
        s = make()
        s.check_log_line(s.guest, "2026-12-09 12:24:36 COOP: link closed: peer left (game finished)")
        self.assertTrue(s.game_end_line)
        self.assertEqual(s.bugs, [])

    def test_a_link_close_mid_game_is_still_a_bug(self):
        s = make()
        s.check_log_line(s.guest, "2026-12-09 12:24:36 COOP: link closed: timed out")
        self.assertFalse(getattr(s, "game_end_line", None))
        self.assertIn("disconnect", s.bugs)

    def test_outcast_and_shutdown(self):
        s = make()
        s.check_log_line(s.host, "2026-12-09 12:24:30 CIN_PlayCinematic( video/outcast.roq )")
        self.assertFalse(getattr(s, "game_end_line", None))
        s.check_log_line(s.host, "2026-12-09 12:24:36 ==== ShutdownGame ====")
        self.assertTrue(s.game_end_line)

    def test_condition(self):
        s = make()
        s.host.state, s.guest.state = {}, {}
        self.assertFalse(s.condition({"type": "game_ended"}))
        s.game_ended = True         # someone else's flag (playbook.py's old "endgame" match) is not the end
        self.assertFalse(s.condition({"type": "game_ended"}))
        s.game_end_line = "host: COOP: the end credits run, the game is over"
        self.assertTrue(s.condition({"type": "game_ended"}))
        self.assertTrue(s.condition({"type": "game_end"}))


class JoinWait(unittest.TestCase):
    """Run 20261209-125553-43120: playbook.py set game_ended = True on "SV_SendGameState() for Kyle" ("endgame" in
    it), and players_in's wait_for gave up 0 s into the join (bug kejim_post-join-world). Only the supervisor's own
    end line stops a wait."""

    def test_a_map_start_line_is_not_the_end(self):
        s = make()
        s.check_log_line(s.host, "2026-12-09 12:55:56 SV_SendGameState() for Kyle")
        self.assertFalse(getattr(s, "game_end_line", None))

    def test_another_flag_does_not_cut_a_wait(self):
        s = make()
        s.game_ended = True
        ticks = []
        s.tick = lambda: ticks.append(1)
        self.assertTrue(s.wait_for(lambda: len(ticks) >= 3, 30))
        self.assertEqual(len(ticks), 3)


class Tick(unittest.TestCase):
    """After the end neither game writes a state file: the rules (90 s "hung"), world and stall checks are off."""

    def sup(self):
        s = make()
        for side in s.sides:
            side.poll = lambda: None
            side.new_log_lines = lambda: []
        s.note_trail = lambda side: None
        s.map = "yavin_final"
        s.last_live = 1e18
        s.started = supervisor.time.time()
        s.args = types.SimpleNamespace(max_minutes=60)
        s.planner = None
        s.checked = []
        for name in ("check_rules", "check_world", "sync_nav_memory", "sync_link_memory", "tasks_check",
                     "leave_hurt", "walker_guard", "chute_guard"):
            setattr(s, name, lambda *a, n=name: s.checked.append(n))
        return s

    def test_checks_run_in_the_game(self):
        s = self.sup()
        old = supervisor.TICK
        supervisor.TICK = 0
        try:
            s.tick()
        finally:
            supervisor.TICK = old
        self.assertIn("check_rules", s.checked)

    def test_no_checks_after_the_end(self):
        s = self.sup()
        s.game_end_line = "guest: COOP: link closed: peer left (game finished)"
        old = supervisor.TICK
        supervisor.TICK = 0
        try:
            s.tick()
            self.assertFalse(s.wait_for(lambda: False, 30))       # other waits end at once
        finally:
            supervisor.TICK = old
        self.assertEqual(s.checked, [])

    def test_no_shortcut_after_the_end(self):
        s = make()
        s.game_end_line = "host: COOP: link closed: game finished"
        s.host.shortcuts = 0
        s.teleport = lambda *a: self.fail("teleported after the end")
        s.shortcut(s.host, [0, 0, 0], "walk unreachable")
        self.assertEqual(s.host.shortcuts, 0)


class Walk(unittest.TestCase):
    """p24: the walk in step 33 never ended after GAME END (the guest's frozen state said inCamera 1)."""

    def test_left_map_after_the_end(self):
        s = make()
        s.map = "yavin_final"
        s.host.state = {"map": "yavin_final"}
        s.game_end_line = None
        self.assertFalse(s.left_map())
        s.game_end_line = "host: COOP: the end credits run, the game is over"
        self.assertTrue(s.left_map())

    def test_a_walk_ends_with_the_game(self):
        s = make()
        s.map = "yavin_final"
        s.game_end_line = None
        point = [-4688, 4736, -1544]
        for side, cam in ((s.host, 0), (s.guest, 1)):
            side.state = {"map": "yavin_final", "inCamera": cam, "health": 100, "origin": [-4692, 4385, -1544],
                          "goal": {"status": "moving", "point": point}}
            side.send = lambda line: None
            side.dead_since = 0
            side.in_cover = None
        s.wait = lambda seconds: None
        s.near = lambda side, p, r: False
        s.off_graph_why = lambda side, p: None
        ticks = []

        def tick():
            ticks.append(1)
            if len(ticks) == 3:
                s.game_end_line = "host: COOP: the end credits run, the game is over"
            if len(ticks) > 50:
                raise AssertionError("the walk goes on after the game end")
        s.tick = tick
        self.assertFalse(s.go([s.host, s.guest], point, 150, 90, allow_shortcut=False))
        self.assertEqual(len(ticks), 3)
        self.assertFalse([t for k, t in s.events if "level changed" in t])


class PlayMap(unittest.TestCase):
    """The last level ends with the game, not a map change: passed (or with shortcuts), and run() ends clean."""

    def sup(self, steps, end_at):
        s = make()
        s.map = "yavin_final"
        s.args = types.SimpleNamespace(roam=False, from_checkpoint=None)
        for side in s.sides:
            side.state = {"map": "yavin_final", "partnerInWorld": 1, "time": 9000}
            side.state_seen = supervisor.time.time()
            side.shortcuts, side.cheats, side.jumps = 0, [], 0
        s.wait_for = lambda cond, timeout: True
        s.wait = lambda seconds: None
        s.load_route = lambda: {"kind": "route", "steps": steps}
        s.tasks_load = lambda: None
        s.record_start = lambda: None
        s.task_step = lambda *a: None
        s.resumes = 0
        s.bugs_this_run = []
        s.ran = []

        def run_step(step):
            s.ran.append(step["text"])
            if step["text"] == end_at:
                s.game_end_line = "host: COOP: the end credits run, the game is over"
            return True
        s.run_step = run_step
        s.results = []
        s.save_map_result = lambda result, note="": s.results.append((result, note))
        return s

    def test_the_game_end_passes_the_level(self):
        steps = [{"do": "goto", "text": "arena"}, {"do": "wait", "text": "the end", "until": {"type": "game_ended"}}]
        s = self.sup(steps, "the end")
        self.assertIsNone(s.play_map())
        self.assertEqual(s.results[0][0], "passed")
        self.assertIn("the game is complete", s.results[0][1])
        self.assertTrue(s.game_complete)

    def test_the_steps_after_the_end_are_left(self):
        steps = [{"do": "wait", "text": "death cutscene"}, {"do": "kill_npc", "text": "fallback kill"},
                 {"do": "wait", "text": "the end", "until": {"type": "game_ended"}}]
        s = self.sup(steps, "death cutscene")
        s.host.cheats = ["setviewpos 1 2 3 0"]
        self.assertIsNone(s.play_map())
        self.assertEqual(s.ran, ["death cutscene"])
        self.assertEqual(s.results[0][0], "passed with shortcuts")

    def test_without_the_end_it_still_fails(self):
        steps = [{"do": "goto", "text": "arena"}]
        s = self.sup(steps, None)
        self.assertIsNone(s.play_map())
        self.assertEqual(s.results, [("failed", "the route ended without leaving the map")])
        self.assertFalse(getattr(s, "game_complete", False))


if __name__ == "__main__":
    unittest.main()
