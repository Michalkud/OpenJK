#!/usr/bin/env python3
"""Writes cockpit.sculta (Sculta-Pipe). Units: metres, Z-up, +Y = forward, camera near (0,0,1.7)."""
import math
import random

rnd = random.Random(7)
L = []          # script lines
kinds = {}      # (size, mat, rot) -> [positions]

# name: (color, metallic, roughness, emissive strength)
MATS = {
    "face":      ((0.09, 0.095, 0.105), 0.35, 0.5, 0),
    "faceplate": ((0.23, 0.25, 0.27), 0.45, 0.5, 0),
    "ceil":      ((0.09, 0.095, 0.105), 0.45, 0.5, 0),
    "hull":   ((0.17, 0.18, 0.19), 0.55, 0.55, 0),
    "panel":  ((0.09, 0.095, 0.105), 0.45, 0.45, 0),
    "panel2": ((0.23, 0.25, 0.27), 0.55, 0.45, 0),
    "trim":   ((0.42, 0.43, 0.42), 0.7, 0.4, 0),
    "frame":  ((0.64, 0.61, 0.54), 0.55, 0.45, 0),
    "frame2": ((0.34, 0.32, 0.29), 0.65, 0.45, 0),
    "sill":   ((0.62, 0.60, 0.55), 0.2, 0.7, 0),
    "floor":  ((0.11, 0.115, 0.12), 0.35, 0.7, 0),
    "black":  ((0.03, 0.03, 0.035), 0.3, 0.5, 0),
    "leather": ((0.60, 0.45, 0.24), 0.0, 0.55, 0),
    "leather2": ((0.72, 0.56, 0.31), 0.0, 0.6, 0),
    "piping": ((0.30, 0.18, 0.09), 0.0, 0.6, 0),
    "copper": ((0.45, 0.28, 0.17), 0.8, 0.45, 0),
    "green":  ((0.20, 1.00, 0.45), 0.0, 0.4, 1.5),
    "screen": ((0.03, 0.22, 0.13), 0.0, 0.3, 0.8),
    "red":    ((1.00, 0.10, 0.08), 0.0, 0.4, 1.6),
    "blue":   ((0.15, 0.40, 1.00), 0.0, 0.4, 1.9),
    "white":  ((0.95, 0.96, 1.00), 0.0, 0.4, 1.0),
    "amber":  ((1.00, 0.62, 0.15), 0.0, 0.4, 1.5),
    "cream":  ((1.00, 0.85, 0.60), 0.0, 0.4, 1.1),
    "strip":  ((1.00, 0.98, 0.94), 0.0, 0.4, 3.0),
}


DECO = False   # small procedural details; the viewer hides these when game textures are on


def mat(m):
    c, met, rough, em = MATS[m.removeprefix("d_")]
    # Sculta merges materials with identical settings; a tiny roughness offset keeps the names apart
    rough = round(rough + 0.002 * m.startswith("d_") + {"face": 0.004, "faceplate": 0.006, "ceil": 0.008}.get(m, 0), 3)
    s = f'mat("{m}", color={c}, metallic={met}, roughness={rough}'
    if em:
        s += f", emissive={c}, emissive_strength={em}"
    return s + ")"


def f(v):
    return f"{v:.4f}".rstrip("0").rstrip(".") or "0"


def tup(p):
    return "(" + ", ".join(f(v) for v in p) + ")"


def part(name, expr, m):
    L.append(f"{name} = {expr} | {mat(m)}")


def put(size, m, pos, rot=(0, 0, 0)):
    """Queue an instanced box."""
    if min(size) <= 0.002:
        return
    if DECO:
        m = "d_" + m
    key = (tuple(round(s, 4) for s in size), m, tuple(round(r, 2) for r in rot))
    kinds.setdefault(key, []).append(pos)


def spline(pts, sub=5, closed=False):
    """Catmull-Rom through pts, so hoses and seat outlines come out rounded."""
    n, d, out = len(pts), len(pts[0]), []
    for i in range(n if closed else n - 1):
        p0, p1, p2, p3 = (pts[(i + k) % n] if closed else pts[min(max(i + k, 0), n - 1)] for k in (-1, 0, 1, 2))
        for s in range(sub):
            t = s / sub
            out.append(tuple(0.5 * (2 * p1[j] + (p2[j] - p0[j]) * t + (2 * p0[j] - 5 * p1[j] + 4 * p2[j] - p3[j]) * t * t
                                    + (3 * p1[j] - p0[j] - 3 * p2[j] + p3[j]) * t ** 3) for j in range(d)))
    return out if closed else out + [pts[-1]]


def tube(name, pts, r, m):
    part(name, f"tube([{', '.join(tup(p) for p in pts)}], r={f(r)})", m)


class Plane:
    """Flat surface with local (u, v, n) coordinates; n points into the cockpit."""

    def __init__(self, origin, udir, vdir, rot):
        self.o, self.u, self.v, self.rot = origin, udir, vdir, rot
        n = (udir[1] * vdir[2] - udir[2] * vdir[1],
             udir[2] * vdir[0] - udir[0] * vdir[2],
             udir[0] * vdir[1] - udir[1] * vdir[0])
        cam = (-origin[0], 1.0 - origin[1], 1.7 - origin[2])
        sign = 1 if sum(a * b for a, b in zip(n, cam)) > 0 else -1
        self.n = tuple(sign * a for a in n)

    def pos(self, u, v, n=0.0):
        return tuple(self.o[i] + u * self.u[i] + v * self.v[i] + n * self.n[i] for i in range(3))


class XWall(Plane):
    """Side wall: u = forward, v = up, box size given as (u, v, thickness)."""
    def box(self, su, sv, th, m, u, v, n=0.0):
        put((th, su, sv), m, self.pos(u, v, n), self.rot)


class Flat(Plane):
    """Sloped/yawed surface built from boxes whose local axes are (u, v, n)."""
    def __init__(self, origin, udir, vdir, rot, order):
        super().__init__(origin, udir, vdir, rot)
        self.order = order

    def box(self, su, sv, th, m, u, v, n=0.0):
        dims = {"u": su, "v": sv, "n": th}
        put(tuple(dims[k] for k in self.order), m, self.pos(u, v, n), self.rot)


def outline(p, w, h, m, u, v, n, t=0.008):
    p.box(w, t, 0.006, m, u, v + h / 2, n)
    p.box(w, t, 0.006, m, u, v - h / 2, n)
    p.box(t, h, 0.006, m, u - w / 2, v, n)
    p.box(t, h, 0.006, m, u + w / 2, v, n)


def greeble_panel(p, u, v, w, h, style):
    """A raised sub-panel at (u,v) filled with one of several control layouts."""
    global DECO
    p.box(w, h, 0.02, "faceplate" if style == "plate" else "face", u, v, 0.012)
    outline(p, w, h, "trim", u, v, 0.024, t=0.007)
    DECO = True
    top = 0.028
    for du in (-w / 2 + 0.015, w / 2 - 0.015):
        for dv in (-h / 2 + 0.015, h / 2 - 0.015):
            p.box(0.012, 0.012, 0.008, "trim", u + du, v + dv, top)

    if style == "buttons":
        cols, rows = max(1, int((w - 0.05) / 0.042)), max(1, int((h - 0.05) / 0.042))
        for i in range(cols):
            for j in range(rows):
                m = rnd.choices(["black", "trim", "white", "blue", "red", "amber", "green"],
                                [40, 22, 9, 7, 6, 5, 5])[0]
                p.box(0.024, 0.022, 0.012, m, u - w / 2 + 0.045 + i * 0.042,
                      v - h / 2 + 0.045 + j * 0.042, top)
    elif style == "screen":
        outline(p, w - 0.05, h - 0.05, "green" if rnd.random() < 0.6 else "trim", u, v, top, t=0.006)
        p.box(w - 0.09, h - 0.09, 0.006, "screen", u, v, top - 0.002)
        for k in range(rnd.randint(2, 5)):
            p.box((w - 0.11) * rnd.uniform(0.3, 0.9), 0.009, 0.005, "green",
                  u, v - h / 2 + 0.07 + k * (h - 0.14) / 5, top + 0.003)
    elif style == "bars":
        color = rnd.choice(["blue", "white", "cream", "green"])
        for j in range(max(1, int((h - 0.04) / 0.05))):
            y = v - h / 2 + 0.042 + j * 0.05
            p.box(w * 0.55, 0.022, 0.01, "black", u + w * 0.12, y, top)
            p.box(0.04, 0.024, 0.014, color, u - w / 2 + 0.05, y, top)
            if rnd.random() < 0.5:
                p.box(0.05, 0.016, 0.016, "trim", u + rnd.uniform(-0.1, 0.25) * w, y, top + 0.008)
    elif style == "sliders":
        n = max(2, int((w - 0.04) / 0.045))
        for i in range(n):
            x = u - w / 2 + 0.04 + i * (w - 0.08) / max(1, n - 1)
            p.box(0.008, h - 0.07, 0.006, "black", x, v, top)
            p.box(0.028, 0.05, 0.028, "frame", x, v + rnd.uniform(-0.3, 0.3) * h, top + 0.012)
    elif style == "plate":
        for j in range(max(2, int(h / 0.04))):
            p.box(w * 0.72, 0.012, 0.01, "black", u, v - h / 2 + 0.035 + j * 0.035, top)
    DECO = False


def fill(p, u0, u1, v0, v1, styles, col_w=(0.16, 0.34), row_h=(0.16, 0.40)):
    """Tile a region of a surface with random panels."""
    u = u0
    while u1 - u > 0.08:
        w = min(rnd.uniform(*col_w), u1 - u)
        v = v0
        while v1 - v > 0.08:
            h = w * rnd.uniform(0.8, 1.25)          # near-square, so textures are not stretched
            if v1 - v - h < 0.6 * w:
                h = v1 - v
            greeble_panel(p, u + w / 2, v + h / 2, w - 0.022, h - 0.022, rnd.choice(styles))
            v += h
        u += w


# ---------------------------------------------------------------- floor
part("floor", "box(3.7, 5.2, 0.1, at=(0, 2.1, -0.05))", "floor")
for i in range(14):
    put((1.5, 0.02, 0.008), "d_black", (0, 0.3 + i * 0.24, 0.004))
for sx in (-1, 1):
    put((0.05, 3.4, 0.02), "trim", (sx * 0.86, 1.9, 0.01))

# ---------------------------------------------------------------- side walls + lower consoles
for side, sx in (("l", -1), ("r", 1)):
    X = 1.78
    part(f"wall_{side}", f"box(0.08, 2.9, 2.06, at=({f(sx * (X + 0.06))}, 1.35, 1.03))", "hull")
    wall = XWall((sx * X, 0, 0), (0, 1, 0), (0, 0, 1), (0, 0, 0))
    fill(wall, -0.05, 2.75, 1.08, 1.90, ["buttons", "bars", "screen", "buttons", "sliders", "plate", "buttons", "bars"])

    # big round push button, as on the upper left of the photo
    part(f"knob_{side}", f"cyl(0.048, 0.06, axis=x, at=({f(sx * (X - 0.04))}, 1.55, 1.78))",
         "red" if sx < 0 else "trim")
    part(f"knob_ring_{side}", f"torus(0.065, 0.016) | rot(0, 90, 0) | move({f(sx * (X - 0.045))}, 1.55, 1.78)", "trim")

    # sloped lower console
    ax, az, bx, bz = X - 0.01, 1.08, 1.34, 0.64
    dx, dz = ax - bx, az - bz
    ln = math.hypot(dx, dz)
    ang = math.degrees(math.atan2(dz, dx))
    low = Flat((sx * bx, 0, bz), (0, 1, 0), (sx * dx / ln, 0, dz / ln), (0, -sx * ang, 0), "vun")
    for k in range(10):
        low.box(0.29, ln, 0.05, "panel2" if k % 3 == 1 else "hull", -0.05 + 0.145 + k * 0.29, ln / 2, -0.025)
    fill(low, -0.03, 2.75, 0.04, ln - 0.03, ["screen", "buttons", "screen", "bars", "plate"],
         col_w=(0.2, 0.36), row_h=(0.2, 0.3))

    # light strips
    part(f"strip_hi_{side}", f"box(0.06, 2.75, 0.17, at=({f(sx * (X - 0.02))}, 1.3, 2.05))", "strip")
    part(f"strip_lo_{side}", f"box(0.035, 2.8, 0.055, at=({f(sx * (bx + 0.01))}, 1.35, 0.575))", "strip")
    part(f"plinth_{side}", f"box(0.3, 2.9, 0.5, at=({f(sx * 1.56)}, 1.35, 0.25))", "panel")
    put((0.05, 2.9, 0.03), "trim", (sx * (bx - 0.02), 1.35, 0.64))
    put((0.07, 2.9, 0.035), "trim", (sx * (X - 0.03), 1.3, 1.935))
    put((0.07, 2.9, 0.035), "trim", (sx * (X - 0.03), 1.3, 2.165))

    # ---------------------------------------------------------- ceiling: two sloped bands above the strip
    pts = [(1.80, 2.18), (1.52, 2.62), (1.02, 3.02)]
    for b, ((x0, z0), (x1, z1)) in enumerate(zip(pts, pts[1:])):
        ddx, ddz = x0 - x1, z1 - z0
        ln = math.hypot(ddx, ddz)
        ang = math.degrees(math.atan2(ddz, ddx))
        # v runs from the outer/lower edge (x0,z0) toward the inner/upper edge (x1,z1)
        ceil = Flat((sx * x0, 0, z0), (0, 1, 0), (-sx * ddx / ln, 0, ddz / ln), (0, sx * ang, 0), "vun")
        for k in range(7):
            u = -0.1 + 0.22 + k * 0.45
            if u > 2.8:
                continue
            ceil.box(0.43, ln - 0.01, 0.05, "hull" if (k + b) % 2 else "panel2", u, ln / 2, -0.03)
            ceil.box(0.36, ln - 0.1, 0.015, "ceil", u, ln / 2, 0.0)
            for i in range(rnd.randint(6, 12)):
                ceil.box(rnd.uniform(0.02, 0.09), rnd.uniform(0.015, 0.07), rnd.uniform(0.012, 0.035),
                         rnd.choice(["trim", "black", "panel2", "hull"]),
                         u + rnd.uniform(-0.15, 0.15), rnd.uniform(0.07, ln - 0.07), 0.018)
            if rnd.random() < 0.6:
                for i in range(3):
                    ceil.box(0.03, 0.022, 0.012, "white", u - 0.06 + i * 0.05, ln * 0.5, 0.03)
    tube(f"rail_{side}", [(sx * 1.52, -0.1, 2.6), (sx * 1.48, 2.9, 2.58)], 0.025, "frame2")

    # ---------------------------------------------------------- forward angled consoles
    A, B = (sx * 1.78, 2.66), (sx * 1.02, 3.66)
    ex, ey = B[0] - A[0], B[1] - A[1]
    ln = math.hypot(ex, ey)
    yaw = math.degrees(math.atan2(ey, ex))
    fwd = Flat((A[0], A[1], 0), (ex / ln, ey / ln, 0), (0, 0, 1), (0, 0, yaw), "unv")
    fwd.box(ln, 1.3, 0.1, "hull", ln / 2, 0.65, -0.05)
    fwd.box(ln + 0.05, 0.05, 0.16, "trim", ln / 2, 1.33, -0.01)
    fwd.box(ln + 0.05, 0.035, 0.14, "frame2", ln / 2, 0.86, -0.01)
    fill(fwd, 0.03, ln - 0.03, 0.89, 1.29, ["plate", "plate", "buttons", "bars"],
         col_w=(0.25, 0.45), row_h=(0.18, 0.22))
    fill(fwd, 0.03, ln - 0.03, 0.25, 0.83, ["plate", "buttons", "screen"],
         col_w=(0.22, 0.4), row_h=(0.2, 0.3))

# ---------------------------------------------------------------- rear bulkhead + roof (seen only when looking around)
part("bulkhead", "box(3.9, 0.1, 3.5, at=(0, -0.42, 1.75))", "hull")
rear = Flat((-1.75, -0.36, 0), (1, 0, 0), (0, 0, 1), (0, 0, 0), "unv")
fill(rear, 0.05, 3.45, 0.15, 2.95, ["plate", "buttons", "screen", "bars", "plate"],
     col_w=(0.3, 0.6), row_h=(0.35, 0.7))
part("roof", "box(2.4, 3.5, 0.08, at=(0, 1.35, 3.36))", "panel")
part("roof_lip", "box(2.6, 0.08, 0.7, at=(0, 3.14, 3.72))", "hull")
for sx in (-1, 1):
    put((0.12, 3.5, 0.42), "hull", (sx * 1.10, 1.35, 3.19))
    put((0.45, 0.14, 1.15), "hull", (sx * 1.95, -0.36, 2.6))
    put((0.12, 0.34, 3.2), "hull", (sx * 1.86, -0.25, 1.6))
for k in range(8):
    put((0.5, 0.05, 0.05), "trim", (0, -0.2 + k * 0.45, 3.31))

# ---------------------------------------------------------------- main console
part("desk_body", "box(2.02, 0.42, 0.34, at=(0, 3.62, 0.64))", "panel")
slope = 50.0
c, s = math.cos(math.radians(slope)), math.sin(math.radians(slope))
desk = Flat((0, 3.3, 0.80), (1, 0, 0), (0, c, s), (slope, 0, 0), "uvn")
desk.box(2.04, 0.54, 0.05, "hull", 0, 0.27, -0.03)
desk.box(2.08, 0.035, 0.07, "trim", 0, 0.0, 0.0)
desk.box(2.08, 0.035, 0.07, "trim", 0, 0.55, 0.0)
for u0, u1 in ((-0.98, -0.40), (0.42, 0.98)):
    greeble_panel(desk, (u0 + u1) / 2, 0.39, u1 - u0, 0.24, "screen")
    greeble_panel(desk, (u0 + u1) / 2 - 0.13, 0.13, 0.28, 0.21, "buttons")
    greeble_panel(desk, (u0 + u1) / 2 + 0.15, 0.13, 0.25, 0.21, "screen")
greeble_panel(desk, -0.27, 0.36, 0.20, 0.28, "buttons")
greeble_panel(desk, -0.24, 0.11, 0.26, 0.17, "plate")
greeble_panel(desk, 0.24, 0.10, 0.28, 0.15, "buttons")
for u in (0.13, 0.33):
    desk.box(0.035, 0.34, 0.02, "green", u, 0.34, 0.03)
    desk.box(0.012, 0.30, 0.02, "black", u, 0.34, 0.04)
for i, u in enumerate((-0.08, 0.0, 0.08, 0.23)):
    desk.box(0.022, 0.30, 0.01, "black", u, 0.30, 0.0)
    part(f"lever_{i}", f"tube([{tup(desk.pos(u, 0.26, 0.0))}, {tup(desk.pos(u, 0.30, 0.15))}], r=0.014)", "trim")
    part(f"lever_tip_{i}", f"sphere(0.032) | move{tup(desk.pos(u, 0.30, 0.16))}", "frame" if i else "black")
for i, (u, m) in enumerate(((-0.99, "red"), (-0.36, "red"), (0.40, "red"), (0.99, "amber"))):
    part(f"lamp_{i}", f"sphere(0.028) | move{tup(desk.pos(u, 0.49, 0.03))}", m)
part("scope", "torus(0.075, 0.022) | rot(90, 0, 0) | move(-0.24, 3.66, 1.30)", "frame2")
part("scope_glass", "cyl(0.072, 0.03, axis=y, at=(-0.24, 3.67, 1.30))", "screen")

# pedestal under the console
part("pedestal", "box(0.74, 0.34, 0.66, at=(0, 3.56, 0.33))", "black")
ped = Flat((0, 3.385, 0.0), (1, 0, 0), (0, 0, 1), (0, 0, 0), "unv")
greeble_panel(ped, 0, 0.37, 0.44, 0.52, "plate")
greeble_panel(ped, -0.07, 0.47, 0.18, 0.18, "buttons")
greeble_panel(ped, 0.09, 0.30, 0.14, 0.22, "sliders")
for i, u in enumerate((-0.30, 0.30)):
    part(f"ped_pipe_{i}", f"tube([({u}, 3.36, 0.02), ({u}, 3.36, 0.55), ({f(u * 1.3)}, 3.5, 0.74)], r=0.02)", "frame2")

# ---------------------------------------------------------------- canopy
RINGS = [  # (radius, y, centre z)
    (0.63, 4.75, 1.80),
    (1.10, 4.45, 1.80),
    (1.55, 3.95, 1.77),
    (2.02, 3.22, 1.62),
]


def cp(i, deg, dy=0.0, grow=0.0):
    R, y, zc = RINGS[i]
    a = math.radians(deg)
    return ((R + grow) * math.cos(a), y + dy, zc + (R + grow) * math.sin(a))


def arc(name, i, a0, a1, r, m, dy=0.0, grow=0.0, steps=48):
    tube(name, [cp(i, a0 + (a1 - a0) * k / steps, dy, grow) for k in range(steps + 1)], r, m)


arc("ring0", 0, 0, 360, 0.062, "frame")
arc("ring0_in", 0, 0, 360, 0.022, "frame2", dy=-0.05, grow=-0.075)
arc("ring1", 1, -35, 215, 0.066, "frame")
arc("ring1_in", 1, -35, 215, 0.022, "frame2", dy=-0.05, grow=-0.08)
arc("ring2", 2, -20, 200, 0.05, "frame2")
arc("ring3", 3, -15, 195, 0.10, "frame2")
arc("ring3_lip", 3, -15, 195, 0.035, "frame", dy=-0.08, grow=-0.09)
arc("ring3_out", 3, -12, 192, 0.14, "panel", dy=-0.05, grow=0.20)

for i, a in enumerate((90, 152, 28, 212, -32)):
    tube(f"spoke_a{i}", [cp(0, a), cp(1, a)], 0.038, "frame")
for i, a in enumerate((62, 118, 158, 22, -12, 192)):
    tube(f"spoke_b{i}", [cp(1, a), cp(2, a), cp(3, a)], 0.052, "frame")
    tube(f"spoke_b{i}_hi", [cp(1, a, -0.06), cp(2, a, -0.06), cp(3, a, -0.07)], 0.016, "frame2")

# bolts on the big rings
for i, (a0, a1, n, grow, dy) in {0: (0, 360, 20, 0.0, -0.07), 1: (-20, 200, 22, 0.0, -0.075),
                                  3: (0, 180, 30, 0.0, -0.105)}.items():
    for k in range(n):
        put((0.028, 0.018, 0.028), "trim", cp(i, a0 + (a1 - a0) * k / n, dy, grow))

# outer hull around the canopy mouth (closes the gap to walls and ceiling)
for k in range(13):
    a = -6 + k * 16
    x, y, z = cp(3, a, -0.02, 0.42)
    put((0.6, 0.12, 0.36), "hull" if k % 2 else "panel2", (x, y, z), (0, 90 - a, 0))
    for j in range(5):
        xx, yy, zz = cp(3, a + rnd.uniform(-6, 6), -0.10, rnd.uniform(0.3, 0.52))
        put((rnd.uniform(0.04, 0.11), 0.04, rnd.uniform(0.02, 0.07)),
            rnd.choice(["trim", "black", "panel", "frame2"]), (xx, yy, zz), (0, 90 - a, 0))

# sill below the windscreen
part("sill", "box(2.3, 0.16, 0.42, at=(0, 4.42, 1.17))", "sill")
part("sill_base", "box(2.5, 0.2, 1.0, at=(0, 4.5, 0.48))", "panel")
for x in (-0.82, -0.3, 0.3, 0.82):
    put((0.03, 0.02, 0.4), "trim", (x, 4.33, 1.17))

# hoses snaking over the top left, plus round gauges
tube("hose_a", spline([(-1.50, 2.9, 1.55), (-1.62, 2.85, 2.05), (-1.30, 2.9, 2.45), (-1.05, 2.95, 2.95),
                (-0.72, 2.95, 3.10), (-0.55, 3.0, 2.95), (-0.34, 3.1, 3.3)]), 0.032, "copper")
tube("hose_b", spline([(-1.58, 2.8, 1.45), (-1.72, 2.8, 2.0), (-1.45, 2.8, 2.5), (-1.12, 2.85, 2.8)]), 0.02, "black")
tube("hose_c", spline([(0.45, 3.1, 3.4), (0.62, 3.0, 3.0), (0.9, 2.95, 3.02), (1.2, 2.95, 2.75)]), 0.028, "copper")
for i, (x, z, r) in enumerate(((-0.9, 3.05, 0.13), (0.95, 3.0, 0.10), (0.0, 3.6, 0.12))):
    part(f"gauge_{i}", f"torus({r}, 0.025) | rot(90, 0, 0) | move({x}, 2.98, {z})", "frame2")
    part(f"gauge_face_{i}", f"cyl({f(r - 0.01)}, 0.05, axis=y, at=({x}, 3.01, {z}))", "panel2")

# ---------------------------------------------------------------- seats (one prototype, four instances)
SEATS = [  # (x, y, z offset, yaw)
    (-0.71, 2.34, 0.0, -9),
    (0.73, 2.34, 0.0, 9),
    (-0.80, 1.27, -0.05, -15),
    (0.83, 1.27, -0.05, 15),
]
BY = -0.20          # seat back position (local y)
seat_parts = []


def proto(name, expr, m):
    L.append(f"_{name} = {expr} | {mat(m)}")
    seat_parts.append(name)


def slab(poly, t, y):
    """Extruded front-view silhouette standing upright, centred on local y."""
    pts = "[" + ", ".join(tup(p) for p in poly) + "]"
    return f"extrude2d({pts}, {f(-t / 2)}, {f(t / 2)}) | rot(90, 0, 0) | move(0, {f(y)}, 0)"


back = [(-0.20, 0.52), (0.20, 0.52), (0.27, 0.62), (0.30, 0.92), (0.27, 1.12), (0.21, 1.22), (0.12, 1.265),
        (-0.12, 1.265), (-0.21, 1.22), (-0.27, 1.12), (-0.30, 0.92), (-0.27, 0.62)]
hole = "box(0.30, 0.5, 0.19, at=(0, -0.2, 1.02))"
proto("shell", slab(spline(back, 4, closed=True), 0.13, BY) + f" | cut({hole}) | bevel(sharp, 0.022, segs=2)", "leather")
face = [(x * 0.80, 0.90 + (z - 0.90) * 0.80) for x, z in spline(back, 4, closed=True)]
proto("pad", slab(face, 0.05, BY + 0.085) + f" | cut({hole}) | bevel(sharp, 0.015, segs=2)", "leather2")
for side, sx in (("l", -1), ("r", 1)):
    wing = [(sx * 0.20, 0.55), (sx * 0.30, 0.64), (sx * 0.32, 0.95), (sx * 0.27, 1.10), (sx * 0.22, 0.95)]
    if sx < 0:
        wing = wing[::-1]
    proto(f"wing_{side}", slab(spline(wing, 4, closed=True), 0.11, BY + 0.09) + " | bevel(sharp, 0.025, segs=2)", "leather")
    proto(f"seam_{side}", f"tube([({f(sx * 0.19)}, {BY - 0.07}, 0.54), ({f(sx * 0.235)}, {BY - 0.07}, 0.86), "
          f"({f(sx * 0.215)}, {BY - 0.07}, 1.14), ({f(sx * 0.11)}, {BY - 0.07}, 1.225)], r=0.007)", "piping")
# headrest cut-out: metal bezel and two grab bars
bez = "box(0.36, 0.045, 0.245, at=(0, {0}, 1.02)) | bevel(vertical, 0.01) | cut(box(0.27, 0.2, 0.165, at=(0, {0}, 1.02)))"
proto("bezel", bez.format(f(BY - 0.072)), "trim")
for i, z in enumerate((0.985, 1.055)):
    proto(f"bar_{i}", f"cyl(0.017, 0.31, axis=x, at=(0, {BY}, {z}))", "frame2")
proto("cushion", "box(0.56, 0.48, 0.12, at=(0, 0.08, 0.50)) | bevel(sharp, 0.04, segs=3)", "leather2")
proto("seatbase", "box(0.46, 0.40, 0.07, at=(0, 0.06, 0.41)) | bevel(sharp, 0.015)", "frame2")
proto("column", "cyl(0.075, 0.36, at=(0, 0.03, 0.2))", "trim")
proto("collar", "cyl(0.11, 0.07, at=(0, 0.03, 0.34))", "frame2")
proto("foot", "cyl(0.2, 0.035, at=(0, 0.03, 0.018))", "trim")
for side, sx in (("l", -1), ("r", 1)):
    proto(f"arm_{side}", f"box(0.07, 0.34, 0.06, at=({f(sx * 0.31)}, 0.05, 0.66)) | bevel(sharp, 0.015)", "black")
    proto(f"armpost_{side}", f"cyl(0.018, 0.16, at=({f(sx * 0.31)}, 0.0, 0.58))", "trim")
proto("arm_btn", "cyl(0.02, 0.03, axis=y, at=(0.31, -0.13, 0.665))", "red")

at = "[" + ", ".join(tup((x, y, z)) for x, y, z, _ in SEATS) + "]"
rot = "[" + ", ".join(tup((0, 0, a)) for *_, a in SEATS) + "]"
for name in seat_parts:
    L.append(f'seat_{name} = inst(_{name}, at={at}, rot={rot}, name="seat_{name}")')

# ---------------------------------------------------------------- emit instanced greebles
for n, ((size, m, r), positions) in enumerate(kinds.items()):
    L.append(f"_g{n} = box({f(size[0])}, {f(size[1])}, {f(size[2])}) | {mat(m)}")
    at = "[" + ", ".join(tup(p) for p in positions) + "]"
    rot = "[" + ", ".join(tup(r) for _ in positions) + "]"
    L.append(f'g{n} = inst(_g{n}, at={at}, rot={rot}, name="g{n}")')

open("cockpit.sculta", "w").write("\n".join(L) + "\n")
print(f"{len(L)} lines, {len(kinds)} greeble kinds, {sum(map(len, kinds.values()))} greeble boxes")
