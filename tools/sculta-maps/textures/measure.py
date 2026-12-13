#!/usr/bin/env python3
"""Measures, from the shipped levels, how big textures are on walls and how many triangles a wall uses."""
import json, math, os, re, struct, collections
from scan import jk1, jk2, read, load, ROOT

INTERIOR = ("doom_", "kejim_", "cairn_", "artus_detention")
FLOORS = {"jk2": collections.Counter(), "jk1": collections.Counter()}   # world area facing up
LEVELS = collections.defaultdict(set)


def tri_area(a, b, c):
    u = [b[i] - a[i] for i in range(len(a))]
    v = [c[i] - a[i] for i in range(len(a))]
    if len(a) == 2:
        return abs(u[0] * v[1] - u[1] * v[0]) / 2
    return math.hypot(u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]) / 2


def wmedian(pairs):
    pairs = sorted(pairs)
    half, run = sum(w for _, w in pairs) / 2, 0
    for value, w in pairs:
        run += w
        if run >= half:
            return value


sizes = {}


def size_of(key, fn):
    if key not in sizes:
        try:
            im = fn()
            sizes[key] = im.size if im else None
        except Exception:
            sizes[key] = None
    return sizes[key]


def outcast():
    per_tex, tris, area_total, count = collections.defaultdict(list), [], 0, 0
    images = {os.path.splitext(n)[0]: n for n in jk2}
    z = next(z for z, n in jk2.values() if z.filename.endswith("assets0.pk3"))
    for name in z.namelist():
        base = os.path.basename(name)
        if not (name.startswith("maps/") and name.endswith(".bsp")):
            continue
        d = z.read(name)
        assert d[:4] == b"RBSP", d[:4]
        lump = lambda i: struct.unpack_from("<ii", d, 8 + 8 * i)
        so, sl = lump(1)
        shaders = [d[so + i * 72: so + i * 72 + 64].split(b"\0")[0].decode().lower() for i in range(sl // 72)]
        vo, _ = lump(10)
        io_, _ = lump(11)
        fo, fl = lump(13)
        for s in range(fl // 148):
            shader, _fog, kind, first_v, _nv, first_i, ni = struct.unpack_from("<7i", d, fo + s * 148)
            img = images.get(shaders[shader])
            if kind != 1 or not img:      # flat brush faces only
                continue
            size = size_of("jk2:" + img, lambda: load("jk2:" + img))
            idx = struct.unpack_from(f"<{ni}i", d, io_ + first_i * 4)
            for t in range(0, ni, 3):
                v = [struct.unpack_from("<5f", d, vo + (first_v + idx[t + k]) * 80) for k in range(3)]
                wa = tri_area(*[p[:3] for p in v])
                ua = tri_area(*[p[3:] for p in v])
                if wa < 1 or ua <= 0 or not size:
                    continue
                per_tex["jk2:" + img].append((math.sqrt(ua * size[0] * size[1] / wa), wa))
                LEVELS["jk2:" + img].add(base[:-4])
                if struct.unpack_from("<f", d, vo + (first_v + idx[t]) * 80 + 60)[0] > 0.95 and base.startswith(INTERIOR):
                    FLOORS["jk2"]["jk2:" + img] += wa
                area_total += wa
                count += 1
    return per_tex, count, area_total


def knight():
    per_tex, area_total, count = collections.defaultdict(list), 0, 0
    mats = {os.path.basename(n): n for n in jk1 if n.endswith(".mat")}
    for name, entry in sorted(jk1.items()):
        if not name.endswith(".jkl"):
            continue
        text = read(entry).decode("latin1").lower().replace("\r", "")
        try:
            table = text[text.index("world materials"):]
            names = [m.group(1) for m in re.finditer(r"^\s*\d+:\s+([\w\-]+\.mat)", table[:table.index("end")], re.M)]
            geo = text[text.index("section: georesource"):]
            vert = lambda head, n: {int(m.group(1)): tuple(map(float, m.group(2).split()[:n])) for m in re.finditer(
                r"^\s*(\d+):\s+([-\d.e \t]+)$", geo[geo.index(head):].split("\n\n")[0], re.M)}
            V, T = vert("world vertices", 3), vert("world texture vertices", 2)
            surf = geo[geo.index("world surfaces"):]
        except ValueError:
            continue
        for line in surf.split("\n")[1:]:
            f = line.split()
            if len(f) < 13 or not f[0].endswith(":") or not all("," in p for p in f[10:13]):
                continue
            mat, n = int(f[1]), int(f[9])
            if not 0 <= mat < len(names) or names[mat] not in mats:
                continue
            key = "jk1:" + mats[names[mat]]
            size = size_of(key, lambda: load(key))
            pts = [tuple(map(int, p.split(","))) for p in f[10:10 + n]]
            if not size or any(t < 0 or v not in V or t not in T for v, t in pts):
                continue
            for i in range(1, n - 1):
                tri = (pts[0], pts[i], pts[i + 1])
                wa = tri_area(*[V[v] for v, _ in tri])
                ua = tri_area(*[T[t] for _, t in tri])      # JK stores texture vertices in texels
                if wa > 1e-6 and ua > 0:
                    per_tex[key].append((math.sqrt(ua / wa), wa))
                    LEVELS[key].add(os.path.basename(name)[:-4])
                    a, b, c = (V[v] for v, _ in tri)
                    nx = (b[1] - a[1]) * (c[2] - a[2]) - (b[2] - a[2]) * (c[1] - a[1])
                    ny = (b[2] - a[2]) * (c[0] - a[0]) - (b[0] - a[0]) * (c[2] - a[2])
                    nz = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])
                    if nz / (math.hypot(nx, ny, nz) or 1) > 0.95:
                        FLOORS["jk1"][key] += wa
                    area_total += wa
                    count += 1
    return per_tex, count, area_total


def templates():
    for n, e in jk1.items():
        if n.endswith("master.tpl"):
            for line in read(e).decode("latin1").splitlines():
                if re.match(r"\s*(walkplayer|_player|_humanplayer|_actor|_humanactor)\s", line, re.I):
                    print("  tpl:", line.strip()[:260])


if __name__ == "__main__":
    out = {}
    # metres per game unit: Outcast's player box is 64 units tall (bg_public.h: -24..40) = 1.8 m; JK units are 10 m
    for set_name, fn, units_per_m in (("outcast", outcast, 64 / 1.8), ("jediknight", knight, 0.1)):
        per_tex, count, area = fn()
        overall = wmedian([(d, w) for v in per_tex.values() for d, w in v]) * units_per_m
        tex = {}
        for k, v in per_tex.items():
            tex[k] = round(wmedian(v) * units_per_m, 1)
        out[set_name] = {"texels_per_metre": round(overall, 1), "tris_per_m2": round(count / (area / units_per_m ** 2), 3),
                         "per_texture": tex}
        print(set_name, "median texels/m", out[set_name]["texels_per_metre"], "tris/m2", out[set_name]["tris_per_m2"],
              "textures seen", len(tex))
    templates()
    json.dump(out, open("build/density.json", "w"), indent=1)
    idx = {b: int(a) for a, b, c, d in list(__import__("csv").reader(open("build/textures.csv")))[1:]}
    for game, prefix in (("outcast", "jk2"), ("jediknight", "jk1")):
        print(game, "most used floor textures (index, name, texels/m, pixels, levels):")
        for t, _ in FLOORS[prefix].most_common(40):
            print("  ", idx.get(t), t.split("/", 1)[1], out[game]["per_texture"][t], load(t).size, len(LEVELS[t]))
