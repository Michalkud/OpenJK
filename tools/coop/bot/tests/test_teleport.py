"""A teleport (shortcut, planned jump, checkpoint) never puts the player box inside the map's brushes."""
import glob
import os
import sys
import types
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import supervisor  # noqa: E402

ASSETS = glob.glob(os.path.join(os.environ.get("JEDI_COOP_ROOT", os.path.expanduser("~/jedi-coop")), "xhn11-run/base/assets*.pk3"))
LEDGE = [4450, 576, -556]                        # kejim_post's core ledge, where the record's runs put Kyle (z + 8)
OPEN = [4296, 576, -608]                         # the core room's west arm (a route point): clear
COVER = [(134, [4306, 582, -400])]               # func_static *134 (the core) moved over OPEN, as a mover can be


@unittest.skipUnless(ASSETS, "needs the game's assets (xhn11-run/base)")
class Teleport(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.append(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "route-tools"))
        import bsp
        cls.world = bsp.BSP("kejim_post")

    def test_the_ledge_is_inside_a_jk2_playerclip(self):
        # the record's spot: no Quake 3 solid there (bsp.py's default mask), but JK2's CONTENTS_PLAYERCLIP (0x10)
        self.assertFalse(supervisor.box_in_solid(self.world, LEDGE, mask=0x10001))
        self.assertTrue(supervisor.box_in_solid(self.world, LEDGE))
        spot = supervisor.clear_spot(self.world, LEDGE)
        self.assertEqual(spot, [4498, 576, -556])           # up is clip to 64; the first clear ring point
        self.assertFalse(supervisor.box_in_solid(self.world, spot))

    def test_bsp_default_mask_is_jk2s(self):
        # route-tools/bsp.py's solid(): JK2's CONTENTS_SOLID|CONTENTS_PLAYERCLIP (0x11), not Quake 3's 0x10001
        self.assertTrue(self.world.solid((4450, 576, -556)))              # the core ledge's playerclip
        self.assertFalse(self.world.solid((4450, 576, -556), mask=0x10001))
        import bsp
        swamp = bsp.BSP("yavin_swamp")
        # deep water in an outdoor volume (JK2 CONTENTS_OUTSIDE 0x10000 | WATER): not a floor
        self.assertTrue(swamp.solid((1072, -2392, 2412), mask=0x10001))
        self.assertFalse(swamp.solid((1072, -2392, 2412)))

    def test_box_in_the_floor_goes_up_first(self):
        self.assertFalse(supervisor.box_in_solid(self.world, OPEN))
        self.assertEqual(supervisor.clear_spot(self.world, OPEN), OPEN)
        sunk = [4296, 576, -630]                        # the box's feet 30 units into the floor (-640)
        self.assertTrue(supervisor.box_in_solid(self.world, sunk))
        self.assertEqual(supervisor.clear_spot(self.world, sunk), [4296, 576, -614])

    def test_a_mover_where_it_is_now(self):
        self.assertTrue(supervisor.box_in_solid(self.world, OPEN, COVER))
        spot = supervisor.clear_spot(self.world, OPEN, COVER)
        self.assertIsNotNone(spot)
        self.assertLessEqual(sum((a - b) ** 2 for a, b in zip(spot, OPEN)) ** 0.5, 64 * 2 ** 0.5)
        self.assertFalse(supervisor.box_in_solid(self.world, spot, COVER))

    def test_solid_movers_from_a_dump(self):
        ents = [{"num": 1, "model": "*134", "contents": 32769, "center": [4422, 578, -431]},
                {"num": 2, "model": "*308", "contents": 0, "center": [4416, 576, -608]},      # a trigger: not solid
                {"num": 3, "classname": "player", "contents": 256, "center": [0, 0, 0]}]
        movers = supervisor.solid_movers(self.world, ents)
        self.assertEqual([m[0] for m in movers], [134])
        self.assertEqual([round(v) for v in movers[0][1]], [4432, 584, -304])     # the core lowered 120

    def test_teleport_sends_the_clear_spot_and_says_so(self):
        sent, said = [], []
        side = types.SimpleNamespace(name="host", send=sent.append)
        fake = types.SimpleNamespace(world=lambda: self.world, event=lambda text, kind="info": said.append(text),
                                     dump_ents=lambda side, name: [])
        supervisor.Supervisor.teleport(fake, side, [4450, 576, -564])
        self.assertEqual(sent, ["setviewpos 4498 576 -556 0"])
        self.assertTrue(any("inside the map's brushes: moved" in s for s in said))
        sent.clear()
        fake.dump_ents = lambda side, name: []
        supervisor.Supervisor.teleport(fake, side, [4296, 576, -616], 90)
        self.assertEqual(sent, ["setviewpos 4296 576 -608 90"])


if __name__ == "__main__":
    unittest.main()
