"""cairn_bay's door 219 t400 (closed: a switch elsewhere opens it): the roam closes such a door once (its links cut, the
goals behind it dropped, the bots told), a stuck case at it runs no local moves, and a move that only brings the bot
back against it is no UNSTUCK."""
import os
import sys
import tempfile
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402
import unstick  # noqa: E402

# door 219 and the waypoints on both sides of it, from run 20261208-082003-4211's dump (81 and 93 are the real ones)
DOOR = {"num": 219, "classname": "func_door", "targetname": "t400", "center": [-2344, 352, 576], "size": [20, 68, 132]}
BLOCK = {"num": 219, "verdict": 9, "words": "closed: a switch, trigger or script elsewhere opens it",
         "targetname": "t400"}
# a made-up walk-up door (cairn_bay 217 is a switch door since fix-door215: verdict 10, or 9 after a failed press)
WALK_UP = {"num": 301, "verdict": 2, "words": "closed: opens when you walk up", "targetname": "t9"}
GRAPH = [
    {"node": 0, "origin": [-2656, 224, 536], "edges": [1]},
    {"node": 1, "origin": [-2500, 352, 536], "edges": [0, 2, 4]},
    {"node": 2, "origin": [-2400, 352, 536], "edges": [1, 3]},      # 93: this side of the door
    {"node": 3, "origin": [-2256, 352, 536], "edges": [2, 5]},      # 81: behind it
    {"node": 4, "origin": [-2500, 100, 536], "edges": [1]},         # a side room, not behind the door
    {"node": 5, "origin": [-2096, 304, 536], "edges": [3, 6]},
    {"node": 6, "origin": [-1968, -32, 600], "edges": [5]},
]


def roam_steps():
    steps = [{"do": "goto", "at": GRAPH[n]["origin"], "node": n, "radius": 72, "optional": True} for n in (4, 5, 6, 1)]
    return steps + [{"do": "skip", "optional": True}]


class Geometry(unittest.TestCase):
    def test_segment_and_box(self):
        box = ([-1, -1, -1], [1, 1, 1])
        self.assertTrue(supervisor.segment_hits_box([-5, 0, 0], [5, 0, 0], *box))
        self.assertFalse(supervisor.segment_hits_box([-5, 3, 0], [5, 3, 0], *box))
        self.assertFalse(supervisor.segment_hits_box([-5, 0, 0], [-2, 0, 0], *box))     # stops short of it
        self.assertTrue(supervisor.segment_hits_box([0, 0, 5], [0, 0, -5], *box))       # along one axis only

    def test_links_through_door_219(self):
        self.assertEqual(sorted(supervisor.door_links(GRAPH, DOOR["center"], DOOR["size"])), [(2, 3), (3, 2)])

    def test_reach_without_the_cut_links(self):
        self.assertEqual(supervisor.reach(GRAPH, [0]), {0, 1, 2, 3, 4, 5, 6})
        self.assertEqual(supervisor.reach(GRAPH, [0], [(2, 3), (3, 2)]), {0, 1, 2, 4})
        self.assertEqual(supervisor.reach(GRAPH, [0, 99], [(2, 3)]), {0, 1, 2, 4})       # an unknown start: none


class Fakes(unittest.TestCase):
    def sides(self, loaded=True):
        sent = {"host": [], "guest": []}
        made = []
        for name in ("host", "guest"):
            made.append(types.SimpleNamespace(
                name=name, deaths=0, send=sent[name].append, origin=lambda: [-2656, 224, 536],
                state={"map": "cairn_bay", "origin": [-2656, 224, 536], "waypoint": -1, "health": 100,
                       "linksLoaded": loaded, "goal": {"status": "moving"}, "blockDoor": None}))
        return made, sent

    def sup(self, sides, steps, step_index=1):
        said = []
        sup = types.SimpleNamespace(
            map="cairn_bay", host=sides[0], guest=sides[1], sides=sides, walk_sides=[], roam_graph=GRAPH,
            roam_standing={tuple(n["origin"]) for n in GRAPH}, roam_cut_links=set(), closed_doors={},
            route={"kind": "roam", "steps": steps}, step_index=step_index, told_doors=set(),
            event=lambda text, kind="info": said.append(text), tick=lambda: None, wait=lambda seconds: None,
            dump_ents=lambda side, name: [dict(DOOR)], near=lambda s, point, radius: False)
        for name in ("left_map", "bot_node", "close_door", "blocked_again"):
            setattr(sup, name, getattr(supervisor.Supervisor, name).__get__(sup))
        sup.wait_for = lambda condition, timeout: condition()
        return sup, said


class CloseDoor(Fakes):
    def test_goals_behind_dropped_once_and_the_bots_told(self):
        sides, sent = self.sides()
        steps = roam_steps()
        sup, said = self.sup(sides, steps)
        dropped = sup.close_door(sides[0], BLOCK)
        self.assertEqual(dropped, {tuple(GRAPH[5]["origin"]), tuple(GRAPH[6]["origin"])})
        self.assertEqual([s.get("dropped") for s in steps],
                         [None, "behind door 219", "behind door 219", None, None])
        self.assertEqual(len(said), 1)
        self.assertTrue(said[0].startswith("door 219 t400 stays closed (closed: a switch, trigger or script elsewhere "
                                           "opens it): 2 roam goals behind it dropped"), said[0])
        for name in ("host", "guest"):
            self.assertEqual(sorted(sent[name]), ["bot_badlink 2 3 10", "bot_badlink 3 2 10"])
        # the guest blocked by the same door: nothing new, nothing said again
        self.assertEqual(sup.close_door(sides[1], BLOCK), dropped)
        self.assertEqual(len(said), 1)
        self.assertEqual(len(sent["host"]), 2)

    def test_goals_already_out_of_reach_are_not_put_on_the_door(self):
        sides, _ = self.sides()
        graph = GRAPH + [{"node": 7, "origin": [0, 0, 0], "edges": []}]       # reachable from nowhere
        steps = roam_steps()
        steps.insert(1, {"do": "goto", "at": [0, 0, 0], "node": 7, "optional": True})
        sup, said = self.sup(sides, steps)
        sup.roam_graph = graph
        sup.close_door(sides[0], BLOCK)
        self.assertIsNone(steps[1].get("dropped"))
        self.assertIn("2 roam goals behind it dropped", said[0])

    def test_no_badlink_before_the_saved_links_are_in(self):
        sides, sent = self.sides(loaded=False)
        sup, _ = self.sup(sides, roam_steps())
        sup.close_door(sides[0], BLOCK)
        self.assertEqual(sent, {"host": [], "guest": []})

    def test_play_map_skips_dropped_goals(self):
        steps = roam_steps()
        steps[1]["dropped"] = "behind door 219"
        ran = []
        sup = types.SimpleNamespace(
            map="cairn_bay", wait_for=lambda *a: True, wait=lambda s: None, route=None, maps_done=[],
            args=types.SimpleNamespace(from_checkpoint=None, roam_cap=600), record_start=lambda: None,
            event=lambda *a, **k: None, host=types.SimpleNamespace(shortcuts=0, state={"map": "cairn_bay"}),
            guest=types.SimpleNamespace(shortcuts=0), sides=[], bug=lambda *a: None, save_map_result=lambda *a: None)
        sup.load_route = lambda: {"map": "cairn_bay", "kind": "roam", "steps": steps}
        sup.run_step = lambda step: ran.append(step) or True
        supervisor.Supervisor.play_map(sup)
        self.assertEqual([s.get("node") for s in ran], [4, 6, 1, None])
        self.assertNotIn(steps[1], ran)


class Walks(Fakes):
    def walk(self, point, door, status="moving", allow_shortcut=False, kind="roam"):
        sides, sent = self.sides()
        sides[0].state.update(blockDoor=door, goal={"status": status})
        steps = roam_steps()
        sup, said = self.sup(sides, steps, step_index=0)
        sup.route["kind"] = kind
        cases = []
        sup.unstick = lambda *a: cases.append(a) or False
        sup.shortcut = lambda side, point, why: said.append(f"shortcut {why}")
        ok = supervisor.Supervisor.go(sup, [sides[0]], point, 72, 25, allow_shortcut=allow_shortcut)
        return ok, steps, said, cases

    def test_a_goal_behind_the_door_ends_the_walk_at_once(self):
        ok, steps, said, cases = self.walk(GRAPH[5]["origin"], BLOCK)
        self.assertFalse(ok)
        self.assertEqual(cases, [])
        self.assertTrue(any("2 roam goals behind it dropped" in t for t in said))

    def test_stuck_at_a_door_with_a_reason_runs_no_moves(self):
        # the goal is not behind it (the side room), the bot stands stuck at it anyway: no case, the walk gives up
        ok, steps, said, cases = self.walk(GRAPH[4]["origin"], BLOCK, status="stuck")
        self.assertFalse(ok)
        self.assertEqual(cases, [])
        self.assertTrue(any("no local moves at door 219 t400" in t for t in said), said)

    def test_route_walk_at_such_a_door_takes_the_shortcut_without_moves(self):
        ok, steps, said, cases = self.walk(GRAPH[4]["origin"], BLOCK, status="stuck", allow_shortcut=True,
                                           kind="route")
        self.assertEqual(cases, [])
        self.assertTrue(any(t.startswith("shortcut") for t in said), said)
        self.assertFalse(any("stays closed" in t for t in said))      # no roam: no goals to drop

    def test_a_walk_up_door_still_gets_its_moves(self):
        ok, steps, said, cases = self.walk(GRAPH[4]["origin"], WALK_UP, status="stuck")
        self.assertEqual(len(cases), 1)         # its case runs (a roam gives the goal up when it fails)
        self.assertFalse(any("stays closed" in t for t in said))


class BlockedAgain(Fakes):
    def test_the_same_door_again_within_the_window(self):
        sides, _ = self.sides()
        sup, _ = self.sup(sides, roam_steps())
        sides[0].state["blockDoor"] = BLOCK
        self.assertEqual(sup.blocked_again(sides[0], [0, 0, 0], 72, None)["num"], 219)
        sides[0].state["blockDoor"] = WALK_UP           # the case's own door
        self.assertEqual(sup.blocked_again(sides[0], [0, 0, 0], 72, WALK_UP)["num"], 301)
        self.assertIsNone(sup.blocked_again(sides[0], [0, 0, 0], 72, None))       # another walk-up door: walking on
        sides[0].state["blockDoor"] = BLOCK
        sup.near = lambda s, point, radius: True        # arrived: done, whatever it says of doors
        self.assertIsNone(sup.blocked_again(sides[0], [0, 0, 0], 72, None))

    def test_the_window_is_the_move_time(self):
        sides, _ = self.sides()
        sup, _ = self.sup(sides, roam_steps())
        waited = []
        sup.wait_for = lambda condition, timeout: waited.append(timeout) or condition()
        sup.blocked_again(sides[0], [0, 0, 0], 72, None)
        self.assertEqual(waited, [unstick.MOVE_SECONDS])
        self.assertEqual(unstick.MOVE_SECONDS, 8)

    def unstick_case(self, door_after):
        """One stuck case whose first move gets the bot 100 units closer; door_after: the bot's blockDoor after it."""
        sides, _ = self.sides()
        side = sides[0]
        side.state.update(goal={"status": "stuck"}, origin=[-2656, 224, 536])
        sup, said = self.sup(sides, roam_steps())
        root = tempfile.mkdtemp()
        old = supervisor.STATE_DIR, supervisor.journal
        supervisor.STATE_DIR, supervisor.journal = root, lambda *a, **k: None
        self.addCleanup(lambda: (setattr(supervisor, "STATE_DIR", old[0]), setattr(supervisor, "journal", old[1])))
        where = {"at": [-2656, 224, 536]}
        side.origin = lambda: where["at"]

        def run_move(s, move, point, radius, nearby):
            where["at"] = [-2556, 224, 536]
            side.state["blockDoor"] = door_after
            return 1
        decisions = []
        sup.__dict__.update(
            run_id="test", case_count=0, in_case=set(), last_decision={"source": "default"}, nearby=lambda s: {},
            where_ago=lambda s, seconds: None, next_case_number=lambda: 0, offered_moves=lambda s, n: ["jump", "wait"],
            run_move=run_move, log_decision=decisions.append,
            decide=lambda q, text, options, default, log=True: default)
        moved = supervisor.Supervisor.unstick(sup, side, [-1968, -32, 600], 72, "stuck")
        return moved, said, decisions

    def test_closer_but_blocked_again_is_no_unstuck(self):
        moved, said, decisions = self.unstick_case(BLOCK)
        self.assertFalse(moved)
        self.assertEqual(len(decisions), 1)             # and no further move at a door none of them opens
        self.assertEqual((decisions[0]["outcome"], decisions[0]["blockedAgain"]), (False, 219))
        self.assertTrue(any("blocks it again within 8 s: not unstuck" in t for t in said), said)
        self.assertFalse(any(t.startswith("UNSTUCK") for t in said))

    def test_closer_and_walking_on_is_unstuck(self):
        moved, said, decisions = self.unstick_case(None)
        self.assertTrue(moved)
        self.assertTrue(decisions[0]["outcome"])
        self.assertTrue(any(t.startswith("UNSTUCK host") for t in said), said)


if __name__ == "__main__":
    unittest.main()
