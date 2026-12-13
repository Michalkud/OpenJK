#!/usr/bin/env python3
"""Check a built map, then hand it over.

  check.py walk <project>    can the player (30 units wide, steps 18) walk from the start to every spot and
                             use spot? 2D, over the clip brushes; writes build/walk.png (white = blocked)
  check.py game <project>    runs the game on the map with a console script: at every spot it stands, walks,
                             jumps and takes a screenshot; at every use spot it waits, then presses use.
                             Prints a table, writes build/gametest/shots.png. Needs "game" in the machine settings.
  check.py play <project>    starts the game on the map for a person to play (a window)

Spots are "spots" in jk2map.json: {"Hall": [x, y, yaw]} in metres, at floor level.
"""
import collections, json, math, os, re, shutil, subprocess, sys, time

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import machine, project  # noqa: E402


def brushes(folder, name):
    text = open(os.path.join(folder, "build/fs/base/maps", name + ".map")).read()
    world = text[:text.index("}\n}\n") + 2]                 # the worldspawn: its last brush, then its end
    for b in re.findall(r"\{\n((?:\(.*\n)+)\}", world):
        if "system/clip" in b:
            yield [tuple(map(float, m.split())) for m in re.findall(r"\( ([^()]+) \)", b)]


def hull(pts):
    pts = sorted(set(pts))
    if len(pts) < 3:
        return pts
    cr = lambda o, a, b: (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lo, up = [], []
    for q in pts:
        while len(lo) > 1 and cr(lo[-2], lo[-1], q) <= 0:
            lo.pop()
        lo.append(q)
    for q in reversed(pts):
        while len(up) > 1 and cr(up[-2], up[-1], q) <= 0:
            up.pop()
        up.append(q)
    return lo[:-1] + up[:-1]


def walk(folder, p):
    u, cell = p["units_per_metre"], 2.0
    placed = json.load(open(os.path.join(folder, "build/spots.json")))
    solid = list(brushes(folder, p["name"]))
    xs = [q[0] for b in solid for q in b]
    ys = [q[1] for b in solid for q in b]
    x0, y0 = min(xs), min(ys)
    w, h = int((max(xs) - x0) / cell) + 2, int((max(ys) - y0) / cell) + 2
    img = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(img)
    for b in solid:
        z = [q[2] for q in b]
        if max(z) <= 18 or min(z) >= 64:             # steps under 18 and things above the head don't block
            continue
        poly = hull([((q[0] - x0) / cell, (q[1] - y0) / cell) for q in b])
        if len(poly) > 2:
            d.polygon(poly, fill=255, outline=255)
    r = int(15 / cell)
    grid = np.array(img.filter(ImageFilter.MaxFilter(2 * r + 1))) > 0
    at = lambda x, y: (int((x - x0) / cell), int((y - y0) / cell))
    sx, sy = at(*placed["start"][:2])
    seen = np.zeros_like(grid)
    if grid[sy, sx]:
        sys.exit("the start is inside a brush")
    seen[sy, sx] = True
    q = collections.deque([(sx, sy)])
    while q:
        x, y = q.popleft()
        for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
            if 0 <= nx < w and 0 <= ny < h and not grid[ny, nx] and not seen[ny, nx]:
                seen[ny, nx] = True
                q.append((nx, ny))
    k = int(20 / cell)
    targets = {n: (v[0] * u, v[1] * u) for n, v in p["spots"].items()}
    targets.update({n: v[:2] for n, v in placed.items() if n.startswith("use") and not n.endswith("_to")})
    bad = 0
    for n, (x, y) in targets.items():
        cx, cy = at(x, y)
        ok = seen[max(cy - k, 0):cy + k + 1, max(cx - k, 0):cx + k + 1].any()
        bad += not ok
        print(f"{n:24} {'reachable' if ok else 'NOT reachable'}")
    pic = np.stack([grid * 255, seen * 160, seen * 0], -1).astype(np.uint8)
    Image.fromarray(pic[::-1]).save(os.path.join(folder, "build/walk.png"))
    print("build/walk.png: white blocked (with the player's width), green reachable")
    return bad


def run_game(folder, p, m, script, seconds, play=False):
    g = m.get("game") or sys.exit("no 'game' in the machine settings: see doctor.py")
    home = os.path.join(folder, "build/gametest" if not play else "build/play")
    if not play:
        shutil.rmtree(home, ignore_errors=True)
    os.makedirs(os.path.join(home, "base"), exist_ok=True)
    shutil.copy(os.path.join(folder, "build", f"zz_{p['name']}.pk3"), os.path.join(home, "base"))
    for extra in g.get("extra_base", []):       # e.g. a renderer's normal maps folder, linked in
        link = os.path.join(home, "base", os.path.basename(extra.rstrip("/")))
        if not os.path.exists(link):
            os.symlink(os.path.expanduser(extra), link)
    args = [os.path.expanduser(g["play_exe" if play and "play_exe" in g else "exe"]),
            "+set", "fs_basepath", os.path.expanduser(g["basepath"]), "+set", "fs_homepath", home,
            "+set", "com_skipIntroVideo", "1", "+set", "logfile", "2"]
    args += g.get("play_args" if play else "test_args", [])
    if script:
        open(os.path.join(home, "base", "maptest.cfg"), "w").write(script)
        args += ["+devmap", p["name"], "+exec", "maptest.cfg"]
    else:
        args += ["+devmap", p["name"]]
    env = dict(os.environ, **g.get("env", {}))
    if play:
        subprocess.Popen(args, env=env, stdout=open(os.path.join(home, "out.log"), "w"), stderr=subprocess.STDOUT)
        print("started; console log:", os.path.join(home, "base/qconsole.log"))
        return None
    proc = subprocess.Popen(args, env=env, stdout=open(os.path.join(home, "out.log"), "w"), stderr=subprocess.STDOUT)
    end = time.time() + seconds
    while proc.poll() is None and time.time() < end:
        time.sleep(1)
    if proc.poll() is None:
        proc.kill()
    log = os.path.join(home, "base/qconsole.log")
    return open(log if os.path.exists(log) else os.path.join(home, "out.log"), errors="replace").read(), home


def game(folder, p, m):
    u = p["units_per_metre"]
    placed = json.load(open(os.path.join(folder, "build/spots.json")))
    lines = ["wait 600", "com_maxfps 60", "cg_draw2D 0", "cg_drawGun 0", "cg_fov 90"]
    mark = lambda t: lines.extend([f"echo MARK {t}", "viewpos"])
    for i, (n, v) in enumerate(p["spots"].items()):
        yaw = v[2] if len(v) > 2 else 0
        lines += [f"setviewpos {v[0] * u:.0f} {v[1] * u:.0f} {(v[3] if len(v) > 3 else 0) * u + 40:.0f} {yaw}",
                  "wait 150"]
        mark(f"s{i}_stand")
        lines += [f"screenshot spot{i:02d}", "wait 30", "+forward", "wait 60", "-forward", "wait 30"]
        mark(f"s{i}_walk")
        lines += ["+moveup", "wait 20"]
        mark(f"s{i}_jump")
        lines += ["-moveup", "wait 120"]
        mark(f"s{i}_land")
    for n, at in placed.items():
        if n.startswith("use") and not n.endswith("_to"):
            lines += [f"setviewpos {at[0]} {at[1]} {at[2] + 40} 0", "wait 150"]
            mark(f"{n}_nouse")
            lines += ["+use", "wait 10", "-use", "wait 60"]
            mark(f"{n}_used")
    lines.append("quit")
    out = run_game(folder, p, m, "\n".join(lines) + "\n", 60 + 8 * len(p["spots"]) + 5 * len(placed))
    if not out:
        return 1
    log, home = out
    pos, key = {}, None
    for line in log.splitlines():
        mk = re.search(r"MARK (\S+)", line)
        if mk:
            key = mk.group(1)
            continue
        mp = re.search(r"\((-?\d+) (-?\d+) (-?\d+)\)", line)
        if mp and key:
            pos[key] = tuple(map(int, mp.groups()))
            key = None
    errors = [l for l in log.splitlines() if re.search(r"ERROR|Sys_Error|ERR_DROP|MAX_\w+ hit", l)]
    print(f"{'spot':22} {'eye z':>6} {'walked':>7} {'jump':>5} {'landed z':>9}  verdict")
    bad = 0
    for i, n in enumerate(p["spots"]):
        s, w, j, l = (pos.get(f"s{i}_{t}") for t in ("stand", "walk", "jump", "land"))
        if None in (s, w, j, l):
            print(f"{n:22} no position logged")
            bad += 1
            continue
        dist = math.hypot(w[0] - s[0], w[1] - s[1])
        floor = (p["spots"][n][3] if len(p["spots"][n]) > 3 else 0) * u
        ok = abs(s[2] - floor - 62) < 8 and dist > 20 and j[2] - w[2] > 8 and abs(l[2] - w[2]) < 30
        bad += not ok
        print(f"{n:22} {s[2]:6} {dist:7.0f} {j[2] - w[2]:5} {l[2]:9}  {'ok' if ok else 'CHECK'}")
    for n, to in placed.items():
        if n.endswith("_to"):
            a, b = pos.get(n[:-3] + "_nouse"), pos.get(n[:-3] + "_used")
            ok = a and b and math.hypot(a[0] - to[0], a[1] - to[1]) > 40 and math.hypot(b[0] - to[0], b[1] - to[1]) < 40
            bad += not ok
            print(f"{n[:-3]:22} stays without use: {a}, after use: {b}, target {to}  {'ok' if ok else 'CHECK'}")
    shots = sorted(f for f in os.listdir(os.path.join(home, "base/screenshots")) if f.startswith("spot")) \
        if os.path.isdir(os.path.join(home, "base/screenshots")) else []
    if shots:
        sheet = Image.new("RGB", (400 * min(3, len(shots)), 300 * math.ceil(len(shots) / 3)))
        for i, f in enumerate(shots):
            im = Image.open(os.path.join(home, "base/screenshots", f)).convert("RGB").resize((400, 300))
            ImageDraw.Draw(im).text((6, 6), list(p["spots"])[i] if i < len(p["spots"]) else f, fill=(255, 255, 0))
            sheet.paste(im, (400 * (i % 3), 300 * (i // 3)))
        sheet.save(os.path.join(folder, "build/gametest/shots.png"))
        print("screenshots: build/gametest/shots.png")
        pairs = [(n, os.path.join(folder, p["refs"][n]), os.path.join(home, "base/screenshots", f))
                 for n, f in zip(p["spots"], shots) if n in p["refs"]]
        if pairs:                                   # the reference picture next to the game at the same place
            sheet = Image.new("RGB", (800, 300 * len(pairs)))
            for i, (n, ref, shot) in enumerate(pairs):
                for j, path in enumerate((ref, shot)):
                    im = Image.open(path).convert("RGB")
                    im.thumbnail((400, 300))
                    sheet.paste(im, (400 * j, 300 * i))
                ImageDraw.Draw(sheet).text((406, 300 * i + 6), n, fill=(255, 255, 0))
            sheet.save(os.path.join(folder, "build/gametest/compare.png"))
            print("reference | game: build/gametest/compare.png")
    print("errors in the log:", errors[:5] or "none")
    print("eye z should be about 62 above the floor; a walk under 20 means stuck; 'land' back near 'walk' z")
    return bad + len(errors)


if __name__ == "__main__":
    if len(sys.argv) < 3 or sys.argv[1] not in ("walk", "game", "play"):
        sys.exit(__doc__)
    folder, p = project(sys.argv[2])
    if sys.argv[1] == "walk":
        sys.exit(walk(folder, p))
    m = machine()
    if sys.argv[1] == "game":
        sys.exit(game(folder, p, m))
    run_game(folder, p, m, None, 0, play=True)
