#!/usr/bin/env python3
"""A room plan (plan.json, read off photos, videos or a floor plan) -> a Sculta model of the rooms.

  plan.py <project> [plan.json] [out.sculta]

Writes build/plan.sculta (one brush per line), build/plan.lamps.json (point lights under each light fitting,
for jk2map.json's lights.lamps) and build/plan.spots.json (a spot in every room, for check.py).
build.py runs it for a part with "plan": "plan.json". The keys of plan.json are in the skill's reference.md.
"""
import json, math, os, sys

SLOT_COLOUR = {"floor": (0.26, 0.27, 0.3), "ceiling": (0.2, 0.2, 0.22), "wall": (0.3, 0.3, 0.29),
               "trim": (0.22, 0.22, 0.24), "door": (0.3, 0.3, 0.32), "lamp": (0.85, 0.9, 1.0)}


def f(v):
    return f"{v:.4f}".rstrip("0").rstrip(".") or "0"


class Model:
    def __init__(self, colours):
        self.lines, self.slots, self.colours = [], [], colours

    def mat(self, slot, glow=None):
        if slot not in self.slots:
            self.slots.append(slot)
        c = self.colours.get(slot, SLOT_COLOUR.get(slot, (0.25, 0.25, 0.27)))
        if isinstance(c, str):
            c = tuple(int(c[i:i + 2], 16) / 255 for i in (1, 3, 5))
        # Sculta merges materials with equal parameters, and their names: a tiny roughness step per slot
        s = f'mat("{slot}", color=({f(c[0])}, {f(c[1])}, {f(c[2])}), roughness={0.5 + self.slots.index(slot) * 0.003:.3f}'
        if glow:
            s += f", emissive=({f(c[0])}, {f(c[1])}, {f(c[2])}), emissive_strength={f(glow)}"
        return s + ")"

    def box(self, slot, size, centre, yaw=0.0, glow=None):
        if min(size) <= 0.001:
            return
        shape = f"box({f(size[0])}, {f(size[1])}, {f(size[2])})"
        if abs(yaw) > 1e-6:
            shape += f" | rot(0, 0, {f(yaw)}) | move({f(centre[0])}, {f(centre[1])}, {f(centre[2])})"
        else:
            shape = f"box({f(size[0])}, {f(size[1])}, {f(size[2])}, at=({f(centre[0])}, {f(centre[1])}, {f(centre[2])}))"
        self.lines.append(f"b{len(self.lines) + 1} = {shape} | {self.mat(slot, glow)}")

    def prism(self, slot, ring, z0, z1):
        area = sum(ring[i][0] * ring[(i + 1) % len(ring)][1] - ring[(i + 1) % len(ring)][0] * ring[i][1]
                   for i in range(len(ring)))
        if area < 0:
            ring = ring[::-1]
        pts = ", ".join(f"({f(x)}, {f(y)})" for x, y in ring)
        self.lines.append(f"b{len(self.lines) + 1} = extrude2d([{pts}], {f(z0)}, {f(z1)}) | {self.mat(slot)}")

    def wall(self, slot, a, b, z0, z1, thick, extend=(True, True)):
        """A straight wall centred on the line a-b, extended by half its thickness at the ends that meet corners."""
        dx, dy = b[0] - a[0], b[1] - a[1]
        length = math.hypot(dx, dy)
        if length < 0.01:
            return
        ux, uy = dx / length, dy / length
        a = (a[0] - ux * thick / 2 * extend[0], a[1] - uy * thick / 2 * extend[0])
        b = (b[0] + ux * thick / 2 * extend[1], b[1] + uy * thick / 2 * extend[1])
        self.box(slot, (math.hypot(b[0] - a[0], b[1] - a[1]), thick, z1 - z0),
                 ((a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (z0 + z1) / 2), math.degrees(math.atan2(dy, dx)))


def inside(pt, ring):
    x, y, hit = pt[0], pt[1], False
    for i in range(len(ring)):
        (x0, y0), (x1, y1) = ring[i], ring[i - 1]
        if (y0 > y) != (y1 > y) and x < x0 + (y - y0) * (x1 - x0) / (y1 - y0):
            hit = not hit
    return hit


def centre_of(ring):
    a = cx = cy = 0.0
    for i in range(len(ring)):
        (x0, y0), (x1, y1) = ring[i], ring[(i + 1) % len(ring)]
        k = x0 * y1 - x1 * y0
        a, cx, cy = a + k, cx + (x0 + x1) * k, cy + (y0 + y1) * k
    c = (cx / (3 * a), cy / (3 * a)) if abs(a) > 1e-9 else ring[0]
    if inside(c, ring):
        return c
    # a bent room: the middle of its longest edge, moved 1 m inwards
    i = max(range(len(ring)), key=lambda i: math.dist(ring[i], ring[(i + 1) % len(ring)]))
    (x0, y0), (x1, y1) = ring[i], ring[(i + 1) % len(ring)]
    n = math.hypot(x1 - x0, y1 - y0)
    for side in (1, -1):
        p = ((x0 + x1) / 2 - side * (y1 - y0) / n, (y0 + y1) / 2 + side * (x1 - x0) / n)
        if inside(p, ring):
            return p
    return c


def cuts(a, b, doors, thick):
    """The doorways lying on the wall a-b -> [(t0, t1, door)] along it, 0..1."""
    dx, dy = b[0] - a[0], b[1] - a[1]
    length2 = dx * dx + dy * dy
    out = []
    for d in doors:
        ts = []
        for p in (d["a"], d["b"]):
            t = ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / length2
            off = abs((p[0] - a[0]) * dy - (p[1] - a[1]) * dx) / math.sqrt(length2)
            if off > thick or t < -0.01 or t > 1.01:
                break
            ts.append(min(max(t, 0), 1))
        else:
            if abs(ts[1] - ts[0]) * math.sqrt(length2) > 0.05:
                out.append((min(ts), max(ts), d))
    return sorted(out, key=lambda c: c[0])


def write(folder, plan_file="plan.json", out="build/plan.sculta"):
    plan = json.load(open(os.path.join(folder, plan_file)))
    k = plan.get("scale", 1.0)                            # metres per plan unit (e.g. per pixel of a traced plan)
    flip = -1 if plan.get("flip_y") else 1                # image pixels count y downwards
    P = lambda p: (p[0] * k, p[1] * k * flip)
    wall_cfg = {"thickness": 0.2, "slot": "wall", "trim": "trim", "trim_height": 0.2, **plan.get("wall", {})}
    T = wall_cfg["thickness"]
    m = Model(plan.get("colours", {}))
    doors = [{**d, "a": P(d["a"]), "b": P(d["b"])} for d in plan.get("doors", [])]
    spots, lamps, walls = {}, [], {}

    for room in plan.get("rooms", []):
        ring = [P(p) for p in room["outline"]]
        z0, h = room.get("floor", 0.0), room.get("height", 3.0)
        m.prism(room.get("floor_slot", "floor"), ring, z0 - 0.2, z0)
        if room.get("ceiling", True):
            m.prism(room.get("ceiling_slot", "ceiling"), ring, z0 + h, z0 + h + 0.2)
        if room.get("walls", True):
            for i in range(len(ring)):
                a, b = ring[i], ring[(i + 1) % len(ring)]
                key = tuple(sorted((tuple(round(v, 3) for v in a), tuple(round(v, 3) for v in b))))
                lo, hi, slot = walls.get(key, (z0, z0 + h, room.get("wall_slot", wall_cfg["slot"])))[:3]
                walls[key] = (min(lo, z0 - 0.2), max(hi, z0 + h + 0.2), slot, a, b)
        c = centre_of(ring)
        spots[room.get("name", f"room{len(spots)}")] = [round(c[0], 2), round(c[1], 2), 0, z0]

    for lo, hi, slot, a, b in walls.values():
        pieces, t = [], 0.0
        for t0, t1, d in cuts(a, b, doors, T):
            pieces.append((t, t0, t == 0.0, False))
            dz0 = d.get("floor", lo + 0.2)
            top = dz0 + d.get("height", 2.2)
            at = lambda s: (a[0] + (b[0] - a[0]) * s, a[1] + (b[1] - a[1]) * s)
            m.wall(slot, at(t0), at(t1), top, hi, T, (False, False))                    # over the doorway
            if d.get("frame", "trim"):
                for s in (t0, t1):
                    p = at(s)
                    m.box(d.get("frame", "trim"), (0.12, T + 0.08, top - dz0), (p[0], p[1], (dz0 + top) / 2),
                          math.degrees(math.atan2(b[1] - a[1], b[0] - a[0])))
            t = t1
        pieces.append((t, 1.0, t == 0.0, True))
        for s0, s1, ext0, ext1 in pieces:
            p0 = (a[0] + (b[0] - a[0]) * s0, a[1] + (b[1] - a[1]) * s0)
            p1 = (a[0] + (b[0] - a[0]) * s1, a[1] + (b[1] - a[1]) * s1)
            m.wall(slot, p0, p1, lo, hi, T, (ext0, ext1))
            if wall_cfg.get("trim"):
                m.wall(wall_cfg["trim"], p0, p1, lo + 0.2, lo + 0.2 + wall_cfg["trim_height"], T + 0.06, (ext0, ext1))

    for s in plan.get("stairs", []):                      # solid steps, each one box from the floor up
        (x0, y0), (x1, y1) = P(s["from"]), P(s["to"])
        z0, z1 = s["from"][2], s["to"][2]
        n = max(1, math.ceil(abs(z1 - z0) / s.get("step", 0.18)))
        yaw = math.degrees(math.atan2(y1 - y0, x1 - x0))
        run = math.hypot(x1 - x0, y1 - y0) / n
        for i in range(n):
            t = (i + 0.5) / n
            top = z0 + (z1 - z0) * (i + 1) / n
            m.box(s.get("slot", "floor"), (run, s.get("width", 1.2), top - min(z0, z1) + 0.01),
                  (x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, (top + min(z0, z1)) / 2), yaw)

    for b in plan.get("boxes", []):                       # furniture, consoles, platforms, columns: at = bottom centre
        x, y = P(b["at"])
        m.box(b["slot"], b["size"], (x, y, b["at"][2] + b["size"][2] / 2), b.get("yaw", 0), b.get("glow"))

    for L in plan.get("lamps", []):                       # a thin glowing fitting, and a light just below it
        x, y = P(L["at"])
        z = L["at"][2]
        size = L.get("size", [1.2, 0.2])
        m.box(L.get("slot", "lamp"), (size[0], size[1], 0.06), (x, y, z - 0.03), L.get("yaw", 0), L.get("glow", 3.0))
        lamps.append([round(x, 3), round(y, 3), round(z - L.get("drop", 0.3), 3), L.get("colour", "#e8eeff"),
                      L.get("intensity", 25), L.get("reach", 6)])

    path = os.path.join(folder, out)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "w").write("\n".join(m.lines) + "\n")
    stem = os.path.splitext(path)[0]
    json.dump(lamps, open(stem + ".lamps.json", "w"), indent=1)
    json.dump(spots, open(stem + ".spots.json", "w"), indent=1)
    print(f"{out}: {len(m.lines)} brushes, slots {m.slots}, {len(lamps)} lamps, {len(spots)} room spots")
    return m.slots


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from common import project
    write(project(sys.argv[1])[0], *sys.argv[2:4])
