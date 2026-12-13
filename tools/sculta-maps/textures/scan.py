#!/usr/bin/env python3
"""Inventory and decode every texture in Jedi Knight (GOB/MAT) and Jedi Outcast (PK3).
Writes build/textures.csv and numbered contact sheets; load(id) is reused by extract.py. Read-only on game data."""
import csv, glob, io, os, re, struct, zipfile
from PIL import Image, ImageDraw

ROOT = os.path.expanduser("~/jedi-coop")
JK2 = ROOT + "/jk2-data/Star Wars Jedi Knight II - Jedi Outcast/GameData/base"


def gob(path):
    f = open(path, "rb")
    f.seek(struct.unpack("<I", f.read(12)[8:12])[0])
    out = {}
    for _ in range(struct.unpack("<I", f.read(4))[0]):
        off, size = struct.unpack("<II", f.read(8))
        name = f.read(128).split(b"\0")[0].decode("latin1").lower().replace("\\", "/")
        out[name] = (path, off, size)
    return out


def read(entry):
    path, off, size = entry
    with open(path, "rb") as f:
        f.seek(off)
        return f.read(size)


jk1 = {}
for p in sorted(glob.glob(ROOT + "/Star Wars Jedi Knight/**/*.[gG][oO][bB]", recursive=True)):
    jk1.update(gob(p))

# a MAT is 8-bit indexed: take the palette of the first level that uses it
palettes = {os.path.basename(n): read(e)[64:64 + 768] for n, e in jk1.items() if n.endswith(".cmp")}
used_with = {}
for n, e in sorted(jk1.items()):
    if n.endswith(".jkl"):
        text = read(e).decode("latin1").lower()
        cmp_ = next((c for c in re.findall(r"[\w\-]+\.cmp", text) if c in palettes), None)
        for m in re.findall(r"[\w\-]+\.mat", text):
            used_with.setdefault(m, cmp_)


def decode_mat(name):
    data = read(jk1[name])
    magic, rev, _type, n_info, n_tex = struct.unpack_from("<4sIIII", data)
    is16, bpp = struct.unpack_from("<II", data, 20)
    if magic != b"MAT " or n_tex == 0 or is16 or bpp != 8:
        return None
    p = 76
    for _ in range(n_info):
        kind = struct.unpack_from("<I", data, p)[0]
        p += 24 + (16 if kind & 8 else 0)
    w, h = struct.unpack_from("<II", data, p)
    im = Image.frombytes("P", (w, h), data[p + 24:p + 24 + w * h])
    pal = palettes.get(used_with.get(os.path.basename(name))) or palettes.get("dflt.cmp") or next(iter(palettes.values()))
    im.putpalette(pal)
    return im.convert("RGB")


jk2 = {}
for p in sorted(glob.glob(JK2 + "/assets*.pk3")):
    z = zipfile.ZipFile(p)
    for n in z.namelist():
        if n.lower().startswith("textures/") and n.lower().endswith((".jpg", ".tga", ".png")):
            jk2[n.lower()] = (z, n)


def load(tid):
    """tid is 'jk1:<gob path>' or 'jk2:<pk3 path>'."""
    game, name = tid.split(":", 1)
    if game == "jk1":
        return decode_mat(name)
    z, n = jk2[name]
    return Image.open(io.BytesIO(z.read(n))).convert("RGB")


def sheets(prefix, items, cols=12, rows=10, cell=104):
    for s in range(0, len(items), cols * rows):
        page = items[s:s + cols * rows]
        img = Image.new("RGB", (cols * cell, ((len(page) - 1) // cols + 1) * cell), (255, 0, 255))
        d = ImageDraw.Draw(img)
        for i, (idx, im) in enumerate(page):
            x, y = (i % cols) * cell, (i // cols) * cell
            img.paste(im.resize((cell - 2, cell - 2), Image.LANCZOS), (x + 1, y + 1))
            d.rectangle([x + 1, y + 1, x + 29, y + 11], fill=(0, 0, 0))
            d.text((x + 3, y + 1), str(idx), fill=(255, 255, 0))
        img.save(f"{ROOT}/cockpit-demo/build/{prefix}_{s // (cols * rows):02d}.png")


if __name__ == "__main__":
    os.makedirs("build", exist_ok=True)
    rows, thumbs, failed = [], {"jk1": [], "jk2": []}, 0
    tids = ["jk1:" + n for n in sorted(jk1) if n.endswith(".mat")] + ["jk2:" + n for n in sorted(jk2)]
    for tid in tids:
        try:
            im = load(tid)
        except Exception:
            im = None
        if im is None:
            failed += 1
            continue
        idx = len(rows)
        rows.append((idx, tid, im.width, im.height))
        if min(im.size) >= 32:
            thumbs[tid[:3]].append((idx, im.resize((102, 102))))
    with open("build/textures.csv", "w") as f:
        w = csv.writer(f)
        w.writerow(("id", "texture", "width", "height"))
        w.writerows(rows)
    for game, items in thumbs.items():
        sheets(game, items)
    print(f"decoded {len(rows)} textures, skipped {failed} (solid colour / unreadable); "
          f"on sheets: jk1 {len(thumbs['jk1'])}, jk2 {len(thumbs['jk2'])}")
