"""The supervisor's walk map support: a route's leg steps (walk, jump, drop, gap, crouch), the walk map's way before a
shortcut, and dead waypoint links sent as bot_badlink. Fake bots: a bot_goto moves the bot there at once, unless
the fake says the game would not walk it (a drop off a ledge)."""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402
import walkmap  # noqa: E402


class FakeSide:
    def __init__(self, name, at, walks_off_ledges=True):
        self.name, self.at, self.sent = name, list(at), []
        self.walks_off_ledges = walks_off_ledges
        self.jumps = self.shortcuts = 0
        self.state = {"goal": {"status": "moving"}}

    def origin(self):
        return list(self.at)

    def send(self, line):
        self.sent.append(line)
        parts = line.split()
        if parts[0] == "bot_goto":
            x, y, z = (float(v) for v in parts[1:4])
            if z < self.at[2] - 48 and not self.walks_off_ledges:
                self.state = {"goal": {"status": "stuck"}}
                return
            self.at = [x, y, z if z <= self.at[2] + 18 else self.at[2]]     # a raised goal: the jump does the rest
        elif line.startswith("bot_tap jump"):
            goal = [ln for ln in self.sent if ln.startswith("bot_goto")][-1].split()
            self.at = [float(goal[1]), float(goal[2]), float(goal[3]) - 24]


def make(doc=None, nodes=(), ents=()):
    s = object.__new__(supervisor.Supervisor)
    s.map = "kejim_base"
    s.trail = {}
    s.events = []
    s.event = lambda text, kind="info": s.events.append((kind, text))
    s.wait = lambda seconds: None
    s.left_map = lambda: False
    s.world = lambda: None
    s.teleport = lambda side, at, yaw=0: setattr(side, "at", list(at))
    s.near = lambda side, p, r: abs(side.at[0] - p[0]) <= r + 24 and abs(side.at[1] - p[1]) <= r + 24 and \
        abs(side.at[2] - p[2]) < 110

    def go(sides, point, radius, timeout, allow_shortcut=True):
        for side in sides:
            side.at = list(point)
        return True
    s.go = go
    s.walk_maps = {"kejim_base": (doc, walkmap.Paths(list(nodes), doc, list(ents)) if doc else None)}
    return s


class Legs(unittest.TestCase):
    def test_walk_leg(self):
        s, side = make(), FakeSide("host", [0, 0, 24])
        self.assertTrue(s.leg([side], {"from": [0, 0, 24], "to": [200, 0, 24], "how": "walk"}))
        self.assertEqual(side.at[:2], [200, 0])
        self.assertIn("bot_goto 200 0 24 24", side.sent)

    def test_a_bot_away_from_the_start_walks_there_first(self):
        s, side = make(), FakeSide("host", [-500, 0, 24])
        walked = []
        s.go = lambda sides, p, r, t, allow_shortcut=True: (walked.append((list(p), allow_shortcut)),
                                                             setattr(sides[0], "at", list(p)))
        s.leg([side], {"from": [0, 0, 24], "to": [200, 0, 24], "how": "walk"})
        self.assertEqual(walked, [([0, 0, 24], False)])

    def test_jump_leg_raises_the_goal_and_taps_jump(self):
        s, side = make(), FakeSide("host", [0, 0, 24])
        self.assertTrue(s.leg([side], {"from": [0, 0, 24], "to": [32, 0, 64], "how": "jump", "timeout": 5}))
        self.assertIn("bot_goto 32 0 88 24", side.sent)
        self.assertIn("bot_tap jump 250", side.sent)
        self.assertEqual(side.jumps, 0)         # walked, not teleported

    def test_jump_leg_takes_the_walk_maps_raise(self):
        s, side = make(), FakeSide("host", [704, -1232, 9])
        s.leg([side], {"from": [704, -1232, 9], "to": [736, -1264, 51], "how": "jump", "raise": 80, "timeout": 5})
        self.assertIn("bot_goto 736 -1264 131 24", side.sent)

    def test_drop_the_game_will_not_walk_is_a_planned_drop(self):
        s, side = make(), FakeSide("host", [896, -1544, -7], walks_off_ledges=False)
        self.assertTrue(s.leg([side], {"from": [896, -1544, -7], "to": [880, -1536, -167], "how": "drop",
                                       "timeout": 8}))
        self.assertEqual(side.jumps, 1)
        self.assertTrue(any("PLANNED JUMP host" in t for _, t in s.events))
        self.assertEqual(side.shortcuts, 0)

    def test_a_drop_walked_is_no_jump(self):
        s, side = make(), FakeSide("host", [896, -1544, -7])
        self.assertTrue(s.leg([side], {"from": [896, -1544, -7], "to": [880, -1536, -167], "how": "drop"}))
        self.assertEqual(side.jumps, 0)

    def test_a_leg_the_game_plans_on_its_waypoints_is_given_up_at_once(self):
        s, side = make(), FakeSide("host", [960, -1616, 9])
        side.send = lambda line: (side.sent.append(line),
                                  setattr(side, "state", {"goal": {"how": "nav", "status": "moving"}}))
        refused = []
        s.refuse_leg = lambda frm, to, how: refused.append((frm, to, how))
        import time
        began = time.time()
        step = {"from": [960, -1616, 9], "to": [960, -1552, 9], "how": "walk", "task": "t8", "timeout": 20}
        self.assertFalse(s.leg([side], step))
        self.assertLess(time.time() - began, 5)
        self.assertEqual(refused, [([960, -1616, 9], [960, -1552, 9], "walk")])
        side.sent.clear()
        self.assertFalse(s.leg([side], dict(step, **{"from": [960, -1552, 9], "to": [944, -1536, -7]})))
        self.assertEqual(side.sent, [])         # the rest of that task's walk is skipped

    def test_crouch_leg_holds_crouch(self):
        s, side = make(), FakeSide("host", [-720, -1280, -156])
        s.refuse_leg = lambda *a: self.fail("a crouch leg is never refused")
        self.assertTrue(s.leg([side], {"from": [-720, -1280, -156], "to": [-912, -1280, -156], "how": "crouch"}))
        self.assertLess(side.sent.index("bot_tap crouch 1000"), side.sent.index("bot_goto -912 -1280 -156 24"))
        self.assertEqual(side.jumps, 0)

    def test_a_crouch_leg_the_game_plans_on_its_waypoints_is_a_planned_move(self):
        s, side = make(), FakeSide("host", [-720, -1280, -156])
        side.send = lambda line: (side.sent.append(line),
                                  setattr(side, "state", {"goal": {"how": "nav", "status": "moving"}}))
        s.refuse_leg = lambda *a: self.fail("a crouch leg is never refused")
        self.assertTrue(s.leg([side], {"from": [-720, -1280, -156], "to": [-912, -1280, -156], "how": "crouch",
                                       "timeout": 8}))
        self.assertEqual(side.jumps, 1)
        self.assertEqual(side.at, [-912, -1280, -156])
        self.assertGreater(side.sent.count("bot_tap crouch 1000"), 1)        # sent again while it goes

    def test_gap_is_a_planned_jump(self):
        s, side = make(), FakeSide("host", [0, 0, 24])
        s.leg([side], {"from": [0, 0, 24], "to": [120, 0, 24], "how": "gap"})
        self.assertEqual(side.jumps, 1)
        self.assertEqual(side.at, [120, 0, 24])


class StraightSide(FakeSide):
    """A game with bot_straight: it answers each one at once with the verdict given (reached: it is at the landing)."""

    def __init__(self, name, at, verdict="reached"):
        super().__init__(name, at)
        self.verdict = verdict

    def send(self, line):
        self.sent.append(line)
        parts = line.split()
        if parts[0] == "bot_straight":
            self.state = {"goal": {"how": "straight", "status": "moving"}}
            if self.verdict == "reached":
                self.at = [float(v) for v in parts[1:4]]
                self.straight = f"straight reached {' '.join(parts[1:4])} after 900 ms ({parts[4]}, at ...)"
            elif self.verdict:
                self.straight = f"straight failed ({self.verdict}, {parts[4]}, at 1 2 3)"


class Straight(unittest.TestCase):
    """leg() by the game's bot_straight: every mode, a gap's run-up, a teleport only after "straight failed"."""

    def test_every_mode_goes_by_bot_straight(self):
        for how in ("walk", "crouch", "drop", "jump"):
            s, side = make(), StraightSide("host", [0, 0, 24])
            s.refuse_leg = lambda *a: self.fail("reached: nothing refused")
            self.assertTrue(s.leg([side], {"from": [0, 0, 24], "to": [200, 0, -100], "how": how, "raise": 40}))
            self.assertEqual(side.sent, [f"bot_straight 200 0 -100 {how}"])
            self.assertEqual(side.jumps, 0)

    def test_a_gap_carries_its_runup(self):
        s, side = make(), StraightSide("host", [-384, -1040, -63])
        self.assertTrue(s.leg([side], {"from": [-384, -1040, -63], "to": [-384, -1056 - 136, -63], "how": "gap",
                                       "runup": [-384, -1024, -63]}))
        self.assertEqual(side.sent, ["bot_straight -384 -1192 -63 gap -384 -1024 -63"])

    def test_failed_is_teleported_and_kept_as_refused(self):
        s, side = make(), StraightSide("host", [896, -1544, -7], verdict="more than 48 below the landing")
        refused = []
        s.refuse_leg = lambda frm, to, how: refused.append((frm, to, how))
        self.assertTrue(s.leg([side], {"from": [896, -1544, -7], "to": [880, -1536, -167], "how": "drop"}))
        self.assertEqual(side.jumps, 1)
        self.assertEqual(side.at, [880, -1536, -167])
        self.assertTrue(any("PLANNED JUMP host" in t and "48 below" in t for _, t in s.events))
        self.assertEqual(refused, [([896, -1544, -7], [880, -1536, -167], "drop")])

    def test_blocked_by_the_partner_is_not_refused(self):
        s, side = make(), StraightSide("host", [0, 0, 24], verdict="the partner stayed in the way for 3 s")
        s.refuse_leg = lambda *a: self.fail("the partner in the way says nothing of the leg")
        self.assertTrue(s.leg([side], {"from": [0, 0, 24], "to": [200, 0, 24], "how": "walk"}))
        self.assertEqual(side.jumps, 1)

    def test_no_verdict_is_no_teleport(self):
        s, side = make(), StraightSide("host", [0, 0, 24], verdict=None)
        s.refuse_leg = lambda *a: self.fail("no failure reported")
        self.assertFalse(s.leg([side], {"from": [0, 0, 24], "to": [200, 0, 24], "how": "walk", "timeout": 1}))
        self.assertEqual(side.jumps, 0)
        self.assertEqual(side.at, [0, 0, 24])
        self.assertIn("bot_stop", side.sent)

    def test_kept_off_the_landing_by_the_partner_near_it_got_there(self):
        s, side = make(), StraightSide("guest", [0, 0, 24], verdict="the partner stayed in the way for 3 s")
        side.send = lambda line, f=side.send: (f(line), setattr(side, "at", [150, 20, 24]))
        self.assertTrue(s.leg([side], {"from": [0, 0, 24], "to": [200, 0, 24], "how": "walk"}))
        self.assertEqual(side.jumps, 0)

    def test_a_links_legs_are_walked_one_bot_after_the_other(self):
        s = make()
        host, guest = StraightSide("host", [0, 0, 24]), StraightSide("guest", [0, 0, 24])
        order = []
        for side in (host, guest):
            side.send = lambda line, f=side.send, n=side.name: (order.append((n, line)), f(line))
        first = {"do": "leg", "from": [0, 0, 24], "to": [200, 0, 24], "how": "walk", "task": "t9"}
        second = {"do": "leg", "from": [200, 0, 24], "to": [232, 0, 64], "how": "jump", "task": "t9"}
        other = {"do": "leg", "from": [232, 0, 64], "to": [300, 0, 64], "how": "walk", "task": "t10"}
        s.route, s.step_index = {"steps": [first, second, other]}, 0
        self.assertTrue(s.leg([host, guest], first))
        self.assertEqual(order, [("guest", "bot_straight 0 72 24 walk 4"),        # waits to the side of the start
                                 ("host", "bot_straight 200 0 24 walk"), ("host", "bot_straight 232 0 64 jump"),
                                 ("host", "bot_straight 304 0 64 walk 4"),        # steps on, the next leg's way
                                 ("guest", "bot_straight 200 0 24 walk"), ("guest", "bot_straight 232 0 64 jump")])
        self.assertEqual(s.steps_done_early, {1})       # the next task's leg is not taken along
        self.assertEqual(host.jumps + guest.jumps, 0)

    def test_the_game_partner_check_line(self):
        a, b = [0, 0, 24], [200, 0, 24]
        self.assertTrue(supervisor.in_straight_line([100, 40, 24], a, b))
        self.assertFalse(supervisor.in_straight_line([0, 48, 24], a, b))         # 48 aside of the start
        self.assertTrue(supervisor.in_straight_line([230, 0, 24], a, b))         # 30 past the landing
        self.assertFalse(supervisor.in_straight_line([248, 0, 24], a, b))        # 48 on from it
        self.assertFalse(supervisor.in_straight_line([-40, 0, 24], a, b))        # behind the start
        self.assertFalse(supervisor.in_straight_line([100, 0, -160], a, b))      # on the floor below

    def test_a_drop_line_holds_the_whole_way_down(self):
        self.assertTrue(supervisor.in_straight_line([800, -1059, -171], [784, -1056, -7], [784, -1080, -171]))

    def test_the_wait_spot_is_out_of_every_legs_line(self):
        legs = [{"from": [0, 0, 24], "to": [200, 0, 24]}, {"from": [200, 0, 24], "to": [0, 64, 24]}]
        spot = supervisor.off_line_spot([0, 0, 24], legs, [(0, 1), (0, -1)])
        self.assertEqual(spot, [0, -72, 24])        # left of the start is on the way back
        self.assertFalse(any(supervisor.in_straight_line(spot, l["from"], l["to"]) for l in legs))

    def test_a_wait_spot_a_turret_sees_is_passed_over(self):
        legs = [{"from": [0, 0, 24], "to": [200, 0, 24]}]
        spot = supervisor.off_line_spot([0, 0, 24], legs, [(0, 1), (0, -1)], keep=lambda q: q[1] > 0)
        self.assertEqual(spot, [0, 72, 24])
        self.assertIsNone(supervisor.off_line_spot([0, 0, 24], legs, [(0, 1)], keep=lambda q: False))

    def test_a_partner_on_the_landing_steps_off_first(self):
        s = make()
        host, guest = StraightSide("host", [0, 0, 24]), StraightSide("guest", [200, 0, 24])
        s.sides = [host, guest]
        self.assertTrue(s.leg([host], {"from": [0, 0, 24], "to": [200, 0, 24], "how": "walk"}))
        self.assertEqual(guest.sent, ["bot_straight 272 0 24 walk 4"])
        self.assertEqual(host.sent, ["bot_straight 200 0 24 walk"])

    def test_a_follower_far_off_walks_in_on_its_turn(self):
        s = make()
        host, guest = StraightSide("host", [0, 0, 24]), StraightSide("guest", [-100, 390, 24])
        self.assertTrue(s.leg([host, guest], {"from": [0, 0, 24], "to": [200, 0, 24], "how": "walk"}))
        self.assertEqual(guest.sent, ["bot_straight 200 0 24 walk"])        # no wait move first (go() brings it)

    def test_a_partner_off_the_line_is_left_alone(self):
        s = make()
        host, guest = StraightSide("host", [0, 0, 24]), StraightSide("guest", [100, 300, 24])
        s.sides = [host, guest]
        self.assertTrue(s.leg([host], {"from": [0, 0, 24], "to": [200, 0, 24], "how": "walk"}))
        self.assertEqual(guest.sent, [])

    def test_the_games_events_are_read_from_its_console(self):
        s, side = make(), FakeSide("host", [0, 0, 24])
        s.bug = lambda *a: None
        s.check_log_line(side, "BOT: straight walk to 200 0 24 from 0 0 24 within 5.0 s")
        self.assertTrue(side.straight_ok)
        s.check_log_line(side, "BOT: straight failed (stalled, walk, at 40 0 24)")
        self.assertEqual(side.straight, "straight failed (stalled, walk, at 40 0 24)")


NODES = [{"node": 0, "origin": [0, 0, 24], "edges": [1]}, {"node": 1, "origin": [100, 0, 24], "edges": [0]},
         {"node": 2, "origin": [400, 0, 24], "edges": [3]}, {"node": 3, "origin": [500, 0, 24], "edges": [2]}]
DOC = {"dump": "x", "dead": [[0, 1, "a wall"]],
       "links": [{"a": 1, "b": 2, "cost": 300, "cut_by": [], "both": False,
                  "legs": [[100, 0, 24, "walk"], [250, 0, 24, "walk"], [260, 0, -100, "drop"],
                           [400, 0, -100, "walk"]]}]}


class Detour(unittest.TestCase):
    def test_no_walk_map_nothing_happens(self):
        s, side = make(), FakeSide("host", [100, 0, 24])
        self.assertFalse(s.walk_map_detour(side, [500, 0, 24], 64))
        self.assertEqual(side.sent, [])
        self.assertEqual(s.dead_link_lines("kejim_base", {}), [])

    def test_walks_the_links_legs(self):
        s, side = make(DOC, NODES), FakeSide("host", [100, 0, 24])
        self.assertTrue(s.walk_map_detour(side, [500, 0, 24], 64))
        self.assertIn("bot_goto 250 0 24 24", side.sent)
        self.assertEqual(side.at, [500, 0, 24])
        self.assertFalse(s.walk_map_detour(side, [500, 0, 24], 64))      # once per side and point

    def test_the_links_legs_by_bot_straight_and_off_the_landing_after(self):
        s = make(DOC, NODES)
        host, guest = StraightSide("host", [100, 0, 24]), StraightSide("guest", [-300, 0, 24])
        s.sides = [host, guest]
        self.assertTrue(s.walk_map_detour(host, [500, 0, 24], 64))
        straights = [line for line in host.sent if line.startswith("bot_straight")]
        self.assertEqual(straights[:4], ["bot_straight 250 0 24 walk", "bot_straight 260 0 -100 drop",
                                         "bot_straight 400 0 -100 walk", "bot_straight 472 0 -100 walk 4"])
        self.assertEqual(guest.sent, [])        # not in any leg's line

    def test_the_waypoints_own_way_is_left_to_the_game(self):
        s, side = make(DOC, NODES), FakeSide("host", [400, 0, 24])
        self.assertFalse(s.walk_map_detour(side, [500, 0, 24], 64))

    def test_dead_links_both_ways(self):
        s = make(DOC, NODES)
        self.assertEqual(s.dead_link_lines("kejim_base", {}), ["bot_badlink 0 1 10", "bot_badlink 1 0 10"])
        self.assertEqual(s.dead_link_lines("kejim_base", {"0-1": 10}), ["bot_badlink 1 0 10"])


if __name__ == "__main__":
    unittest.main()
