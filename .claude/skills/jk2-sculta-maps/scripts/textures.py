#!/usr/bin/env python3
"""The game's textures: what there is, how big the shipped levels draw it, and which one a model slot gets.

  textures.py scan <project>                 build/textures.csv + numbered contact sheets build/sheet_NN.png
  textures.py measure <project>              build/density.json: texels per metre of every texture, from all levels
  textures.py show <project> <id|path> ...   full-size copies in build/show/ to look at before choosing
  textures.py set <project> <part> <slot> <id|path> [--glow <path>] [--tint #rrggbb]
                                             writes the slot into tex/<part>.json, sized from density.json
Only reads the game files. Run scan and measure once per project (or copy their build/ files between projects).
"""
import collections, csv, json, math, os, struct, sys

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import Game, PLAYER_UNITS_PER_M, machine, project  # noqa: E402

CELL, COLS, ROWS = 104, 12, 10


def rows_of(folder):
    path = os.path.join(folder, "build/textures.csv")
    if not os.path.exists(path):
        sys.exit("run 'textures.py scan' first")
    return list(csv.DictReader(open(path)))


def resolve(folder, key):
    """A sheet number or a texture path -> the texture path."""
    if key.isdigit():
        return rows_of(folder)[int(key)]["texture"]
    return key if "." in os.path.basename(key) else key + ".jpg"


def scan(folder, game):
    os.makedirs(os.path.join(folder, "build"), exist_ok=True)
    names = sorted(n for n in game.files if n.startswith("textures/") and n.endswith((".jpg", ".tga", ".png")))
    rows, thumbs = [], []
    for n in names:
        try:
            im = game.image(n)
        except Exception:
            continue
        rows.append({"id": len(rows), "texture": n, "width": im.width, "height": im.height})
        if min(im.size) >= 32:
            thumbs.append((len(rows) - 1, n.split("/")[1], im.resize((CELL - 2, CELL - 2))))
    with open(os.path.join(folder, "build/textures.csv"), "w", newline="") as f:
        w = csv.DictWriter(f, ["id", "texture", "width", "height"])
        w.writeheader()
        w.writerows(rows)
    per = COLS * ROWS
    for s in range(0, len(thumbs), per):
        page = thumbs[s:s + per]
        img = Image.new("RGB", (COLS * CELL, ((len(page) - 1) // COLS + 1) * CELL), (255, 0, 255))
        d = ImageDraw.Draw(img)
        for i, (idx, set_name, im) in enumerate(page):
            x, y = (i % COLS) * CELL, (i // COLS) * CELL
            img.paste(im, (x + 1, y + 1))
            d.rectangle([x + 1, y + 1, x + CELL - 2, y + 11], fill=(0, 0, 0))
            d.text((x + 3, y + 1), f"{idx} {set_name[:11]}", fill=(255, 255, 0))
        img.save(os.path.join(folder, f"build/sheet_{s // per:02d}.png"))
    print(f"{len(rows)} textures, {len(thumbs)} on {math.ceil(len(thumbs) / per)} sheets in build/sheet_NN.png "
          "(the number on a thumbnail is its id)")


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


def measure(folder, game):
    """How many texels per metre each texture gets on the flat faces of every shipped level."""
    sizes = {r["texture"]: (int(r["width"]), int(r["height"])) for r in rows_of(folder)}
    images = {os.path.splitext(n)[0]: n for n in sizes}
    per_tex = collections.defaultdict(list)
    for name in sorted(n for n in game.files if n.startswith("maps/") and n.endswith(".bsp")):
        d = game.read(name)
        if d[:4] != b"RBSP":
            continue
        lump = lambda i: struct.unpack_from("<ii", d, 8 + 8 * i)
        so, sl = lump(1)
        shaders = [d[so + i * 72: so + i * 72 + 64].split(b"\0")[0].decode().lower() for i in range(sl // 72)]
        vo, _ = lump(10)
        io_, _ = lump(11)
        fo, fl = lump(13)
        for s in range(fl // 148):
            shader, _fog, kind, first_v, _nv, first_i, ni = struct.unpack_from("<7i", d, fo + s * 148)
            img = images.get(shaders[shader])
            if kind != 1 or not img:                       # flat brush faces only
                continue
            w, h = sizes[img]
            idx = struct.unpack_from(f"<{ni}i", d, io_ + first_i * 4)
            for t in range(0, ni, 3):
                v = [struct.unpack_from("<5f", d, vo + (first_v + idx[t + k]) * 80) for k in range(3)]
                wa, ua = tri_area(*[p[:3] for p in v]), tri_area(*[p[3:] for p in v])
                if wa >= 1 and ua > 0:
                    per_tex[img].append((math.sqrt(ua * w * h / wa), wa))
    out = {"texels_per_metre": round(wmedian([p for v in per_tex.values() for p in v]) * PLAYER_UNITS_PER_M, 1),
           "per_texture": {k: round(wmedian(v) * PLAYER_UNITS_PER_M, 1) for k, v in per_tex.items()}}
    json.dump(out, open(os.path.join(folder, "build/density.json"), "w"), indent=1)
    print(f"median {out['texels_per_metre']} texels/m over {len(out['per_texture'])} textures -> build/density.json")


def show(folder, game, keys):
    os.makedirs(os.path.join(folder, "build/show"), exist_ok=True)
    density = json.load(open(os.path.join(folder, "build/density.json"))) if os.path.exists(
        os.path.join(folder, "build/density.json")) else {"per_texture": {}}
    for key in keys:
        path = resolve(folder, key)
        im = game.image(path)
        out = os.path.join(folder, "build/show", path.replace("/", "_"))
        im.save(os.path.splitext(out)[0] + ".png")
        d = density["per_texture"].get(game.image_name(path))
        size = f"{im.width / d:.2f} x {im.height / d:.2f} m in the game" if d else "never drawn flat in a shipped level"
        print(f"{path}: {im.width}x{im.height} px, {size} -> {os.path.splitext(out)[0]}.png")


def set_slot(folder, game, part, slot, key, glow=None, tint=None):
    path = game.image_name(resolve(folder, key))
    if not path:
        sys.exit(f"{key}: not a texture in the game's pk3s")
    density = json.load(open(os.path.join(folder, "build/density.json")))
    d = density["per_texture"].get(path)
    measured = d is not None
    d = d or density["texels_per_metre"]
    w, h = game.image(path).size
    manifest_path = os.path.join(folder, "tex", f"{part}.json")
    os.makedirs(os.path.dirname(manifest_path), exist_ok=True)
    manifest = json.load(open(manifest_path)) if os.path.exists(manifest_path) else {}
    entry = {"texture": path, "size": [round(w / d, 4), round(h / d, 4)], "density": d, "measured": measured}
    if glow:
        entry["glow"] = game.image_name(glow) or sys.exit(f"{glow}: not in the pk3s")
    if tint:
        entry["tint"] = tint
    manifest[slot] = entry
    json.dump(manifest, open(manifest_path, "w"), indent=1)
    print(f"{part}.{slot} = {path}: {entry['size'][0]:.2f} x {entry['size'][1]:.2f} m"
          + ("" if measured else f" (not measured: the median {d} texels/m)"))


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    cmd, folder = sys.argv[1], project(sys.argv[2])[0]
    game = Game(machine()["base"])
    if cmd == "scan":
        scan(folder, game)
    elif cmd == "measure":
        measure(folder, game)
    elif cmd == "show":
        show(folder, game, sys.argv[3:])
    elif cmd == "set":
        args = sys.argv[3:]
        opt = {k: args[args.index(k) + 1] for k in ("--glow", "--tint") if k in args}
        pos = [a for i, a in enumerate(args) if a not in opt.values() and a not in ("--glow", "--tint")]
        set_slot(folder, game, *pos[:3], glow=opt.get("--glow"), tint=opt.get("--tint"))
    else:
        sys.exit(__doc__)
