#!/usr/bin/env python3
"""The cockpit again, built the way a game level is: flat brushes, few sides, all detail in the textures.
Writes level.sculta and tex/level.json (texture, size in metres at the density measured in the shipped levels)."""
import csv, json, math, re, subprocess, sys
from scan import load

density = json.load(open("build/density.json"))
by_index = {int(a): b for a, b, c, d in list(csv.reader(open("build/textures.csv")))[1:]}

# Panel textures for each surface, by contact-sheet index, chosen from what ships at a size that fits it.
# A second number is the glow layer.
PANELS = {
    "outcast": {"wall": [(2879,), (2517,)], "low": [(2884, 2885), (2886, 2887)], "fwd_hi": [(2886, 2887), (2884, 2885)],
                "fwd_lo": [(2882, 2883), (2886, 2887)], "desk": [(2884, 2885), (2886, 2887)], "pedestal": [(2886, 2887)]},
    "jediknight": {"wall": [(1222,), (1274,), (1270,)], "low": [(1838,)], "fwd_hi": [(1838,)], "fwd_lo": [(1222,)],
                   "desk": [(1838,)], "pedestal": [(1274,)]},
}
# tiled surfaces
TILED = {
    "outcast": dict(hull=2314, panel=2311, bulk=2312, ceil_lo=2387, ceil_hi=2082, roof=2311, floor=2399, black=2671,
                    trim=2932, frame=2401, frame2=2562, sill=2583, copper=2401, seat=2111, seat2=2111, metal=2932),
    "jediknight": dict(hull=1209, panel=1206, bulk=1334, ceil_lo=1244, ceil_hi=1232, roof=1206, floor=1249, black=1293,
                       trim=1211, frame=1207, frame2=1211, sill=1334, copper=1211, seat=1533, seat2=1533, metal=1211),
}
GAME = sys.argv[1] if len(sys.argv) > 1 else None
L, manifest = [], {}


def texture(slot, ids):
    """Register a slot; returns the size in metres one copy covers at the density measured in the levels."""
    files = []
    for i in ids:
        tid = by_index[i]
        im = load(tid)
        name = "tex/" + re.sub(r"[^a-z0-9]+", "_", tid.lower()) + "_full.png"
        im.save(name)
        files.append(name)
    tid = by_index[ids[0]]
    w, h = load(tid).size
    measured = density[GAME]["per_texture"].get(tid)
    per_m = measured or (density[GAME]["texels_per_metre"] if GAME == "outcast" else 32)
    manifest[slot] = {"map": files[0], "glow": files[1] if len(files) > 1 else None, "size": [w / per_m, h / per_m],
                      "density": round(per_m, 1), "measured": bool(measured), "pixel": GAME == "jediknight"}
    return manifest[slot]["size"]


def panels(surface, run, height, place):
    """Lay whole textures side by side along a surface, centred; whatever is left shows the backing brush."""
    laid, used, k = [], 0.0, 0
    seq = PANELS[GAME][surface]
    while True:
        ids = seq[k % len(seq)]
        slot = f"p{ids[0]}"
        w, h = manifest[slot]["size"] if slot in manifest else texture(slot, ids)
        if laid and used + w > run * 1.03:
            break
        laid.append((slot, min(w, run), min(h, height), w, h))
        used += min(w, run)
        k += 1
    u = -used / 2
    for slot, bw, bh, w, h in laid:
        place(u + bw / 2, bw - 0.004, bh, slot)
        u += bw
    report.setdefault(surface, f"{len(laid)} panels fill {used / run:.0%} of the run; "
                      + "shown height " + "/".join(sorted({f"{bh / h:.0%}" for _, _, bh, _, h in laid})))


report = {}

# slot -> flat colour used when textures are off (each must differ, or Sculta merges the materials)
SLOTS = ["bulk", "ceil_lo", "ceil_hi", "roof", "floor", "hull", "panel", "black", "trim", "frame", "frame2", "sill",
         "copper", "seat", "seat2", "metal", "strip", "red", "green"]
FLAT = {"seat": (0.6, 0.45, 0.24), "seat2": (0.72, 0.56, 0.31), "frame": (0.64, 0.61, 0.54), "strip": (1, 0.98, 0.94),
        "red": (1, 0.1, 0.08), "green": (0.2, 1, 0.45), "black": (0.04, 0.04, 0.05), "floor": (0.11, 0.11, 0.12)}
GLOWS = {"strip": 3.0, "red": 1.6, "green": 1.5}


def f(v):
    return f"{v:.4f}".rstrip("0").rstrip(".") or "0"


def tup(p):
    return "(" + ", ".join(f(v) for v in p) + ")"


def mat(slot):
    if slot not in SLOTS:
        SLOTS.append(slot)
    c = FLAT.get(slot, (0.2, 0.21, 0.23))
    s = f'mat("{slot}", color={c}, metallic=0.1, roughness={0.5 + SLOTS.index(slot) * 0.003:.3f}'
    if slot in GLOWS:
        s += f", emissive={c}, emissive_strength={GLOWS[slot]}"
    return s + ")"


n_parts = 0


def part(expr, slot):
    global n_parts
    n_parts += 1
    L.append(f"b{n_parts} = {expr} | {mat(slot)}")


def box(size, at, slot, rot=None):
    if rot:
        part(f"box({f(size[0])}, {f(size[1])}, {f(size[2])}) | rot{tup(rot)} | move{tup(at)}", slot)
    else:
        part(f"box({f(size[0])}, {f(size[1])}, {f(size[2])}, at={tup(at)})", slot)


def beam(points, r, slot):
    part(f"tube([{', '.join(tup(p) for p in points)}], r={f(r)}, segs=6)", slot)


# ---------------------------------------------------------------- room
box((3.7, 5.2, 0.1), (0, 2.1, -0.05), "floor")
box((3.9, 0.1, 3.5), (0, -0.47, 1.75), "hull")
for i, x in enumerate((-0.875, 0.875)):
    box((1.74, 0.04, 2.2), (x, -0.40, 1.1), "bulk")
box((2.4, 3.5, 0.08), (0, 1.35, 3.36), "roof")
box((2.6, 0.08, 0.7), (0, 3.14, 3.72), "hull")

for sx in (-1, 1):
    box((0.08, 3.15, 2.2), (sx * 1.86, 1.2, 1.1), "hull")
    box((0.06, 3.1, 0.86), (sx * 1.79, 1.2, 1.505), "panel")
    panels("wall", 3.1, 0.86, lambda u, w, h, slot: box((0.012, w, h), (sx * 1.754, 1.2 + u, 1.505), slot))
    box((0.1, 0.07, 0.9), (sx * 1.77, 2.75, 1.505), "trim")

    # sloped lower console: two flat bays
    bx, bz, ax, az = 1.34, 0.64, 1.77, 1.08
    ln, ang = math.hypot(ax - bx, az - bz), math.degrees(math.atan2(az - bz, ax - bx))
    box((ln, 3.1, 0.05), (sx * (ax + bx) / 2, 1.2, (az + bz) / 2), "panel", (0, -sx * ang, 0))
    nx, nz = -sx * math.sin(math.radians(ang)), math.cos(math.radians(ang))
    panels("low", 3.1, ln, lambda u, w, h, slot: box(
        (h, w, 0.012), (sx * (ax + bx) / 2 + 0.031 * nx, 1.2 + u, (az + bz) / 2 + 0.031 * nz), slot, (0, -sx * ang, 0)))
    box((0.3, 3.1, 0.54), (sx * 1.52, 1.2, 0.27), "panel")

    box((0.06, 3.1, 0.17), (sx * 1.76, 1.2, 2.05), "strip")
    box((0.035, 3.1, 0.055), (sx * 1.35, 1.2, 0.575), "strip")
    box((0.09, 3.15, 0.05), (sx * 1.75, 1.2, 1.94), "trim")
    box((0.09, 3.15, 0.05), (sx * 1.75, 1.2, 2.165), "trim")

    pts = [(1.80, 2.18), (1.52, 2.62), (1.02, 3.02)]
    for slot, ((x0, z0), (x1, z1)) in zip(("ceil_lo", "ceil_hi"), zip(pts, pts[1:])):
        run = math.hypot(x0 - x1, z1 - z0)
        a = math.degrees(math.atan2(z1 - z0, x0 - x1))
        box((run, 3.3, 0.05), (sx * (x0 + x1) / 2, 1.3, (z0 + z1) / 2), slot, (0, sx * a, 0))
    box((0.12, 3.5, 0.42), (sx * 1.10, 1.35, 3.19), "hull")

    # forward angled console
    A, B = (sx * 1.78, 2.66), (sx * 1.02, 3.66)
    ex, ey = B[0] - A[0], B[1] - A[1]
    run, yaw = math.hypot(ex, ey), math.degrees(math.atan2(ey, ex))
    mx, my = (A[0] + B[0]) / 2, (A[1] + B[1]) / 2
    box((run, 0.1, 1.31), (mx, my, 0.655), "panel", (0, 0, yaw))
    dx, dy = ex / run, ey / run
    nx, ny = (-dy, dx) if dy * mx - dx * my + dx * 1.0 > 0 else (dy, -dx)     # toward the cabin
    for surface, z, height in (("fwd_hi", 1.09, 0.44), ("fwd_lo", 0.45, 0.82)):
        along = 1 if (dx > 0) else -1
        panels(surface, run, height, lambda u, w, h, slot: box(
            (w, 0.012, h), (mx + u * dx * along + 0.057 * nx, my + u * dy * along + 0.057 * ny, z), slot, (0, 0, yaw)))
    box((run + 0.04, 0.15, 0.05), (mx, my, 1.335), "trim", (0, 0, yaw))

# ---------------------------------------------------------------- main console
box((2.02, 0.42, 0.34), (0, 3.62, 0.64), "panel")
c, s = math.cos(math.radians(50)), math.sin(math.radians(50))
box((2.04, 0.55, 0.05), (0, 3.3 + 0.275 * c + 0.02 * s, 0.80 + 0.275 * s - 0.02 * c), "panel", (50, 0, 0))
panels("desk", 2.04, 0.55, lambda u, w, h, slot: box(
    (w, h, 0.012), (u, 3.3 + 0.275 * c - 0.011 * s, 0.80 + 0.275 * s + 0.011 * c), slot, (50, 0, 0)))
for u, m in ((-0.08, "metal"), (0.0, "metal"), (0.08, "metal"), (0.23, "black")):
    beam([(u, 3.47, 1.0), (u, 3.49, 1.17)], 0.018, m)
for u in (0.13, 0.33):
    box((0.035, 0.3, 0.02), (u, 3.3 + 0.34 * c - 0.02 * s, 0.80 + 0.34 * s + 0.02 * c), "green", (50, 0, 0))
box((0.74, 0.34, 0.66), (0, 3.56, 0.33), "black")
panels("pedestal", 0.5, 0.54, lambda u, w, h, slot: box((w, 0.012, h), (u, 3.381, 0.37), slot))
box((2.3, 0.16, 0.42), (0, 4.42, 1.17), "sill")
box((2.5, 0.2, 1.0), (0, 4.5, 0.48), "panel")

# ---------------------------------------------------------------- canopy: 12-sided frames
RINGS = [(0.63, 4.75, 1.80), (1.10, 4.45, 1.80), (1.55, 3.95, 1.77), (2.02, 3.22, 1.62)]


def cp(i, deg):
    R, y, zc = RINGS[i]
    a = math.radians(deg)
    return (R * math.cos(a), y, zc + R * math.sin(a))


def band(i, width, depth, a0, a1, slot, step=30, grow=0.0):
    """Flat polygonal arch in the X/Z plane (extruded, then stood upright)."""
    R, y, zc = RINGS[i]
    n = max(2, round((a1 - a0) / step))
    angles = [math.radians(a0 + (a1 - a0) * k / n) for k in range(n + 1)]
    ring = lambda r: [(r * math.cos(a), r * math.sin(a)) for a in angles]
    outer, inner = R + grow + width / 2, R + grow - width / 2
    if a1 - a0 >= 360:
        shape = f"extrude2d([{', '.join(map(tup, ring(outer)[:-1]))}], 0, {f(depth)}, holes=[[{', '.join(map(tup, ring(inner)[:-1]))}]])"
    else:
        shape = f"extrude2d([{', '.join(map(tup, ring(outer) + ring(inner)[::-1]))}], 0, {f(depth)})"
    part(f"{shape} | rot(90, 0, 0) | move(0, {f(y + depth / 2)}, {f(zc)})", slot)


band(0, 0.12, 0.1, 0, 360, "frame")
band(1, 0.13, 0.1, -30, 210, "frame")
band(2, 0.10, 0.1, -20, 200, "frame2")
band(3, 0.20, 0.14, -15, 195, "frame2")
band(3, 0.50, 0.14, -15, 195, "hull", grow=0.34)
for a in (90, 150, 30, 210, -30):
    beam([cp(0, a), cp(1, a)], 0.04, "frame")
for a in (60, 120, 160, 20, -10, 190):
    beam([cp(1, a), cp(2, a), cp(3, a)], 0.055, "frame")

beam([(-1.62, 2.85, 2.05), (-1.05, 2.95, 2.95), (-0.55, 3.0, 2.95), (-0.34, 3.1, 3.3)], 0.035, "copper")
beam([(0.45, 3.1, 3.4), (0.62, 3.0, 3.0), (1.2, 2.95, 2.75)], 0.03, "copper")
for sx in (-1, 1):
    part(f"cyl(0.06, 0.06, segs=8, axis=x, at=({f(sx * 1.74)}, 1.55, 1.75))", "red")

# ---------------------------------------------------------------- seats, at prop-model detail
SEATS = [(-0.71, 2.34, 0.0, -9), (0.73, 2.34, 0.0, 9), (-0.80, 1.27, -0.05, -15), (0.83, 1.27, -0.05, 15)]
names = []


def proto(expr, slot):
    names.append(f"s{len(names)}")
    L.append(f"_{names[-1]} = {expr} | {mat(slot)}")


outline = [(-0.20, 0.52), (0.20, 0.52), (0.30, 0.90), (0.24, 1.18), (0.13, 1.265), (-0.13, 1.265), (-0.24, 1.18), (-0.30, 0.90)]
proto(f"extrude2d([{', '.join(map(tup, outline))}], -0.065, 0.065) | rot(90, 0, 0) | move(0, -0.2, 0) "
      "| cut(box(0.30, 0.5, 0.19, at=(0, -0.2, 1.02)))", "seat")
for x, z, w, h in ((0, 1.125, 0.36, 0.035), (0, 0.915, 0.36, 0.035), (-0.162, 1.02, 0.035, 0.175), (0.162, 1.02, 0.035, 0.175)):
    proto(f"box({w}, 0.04, {h}, at=({x}, -0.275, {z}))", "metal")
proto("box(0.31, 0.03, 0.03, at=(0, -0.2, 1.02))", "metal")
proto("box(0.56, 0.48, 0.12, at=(0, 0.08, 0.50))", "seat2")
proto("cyl(0.075, 0.42, segs=8, at=(0, 0.03, 0.23))", "metal")
proto("cyl(0.2, 0.035, segs=8, at=(0, 0.03, 0.018))", "metal")
for x in (-0.31, 0.31):
    proto(f"box(0.07, 0.34, 0.06, at=({x}, 0.05, 0.66))", "black")
at = "[" + ", ".join(tup((x, y, z)) for x, y, z, _ in SEATS) + "]"
rot = "[" + ", ".join(tup((0, 0, a)) for *_, a in SEATS) + "]"
for n in names:
    L.append(f'seat_{n} = inst(_{n}, at={at}, rot={rot}, name="seat_{n}")')
for slot, i in TILED[GAME].items():
    texture(slot, (i,))
open(f"build/level_{GAME}.sculta", "w").write("\n".join(L) + "\n")
subprocess.run(["node_modules/.bin/sculta", "eval", "--scene", "--out", f"level_{GAME}.glb", f"build/level_{GAME}.sculta"],
               check=True, stdout=open(f"build/level_{GAME}.log", "w"))
json.dump(manifest, open(f"tex/level_{GAME}.json", "w"))
n = sum(v["measured"] for v in manifest.values())
for k, v in manifest.items():
    if not v["measured"]:
        print("  NOT on any level surface:", k, v["map"])
f = manifest["floor"]
print(f"  floor tile {f['size'][0]:.2f} m at {f['density']} texels/m")
print(f"{GAME}: {len(manifest)} textured slots, {n} at a density measured for that exact texture")
for surface, text in report.items():
    print(f"  {surface:9s}{text}")
