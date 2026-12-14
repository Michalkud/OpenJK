"""Shared by the jk2-sculta-maps scripts: settings, the game's pk3 files, colour maths.

Two settings files, both JSON:
  machine  ~/.config/jk2-sculta-maps.json (or $JK2MAP_SETTINGS): where the game data, q3map2, Sculta and
           optionally a game to test with are on this computer. `doctor.py` checks it and prints an example.
  project  <project>/jk2map.json: what the level is made of. See the skill's reference.md.
"""
import io, json, math, os, re, sys, zipfile

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
SETTINGS = os.environ.get("JK2MAP_SETTINGS", os.path.expanduser("~/.config/jk2-sculta-maps.json"))
PLAYER_UNITS_PER_M = 64 / 1.8          # the game's player box is 64 units tall (bg_public.h -24..40) = 1.8 m


def machine():
    if not os.path.exists(SETTINGS):
        sys.exit(f"no machine settings at {SETTINGS}: run scripts/doctor.py, it prints what to put there")
    s = json.load(open(SETTINGS))
    s["base"] = os.path.expanduser(s["base"])
    s["q3map2"] = os.path.expanduser(s["q3map2"])
    return s


def project(path):
    """path: the project folder or its jk2map.json -> (folder, settings with defaults)."""
    folder = path if os.path.isdir(path) else os.path.dirname(os.path.abspath(path))
    p = json.load(open(os.path.join(folder, "jk2map.json")))
    p.setdefault("units_per_metre", PLAYER_UNITS_PER_M)
    p.setdefault("parts", [])
    p.setdefault("props", [])
    p.setdefault("use", [])
    p.setdefault("entities", [])
    p.setdefault("spots", {})
    p.setdefault("sky", "skies/space")
    p.setdefault("floor_slab", True)
    p.setdefault("plain", {"wall": "textures/kejim/kej_wall.jpg", "floor": "textures/kejim/floor02.jpg",
                           "metal": "textures/kejim/metal.jpg"})
    light = p.setdefault("lights", {})
    light.setdefault("lamps", [])
    light.setdefault("ambient", {"sky": "#8890a8", "ground": "#2a2622", "intensity": 3.0})
    light.setdefault("exposure", 1.0)
    light.setdefault("decay", 1.5)
    light.setdefault("nearest", 12)
    # lamps and spots may come from files written by plan.py: "lamps": ["build/plan.lamps.json", [x, y, z, ...]]
    lamps = []
    for item in [light["lamps"]] if isinstance(light["lamps"], str) else light["lamps"]:
        if isinstance(item, str):
            file = os.path.join(folder, item)
            lamps += json.load(open(file)) if os.path.exists(file) else []
        else:
            lamps.append(item)
    light["lamps"] = lamps
    spots = {}
    for item in [p["spots"]] if isinstance(p["spots"], (str, dict)) else p["spots"]:
        if isinstance(item, str):
            file = os.path.join(folder, item)
            spots.update(json.load(open(file)) if os.path.exists(file) else {})
        else:
            spots.update(item)
    p["spots"] = spots
    p.setdefault("refs", {})
    return folder, p


class Game:
    """Read access to the game's pk3 files (later pk3s win, as in the game)."""

    def __init__(self, base):
        self.files = {}
        pk3s = sorted(f for f in os.listdir(base) if f.lower().endswith(".pk3"))
        if not pk3s:
            sys.exit(f"no .pk3 files in {base}: 'base' must be the game's GameData/base folder")
        for name in pk3s:
            z = zipfile.ZipFile(os.path.join(base, name))
            for n in z.namelist():
                self.files[n.lower()] = (z, n)

    def read(self, name):
        z, real = self.files[name.lower()]
        return z.read(real)

    def image_name(self, path):
        """'textures/kejim/kej_wall' or '...jpg' -> the file in the pk3s, or None."""
        stem = os.path.splitext(path.lower())[0]
        return next((stem + e for e in (".jpg", ".tga", ".png") if stem + e in self.files), None)

    def image(self, path):
        name = self.image_name(path)
        if not name:
            raise KeyError(f"texture {path} is not in the game's pk3s")
        return Image.open(io.BytesIO(self.read(name))).convert("RGB")


def lin(c):
    c = np.asarray(c, float)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def srgb(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.0031308, 12.92 * c, 1.055 * c ** (1 / 2.4) - 0.055)


def hex_lin(h):
    h = h.lstrip("#")
    return lin([int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)])


def slug(text):
    return re.sub(r"[^a-z0-9]+", "_", text.lower()).strip("_")


def screen(linear, exposure=1.0):
    """Light (linear) -> screen colour: ACES filmic tone mapping (as three.js does it), then sRGB."""
    m_in = np.array([[0.59719, 0.35458, 0.04823], [0.07600, 0.90834, 0.01566], [0.02840, 0.13383, 0.83777]])
    m_out = np.array([[1.60475, -0.53108, -0.07367], [-0.10208, 1.10813, -0.00605], [-0.00327, -0.07276, 1.07602]])
    v = (np.asarray(linear, float) * exposure / 0.6) @ m_in.T
    v = (v * (v + 0.0245786) - 0.000090537) / (v * (0.983729 * v + 0.4329510) + 0.238081)
    return srgb(v @ m_out.T)
