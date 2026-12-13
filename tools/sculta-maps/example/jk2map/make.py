#!/usr/bin/env python3
"""Turn the viewer's "films" version of the deck into a Jedi Outcast map.

Writes build/fs/base/{maps/falcon.map, models/falcon/*.obj, shaders/falcon.shader} for q3map2.
Visible geometry: the room GLBs and game props as misc_model meshes, UVs as the viewer projects them.
Collision: invisible clip brushes made from the same solids. Run from anywhere; build.sh calls it."""
import collections, csv, glob, hashlib, io, json, math, os, re, struct, sys, zipfile
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.dont_write_bytecode = True
sys.path.insert(0, ROOT)
import md3  # noqa: E402
import bake  # noqa: E402

BIG = 1.5                         # built larger than the viewer's metres: the game's player and camera need room
K = 64 / 1.8 * BIG                # map units per viewer metre (the player, 64 units, is 1.8 m at BIG = 1)
S = 0.022                         # metres per plan pixel (falcon.py)
PARTS = ["shell", "ceiling", "corridors_anh", "hold_anh", "holds_film", "cockpit_jk", "turret_anh"]
FS = os.path.join(HERE, "build/fs/base")


def plan(px, py, z=0.0):
    """Plan pixel and height in metres -> map units."""
    return ((px - 800) * S * K, -(py - 1450) * S * K, z * K)


OFFSET = {}                                   # part -> (x, forward, up) metres, for parts not built in place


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
    """-> [(material dict, [triangle])], triangles in the GLB's own Y-up metres."""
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
                tris = [(pos[idx[a]], pos[idx[a + 1]], pos[idx[a + 2]]) for a in range(0, len(idx), 3)]
                out.append((j["materials"][p["material"]], tris))
        for c in node.get("children", []):
            walk(c, m)

    identity = [[int(r == c) for c in range(4)] for r in range(4)]
    for i in j["scenes"][0]["nodes"]:
        walk(i, identity)
    return out


def level_uv(tris, size):
    """The viewer's levelUV(): a planar projection per triangle, centred on the slot's mesh. Y-up metres."""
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
ASSETS = {}
for _p in sorted(glob.glob(os.path.join(ROOT, "../xhn11-run/base/assets*.pk3"))):
    _z = zipfile.ZipFile(_p)
    for _n in _z.namelist():
        ASSETS[_n.lower()] = (_z, _n)
LOOK_JS = open(os.path.join(ROOT, "look.js")).read()
FILM_TINT = dict(re.findall(r"(\w+): '(#[0-9a-f]{6})'", LOOK_JS[LOOK_JS.index("FILM_TINT = {"):LOOK_JS.index("PROP_TINT =")]))
PROP_TINT = re.search(r"PROP_TINT = '(#[0-9a-f]{6})'", LOOK_JS)[1]
PANELS = os.environ.get("PANELS", "kejim")     # flat surfaces: "kejim" panels, or "plate" (the browser's one plate)
info = {}                                      # shader -> what bake.py needs to light it
means = {}


def hex_lin(h):
    return bake.lin([int(h[i:i + 2], 16) / 255 for i in (1, 3, 5)])


def samples(path):
    """A game texture as 8 colours from its darkest eighth to its brightest, in linear light."""
    if path not in means:
        stem = os.path.splitext(path)[0].lower()
        z, n = next(ASSETS[stem + e] for e in (".jpg", ".tga", ".png") if stem + e in ASSETS)
        rgb = bake.lin(np.asarray(Image.open(io.BytesIO(z.read(n))).convert("RGB"), float) / 255).reshape(-1, 3)
        rgb = rgb[np.argsort(rgb @ [0.2126, 0.7152, 0.0722], kind="stable")]
        means[path] = np.array([part.mean(0) for part in np.array_split(rgb, 8)])
    return means[path]


def tag(*values):
    return hashlib.md5(repr([np.round(np.asarray(v, float), 4).tolist() for v in values]).encode()).hexdigest()[:6]


def note(name, albedo, ref, add=(0, 0, 0)):
    """albedo: what the viewer lights at each of the texture's 8 samples; ref: the texel the game multiplies there."""
    info[name] = {"albedo": np.asarray(albedo).tolist(), "ref": np.asarray(ref).tolist(), "add": [float(v) for v in add]}
    return name

rows = list(csv.reader(open(os.path.join(ROOT, "../cockpit-demo/build/textures.csv"))))[1:]
BY_PNG = {re.sub(r"[^a-z0-9]+", "_", r[1].lower()) + "_full.png": r[1] for r in rows}
plain = json.load(open(os.path.join(ROOT, "tex/flat.json")))   # the viewer's plate; its size places unlisted slots
shaders = {}


def game_path(png):
    """tex/<sanitised>_full.png -> the texture's path inside the game's pk3s."""
    return BY_PNG[os.path.basename(png)].split(":", 1)[1]


def srgb(c):
    return 12.92 * c if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055


def shader(kind, name, stages, extra=""):
    if len(name) > 36:                       # the game limits shader names to 63 characters
        name = name[-28:] + "_" + hashlib.md5(name.encode()).hexdigest()[:6]
    full = f"textures/falcon/{kind}_{name}"
    shaders[full] = f"{full}\n{{\n{extra}{stages}}}\n"
    return full


def stage(image, extra=""):
    return f"    {{\n        map {image}\n{extra}    }}\n"


LIT = stage("$lightmap", "        rgbGen identity\n")
# 2 x texture x lightmap: bake.py stores half of what it wants, so a surface can reach twice its texture
MODULATE = "        blendFunc GL_DST_COLOR GL_SRC_COLOR\n"


def textured_shader(path, tint, glow=None, add=(0, 0, 0)):
    stages = LIT + stage(path, MODULATE)
    if glow:
        stages += "    {\n        map %s\n        blendFunc GL_ONE GL_ONE\n        glow\n    }\n" % glow
    texture = samples(path)
    albedo = texture * hex_lin(tint)
    name = re.sub(r"[^a-z0-9]+", "_", os.path.splitext(path)[0].lower().replace("textures/", ""))
    full = shader("t", f"{name}_{tag(albedo, add)}", stages, f"    qer_editorimage {os.path.splitext(path)[0]}\n")
    return note(full, albedo, bake.srgb(texture), add)


# flat surfaces: the panels the game's own Imperial interiors use (kejim), with their pixel size
FLAT = {"wall": ("textures/kejim/kej_wall", (256, 512)), "floor": ("textures/kejim/floor02", (512, 512)),
        "metal": ("textures/kejim/metal", (512, 512))}


def flat_size(kind):
    if PANELS == "plate":
        return plain["size"]
    return [p / 142 / BIG for p in FLAT[kind][1]]        # 142 texels/m in the built level, as the game has it


def flat_kind(tri):
    """Which panel a triangle of a flat surface gets (GLB space: y is up)."""
    n = cross(sub(tri[1], tri[0]), sub(tri[2], tri[0]))
    twice = math.sqrt(dot(n, n))
    if twice < 0.3:                      # pipes, trim, knobs: plain metal
        return "metal"
    return "floor" if abs(n[1]) > 0.7 * twice else "wall"


def flat_shader(albedo, kind="metal"):
    """One colour (linear, as the viewer multiplies it) over a game panel, which keeps its seams."""
    path = os.path.splitext(game_path(plain["map"]))[0] if PANELS == "plate" else FLAT[kind][0]
    texture = samples(path)
    mean = texture.mean(0)
    image = path + ".jpg"
    lit = texture / mean * albedo                            # the panel keeps its seams, the colour its hue
    if max(a / m for a, m in zip(albedo, mean)) > 3:        # too light for the panel to reach: plain white
        image, texture, lit = "$whiteimage", np.ones((8, 3)), np.tile(albedo, (8, 1))
    full = shader("f", f"{kind[0]}_{tag(albedo, texture)}", LIT + stage(image, MODULATE),
                  f"    qer_editorimage {path}\n")
    return note(full, lit, bake.srgb(texture))


def glow_shader(factor):
    """A plain lamp: the viewer shows its own colour at 0.75 whatever falls on it."""
    rgb = [float(v) for v in bake.screen(np.array([factor[:3]]) * 0.75 + 0.02)[0]]
    name = "".join(f"{int(min(1, c) * 255):02x}" for c in rgb)
    return shader("g", name, stage("$whiteimage", "        rgbGen const ( %.3f %.3f %.3f )\n        glow\n"
                                   % tuple(min(1, c) for c in rgb)),
                  f"    qer_editorimage {os.path.splitext(game_path(plain['map']))[0]}\n"
                  "    surfaceparm nomarks\n    q3map_nolightmap\n")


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


def brush_text(faces):
    """faces: [(outward normal, three points)] of a convex solid."""
    lines = []
    for n, (a, b, c) in faces:
        if dot(cross(sub(c, a), sub(b, a)), n) < 0:
            b, c = c, b
        pts = " ".join("( %.3f %.3f %.3f )" % p for p in (a, b, c))
        lines.append(f"{pts} system/clip 0 0 0 0.5 0.5 0 0 0")
    return "{\n" + "\n".join(lines) + "\n}\n"


def area(t):
    c = cross(sub(t[1], t[0]), sub(t[2], t[0]))
    return math.sqrt(dot(c, c)) / 2


def clip_brushes(tris, floor=0.0):
    """Collision for one connected piece (map units) -> (brushes, triangles left for voxels). Small trim,
    floor decals and things above head height on a deck are left out so the player doesn't snag on them."""
    pts = [p for t in tris for p in t]
    lo = [min(p[i] for p in pts) for i in range(3)]
    hi = [max(p[i] for p in pts) for i in range(3)]
    ext = [h - l for h, l in zip(hi, lo)]
    if max(ext) < 7 or sorted(ext)[1] < 3:
        return [], []
    if floor + 2 < hi[2] <= floor + 8 * BIG and ext[2] < 8 * BIG:      # plates lying on the deck
        return [], []
    if floor + 92 * BIG < lo[2] < floor + 100 * BIG and ext[2] < 12 * BIG:   # fittings under the ceiling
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
        # rounded pads and drums: their biggest faces, closed off by the bounding box
        keep = [(n, t) for n, _, t in planes[:24] if max(abs(v) for v in n) < 0.9995]
        return [brush_text(keep + box_faces(lo, hi))], []
    if max(ext) < 24:
        return [box_brush(lo, hi)], []
    return [], tris                                        # rings, bends


def voxel_boxes(tris, cell=4.0):
    """Surface of non-convex pieces -> a few boxes: mark the cells the triangles pass through, then merge."""
    cells = set()
    for a, b, c in tris:
        steps = int(max(math.dist(a, b), math.dist(b, c), math.dist(c, a)) / (cell * 0.45)) + 1
        for i in range(steps + 1):
            for j in range(steps + 1 - i):
                u, v = i / steps, j / steps
                p = add(a, add(mul(sub(b, a), u), mul(sub(c, a), v)))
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


def box_brush(lo, hi):
    return brush_text(box_faces(lo, hi))


def boxes_of(clips):
    """Bounding boxes of brush texts (larger than the brushes, so a spot clear of them is clear)."""
    out = []
    for b in clips:
        pts = [tuple(map(float, m.split())) for m in re.findall(r"\( ([^()]+) \)", b)]
        out.append(([min(p[i] for p in pts) for i in range(3)], [max(p[i] for p in pts) for i in range(3)]))
    return out


def free_spot(near, floor, boxes, step=4, reach=160):
    """The nearest place to `near` where the player (32 x 32 x 64, plus a margin) stands clear of every
    brush, on a floor at height `floor`: for spawn points and teleport targets."""
    for r in range(0, reach, step):
        ring = [(dx, dy) for dx in range(-r, r + 1, step) for dy in range(-r, r + 1, step) if max(abs(dx), abs(dy)) == r]
        for dx, dy in sorted(ring or [(0, 0)], key=lambda d: math.hypot(*d)):
            x, y = near[0] + dx, near[1] + dy
            if not any(a[0] < x + 18 and b[0] > x - 18 and a[1] < y + 18 and b[1] > y - 18 and
                       a[2] < floor + 70 and b[2] > floor + 18 for a, b in boxes):   # the player steps up 18
                return (x, y)
    raise SystemExit(f"no free spot near {near}")


def sky_box(lo, hi, t=32):
    out = ""
    for axis in range(3):
        for side in (0, 1):
            a, b = [l - t for l in lo], [h + t for h in hi]
            if side:
                a[axis], b[axis] = hi[axis], hi[axis] + t
            else:
                a[axis], b[axis] = lo[axis] - t, lo[axis]
            out += box_brush(a, b).replace("system/clip", "skies/space")
    return out


# ---------------------------------------------------------------- lamps
def lamps():
    look = open(os.path.join(ROOT, "look.js")).read()
    block = look[look.index("FILM_LAMPS"):look.index("// colour multiplied")]
    for m in re.finditer(r"\[(\d+), (\d+), ([\d.]+), 0x([0-9a-f]{6}), ([\d.]+), ([\d.]+)", block):
        px, py, z, colour, i, _ = m.groups()
        yield plan(float(px), float(py), float(z)), [int(colour[k:k + 2], 16) / 255 for k in (0, 2, 4)], float(i)


def fill_lamps():
    page = open(os.path.join(ROOT, "index.html")).read()
    block = page[page.index("const LAMPS = ["):page.index("const renderer")]
    for px, py in re.findall(r"\[(\d+), (\d+)\]", block):
        yield plan(float(px), float(py), 2.2)


def entity(keys, brushes=""):
    return "{\n" + "".join(f'"{k}" "{v}"\n' for k, v in keys.items()) + brushes + "}\n"


def origin(p):
    return "%.0f %.0f %.0f" % p


# ---------------------------------------------------------------- build
def main(light_scale):
    for sub_dir in ("maps", "models/falcon", "shaders"):
        os.makedirs(os.path.join(FS, sub_dir), exist_ok=True)
    clips, ents, everything = [], [], []
    for part in PARTS:
        manifest = json.load(open(os.path.join(ROOT, f"tex/{part}.json")))
        offset = OFFSET.get(part, (0, 0, 0))
        meshes = collections.defaultdict(list)                       # shader -> [(3 points (map), 3 uvs)]
        solids = []
        for material, tris in read_glb(os.path.join(ROOT, f"{part}.glb")):
            slot = material["name"]
            spec = manifest.get(slot)
            uvs = level_uv(tris, spec["size"] if spec else plain["size"])
            pbr = material.get("pbrMetallicRoughness", {})
            factor = pbr.get("baseColorFactor", [1, 1, 1, 1])[:3]          # linear
            glow = material.get("emissiveFactor", [0, 0, 0])
            if spec:
                tint = FILM_TINT.get(slot, "#9c98a0")
                if slot.startswith("seat"):
                    tint = "#%02x%02x%02x" % tuple(int(int("f0c080"[i:i + 2], 16) * int(tint[i + 1:i + 3], 16) / 255) for i in (0, 2, 4))
                own = [v * 0.75 for v in glow] if max(glow) > 0 and not spec.get("glow") else (0, 0, 0)
                name = textured_shader(game_path(spec["map"]), tint, spec.get("glow") and game_path(spec["glow"]), own)
            elif max(glow) > 0:
                name = glow_shader(factor)
            else:
                name = None                                          # one shader per triangle's panel
                albedo = [f * t for f, t in zip(factor, hex_lin(FILM_TINT.get(slot, "#b8b4bc")))]
            # GLB (x, up, -forward) -> map (x, forward, up)
            placed = [tuple((p[0] * K + offset[0] * K, -p[2] * K + offset[1] * K, p[1] * K + offset[2] * K) for p in t)
                      for t in tris]
            if name:
                meshes[name] += list(zip(placed, uvs))
            else:
                by_kind = {k: level_uv(tris, flat_size(k)) for k in FLAT}
                for i, tri in enumerate(tris):
                    kind = flat_kind(tri)
                    meshes[flat_shader(albedo, kind)].append((placed[i], by_kind[kind][i]))
            solids += placed
        props = os.path.join(ROOT, f"tex/{part}.props.json")
        if os.path.exists(props):
            for p in json.load(open(props))["props"]:
                add_prop(p, offset, meshes, clips)
        if part not in ("ceiling", "turret_anh"):        # both get plain slabs below
            loose = []
            for piece in components(solids):
                brushes, rest = clip_brushes(piece)
                clips += brushes
                loose += rest
            clips += voxel_boxes(loose)
        write_obj(part, meshes)
        everything += [p for faces in meshes.values() for t, _ in faces for p in t]
        ents.append(entity({"classname": "misc_model", "model": f"models/falcon/{part}.obj",
                            "origin": "0 0 0", "spawnflags": "4"}))

    lo = [math.floor(min(p[i] for p in everything) / 64 - 4) * 64 for i in range(3)]
    hi = [math.ceil(max(p[i] for p in everything) / 64 + 4) * 64 for i in range(3)]
    # a floor under the whole deck, the ceiling over it, so nothing drops or jumps out through a gap
    decks = [plan(75, 2020), plan(1540, 645)]
    clips.append(box_brush((decks[0][0], decks[0][1], -24), (decks[1][0], decks[1][1], -1)))

    # the turret: a teleport at the ladder goes up, one at the far end of its tube comes back
    tx, ty, _ = plan(800, 1355)
    deck, half = 3.75 * K, 0.6 * K                                      # the tube's ramp, its half width
    back, front = ty - 2.6 * K, ty + 1.0 * K
    for lo_, hi_ in (((tx - half, back, deck - 8), (tx + half, front, deck)),                 # floor
                     ((tx - half - 8, back, deck), (tx - half, front, deck + 90)),            # sides
                     ((tx + half, back, deck), (tx + half + 8, front, deck + 90)),
                     ((tx - half, front, deck), (tx + half, front + 8, deck + 90)),           # before the window
                     ((tx - half, back - 8, deck), (tx + half, back, deck + 90)),             # end of the tube
                     ((tx - half, back, deck + 90), (tx + half, front, deck + 98))):
        clips.append(box_brush(lo_, hi_))
    boxes = boxes_of(clips)
    up = (*free_spot((tx, ty - 1.2 * K), deck, boxes), deck + 26)
    down = free_spot(plan(880, 1320), 0, boxes)
    ladder = free_spot(plan(800, 1355), 0, boxes)
    print("turret: ladder trigger", [round(v) for v in ladder], "up", [round(v) for v in up], "down", [round(v) for v in down],
          file=sys.stderr)

    def trigger(centre, half, z0, z1):
        b = box_brush((centre[0] - half, centre[1] - half, z0), (centre[0] + half, centre[1] + half, z1))
        return b.replace("system/clip", "system/trigger")

    # the use key at the ladder climbs to the turret; at the far end of the tube it climbs back down
    # (trigger_multiple USE_BUTTON = spawnflag 4, firing a target_teleporter that moves whoever pressed)
    for name, at, half, z0, dest in (("ladder_up", ladder, 24, 0, "turret_up"),
                                     ("ladder_down", (tx, ty - 2.25 * K), 24, deck, "turret_down")):
        ents.append(entity({"classname": "trigger_multiple", "spawnflags": "4", "wait": "1", "target": name},
                           trigger(at, half, z0 + 4, z0 + 64)))
        ents.append(entity({"classname": "target_teleporter", "targetname": name, "target": dest,
                            "origin": origin((at[0], at[1], z0 + 32))}))
    ents.append(entity({"classname": "target_position", "targetname": "turret_up", "origin": origin(up), "angle": "90"}))
    ents.append(entity({"classname": "target_position", "targetname": "turret_down",
                        "origin": origin((down[0], down[1], 26)), "angle": "0"}))

    start, look_at = (*free_spot(plan(470, 1215), 0, boxes), 0), plan(740, 1010, 0)
    yaw = math.degrees(math.atan2(look_at[1] - start[1], look_at[0] - start[0]))
    ents.append(entity({"classname": "info_player_start", "origin": origin((start[0], start[1], 26)),
                        "angle": "%.0f" % yaw}))
    for at, colour, strength in lamps():
        ents.append(entity({"classname": "light", "origin": origin(at), "_color": "%.2f %.2f %.2f" % tuple(colour),
                            "light": "%.0f" % (strength * 150 * BIG * BIG * light_scale)}))
    for at in fill_lamps():
        ents.append(entity({"classname": "light", "origin": origin(at), "_color": "0.80 0.84 1.00",
                            "light": "%.0f" % (110 * BIG * BIG * light_scale)}))

    world = sky_box(lo, hi) + "".join(clips)
    with open(os.path.join(FS, "maps/falcon.map"), "w") as f:
        f.write(entity({"classname": "worldspawn", "message": "Millennium Falcon", "_minlight": "46",
                        "_color": "0.75 0.78 1.00"}, world))
        f.write("".join(ents))
    open(os.path.join(FS, "shaders/falcon.shader"), "w").write("".join(shaders.values()))
    json.dump(info, open(os.path.join(HERE, "build/shaders.json"), "w"))
    json.dump({"clip": len(clips), "shaders": len(shaders)}, sys.stdout)
    print()


def add_prop(p, offset, meshes, clips):
    """A game map object, placed as the viewer places it."""
    surfs = md3.parse(f"models/map_objects/{p['model']}.md3")
    data = json.load(open(os.path.join(ROOT, "props", p["model"].replace("/", "_") + ".json")))["surfaces"]
    a = math.radians(p["yaw"])
    c, s = math.cos(a), math.sin(a)
    x, y, z = (v + o for v, o in zip(p["pos"], offset))
    k = p["scale"]
    local = []
    for surf, info in zip(data, surfs):
        pos = [surf["pos"][i:i + 3] for i in range(0, len(surf["pos"]), 3)]
        uv = [tuple(surf["uv"][i:i + 2]) for i in range(0, len(surf["uv"]), 2)]
        local += pos
        placed = [((q[0] * c - q[1] * s) * k + x, (q[0] * s + q[1] * c) * k + y, q[2] * k + z) for q in pos]
        placed = [mul(q, K) for q in placed]
        tex = info["texture"]
        name = textured_shader(tex, PROP_TINT) if tex else flat_shader(hex_lin("#8a8a90") * hex_lin(PROP_TINT))
        for i in range(0, len(placed) - 2, 3):
            meshes[name].append((tuple(placed[i:i + 3]), uv[i:i + 3]))
    lo = [min(q[i] for q in local) * k * K for i in range(3)]
    hi = [max(q[i] for q in local) * k * K for i in range(3)]
    if hi[2] - lo[2] > 16 and min(hi[0] - lo[0], hi[1] - lo[1]) > 8:      # solid enough to walk into
        base = (x * K, y * K, z * K)
        corners = [(u * c - v * s + base[0], u * s + v * c + base[1])
                   for u, v in ((lo[0], lo[1]), (hi[0], lo[1]), (hi[0], hi[1]), (lo[0], hi[1]))]
        z0, z1 = base[2] + lo[2], base[2] + hi[2]
        faces = [((0, 0, 1), tuple((*q, z1) for q in corners[:3])), ((0, 0, -1), tuple((*q, z0) for q in corners[:3]))]
        for i in range(4):
            (ax, ay), (bx, by) = corners[i], corners[(i + 1) % 4]
            faces.append((unit((by - ay, ax - bx, 0)), ((ax, ay, z0), (bx, by, z0), (ax, ay, z1))))
        clips.append(brush_text(faces))


def write_obj(part, meshes):
    """OBJ is Y-up to q3map2's loader: map (x, y, z) is written (x, z, -y)."""
    obj, mtl, n = [f"mtllib {part}.mtl"], [], 0
    for i, (name, faces) in enumerate(sorted(meshes.items())):
        mtl.append(f"newmtl {name}\nKd 1 1 1\n")
        obj.append(f"o m{i}\nusemtl {name}")
        for tri, uv in faces:
            for (x, y, z), (u, v) in zip(tri, uv):
                obj.append("v %.3f %.3f %.3f\nvt %.4f %.4f" % (x, z, -y, u, v))
            obj.append("f %d/%d %d/%d %d/%d" % (n + 1, n + 1, n + 2, n + 2, n + 3, n + 3))
            n += 3
    open(os.path.join(FS, f"models/falcon/{part}.obj"), "w").write("\n".join(obj) + "\n")
    open(os.path.join(FS, f"models/falcon/{part}.mtl"), "w").write("".join(mtl))


if __name__ == "__main__":
    main(float(sys.argv[1]) if len(sys.argv) > 1 else 1.0)
