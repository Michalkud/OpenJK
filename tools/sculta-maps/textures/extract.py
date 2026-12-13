#!/usr/bin/env python3
"""Copies only the textures named in textures.json out of the game archives into tex/."""
import json, os, re
from PIL import Image, ImageChops
from scan import load

os.makedirs("tex", exist_ok=True)
sets = json.load(open("textures.json"))


def save(tid):
    name = re.sub(r"[^a-z0-9]+", "_", tid.lower()) + ".png"
    im = load(tid)
    if max(im.size) > 512:
        im = im.resize((512, 512), Image.LANCZOS)
    im.save("tex/" + name)
    return "tex/" + name, im


for set_name, roles in sets.items():
    for role in roles.values():
        files = []
        for entry in role["tex"]:
            base, im = save(entry[0])
            glow = save(entry[1])[0] if len(entry) > 1 else None
            if role.get("autoglow"):
                # these have no glow layer: light up only the bright, saturated pixels
                _, s, v = im.convert("HSV").split()
                mask = ImageChops.multiply(s.point(lambda p: 255 if p > 140 else 0), v.point(lambda p: 255 if p > 130 else 0))
                glow = base.replace(".png", "_glow.png")
                Image.composite(im, Image.new("RGB", im.size), mask).save(glow)
            files.append([base, glow])
        role["tex"] = files
json.dump(sets, open("tex/manifest.json", "w"))
print({k: sum(len(r["tex"]) for r in v.values()) for k, v in sets.items()})
