#!/usr/bin/env python3
"""The game's own map objects (MD3 models under models/map_objects/): crates, consoles, barrels, lamps.

  props.py sheets <project>   build/props_NN.png: a picture, name and size (metres) of every model
Put one in a level with a "props" entry in jk2map.json: {"model": "kejim/crate_01", "at": [x, y, z], "yaw": 0}.
build.py converts it like the Sculta parts (lit by the bake) and gives it a box to collide with.
"""
import math, os, re, struct, sys

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import Game, PLAYER_UNITS_PER_M, machine, project  # noqa: E402

_shaders = {}


def shader_images(game):
    """shader name -> the first image it maps (for models whose surfaces name a shader)."""
    if not _shaders:
        for n in game.files:
            if not (n.startswith("shaders/") and n.endswith(".shader")):
                continue
            text = re.sub(r"//[^\n]*", "", game.read(n).decode("latin1").lower())
            depth, name = 0, None
            for tok in re.finditer(r"[{}]|[^\s{}]+[^\n{}]*", text):
                t = tok.group().strip()
                if t == "{":
                    depth += 1
                elif t == "}":
                    depth -= 1
                elif depth == 0:
                    name = t
                elif name not in _shaders:
                    m = re.match(r"(?:clamp)?map\s+([^\s$*]\S+)", t)
                    if m:
                        _shaders[name] = m.group(1)
    return _shaders


def find_image(game, name):
    stem = os.path.splitext(name.lower())[0]
    for s in (stem, os.path.splitext(shader_images(game).get(stem, ""))[0]):
        if s and game.image_name(s):
            return game.image_name(s)
    return None


def parse(game, short):
    """models/map_objects/<short>.md3, frame 0 -> [{texture, tris, st, xyz}] in game units, Z up."""
    model = f"models/map_objects/{short}.md3"
    d = game.read(model)
    ident, _v, _n, _f, _nf, _nt, n_surf, _ns, _of, _ot, o_surf, _e = struct.unpack_from("<4si64siiiiiiiii", d)
    assert ident == b"IDP3", model
    skin = {}
    if model[:-4] + "_default.skin" in game.files:
        skin = dict(l.split(",", 1) for l in game.read(model[:-4] + "_default.skin").decode("latin1").lower().split()
                    if "," in l)
    out, p = [], o_surf
    for _ in range(n_surf):
        _i, sname, _fl, _nf2, ns, nv, nt, o_tri, o_sh, o_st, o_xyz, o_end = struct.unpack_from("<4s64siiiiiiiiii", d, p)
        sname = sname.split(b"\0")[0].decode("latin1").lower()
        shader = d[p + o_sh:p + o_sh + 64].split(b"\0")[0].decode("latin1").lower().replace("\\", "/") if ns else ""
        if not sname.startswith(("*", "tag")) and "nodraw" not in shader:
            out.append({"texture": find_image(game, skin.get(sname, shader) or shader),
                        "tris": [struct.unpack_from("<3i", d, p + o_tri + 12 * i) for i in range(nt)],
                        "st": [struct.unpack_from("<2f", d, p + o_st + 8 * i) for i in range(nv)],
                        "xyz": [tuple(c / 64 for c in struct.unpack_from("<3h", d, p + o_xyz + 8 * i)) for i in range(nv)]})
        p += o_end
    return out


def bounds(surfs):
    pts = [v for s in surfs for v in s["xyz"]]
    return [min(v[i] for v in pts) for i in range(3)], [max(v[i] for v in pts) for i in range(3)]


def thumb(game, surfs, size=200):
    lo, hi = bounds(surfs)
    c = [(a + b) / 2 for a, b in zip(lo, hi)]
    r = max(math.dist(lo, hi) / 2, 1e-3)
    a, e = math.radians(35), math.radians(28)
    faces, images = [], {}
    for s in surfs:
        t = s["texture"]
        if t and t not in images:
            images[t] = game.image(t)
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
                su, sv = (sum(s["st"][i][k] for i in tri) / 3 % 1 for k in (0, 1))
                col = im.getpixel((int(su * (im.width - 1)), int(sv * (im.height - 1))))
            faces.append((sum(q[2] for q in pts), [(q[0], q[1]) for q in pts], col))
    img = Image.new("RGB", (size, size), (60, 40, 60))
    draw = ImageDraw.Draw(img)
    for _, pts, col in sorted(faces, key=lambda f: -f[0]):
        draw.polygon(pts, fill=col)
    return img


def sheets(folder, game):
    os.makedirs(os.path.join(folder, "build"), exist_ok=True)
    cells = []
    for model in sorted(n for n in game.files if n.startswith("models/map_objects/") and n.endswith(".md3")):
        short = model[19:-4]
        if short.startswith(("mp/", "cinematics/", "force_holocrons/")) or re.search(r"_(d\d|u\d|dmg|damage)$", short):
            continue
        try:
            surfs = parse(game, short)
            lo, hi = bounds(surfs)
            cells.append((short, [(hi[i] - lo[i]) / PLAYER_UNITS_PER_M for i in range(3)], thumb(game, surfs)))
        except Exception as err:
            print("skipped", short, err)
    for page in range(0, len(cells), 30):
        sheet = Image.new("RGB", (6 * 204, 5 * 216), (20, 20, 20))
        d = ImageDraw.Draw(sheet)
        for i, (short, dim, im) in enumerate(cells[page:page + 30]):
            x, y = i % 6 * 204, i // 6 * 216
            sheet.paste(im, (x + 2, y + 14))
            d.text((x + 3, y + 2), f"{short[:22]} {dim[0]:.1f}x{dim[1]:.1f}x{dim[2]:.1f}", fill=(255, 255, 0))
        sheet.save(os.path.join(folder, f"build/props_{page // 30:02d}.png"))
    print(len(cells), "models on build/props_NN.png (size in metres: x, y, height)")


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] != "sheets":
        sys.exit(__doc__)
    sheets(project(sys.argv[2])[0], Game(machine()["base"]))
