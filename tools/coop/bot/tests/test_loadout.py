import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import loadout  # noqa: E402

TABLES = {
    "weapon_ammo": {"WP_BRYAR_PISTOL": 2, "WP_BLASTER": 2, "WP_DISRUPTOR": 3, "WP_THERMAL": 7, "WP_SABER": 0},
    "ammo_max": [0, 100, 300, 300, 400, 10, 999, 10, 5, 5],
    "items": {"weapon_disruptor": ("IT_WEAPON", "WP_DISRUPTOR", 20), "ammo_thermal": ("IT_AMMO", "AMMO_THERMAL", 4),
              "weapon_saber": ("IT_WEAPON", "WP_SABER", 50), "holocron_force_push": ("IT_HOLOCRON", "FP_PUSH", 1)},
    "teams": {"stormtrooper": "ENEMY", "imperial": "ENEMY", "rockettrooper": "ENEMY", "jan": "PLAYER"},
}


def facts(name, starts=(0,), sets=(), items=(), enemies=()):
    return {"map": name, "starts": list(starts), "player_sets": list(sets), "items": list(items),
            "enemies": list(enemies), "missing": []}


class Walk(unittest.TestCase):
    def test_first_level_gets_the_new_game_only(self):
        walked = loadout.walk([facts("a", starts=[32], items=[("weapon_disruptor", None)]), facts("b")], TABLES)
        first = walked[0][1]
        self.assertEqual(first.weapons, {"WP_NONE", "WP_BRYAR_PISTOL", "WP_STUN_BATON"})
        self.assertEqual(first.ammo[2], 300)
        self.assertEqual(first.ammo[7], 0)          # no explosives on a new game

    def test_pickups_and_drops_carry_into_the_next_level(self):
        walked = loadout.walk([facts("a", starts=[32], items=[("weapon_disruptor", None), ("ammo_thermal", None)],
                                     enemies=[("stormtrooper", "WP_BLASTER"), ("imperial", "WP_BLASTER_PISTOL")]),
                               facts("b")], TABLES)
        carried = walked[1][1]
        self.assertTrue({"WP_DISRUPTOR", "WP_THERMAL", "WP_BLASTER"} <= carried.weapons)
        self.assertNotIn("WP_BLASTER_PISTOL", carried.weapons)      # enemy-only, never dropped
        self.assertEqual(carried.ammo[7], 4)
        self.assertEqual(carried.held(), "WP_BLASTER")

    def test_noweapon_start_takes_weapons_but_not_ammo(self):
        walked = loadout.walk([facts("a", starts=[32], items=[("ammo_thermal", None)]),
                               facts("b", starts=[64]), facts("c")], TABLES)
        carried = walked[2][1]
        self.assertEqual(carried.weapons, {"WP_NONE"})
        self.assertEqual(carried.ammo[7], 4)

    def test_force_is_the_highest_a_level_sets_and_holocrons_raise_it(self):
        sets = [("lvl/start", "SET_FORCE_PUSH_LEVEL", "0"), ("lvl/getsaber", "SET_SABER_THROW", "1"),
                ("lvl/start", "SET_SABER_THROW", "0")]
        walked = loadout.walk([facts("a", starts=[32]), facts("b", sets=sets, items=[("holocron_force_push", None),
                                                                                    ("weapon_saber", None)]),
                               facts("c", sets=[("c/start", "SET_FORCE_PUSH_LEVEL", "2")]), facts("d")], TABLES)
        after_b, after_c = walked[2][1], walked[3][1]
        self.assertEqual(after_b.force[loadout.FORCE.index("push")], 1)
        self.assertEqual(after_b.force[loadout.FORCE.index("saberthrow")], 1)
        self.assertEqual(after_b.held(), "WP_SABER")
        self.assertEqual(after_c.force[loadout.FORCE.index("push")], 2)

    def test_scripted_weapon_gives_full_ammo(self):
        walked = loadout.walk([facts("a", starts=[32], sets=[("a/s", "SET_WEAPON", "WP_DISRUPTOR"),
                                                             ("a/s", "SET_WEAPON", "WP_NONE")]), facts("b")], TABLES)
        self.assertIn("WP_DISRUPTOR", walked[1][1].weapons)
        self.assertEqual(walked[1][1].ammo[3], 300)

    def test_entry_line_has_the_count_the_game_reads(self):
        walked = loadout.walk([facts("a", starts=[32]), facts("b")], TABLES)
        tokens = loadout.entry_line("b", walked[1][1]).split()
        self.assertEqual(len(tokens), 1 + 2 + len(loadout.AMMO) + len(loadout.FORCE) + len(loadout.INV))
        self.assertEqual(int(tokens[1]), (1 << 0) | (1 << 2) | (1 << 13))


class Skill(unittest.TestCase):
    ENTS = [{"classname": "info_player_start", "spawnflags": "1"},
            {"classname": "NPC_Stormtrooper", "spawnflags": "776", "NPC_targetname": "towerguard1"},   # hard only
            {"classname": "weapon_disruptor", "spawnflags": "256"},                                    # not on easy
            {"classname": "ammo_thermal"}]

    def test_skill_0_leaves_out_what_only_harder_skills_spawn(self):
        mf = loadout.map_facts("x", TABLES, entities=self.ENTS, scripts={}, skill=0)
        self.assertEqual(mf["enemies"], [])
        self.assertEqual(mf["items"], [("ammo_thermal", None)])

    def test_hard_keeps_them(self):
        mf = loadout.map_facts("x", TABLES, entities=self.ENTS, scripts={}, skill=2)
        self.assertEqual(mf["enemies"], [("rockettrooper", "WP_ROCKET_LAUNCHER")])
        self.assertIn(("weapon_disruptor", None), mf["items"])


class PlayerWeapons(unittest.TestCase):
    def test_a_script_cannot_give_an_enemy_only_weapon(self):
        walked = loadout.walk([facts("a", starts=[32], sets=[("a/s", "SET_WEAPON", "WP_BLASTER_PISTOL")]),
                               facts("b")], TABLES)
        self.assertNotIn("WP_BLASTER_PISTOL", walked[1][1].weapons)
        self.assertLess(loadout.bits(walked[1][1]), 1 << (loadout.W["WP_STUN_BATON"] + 1))


class NpcTypes(unittest.TestCase):
    def test_spawnflag_variants(self):
        self.assertEqual(loadout.npc_type({"classname": "NPC_Stormtrooper", "spawnflags": "2"}), "stcommander")
        self.assertEqual(loadout.npc_type({"classname": "NPC_Rodian", "spawnflags": "1"}), "rodian2")
        self.assertEqual(loadout.npc_type({"classname": "NPC_spawner", "NPC_type": "Trandoshan"}), "trandoshan")
        self.assertEqual(loadout.enemy_weapon("weequay3"), "WP_BOWCASTER")
        self.assertEqual(loadout.enemy_weapon("reborn"), "WP_SABER")


if __name__ == "__main__":
    unittest.main()
