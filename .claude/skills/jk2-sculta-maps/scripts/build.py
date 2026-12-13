#!/usr/bin/env python3
"""Sculta model -> playable Jedi Outcast map: build/zz_<name>.pk3 holding maps/<name>.bsp and its shaders.

  build.py <project> [--no-sculta]

Steps: run each part's generator, `sculta eval` it to a GLB, write build/fs/base/maps/<name>.map (the GLBs as
misc_model meshes with game textures, invisible clip brushes for collision, entities), compile it with q3map2
(bsp, vis, light), light it with bake.py, and pack the pk3. Settings: <project>/jk2map.json (reference.md).
"""
import collections, hashlib, json, math, os, re, shutil, struct, subprocess, sys, zipfile

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bake  # noqa: E402
import props as md3  # noqa: E402
from common import (Game, PLAYER_UNITS_PER_M, hex_lin, machine, project, screen, slug, srgb)  # noqa: E402


# ---------------------------------------------------------------- vectors
def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def mul(a, k): return (a[0] * k, a[1] * k, a[2] * k)
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def unit(a):
    n = math.sqrt(dot(a, a))
    return mul(a, 1 / n) if n > 1e-12 else (0.0, 0.0, 0.0)


# ---------------------------------------------------------------- GLB
def read_glb(path):
    """-> [(material, [triangle])], triangles in the GLB's own Y-up metres."""
    d = open(path, "rb").read()
    n = struct.unpack_from("<I", d, 12)[0]
    j = json.loads(d[20:20 + n])
    binary = d[28 + n:]

    def accessor(i):
        a = j["accessors"][i]
        v = j["bufferViews"][a["bufferView"]]
        code, size = {5126: ("f", 4), 5125: ("I", 4), 5123: ("H", 2), 5121: ("B", 1)}[a["componentType"]]
        k = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
        off = v.get("byteOffset", 0) + a.get("byteOffset", 0)
        stride = v.get("byteStride") or k * size
        return [struct.unpack_from("<" + code * k, binary, off + s * stride) for s in range(a["count"])]

    def node_matrix(node):
        if "matrix" in node:
            m = node["matrix"]
            return [[m[c * 4 + r] for c in range(4)] for r in range(4)]
        x, y, z, w = node.get("rotation", [0, 0, 0, 1])
        s = node.get("scale", [1, 1, 1])
        t = node.get("translation", [0, 0, 0])
        r = [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
             [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
             [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]
        return [[r[i][0] * s[0], r[i][1] * s[1], r[i][2] * s[2], t[i]] for i in range(3)] + [[0, 0, 0, 1]]

    out = []

    def walk(i, parent):
        node = j["nodes"][i]
        local = node_matrix(node)
        m = [[sum(parent[r][k] * local[k][c] for k in range(4)) for c in range(4)] for r in range(4)]
        if "mesh" in node:
            for p in j["meshes"][node["mesh"]]["primitives"]:
                pos = [tuple(m[r][0] * q[0] + m[r][1] * q[1] + m[r][2] * q[2] + m[r][3] for r in range(3))
                       for q in accessor(p["attributes"]["POSITION"])]
                idx = [t[0] for t in accessor(p["indices"])] if "indices" in p else range(len(pos))
                out.append((j["materials"][p["material"]], [(pos[idx[a]], pos[idx[a + 1]], pos[idx[a + 2]])
                                                             for a in range(0, len(idx), 3)]))
        for c in node.get("children", []):
            walk(c, m)

    identity = [[int(r == c) for c in range(4)] for r in range(4)]
    for i in j["scenes"][0]["nodes"]:
        walk(i, identity)
    return out


def level_uv(tris, size):
    """A planar projection per triangle, centred on the slot's mesh (Y-up metres): on walls the texture's
    width runs across and its height up; on floors and ceilings its width along x, its height along Sculta y."""
    pts = [p for t in tris for p in t]
    centre = tuple((min(p[i] for p in pts) + max(p[i] for p in pts)) / 2 for i in range(3))
    out = []
    for t in tris:
        n = unit(cross(sub(t[1], t[0]), sub(t[2], t[0])))
        up = (0, 0, -1) if abs(n[1]) > 0.95 else (0, 1, 0)
        up = unit(sub(up, mul(n, dot(up, n))))
        right = cross(up, n)
        out.append([(dot(sub(p, centre), right) / size[0] + 0.5, dot(sub(p, centre), up) / size[1] + 0.5) for p in t])
    return out


# ---------------------------------------------------------------- shaders
class Shaders:
    """The map's own shaders (textures/<map name>/...) and, for bake.py, how each one is lit."""

    LIT = "    {\n        map $lightmap\n        rgbGen identity\n    }\n"
    # 2 x texture x lightmap: bake.py stores half of what it wants, so a surface can be lit past its texture
    MODULATE = "        blendFunc GL_DST_COLOR GL_SRC_COLOR\n"

    def __init__(self, name, game, exposure):
        self.name, self.game, self.exposure = name, game, exposure
        self.text, self.info, self.cache = {}, {}, {}

    def samples(self, path):
        """A game texture as 8 colours, darkest eighth to brightest, linear."""
        if path not in self.cache:
            rgb = bake.lin(np.asarray(self.game.image(path), float) / 255).reshape(-1, 3)
            rgb = rgb[np.argsort(rgb @ [0.2126, 0.7152, 0.0722], kind="stable")]
            self.cache[path] = np.array([part.mean(0) for part in np.array_split(rgb, 8)])
        return self.cache[path]

    def add(self, kind, label, stages, editor, albedo=None, ref=None, glow=(0, 0, 0)):
        label = f"{kind}_{label}"
        room = 63 - len(f"textures/{self.name}/")
        if len(label) > room:                                    # the game drops longer shader names
            label = label[:room - 7] + "_" + hashlib.md5(label.encode()).hexdigest()[:6]
        full = f"textures/{self.name}/{label}"
        self.text[full] = f"{full}\n{{\n    qer_editorimage {editor}\n{stages}}}\n"
        if albedo is not None:
            self.info[full] = {"albedo": np.asarray(albedo).tolist(), "ref": np.asarray(ref).tolist(),
                               "add": [float(v) for v in glow]}
        return full

    @staticmethod
    def tag(*values):
        return hashlib.md5(repr([np.round(np.asarray(v, float), 4).tolist() for v in values]).encode()).hexdigest()[:6]

    def textured(self, path, tint="#ffffff", glow_map=None, glow=(0, 0, 0)):
        stages = self.LIT + f"    {{\n        map {path}\n{self.MODULATE}    }}\n"
        if glow_map:
            stages += f"    {{\n        map {glow_map}\n        blendFunc GL_ONE GL_ONE\n        glow\n    }}\n"
        texture = self.samples(path)
        albedo = texture * hex_lin(tint)
        label = slug(os.path.splitext(path)[0].replace("textures/", ""))
        return self.add("t", f"{label}_{self.tag(albedo, glow)}", stages, os.path.splitext(path)[0],
                        albedo, srgb(texture), glow)

    def plain(self, path, albedo):
        """A colour from the model over a game panel, which keeps its seams."""
        texture = self.samples(path)
        mean = texture.mean(0)
        image, lit = path, texture / mean * albedo
        if max(a / m for a, m in zip(albedo, mean)) > 3:        # too light for the panel: plain white
            image, texture, lit = "$whiteimage", np.ones((8, 3)), np.tile(albedo, (8, 1))
        return self.add("f", self.tag(albedo, texture), self.LIT + f"    {{\n        map {image}\n{self.MODULATE}    }}\n",
                        os.path.splitext(path)[0], lit, srgb(texture))

    def lamp(self, rgb):
        name = self.add("g", "".join(f"{int(c * 255):02x}" for c in rgb),
                        "    surfaceparm nomarks\n    q3map_nolightmap\n"
                        "    {\n        map $whiteimage\n        rgbGen const ( %.3f %.3f %.3f )\n        glow\n    }\n"
                        % tuple(rgb), "textures/kejim/flatwhite")
        return name

    def write(self, path):
        open(path, "w").write("".join(self.text.values()))


# ---------------------------------------------------------------- collision
def components(tris):
    """Split a triangle soup into pieces that share vertices."""
    parent = {}

    def find(a):
        while parent.setdefault(a, a) != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a

    keys = [[tuple(round(v, 2) for v in p) for p in t] for t in tris]
    for k in keys:
        a = find(k[0])
        for p in k[1:]:
            parent[find(p)] = a
    groups = collections.defaultdict(list)
    for t, k in zip(tris, keys):
        groups[find(k[0])].append(t)
    return list(groups.values())


def brush_text(faces, shader="system/clip"):
    """faces: [(outward normal, three points)] of a convex solid."""
    lines = []
    for n, (a, b, c) in faces:
        if dot(cross(sub(c, a), sub(b, a)), n) < 0:
            b, c = c, b
        pts = " ".join("( %.3f %.3f %.3f )" % p for p in (a, b, c))
        lines.append(f"{pts} {shader} 0 0 0 0.5 0.5 0 0 0")
    return "{\n" + "\n".join(lines) + "\n}\n"


def area(t):
    c = cross(sub(t[1], t[0]), sub(t[2], t[0]))
    return math.sqrt(dot(c, c)) / 2


def box_faces(lo, hi):
    faces = []
    for axis in range(3):
        for sign, at in ((-1, lo), (1, hi)):
            n = tuple(sign if i == axis else 0 for i in range(3))
            u, v = [i for i in range(3) if i != axis]
            a = list(lo)
            a[axis] = at[axis]
            b, c = list(a), list(a)
            b[u], c[v] = hi[u], hi[v]
            faces.append((n, (tuple(a), tuple(b), tuple(c))))
    return faces


def box_brush(lo, hi, shader="system/clip"):
    return brush_text(box_faces(lo, hi), shader)


def clip_brushes(tris, floor, u):
    """Collision for one connected piece (map units) -> (brushes, triangles left for voxels). Small trim, plates
    lying on the floor and fittings high up are left out so the player doesn't snag on them."""
    pts = [p for t in tris for p in t]
    lo = [min(p[i] for p in pts) for i in range(3)]
    hi = [max(p[i] for p in pts) for i in range(3)]
    ext = [h - l for h, l in zip(hi, lo)]
    if max(ext) < 7 or sorted(ext)[1] < 3:
        return [], []
    if floor + 2 < hi[2] <= floor + 0.22 * u and ext[2] < 0.22 * u:          # plates on the deck
        return [], []
    planes = []
    for t in sorted(tris, key=area, reverse=True):
        n = unit(cross(sub(t[1], t[0]), sub(t[2], t[0])))
        if n == (0.0, 0.0, 0.0):
            continue
        d = dot(n, t[0])
        if not any(dot(n, m) > 0.9995 and abs(d - e) < 0.05 for m, e, _ in planes):
            planes.append((n, d, t))
    if len(planes) >= 4 and all(dot(n, p) <= d + 0.15 for n, d, _ in planes for p in pts):
        if len(planes) <= 30:
            return [brush_text([(n, t) for n, _, t in planes])], []
        keep = [(n, t) for n, _, t in planes[:24] if max(abs(v) for v in n) < 0.9995]   # rounded: closed by its box
        return [brush_text(keep + box_faces(lo, hi))], []
    if max(ext) < 24:
        return [box_brush(lo, hi)], []
    return [], tris


def voxel_boxes(tris, cell=4.0):
    """Non-convex pieces -> boxes: mark the cells the triangles pass through, then merge runs of them."""
    cells = set()
    for a, b, c in tris:
        steps = int(max(math.dist(a, b), math.dist(b, c), math.dist(c, a)) / (cell * 0.45)) + 1
        for i in range(steps + 1):
            for j in range(steps + 1 - i):
                p = add(a, add(mul(sub(b, a), i / steps), mul(sub(c, a), j / steps)))
                cells.add(tuple(math.floor(x / cell) for x in p))
    out = []
    while cells:
        x, y, z = start = min(cells)
        x1 = x
        while (x1 + 1, y, z) in cells:
            x1 += 1
        y1 = y
        while all((i, y1 + 1, z) in cells for i in range(x, x1 + 1)):
            y1 += 1
        z1 = z
        while all((i, j, z1 + 1) in cells for i in range(x, x1 + 1) for j in range(y, y1 + 1)):
            z1 += 1
        cells -= {(i, j, k) for i in range(x, x1 + 1) for j in range(y, y1 + 1) for k in range(z, z1 + 1)}
        out.append(box_brush([v * cell for v in start], [(x1 + 1) * cell, (y1 + 1) * cell, (z1 + 1) * cell]))
    return out


def boxes_of(brushes):
    out = []
    for b in brushes:
        pts = [tuple(map(float, m.split())) for m in re.findall(r"\( ([^()]+) \)", b)]
        out.append(([min(p[i] for p in pts) for i in range(3)], [max(p[i] for p in pts) for i in range(3)]))
    return out


def free_spot(near, floor, boxes, step=4, reach=200):
    """The nearest place to `near` (map units) where the player (32 x 32 x 64 and a margin) stands clear of every
    brush on a floor at `floor`. Things under the player's 18-unit step don't count."""
    for r in range(0, reach, step):
        ring = [(dx, dy) for dx in range(-r, r + 1, step) for dy in range(-r, r + 1, step) if max(abs(dx), abs(dy)) == r]
        for dx, dy in sorted(ring or [(0, 0)], key=lambda d: math.hypot(*d)):
            x, y = near[0] + dx, near[1] + dy
            if not any(a[0] < x + 18 and b[0] > x - 18 and a[1] < y + 18 and b[1] > y - 18 and
                       a[2] < floor + 70 and b[2] > floor + 18 for a, b in boxes):
                return (x, y)
    sys.exit(f"no free spot for the player within {reach} units of {near}: move it in jk2map.json")


# ---------------------------------------------------------------- the map
def entity(keys, brushes=""):
    return "{\n" + "".join(f'"{k}" "{v}"\n' for k, v in keys.items()) + brushes + "}\n"


def origin(p):
    return "%.0f %.0f %.0f" % tuple(p)


def write_obj(path, meshes):
    """OBJ is Y-up to q3map2's loader: map (x, y, z) is written (x, z, -y)."""
    obj, mtl, n = [f"mtllib {os.path.basename(path)[:-4]}.mtl"], [], 0
    for i, (name, faces) in enumerate(sorted(meshes.items())):
        mtl.append(f"newmtl {name}\nKd 1 1 1\n")
        obj.append(f"o m{i}\nusemtl {name}")
        for tri, uv in faces:
            for (x, y, z), (s, t) in zip(tri, uv):
                obj.append("v %.3f %.3f %.3f\nvt %.4f %.4f" % (x, z, -y, s, t))
            obj.append("f %d/%d %d/%d %d/%d" % (n + 1, n + 1, n + 2, n + 2, n + 3, n + 3))
            n += 3
    open(path, "w").write("\n".join(obj) + "\n")
    open(path[:-4] + ".mtl", "w").write("".join(mtl))


def make_map(folder, p, game):
    name, u = p["name"], p["units_per_metre"]
    fs = os.path.join(folder, "build/fs/base")
    for d in ("maps", f"models/{name}", "shaders"):
        os.makedirs(os.path.join(fs, d), exist_ok=True)
    density_path = os.path.join(folder, "build/density.json")
    density = json.load(open(density_path)) if os.path.exists(density_path) else {"texels_per_metre": 142,
                                                                                    "per_texture": {}}
    to_model = PLAYER_UNITS_PER_M / u            # game metres (manifest sizes) -> model metres

    def plain_size(path):
        w, h = game.image(path).size
        d = density["per_texture"].get(game.image_name(path)) or density["texels_per_metre"]
        return [w / d * to_model, h / d * to_model]

    sh = Shaders(name, game, p["lights"]["exposure"])
    plain = {k: game.image_name(v) for k, v in p["plain"].items()}
    clips, ents, everything, floor = [], [], [], 0.0
    for part in p["parts"]:
        glb = os.path.join(folder, part["glb"])
        manifest_path = os.path.join(folder, part.get("textures", ""))
        manifest = json.load(open(manifest_path)) if part.get("textures") and os.path.exists(manifest_path) else {}
        ox, oy, oz = part.get("at", [0, 0, 0])
        yaw = math.radians(part.get("yaw", 0))
        c, s = math.cos(yaw), math.sin(yaw)
        meshes, solids = collections.defaultdict(list), []
        for material, tris in read_glb(glb):
            slot = material.get("name", "")
            spec = manifest.get(slot)
            pbr = material.get("pbrMetallicRoughness", {})
            colour = pbr.get("baseColorFactor", [1, 1, 1, 1])[:3]               # linear
            glow = material.get("emissiveFactor", [0, 0, 0])
            # GLB (x, up, -forward) -> Sculta (x, forward, up) metres -> placed -> map units
            placed = []
            for t in tris:
                q = []
                for x, y, z in t:
                    x, y, z = x, -z, y
                    q.append(((x * c - y * s + ox) * u, (x * s + y * c + oy) * u, (z + oz) * u))
                placed.append(tuple(q))
            if spec:
                own = [v * 0.75 for v in glow] if max(glow) > 0 and not spec.get("glow") else (0, 0, 0)
                shader = sh.textured(spec["texture"], spec.get("tint", "#ffffff"), spec.get("glow"), own)
                meshes[shader] += list(zip(placed, level_uv(tris, [v * to_model for v in spec["size"]])))
            elif max(glow) > 0:
                meshes[sh.lamp([min(1.0, float(v)) for v in screen(
                    np.array([colour]) * 0.75 + 0.02, p["lights"]["exposure"])[0]])] += \
                    [(t, [(0, 0)] * 3) for t in placed]
            else:
                uvs = {k: level_uv(tris, plain_size(v)) for k, v in plain.items()}
                for i, tri in enumerate(tris):
                    n = cross(sub(tri[1], tri[0]), sub(tri[2], tri[0]))
                    twice = math.sqrt(dot(n, n))
                    kind = "metal" if twice < 0.3 / to_model ** 2 else ("floor" if abs(n[1]) > 0.7 * twice else "wall")
                    meshes[sh.plain(plain[kind], colour)].append((placed[i], uvs[kind][i]))
            solids += placed
        if part.get("clip", True):
            loose = []
            for piece in components(solids):
                brushes, rest = clip_brushes(piece, floor, u)
                clips += brushes
                loose += rest
            clips += voxel_boxes(loose)
        label = slug(os.path.splitext(os.path.basename(part["glb"]))[0])
        write_obj(os.path.join(fs, f"models/{name}/{label}.obj"), meshes)
        everything += [q for faces in meshes.values() for t, _ in faces for q in t]
        ents.append(entity({"classname": "misc_model", "model": f"models/{name}/{label}.obj",
                            "origin": "0 0 0", "spawnflags": "4"}))
    if p["props"]:
        meshes = collections.defaultdict(list)
        for prop in p["props"]:
            add_prop(game, sh, prop, u, meshes, clips)
        write_obj(os.path.join(fs, f"models/{name}/props.obj"), meshes)
        everything += [q for faces in meshes.values() for t, _ in faces for q in t]
        ents.append(entity({"classname": "misc_model", "model": f"models/{name}/props.obj",
                            "origin": "0 0 0", "spawnflags": "4"}))
    if not everything:
        sys.exit("nothing to build: jk2map.json has no parts with geometry")

    lo = [min(q[i] for q in everything) for i in range(3)]
    hi = [max(q[i] for q in everything) for i in range(3)]
    if p["floor_slab"]:                         # nothing falls out through a gap in the floor
        clips.append(box_brush((lo[0], lo[1], lo[2] - 24), (hi[0], hi[1], lo[2] - 1)))
    boxes = boxes_of(clips)

    def spot(at_m):
        x, y = free_spot((at_m[0] * u, at_m[1] * u), at_m[2] * u if len(at_m) > 2 else 0, boxes)
        return (x, y, (at_m[2] * u if len(at_m) > 2 else 0))

    start = spot(p["start"]["at"])
    placed_spots = {"start": start}
    ents.append(entity({"classname": "info_player_start", "origin": origin((start[0], start[1], start[2] + 26)),
                        "angle": "%.0f" % p["start"].get("yaw", 0)}))
    for i, use in enumerate(p["use"]):          # press the use key here -> taken there (both co-op players)
        at, to = spot(use["at"]), spot(use["to"])
        half = use.get("size", 0.9) * u / 2
        trigger = box_brush((at[0] - half, at[1] - half, at[2] + 4), (at[0] + half, at[1] + half, at[2] + 64),
                            "system/trigger")
        ents.append(entity({"classname": "trigger_multiple", "spawnflags": "4", "wait": "1", "target": f"use{i}"},
                           trigger))
        ents.append(entity({"classname": "target_teleporter", "targetname": f"use{i}", "target": f"use{i}_to",
                            "origin": origin((at[0], at[1], at[2] + 32))}))
        ents.append(entity({"classname": "target_position", "targetname": f"use{i}_to",
                            "origin": origin((to[0], to[1], to[2] + 26)), "angle": "%.0f" % use.get("yaw", 0)}))
        placed_spots[f"use{i}"], placed_spots[f"use{i}_to"] = at, to
    for extra in p["entities"]:
        keys = dict(extra)
        if "origin_m" in keys:
            keys["origin"] = origin([v * u for v in keys.pop("origin_m")])
        ents.append(entity(keys))

    pad = [math.floor(v / 64 - 2) * 64 for v in lo], [math.ceil(v / 64 + 2) * 64 for v in hi]
    sky = ""
    for axis in range(3):                       # a box of sky around everything seals the map
        for side in (0, 1):
            a, b = [v - 32 for v in pad[0]], [v + 32 for v in pad[1]]
            if side:
                a[axis], b[axis] = pad[1][axis], pad[1][axis] + 32
            else:
                a[axis], b[axis] = pad[0][axis] - 32, pad[0][axis]
            sky += box_brush(a, b, p["sky"])
    with open(os.path.join(fs, f"maps/{name}.map"), "w") as f:
        f.write(entity({"classname": "worldspawn", "message": p.get("title", name)}, sky + "".join(clips)))
        f.write("".join(ents))
    sh.write(os.path.join(fs, f"shaders/{name}.shader"))
    json.dump(sh.info, open(os.path.join(folder, "build/shaders.json"), "w"))
    json.dump({k: [round(v) for v in s] for k, s in placed_spots.items()},
              open(os.path.join(folder, "build/spots.json"), "w"))
    print(f"map: {len(clips)} clip brushes, {len(sh.text)} shaders, start at {[round(v) for v in start]}")


def add_prop(game, sh, prop, u, meshes, clips):
    """A game map object, converted like the parts so the bake lights it, with a box to collide with."""
    surfs = md3.parse(game, prop["model"])
    a = math.radians(prop.get("yaw", 0))
    c, s = math.cos(a), math.sin(a)
    k = prop.get("scale", 1) * u / PLAYER_UNITS_PER_M            # model units are game units at true scale
    x0, y0, z0 = (v * u for v in prop["at"])
    lo, hi = md3.bounds(surfs)
    cx, cy = (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2
    for surf in surfs:
        place = lambda q: (((q[0] - cx) * c - (q[1] - cy) * s) * k + x0,
                           ((q[0] - cx) * s + (q[1] - cy) * c) * k + y0, (q[2] - lo[2]) * k + z0)
        tex = surf["texture"]
        name = sh.textured(tex, prop.get("tint", "#ffffff")) if tex else sh.plain(
            game.image_name("textures/kejim/metal"), [0.25, 0.25, 0.27])
        for tri in surf["tris"]:
            order = (tri[0], tri[2], tri[1])                   # MD3 winds the other way
            q = tuple(place(tuple(v * 64 for v in surf["xyz"][i])) for i in order)
            meshes[name].append((q, [(surf["st"][i][0], surf["st"][i][1]) for i in order]))
    ext = [(hi[i] - lo[i]) * 64 * k for i in range(3)]
    if ext[2] > 16 and min(ext[0], ext[1]) > 8:                 # solid enough to walk into
        corners = [(uu * c - vv * s + x0, uu * s + vv * c + y0)
                   for uu, vv in ((-ext[0] / 2, -ext[1] / 2), (ext[0] / 2, -ext[1] / 2),
                                  (ext[0] / 2, ext[1] / 2), (-ext[0] / 2, ext[1] / 2))]
        top = z0 + ext[2]
        faces = [((0, 0, 1), tuple((*q, top) for q in corners[:3])), ((0, 0, -1), tuple((*q, z0) for q in corners[:3]))]
        for i in range(4):
            (ax, ay), (bx, by) = corners[i], corners[(i + 1) % 4]
            faces.append((unit((by - ay, ax - bx, 0)), ((ax, ay, z0), (bx, by, z0), (ax, ay, top))))
        clips.append(brush_text(faces))


# ---------------------------------------------------------------- steps
def run(cmd, log, cwd=None):
    with open(log, "w") as f:
        r = subprocess.run(cmd, cwd=cwd, stdout=f, stderr=subprocess.STDOUT)
    text = open(log, errors="replace").read()
    if r.returncode:
        print(text[-3000:])
        sys.exit(f"failed: {' '.join(map(str, cmd[:3]))} ... (log {log})")
    return text


def sculta(folder, p, m):
    tool = m.get("sculta", ["npx", "sculta"])
    tool = [os.path.expanduser(tool[0])] + tool[1:]
    for part in p["parts"]:
        if part.get("plan"):
            import plan
            plan.write(folder, part["plan"], part.get("sculta", "build/plan.sculta"))
        if part.get("generate"):
            run(part["generate"] if isinstance(part["generate"], list) else part["generate"].split(),
                os.path.join(folder, "build/generate.log"), folder)
        if part.get("sculta"):
            os.makedirs(os.path.dirname(os.path.join(folder, part["glb"])) or folder, exist_ok=True)
            log = run(tool + ["eval", "--scene", "--out", part["glb"], part["sculta"]],
                      os.path.join(folder, "build/sculta.log"), folder)
            if "WT=ok" not in log or "NM=0" not in log:
                print(log[-2000:])
                sys.exit(f"{part['sculta']}: Sculta did not report WT=ok NM=0 (watertight, no non-manifold edges)")


def compile_map(folder, p, m):
    fs = os.path.join(folder, "build/fs")
    path = os.path.join(fs, "base/maps", p["name"] + ".map")
    q = [m["q3map2"], "-game", "jk2", "-fs_basepath", fs, "-fs_basepath", os.path.dirname(m["base"].rstrip("/\\"))]
    common = ["-maxmapdrawsurfs", "400000"]
    log = run(q + ["-meta", "-metaadequatescore", "0", "-metagoodscore", "0", "-patchmeta"] + common + [path],
              os.path.join(folder, "build/bsp.log"))
    if "leaked" in log.lower():
        sys.exit("the map leaked: something reaches the outside (build/bsp.log)")
    missing = sorted(set(re.findall(r"Couldn't find image for shader (\S+)", log)))
    if missing:
        print("warning: shaders without an image:", missing[:10])
    run(q + common + ["-vis", "-fast", path], os.path.join(folder, "build/vis.log"))
    run(q + ["-threads", "1"] + common + ["-light", "-fast", "-approx", "0", "-nocollapse", path],
        os.path.join(folder, "build/light.log"))
    return path[:-4] + ".bsp"


def pack(folder, p, bsp):
    out = os.path.join(folder, "build", f"zz_{p['name']}.pk3")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.write(bsp, f"maps/{p['name']}.bsp")
        z.write(os.path.join(folder, "build/fs/base/shaders", p["name"] + ".shader"), f"shaders/{p['name']}.shader")
    print(f"{out}: {os.path.getsize(out) / 1e6:.1f} MB. In the game: copy it into base/, then 'devmap {p['name']}'")
    return out


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    folder, p = project(sys.argv[1])
    m = machine()
    game = Game(m["base"])
    shutil.rmtree(os.path.join(folder, "build/fs"), ignore_errors=True)
    os.makedirs(os.path.join(folder, "build"), exist_ok=True)
    if "--no-sculta" not in sys.argv:
        sculta(folder, p, m)
        folder, p = project(sys.argv[1])            # again: the plan's lamps and spots exist now
    make_map(folder, p, game)
    bsp = compile_map(folder, p, m)
    print(bake.main(bsp, os.path.join(folder, "build/shaders.json"), p))
    pack(folder, p, bsp)
