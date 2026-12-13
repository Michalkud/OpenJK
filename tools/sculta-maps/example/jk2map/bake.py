#!/usr/bin/env python3
"""Write the browser viewer's "films" lighting into the map's lightmaps.

The viewer lights with shadowless point lamps and a hemisphere fill on Lambert materials, then ACES tone
mapping and a colour grade (look.js, index.html). The same sums are done here for every lightmap texel, over
whatever q3map2 put there. The game draws 2 x texture x lightmap, so a texel holds the value that
fits that best from the texture's dark texels to its bright ones. Left out: the viewer's contact shading, vignette and film grain."""
import json, math, os, re, struct, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
S, K = 0.022, 64 / 1.8 * 1.5                     # as make.py
TUNE = {"lamps": 20, "reach": 1.6, "fill": 8}    # index.html `tune`
DECAY, POOL, EXPOSURE = 1.5, 12, 1.05
SKY, GROUND = 0x5a5f92, 0x1c1412


def lin(c):
    c = np.asarray(c, float)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def srgb(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.0031308, 12.92 * c, 1.055 * c ** (1 / 2.4) - 0.055)


def hex_lin(h):
    return lin([(h >> s & 255) / 255 for s in (16, 8, 0)])


def lamps():
    """-> positions (viewer metres: x, forward, up), linear colour x intensity, cutoff distance."""
    look = open(os.path.join(ROOT, "look.js")).read()
    block = look[look.index("FILM_LAMPS"):look.index("// colour multiplied")]
    rows = re.findall(r"\[(\d+), (\d+), ([\d.]+), 0x([0-9a-f]{6}), ([\d.]+), ([\d.]+)", block)
    pos = np.array([((float(r[0]) - 800) * S, -(float(r[1]) - 1450) * S, float(r[2])) for r in rows])
    power = np.array([hex_lin(int(r[3], 16)) * float(r[4]) * TUNE["lamps"] for r in rows])
    return pos, power, np.array([float(r[5]) * TUNE["reach"] for r in rows])


def screen(linear):
    """Scene-linear light -> what the viewer puts on screen: ACES (three.js), sRGB, the film grade."""
    m_in = np.array([[0.59719, 0.35458, 0.04823], [0.07600, 0.90834, 0.01566], [0.02840, 0.13383, 0.83777]])
    m_out = np.array([[1.60475, -0.53108, -0.07367], [-0.10208, 1.10813, -0.00605], [-0.00327, -0.07276, 1.07602]])
    v = (linear * EXPOSURE / 0.6) @ m_in.T
    v = (v * (v + 0.0245786) - 0.000090537) / (v * (0.983729 * v + 0.4329510) + 0.238081)
    c = srgb(v @ m_out.T)
    lum = (c @ [0.2126, 0.7152, 0.0722])[:, None]

    def step(a, b):
        t = np.clip((lum - a) / (b - a), 0, 1)
        return t * t * (3 - 2 * t)

    c = lum + (c - lum) * 0.86
    c = (np.maximum(c - 0.012, 0) / 0.988) ** 1.14
    c = c + np.array([0.006, 0.004, 0.017]) * (1 - step(0.0, 0.4))
    return c * (1 + step(0.25, 0.9) * (np.array([0.97, 0.99, 1.06]) - 1))


def grime(p):
    """look.js weather(): blotches and dirt near the floor. Only its coarse noise survives a lightmap's texel size."""
    q = np.stack([p[:, 0], p[:, 2], -p[:, 1]], 1)                      # the viewer's axes: y is up

    def h(c):
        return np.modf(np.sin(c @ [12.9898, 78.233, 37.719]) * 43758.5453)[0] % 1

    def noise(x):
        i = np.floor(x)
        f = x - i
        f = f * f * (3 - 2 * f)
        out = 0
        for dx in (0, 1):
            for dy in (0, 1):
                for dz in (0, 1):
                    w = (f[:, 0] if dx else 1 - f[:, 0]) * (f[:, 1] if dy else 1 - f[:, 1]) * (f[:, 2] if dz else 1 - f[:, 2])
                    out = out + w * h(i + [dx, dy, dz])
        return out

    g = noise(q * 1.7) * 0.55 + 0.5 * 0.45
    low = 1 - np.clip(q[:, 1] / 0.7, 0, 1) ** 2 * (3 - 2 * np.clip(q[:, 1] / 0.7, 0, 1))
    return (0.55 + 0.8 * g) * (1 - 0.25 * low)


def light(p, n, lamp):
    """Irradiance at points p (viewer metres, up = z) with normals n."""
    pos, power, cutoff = lamp
    to = pos[None, :, :] - p[:, None, :]
    d = np.linalg.norm(to, axis=2)
    near = np.argsort(d, axis=1)[:, :POOL]                             # the viewer lights with the nearest 12
    d = np.take_along_axis(d, near, 1)
    to = np.take_along_axis(to, near[:, :, None], 1)
    facing = np.clip(np.einsum("pli,pi->pl", to, n) / np.maximum(d, 1e-6), 0, 1)
    fall = 1 / np.maximum(d ** DECAY, 0.01) * np.clip(1 - (d / cutoff[near]) ** 4, 0, 1) ** 2
    e = np.einsum("pl,pli->pi", facing * fall, power[near])
    up = (0.5 * n[:, 2] + 0.5)[:, None]
    return e + (hex_lin(GROUND) * (1 - up) + hex_lin(SKY) * up) * TUNE["fill"]


def texels(tri_uv):
    """Lightmap texels of one triangle -> (x, y, barycentric weights, inside?), with a 1 texel margin."""
    a, b, c = tri_uv
    det = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
    if abs(det) < 1e-9:
        return None
    lo = np.clip(np.floor(tri_uv.min(0) - 1), 0, 127).astype(int)
    hi = np.clip(np.ceil(tri_uv.max(0) + 1), 0, 127).astype(int)
    x, y = np.meshgrid(np.arange(lo[0], hi[0] + 1), np.arange(lo[1], hi[1] + 1))
    x, y = x.ravel(), y.ravel()
    u = ((b[1] - c[1]) * (x + .5 - c[0]) + (c[0] - b[0]) * (y + .5 - c[1])) / det
    v = ((c[1] - a[1]) * (x + .5 - c[0]) + (a[0] - c[0]) * (y + .5 - c[1])) / det
    w = np.stack([u, v, 1 - u - v], 1)
    inside = (w >= -1e-4).all(1)
    clamped = np.clip(w, 0, None)
    clamped /= clamped.sum(1)[:, None]
    at = clamped @ tri_uv
    keep = inside | (np.hypot(at[:, 0] - x - .5, at[:, 1] - y - .5) < 1.5)
    return x[keep], y[keep], clamped[keep], inside[keep]


STEP = 16.0                                      # map units per lightmap texel
VERT = [("p", "<f4", 3), ("st", "<f4", 2), ("lm", "<f4", (4, 2)), ("n", "<f4", 3), ("c", "u1", (4, 4))]


def resize(chart, step):
    size = np.ceil(chart["extent"] / step).astype(int) + 3
    chart.update(step=step, at=chart["flat"] / step + 1.5, w=int(size[0]), h=int(size[1]))


def shelve(mine, x, y, shelf):
    """Place one surface's charts on the page's shelves -> ([(chart, x, y)], new x, y, shelf), or None if full."""
    placed = []
    for c in mine:
        if x + c["w"] > 128:
            x, y, shelf = 0, y + shelf, 0
        if y + c["h"] > 128:
            return None
        placed.append((c, x, y))
        x += c["w"]
        shelf = max(shelf, c["h"])
    return placed, x, y, shelf


def pack(surfaces):
    """A surface has one lightmap page, so all its pieces go on the same one (coarser if they don't fit)."""
    page, x, y, shelf = 0, 0, 0, 0
    for mine in sorted(surfaces, key=lambda m: -max(c["h"] for c in m)):
        mine = sorted(mine, key=lambda c: (-c["h"], -c["w"]))
        got = shelve(mine, x, y, shelf)
        while got is None:
            empty = shelve(mine, 0, 0, 0)
            if empty:
                page, got = page + 1, empty
            else:
                for c in mine:
                    resize(c, c["step"] * 1.3)
        placed, x, y, shelf = got
        for c, cx, cy in placed:
            c["page"], c["x"], c["y"] = page, cx, cy
    return page + 1


def pieces(corners):
    """Triangles of one surface -> groups that lie in one plane and touch (lists of triangle numbers)."""
    parent = list(range(len(corners)))

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    seen = {}
    for i, p in enumerate(corners):
        n = np.cross(p[2] - p[0], p[1] - p[0])
        n /= max(np.linalg.norm(n), 1e-9)
        plane = (*np.round(n, 2), round(float(n @ p[0]) / 2))
        for q in np.round(p, 1):
            key = (plane, *q)
            if key in seen:
                parent[find(i)] = find(seen[key])
            else:
                seen[key] = i
    out = {}
    for i in range(len(corners)):
        out.setdefault(find(i), []).append(i)
    return list(out.values())


def rechart(d):
    """q3map2 squashes the lightmap coordinates of many merged model surfaces into a line. Lay every flat piece
    of every lightmapped surface out afresh, and replace the vertex, index, surface and lightmap data."""
    lump = lambda i: struct.unpack_from("<ii", d, 8 + i * 8)
    vo, vn = lump(10)
    verts = np.frombuffer(bytes(d[vo:vo + vn]), dtype=VERT)
    io_, il = lump(11)
    index = np.frombuffer(bytes(d[io_:io_ + il]), "<i4")
    fo, fn = lump(13)
    charts, surfaces = [], []
    for i in range(fn // 148):
        f = fo + i * 148
        first, count, first_i, count_i = struct.unpack_from("<4i", d, f + 12)
        lit = struct.unpack_from("<i", d, f + 36)[0] >= 0 and count_i >= 3
        tris = first + index[first_i:first_i + count_i].reshape(-1, 3) if lit else None
        mine = []
        if lit:
            corners = verts["p"][tris].astype(float)
            for group in pieces(corners):
                p = corners[group]
                n = np.cross(p[:, 2] - p[:, 0], p[:, 1] - p[:, 0])
                drop = int(np.abs(n).sum(0).argmax())
                axes = [a for a in range(3) if a != drop]
                flat = p[:, :, axes]
                low = flat.reshape(-1, 2).min(0)
                extent = flat.reshape(-1, 2).max(0) - low
                chart = {"tris": group, "flat": flat - low, "extent": extent}
                resize(chart, max(STEP, extent.max() / 124))
                mine.append(chart)
                charts.append(chart)
        surfaces.append((f, first, count, first_i, count_i, tris, mine))
    pages = pack([mine for *_, mine in surfaces if mine])
    new_verts, new_index, total, most = [], [], 0, 0
    for f, first, count, first_i, count_i, tris, mine in surfaces:
        if not mine:
            out = verts[first:first + count].copy()
            idx = index[first_i:first_i + count_i].copy()
        else:
            # vertices are split where two pieces need different lightmap coordinates
            where, rows = {}, []
            idx = np.zeros(count_i, "<i4")
            for c in mine:
                for row, t in enumerate(c["tris"]):
                    for k in range(3):
                        uv = (c["at"][row, k] + (c["x"], c["y"])) / 128
                        key = (int(tris[t][k]), round(float(uv[0]), 5), round(float(uv[1]), 5))
                        if key not in where:
                            where[key] = len(rows)
                            v = verts[tris[t][k]].copy()
                            v["lm"][0] = uv
                            rows.append(v)
                        idx[t * 3 + k] = where[key]
            out = np.array(rows, dtype=verts.dtype)
            struct.pack_into("<i", d, f + 36, mine[0]["page"])
        struct.pack_into("<4i", d, f + 12, total, len(out), sum(len(a) for a in new_index), len(idx))
        new_verts.append(out)
        new_index.append(idx)
        total += len(out)
        most = max(most, len(out))
    assert most < 1000, f"surface with {most} vertices: the game's limit is 1000"
    for slot, data in ((10, np.concatenate(new_verts).tobytes()), (11, np.concatenate(new_index).astype("<i4").tobytes()),
                       (14, bytes(pages * 128 * 128 * 3))):
        d.extend(bytes(-len(d) % 4))
        struct.pack_into("<ii", d, 8 + slot * 8, len(d), len(data))
        d.extend(data)
    return len(charts), pages, most


def main(bsp):
    info = json.load(open(os.path.join(HERE, "build/shaders.json")))
    d = bytearray(open(bsp, "rb").read())
    charts, _, most = rechart(d)
    lump = lambda i: struct.unpack_from("<ii", d, 8 + i * 8)
    so, sn = lump(1)
    names = [bytes(d[so + i * 72:so + i * 72 + 64]).split(b"\0")[0].decode() for i in range(sn // 72)]
    vo, vn = lump(10)
    verts = np.frombuffer(bytes(d[vo:vo + vn]), dtype=VERT)
    io_, il = lump(11)
    index = np.frombuffer(bytes(d[io_:io_ + il]), "<i4")
    fo, fn = lump(13)
    lo, ln = lump(14)
    pages = ln // (128 * 128 * 3)
    owner = {}                                  # texel -> (inside?, position, normal, shader)
    left_out = 0
    for i in range(fn // 148):
        f = fo + i * 148
        shader, _, _, first, _, first_i, count = struct.unpack_from("<7i", d, f)
        page = struct.unpack_from("<i", d, f + 36)[0]
        name = names[shader]
        if name not in info:
            continue
        if page < 0:
            left_out += 1
            continue
        tris = first + index[first_i:first_i + count].reshape(-1, 3)
        for t in tris:
            v = verts[t]
            got = texels(v["lm"][:, 0, :] * 128)
            if got is None:
                continue
            x, y, w, inside = got
            p = v["p"].astype(float)
            n = np.cross(p[2] - p[0], p[1] - p[0])                 # the side the game draws (clockwise)
            if np.linalg.norm(n) < 1e-9:
                continue
            n /= np.linalg.norm(n)
            at = w @ p / K
            for key, ins, q in zip(zip([page] * len(x), y.tolist(), x.tolist()), inside.tolist(), at):
                if ins or key not in owner or not owner[key][0]:
                    owner[key] = (ins, q, n, name)
    keys = list(owner)
    p = np.array([owner[k][1] for k in keys])
    n = np.array([owner[k][2] for k in keys])
    albedo = np.array([info[owner[k][3]]["albedo"] for k in keys])
    ref = np.array([info[owner[k][3]]["ref"] for k in keys])
    add = np.array([info[owner[k][3]]["add"] for k in keys])
    lamp = lamps()
    out, value = np.zeros((len(keys), 3)), np.zeros((len(keys), 3))
    for a in range(0, len(keys), 8000):
        s = slice(a, a + 8000)
        e = light(p[s] + n[s] * 0.02, n[s], lamp) / math.pi * grime(p[s])[:, None]
        want = screen((albedo[s] * e[:, None, :] + add[s][:, None, :]).reshape(-1, 3)).reshape(-1, 8, 3)
        # the one value that brings 2 x texel x value closest to what the viewer shows, dark texels to bright
        value[s] = (want * ref[s]).sum(1) / (2 * np.maximum((ref[s] ** 2).sum(1), 1e-4))
        out[s] = want.mean(1)
    image = np.zeros((pages, 128, 128, 3), np.uint8)
    k = np.array(keys)
    image[k[:, 0], k[:, 1], k[:, 2]] = np.round(np.clip(value, 0, 1) * 255).astype(np.uint8)
    d[lo:lo + pages * 128 * 128 * 3] = image.tobytes()
    open(bsp, "wb").write(d)
    print(json.dumps({"texels": len(keys), "pages": pages, "clipped": round(float((value > 1).any(1).mean()), 3),
                      "screen_median": round(float(np.median(out @ [0.2126, 0.7152, 0.0722])) * 255),
                      "surfaces_without_lightmap": left_out, "charts": charts, "max_verts": most}))


if __name__ == "__main__":
    main(sys.argv[1])
