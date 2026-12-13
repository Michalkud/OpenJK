#!/usr/bin/env python3
"""Reference photos and videos of the place to build. They stay in <project>/refs/, local: never commit them.

  refs.py frames <project> [--every S] [--max N]   videos in refs/ -> refs/frames/<video>_NNNN.jpg: a frame at
                                                   every scene change (or every S seconds), at most N per video
  refs.py sheets <project>                         every photo and frame -> numbered contact sheets
                                                   build/refs_NN.png and build/refs.csv (id, path, size)
  refs.py match <project> <id|path> x0 y0 x1 y1    game textures closest in colour and contrast to that part of
                                                   the picture (pixels, or fractions 0..1) -> list + build/match.png
Needs ffmpeg for videos.
"""
import csv, json, math, os, shutil, subprocess, sys

import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import Game, lin, machine, project  # noqa: E402

PHOTO = (".jpg", ".jpeg", ".png", ".webp", ".bmp", ".heic")
VIDEO = (".mp4", ".mov", ".mkv", ".webm", ".avi", ".m4v")


def frames(folder, every=None, most=60):
    if not shutil.which("ffmpeg"):
        sys.exit("ffmpeg is needed for videos (brew install ffmpeg / apt install ffmpeg)")
    refs = os.path.join(folder, "refs")
    out = os.path.join(refs, "frames")
    os.makedirs(out, exist_ok=True)
    videos = [f for f in sorted(os.listdir(refs)) if f.lower().endswith(VIDEO)]
    if not videos:
        sys.exit(f"no videos in {refs}")
    for v in videos:
        stem = os.path.splitext(v)[0]
        pick = f"fps=1/{every}" if every else "select='gt(scene,0.28)'"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", os.path.join(refs, v), "-vf",
                        f"{pick},scale='min(1280,iw)':-2", "-vsync", "vfr", "-frames:v", str(most * 3), "-q:v", "3",
                        os.path.join(out, f"{stem}_%04d.jpg")], check=True)
        got = sorted(f for f in os.listdir(out) if f.startswith(stem + "_"))
        kept, last = [], None
        for name in got:                                  # drop near repeats, then thin to `most`
            small = np.asarray(Image.open(os.path.join(out, name)).convert("L").resize((32, 18)), float)
            if last is not None and np.abs(small - last).mean() < 6:
                os.remove(os.path.join(out, name))
                continue
            kept.append(name)
            last = small
        if len(kept) > most:
            keep = set(kept[int(i * len(kept) / most)] for i in range(most))
            for name in kept:
                if name not in keep:
                    os.remove(os.path.join(out, name))
        print(f"{v}: {min(len(kept), most)} frames in refs/frames/")


def listing(folder):
    refs = os.path.join(folder, "refs")
    out = []
    for root, _, files in sorted(os.walk(refs)):
        for f in sorted(files):
            if f.lower().endswith(PHOTO):
                out.append(os.path.relpath(os.path.join(root, f), folder))
    return out


def sheets(folder):
    paths = listing(folder)
    if not paths:
        sys.exit("no photos or frames in refs/ (videos: run 'refs.py frames' first)")
    os.makedirs(os.path.join(folder, "build"), exist_ok=True)
    rows = []
    W, H, cols, per = 320, 200, 4, 16
    for s in range(0, len(paths), per):
        page = paths[s:s + per]
        sheet = Image.new("RGB", (cols * W, math.ceil(len(page) / cols) * (H + 16)), (20, 20, 20))
        d = ImageDraw.Draw(sheet)
        for i, p in enumerate(page):
            im = Image.open(os.path.join(folder, p)).convert("RGB")
            rows.append({"id": s + i, "path": p, "width": im.width, "height": im.height})
            im.thumbnail((W - 4, H - 4))
            x, y = i % cols * W, i // cols * (H + 16)
            sheet.paste(im, (x + 2, y + 16))
            d.text((x + 3, y + 2), f"{s + i}  {os.path.basename(p)[:36]}", fill=(255, 255, 0))
        sheet.save(os.path.join(folder, f"build/refs_{s // per:02d}.png"))
    with open(os.path.join(folder, "build/refs.csv"), "w", newline="") as f:
        w = csv.DictWriter(f, ["id", "path", "width", "height"])
        w.writeheader()
        w.writerows(rows)
    print(f"{len(paths)} pictures on {math.ceil(len(paths) / per)} sheets build/refs_NN.png (number = id)")


def stats(rgb):
    """Mean linear colour and contrast (spread of brightness) of an image."""
    a = lin(np.asarray(rgb.convert("RGB").resize((48, 48)), float) / 255).reshape(-1, 3)
    y = a @ [0.2126, 0.7152, 0.0722]
    return a.mean(0), float(y.std() / max(y.mean(), 1e-3))


def match(folder, key, box, n=12):
    path = key
    if key.isdigit():
        path = next(r["path"] for r in csv.DictReader(open(os.path.join(folder, "build/refs.csv"))) if r["id"] == key)
    im = Image.open(os.path.join(folder, path)).convert("RGB")
    box = [float(v) for v in box]
    if max(box) <= 1:
        box = [box[0] * im.width, box[1] * im.height, box[2] * im.width, box[3] * im.height]
    crop = im.crop(tuple(int(v) for v in box))
    want, contrast = stats(crop)
    game = Game(machine()["base"])
    cache_path = os.path.join(folder, "build/texture_stats.json")
    cache = json.load(open(cache_path)) if os.path.exists(cache_path) else {}
    rows = list(csv.DictReader(open(os.path.join(folder, "build/textures.csv"))))
    density = json.load(open(os.path.join(folder, "build/density.json")))["per_texture"]
    for r in rows:
        if r["texture"] not in cache and min(int(r["width"]), int(r["height"])) >= 64:
            mean, c = stats(game.image(r["texture"]))
            cache[r["texture"]] = [mean.tolist(), c]
    json.dump(cache, open(cache_path, "w"))
    # compare colour as hue and brightness separately: photos are lit differently from the game
    def score(mean, c):
        mean = np.array(mean)
        hue = np.linalg.norm(mean / max(mean.sum(), 1e-4) - want / max(want.sum(), 1e-4))
        bright = abs(math.log((mean.sum() + 1e-3) / (want.sum() + 1e-3)))
        return hue * 6 + bright * 0.5 + abs(c - contrast) * 0.8
    ranked = sorted((score(*cache[r["texture"]]) + (0 if r["texture"] in density else 0.3), r) for r in rows
                    if r["texture"] in cache)[:n]
    sheet = Image.new("RGB", (160 * (n + 1), 180), (20, 20, 20))
    d = ImageDraw.Draw(sheet)
    crop.thumbnail((156, 156))
    sheet.paste(crop, (2, 22))
    d.text((4, 4), "photo", fill=(255, 255, 0))
    for i, (s, r) in enumerate(ranked):
        sheet.paste(game.image(r["texture"]).resize((156, 156)), (160 * (i + 1) + 2, 22))
        d.text((160 * (i + 1) + 4, 4), f"{r['id']} {r['texture'].split('/')[-2][:14]}", fill=(255, 255, 0))
        print(f"{r['id']:>5}  {r['texture']:52} {s:.2f}" + ("" if r["texture"] in density else "  (not measured)"))
    sheet.save(os.path.join(folder, "build/match.png"))
    print("build/match.png: the photo region, then the candidates. Look before choosing: colour is only a hint.")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    cmd, folder = sys.argv[1], project(sys.argv[2])[0]
    args = sys.argv[3:]
    if cmd == "frames":
        opt = lambda k, d: float(args[args.index(k) + 1]) if k in args else d
        frames(folder, opt("--every", None), int(opt("--max", 60)))
    elif cmd == "sheets":
        sheets(folder)
    elif cmd == "match" and len(args) == 5:
        match(folder, args[0], args[1:])
    else:
        sys.exit(__doc__)
