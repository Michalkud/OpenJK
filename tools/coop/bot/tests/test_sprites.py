"""levelview/sprites.py's pure parts: the text formats (npcs.cfg, .skin, animation.cfg, .shader), the packed
Ghoul2 vertex weights, the compressed-quaternion bones, frame sampling and the camera basis. Rendering needs
Blender and the game's paks and is checked by looking at the sheets."""
import math
import os
import sys
import unittest

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "levelview"))
import sprites  # noqa: E402

NPCS = """
//comment
/* block
Fake { playerModel nope }
*/
StormTrooper
{
	playerModel stormtrooper
	surfOff		"torso_armor_neck_augment torso_body_neck_augment"
	scale	110 // trailing comment
}
RebornBoss
{
	playerModel	reborn
	customSkin	boss
	saberColor	red
}
"""

SHADERS = """
models/players/a/glow
{
	{
		map $lightmap
	}
	{
		map models/players/a/glow_img
		blendFunc GL_ONE GL_ONE
	}
}
models/players/a/hair
{
	cull none
	{
		map models/players/a/hair.tga
		alphaFunc GE128
	}
}
models/players/a/plain
{
	{
		map models/players/a/plain
		rgbGen lightingDiffuse
	}
	{
		map gfx/effects/chr_inv
		blendFunc GL_DST_COLOR GL_SRC_COLOR
	}
}
"""


class TextFormats(unittest.TestCase):
    def test_npcs(self):
        npcs = sprites.parse_npcs(NPCS)
        self.assertEqual(set(npcs), {"stormtrooper", "rebornboss"})
        st = npcs["stormtrooper"]
        self.assertEqual(st["playermodel"], "stormtrooper")
        self.assertEqual(st["surfoff"], "torso_armor_neck_augment torso_body_neck_augment")
        self.assertEqual(st["scale"], "110")
        self.assertEqual(npcs["rebornboss"]["customskin"], "boss")

    def test_skin(self):
        skin = sprites.parse_skin("hips,models/players/kyle/kyle_legs.tga\r\nhead_cap_torso_off,*off\n\n")
        self.assertEqual(skin, {"hips": "models/players/kyle/kyle_legs.tga", "head_cap_torso_off": "*off"})

    def test_animcfg(self):
        cfg = sprites.parse_animcfg("// Format: enum, first, count, loop, fps\n"
                                    "BOTH_RUN1           \t10699\t26\t0\t40\nBOTH_B1_BL___ 2 1 -1 -10\n")
        self.assertEqual(cfg["BOTH_RUN1"], (10699, 26, 0, 40.0))
        self.assertEqual(cfg["BOTH_B1_BL___"], (2, 1, -1, -10.0))

    def test_shaders(self):
        sh = sprites.parse_shaders(SHADERS)
        self.assertEqual(sh["models/players/a/glow"], {"map": "models/players/a/glow_img", "mode": "add"})
        self.assertEqual(sh["models/players/a/hair"], {"map": "models/players/a/hair.tga", "mode": "alpha"})
        self.assertEqual(sh["models/players/a/plain"], {"map": "models/players/a/plain", "mode": "opaque"})


class Ghoul2(unittest.TestCase):
    def test_weights(self):
        # vertex 0: 1 weight on ref 3; vertex 1: 3 weights on refs 1, 2, 31 with 0.5 (511 + top bits), 0.25
        w0 = 0x3 | (0 << 30)
        raw1, raw2 = 512, 256           # /1023
        # each weight's 2 top bits sit at bit 20 + 2k (TOPBITS_SHIFT 12, then the 0x300 mask)
        w1 = 1 | (2 << 5) | (31 << 10) | (2 << 30) | (((raw1 >> 8) & 3) << 20) | (((raw2 >> 8) & 3) << 22)
        packed = np.array([w0, w1], np.uint32)
        bytes_ = np.array([[0, 0, 0, 0], [raw1 & 255, raw2 & 255, 0, 0]], np.uint8)
        refs, w = sprites.decode_weights(packed, bytes_)
        self.assertEqual(refs[0, 0], 3)
        self.assertAlmostEqual(w[0, 0], 1.0)
        self.assertEqual(list(refs[1, :3]), [1, 2, 31])
        self.assertAlmostEqual(w[1, 0], 512 / 1023)
        self.assertAlmostEqual(w[1, 1], 256 / 1023)
        self.assertAlmostEqual(w[1].sum(), 1.0)

    def test_quat_bone(self):
        # identity rotation, translation (1, -2, 3): stored as (v + 2) * 16383 and (t + 512) * 64
        enc = lambda v: int(round((v + 2) * 16383))       # noqa: E731
        tr = lambda v: int(round((v + 512) * 64))          # noqa: E731
        m = sprites.quat_bones(np.array([[enc(1), enc(0), enc(0), enc(0), tr(1), tr(-2), tr(3)]], np.uint16))[0]
        np.testing.assert_allclose(m[:, :3], np.eye(3), atol=1e-3)
        np.testing.assert_allclose(m[:, 3], [1, -2, 3], atol=1e-3)
        # 90 degrees about z: w = z = sqrt(.5) -> x axis goes to y
        s = math.sqrt(0.5)
        m = sprites.quat_bones(np.array([[enc(s), enc(0), enc(0), enc(s), tr(0), tr(0), tr(0)]], np.uint16))[0]
        np.testing.assert_allclose(m[:, :3] @ [1, 0, 0], [0, 1, 0], atol=1e-3)

    def test_root_matrix_turns_minus_y_forward_into_plus_x(self):
        np.testing.assert_allclose(sprites.ROOT_MATRIX[:, :3] @ [0, -1, 0], [1, 0, 0])


class Layout(unittest.TestCase):
    def test_sample_frames(self):
        self.assertEqual(sprites.sample_frames(100, 26, 0), [100, 103, 106, 109, 113, 116, 119, 122])
        self.assertEqual(sprites.sample_frames(10, 2, 0), [10, 11])
        self.assertEqual(sprites.sample_frames(0, 6, -1), [0, 1, 2, 3, 4, 5])
        self.assertEqual(sprites.sample_frames(0, 41, -1)[-1], 40)
        self.assertEqual(sprites.sample_frames(3625, 41, -1, last_only=True), [3665])

    def test_camera_axes(self):
        d, right, up = sprites.camera_axes()
        np.testing.assert_allclose(right, [math.sqrt(0.5), math.sqrt(0.5), 0], atol=1e-9)
        self.assertAlmostEqual(up[2], math.cos(math.radians(50)))
        self.assertAlmostEqual(float(np.dot(up, d)), 0.0)


if __name__ == "__main__":
    unittest.main()
