#!/usr/bin/env python3
"""Light the compiled map: every lightmap texel gets the light of the project's lamps and ambient light.

Lamps are shadowless point lights with a distance cut-off ("reach"), the ambient light a sky/ground hemisphere,
shading is Lambert, the result is tone mapped (ACES, "exposure") as a screen would show it. The game draws
2 x texture x lightmap, so each texel stores the value that best gives that colour from the texture's dark
texels to its bright ones. Lamps don't cast shadows: keep each lamp's reach inside its room.

First the lightmap coordinates are laid out again (rechart): on merged misc_model surfaces q3map2 squashes
them into lines, which shows as black floors and walls.
"""
import json, math, struct, sys

import numpy as np

sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
from common import hex_lin, lin, screen  # noqa: E402,F401


def lamps(p):
    """-> positions (metres), linear colour x intensity, reach (metres)."""
    rows = p["lights"]["lamps"]
    if not rows:
        return np.zeros((0, 3)), np.zeros((0, 3)), np.ones(0)
    pos = np.array([r[:3] for r in rows], float)
    power = np.array([hex_lin(r[3]) * float(r[4]) for r in rows])
    return pos, power, np.array([float(r[5]) for r in rows])


def light(pts, n, lamp, p):
    """Irradiance at points (metres, z up) with normals n."""
    pos, power, cutoff = lamp
    L = p["lights"]
    sky = L["ambient"]
    up = (0.5 * n[:, 2] + 0.5)[:, None]
    e = (hex_lin(sky["ground"]) * (1 - up) + hex_lin(sky["sky"]) * up) * sky["intensity"]
    if len(pos):
        to = pos[None, :, :] - pts[:, None, :]
        d = np.linalg.norm(to, axis=2)
        near = np.argsort(d, axis=1)[:, :L["nearest"]]
        d = np.take_along_axis(d, near, 1)
        to = np.take_along_axis(to, near[:, :, None], 1)
        facing = np.clip(np.einsum("pli,pi->pl", to, n) / np.maximum(d, 1e-6), 0, 1)
        fall = 1 / np.maximum(d ** L["decay"], 0.01) * np.clip(1 - (d / cutoff[near]) ** 4, 0, 1) ** 2
        e = e + np.einsum("pl,pli->pi", facing * fall, power[near])
    return e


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


def main(bsp, shaders_json, settings):
    u = settings["units_per_metre"]
    info = json.load(open(shaders_json))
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
            corner = v["p"].astype(float)
            n = np.cross(corner[2] - corner[0], corner[1] - corner[0])                 # the side the game draws (clockwise)
            if np.linalg.norm(n) < 1e-9:
                continue
            n /= np.linalg.norm(n)
            at = w @ corner / u
            for key, ins, q in zip(zip([page] * len(x), y.tolist(), x.tolist()), inside.tolist(), at):
                if ins or key not in owner or not owner[key][0]:
                    owner[key] = (ins, q, n, name)
    keys = list(owner)
    pts = np.array([owner[k][1] for k in keys])
    n = np.array([owner[k][2] for k in keys])
    albedo = np.array([info[owner[k][3]]["albedo"] for k in keys])
    ref = np.array([info[owner[k][3]]["ref"] for k in keys])
    add = np.array([info[owner[k][3]]["add"] for k in keys])
    lamp = lamps(settings)
    exposure = settings["lights"]["exposure"]
    out, value = np.zeros((len(keys), 3)), np.zeros((len(keys), 3))
    for a in range(0, len(keys), 8000):
        s = slice(a, a + 8000)
        e = light(pts[s] + n[s] * 0.02, n[s], lamp, settings) / math.pi
        want = screen((albedo[s] * e[:, None, :] + add[s][:, None, :]).reshape(-1, 3), exposure).reshape(-1, 8, 3)
        # the one value that brings 2 x texel x value closest to the wanted colour, dark texels to bright
        value[s] = (want * ref[s]).sum(1) / (2 * np.maximum((ref[s] ** 2).sum(1), 1e-4))
        out[s] = want.mean(1)
    image = np.zeros((pages, 128, 128, 3), np.uint8)
    k = np.array(keys)
    image[k[:, 0], k[:, 1], k[:, 2]] = np.round(np.clip(value, 0, 1) * 255).astype(np.uint8)
    d[lo:lo + pages * 128 * 128 * 3] = image.tobytes()
    open(bsp, "wb").write(d)
    return json.dumps({"texels": len(keys), "pages": pages, "clipped": round(float((value > 1).any(1).mean()), 3),
                      "screen_median": round(float(np.median(out @ [0.2126, 0.7152, 0.0722])) * 255),
                      "surfaces_without_lightmap": left_out, "charts": charts, "max_verts": most})


if __name__ == "__main__":
    import os
    from common import project
    folder, settings = project(sys.argv[1])
    print(main(os.path.join(folder, "build/fs/base/maps", settings["name"] + ".bsp"),
               os.path.join(folder, "build/shaders.json"), settings))
