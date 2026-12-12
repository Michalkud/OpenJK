#!/usr/bin/env python3
"""Builds a level's Diablo-like pictures for the dashboard: bspmap.py, the floor bands, then Blender.

  levelview.py kejim_post [--ppu 0.33] [--band all]

Bands come from the bots' waypoints (bot-state/navmaps/<map>.json): waypoint heights split where there is a gap
of more than GAP units; each band is cut off CUT units above its highest waypoint. "all" is the uncut level.
Output: bot-state/levelviews/<map>/{<band>.webp, meta.json}.
"""
import argparse
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(f"{HERE}/../../..")
GAP, CUT = 96, 176
sys.path.insert(0, HERE)


def floor_heights(view):
    """Heights where the level has a lot of walkable floor (upward faces, area-weighted), for levels the bots
    have no waypoints for yet: [z, ...] with one entry per 16-unit bin holding at least 2% of all floor area."""
    import numpy as np
    pos = np.load(f"{view}/src/mesh.npz")["pos"].reshape(-1, 3, 3)
    n = np.cross(pos[:, 1] - pos[:, 0], pos[:, 2] - pos[:, 0])
    area = np.linalg.norm(n, axis=1) / 2
    up = n[:, 2] > 0.8 * np.maximum(2 * area, 1e-6)
    z, a = pos[up, :, 2].mean(1), area[up]
    bins = np.floor(z / 16).astype(int)
    total = a.sum()
    lo, hi = pos[:, :, 2].min(), pos[:, :, 2].max()                    # the sky box's floor and roof are no floors
    return sorted(int(b * 16 + 8) for b in np.unique(bins)
                  if a[bins == b].sum() >= 0.02 * total and lo + 32 < b * 16 + 8 < hi - 32)


def bands(mapname, view):
    path = f"{ROOT}/bot-state/navmaps/{mapname}.json"
    if os.path.exists(path):
        zs = sorted(n[2] for n in json.load(open(path))["nodes"])
    else:
        zs = floor_heights(view)
    if not zs:
        return [{"name": "all", "z0": None, "z1": None, "cut": None, "nodes": 0}]
    groups = [[zs[0]]]
    for z in zs[1:]:
        if z - groups[-1][-1] > GAP:
            groups.append([])
        groups[-1].append(z)
    out = [{"name": f"f{k}", "z0": g[0], "z1": g[-1], "cut": g[-1] + CUT, "nodes": len(g),
            "from": "waypoints" if os.path.exists(path) else "floors"} for k, g in enumerate(groups)]
    return out + [{"name": "all", "z0": None, "z1": None, "cut": None, "nodes": len(zs)}]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("map"); ap.add_argument("--ppu", default="0.33"); ap.add_argument("--band"); ap.add_argument("--tiles", default="1.0", help="sharp tile pixels per unit; 0 = none")
    a = ap.parse_args()
    view = f"{ROOT}/bot-state/levelviews/{a.map}"
    import bspmap
    print(json.dumps(bspmap.export(a.map, f"{view}/src")))
    b = bands(a.map, view)
    json.dump(b, open(f"{view}/src/bands.json", "w"), indent=1)
    print(json.dumps(b))
    cmd = ["nice", "-n", "10", "blender", "-b", "--factory-startup", "-P", f"{HERE}/render.py", "--", view, a.ppu]
    cmd += [a.band or "-", a.tiles]
    subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
