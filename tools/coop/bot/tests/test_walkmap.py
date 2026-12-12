"""walkmap.py's pure parts: the waypoint graph's pieces, the gates a walk passes, its legs, and path questions over
the waypoints plus the walk map (dead links out, one-way drops, gates still shut). The brush search itself needs a
map and is checked by building the real levels."""
import math
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import walkmap  # noqa: E402

# two pieces: 0-1-2 and 3-4, and 5 alone; 1-2 crosses a door's box
NODES = [{"node": 0, "origin": [0, 0, 24], "edges": [1]},
         {"node": 1, "origin": [100, 0, 24], "edges": [0, 2]},
         {"node": 2, "origin": [200, 0, 24], "edges": [1]},
         {"node": 3, "origin": [400, 0, 24], "edges": [4]},
         {"node": 4, "origin": [500, 0, 24], "edges": [3]},
         {"node": 5, "origin": [900, 0, 24], "edges": []}]
DOOR = {"num": 40, "classname": "func_door", "center": [150, 0, 60], "size": [8, 128, 128], "model": "*1"}


class Pieces(unittest.TestCase):
    def test_pieces(self):
        piece = walkmap.pieces(NODES)
        self.assertEqual(piece[0], piece[2])
        self.assertEqual(piece[3], piece[4])
        self.assertEqual(len(set(piece.values())), 3)

    def test_union(self):
        u = walkmap.Union([0, 1, 2])
        u.join(0, 2)
        self.assertEqual(u.count(), 2)


class Legs(unittest.TestCase):
    def test_segment_and_cut_by(self):
        lo, hi = [146, -64, -4], [154, 64, 124]
        self.assertTrue(walkmap.segment_hits_box((100, 0, 24), (200, 0, 24), lo, hi))
        self.assertFalse(walkmap.segment_hits_box((100, 200, 24), (200, 200, 24), lo, hi))
        gates = {40: (lo, hi, "func_door")}
        self.assertEqual(walkmap.cut_by([[100, 0, 24, "walk"], [200, 0, 24, "walk"]], gates), [40])

    def test_legs_keep_the_moves(self):
        path = [(0, 0, 24, "walk")] + [(16 * i, 0, 24, "walk") for i in range(1, 6)] + \
               [(96, 0, -40, "drop"), (112, 0, -40, "walk"), (300, 0, -40, "walk")]
        legs = walkmap.legs_of(path)
        self.assertEqual(legs[0][:3], [0, 0, 24])
        self.assertIn([96, 0, -40, "drop"], legs)
        self.assertEqual(legs[-1][:3], [300, 0, -40])


    def test_reverse_legs_relabels(self):
        legs = [[0, 0, 24, "walk"], [100, 0, 24, "walk"], [160, 0, -40, "drop"], [300, 0, -40, "walk"]]
        self.assertEqual(walkmap.reverse_legs(legs), [[300, 0, -40, "walk"], [160, 0, -40, "walk"],
                                                      [100, 0, 24, "jump"], [0, 0, 24, "walk"]])


class Paths(unittest.TestCase):
    def test_links_join_pieces_one_way_and_gates_cut(self):
        doc = {"dead": [], "links": [
            {"a": 2, "b": 3, "cost": 200, "legs": [[200, 0, 24, "walk"], [400, 0, 24, "walk"]], "cut_by": [],
             "both": True},
            {"a": 4, "b": 5, "cost": 400, "legs": [[500, 0, 24, "walk"], [900, 0, -80, "drop"]], "cut_by": [],
             "both": False}]}
        paths = walkmap.Paths(NODES, doc, [DOOR])
        self.assertEqual(paths.route((0, 0, 24), (900, 0, 24)), [0, 1, 2, 3, 4, 5])
        self.assertIsNone(paths.route((900, 0, 24), (0, 0, 24)))           # the drop goes one way
        self.assertIsNone(paths.route((0, 0, 24), (400, 0, 24), closed={40}))   # the door shut: 1-2 is cut
        plain = walkmap.Paths(NODES, None, [DOOR])
        self.assertIsNone(plain.route((0, 0, 24), (400, 0, 24)))

    def test_dead_links_are_dropped_and_gated_links_wait(self):
        doc = {"dead": [[0, 1, "a wall"]], "links": [
            {"a": 2, "b": 3, "cost": 200, "legs": [], "cut_by": [41], "both": True}]}
        paths = walkmap.Paths(NODES, doc)
        self.assertIsNone(paths.route((0, 0, 24), (200, 0, 24)))
        self.assertEqual(paths.route((100, 0, 24), (500, 0, 24)), [1, 2, 3, 4])
        self.assertIsNone(paths.route((100, 0, 24), (500, 0, 24), closed={41}))


    def test_a_sealed_door_is_always_shut(self):
        sealed = dict(DOOR, spawnflags=16, targetname="")         # locked, nothing names it (kejim_base's door 19)
        self.assertTrue(walkmap.sealed_door(sealed))
        self.assertFalse(walkmap.sealed_door(dict(DOOR, spawnflags=16, targetname="sec1")))
        self.assertFalse(walkmap.sealed_door(DOOR))
        self.assertIsNone(walkmap.Paths(NODES, None, [sealed]).route((0, 0, 24), (200, 0, 24)))
        self.assertIsNotNone(walkmap.Paths(NODES, None, [DOOR]).route((0, 0, 24), (200, 0, 24)))


class Refused(unittest.TestCase):
    """A leg the game refused (a patch the brushes miss) blocks the cells between its ends."""

    def test_block_and_crosses(self):
        s = walkmap.Search.__new__(walkmap.Search)
        s.cell, s.blocked = walkmap.CELL, set()
        s.block((960, -1616, 9), (960, -1552, 9))
        self.assertIn((60, -99, 0), s.blocked)              # y -1584, at the leg's height (z band 0)
        self.assertFalse(walkmap.blocked_at(s.blocked, 60, -101))   # the start, where the bot stood
        self.assertTrue(walkmap.blocked_at(s.blocked, 60, -99, 30))
        self.assertFalse(walkmap.blocked_at(s.blocked, 60, -99, 153))  # a walkway 144 above it: open
        self.assertTrue(walkmap.crosses((900, -1584), (1000, -1584), s.blocked))
        self.assertFalse(walkmap.crosses((900, -1700), (1000, -1700), s.blocked))
        self.assertFalse(walkmap.crosses((0, 0), (100, 0), set()))
        self.assertTrue(walkmap.crosses((900, -1584, 9), (1000, -1584, 9), s.blocked))
        self.assertFalse(walkmap.crosses((900, -1584, 153), (1000, -1584, 153), s.blocked))


def kejim_base():
    try:
        return walkmap.load_world("kejim_base")
    except BaseException:       # no game assets here
        return None


class Crouch(unittest.TestCase):
    """Cells and steps only a crouching player passes (40 tall, not 64): a crouch run is a leg of its own."""

    def test_legs_keep_crouch_apart(self):
        path = [(0, 0, 24, "walk"), (16, 0, 24, "walk"), (32, 0, 24, "crouch"), (48, 0, 24, "crouch"),
                (64, 0, 24, "walk")]
        self.assertEqual([leg[3] for leg in walkmap.legs_of(path)], ["walk", "walk", "crouch", "crouch", "walk"])
        legs = [[0, 0, 24, "walk"], [100, 0, 24, "crouch"], [200, 0, 24, "walk"]]
        self.assertEqual([leg[3] for leg in walkmap.reverse_legs(legs)], ["walk", "walk", "crouch"])

    @unittest.skipIf(kejim_base() is None, "no kejim_base map")
    def test_kejim_base_pipe(self):
        # the crawl pipe under the office side (walkthrough step 11): 40 high, along y -1280 at floor -180
        world = kejim_base()
        a, b = (-720, -1280, -156), (-912, -1280, -156)
        self.assertTrue(walkmap.crouch_walk(world, a, b))
        self.assertFalse(walkmap.offgraph.clear_walk(world, a, b))
        self.assertIsNotNone(walkmap.Search(world).crouch_step(a, -46, -80))
        self.assertIsNone(walkmap.Search(world, crouch=False).route(a, b, seconds=2, limit=3000))
        path = walkmap.Search(world).route(a, b, seconds=4, limit=6000)
        self.assertIsNotNone(path)
        legs = walkmap.legs_of(path, world)
        self.assertIn("crouch", [leg[3] for leg in legs])
        self.assertTrue(all(walkmap.crouch_walk(world, tuple(p[:3]), tuple(q[:3])) for p, q in zip(legs, legs[1:])
                            if q[3] == "crouch"))


class Hurt(unittest.TestCase):
    """trigger_hurt boxes: a bad one (more than HURT_RATE a second) is never walked, or a gate when something can
    take it away; a mild one only costs."""
    ENTS = [{"num": 1, "classname": "trigger_hurt", "model": "*1", "center": [0, 0, -180], "size": [200, 200, 28],
             "spawnflags": 0, "targetname": "c_hurt"},
            {"num": 2, "classname": "trigger_hurt", "model": "*2", "center": [500, 0, -400], "size": [200, 200, 200],
             "spawnflags": 0},
            {"num": 3, "classname": "trigger_hurt", "model": "*3", "center": [900, 0, 0], "size": [64, 64, 64],
             "spawnflags": 1},
            {"num": 4, "classname": "trigger_hurt", "model": "*4", "center": [0, 600, 0], "size": [64, 64, 64],
             "spawnflags": 2, "targetname": "gen_hurt"}]
    KEYS = {"*1": {"dmg": "3", "wait": "1"}, "*2": {"dmg": "1000"}, "*4": {"dmg": "25", "wait": "0.5"}}

    def test_boxes(self):
        hurt = walkmap.hurt_boxes(self.ENTS, self.KEYS)
        self.assertEqual([h["num"] for h in hurt], [1, 2, 4])           # 3 starts off
        self.assertEqual([h["bad"] for h in hurt], [False, True, True])
        self.assertEqual([h["removable"] for h in hurt], [True, False, True])
        self.assertTrue(walkmap.in_hurt((0, 0, -160), [hurt[0]["box"]]))      # standing on the cold floor
        self.assertFalse(walkmap.in_hurt((0, 0, -120), [hurt[0]["box"]]))     # a step above it
        self.assertEqual(walkmap.hurt_cuts([(0, 600, 0), (0, 0, -160)], hurt), [4])   # a mild one is no gate

    def test_safe_drop_is_the_games(self):
        self.assertEqual(walkmap.SAFE_DROP, 150)
        self.assertEqual(walkmap.HURT_DROP, 200)         # capped below the game's 340: deeper drops strand


class FakeWorld:
    """One brush model: a box x 68..180, y -40..40, z -16..80 (kejim_base's claw, model space)."""

    def __init__(self):
        planes = [(1.0, 0.0, 0.0, 180.0), (-1.0, 0.0, 0.0, -68.0), (0.0, 1.0, 0.0, 40.0), (0.0, -1.0, 0.0, 40.0),
                  (0.0, 0.0, 1.0, 80.0), (0.0, 0.0, -1.0, 16.0)]
        self.bplanes = [(1, planes)]
        self.models = [(0, 0, 0, 0, 0, 0, 0, 0, 0, 0), (68.0, -40.0, -16.0, 180.0, 40.0, 80.0, 0, 0, 0, 1)]


class Movers(unittest.TestCase):
    def test_turned_model(self):
        world = FakeWorld()
        n = walkmap.turned_model(world, 1, 180)
        self.assertEqual(n, 2)
        self.assertEqual([round(v) for v in world.models[n][:6]], [-180, -40, -16, -68, 40, 80])
        self.assertEqual(walkmap.turned_model(world, 1, 180), 2)          # once
        self.assertEqual(walkmap.turned_model(world, 1, 0), 1)
        self.assertIn((-1.0, 0.0, 0.0, 180.0), world.bplanes[-1][1])
        lo, hi = walkmap.offgraph._bounds(world)[-1][:3], walkmap.offgraph._bounds(world)[-1][3:]
        self.assertEqual([round(v) for v in lo + hi], [-180, -40, -16, -68, 40, 80])

    @unittest.skipIf(kejim_base() is None, "no kejim_base map")
    def test_kejim_base_claw(self):
        world = kejim_base()
        ents, _ = walkmap.read_dump(walkmap.newest_dump("kejim_base"))
        fixed, _ = walkmap.solid_ents(world, ents)
        moved = walkmap.scripted_movers("kejim_base", ents, world, fixed)
        claw = moved[132]
        self.assertEqual((claw["yaw"], claw["end"]), (180.0, [832.0, -1280.0, -16.0]))
        lo, hi = claw["box"]
        self.assertEqual([round(v) for v in lo[:2] + hi[:2]], [652, -1320, 764, -1240])     # under the ledge
        self.assertEqual(moved[168]["yaw"], 180.0)
        # with the claw there, the climb onto the ledge above door 19's walkway: jumps of 42, 38 and 48
        placed = tuple(sorted([(n, o) for n, o in fixed if n not in (57, 67)] +
                              [(m["placed"], tuple(m["offset"])) for m in (claw, moved[168])]))
        path = walkmap.Search(world, movers=placed).route((704, -1232, 9), (696, -1264, 137), seconds=8, limit=20000)
        self.assertIsNotNone(path)
        self.assertEqual([p[3] for p in path].count("jump"), 3)
        self.assertIsNone(walkmap.Search(world, movers=fixed).route((704, -1232, 9), (696, -1264, 137), seconds=4,
                                                                   limit=8000))

    @unittest.skipIf(kejim_base() is None, "no kejim_base map")
    def test_runup(self):
        world = kejim_base()
        start = walkmap.runup(world, (-480, -1152, -43), (-384, -1056, -63))
        self.assertTrue(start is None or 32 <= math.dist(start[:2], (-480, -1152)) <= 65)


class Obstacles(unittest.TestCase):
    """What the brushes alone miss: a solid model (no brushes) and a walk along a wall or a window's frame."""

    def test_a_solid_model_is_walked_round(self):
        tube = {"num": 330, "classname": "misc_model_breakable", "model": "models/map_objects/kejim/tube.md3",
                "center": [656, -1280, 28], "size": [41, 42, 85], "contents": 33121}
        boxes = walkmap.object_boxes([tube, dict(tube, num=5), dict(tube, contents=0), dict(tube, model="*3")])
        self.assertEqual(len(boxes), 1)         # not a world entity, not solid, a brush model: none
        lo, hi = boxes[0]
        self.assertTrue(walkmap.segment_hits_box((624, -1280, 9), (688, -1280, 9), lo, hi, pad=0))
        self.assertFalse(walkmap.segment_hits_box((624, -1320, 9), (688, -1320, 9), lo, hi, pad=0))
        self.assertFalse(walkmap.segment_hits_box((624, -1280, 120), (688, -1280, 120), lo, hi, pad=0))   # on top

    @unittest.skipIf(kejim_base() is None, "no kejim_base map")
    def test_kejim_base_window_frame(self):
        w = kejim_base()
        self.assertFalse(walkmap.roomy(w, (720, -624, 25), (720, -672, 41)))     # along the shutter's frame
        self.assertTrue(walkmap.roomy(w, (624, -1280, 9), (688, -1280, 9)))

    @unittest.skipIf(walkmap.load_world("artus_mine") is None, "no artus_mine map")
    def test_fallback_takes_a_landing_settle_refuses(self):
        # artus_mine (102 -> 253): the only drop down lands where settle() refuses; the fallback pass takes it, dear
        s = walkmap.Search(walkmap.load_world("artus_mine"))
        self.assertIsNone(s.drop((1368, 768, 561), 88, 48))
        s.unsettled_ok = True
        got = s.drop((1368, 768, 561), 88, 48)
        self.assertIsNotNone(got)
        self.assertIn(tuple(got), s.unsettled)

    @unittest.skipIf(kejim_base() is None, "no kejim_base map")
    def test_kejim_base_slot_is_no_drop(self):
        s = walkmap.Search(kejim_base())
        self.assertIsNone(s.drop((864, -1536, -7.4), 55, -96))        # 5 units of play: walked over, not fallen in
        self.assertIsNotNone(s.drop((832, -1520, -7.4), 52, -94))     # the coolant pit beside it


class Settle(unittest.TestCase):
    """A drop's or gap's landing is where the player box comes to rest, and none near an edge or slope."""

    @unittest.skipIf(kejim_base() is None, "no kejim_base map")
    def test_kejim_base_landings(self):
        world = kejim_base()
        stand = lambda x, y, top: walkmap.offgraph.stand(world, x, y, top, 300)
        # the box catches a lip at z 4.4 over the coolant room; in the game it slid on down to about -40
        self.assertIsNone(walkmap.settle(world, (-496, -1152, stand(-496, -1152, 100))))
        # the coolant drop to the switch floor, walked in the game: the floor's own height
        self.assertEqual(walkmap.settle(world, (1040, -1420, stand(1040, -1420, 40))), (1040, -1420, -175.4))
        # the gap walked in the game lands 24 past the pit's edge: fine coming over it, not from the other way
        z = stand(-384, -1056, 40)
        self.assertIsNotNone(walkmap.settle(world, (-384, -1056, z), came_from=(-520, -1056)))
        self.assertIsNone(walkmap.settle(world, (-384, -1056, z), came_from=(-248, -1056)))


class Files(unittest.TestCase):
    def test_save_and_load(self):
        with tempfile.TemporaryDirectory() as d:
            path = walkmap.save({"map": "kejim_base", "links": [], "dead": []}, d)
            self.assertTrue(path.endswith("nav/kejim_base.walk.json"))
            self.assertEqual(walkmap.load("kejim_base", d)["map"], "kejim_base")
            self.assertIsNone(walkmap.load("artus_mine", d))


if __name__ == "__main__":
    unittest.main()
