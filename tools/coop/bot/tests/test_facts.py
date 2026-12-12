import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import facts  # noqa: E402

ENTITIES = [
    {"classname": "worldspawn"},
    {"classname": "func_door", "targetname": "keydoor1", "spawnflags": "16", "model": "*3"},
    {"classname": "misc_security_panel", "target": "keydoor1", "message": "key1", "origin": "10 20 30"},
    {"classname": "NPC_Imperial", "NPC_targetname": "ambush_io", "message": "key1", "origin": "132 148 24"},
    {"classname": "target_scriptrunner", "targetname": "run_cin", "usescript": "kejim_base/cin3"},
    {"classname": "target_level_change", "targetname": "exit", "mapname": "artus_mine"},
    {"classname": "func_door", "model": "*4"},
    {"classname": "NPC_Stormtrooper", "message": "goodie", "origin": "0 0 0"},
    {"classname": "func_door", "spawnflags": "32", "model": "*5"},
    {"classname": "func_door", "team": "twin", "model": "*6"},
    {"classname": "func_door", "team": "twin", "model": "*7"},
]


class BuildTest(unittest.TestCase):
    def setUp(self):
        self.f = facts.build_from("kejim_base", ENTITIES, scripts={}, live=None)
        self.by_index = {o["index"]: o for o in self.f["objects"]}

    def test_kinds(self):
        kinds = [self.by_index[i]["kind"] for i in range(1, 7)]
        self.assertEqual(kinds, ["door", "panel", "key_carrier", "scriptrunner", "exit", "door"])

    def test_edges(self):
        edges = self.f["edges"]
        self.assertIn([2, "fires", 1], edges)                       # the panel fires keydoor1
        self.assertIn([3, "unlocks", 2], edges)                     # the officer's key fits the panel
        self.assertIn([4, "runs", "script:kejim_base/cin3"], edges)
        self.assertIn([7, "unlocks", 8], edges)                     # a goodie key opens a goodie door

    def test_door_words(self):
        locked = self.by_index[1]["door"]
        self.assertTrue(locked["locked"])
        self.assertIn("locked", locked["opens"])
        plain = self.by_index[6]["door"]
        self.assertFalse(plain["locked"])
        self.assertEqual(plain["opens"], "when a player walks up")

    def test_live_merge_by_model_and_name(self):
        live = [{"num": 315, "classname": "func_door", "targetname": "keydoor1", "model": "*3", "origin": [0, 0, 0]},
                {"num": 77, "classname": "NPC_Imperial", "targetname": "ambush_io", "model": "", "origin": [130, 150, 24]}]
        f = facts.build_from("kejim_base", ENTITIES, scripts={}, live=live)
        nums = {o["index"]: o["num"] for o in f["objects"]}
        self.assertEqual(nums[1], 315)
        self.assertEqual(nums[3], 77)                               # nearest origin within 64
        self.assertIsNone(nums[6])

    def test_door_halves_are_one_door(self):
        self.assertEqual(self.by_index[9]["door"]["halves"], [9, 10])
        self.assertEqual(self.by_index[10]["door"]["halves"], [9, 10])
        self.assertEqual(self.by_index[1]["door"]["halves"], [1])

    def test_attached_scripts_are_edges(self):
        scripts = {"kejim_base/cin3": {"uses": [], "kills": [], "removes": [], "sets": [], "runs": [],
                                       "affects": [], "signals": [], "waitsignals": [], "camera": False, "other": 0,
                                       "acts": [], "attaches": ["kejim_base/crystals_up"]}}
        f = facts.build_from("kejim_base", ENTITIES, scripts=scripts, live=None)
        self.assertIn(["script:kejim_base/cin3", "runs", "script:kejim_base/crystals_up"], f["edges"])

    def test_scripts_follow_runs(self):
        scripts = {"kejim_base/cin3": {"uses": ["exit"], "kills": [], "removes": [], "sets": [], "runs": ["kejim_base/more"],
                                       "affects": [], "signals": [], "waitsignals": [], "camera": True, "other": 0}}
        f = facts.build_from("kejim_base", ENTITIES, scripts=scripts, live=None)
        self.assertIn(["script:kejim_base/cin3", "uses", 5], f["edges"])
        self.assertIn(["script:kejim_base/cin3", "runs", "script:kejim_base/more"], f["edges"])


def summ(**kw):
    """A script summary as ibi.summary makes it, empty but for what is given."""
    s = {"uses": [], "kills": [], "removes": [], "sets": [], "runs": [], "affects": [], "signals": [],
         "waitsignals": [], "camera": False, "other": 0, "acts": [], "attaches": [], "reads": [], "declares": []}
    s.update(kw)
    return s


THREE = {"var": "correct_combo", "op": "==", "value": 3.0}
CHAIN = [
    {"classname": "worldspawn"},
    {"classname": "func_door", "targetname": "exit_door", "spawnflags": "16", "model": "*1"},           # 1
    {"classname": "func_static", "targetname": "con_el", "model": "*2"},                               # 2
    {"classname": "ref_tag", "targetname": "conr1", "origin": "3616 1152 -384"},                       # 3
    {"classname": "func_train", "targetname": "cam_aim", "target": "cam_path", "model": "*3"},          # 4
    {"classname": "misc_camera", "target": "cam_aim", "origin": "0 0 0"},                              # 5
    {"classname": "func_train", "targetname": "tram", "model": "*4"},                                  # 6
    {"classname": "func_static", "targetname": "statue", "model": "*5"},                               # 7
    {"classname": "func_wall", "targetname": "exit_force_field", "model": "*6"},                       # 8
    {"classname": "func_wall", "targetname": "bridge", "spawnflags": "1", "model": "*7"},              # 9
    {"classname": "func_usable", "targetname": "wheel", "spawnflags": "64", "model": "*8"},            # 10
    {"classname": "target_counter", "targetname": "st_death", "count": "7", "target": "exit_door"},   # 11
    {"classname": "target_counter", "targetname": "two"},                                               # 12
    {"classname": "trigger_multiple", "target": "bridge"},                                              # 13
    {"classname": "func_wall", "model": "*9"},                                                          # 14
    {"classname": "NPC_Stormtrooper", "NPC_targetname": "guard", "NPC_target": "st_death"},           # 15
    {"classname": "func_usable", "targetname": "gshelf1", "spawnflags": "64", "model": "*10"},         # 16
]
CHAIN_SCRIPTS = {
    "post/start": summ(declares=["correct_combo"], acts=[[None, "set", "correct_combo", "0", []]]),
    "post/combo": summ(uses=["exit_door", "exit_force_field"], reads=[THREE, {"var": "SET_SKILL", "op": ">", "value": 1.0}],
                       acts=[[None, "set", "correct_combo", "+1", []],
                             [None, "use", "exit_force_field", None, []],
                             [None, "use", "exit_door", None, [THREE]],
                             [None, "set", "SET_OBJECTIVE_SUCCEEDED", "OBJ4", []]]),
    "post/lift": summ(acts=[["con_el", "move", "tag:conr1", 1000.0, []],
                            ["con_el", "move", [1.0, 2.0, 3.0], 500.0, []],
                            ["con_el", "rotate", [0.0, 90.0, 0.0], 500.0, []],
                            ["gshelf1", "move", [5.0, 6.0, 7.0], 500.0, []]]),
}


class ChainFactsTest(unittest.TestCase):
    def setUp(self):
        self.f = facts.build_from("post", CHAIN, scripts=CHAIN_SCRIPTS, live=None)
        self.by_index = {o["index"]: o for o in self.f["objects"]}

    def test_variables_list_their_writes_and_reads(self):
        v = self.f["variables"]["correct_combo"]
        self.assertEqual(v["declared_in"], ["post/start"])
        self.assertEqual(v["writes"], [{"script": "post/combo", "value": "+1", "when": []},
                                       {"script": "post/start", "value": "0", "when": []}])
        self.assertEqual(v["reads"], [{"script": "post/combo", "op": "==", "value": 3.0}])
        self.assertNotIn("SET_OBJECTIVE_SUCCEEDED", self.f["variables"])
        self.assertNotIn("SET_SKILL", self.f["variables"])        # a get of game state, not a script variable

    def test_a_script_act_edge_carries_its_conditions(self):
        self.assertIn(["script:post/combo", "uses", 1, [THREE]], self.f["edges"])
        self.assertIn(["script:post/combo", "uses", 8], self.f["edges"])      # no if around it: plain edge

    def test_a_script_moved_object_is_a_mover_with_its_stops(self):
        lift = self.by_index[2]
        self.assertEqual(lift["kind"], "mover")
        self.assertEqual(lift["mover"], {"stops": [{"tag": "conr1", "origin": [3616.0, 1152.0, -384.0]},
                                                   {"origin": [1.0, 2.0, 3.0]}],
                                         "turns": [[0.0, 90.0, 0.0]], "moved_by": ["post/lift"]})
        self.assertIn(["script:post/lift", "moves", 2], self.f["edges"])

    def test_camera_aims_and_unmoved_statics_are_not_lifts(self):
        self.assertEqual(self.by_index[4]["kind"], "other")     # a security camera's aim point
        self.assertEqual(self.by_index[6]["kind"], "lift")      # a train nothing aims at
        self.assertEqual(self.by_index[7]["kind"], "other")     # a func_static no script moves

    def test_walls_something_changes_are_barriers(self):
        field = self.by_index[8]
        self.assertEqual(field["kind"], "barrier")
        self.assertEqual(field["barrier"], {"solid": True, "changed_by": [["script:post/combo", "uses"]]})
        bridge = self.by_index[9]
        self.assertEqual(bridge["kind"], "barrier")
        self.assertEqual(bridge["barrier"], {"solid": False, "changed_by": [[13, "fires"]]})
        self.assertEqual(self.by_index[10]["kind"], "button")   # a player-usable func_usable stays a button
        self.assertEqual(self.by_index[14]["kind"], "other")    # a nameless wall nothing can change

    def test_an_object_of_another_kind_a_script_moves_keeps_its_kind(self):
        shelf = self.by_index[16]
        self.assertEqual(shelf["kind"], "button")
        self.assertEqual(shelf["mover"], {"stops": [{"origin": [5.0, 6.0, 7.0]}], "turns": [], "moved_by": ["post/lift"]})
        self.assertIn(["script:post/lift", "moves", 16], self.f["edges"])

    def test_an_npc_fires_its_npc_target_when_killed(self):
        self.assertIn([15, "fires_on_death", 11], self.f["edges"])
        self.assertNotIn([15, "fires", 11], self.f["edges"])

    def test_counters_say_how_many_uses_fire_them(self):
        self.assertEqual(self.by_index[11]["counter"], {"count": 7, "bounce": 0})
        self.assertEqual(self.by_index[12]["counter"], {"count": 2, "bounce": 0})    # the game's default
        self.assertIsNone(self.by_index[1]["counter"])


if __name__ == "__main__":
    unittest.main()
