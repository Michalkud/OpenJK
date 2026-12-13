#!/usr/bin/env python3
"""Jedi Outcast MD3 models -> props/<name>.json + textures, and build/props_NN.png catalogue sheets.
Read-only on game data. python3 md3.py            builds the catalogue
                        python3 md3.py NAME ...   exports those models (NAME like kejim/crate_01) for the viewer"""
import glob, io, json, math, os, re, struct, sys, zipfile
from PIL import Image, ImageDraw
ROOT = os.path.dirname(os.path.abspath(__file__))
BASE = os.path.expanduser("~/jedi-coop/jk2-data/Star Wars Jedi Knight II - Jedi Outcast/GameData/base")
SCALE = 1.8 / 64      # game unit -> metres

files = {}
for p in sorted(glob.glob(BASE + "/assets*.pk3")):
    z = zipfile.ZipFile(p)
    for n in z.namelist():
        files[n.lower()] = (z, n)
shaders = {}          # shader name -> first real texture it maps
for n, (z, real) in files.items():
    if n.startswith("shaders/") and n.endswith(".shader"):
        text = re.sub(r"//[^\n]*", "", z.read(real).decode("latin1").lower())
        depth, name = 0, None
        for tok in re.finditer(r"[{}]|[^\s{}]+[^\n{}]*", text):
            t = tok.group().strip()
            if t == "{":
                depth += 1
            elif t == "}":
                depth -= 1
            elif depth == 0:
                name = t
            elif name not in shaders:
                m = re.match(r"(?:clamp)?map\s+([^\s$*]\S+)", t)
                if m:
                    shaders[name] = m.group(1)


def read(name):
    z, real = files[name]
    return z.read(real)


def find_image(name):
    stem = os.path.splitext(name.lower())[0]
    for s in (stem, os.path.splitext(shaders.get(stem, ""))[0]):
        for ext in (".jpg", ".tga", ".png"):
            if s and s + ext in files:
                return s + ext
    return None


def skin(model):
    """surface name -> texture, from the model's default .skin if it has one"""
    name = model[:-4] + "_default.skin"
    if name not in files:
        return {}
    return dict(l.split(",", 1) for l in read(name).decode("latin1").lower().split() if "," in l)


def parse(model):
    d = read(model)
    ident, _ver, _name, _flags, n_frames, n_tags, n_surf, _nskin, _of, _ot, o_surf, _end = struct.unpack_from("<4si64siiiiiiiii", d)
    assert ident == b"IDP3", model
    out, p, table = [], o_surf, skin(model)
    for _ in range(n_surf):
        _i, sname, _fl, nf, ns, nv, nt, o_tri, o_sh, o_st, o_xyz, o_end = struct.unpack_from("<4s64siiiiiiiiii", d, p)
        sname = sname.split(b"\0")[0].decode("latin1").lower()
        shader = d[p + o_sh:p + o_sh + 64].split(b"\0")[0].decode("latin1").lower().replace("\\", "/") if ns else ""
        tris = [struct.unpack_from("<3i", d, p + o_tri + 12 * i) for i in range(nt)]
        st = [struct.unpack_from("<2f", d, p + o_st + 8 * i) for i in range(nv)]
        xyz = [tuple(c / 64 for c in struct.unpack_from("<3h", d, p + o_xyz + 8 * i)) for i in range(nv)]   # frame 0
        texture = find_image(table.get(sname, shader) or shader)
        if not sname.startswith(("*", "tag")) and "nodraw" not in shader:
            out.append({"texture": texture, "tris": tris, "st": st, "xyz": xyz})
        p += o_end
    return out


def bounds(surfs):
    pts = [v for s in surfs for v in s["xyz"]]
    lo = [min(v[i] for v in pts) for i in range(3)]
    hi = [max(v[i] for v in pts) for i in range(3)]
    return lo, hi


def load_image(name):
    return Image.open(io.BytesIO(read(name))).convert("RGBA")


def export(short):
    """Writes props/<flat name>.json. Model space: x, y horizontal (game axes), z up, metres,
    origin at the middle of the footprint, on the floor."""
    model = f"models/map_objects/{short}.md3"
    surfs = parse(model)
    lo, hi = bounds(surfs)
    cx, cy = (lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2
    flat = short.replace("/", "_")
    out = {"size": [(hi[i] - lo[i]) * SCALE for i in range(3)], "surfaces": []}
    for s in surfs:
        url = None
        if s["texture"]:
            url = "props/" + re.sub(r"[^a-z0-9]+", "_", s["texture"]) + ".png"
            if not os.path.exists(os.path.join(ROOT, url)):
                load_image(s["texture"]).convert("RGB").save(os.path.join(ROOT, url))
        pos, uv = [], []
        for tri in s["tris"]:
            for i in (tri[0], tri[2], tri[1]):          # MD3 winds clockwise
                x, y, z = s["xyz"][i]
                pos += [round((x - cx) * SCALE, 4), round((y - cy) * SCALE, 4), round((z - lo[2]) * SCALE, 4)]
                uv += [round(s["st"][i][0], 4), round(1 - s["st"][i][1], 4)]
        out["surfaces"].append({"map": url, "pos": pos, "uv": uv})
    json.dump(out, open(os.path.join(ROOT, f"props/{flat}.json"), "w"))
    return out["size"]


def thumb(surfs, size=200):
    """Flat-shaded three-quarter view, each triangle in its texture's colour at its middle."""
    lo, hi = bounds(surfs)
    c = [(a + b) / 2 for a, b in zip(lo, hi)]
    r = max(math.dist(lo, hi) / 2, 1e-3)
    a, e = math.radians(35), math.radians(28)
    faces = []
    images = {}
    for s in surfs:
        t = s["texture"]
        if t and t not in images:
            images[t] = load_image(t).convert("RGB")
        for tri in s["tris"]:
            pts = []
            for i in tri:
                x, y, z = (s["xyz"][i][k] - c[k] for k in range(3))
                x, y = x * math.cos(a) - y * math.sin(a), x * math.sin(a) + y * math.cos(a)
                u, v, depth = x, z * math.cos(e) + y * math.sin(e), y * math.cos(e) - z * math.sin(e)
                pts.append((size / 2 + u / r * size * 0.47, size / 2 - v / r * size * 0.47, depth))
            col = (128, 128, 128)
            if t:
                im = images[t]
                su = sum(s["st"][i][0] for i in tri) / 3 % 1
                sv = sum(s["st"][i][1] for i in tri) / 3 % 1
                col = im.getpixel((int(su * (im.width - 1)), int(sv * (im.height - 1))))
            (ax, ay, _), (bx, by, _), (dx, dy, _) = pts
            area = abs((bx - ax) * (dy - ay) - (dx - ax) * (by - ay))
            shade = 0.75 + 0.5 * min(1, area / 400)
            faces.append((sum(q[2] for q in pts), [(q[0], q[1]) for q in pts],
                          tuple(min(255, int(k * shade * 1.2)) for k in col)))
    img = Image.new("RGB", (size, size), (60, 40, 60))
    draw = ImageDraw.Draw(img)
    for _, pts, col in sorted(faces, key=lambda f: -f[0]):
        draw.polygon(pts, fill=col)
    return img


if __name__ == "__main__":
    os.makedirs(os.path.join(ROOT, "props"), exist_ok=True)
    if sys.argv[1:]:
        for short in sys.argv[1:]:
            print(short, ["%.2f" % v for v in export(short)])
        sys.exit()
    cells = []
    for model in sorted(n for n in files if n.startswith("models/map_objects/") and n.endswith(".md3")):
        short = model[19:-4]
        if short.startswith(("mp/", "cinematics/", "force_holocrons/")) or re.search(r"_(d\d|u\d|dmg|damage)$", short):
            continue
        try:
            surfs = parse(model)
            lo, hi = bounds(surfs)
            cells.append((short, [(hi[i] - lo[i]) * SCALE for i in range(3)], thumb(surfs)))
        except Exception as err:
            print("skipped", short, err)
    for page in range(0, len(cells), 30):
        sheet = Image.new("RGB", (6 * 204, 5 * 216), (20, 20, 20))
        d = ImageDraw.Draw(sheet)
        for i, (short, dim, im) in enumerate(cells[page:page + 30]):
            x, y = i % 6 * 204, i // 6 * 216
            sheet.paste(im, (x + 2, y + 14))
            d.text((x + 3, y + 2), f"{short[:22]} {dim[0]:.1f}x{dim[1]:.1f}x{dim[2]:.1f}", fill=(255, 255, 0))
        sheet.save(os.path.join(ROOT, f"build/props_{page // 30:02d}.png"))
    print(len(cells), "models catalogued")
