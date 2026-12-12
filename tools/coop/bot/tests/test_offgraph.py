"""Walking off the waypoint graph (offgraph.py, Supervisor.walk_off_graph): artus_mine's spawn bowl and the slope
down to the mine have no usable waypoints; the supervisor plans over the brushes and hands out straight legs."""
import glob
import math
import os
import sys
import time
import types
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, HERE)
sys.path.append(os.path.join(HERE, "route-tools"))
import offgraph  # noqa: E402
import supervisor  # noqa: E402

ASSETS = glob.glob(os.path.join(os.environ.get("JEDI_COOP_ROOT", os.path.expanduser("~/jedi-coop")), "xhn11-run/base/assets*.pk3"))
SPAWN = (3904, -2888, 1181)
MINE_FLOOR = (300, -2900, 716)


class BodyInWay(unittest.TestCase):
    def test_partner_beside_the_line(self):
        self.assertTrue(offgraph.body_in_way((0, 0, 0), (200, 0, 0), (100, 20, 0)))
        self.assertFalse(offgraph.body_in_way((0, 0, 0), (200, 0, 0), (100, 60, 0)))
        self.assertFalse(offgraph.body_in_way((0, 0, 0), (200, 0, 0), (100, 0, 200)))     # another floor
        self.assertFalse(offgraph.body_in_way((0, 0, 0), (200, 0, 0), (-60, 0, 0)))       # behind the start
        self.assertFalse(offgraph.body_in_way((0, 0, 0), (200, 0, 0), (-20, 0, 0)))       # touching, behind: away

    def test_far_from_floor(self):
        nodes = [(1, [0, 0, 0]), (2, [1000, 0, 0])]
        self.assertTrue(offgraph.far_from_floor(nodes, {(1000, 0, 0)}, [100, 0, 0]))
        self.assertFalse(offgraph.far_from_floor(nodes, {(0, 0, 0)}, [100, 0, 0]))


@unittest.skipUnless(ASSETS, "needs the game's assets (xhn11-run/base)")
class ClearWalk(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import bsp
        cls.world = bsp.BSP("artus_mine")

    def test_agrees_with_the_logged_walks(self):
        # am/sup4.log: the host walked spawn -> (3472 -2928 1188) straight in 1.65 s
        self.assertTrue(offgraph.clear_walk(self.world, SPAWN, (3472, -2928, 1188)))
        # both went "nav" into a cave wall (am/sup2-4.log)
        self.assertFalse(offgraph.clear_walk(self.world, (3493, -2872, 1197), (2768, -2960, 1180)))
        self.assertFalse(offgraph.clear_walk(self.world, (3775, -2699, 1189), (3472, -2858, 1188)))

    def test_crest_needs_two_legs(self):
        # the top of the slope: flat, then 45 degrees down; the straight line cuts the crest
        top, bend, low = (1100, -3100, 1161.1), (1068, -3100, 1152.3), (960, -3100, 1042.8)
        self.assertFalse(offgraph.clear_walk(self.world, top, low))
        self.assertTrue(offgraph.clear_walk(self.world, top, bend))

    def test_stand_drops_the_box(self):
        # floor + 24 at the route writer's (3472 -2928) is inside the rock: the box comes to rest higher
        self.assertTrue(supervisor.box_in_solid(self.world, (3472, -2928, 1188)))
        z = offgraph.stand(self.world, 3472, -2928, 1240, 120)
        self.assertGreater(z, 1200)
        self.assertFalse(supervisor.box_in_solid(self.world, (3472, -2928, z + 0.5)))

    def test_off_graph_reasons(self):
        nodes = [(187, [872, -1184, 1136]), (239, [608, -720, 1008])]
        floored = {(608, -720, 1008)}
        self.assertIn("239", offgraph.off_graph(self.world, nodes, floored, SPAWN))
        # a waypoint with floor 430 units away and a straight walk there: on the graph (kejim_post's tower rooms
        # are 300-820 units from a waypoint and walk fine)
        self.assertIsNone(offgraph.off_graph(self.world, [(1, [3472, -2928, 1188])], {(3472, -2928, 1188)}, SPAWN))
        # the nearest waypoint in mid-air and the one with floor behind rock: off
        nodes = [(1, [3775, -2699, 1260]), (2, [3472, -2858, 1188])]
        why = offgraph.off_graph(self.world, nodes, {(3472, -2858, 1188)}, (3775, -2699, 1189))
        self.assertIn("no floor", why)


@unittest.skipUnless(ASSETS, "needs the game's assets (xhn11-run/base)")
class Plan(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import bsp
        cls.world = bsp.BSP("artus_mine")
        cls.grid = offgraph.Grid(cls.world)
        began = time.time()
        cls.path, cls.length = cls.grid.path(SPAWN, MINE_FLOOR)
        cls.took = time.time() - began

    def test_spawn_to_the_mine_floor(self):
        self.assertIsNotNone(self.path, self.length)
        self.assertLess(self.took, 4)
        self.assertLess(abs(self.path[-1][2] - 716), 40)
        legs = offgraph.cut_legs(self.world, self.path)
        here = self.path[0]
        for leg, raise_by in legs:
            self.assertLessEqual(math.dist(here, leg), offgraph.LEG_MAX + 1)
            self.assertEqual(raise_by, 0)           # artus_mine: no jump anywhere
            here = leg
        self.assertGreaterEqual(len(legs), 12)

    def test_stays_on_the_flat_floor(self):
        # run 1: a plan over the rock hump at x 3200-3400 (z 1275-1345) the game would not walk; the floor at
        # z ~1181 goes round it
        tops = [p for p in self.path if 3150 <= p[0] <= 3450]
        self.assertTrue(tops)
        self.assertLess(max(p[2] for p in tops), 1240, tops)

    def test_second_plan_is_cached(self):
        began = time.time()
        path, _ = self.grid.path((3904, -2830, 1181), MINE_FLOOR)
        self.assertIsNotNone(path)
        self.assertLess(time.time() - began, 1.5)

    def test_no_walk_is_bounded_and_remembered(self):
        # waypoint 239 (608 -720 1008): not a walk from the spawn
        began = time.time()
        path, why = self.grid.path(SPAWN, (608, -720, 1008), seconds=2)
        self.assertIsNone(path)
        self.assertLess(time.time() - began, 4)
        began = time.time()
        path, why = self.grid.path(SPAWN, (608, -720, 1008), seconds=2)
        self.assertIn("remembered", why)
        self.assertLess(time.time() - began, 0.5)


# artus_detention's movers by the tram (solid_movers of run 20261208-104130-20548's dump): the tram is func_static
# *146, the girders func_usable *26-*28
DETENTION_MOVERS = [(2, (0.0, 0.0, 0.0)), (17, (0.0, 0.0, -0.25)), (18, (-0.001, -0.001, 0.143)),
                    (26, (-472.0, 4352.999, 290.5)), (27, (-880.0, 4403.0, 273.5)), (28, (-1071.0, 4366.0, 481.5)),
                    (36, (0.0, 0.001, 0.0)), (140, (0.0, 0.0, 0.0)), (141, (-384.0, 4192.0, 984.0)),
                    (143, (0.0, 0.0, 0.25)), (146, (-1112.0, 4344.0, 648.0)), (147, (0.0, 0.0, 0.0)),
                    (148, (0.0, 0.0, 0.0))]
TRAM = (-1191, 4344, 672)
NODE_185 = (-512, 4232, 664)


@unittest.skipUnless(ASSETS, "needs the game's assets (xhn11-run/base)")
class Detention(unittest.TestCase):
    """artus_detention: out of the tram (over its seats), down the girder, along the wall ledge with its two 24-unit
    steps, up the ramp to waypoint 185. Bot_ClearWalk refuses the seats and the steps as they are."""

    @classmethod
    def setUpClass(cls):
        import bsp
        cls.world = bsp.BSP("artus_detention")

    def test_the_steps_are_jump_legs(self):
        low, high = (-800, 4558, 496.1), (-760, 4558, 520.1)
        self.assertFalse(offgraph.clear_walk(self.world, low, high, DETENTION_MOVERS))
        self.assertTrue(offgraph.jump_walk(self.world, low, high, DETENTION_MOVERS))
        # onto a seat from the tram's north aisle
        self.assertTrue(offgraph.jump_walk(self.world, (-1191, 4400, 672.1), (-1150, 4400, 718.1), DETENTION_MOVERS))

    def test_the_tram_is_a_mover(self):
        # without the tram's own brushes the start is no slot between seats
        self.assertTrue(supervisor.box_in_solid(self.world, (-1150, 4344, 690), DETENTION_MOVERS))
        self.assertFalse(supervisor.box_in_solid(self.world, (-1150, 4344, 690)))

    def test_the_tram_is_a_start_off_the_graph(self):
        nodes = [(185, list(NODE_185)), (1, [-832, 3752, 680])]
        floored = {tuple(n[1]) for n in nodes}
        self.assertIsNotNone(offgraph.start_off(self.world, nodes, floored, TRAM, DETENTION_MOVERS))
        self.assertIsNone(offgraph.start_off(self.world, nodes, floored, (-512, 4232, 664), DETENTION_MOVERS))
        # the 900 rule alone does not see it: waypoint 185 is 690 units away
        self.assertIsNone(offgraph.off_graph(self.world, nodes, floored, TRAM))

    def test_start_rule_is_off_by_default(self):
        side = types.SimpleNamespace(name="host", state={"origin": list(TRAM), "health": 100})
        sup = supervisor.Supervisor.__new__(supervisor.Supervisor)
        sup.map, sup.event = "artus_detention", lambda *a, **k: None
        sup.world = lambda: self.world
        nodes = [(185, list(NODE_185)), (1, [-832, 3752, 680])]
        sup.offgraph_nodes = {"artus_detention": (nodes, {tuple(n[1]) for n in nodes})}
        sup.offgraph_movers = {"artus_detention": DETENTION_MOVERS}
        with mock.patch.object(supervisor, "OFFGRAPH_START", False):
            self.assertIsNone(sup.off_graph_why(side, list(NODE_185)))

    @mock.patch.object(supervisor, "OFFGRAPH_START", True)
    def test_start_rule_only_before_the_first_walk(self):
        side = types.SimpleNamespace(name="host", state={"origin": list(TRAM), "health": 100})
        sup = supervisor.Supervisor.__new__(supervisor.Supervisor)
        sup.map, sup.event = "artus_detention", lambda *a, **k: None
        sup.world = lambda: self.world
        nodes = [(185, list(NODE_185)), (1, [-832, 3752, 680])]
        sup.offgraph_nodes = {"artus_detention": (nodes, {tuple(n[1]) for n in nodes})}
        sup.offgraph_movers = {"artus_detention": DETENTION_MOVERS}
        self.assertIn("the start", sup.off_graph_why(side, list(NODE_185)))
        sup.offgraph_walked = {"artus_detention": {"host"}}
        self.assertIsNone(sup.off_graph_why(side, list(NODE_185)))

    @unittest.skip("with the game's 16-wide box (and offgraph's 1 to spare) the tram slot start has no straight way "
                   "up onto the seats; the start walk (OFFGRAPH_START) is off by default")
    def test_tram_to_waypoint_185(self):
        grid = offgraph.Grid(self.world, movers=DETENTION_MOVERS)
        began = time.time()
        path, length = grid.path(TRAM, NODE_185)
        self.assertIsNotNone(path, length)
        self.assertLess(time.time() - began, 4)
        legs = offgraph.cut_legs(self.world, path, DETENTION_MOVERS)
        self.assertTrue(any(h for _, h in legs))
        self.assertLess(math.dist(legs[-1][0], NODE_185), 40)
        self.assertTrue(min(p[2] for p in path) < 500)     # down on the wall ledge (472), not over the gap


class FakeSide:
    def __init__(self, name, origin):
        self.name, self.pending, self.sent = name, [], []
        self.state = {"origin": list(origin), "health": 100, "inCamera": False, "map": "artus_mine",
                      "goal": {"point": None, "status": "none", "how": ""}}

    def send(self, command):
        self.pending.append(command)
        self.sent.append(command)

    def origin(self):
        return self.state["origin"]


@unittest.skipUnless(ASSETS, "needs the game's assets (xhn11-run/base)")
class WalkOffGraph(unittest.TestCase):
    """Supervisor.walk_off_graph against a pretend game: a bot sent to a point walks there straight when the
    emulated Bot_ClearWalk (partner included) passes, else reports "nav" and stays."""

    def make(self):
        import bsp
        world = bsp.BSP("artus_mine")
        host, guest = FakeSide("host", SPAWN), FakeSide("guest", (3904, -2824, 1181))
        said, legs = [], []
        sup = supervisor.Supervisor.__new__(supervisor.Supervisor)
        sup.map, sup.sides, sup.host, sup.guest = "artus_mine", [host, guest], host, guest
        sup.event = lambda text, kind="info": said.append(text)
        sup.world = lambda: world
        sup.dump_ents = lambda side, name: []
        sup.left_map = lambda: False

        def tick():
            for side in (host, guest):
                other = guest if side is host else host
                for command in side.pending:
                    self.assertFalse(command.startswith("setviewpos"), command)
                    if command.startswith("bot_goto"):
                        goal = [float(c) for c in command.split()[1:4]]
                        here = tuple(side.state["origin"])
                        straight = offgraph.clear_walk(world, here, tuple(goal), partner=tuple(other.origin()))
                        legs.append((side.name, here, goal, straight))
                        side.state["goal"] = {"point": goal, "status": "moving", "how": "direct" if straight else "nav"}
                    elif command == "bot_stop":
                        side.state["goal"]["status"] = "none"
                side.pending = []
                goal = side.state["goal"]
                if goal["status"] == "moving" and goal["how"] == "direct":
                    here, to = side.state["origin"], goal["point"]
                    d = math.dist(here, to)
                    step = min(1.0, 60 / d) if d else 1.0
                    side.state["origin"] = [here[i] + (to[i] - here[i]) * step for i in range(3)]
                    if step >= 1.0:
                        goal["status"] = "arrived"
        sup.tick = tick
        return sup, said, legs

    def test_both_walk_from_the_spawn_to_the_mine_floor(self):
        sup, said, legs = self.make()
        ok = sup.walk_off_graph(sup.sides, list(MINE_FLOOR), 45, "test")
        self.assertTrue(ok, "\n".join(said[-12:]))
        self.assertTrue(any("walking off the waypoint graph:" in s and " legs" in s for s in said))
        for name, here, goal, straight in legs:
            self.assertLessEqual(math.dist(here, goal), offgraph.LEG_MAX + 1)
        self.assertTrue(any("walking off the waypoint graph: 1" in s or "walking off the waypoint graph: 2" in s
                            for s in said))
        self.assertTrue(all(straight for _, _, _, straight in legs), [l for l in legs if not l[3]])
        for side in sup.sides:
            self.assertLess(math.dist(side.origin()[:2], MINE_FLOOR[:2]), 45 + 24)
            self.assertLess(abs(side.origin()[2] - 716), 40)
            self.assertFalse(any(c.startswith("setviewpos") for c in side.sent))

    def test_a_leg_the_game_will_not_walk_gets_shorter(self):
        sup, said, legs = self.make()
        real = sup.tick
        refused = []

        def tick():
            # the game says "nav" to the first leg the host is given (a patch the brushes do not show)
            real()
            goal = sup.host.state["goal"]
            if not refused and goal["point"] and goal["how"] == "direct":
                refused.append(goal["point"])
                goal["how"], goal["status"] = "nav", "moving"
                sup.host.state["origin"] = list(SPAWN)
        sup.tick = tick
        self.assertTrue(sup.walk_off_graph([sup.host], list(MINE_FLOOR), 45, "test"))
        self.assertTrue(any("does not walk it straight" in s and "a new walk around it" in s for s in said), said)
        self.assertTrue(sup.offgraph_grids["artus_mine"].avoid_cells)      # that stretch costs more from now on


class Unchanged(unittest.TestCase):
    def test_no_reason_without_waypoints_or_world(self):
        side = types.SimpleNamespace(name="host", state={"origin": [0, 0, 0], "health": 100})
        sup = supervisor.Supervisor.__new__(supervisor.Supervisor)
        sup.map = "m"
        sup.world = lambda: None
        self.assertIsNone(sup.off_graph_why(side, [100, 0, 0]))
        sup.world = lambda: object()
        sup.offgraph_nodes = {"m": ([], set())}
        self.assertIsNone(sup.off_graph_why(side, [100, 0, 0]))

    def test_a_door_goes_first(self):
        side = types.SimpleNamespace(name="host", state={"origin": [0, 0, 0], "health": 100, "blockDoor": {"num": 5}})
        sup = supervisor.Supervisor.__new__(supervisor.Supervisor)
        sup.map = "m"
        sup.world = lambda: object()
        self.assertIsNone(sup.off_graph_why(side, [100, 0, 0]))


if __name__ == "__main__":
    unittest.main()
