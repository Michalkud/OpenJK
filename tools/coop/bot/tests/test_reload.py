"""After the game reloads its save (both players died), the done tasks whose own check fails in a fresh dump are not
done any more, and their route steps run again first, in route order."""
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402
import tasklist  # noqa: E402


class Side:
    def __init__(self, name):
        self.name, self.sent, self.state, self.state_seen = name, [], {"map": "kejim_base"}, 1e18

    def send(self, line):
        self.sent.append(line)

    def origin(self):
        return (self.state or {}).get("origin")


DOC = {"map": "kejim_base", "tasks": [
    {"id": "t3", "title": "Take the key1 key from the imperial", "kind": "take"},
    {"id": "t4", "title": "Use the key1 security panel", "needs": ["t3"],
     "done": {"type": "ent", "num": 294, "flag_clear": 16, "classname": "func_door"}},
    {"id": "t8", "title": "Press use at the switch for arm rotate",
     "done": {"type": "ent", "num": 753, "contents": 0, "classname": "trigger_once"}},
    {"id": "t9", "title": "Break the window", "done": {"type": "ent", "num": 274, "gone": True}},
    {"id": "t11", "title": "Walk into the trigger for coolant elevator"},
    {"id": "t13", "title": "Ride the cell elevator"}]}
STEPS = [{"do": "goto", "at": [9, 0, 0], "task": "t3"}, {"do": "use", "at": [9, 0, 0], "task": "t4"},
         {"do": "goto", "at": [0, 0, 0], "task": "t8"}, {"do": "use", "at": [0, 0, 0], "task": "t8"},
         {"do": "goto", "at": [1, 0, 0], "task": "t9"}, {"do": "goto", "at": [2, 0, 0], "task": "t11"},
         {"do": "goto", "at": [3, 0, 0], "task": "t13"}]


def make(ents):
    s = object.__new__(supervisor.Supervisor)
    s.map, s.events, s.ran = "kejim_base", [], []
    s.event = lambda text, kind="info": s.events.append((kind, text))
    s.wait = lambda seconds: None
    s.wait_for = lambda test, timeout: True
    s.left_map = lambda: False
    s.host, s.guest = Side("host"), Side("guest")
    s.sides = [s.host, s.guest]
    s.dump_ents = lambda side, name: ents
    s.route = {"steps": STEPS}
    s.tasks = tasklist.Progress(DOC, "run")
    for tid in ("t3", "t4", "t8", "t9", "t11"):
        s.tasks.mark(tid, "done")
    s.run_step = lambda step: s.ran.append(STEPS.index(step)) or True
    return s


class Reload(unittest.TestCase):
    def setUp(self):
        self.state = tempfile.mkdtemp()
        self.old, supervisor.STATE_DIR = supervisor.STATE_DIR, self.state

    def tearDown(self):
        supervisor.STATE_DIR = self.old

    def test_a_switch_back_is_done_again_first(self):
        # the save has the arm switch's trigger back (solid again); the window stays broken (gone)
        s = make([{"num": 753, "classname": "trigger_once", "contents": 1024},
                  {"num": 294, "classname": "func_door", "spawnflags": 0}])
        redo = s.after_reload(6)
        self.assertEqual(redo, [2, 3, 4, 5])      # t8's steps, then the walk on to step 6
        self.assertEqual(s.tasks.items["t3"]["status"], "done")
        self.assertEqual(s.tasks.items["t8"]["status"], "todo")
        self.assertEqual(s.tasks.items["t9"]["status"], "done")
        self.assertEqual(s.tasks.items["t11"]["status"], "done")      # no check of its own: stays done
        self.assertTrue(s.redo_steps(redo, 6))
        self.assertEqual(s.ran, [2, 3, 4, 5])
        self.assertEqual(s.step_index, 6)

    def test_a_locked_door_again_takes_its_key_again(self):
        # the save has keydoor1 locked again: the panel task and the key pickup it needs (no check of its own)
        s = make([{"num": 753, "classname": "trigger_once", "contents": 0},
                  {"num": 294, "classname": "func_door", "spawnflags": 16}])
        self.assertEqual(s.after_reload(6), [0, 1, 2, 4, 5])
        self.assertEqual(s.tasks.items["t3"]["status"], "todo")

    def test_no_dump_undoes_nothing(self):
        s = make([])
        self.assertEqual(s.after_reload(6), [])
        self.assertEqual(s.tasks.items["t8"]["status"], "done")

    def test_the_game_log_says_it_reloads(self):
        s = make([])
        s.bug = lambda *a: None
        s.stopping = False
        s.check_log_line(s.host, "2026-12-08 18:43:57 COOP: both players are dead (the partner too), reloading")
        self.assertTrue(s.reloaded)


class Hurt(unittest.TestCase):
    """A bot stalled in a hurt volume walks out at once; low health takes a medpak before a wet walk."""

    def sup(self, at, before, health=100):
        s = make([])
        s.trail = {"host": supervisor.collections.deque([(supervisor.time.time() - 3, list(before))])}
        s.where_ago = lambda side, sec: list(before)
        box = ([-962, -1794, -290], [-382, -950, -142])
        s.hurt_cache = {"kejim_base": ([{"num": 135, "box": box}],
                                       {69: ((-640, -864, -64), [72], False), 72: ((-344, -928, -64), [69], False),
                                        5: ((-700, -1500, -132), [6], True), 6: ((-900, -1500, -132), [5, 72], True)})}
        s.world = lambda: None
        s.host.state = {"origin": list(at), "health": health}
        s.health_seen = {"host": supervisor.collections.deque([(supervisor.time.time() - 2, health + 10)])}
        return s

    def test_the_trap_links_taskgen_closed_are_no_dry_way(self):
        s = make([])
        s.map = "kejim_base"
        s.route = {"map": "kejim_base", "closed_links": [[68, 69]], "steps": []}
        s.walk_map = lambda: ({"dump": "x"}, None)
        nodes = [{"node": 69, "origin": [-640, -864, -64], "edges": [68, 72]},
                 {"node": 68, "origin": [-640, -624, -104], "edges": [69]},
                 {"node": 72, "origin": [-344, -928, -64], "edges": [69]}]
        with mock.patch.object(supervisor.walkmap, "read_dump", return_value=([], nodes)), \
                mock.patch.object(supervisor.walkmap, "hurt_boxes", return_value=[]):
            got = s.hurt_info()[1]
        self.assertEqual(got[69][1], [72])
        self.assertEqual(got[68][1], [])
        self.assertEqual(got[72][1], [69])

    def test_stalled_in_a_pit_with_no_way_out_jumps_out(self):
        s = self.sup((-640, -976, -132), (-641, -975, -132))
        s.host.shortcuts = 0
        s.leave_hurt(s.host)
        self.assertEqual(s.host.sent, ["setviewpos -640 -864 -56 0"])
        self.assertEqual(s.host.shortcuts, 1)
        self.assertTrue(any("LEAVE HURT host" in t for _, t in s.events))
        s.leave_hurt(s.host)
        self.assertEqual(len(s.host.sent), 1)       # not again for 4 s

    def test_a_ledge_over_the_pit_is_no_fall_back(self):
        # kejim_base run 46049: the ledge over the cell pit, and a spot by its edge: both refused on the flat
        s = self.sup((-627, -976, -132), (-627, -976, -132))
        boxes = [h["box"] for h in s.hurt_cache["kejim_base"][0]]
        for p in ((-412, -1723, -132), (-406, -1201, -64), (-344, -928, -64)):
            self.assertFalse(s.safe_spot(p, boxes), p)
        self.assertTrue(s.safe_spot((-640, -864, -64), boxes))          # 86 off the box on the flat
        s.stood = {"host": supervisor.collections.deque([("kejim_base", [-406, -1201, -64]),
                                                         ("kejim_base", [-412, -1723, -132])])}
        s.host.shortcuts = 0
        s.leave_hurt(s.host)
        self.assertEqual(s.host.sent, ["setviewpos -640 -864 -56 0"])

    def test_a_spot_it_stood_on_clear_of_the_pit_is_walked_to(self):
        s = self.sup((-627, -976, -132), (-627, -976, -132))
        s.world = lambda: object()
        s.stood = {"host": supervisor.collections.deque([("kejim_base", [-640, -700, -64]),
                                                         ("other_map", [-640, -960, -64])])}
        with mock.patch.object(supervisor.offgraph, "clear_walk", lambda *a, **k: True), \
                mock.patch.object(supervisor.walkmap, "settle", lambda world, p, movers=(), came_from=None: p):
            self.assertEqual(s.dry_spot((-627, -976, -132), [([-962, -1794, -290], [-382, -950, -142])], s.host),
                             ([-640, -700, -64], "walk"))

    def test_a_spot_stood_on_under_a_second_is_not_used(self):
        s = self.sup((-627, -976, -132), (-627, -976, -132))
        t = supervisor.time.time()
        s.map = "kejim_base"
        s.host.state = {"origin": [-640, -700, -64], "health": 100}
        s.note_trail(s.host)
        s.stood_anchor["host"] = (t - 0.5, [-640, -700, -64], "kejim_base")
        s.host.state = {"origin": [-640, -300, -64], "health": 100}
        s.note_trail(s.host)
        self.assertEqual(list(s.__dict__.get("stood", {}).get("host", [])), [])
        s.stood_anchor["host"] = (t - 2, [-640, -300, -64], "kejim_base")
        s.host.state = {"origin": [-640, 100, -64], "health": 100}
        s.note_trail(s.host)
        self.assertEqual(list(s.stood["host"]), [("kejim_base", [-640, -300, -64])])

    def test_the_dry_waypoint_on_the_way_on(self):
        # two dry waypoints out of the pit: the one toward the route's next place, not the nearest
        s = self.sup((-640, -976, -132), (-641, -975, -132))
        boxes, nodes = s.hurt_cache["kejim_base"]
        nodes[80] = ((-300, -700, -64), [69], False)
        nodes[69] = ((-640, -864, -64), [72, 80], False)
        s.route = {"steps": [{"do": "goto", "at": [-200, -600, -64]}]}
        s.step_index = 0
        self.assertEqual(s.dry_spot((-640, -976, -132), [h["box"] for h in boxes], s.host),
                         ([-300, -700, -64], "shortcut"))
        s.step_index = None
        self.assertEqual(s.dry_spot((-640, -976, -132), [h["box"] for h in boxes], s.host),
                         ([-640, -864, -64], "shortcut"))

    def test_stalled_by_waypoints_in_the_volume_walks_them_out(self):
        s = self.sup((-700, -1490, -132), (-700, -1490, -132))
        s.leave_hurt(s.host)
        self.assertEqual(s.host.sent, ["bot_goto -640 -864 -64 24"])     # along 5-6-72-69: 72 is by the pit's edge

    def test_a_volume_turned_off_leaves_a_waiting_bot_alone(self):
        s = self.sup((-640, -976, -132), (-641, -975, -132))
        s.health_seen["host"] = supervisor.collections.deque([(supervisor.time.time() - 2, 100)])
        s.leave_hurt(s.host)
        self.assertEqual(s.host.sent, [])

    def test_walking_through_is_left_alone(self):
        s = self.sup((-640, -976, -132), (-640, -1100, -132))
        s.leave_hurt(s.host)
        self.assertEqual(s.host.sent, [])

    def test_out_of_the_volume_nothing(self):
        s = self.sup((-640, -864, -64), (-640, -864, -64))
        s.leave_hurt(s.host)
        self.assertEqual(s.host.sent, [])

    def test_low_health_takes_a_medpak_first(self):
        s = self.sup((0, 0, 24), (0, 0, 24), health=30)
        s.guest.state = {"origin": [10, 0, 24], "health": 90}
        s.dump_ents = lambda side, name: [{"classname": "item_medpak_instant", "origin": [300, 0, 24]}]
        went = []

        def go(sides, point, radius, timeout, allow_shortcut=True):
            went.append(point)
            sides[0].state["health"] = 55
            return True
        s.go = go
        s.health_before_hurt({"do": "goto", "who": "both", "hurt": [135]})
        self.assertEqual(went, [[300, 0, 24]])
        self.assertTrue(any("health 55 now" in t for _, t in s.events))

    def test_no_medpak_goes_anyway_with_the_partner(self):
        s = self.sup((0, 0, 24), (0, 0, 24), health=30)
        s.guest.state = {"origin": [600, 0, 24], "health": 90}
        s.dump_ents = lambda side, name: []
        went = []
        s.go = lambda sides, point, radius, timeout, allow_shortcut=True: went.append(point) or True
        s.health_before_hurt({"do": "goto", "who": "both", "hurt": [135]})
        self.assertEqual(went, [[600, 0, 24]])
        self.assertTrue(any("goes anyway" in t for _, t in s.events))


class Walkers(unittest.TestCase):
    """artus_topside run 20261209-002130-30129: eight deaths crushed under atst1 (mod 36). The bots keep off a live
    AT-ST and fight it with their heaviest ranged weapon."""
    STATE = {"origin": [1774, 4310, 440], "weapons": 15405, "ammo": [0, 100, 45, 0, 400, 10, 999, 10, 5, 5]}

    def sup(self, at):
        s = make([])
        s.map = "artus_topside"
        s.atst_maps = {"artus_topside": True}
        s.walkers_on = [(171, [1700, 4200, 440])]
        s.live_walkers = lambda: s.walkers_on
        s.world = lambda: None
        s.host.state = dict(self.STATE, origin=list(at))
        s.host.pending = []
        return s

    def test_a_goto_by_the_atst_stops_at_its_ring(self):
        s = self.sup((2400, 4200, 440))
        got = s.walker_filter(s.host, "bot_goto 1712 4184 440 96")
        x, y = [float(c) for c in got.split()[1:3]]
        self.assertAlmostEqual(supervisor.math.hypot(x - 1700, y - 4200), s.ATST_AVOID + 64, delta=2)
        self.assertEqual(got.split()[4], "96")
        self.assertEqual(s.walker_filter(s.host, "bot_goto 2400 4200 440 96"), "bot_goto 2400 4200 440 96")
        self.assertEqual(s.walker_filter(s.host, "bot_fight 1"), "bot_fight 1")
        self.assertTrue(any("ATST AVOID host" in t for _, t in s.events))

    def test_a_bot_near_it_backs_off_with_its_heaviest_ranged_weapon(self):
        s = self.sup((1774, 4310, 440))         # 133 from it, the stun baton in hand
        s.walker_guard(s.host)
        self.assertEqual(s.host.pending[0], "bot_weapon 10")      # thermals: no launcher, no power cells
        self.assertTrue(s.host.pending[1].startswith("bot_straight") or s.host.pending[1].startswith("bot_goto"))
        x, y = [float(c) for c in s.host.pending[1].split()[1:3]]
        self.assertGreaterEqual(supervisor.math.hypot(x - 1700, y - 4200), s.ATST_TO - 2)
        self.assertTrue(any("ATST BACK OFF host" in t for _, t in s.events))
        self.assertIsNotNone(s.host.guard)

    def test_far_off_or_gone_the_weapon_is_let_go(self):
        s = self.sup((1774, 4310, 440))
        s.walker_guard(s.host)
        s.walkers_on = []
        s.host.pending = []
        s.walker_guard(s.host)
        self.assertEqual(s.host.pending, ["bot_weapon 0"])

    def test_no_atst_on_the_map_nothing(self):
        s = self.sup((1774, 4310, 440))
        s.atst_maps = {"artus_topside": False}
        s.walker_guard(s.host)
        self.assertEqual(s.host.pending, [])
        self.assertIsNone(getattr(s.host, "guard", None))


class Chutes(unittest.TestCase):
    """ns_hideout run 20261208-110133-40185: dumped onto the garbage conveyor at the start, the host was pushed into
    the grinder (trigger_hurt *21, dmg 10000) and died at (12, 2418, -1062). A bot in a trigger_push that runs into a
    lethal trigger_hurt is taken out to the floor behind the bars beside it."""

    def sup(self, at):
        s = make([])
        s.map = "ns_hideout"
        s.walk_map = lambda mapname=None: (None, None)
        s.shortcuts_to = []
        s.shortcut = lambda side, point, why: s.shortcuts_to.append((side.name, point, why))
        s.host.state = {"map": "ns_hideout", "origin": list(at), "health": 100}
        return s

    def test_a_bot_on_the_conveyor_is_taken_behind_the_bars(self):
        s = self.sup((-139, 2405, -909))
        if not s.death_chutes() or s.world() is None:
            self.skipTest("no dump or map files for ns_hideout")
        s.chute_guard(s.host)
        self.assertEqual(len(s.shortcuts_to), 1)
        _, p, why = s.shortcuts_to[0]
        self.assertGreater(p[1], 2540)          # north of the conveyor, past the bars (y 2528-2536)
        self.assertAlmostEqual(p[2], -840, delta=4)
        self.assertIn("lethal trigger_hurt", why)
        s.chute_guard(s.host)                   # not again within 3 s
        self.assertEqual(len(s.shortcuts_to), 1)

    def test_still_falling_in_it_waits_for_a_spot_in_sight(self):
        s = self.sup((-580, 2416, -480))
        if not s.death_chutes() or s.world() is None:
            self.skipTest("no dump or map files for ns_hideout")
        s.chute_guard(s.host)
        self.assertEqual(s.shortcuts_to, [])    # not back up into the tube it fell from
        s.host.state["origin"] = [-200, 2416, -830]
        s.chute_guard(s.host)
        self.assertEqual(len(s.shortcuts_to), 1)

    def test_no_chute_on_a_map_without_one(self):
        s = self.sup((0, 0, 0))
        s.map = "kejim_base"
        s.host.state["map"] = "kejim_base"
        s.chute_guard(s.host)
        self.assertEqual(s.shortcuts_to, [])


class KillNpc(unittest.TestCase):
    """artus_topside run 20261209-011336-87729: prisoner_atst kept 2750 health through the 180 s wait; after the
    fight the route kills it (a logged shortcut). The kill itself (coop_hurt on the matched NPCs, never the game's
    `npc kill`, which in JK2 frees every NPC spawner) is tested in test_kill_npc.py."""

    def test_a_dead_one_is_left_alone(self):
        s = make([])
        s.host.shortcuts = 0
        s.condition = lambda until: True
        ok = supervisor.Supervisor.run_step(s, {"do": "kill_npc", "name": None,
                                                "unless": {"type": "enemies_dead", "within": 900}})
        self.assertTrue(ok)
        self.assertEqual((s.host.sent, s.host.shortcuts), ([], 0))


class Turrets(unittest.TestCase):
    """A bot standing in a live misc_turret's sight walks to cover; the door a step opens is not waited at."""

    def sup(self, at, before):
        s = make([])
        t = supervisor.time.time()
        s.trail = {"guest": supervisor.collections.deque([(t - 4, list(before))])}
        s.where_ago = lambda side, sec: list(before)
        s.map_turrets = lambda: [{"num": 405, "origin": [-2496, -1424, 64], "radius": 825.0, "flip": False}]
        s.live_turrets = lambda: {405}
        s.turret_sight = lambda p, on, wide=False: [405] if 405 in on and p[0] > -2650 else []
        s.cover_spot = lambda o, on: ([-2674, -1990, -39.4], "walk")
        s.guest.state = {"origin": list(at), "health": 60}
        return s

    def test_standing_in_sight_moves_to_cover(self):
        s = self.sup((-2611, -1991, -40), (-2611, -1991, -40))
        self.assertTrue(s.turret_cover(s.guest, "waits through the partner's step"))
        self.assertEqual(s.guest.sent, ["bot_straight -2674 -1990 -39.4 walk 3"])
        self.assertTrue(any("TURRET COVER guest" in t for _, t in s.events))
        self.assertFalse(s.turret_cover(s.guest, "again"))      # not again for 8 s
        self.assertEqual(len(s.guest.sent), 1)

    def test_walking_through_or_turret_off_left_alone(self):
        s = self.sup((-2611, -1991, -40), (-2611, -1800, -40))
        self.assertFalse(s.turret_cover(s.guest, "walk"))
        s = self.sup((-2611, -1991, -40), (-2611, -1991, -40))
        s.live_turrets = lambda: set()
        self.assertFalse(s.turret_cover(s.guest, "off"))
        s = self.sup((-2700, -1990, -40), (-2700, -1990, -40))      # out of its sight already
        self.assertFalse(s.turret_cover(s.guest, "cover"))
        self.assertEqual(s.guest.sent, [])

    def test_the_door_the_step_opens(self):
        s = make([])
        s.route = {"steps": [{"do": "use", "at": [-2672, -1762, -8], "until": {
            "type": "ent", "num": 333, "flag_clear": 16, "classname": "func_door"}}, {"do": "goto", "at": [0, 0, 0]}]}
        s.step_index = 0
        self.assertEqual(s.own_door(), 333)
        s.step_index = 1
        self.assertIsNone(s.own_door())

    def test_kejim_base_turret2_sight_and_cover(self):
        if supervisor.walkmap is None or supervisor.walkmap.load_world("kejim_base") is None:
            self.skipTest("no kejim_base map")
        world = supervisor.walkmap.load_world("kejim_base")
        s = make([])
        s.world = lambda: world
        s.hurt_cache = {"kejim_base": ([], {})}
        s.map_turrets = lambda: [{"num": 402, "origin": [-2496, -2160, 64], "radius": 825.0, "flip": False},
                                 {"num": 405, "origin": [-2496, -1424, 64], "radius": 825.0, "flip": False}]
        on = {402, 405}
        # run 46049: where turret2 shot the guest dead, six times; the host at the sec2 door was not hit
        for p in ((-2342, -2049, -40), (-2611, -1991, -40), (-2639, -2078, -40), (-2526, -1931, -40),
                  (-2526, -2048, -40), (-2623, -1959, -40)):
            self.assertTrue(s.turret_sight(p, on), p)
            spot, how = s.cover_spot(p, on)
            self.assertEqual(how, "walk")
            self.assertEqual(s.turret_sight(spot, on, wide=True), [], (p, spot))
        self.assertEqual(s.turret_sight((-2700, -1990, -40), on), [])
        self.assertEqual(s.turret_sight((-2611, -1991, -40), set()), [])       # turret2 still off


class Travel(unittest.TestCase):
    """After a reload the walk from where the save put the players runs again, up to where the run was."""

    def setUp(self):
        self.state = tempfile.mkdtemp()
        self.old, supervisor.STATE_DIR = supervisor.STATE_DIR, self.state

    def tearDown(self):
        supervisor.STATE_DIR = self.old

    def test_back_at_the_start_walks_the_way_again(self):
        s = make([{"num": 753, "classname": "trigger_once", "contents": 0},      # t8's trigger still done
                  {"num": 294, "classname": "func_door", "spawnflags": 0}])
        far = [{"do": "goto", "at": [0, 0, 0], "task": "t3"}, {"do": "use", "at": [0, 0, 0], "task": "t4"},
               {"do": "goto", "at": [600, 0, 0], "task": "t8"}, {"do": "use", "at": [600, 0, 0], "task": "t8"},
               {"do": "leg", "from": [600, 0, 0], "to": [900, 0, 0], "task": "t9"},
               {"do": "goto", "at": [1500, 0, 0], "task": "t11"}, {"do": "goto", "at": [2000, 0, 0], "task": "t13"}]
        s.route = {"steps": far}
        s.host.state["origin"] = [10, 0, 0]         # the save: by steps 0 and 1
        self.assertEqual(s.after_reload(6), [2, 4, 5])      # the walk on to step 6 (not the done use at 3)

    def test_after_the_undone_steps_the_walk_on_runs_again(self):
        # t8 undone (its trigger back): its steps, then the walk on from the last of them to where the run was
        s = make([{"num": 753, "classname": "trigger_once", "contents": 1024},
                  {"num": 294, "classname": "func_door", "spawnflags": 0}])
        s.host.state["origin"] = [3, 0, 0]          # mid-step, at its goal: not where the walk on starts
        self.assertEqual(s.after_reload(7), [2, 3, 4, 5, 6])

    def test_nothing_undone_and_no_origin_redoes_nothing(self):
        s = make([{"num": 753, "classname": "trigger_once", "contents": 0},
                  {"num": 294, "classname": "func_door", "spawnflags": 0}])
        self.assertEqual(s.after_reload(7), [])


if __name__ == "__main__":
    unittest.main()
