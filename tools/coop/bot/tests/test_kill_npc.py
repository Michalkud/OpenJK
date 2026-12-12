"""kill_npc kills the NPC it names and nothing else. JK2's `npc kill <anything>` (NPC_Kill_f) frees every NPC spawner
of the level: on artus_topside `npc kill prisoner_atst` took the end cutscene's cinematic9_kyle spawner and the level
never ended (run 20261209-041757-25149). The step finds the NPC by number in a fresh dump and sends coop_hurt."""
import json
import os
import sys
import tempfile
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402

BOTS = [2176, 600, 656]


def npc(num, targetname, kind, health, team, origin):
    return {"num": num, "classname": "NPC", "targetname": targetname, "npcType": kind, "health": health,
            "isClient": 1, "team": team, "origin": origin}


def world():
    return {
        0: {"num": 0, "classname": "player", "targetname": "kyle", "npcType": "kyle", "health": 100, "isClient": 1,
            "team": 1, "origin": BOTS},
        # the AT-ST and its spawner (an unspawned spawner keeps the spawner's targetname, not NPC_targetname)
        185: {"num": 185, "classname": "NPC_Droid_ATST", "targetname": "spawn_squad2", "npcType": "atst", "health": 0,
              "isClient": 0, "team": -1, "origin": [1622, 4182, 448]},
        269: npc(269, "prisoner_atst", "atst", 2750, 2, [1640, 4100, 448]),
        871: {"num": 871, "classname": "NPC_Kyle", "targetname": "cinematic9_kyle", "npcType": "Kyle", "health": 0,
              "isClient": 0, "team": -1, "origin": [1346, 304, 792]},
        300: npc(300, "", "stormtrooper", 40, 2, [2300, 650, 656]),          # an enemy by the bots
        301: npc(301, "", "stormtrooper", 40, 2, [6000, 650, 656]),          # an enemy far off
        302: npc(302, "pr1", "prisoner", 30, 1, [2200, 600, 656]),           # an ally by the bots
        303: npc(303, "prisoner_atst", "atst", 0, 2, [1640, 4100, 448]),     # a dead one of the same name
    }


class KillNpc(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.ents = world()
        self.sent = []
        self.said = []
        self.dumps = 0

        def send(command):
            self.sent.append(command)
            if command.startswith("bot_dump "):
                self.dumps += 1
                with open(command.split()[1], "w") as f:
                    for e in self.ents.values():
                        f.write(json.dumps(e, separators=(",", ":")) + "\n")
                    f.write('{"node":0,"origin":[0,0,0],"edges":[]}\n')
            elif command.startswith("coop_hurt "):
                _, num, damage = command.split()
                e = self.ents[int(num)]
                e["health"] = max(0, e["health"] - int(damage))

        host = types.SimpleNamespace(name="host", shortcuts=0, send=send, origin=lambda: BOTS)
        guest = types.SimpleNamespace(name="guest", shortcuts=0, send=lambda c: None, origin=lambda: BOTS)
        sup = types.SimpleNamespace(run_dir=self.dir, host=host, guest=guest, sides=[host, guest],
                                    event=lambda text, kind="info": self.said.append(text),
                                    tick=lambda: None, wait=lambda seconds: None, condition=lambda until: False)
        for name in ("run_step", "kill_targets", "wait_for"):
            setattr(sup, name, getattr(supervisor.Supervisor, name).__get__(sup))
        self.sup = sup

    def step(self, name):
        return {"do": "kill_npc", "name": name, "unless": {"type": "enemies_dead", "within": 900}, "timeout": 2}

    def test_named_kills_that_npc_alone_and_no_spawner(self):
        self.assertTrue(self.sup.run_step(self.step("prisoner_atst")))
        self.assertFalse([c for c in self.sent if c.startswith("npc")])
        hurt = [c for c in self.sent if c.startswith("coop_hurt")]
        self.assertEqual(hurt, ["coop_hurt 269 2850"])
        self.assertEqual(self.ents[269]["health"], 0)
        self.assertEqual(self.dumps, 2)         # the second dump finds it dead: no more hits
        self.assertEqual(self.sup.host.shortcuts, 1)

    def test_no_name_kills_the_enemies_near_the_bots(self):
        self.sup.run_step(self.step(None))
        hurt = sorted(c.split()[1] for c in self.sent if c.startswith("coop_hurt"))
        self.assertEqual(hurt, ["300"])        # not the far one, not the ally, not the players

    def test_no_such_npc_sends_nothing(self):
        self.sup.run_step(self.step("nosuchname"))
        self.assertFalse([c for c in self.sent if not c.startswith("bot_dump")])
        self.assertTrue(any("no live NPC" in s for s in self.said))

    def test_unless_already_true_skips(self):
        self.sup.condition = lambda until: True
        self.sup.run_step(self.step("prisoner_atst"))
        self.assertEqual(self.sent, [])


if __name__ == "__main__":
    unittest.main()
