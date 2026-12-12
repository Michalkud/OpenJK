"""taskgen.py: following the wiring back from a goal to what a player does, the objectives in the scripts, the code
wheel presses, the order the waypoints give, the walkthrough steps, and the draft route."""
import math
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import ibi  # noqa: E402
import taskgen  # noqa: E402

taskgen.succeeded_later = lambda next_map, name: None     # the unit tests never read the game's pk3
taskgen.make_walker = lambda w, live: None                 # nor the real map's brushes (Reach gives a fake)
taskgen.load_walkmap = lambda map_name: None               # nor bot-state's walk maps (WalkMap gives one)


def script(acts=(), runs=(), camera=False):
    """An ibi.summary-shaped script: acts are [who, command, name, value, conditions]."""
    acts = [list(a) for a in acts]
    return {"uses": [a[2] for a in acts if a[1] == "use"], "kills": [], "removes": [], "sets": [],
            "runs": list(runs), "affects": [], "signals": [], "waitsignals": [], "camera": camera, "other": 0,
            "acts": acts, "attaches": [], "reads": [c for a in acts for c in a[4]], "declares": []}


ENTITIES = [
    {"classname": "worldspawn"},
    {"classname": "info_player_start", "origin": "0 0 24"},                                           # 1
    {"classname": "NPC_Imperial", "message": "key1", "origin": "100 0 24", "targetname": "officer"},   # 2
    {"classname": "misc_security_panel", "target": "keydoor1", "message": "key1", "origin": "200 40 40"},  # 3
    {"classname": "func_door", "targetname": "keydoor1", "spawnflags": "16", "model": "*1"},           # 4
    {"classname": "trigger_once", "target": "run_end", "model": "*2"},                                 # 5
    {"classname": "target_scriptrunner", "targetname": "run_end", "usescript": "lvl/end", "origin": "0 0 0"},  # 6
    {"classname": "target_level_change", "targetname": "endlevel", "mapname": "kejim_base"},           # 7
    {"classname": "trigger_multiple", "spawnflags": "4", "usescript": "lvl/wheel_inc", "model": "*3"},  # 8 a wheel
    {"classname": "func_usable", "spawnflags": "64", "usescript": "lvl/combo", "model": "*4"},         # 9 enter
    {"classname": "NPC_Stormtrooper", "NPC_target": "guards", "origin": "50 50 24"},                   # 10
    {"classname": "NPC_Stormtrooper", "NPC_target": "guards", "origin": "60 50 24"},                   # 11
    {"classname": "target_counter", "targetname": "guards", "count": "2", "target": "run_obj2"},       # 12
    {"classname": "target_scriptrunner", "targetname": "run_obj2", "usescript": "lvl/obj2"},           # 13
]
SCRIPTS = {
    "lvl/end": script([[None, "set", "SET_OBJECTIVE_SUCCEEDED", "KEJIM_POST_OBJ1", []],
                       [None, "use", "endlevel", None, []]]),
    "lvl/start": script([[None, "set", "SET_OBJECTIVE_SHOW", "KEJIM_POST_OBJ1", []],
                         [None, "set", "SET_OBJECTIVE_SHOW", "KEJIM_POST_OBJ3", []],
                         [None, "set", "SET_OBJECTIVE_HIDE", "ARTUS_MINE_OBJ1", []]]),
    "lvl/wheel_inc": script([[None, "set", "wheel", "+1", []]]),
    "lvl/combo": script([[None, "set", "SET_OBJECTIVE_SUCCEEDED", "KEJIM_POST_OBJ3",
                          [{"var": "wheel", "op": "==", "value": 2.0}]]]),
    "lvl/obj2": script([[None, "set", "SET_OBJECTIVE_SUCCEEDED", "KEJIM_POST_OBJ2", []]]),
}
# live positions of the brushes (the map file has none) and a line of waypoints, the locked door across it
LIVE = [
    {"num": 0, "classname": "player", "origin": [0, 0, 24], "center": [0, 0, 32], "size": [34, 34, 66], "model": ""},
    {"num": 40, "classname": "func_door", "model": "*1", "targetname": "keydoor1", "origin": [0, 0, 0],
     "center": [300, 0, 60], "size": [16, 128, 128], "spawnflags": 16},
    {"num": 41, "classname": "trigger_once", "model": "*2", "origin": [0, 0, 0], "center": [600, 0, 40],
     "size": [64, 64, 64], "spawnflags": 0, "contents": 1},
    {"num": 42, "classname": "trigger_multiple", "model": "*3", "origin": [0, 0, 0], "center": [520, 60, 40],
     "size": [16, 16, 16]},
    {"num": 43, "classname": "func_usable", "model": "*4", "origin": [0, 0, 0], "center": [520, -60, 40],
     "size": [16, 16, 16]},
]
NODES = [{"node": i, "origin": [x, 0, 24], "edges": [j for j in (i - 1, i + 1) if 0 <= j < 7]}
         for i, x in enumerate((0, 100, 200, 400, 450, 500, 600))]


def plan(entities=ENTITIES, scripts=SCRIPTS, live=LIVE, nodes=NODES):
    return taskgen.plan_level("kejim_post", entities, scripts, live, nodes)


def by_kind(p, order):
    return [(p.tasks[k]["kind"], p.tasks[k]["index"]) for k in order]


class Objectives(unittest.TestCase):
    def test_shown_and_succeeded_this_level_only(self):
        names = taskgen.objective_names(SCRIPTS, "kejim_post")
        self.assertEqual(sorted(names), ["KEJIM_POST_OBJ1", "KEJIM_POST_OBJ2", "KEJIM_POST_OBJ3"])
        self.assertEqual(names["KEJIM_POST_OBJ1"]["succeed"], [("lvl/end", [])])
        self.assertEqual(names["KEJIM_POST_OBJ3"]["show"], ["lvl/start"])
        self.assertNotIn("ARTUS_MINE_OBJ1", names)          # hidden here: the last level's, not a task

    def test_enum_numbers(self):
        # objectives.h is not in order: KEJIM_POST_OBJ3 comes after YAVIN_FINAL_OBJ1
        self.assertEqual(taskgen.OBJECTIVE_ID["KEJIM_POST_OBJ1"], 0)
        self.assertEqual(taskgen.OBJECTIVE_ID["KEJIM_BASE_OBJ1"], 2)
        self.assertEqual(taskgen.OBJECTIVE_ID["YAVIN_FINAL_OBJ1"], 51)
        self.assertEqual(taskgen.OBJECTIVE_ID["KEJIM_POST_OBJ3"], 52)
        self.assertEqual(len(taskgen.OBJECTIVES), 62)


class ScriptParsing(unittest.TestCase):
    """Objectives and conditions read from a decoded script (ibi.summary of real ICARUS blocks)."""

    def blocks(self):
        return [{"cmd": "if", "args": [36, 0, "wheel", 6, 2.0], "ids": [36, 0, 0, 17, 6], "depth": 0},
                {"cmd": "set", "args": ["SET_OBJECTIVE_SUCCEEDED", "KEJIM_POST_OBJ3"], "ids": [0, 0], "depth": 1},
                {"cmd": "block_end", "args": [], "ids": [], "depth": 0},
                {"cmd": "set", "args": ["SET_OBJECTIVE_SHOW", "KEJIM_POST_OBJ3"], "ids": [0, 0], "depth": 0}]

    def test_objective_and_its_condition(self):
        summary = ibi.summary(self.blocks())
        names = taskgen.objective_names({"lvl/combo": summary}, "kejim_post")
        self.assertEqual(names["KEJIM_POST_OBJ3"]["show"], ["lvl/combo"])
        self.assertEqual(names["KEJIM_POST_OBJ3"]["succeed"],
                         [("lvl/combo", [{"var": "wheel", "op": "==", "value": 2.0}])])

    def test_decoded_combo_drives_the_wheel_presses(self):
        scripts = dict(SCRIPTS, **{"lvl/combo": ibi.summary(self.blocks())})
        w, p, order, notes, _ = plan(scripts=scripts)
        self.assertEqual(p.tasks[("use", 8, None)]["presses"], 2)


class Chains(unittest.TestCase):
    def setUp(self):
        self.w, self.p, self.order, self.notes, self.exit = plan()

    def test_the_exit_is_the_trigger_that_ends_the_level(self):
        self.assertEqual(self.exit, 7)
        last = self.p.tasks[self.order[-1]]
        self.assertEqual((last["kind"], last["index"]), ("exit", 5))
        self.assertEqual(last["exit_to"], "kejim_base")

    def test_panel_needs_the_key_from_its_carrier(self):
        panel = self.p.tasks[("use", 3, None)]
        self.assertIn(("take", 2, None), panel["needs"])
        self.assertIn("key1", self.p.tasks[("take", 2, None)]["title"])

    def test_counted_deaths_are_one_kill_task(self):
        obj2 = self.p.tasks[("objective", "obj:KEJIM_POST_OBJ2", None)]
        self.assertEqual(obj2["needs"], [("kill", 12, None)])
        self.assertIn("Kill 2 of the 2", self.p.tasks[("kill", 12, None)]["title"])

    def test_code_wheel_pressed_as_often_as_the_combo_wants(self):
        wheel = self.p.tasks[("use", 8, None)]
        self.assertEqual(wheel["presses"], 2)
        enter = self.p.tasks[("use", 9, None)]
        self.assertIn(("use", 8, None), enter["needs"])      # the combo is entered after the wheel is set

    def test_an_objective_nothing_completes_is_a_guess(self):
        scripts = dict(SCRIPTS)
        scripts["lvl/start"] = script([[None, "set", "SET_OBJECTIVE_SHOW", "KEJIM_POST_OBJ5", []]])
        w, p, order, notes, _ = plan(scripts=scripts)
        t = p.tasks[("objective", "obj:KEJIM_POST_OBJ5", None)]
        self.assertEqual(t["confidence"], "guess")
        self.assertIn(("objective", "obj:KEJIM_POST_OBJ5", None), order)

    def test_nothing_fires_it_is_a_guess_not_dropped(self):
        entities = [dict(e) for e in ENTITIES]
        entities[5] = {"classname": "info_null", "targetname": "nothing"}      # the exit trigger gone
        w, p, order, notes, _ = plan(entities=entities)
        last = p.tasks[order[-1]]
        self.assertEqual(last["kind"], "exit")
        self.assertEqual(last["confidence"], "guess")

    def test_deathscript_is_a_kill(self):
        entities = ENTITIES + [{"classname": "NPC_Reborn", "deathscript": "lvl/obj2b", "origin": "5 5 5"}]
        scripts = dict(SCRIPTS, **{"lvl/obj2b": script([[None, "set", "SET_OBJECTIVE_SUCCEEDED",
                                                          "KEJIM_POST_OBJ2", []]])})
        scripts["lvl/obj2"] = script([])
        w, p, order, notes, _ = plan(entities=entities, scripts=scripts)
        obj2 = p.tasks[("objective", "obj:KEJIM_POST_OBJ2", None)]
        self.assertEqual(obj2["needs"], [("kill", len(ENTITIES), None)])


class Order(unittest.TestCase):
    def test_the_locked_door_waits_for_its_panel(self):
        w, p, order, notes, _ = plan()
        kinds = [k for k in order]
        self.assertLess(kinds.index(("take", 2, None)), kinds.index(("use", 3, None)))
        self.assertLess(kinds.index(("use", 3, None)), kinds.index(("use", 8, None)))   # the wheel is behind the door
        self.assertEqual(p.tasks[("use", 3, None)].get("opens"), [4])
        self.assertIn(("use", 3, None), p.tasks[("use", 8, None)]["needs"])
        self.assertEqual(order[0], ("cutscene", "intro", None))
        self.assertEqual(p.tasks[order[-1]]["kind"], "exit")

    def test_links_through_a_door(self):
        g = taskgen.Graph(NODES)
        cut = g.links_through([300, 0, 60], [16, 128, 128])
        self.assertEqual(cut, {(2, 3), (3, 2)})
        self.assertEqual(g.reach([0], frozenset(cut)), {0, 1, 2})
        self.assertEqual(g.path(0, 6), [0, 1, 2, 3, 4, 5, 6])

    def test_without_waypoints_wiring_order(self):
        w, p, order, notes, _ = plan(nodes=[])
        self.assertTrue(any("no waypoint graph" in n for n in notes))
        self.assertEqual(p.tasks[order[-1]]["kind"], "exit")


class Reach(unittest.TestCase):
    """The walk check over the brushes: a switch whose waypoint is reached but whose spot is walled off waits."""

    class Walker:
        """The panel (200 40) stands on a ledge only the far side of the door (x > 300) walks to while it is shut."""
        def __init__(self):
            self.calls = []

        def movers(self, gates):
            return tuple(sorted(gates))

        def walk(self, a, b, movers):
            self.calls.append((tuple(a), tuple(b), movers))
            return not (abs(b[0] - 200) < 60 and abs(b[1] - 40) < 60 and a[0] < 300 and movers)

    def setUp(self):
        self.old = taskgen.make_walker
        self.walker = self.Walker()
        taskgen.make_walker = lambda w, live: self.walker

    def tearDown(self):
        taskgen.make_walker = self.old

    def test_a_switch_behind_its_own_door_is_approached_from_the_other_side(self):
        w, p, order, notes, _ = plan()
        panel = p.tasks[("use", 3, None)]
        self.assertTrue(self.walker.calls)
        beyond = [k for k in order[:order.index(("use", 3, None))]
                  if (taskgen.task_place(w, p, k) or [0])[0] > 300]
        self.assertTrue(beyond, order)                  # something on the far side came first
        self.assertTrue(any("reached on foot only after" in n for n in panel["notes"]), panel["notes"])
        self.assertIn(beyond[0], panel["needs"])

    def test_approach_point_of_a_facing_use_trigger(self):
        entities = ENTITIES[:8] + [dict(ENTITIES[8], spawnflags="6", angle="90")] + ENTITIES[9:]
        w, p, order, notes, _ = plan(entities=entities)
        stand = taskgen.approach_point(w, taskgen.Graph(NODES), p.tasks[("use", 8, None)])
        self.assertEqual(stand[:2], [520, 60 - 8])     # on the box's edge (no brushes), against the way it faces


class Shoot(unittest.TestCase):
    """Windows and walls in the way are shot; a door players walk up to that spawns the key carrier is a task."""

    def test_a_window_across_the_waypoints_is_shot_first(self):
        n = len(ENTITIES)
        entities = ENTITIES + [{"classname": "func_glass", "model": "*5"}]
        live = LIVE + [{"num": 44, "classname": "func_glass", "model": "*5", "origin": [0, 0, 0], "center": [150, 0, 60],
                        "size": [8, 128, 128], "spawnflags": 0, "contents": 1}]
        w, p, order, notes, _ = plan(entities=entities, live=live)
        shot = ("shoot", n, None)
        self.assertIn(shot, order)
        self.assertIn("window", p.tasks[shot]["title"])
        self.assertEqual(p.tasks[shot].get("opens"), [n])         # a gate: what lies beyond waits for it
        self.assertEqual(taskgen.done_check(w, p, shot, "kejim_base"),
                         {"type": "ent", "num": 44, "gone": True, "classname": "func_glass"})
        ids = {k: f"t{i}" for i, k in enumerate(order)}
        doc = {"map": "kejim_post", "generated": "now", "tasks": [
            {"id": ids[k], "title": p.tasks[k]["title"], "kind": p.tasks[k]["kind"], "at": taskgen.task_place(w, p, k),
             "confidence": p.tasks[k]["confidence"], "done": taskgen.done_check(w, p, k, "kejim_base")} for k in order]}
        route = taskgen.route_for(doc, w, p, order, ids, NODES)
        cmds = [s.get("cmd") for s in route["steps"] if s.get("task") == ids[shot]]
        self.assertIn("bot_tap attack 2000", cmds)

    def test_walking_up_to_a_door_spawns_the_key_carrier(self):
        entities = [dict(e) for e in ENTITIES] + [{"classname": "func_door", "model": "*6", "target": "squad"}]
        entities[2]["targetname"] = "squad"
        live = LIVE + [{"num": 45, "classname": "func_door", "model": "*6", "origin": [0, 0, 0], "center": [60, 0, 60],
                        "size": [16, 128, 128], "spawnflags": 0, "contents": 1}]
        w, p, order, notes, _ = plan(entities=entities, live=live)
        walk_up = ("touch", len(ENTITIES), None)
        self.assertIn("Walk up to the door", p.tasks[walk_up]["title"])
        self.assertIn(walk_up, p.tasks[("take", 2, None)]["needs"])
        self.assertLess(order.index(walk_up), order.index(("take", 2, None)))


class ShootSpot(unittest.TestCase):
    """A window is shot from the side the player is on, within range, with a clear line to it."""

    def test_near_side(self):
        class W:
            def position(self, i):
                return [768, -656, 56]

            def size(self, i):
                return [132, 12, 84]

        class Walker:
            def free(self, p, movers):
                return p

            def sight(self, eye, target, movers, size=None):
                return eye[1] > -650            # the far side (the machine room) is behind a field in this fake

            def walk(self, a, b, movers):
                return (a[1] > -656) == (b[1] > -656)

        graph = taskgen.Graph([{"node": 0, "origin": [712, -724, -8], "edges": []},     # beyond: not reached
                               {"node": 1, "origin": [552, -576, 24], "edges": []}])
        got = taskgen.shoot_spot(W(), graph, Walker(), 7, [1], (), ())
        self.assertEqual(got[0], 1)
        self.assertGreater(got[1][1], -650)
        self.assertLessEqual(math.dist(got[1][:2], (768, -656)), taskgen.SHOT_RANGE)
        self.assertIsNone(taskgen.shoot_spot(W(), graph, Walker(), 7, [0], (), ()))


class Rides(unittest.TestCase):
    """A lift is boarded on the players' level and left at its other stop's level; the landing waypoint is on that
    level, not merely the nearest one."""

    def test_board_on_our_level_get_off_at_the_other(self):
        stops = [[-1080, -1824, -64], [-1080, -1824, 136]]
        self.assertEqual(taskgen.ride_stops(stops, -64), (stops[0], stops[1]))
        self.assertEqual(taskgen.ride_stops(stops, 160), (stops[1], stops[0]))

    def test_landing_is_on_the_stop_level(self):
        graph = taskgen.Graph([{"node": 0, "origin": [-1216, -1728, -64], "edges": []},     # nearer, below
                               {"node": 1, "origin": [-912, -1840, 160], "edges": []}])
        node, at = taskgen.landing(graph, [-1080, -1824, 136])
        self.assertEqual(node, 1)
        self.assertEqual(taskgen.landing(taskgen.Graph([]), [0, 0, 100]), (None, [0, 0, 100 + taskgen.RIDE_Z]))

    def test_seg_dist2d(self):
        self.assertEqual(taskgen.seg_dist2d((-648, -1712), (-648, -1824), (-648, -1768)), 0)
        self.assertEqual(taskgen.seg_dist2d((0, 0), (100, 0), (150, 0)), 50)


class WalkMap(unittest.TestCase):
    """bot-state/nav/<map>.walk.json: its dead links leave the graph, its walks join it, a gate on a walk cuts it."""
    DOC = {"dead": [[4, 5, "a wall of the map"]],
           "links": [{"a": 2, "b": 3, "cost": 200, "legs": [[200, 0, 24, "walk"], [300, 60, 24, "jump"],
                                                             [400, 0, 24, "walk"]], "cut_by": [], "both": True}]}

    def test_attach(self):
        g = taskgen.Graph(NODES)
        dead, added = g.attach(self.DOC)
        self.assertEqual(dead, 2)
        self.assertNotIn(5, g.nodes[4]["edges"])
        self.assertEqual(added, 0)                  # 2-3 is a waypoint link already: only its legs are kept
        self.assertEqual(g.walk_legs[(2, 3)][1][3], "jump")
        self.assertIn(5, {n["node"]: n for n in NODES}[4]["edges"])        # the caller's nodes are not touched
        doc = {"dead": [], "links": [{"a": 0, "b": 6, "cost": 9, "legs": [[0, 0, 24, "walk"], [600, 0, 24, "walk"]],
                                      "cut_by": [40], "both": False}]}
        g2 = taskgen.Graph(NODES)
        self.assertEqual(g2.attach(doc), (0, 1))
        self.assertIn(6, g2.nodes[0]["edges"])
        self.assertNotIn(0, g2.nodes[6]["edges"])     # one way: a drop
        self.assertEqual(g2.walk_through(40), {(0, 6)})

    def test_the_route_walks_the_legs(self):
        old = taskgen.load_walkmap
        taskgen.load_walkmap = lambda m: {"dead": [], "links": [
            {"a": 0, "b": 6, "cost": 9, "legs": [[0, 0, 24, "walk"], [300, 200, 24, "gap"], [600, 0, 24, "walk"]],
             "cut_by": [], "both": True}]}
        try:
            w, p, order, notes, _ = plan(nodes=[dict(n, edges=[e for e in n["edges"] if {n["node"], e} != {2, 3}])
                                                for n in NODES])
        finally:
            taskgen.load_walkmap = old
        self.assertTrue(any("walk map" in n for n in notes))
        ids = {k: f"t{i}" for i, k in enumerate(order)}
        doc = {"map": "kejim_post", "generated": "now", "tasks": [
            {"id": ids[k], "title": p.tasks[k]["title"], "kind": p.tasks[k]["kind"], "at": taskgen.task_place(w, p, k),
             "confidence": p.tasks[k]["confidence"], "done": taskgen.done_check(w, p, k, "kejim_base")} for k in order]}
        route = taskgen.route_for(doc, w, p, order, ids, NODES)
        self.assertTrue(any(s["do"] == "leg" and s.get("to") == [300, 200, 24] and s.get("how") == "gap"
                            for s in route["steps"]))


class WalkGates(unittest.TestCase):
    """The walk map's own gates: a mover a script leaves where a walk needs it (kejim_base's claw), a bad hurt box a
    script removes. Only those a walk map link is cut by; opened by what runs the script or removes the box."""

    class W:
        def __init__(self):
            self.objects = {135: {"num": 132, "targetname": "claw"}, 175: {"num": 168, "targetname": "arm"},
                            300: {"num": 500, "targetname": "spin"}, 289: {"num": 272, "targetname": "c_hurt"},
                            290: {"num": 273, "targetname": "zap"}}
            self.into = {289: [["script:lvl/cool", "removes", 289]], 290: [[85, "fires", 290]]}

        def label(self, i):
            return f"thing#{i}"

        def position(self, i):
            return [0, 0, 0]

        def size(self, i):
            return [64, 64, 64]

        def cls(self, i):
            return "target_deactivate" if i == 85 else "trigger_hurt"

    class P:
        def __init__(self):
            self.tasks = {("use", 1, None): {"title": "rotate", "notes": []},
                          ("use", 2, None): {"title": "extend", "notes": []},
                          ("use", 3, None): {"title": "cool", "notes": []}}

        def how(self, node):
            return {"script:lvl/rotate": ([("use", 1, None)], "entity", []),
                    "script:lvl/extend": ([("use", 2, None)], "entity", []),
                    "script:lvl/cool": ([("use", 3, None)], "entity", []),
                    "script:lvl/auto": ([], "auto", [])}.get(node)

    class G:
        nodes = {0: {}}

        def walk_through(self, num):
            return {(1, 2)} if num in (132, 272, 273, 500) else set()

    def test_movers_and_hurt(self):
        walk = {"moved": {"132": {"scripts": ["lvl/rotate", "lvl/extend"], "end": [832, -1280, -16]},
                          "168": {"scripts": ["lvl/rotate"]}, "500": {"scripts": ["lvl/auto"]}},
                "hurt_gates": [272, 273]}
        p = self.P()
        out = taskgen.walk_gates(self.W(), p, self.G(), walk)
        self.assertEqual(set(out), {135, 289})          # the arm: no link needs it; spin moves by itself; zap is
        self.assertEqual(out[135]["how"], "mover")      # only switched off (a target_deactivate may be a cycle)
        self.assertEqual(out[135]["opened_by"][0], [("use", 1, None), ("use", 2, None)])
        self.assertEqual(out[135]["center"], [832, -1280, -16])
        self.assertEqual(out[289]["opened_by"][0], [("use", 3, None)])
        self.assertTrue(any("claw" in n for n in p.tasks[("use", 1, None)]["notes"]))
        self.assertEqual(taskgen.walk_gates(self.W(), p, self.G(), None), {})

    def test_route_steps_carry_raise_and_runup(self):
        old = taskgen.load_walkmap
        taskgen.load_walkmap = lambda m: {"dead": [], "links": [
            {"a": 0, "b": 6, "cost": 9, "legs": [[0, 0, 24, "walk"], [100, 0, 64, "jump", 40],
                                                 [300, 200, 24, "gap", [36, 0, 64]], [600, 0, 24, "walk"]],
             "cut_by": [], "both": False}]}
        try:
            w, p, order, notes, _ = plan(nodes=[dict(n, edges=[e for e in n["edges"] if {n["node"], e} != {2, 3}])
                                                for n in NODES])
        finally:
            taskgen.load_walkmap = old
        ids = {k: f"t{i}" for i, k in enumerate(order)}
        doc = {"map": "kejim_post", "generated": "now", "tasks": [
            {"id": ids[k], "title": p.tasks[k]["title"], "kind": p.tasks[k]["kind"], "at": taskgen.task_place(w, p, k),
             "confidence": p.tasks[k]["confidence"], "done": taskgen.done_check(w, p, k, "kejim_base")} for k in order]}
        steps = taskgen.route_for(doc, w, p, order, ids, NODES)["steps"]
        self.assertTrue(any(s["do"] == "leg" and s["how"] == "jump" and s.get("raise") == 40 for s in steps))
        self.assertTrue(any(s["do"] == "leg" and s["how"] == "gap" and s.get("runup") == [36, 0, 64] for s in steps))


class OneWay(unittest.TestCase):
    """A one-way walk map link (a drop, a mover's way on) that leaves a task still to do behind is taken only when
    nothing else gets to a task; the routes before then go around it."""

    def plan_with(self, links, nodes=NODES):
        old = taskgen.load_walkmap
        taskgen.load_walkmap = lambda m: {"dead": [], "links": links}
        try:
            return plan(nodes=nodes)
        finally:
            taskgen.load_walkmap = old

    def test_a_drop_past_the_door_waits_for_the_tasks_above(self):
        # from the spawn (node 0) down round the door (node 7, beside the wheels' node 5): the key carrier and the
        # panel stay behind
        nodes = [dict(n, edges=n["edges"] + [7] if n["node"] == 5 else n["edges"]) for n in NODES] + [
            {"node": 7, "origin": [520, 200, 24], "edges": [5]}]
        drop = {"a": 0, "b": 7, "legs": [[0, 0, 24, "walk"], [520, 200, 24, "drop"]], "cut_by": [], "both": False}
        w, p, order, notes, _ = self.plan_with([drop], nodes)
        panel, wheel = order.index(("use", 3, None)), order.index(("use", 8, None))
        self.assertLess(order.index(("take", 2, None)), panel)
        self.assertLess(panel, wheel)
        for k in order[1:panel + 1]:
            self.assertIn((0, 7), p.tasks[k]["_cut"])      # their routes keep off the drop
        self.assertNotIn((0, 7), p.tasks[("use", 8, None)]["_cut"])   # the door open: nothing is left behind
        self.assertFalse(any(p.tasks[k].get("jumped") for k in order))

    def test_the_only_way_on_is_taken(self):
        # no waypoint link across the door: the drop from node 2 to node 3 is the one way to the wheels, while the
        # objectives above are still to do
        drop = {"a": 2, "b": 3, "legs": [[200, 0, 24, "walk"], [400, 0, 24, "drop"]], "cut_by": [], "both": False}
        nodes = [dict(n, edges=[e for e in n["edges"] if {n["node"], e} != {2, 3}]) for n in NODES]
        w, p, order, notes, _ = self.plan_with([drop], nodes)
        self.assertLess(order.index(("use", 3, None)), order.index(("use", 8, None)))
        wheel = p.tasks[("use", 8, None)]
        self.assertTrue(any("one-way" in n for n in wheel["notes"]), wheel["notes"])
        self.assertNotIn((2, 3), wheel["_cut"])
        self.assertFalse(any(p.tasks[k].get("jumped") for k in order))

    def test_a_window_only_a_drop_crosses_is_no_task(self):
        # the drop from the spawn runs through a window off the waypoints (doom_comm's, ns_streets'): breaking it
        # is not on the way, and the drop stays shut
        n = len(ENTITIES)
        entities = ENTITIES + [{"classname": "func_glass", "model": "*5"}]
        live = LIVE + [{"num": 44, "classname": "func_glass", "model": "*5", "origin": [0, 0, 0],
                        "center": [400, 150, 60], "size": [8, 64, 128], "spawnflags": 0, "contents": 1}]
        nodes = [dict(x, edges=x["edges"] + [7] if x["node"] == 5 else x["edges"]) for x in NODES] + [
            {"node": 7, "origin": [520, 200, 24], "edges": [5]}]
        drop = {"a": 0, "b": 7, "legs": [[0, 0, 24, "walk"], [520, 200, 24, "drop"]], "cut_by": [44], "both": False}
        old = taskgen.load_walkmap
        taskgen.load_walkmap = lambda m: {"dead": [], "links": [drop]}
        try:
            w, p, order, notes, _ = plan(entities=entities, live=live, nodes=nodes)
        finally:
            taskgen.load_walkmap = old
        self.assertNotIn(("shoot", n, None), order)
        self.assertTrue(all((0, 7) in p.tasks[k]["_cut"] for k in order if p.tasks[k].get("_cut") is not None))
        self.assertFalse(any(p.tasks[k].get("jumped") for k in order))


class Walkthrough(unittest.TestCase):
    TEXT = """# lvl
## Objectives
- 1. not a step
## Steps
1. Kill the officer and take the security key.
2. Use the key on the security panel.
3. Press the red switch on the console.
4. Look around.
## Sources
1. https://example.com
"""

    def test_steps_section_only(self):
        steps = taskgen.walkthrough_steps(self.TEXT)
        self.assertEqual([n for n, _ in steps], [1, 2, 3, 4])

    def test_matched_and_added(self):
        w, p, order, notes, _ = plan()
        out = taskgen.apply_walkthrough(w, p, order, self.TEXT, notes)
        self.assertEqual(p.tasks[("take", 2, None)].get("walk_step"), 1)
        self.assertEqual(p.tasks[("use", 3, None)].get("walk_step"), 2)
        added = [k for k in out if p.tasks[k]["confidence"] == "walkthrough"]
        # "Look around" asks for nothing: no task
        self.assertTrue(all(p.tasks[k]["walk_step"] != 4 for k in added))
        self.assertEqual(p.tasks[out[-1]]["kind"], "exit")
        self.assertEqual(out[0], ("cutscene", "intro", None))


class Route(unittest.TestCase):
    def test_every_step_has_a_known_verb_and_a_task(self):
        w, p, order, notes, _ = plan()
        ids = {k: f"t{i + 1}" for i, k in enumerate(order)}
        doc = {"map": "kejim_post", "generated": "now", "tasks": []}
        for k in order:
            t = p.tasks[k]
            doc["tasks"].append({"id": ids[k], "title": t["title"], "kind": t["kind"],
                                 "at": taskgen.task_place(w, p, k), "confidence": t["confidence"],
                                 "presses": t.get("presses"), "done": taskgen.done_check(w, p, k, "kejim_base")})
        route = taskgen.route_for(doc, w, p, order, ids, NODES)
        verbs = {"goto", "use", "wait", "console", "exit", "skip", "ride"}
        self.assertTrue(all(s["do"] in verbs for s in route["steps"]))
        self.assertTrue(all(s.get("task") in ids.values() for s in route["steps"]))
        wheel = [s for s in route["steps"] if s["task"] == ids[("use", 8, None)] and s["do"] == "use"]
        self.assertEqual(len(wheel), 2)                                     # pressed twice
        self.assertEqual(route["steps"][-1]["do"], "exit")
        # a use-button trigger is pressed with the player's box touching it: at most 12 outside its box (size 16)
        self.assertTrue(all(abs(a - c) <= 8 + 12 for a, c in zip(wheel[0]["at"][:2], [520, 60])), wheel[0]["at"])
        panel = [s for s in route["steps"] if s["task"] == ids[("use", 3, None)] and s["do"] == "use"][0]
        self.assertEqual(panel["until"], {"type": "ent", "num": 40, "flag_clear": 16, "classname": "func_door"})

    def test_a_trigger_that_starts_switched_off_is_pressed_after_a_wait(self):
        ents = [dict(e) for e in ENTITIES]
        ents[8]["spawnflags"] = "132"         # use button, START_INACTIVE
        w, p, order, notes, _ = plan(entities=ents)
        ids = {k: f"t{i + 1}" for i, k in enumerate(order)}
        doc = {"map": "kejim_post", "generated": "now", "tasks": [
            {"id": ids[k], "title": p.tasks[k]["title"], "kind": p.tasks[k]["kind"], "at": taskgen.task_place(w, p, k),
             "confidence": p.tasks[k]["confidence"], "presses": p.tasks[k].get("presses"),
             "done": taskgen.done_check(w, p, k, "kejim_base")} for k in order]}
        steps = [s for s in taskgen.route_for(doc, w, p, order, ids, NODES)["steps"] if s["task"] == ids[("use", 8, None)]]
        first = next(i for i, s in enumerate(steps) if s["do"] == "use")
        self.assertEqual(steps[first - 1].get("seconds"), taskgen.INACTIVE_WAIT)



class ExitLift(unittest.TestCase):
    """ns_hideout: the exit trigger (-1488 2112 352) hangs over the lift spplat1, whose switch runs end_plat, which
    raises it only while Lando stands on it; the route walked under the box and waited."""

    class W:
        def __init__(self):
            self.entities = [{"classname": "func_door", "angle": "-1", "targetname": "spplat1", "speed": "567"},
                             {"classname": "target_scriptrunner", "targetname": "run_spplat1"},
                             {"classname": "trigger_multiple", "angle": "180", "target": "run_spplat1",
                              "spawnflags": "7"}]
            self.objects = {0: {"num": 412}, 1: {"num": 57}, 2: {"num": 89}}
            self.live = {412: {"center": [-1488, 2112, -1924], "size": [228, 196, 1612]}}
            cond = [{"var": "SET_LOCATION", "op": "==", "value": "end_lift"}]
            self.into = {0: [["script:ns_hideout/end_plat", "uses", 0, cond]],
                         "script:ns_hideout/end_plat": [[1, "runs", "script:ns_hideout/end_plat"]],
                         1: [[2, "fires", 1]]}

        def cls(self, i):
            return self.entities[i]["classname"] if isinstance(i, int) else ""

    def test_the_lift_under_the_exit_is_found_with_its_switch(self):
        lift = taskgen.exit_lift(self.W(), 5, [-1488, 2112, 352], [288, 256, 64])
        self.assertEqual((lift["num"], lift["name"]), (412, "spplat1"))
        self.assertEqual(lift["board"], [-1488, 2112, -1094])
        self.assertEqual([c for c, _ in lift["callers"]], [2])
        self.assertEqual(lift["callers"][0][1][0]["value"], "end_lift")

    def test_an_exit_the_lift_stops_below_is_not_on_it(self):
        self.assertIsNone(taskgen.exit_lift(self.W(), 5, [-1488, 2112, 900], [288, 256, 64]))
        self.assertIsNone(taskgen.exit_lift(self.W(), 5, [0, 0, 352], [288, 256, 64]))


class ExitStarter(unittest.TestCase):
    """A walk-in exit that starts switched off gets a wait, then its starter fired when it is still off: only when
    firing the starter repeats what the level's own chain does (bespin_undercity, artus_topside), never a script
    that also switches it off (cairn_bay) or plays a cast it does not spawn (doom_detention)."""

    @staticmethod
    def wiring(m):
        import json
        import bspents
        import facts
        entities = bspents.entities(m)
        doc = json.load(open(os.path.join(taskgen.TASKS_DIR, f"{m}.json")))
        live, _ = taskgen.read_dump(doc["dump"]) if doc.get("dump") and os.path.exists(doc["dump"]) else ([], [])
        w = taskgen.Wiring(m, entities, facts.load_scripts(entities), live)
        exit_task = next(t for t in doc["tasks"] if t["kind"] == "exit")
        return w, exit_task["ent"]["index"]

    def test_starters(self):
        try:
            got = {m: taskgen.exit_starter(*self.wiring(m))
                   for m in ("bespin_undercity", "cairn_bay", "doom_detention", "artus_topside")}
        except (OSError, SystemExit) as error:
            self.skipTest(f"no map files: {error}")
        self.assertEqual(got, {"bespin_undercity": "activate_droid", "cairn_bay": None, "doom_detention": None,
                               "artus_topside": "run_extraction_point"})

    def test_bespin_undercity_fires_what_its_droid_door_fires(self):
        try:
            w, index = self.wiring("bespin_undercity")
        except (OSError, SystemExit) as error:
            self.skipTest(f"no map files: {error}")
        # the exit's activator is used by the script the starter runs, and the starter is what the droid door
        # (t18's switch opens it) fires when it opens: firing it repeats the level's own chain
        runner = next(i for i, e in enumerate(w.entities) if e.get("targetname") == "activate_droid"
                      and w.cls(i) == "target_scriptrunner")
        self.assertEqual([w.cls(e[0]) for e in w.into[runner]], ["func_door"])
        self.assertEqual(w.ent(w.into[runner][0][0]).get("targetname"), "droiddoor")
        act = w.into[index][0][0]
        self.assertEqual(w.cls(act), "target_activate")
        self.assertIn(["script:bespin_undercity/activate_droid", "uses", act], w.into[act])


class ExitCage(unittest.TestCase):
    """cairn_bay's end trigger (t438, starts inactive) is switched on by elevators1 only while the looping cage
    brokel3 stands at brokel3down inside it; exits that a lift or starter serves have no cage."""

    def test_cages(self):
        got = {}
        try:
            for m in ("cairn_bay", "artus_topside", "ns_hideout", "bespin_undercity"):
                w, index = ExitStarter.wiring(m)
                got[m] = taskgen.exit_cage(w, index, w.position(index), w.size(index))
        except (OSError, SystemExit) as error:
            self.skipTest(f"no map files: {error}")
        cage = got.pop("cairn_bay")
        self.assertEqual({k: cage[k] for k in ("num", "name", "stop", "center", "script")},
                         {"num": 121, "name": "brokel3", "stop": [-320, -2064, -1152], "center": [-320, -2056, -1056],
                          "script": "cairn_bay/elevators1"})
        self.assertEqual(cage["floor"], -1152)      # no brushes read here: the stop's height
        self.assertEqual(got, {"artus_topside": None, "ns_hideout": None, "bespin_undercity": None})


class TriggerFloor(unittest.TestCase):
    """A tall touch trigger with no waypoint by its middle is walked into on its floor: cairn_reactor's navsuc
    (trigger_once 86, z 470..1010) at 496, not its middle at 740; ns_streets' obj3 has no floor at all."""

    def test_floors(self):
        got = {}
        try:
            for m, target in (("cairn_reactor", "marionettes"), ("ns_streets", "obj3")):
                w, _ = ExitStarter.wiring(m)
                w.walker = type("Walker", (), {"world": taskgen.load_world(m)})()
                if w.walker.world is None:
                    self.skipTest("no brushes")
                index = next(i for i, e in enumerate(w.entities) if e.get("classname") == "trigger_once"
                             and e.get("target") == target)
                got[m] = taskgen.trigger_floor(w, index)
        except (OSError, SystemExit) as error:
            self.skipTest(f"no map files: {error}")
        self.assertEqual(got, {"cairn_reactor": [36, 716, 496], "ns_streets": None})


class TurretSwitches(unittest.TestCase):
    """cairn_bay's turoff switch (trigger_multiple 162) toggles the four misc_turrets over the shaft room, which
    killed both bots twice by the brokedoor trigger: pressed once before the first task by them."""

    def test_cairn_bay(self):
        try:
            w, _ = ExitStarter.wiring("cairn_bay")
        except (OSError, SystemExit) as error:
            self.skipTest(f"no map files: {error}")
        got = taskgen.turret_switches(w)
        self.assertEqual([(x["index"], x["name"], len(x["turrets"])) for x in got], [(162, "turoff", 4)])

    def test_start_off_turrets_are_left_alone(self):
        class W:
            entities = [{"classname": "trigger_multiple", "target": "t", "spawnflags": "7"},
                        {"classname": "misc_turret", "targetname": "t", "spawnflags": "1", "origin": "0 0 0"}]

            def cls(self, i):
                return self.entities[i]["classname"]

            def flags(self, i):
                return int(self.entities[i].get("spawnflags", 0))

            def position(self, i):
                return [0, 0, 0]
        self.assertEqual(taskgen.turret_switches(W()), [])


class IntoTrigger(unittest.TestCase):
    """A walk-in trigger's goal lands in its box: doom_shields' exit (trigger_once 76, x -146..-110) had its
    waypoint at x -264 as the goal, and both bots stood there 5 minutes."""

    def test_doom_shields_exit(self):
        import json
        try:
            w, index = ExitStarter.wiring("doom_shields")
            world = taskgen.load_world("doom_shields")
        except (OSError, SystemExit) as error:
            self.skipTest(f"no map files: {error}")
        if world is None:
            self.skipTest("no brushes")
        doc = json.load(open(os.path.join(taskgen.TASKS_DIR, "doom_shields.json")))
        live, _ = taskgen.read_dump(doc["dump"]) if os.path.exists(doc.get("dump") or "") else ([], [])
        w.walker = taskgen.Walker(world, w, live)
        self.assertEqual(taskgen.into_trigger(w, index, [-264, 0, -40]), [-131, 0, -40])     # 15 in from its side
        self.assertEqual(taskgen.into_trigger(w, index, [-128, 50, -40]), [-128, 50, -40])   # already in it

    def test_not_a_trigger_is_left_alone(self):
        class W:
            @staticmethod
            def cls(i):
                return "func_door"
        self.assertEqual(taskgen.into_trigger(W, 3, [1, 2, 3]), [1, 2, 3])


class WalkUnlocks(unittest.TestCase):
    """A locked door (func_door spawnflags 16) a walk-in trigger beside it unlocks: the host walks into the trigger
    before the first walk through the door. doom_shields' door 183: waypoint 31 is 48 short of trigger_once 125
    (y 62..98), and the walks and teleports all ended outside it (runs 20261209-113237-52148, -122606-2613)."""

    class W:
        # 0: the locked door at y 104, 1: its trigger at y 80 (south side), 2: a use-button trigger on it too
        entities = [{"classname": "func_door", "spawnflags": "16"},
                     {"classname": "trigger_once", "spawnflags": "1"},
                     {"classname": "trigger_multiple", "spawnflags": "4"}]
        objects = {0: {}, 1: {}, 2: {}}
        into = {0: [[1, "fires", 0], [2, "fires", 0]]}
        places = {0: ([512, 104, 52], [68, 12, 108]), 1: ([512, 80, 52], [68, 36, 108]), 2: ([600, 80, 52], [8, 8, 8])}
        walker = None

        def cls(self, i):
            return self.entities[i]["classname"]

        def flags(self, i):
            return int(self.entities[i].get("spawnflags", 0))

        def position(self, i):
            return self.places[i][0]

        def size(self, i):
            return self.places[i][1]

        def num(self, i):
            return {0: 183, 1: 125, 2: 9}[i]

        def label(self, i):
            return f"#{i}"

    def graph(self):
        return taskgen.Graph([{"node": 31, "origin": [512, 0, 24], "edges": [29]},
                              {"node": 29, "origin": [512, 200, 24], "edges": [31]}])

    def test_walk_into_the_trigger_once(self):
        w, graph = self.W(), self.graph()
        unlocks = taskgen.walk_unlocks(w, graph)
        self.assertEqual(set(unlocks), {(31, 29), (29, 31)})
        self.assertEqual(unlocks[(31, 29)]["triggers"], [1])        # not the use-button one
        steps = taskgen.unlock_steps(w, graph, unlocks, 31, 29, "a task", "t2")
        self.assertEqual([s["do"] for s in steps], ["goto", "wait"])
        go = steps[0]
        self.assertEqual((go["who"], go["radius"], go["noshortcut"]), ("host", 16, True))
        self.assertTrue(62 <= go["at"][1] <= 98, go["at"])           # inside the box, not at waypoint 31
        self.assertEqual(steps[1]["until"], {"type": "ent", "num": 183, "flag_clear": 16, "classname": "func_door"})
        self.assertEqual(taskgen.unlock_steps(w, graph, unlocks, 29, 31, "back", "t3"), [])     # once per door

    def test_trigger_on_the_far_side_is_left(self):
        w, graph = self.W(), self.graph()
        unlocks = taskgen.walk_unlocks(w, graph)
        self.assertEqual(taskgen.unlock_steps(w, graph, unlocks, 29, 31, "from the north", "t2"), [])
        self.assertFalse(unlocks[(29, 31)]["done"])

    def test_unlocked_door_is_no_case(self):
        w = self.W()
        w.entities = [dict(w.entities[0], spawnflags="0")] + w.entities[1:]
        self.assertEqual(taskgen.walk_unlocks(w, self.graph()), {})

    def test_doom_shields_door_183(self):
        import json
        try:
            w, _ = ExitStarter.wiring("doom_shields")
        except (OSError, SystemExit) as error:
            self.skipTest(f"no map files: {error}")
        doc = json.load(open(os.path.join(taskgen.TASKS_DIR, "doom_shields.json")))
        if not os.path.exists(doc.get("dump") or ""):
            self.skipTest("no dump")
        _, nodes = taskgen.read_dump(doc["dump"])
        unlocks = taskgen.walk_unlocks(w, taskgen.Graph(nodes))
        door = [u for u in unlocks.values() if w.num(u["door"]) == 183]
        self.assertTrue(door)
        self.assertEqual([w.num(i) for i in door[0]["triggers"]], [125])


class Floorless(unittest.TestCase):
    """ns_streets' obj3 trigger (trigger_once *315) hangs over the dumpster's track with no floor by it: its step is
    the trigger firing (the wait judges, the goto may fail); the cinematic15 trigger has a floor."""

    def test_obj3_has_no_floor(self):
        try:
            w, _ = ExitStarter.wiring("ns_streets")
            world = taskgen.load_world("ns_streets")       # make_walker is stubbed out in this file
        except (OSError, SystemExit) as error:
            self.skipTest(f"no map files: {error}")
        if world is None:
            self.skipTest("no brushes")
        w.walker = type("Walker", (), {"world": world})()
        obj3 = next(i for i, e in enumerate(w.entities) if e.get("target") == "obj3")
        cine = next(i for i, e in enumerate(w.entities) if e.get("classname") == "trigger_once"
                    and e.get("target") == "cinematic15_start")
        self.assertTrue(taskgen.floorless(w, obj3))
        self.assertFalse(taskgen.floorless(w, cine))

    def test_no_brushes_is_not_floorless(self):
        class W:
            walker = None

            @staticmethod
            def position(i):
                return [0, 0, 0]

            @staticmethod
            def size(i):
                return [64, 64, 64]
        self.assertFalse(taskgen.floorless(W, 1))


class InsideStand(unittest.TestCase):
    """A USE_BUTTON trigger's stand point is in its box, not 12 outside it: ns_starpad's count2 switch (trigger 275,
    68 x 68, y 22..90) had the host at y 10, its box 3 into the trigger, and the press never fired it."""

    def test_ns_starpad_count2_stand_is_inside(self):
        try:
            w, _ = ExitStarter.wiring("ns_starpad")
            world = taskgen.load_world("ns_starpad")       # make_walker is stubbed out in this file
        except (OSError, SystemExit) as error:
            self.skipTest(f"no map files: {error}")
        if world is None:
            self.skipTest("no brushes")
        import json
        doc = json.load(open(os.path.join(taskgen.TASKS_DIR, "ns_starpad.json")))
        live, _ = taskgen.read_dump(doc["dump"]) if os.path.exists(doc.get("dump") or "") else ([], [])
        w.walker = taskgen.Walker(world, w, live)
        graph = taskgen.Graph([e for e in live if "node" in e])
        index = next(t["ent"]["index"] for t in doc["tasks"] if (t.get("ent") or {}).get("num") == 275)
        at, size = w.position(index), w.size(index)
        stand, look = taskgen.inside_trigger(w, graph, index, at, size)
        self.assertEqual(look, at)
        for i in (0, 1):
            self.assertLessEqual(abs(stand[i] - at[i]), size[i] / 2, f"axis {i}: {stand} out of {at} +- {size}")
        # clear of the switch's own model (func_usable relay6, x 1734..1762) beside the box
        self.assertLessEqual(stand[0] + 15, 1734)

    def test_no_brushes_stands_on_the_edge(self):
        class W:
            walker = None

            @staticmethod
            def flags(i):
                return taskgen.USE_BUTTON
        graph = taskgen.Graph([{"node": 1, "origin": [0, -200, 24], "edges": []}])
        stand, _ = taskgen.inside_trigger(W, graph, 1, [0, 0, 38], [68, 68, 76])
        self.assertEqual(stand, [0, -34, 24])       # the box's edge: the player's box 15 into it


class HurtWays(unittest.TestCase):
    """kejim_base's cell pit (trigger_hurt 135): the walk from the coolant lift to the cell elevator goes round it."""
    PIT = {"num": 135, "box": ([-962, -1794, -290], [-382, -950, -142])}
    NODES = [{"node": 74, "origin": [-328, -1744, -64], "edges": [73]},
             {"node": 73, "origin": [-328, -1336, -64], "edges": [74, 72]},
             {"node": 72, "origin": [-344, -928, -64], "edges": [73, 69]},
             {"node": 69, "origin": [-640, -864, -64], "edges": [72]},
             {"node": 162, "origin": [-640, -1300, -156], "edges": [74, 69]}]

    def test_a_shortcut_over_the_pit_is_seen(self):
        g = taskgen.Graph(self.NODES)
        # 74 or 73 -> 69 cuts over it, and 72-69 runs 22 off its edge: waypoint by waypoint to 69
        self.assertEqual(taskgen.over_hurt([74, 73, 72, 69], g.pos, [self.PIT]), 3)
        self.assertIsNone(taskgen.over_hurt([74, 73, 72, 69], g.pos, []))

    def test_a_link_along_the_pit_edge_is_wet(self):
        # kb12: the game's walk from 73 to 72 (38 off the pit across) drifted into it twice
        g = taskgen.Graph(self.NODES)
        self.assertEqual(taskgen.over_hurt([73, 72], g.pos, [self.PIT]), 1)
        pos = {1: [-200, -1336, -64], 2: [-200, -928, -64]}          # 182 off it: the game's own walk
        self.assertIsNone(taskgen.over_hurt([1, 2], pos, [self.PIT]))

    def test_far_from_the_pit_nothing(self):
        pos = {1: [0, 0, 0], 2: [0, 400, 0], 3: [400, 400, 0]}
        self.assertIsNone(taskgen.over_hurt([1, 2, 3], pos, [self.PIT]))

    def test_the_wet_waypoint_costs_more(self):
        g = taskgen.Graph(self.NODES)
        g.nodes[74]["edges"].append(162)
        self.assertEqual(g.path(74, 69), [74, 162, 69])
        self.assertEqual(g.path(74, 69, frozenset(), {162}, taskgen.WET_COST), [74, 73, 72, 69])



_REAL = {}


def real_kejim():
    """kejim_base planned by a copy of taskgen with the real walker and walk map (this file stubs them in its own
    copy), once: (module, doc, wiring, planner, order, ids, route steps), None without the map."""
    if "got" not in _REAL:
        import importlib.util
        spec = importlib.util.spec_from_file_location("taskgen_real", taskgen.__file__)
        real = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(real)
        if real.load_world("kejim_base") is None or real.load_walkmap("kejim_base") is None:
            _REAL["got"] = None
        else:
            doc, (w, p, order, ids) = real.build("kejim_base")
            _, nodes = real.read_dump(doc["dump"])
            steps = real.route_for(doc, w, p, order, ids, nodes)["steps"]
            _REAL["got"] = (real, doc, w, p, order, ids, steps)
    return _REAL["got"]


class KejimWays(unittest.TestCase):
    """kejim_base on the real map: the cell elevator's tasks, the security booth's way in."""

    def setUp(self):
        self.got = real_kejim()
        if self.got is None:
            self.skipTest("no kejim_base map or walk map")

    def title_index(self, words):
        real, doc, w, p, order, ids, steps = self.got
        return next(i for i, k in enumerate(order) if words in p.tasks[k]["title"])

    def test_the_cell_elevator_is_ridden_after_the_tasks_below_it(self):
        # kb12: ridden up, then sent to the tasks below, then to the cell field switch up top with no way back up
        ride = self.title_index("Ride the lift cell elevator")
        self.assertEqual(self.title_index("Walk into the trigger for cell elevator"), ride - 1)
        self.assertLess(self.title_index("switch for dangerset"), ride)
        self.assertGreater(self.title_index("switch for cell field"), ride)
        real, doc, w, p, order, ids, steps = self.got
        field = [i for i, s in enumerate(steps) if s.get("text") == "Press use at the switch for cell field (field6)"]
        self.assertTrue(field)
        self.assertEqual(steps[field[0] - 1]["do"], "goto")         # a waypoint on the way, not one goto across

    def test_the_booth_switch_is_reached_by_the_shaft(self):
        # walkthrough step 14: shoot the gas container, crawl the shaft, break the wall at its end, drop in
        crate = self.title_index("Shoot the exploding crate (a gas container) in the way at (-2664 -1504 16)")
        wall = self.title_index("Break the breakable wall at (-2792 -1684 24)")
        switch = self.title_index("Press use at the switch for sec door2")
        self.assertEqual([crate + 1, wall + 1], [wall, switch])
        self.assertEqual(self.title_index("Press use at the switch for sec script4"), switch + 1)
        real, doc, w, p, order, ids, steps = self.got
        self.assertNotIn("jumped", p.tasks[order[switch]])
        tid = ids[order[switch]]
        mine = [s for s in steps if s.get("task") == tid]
        self.assertIn("crouch", [s.get("how") for s in mine])
        self.assertFalse([s for s in mine if s["do"] == "goto"])    # no goto through the door it opens
        self.assertTrue(all(math.dist(s["to"][:2], (-2720, -1984)) > 100 for s in mine if s["do"] == "leg"))


class TripMines(unittest.TestCase):
    """A laser trip mine's beam across the waypoint walk is shot first, from out of its blast."""
    BEAM = {"index": 1, "num": 466, "at": [-2880, -2239, 2], "start": [-2912, -2239, 2], "end": [-3020, -2239, 2]}

    def test_a_walk_through_the_beam_crosses_it(self):
        self.assertTrue(taskgen.beam_cross(self.BEAM, [-2944, -1992, -40], [-2944, -2352, -40]))
        self.assertFalse(taskgen.beam_cross(self.BEAM, [-2944, -1992, 100], [-2944, -2352, 100]))    # above it
        self.assertFalse(taskgen.beam_cross(self.BEAM, [-2800, -1992, -40], [-2800, -2352, -40]))    # past its end
        self.assertTrue(taskgen.beam_cross(self.BEAM, [-3000, -2250, -40], [-3000, -2250, -40]))     # standing in it

    def test_kejim_base_lab_mines_shot_before_the_walk_to_boom2(self):
        got = real_kejim()
        if got is None:
            self.skipTest("no kejim_base map or walk map")
        real, doc, w, p, order, ids, steps = got
        texts = [s.get("text", "") for s in steps]
        walk = texts.index("on the way: Break the breakable object for boom2")
        shots = [i for i, t in enumerate(texts) if t.startswith("shoot the trip mine")]
        self.assertEqual([texts[i] for i in shots], ["shoot the trip mine 202", "shoot the trip mine 466"])
        self.assertTrue(all(i < walk for i in shots))
        self.assertGreater(min(shots), texts.index("Walk into the trigger for place mines (run place mines): done"))
        mines = {202: [-2880, -2284, -36], 466: [-2880, -2239, 2]}
        for s in steps:
            if s.get("text", "").startswith("to shoot the trip mine"):
                num = int(s["text"].split()[5].rstrip(":"))
                self.assertGreater(math.dist([s["at"][0], s["at"][1], s["at"][2] + 26], mines[num]), 256)


class TrapFields(unittest.TestCase):
    """kejim_base: trig_field2 at waypoint 69 turns field2 on across the corridor to 68 (through a target_relay)."""

    def wiring(self, flags="1"):
        class W:
            pass
        w = W()
        w.entities = [{"classname": "trigger_once", "targetname": "trig_field2", "target": "ffield_runners",
                       "model": "*77"},
                      {"classname": "target_relay", "targetname": "ffield_runners", "target": "field2"},
                      {"classname": "func_usable", "targetname": "field2", "model": "*159", "spawnflags": flags},
                      {"classname": "func_usable", "targetname": "field2", "model": "*314", "spawnflags": "1"}]
        w.live = {384: {"num": 384, "model": "*159", "targetname": "field2", "center": [-640, -820, -28],
                        "size": [132, 12, 140]},
                  764: {"num": 764, "model": "*314", "targetname": "field2", "center": [-572, -728, -72],
                        "size": [12, 36, 36]}}           # a small light: no field across a corridor
        return w

    def graph(self):
        return taskgen.Graph([{"node": 69, "origin": [-640, -864, -64], "edges": [68, 72]},
                              {"node": 68, "origin": [-640, -624, -104], "edges": [69]},
                              {"node": 72, "origin": [-344, -928, -64], "edges": [69]}])

    def test_the_corridor_link_is_closed(self):
        g, notes = self.graph(), []
        taskgen.close_trap_links(self.wiring(), g, notes)
        self.assertEqual(g.nodes[69]["edges"], [72])
        self.assertEqual(g.trap_cut, [(68, 69)])        # the route lists it: the supervisor's dry way keeps off it
        self.assertEqual(g.nodes[68]["edges"], [])
        self.assertIn("68-69", notes[0])

    def test_a_field_on_from_the_start_is_no_trap(self):
        g, notes = self.graph(), []
        taskgen.close_trap_links(self.wiring(flags="0"), g, notes)
        self.assertEqual(g.nodes[69]["edges"], [68, 72])
        self.assertEqual(notes, [])


if __name__ == "__main__":
    unittest.main()
