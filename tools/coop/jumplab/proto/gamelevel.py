"""A Jedi Outcast level (its BSP's solid brushes) for the jump lab: the brushes as convex solids, and the surfaces
a player can stand on (flat enough, with room for the player box above).

  python3.11 gamelevel.py kejim_post [out.json]

Reads maps/<map>.bsp from the game's pk3s (JK2_BASE, default ~/jedi-coop/xhn11-run/base). The output stays local
(the geometry is the game's): out.json defaults to ~/jedi-coop/jumplab/gamelevels/<map>.json.
"""
import glob
import json
import math
import os
import struct
import sys
import zipfile

BASE = os.environ.get("JK2_BASE", os.path.expanduser("~/jedi-coop/xhn11-run/base"))
SOLID = 0x1 | 0x10            # CONTENTS_SOLID | CONTENTS_PLAYERCLIP (codeJK2/game/surfaceflags.h)
WALK_NZ = 0.7                 # MIN_WALK_NORMAL (bg_local.h): steeper is a slope you slide off
PLAYER_H = 64                 # the player box: feet to head
EPS = 0.01


def read_file(name):
    for pk3 in sorted(glob.glob(f"{BASE}/assets*.pk3"), reverse=True):
        with zipfile.ZipFile(pk3) as z:
            lower = {n.lower(): n for n in z.namelist()}
            if name.lower() in lower:
                return z.read(lower[name.lower()])
    raise FileNotFoundError(name)


def load(mapname):
    d = read_file(f"maps/{mapname}.bsp")
    ident = d[:4]
    L = [struct.unpack_from("<ii", d, 8 + 8 * i) for i in range(17)]

    def lump(i, fmt):
        o, n = L[i]
        sz = struct.calcsize(fmt)
        return [struct.unpack_from(fmt, d, o + k * sz) for k in range(n // sz)]
    shaders = lump(1, "<64sii")
    planes = lump(2, "<4f")
    models = lump(7, "<6f4i")
    brushes = lump(8, "<3i")
    sides = lump(9, "<3i" if ident == b"RBSP" else "<2i")
    _, _, _, _, _, _, _, _, fb, nb = models[0]          # the world (doors, lifts and movers are other models)
    out = []
    for bi in range(fb, fb + nb):
        fs, ns, sh = brushes[bi]
        if not shaders[sh][2] & SOLID:
            continue
        out.append([planes[sides[fs + k][0]] for k in range(ns)])
    return out


def clip(poly, pl):
    """the part of a convex polygon on the inside (n.p - d <= 0) of a plane"""
    n, dd = pl[:3], pl[3]
    out = []
    for i, a in enumerate(poly):
        b = poly[(i + 1) % len(poly)]
        da = n[0] * a[0] + n[1] * a[1] + n[2] * a[2] - dd
        db = n[0] * b[0] + n[1] * b[1] + n[2] * b[2] - dd
        if da <= EPS:
            out.append(a)
        if (da < -EPS and db > EPS) or (da > EPS and db < -EPS):
            t = da / (da - db)
            out.append(tuple(a[k] + t * (b[k] - a[k]) for k in range(3)))
    return out


def brush_faces(pls):
    """the convex solid's faces: each plane's huge square clipped by every other plane"""
    faces = []
    for i, pl in enumerate(pls):
        n = pl[:3]
        c = tuple(n[k] * pl[3] for k in range(3))
        up = (0, 0, 1) if abs(n[2]) < 0.9 else (1, 0, 0)
        u = (n[1] * up[2] - n[2] * up[1], n[2] * up[0] - n[0] * up[2], n[0] * up[1] - n[1] * up[0])
        ul = math.sqrt(sum(x * x for x in u))
        u = tuple(x / ul for x in u)
        v = (n[1] * u[2] - n[2] * u[1], n[2] * u[0] - n[0] * u[2], n[0] * u[1] - n[1] * u[0])
        R = 65536
        poly = [tuple(c[k] + s * u[k] * R + t * v[k] * R for k in range(3)) for s, t in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
        for j, other in enumerate(pls):
            if j != i and poly:
                poly = clip(poly, other)
        if len(poly) >= 3:
            faces.append((n, poly))
    return faces


def inside(pls, p, pad=0.0):
    return all(pl[0] * p[0] + pl[1] * p[1] + pl[2] * p[2] - pl[3] < -pad for pl in pls)


def build(mapname, keep_planes=False):
    """keep_planes: the solids keep their planes [nx, ny, nz, d] (inside: n.p < d), for gamesim.py"""
    raw = load(mapname)
    solids, tops = [], []
    for pls in raw:
        faces = brush_faces(pls)
        if not faces:
            continue
        pts = [p for _, f in faces for p in f]
        lo = [min(p[k] for p in pts) for k in range(3)]
        hi = [max(p[k] for p in pts) for k in range(3)]
        if min(hi[k] - lo[k] for k in range(3)) < 0.5:
            continue
        axial = len(pls) == 6 and all(sorted(abs(x) for x in pl[:3])[2] > 0.999 for pl in pls)
        solids.append({"lo": lo, "hi": hi, "axial": axial, "planes": [list(pl) for pl in pls],
                       "faces": [[[round(c, 2) for c in p] for p in f] for _, f in faces]})
        for n, f in faces:
            if n[2] >= WALK_NZ:
                tops.append({"n": list(n), "poly": f, "brush": len(solids) - 1})
    # a top is walkable where the player box fits on it: sample it and drop the points inside another solid
    index = {}
    CELL = 256
    for si, s in enumerate(solids):
        for cx in range(int(s["lo"][0] // CELL), int(s["hi"][0] // CELL) + 1):
            for cy in range(int(s["lo"][1] // CELL), int(s["hi"][1] // CELL) + 1):
                index.setdefault((cx, cy), []).append(si)

    def blocked(p, own):
        for si in index.get((int(p[0] // CELL), int(p[1] // CELL)), []):
            if si == own:
                continue
            s = solids[si]
            if s["lo"][2] > p[2] + PLAYER_H or s["hi"][2] < p[2] + 1:
                continue
            for dz in (2, 24, 48, 62):
                q = (p[0], p[1], p[2] + dz)
                if s["lo"][0] <= q[0] <= s["hi"][0] and s["lo"][1] <= q[1] <= s["hi"][1] and inside(s["planes"], q):
                    return True
        return False
    walk = []
    for t in tops:
        f = t["poly"]
        cx = sum(p[0] for p in f) / len(f)
        cy = sum(p[1] for p in f) / len(f)
        cz = sum(p[2] for p in f) / len(f)
        area = 0.0
        for i in range(1, len(f) - 1):
            a, b, c = f[0], f[i], f[i + 1]
            ux, uy, vx, vy = b[0] - a[0], b[1] - a[1], c[0] - a[0], c[1] - a[1]
            area += abs(ux * vy - uy * vx) / 2
        if area < 16 * 16:
            continue
        samples = [(cx, cy, cz)] + [((p[0] * 3 + cx) / 4, (p[1] * 3 + cy) / 4, (p[2] * 3 + cz) / 4) for p in f]
        free = [not blocked(p, t["brush"]) for p in samples]
        if not any(free):
            continue
        walk.append({"poly": [[round(c, 2) for c in p] for p in f], "n": [round(x, 3) for x in t["n"]],
                     "area": round(area), "z": round(cz, 1), "partly": not all(free)})
    allp = [p for s in solids for p in (s["lo"], s["hi"])]
    keys = ("lo", "hi", "axial", "faces") + (("planes",) if keep_planes else ())
    return {"map": mapname, "solids": [{k: s[k] for k in keys} for s in solids],
            "walk": walk, "bounds": [[min(p[k] for p in allp) for k in range(3)], [max(p[k] for p in allp) for k in range(3)]],
            "stats": {"brushes": len(solids), "axial": sum(1 for s in solids if s["axial"]), "walkable": len(walk)}}


if __name__ == "__main__":
    name = sys.argv[1] if len(sys.argv) > 1 else "kejim_post"
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.expanduser(f"~/jedi-coop/jumplab/gamelevels/{name}.json")
    lev = build(name)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w") as f:
        json.dump(lev, f, separators=(",", ":"))
    print(name, lev["stats"], "->", out, f"{os.path.getsize(out) // 1024} KB")
