"""Jump lab prototype: test levels of boxes, a batched JK2 jump simulator (torch), candidates, features, teacher.

Physics follows codeJK2/game/bg_pmove.cpp: jump velocity 225, gravity 800, ground accel 12 / friction 6 / stop 100,
air accel 4, run 250, Force jump hold (METROID_JUMP branch of PM_CheckJump): while jump is held and rising, vz =
225 + (H - cur) / H * S / 10 until the rise over the takeoff reaches H (forceJumpHeight[level]).
Points are feet positions (Quake units, z up); the player box is x,y +-16, z 0..64 over the feet.
"""
import math, random, json
import numpy as np
import torch

JUMP_V, GRAV, RUN = 225.0, 800.0, 250.0
ACC_G, ACC_A, FRICTION, STOPSPEED = 12.0, 4.0, 6.0, 100.0
FJ_H = [32.0, 96.0, 192.0, 384.0]
FJ_S = [225.0, 420.0, 590.0, 840.0]
HALF, HEIGHT = 16.0, 64.0
FRAME_MS = 16
MAX_FRAMES = 190
SPEEDS = [0.0, 90.0, 170.0, 250.0]
CLEARS = [None, 12.0, 40.0, 90.0]       # height-based hold: hold until feet rise this far over the target's top
# direction change: take off turned by YAW degrees from the line to the aim, then from TURN ms after takeoff steer the
# air move toward the aim point (air accel 4: PM_AirMove). (0, 0) is the straight jump.
STEERS = [(0.0, 0.0)] + [(y, t) for y in (-50.0, -25.0, 25.0, 50.0) for t in (150.0, 350.0)]
NFEAT = 24
MARGIN = 8.0
MAX_IMPACT = 700.0                      # landing faster than this hurts (a fall of ~300)

DEV = torch.device("cpu")      # the simulator: CPU is faster than MPS for these small per-frame ops (training uses MPS)


# ---------------------------------------------------------------- levels

def gen_level(seed):
    """A random level of boxes: floor, platforms at several heights (some stacked into towers), walls, low roofs."""
    r = random.Random(seed)
    boxes = [(-1024, -1024, -64, 1024, 1024, 0)]          # floor, top z 0
    kinds = []
    plats = []
    n = r.randint(6, 13)
    tries = 0
    while len(plats) < n and tries < 400:
        tries += 1
        w, d = r.choice([48, 64, 96, 128, 160, 224, 320]), r.choice([48, 64, 96, 128, 160, 224, 320])
        x, y = r.uniform(-900, 900 - w), r.uniform(-900, 900 - d)
        if r.random() < 0.35 and plats:               # near another platform, a gap away: a jump between them
            p = r.choice(plats)
            gap = r.uniform(24, 360)
            side = r.randrange(4)
            if side == 0: x = p[3] + gap
            elif side == 1: x = p[0] - gap - w
            elif side == 2: y = p[4] + gap
            else: y = p[1] - gap - d
            z = max(0, min(560, p[5] + r.choice([-160, -96, -48, 0, 0, 32, 64, 96, 160, 220, 300])))
        else:
            z = r.choice([16, 24, 40, 56, 72, 96, 128, 160, 192, 256, 320, 400])
        if abs(x) > 1000 or abs(y) > 1000 or x + w > 1000 or y + d > 1000:
            continue
        b = (x, y, 0, x + w, y + d, z)
        if z <= 0 or any(overlap(b, q, 40) for q in plats):
            continue
        plats.append(b)
    boxes += plats
    kinds += ["plat"] * len(plats)
    for _ in range(r.randint(0, 3)):                  # walls and pillars
        if r.random() < 0.5:
            w, d = r.choice([16, 24]), r.uniform(96, 400)
        else:
            w, d = r.uniform(32, 64), r.uniform(32, 64)
        if r.random() < 0.5: w, d = d, w
        x, y = r.uniform(-900, 900), r.uniform(-900, 900)
        h = r.uniform(120, 500)
        b = (x, y, 0, x + w, y + d, h)
        if not any(overlap(b, q, 24) for q in plats):
            boxes.append(b)
    for _ in range(r.randint(0, 2)):                  # a low roof over part of the floor or over a platform
        base = r.choice(plats) if plats and r.random() < 0.5 else None
        bz = base[5] if base else 0
        w, d = r.uniform(120, 300), r.uniform(120, 300)
        x, y = r.uniform(-900, 900 - w), r.uniform(-900, 900 - d)
        if base:
            x, y = base[0] - r.uniform(0, 60), base[1] - r.uniform(0, 60)
        z0 = bz + r.choice([48, 80, 110, 150, 200])
        boxes.append((x, y, z0, x + w, y + d, z0 + 16))
    return {"seed": seed, "boxes": [list(map(float, b)) for b in boxes]}


def overlap(a, b, pad=0):
    return a[0] < b[3] + pad and b[0] < a[3] + pad and a[1] < b[4] + pad and b[1] < a[4] + pad


def pieces(level):
    """Walkable tops: a box's top face with room for the player box over most of it (prototype: whole face, kept
    when a 32x32 spot near its middle has 64 of headroom)."""
    B = level["boxes"]
    out = []
    for i, b in enumerate(B):
        if b[3] - b[0] < 32 or b[4] - b[1] < 32:
            continue
        cx, cy = (b[0] + b[3]) / 2, (b[1] + b[4]) / 2
        if not free_at(B, (cx, cy, b[5])):
            # maybe elsewhere on it: try corners inset 20
            spots = [(b[0] + 20, b[1] + 20), (b[3] - 20, b[1] + 20), (b[0] + 20, b[4] - 20), (b[3] - 20, b[4] - 20)]
            if not any(free_at(B, (x, y, b[5])) for x, y in spots):
                continue
        out.append({"box": i, "rect": [b[0], b[1], b[3], b[4]], "z": b[5]})
    return out


def free_at(B, p):
    x, y, z = p
    for b in B:
        if x + HALF > b[0] and x - HALF < b[3] and y + HALF > b[1] and y - HALF < b[4] and z + HEIGHT > b[2] + 0.01 and z < b[5] - 0.01:
            return False
    return True


# ---------------------------------------------------------------- candidates and features

def rect_nearest(rect, x, y):
    return min(max(x, rect[0]), rect[2]), min(max(y, rect[1]), rect[3])


def ray_in_rect(rect, x, y, dx, dy, maxd=400.0):
    """how far from (x, y) along (dx, dy) stays inside rect"""
    t = maxd
    if dx > 1e-6: t = min(t, (rect[2] - x) / dx)
    if dx < -1e-6: t = min(t, (rect[0] - x) / dx)
    if dy > 1e-6: t = min(t, (rect[3] - y) / dy)
    if dy < -1e-6: t = min(t, (rect[1] - y) / dy)
    return max(0.0, t)


def column_profile(B, x0, y0, z0, x1, y1, n=8):
    """along the line: the highest solid top under head height and the lowest underside over the takeoff's head"""
    obst, ceil = [], []
    for k in range(n):
        t = (k + 0.5) / n
        x, y = x0 + (x1 - x0) * t, y0 + (y1 - y0) * t
        top, low = -256.0, 512.0
        for b in B:
            if x + HALF > b[0] and x - HALF < b[3] and y + HALF > b[1] and y - HALF < b[4]:
                if b[5] - z0 < 600:
                    top = max(top, b[5] - z0) if b[2] - z0 < HEIGHT + 8 else top
                if b[2] - z0 > 8:
                    low = min(low, b[2] - z0)
        obst.append(max(-256.0, min(600.0, top)))
        ceil.append(min(512.0, low))
    return obst, ceil


def takeoff_spots(ra, rb, rng):
    """where on piece a to take off for piece b: the point of a nearest to b, the middles of b's sides pushed out
    onto a (a floor round a platform), and one random spot of a near b"""
    inset = [ra[0] + 16, ra[1] + 16, ra[2] - 16, ra[3] - 16] if ra[2] - ra[0] > 32 and ra[3] - ra[1] > 32 else \
        [(ra[0] + ra[2]) / 2, (ra[1] + ra[3]) / 2] * 2
    out = []
    cx, cy = (rb[0] + rb[2]) / 2, (rb[1] + rb[3]) / 2
    out.append(rect_nearest(inset, cx, cy))
    out.append(rect_nearest(inset, *rect_nearest(rb, rng.uniform(inset[0], inset[2]), rng.uniform(inset[1], inset[3]))))
    for px, py in ((rb[0] - 48, cy), (rb[2] + 48, cy), (cx, rb[1] - 48), (cx, rb[3] + 48)):
        if inset[0] <= px <= inset[2] and inset[1] <= py <= inset[3]:
            out.append((px, py))
    for _ in range(3):
        x, y = rng.uniform(inset[0], inset[2]), rng.uniform(inset[1], inset[3])
        if math.hypot(*(a - b for a, b in zip(rect_nearest(rb, x, y), (x, y)))) < 260:
            out.append((x, y))
            break
    # drop near-duplicates
    uniq = []
    for p in out:
        if all(math.hypot(p[0] - q[0], p[1] - q[1]) > 24 for q in uniq):
            uniq.append(p)
    return uniq


REACH = 600.0        # the widest gap tried: a Force 3 jump with a full run-up carries about 570
DROP_OUT = 48.0      # a drop off a platform aims this far past its edge


def drop_spots(ra):
    """the middles of a piece's four sides (16 in from the edge), each with the outward direction"""
    cx, cy = (ra[0] + ra[2]) / 2, (ra[1] + ra[3]) / 2
    return [(ra[0] + 16, cy, -1.0, 0.0), (ra[2] - 16, cy, 1.0, 0.0), (cx, ra[1] + 16, 0.0, -1.0), (cx, ra[3] - 16, 0.0, 1.0)]


def candidates(level, rng, max_per_pair=4):
    """(takeoff piece, target piece) pairs within reach; several takeoff spots each, aimed into the target"""
    B = level["boxes"]
    P = pieces(level)
    out = []
    for ia, a in enumerate(P):
        for ib, b in enumerate(P):
            if ia == ib:
                continue
            dz = b["z"] - a["z"]
            if dz > 420 or dz < -300:
                continue
            ra, rb = a["rect"], b["rect"]
            gx = max(rb[0] - ra[2], ra[0] - rb[2], 0)
            gy = max(rb[1] - ra[3], ra[1] - rb[3], 0)
            if math.hypot(gx, gy) > REACH:
                continue
            n = 0
            if gx == 0 and gy == 0 and dz < 0:
                # b is under a (a platform over the floor): step off a's sides onto b
                for x, y, dx, dy in drop_spots(ra):
                    if n >= max_per_pair:
                        break
                    ax, ay = x + dx * (16 + DROP_OUT), y + dy * (16 + DROP_OUT)
                    if not (rb[0] + 16 < ax < rb[2] - 16 and rb[1] + 16 < ay < rb[3] - 16):
                        continue
                    if not free_at(B, (x, y, a["z"])) or not free_at(B, (ax, ay, b["z"])):
                        continue
                    obst, ceil = column_profile(B, x, y, a["z"], ax, ay)
                    out.append({"from": ia, "to": ib, "takeoff": [x, y, a["z"]], "aim": [ax, ay, b["z"]], "dir": [dx, dy],
                                "runup": ray_in_rect(ra, x, y, -dx, -dy, 400.0),
                                "landDepth": ray_in_rect(rb, x + dx * 16.5, y + dy * 16.5, dx, dy, 400.0),
                                "obst": obst, "ceil": ceil, "dist": 16.0, "dz": dz})
                    n += 1
                continue
            for x, y in takeoff_spots(ra, rb, rng):
                if n >= max_per_pair:
                    break
                inside = rb[0] - 20 < x < rb[2] + 20 and rb[1] - 20 < y < rb[3] + 20
                near = rect_nearest(rb, x, y)
                dist = math.hypot(near[0] - x, near[1] - y)
                if inside or dist > REACH + 20 or not free_at(B, (x, y, a["z"])):
                    continue
                # aim: the nearest point of b, pushed inside by 40 (or b's middle if it is small)
                cx, cy = (rb[0] + rb[2]) / 2, (rb[1] + rb[3]) / 2
                ux, uy = cx - near[0], cy - near[1]
                ul = math.hypot(ux, uy)
                push = min(40.0, ul)
                ax, ay = (near[0] + ux / ul * push, near[1] + uy / ul * push) if ul > 1e-3 else (cx, cy)
                dx, dy = ax - x, ay - y
                dl = math.hypot(dx, dy)
                if dl < 8:
                    continue
                dx, dy = dx / dl, dy / dl
                runup = ray_in_rect(ra, x, y, -dx, -dy, 400.0)
                ex, ey = rect_nearest(rb, x, y)
                land_depth = ray_in_rect(rb, ex + dx * 0.5, ey + dy * 0.5, dx, dy, 400.0)
                obst, ceil = column_profile(B, x, y, a["z"], ax, ay)
                out.append({"from": ia, "to": ib, "takeoff": [x, y, a["z"]], "aim": [ax, ay, b["z"]], "dir": [dx, dy],
                            "runup": runup, "landDepth": land_depth, "obst": obst, "ceil": ceil,
                            "dist": dist, "dz": dz})
                n += 1
    return P, out


def features(c, level_idx):
    f = [c["dist"] / 256.0, c["dz"] / 256.0, c["landDepth"] / 256.0, min(c["runup"], 400) / 256.0]
    f += [v / 256.0 for v in c["obst"]] + [v / 256.0 for v in c["ceil"]]
    oh = [0.0] * 4
    oh[level_idx] = 1.0
    return f + oh


# ---------------------------------------------------------------- batched simulator

def speed_after(runup):
    """the speed reached on a run of this length from a stand (ground accel and friction at FRAME_MS)"""
    dt = FRAME_MS / 1000.0
    v, d = 0.0, 0.0
    while d < runup and v < RUN - 0.01:
        drop = max(v, STOPSPEED) * FRICTION * dt
        v = max(0.0, v - drop)
        v = min(RUN, v + ACC_G * dt * RUN)
        d += v * dt
    return v if d >= runup or v >= RUN - 0.01 else v


def simulate(boxes, start, vel, wish, level, hold_ms=None, until_z=None, record=False, frame_ms=FRAME_MS, device=DEV,
             aim=None, turn_ms=None, row_level=None):
    """B jumps at once. start [B,3] feet on the ground, vel [B,3], wish [B,2] the air input as a velocity (direction *
    wishspeed), level [B] Force level. Jump is pressed on frame 0 and held while (t < hold_ms) or, height mode, while
    feet z < until_z (capped 1500 ms). Returns dict of tensors (landed, land pos, apex, impact speed, hold frames,
    hit ceiling) and optionally the per-frame feet positions [F,B,3]."""
    f32 = torch.float32
    bx = torch.as_tensor(np.asarray(boxes, np.float32), device=device)     # [N,6], or [NL,N,6] with row_level
    lo = bx[..., :3] - torch.tensor([HALF, HALF, HEIGHT], device=device)   # feet-space expanded boxes
    hi = bx[..., 3:] + torch.tensor([HALF, HALF, 0.0], device=device)
    if row_level is not None:                                               # several levels in one batch: per row
        rl = torch.as_tensor(row_level, dtype=torch.long, device=device)
        lo, hi = lo[rl], hi[rl]                                             # [B,N,3]
    else:
        lo, hi = lo.unsqueeze(0), hi.unsqueeze(0)                           # [1,N,3]
    p = torch.as_tensor(start, dtype=f32, device=device).clone()
    v = torch.as_tensor(vel, dtype=f32, device=device).clone()
    w = torch.as_tensor(wish, dtype=f32, device=device)
    lvl = torch.as_tensor(level, dtype=torch.long, device=device)
    Bn = p.shape[0]
    H = torch.tensor(FJ_H, device=device)[lvl]
    S = torch.tensor(FJ_S, device=device)[lvl]
    holdms = torch.as_tensor(hold_ms, dtype=f32, device=device) if hold_ms is not None else None
    untz = torch.as_tensor(until_z, dtype=f32, device=device) if until_z is not None else None
    ground = torch.ones(Bn, dtype=torch.bool, device=device)
    jumping = torch.zeros_like(ground)
    held = torch.zeros_like(ground)
    released = torch.zeros_like(ground)
    left = torch.zeros_like(ground)          # has left the ground (jump happened)
    landed = torch.zeros_like(ground)
    hitceil = torch.zeros_like(ground)
    zstart = p[:, 2].clone()
    apex = p[:, 2].clone()
    impact = torch.zeros(Bn, device=device)
    holdf = torch.zeros(Bn, device=device)
    dt = frame_ms / 1000.0
    wl = torch.linalg.norm(w, dim=1)
    wdir0 = w / wl.clamp(min=1e-6).unsqueeze(1)
    aimt = torch.as_tensor(aim, dtype=f32, device=device) if aim is not None else None
    turnt = torch.as_tensor(turn_ms, dtype=f32, device=device) if turn_ms is not None else None
    tjump = torch.full((Bn,), 1e9, device=device)          # when it left the ground (ms)
    path = [] if record else None
    for fr in range(MAX_FRAMES):
        t = fr * frame_ms
        active = ~landed
        if holdms is not None:
            up = (t < holdms) | (fr == 0)
        else:
            up = ((p[:, 2] < untz) & (t < 1500)) | (fr == 0)
        up = up & ~released & active
        released = released | (~up & left)
        holdf = holdf + (up & active).float()
        held = held & up
        # PM_CheckJump: on the ground, a press (not still held) jumps
        jump_now = ground & up & ~held & active
        v[:, 2] = torch.where(jump_now, torch.full_like(v[:, 2], JUMP_V), v[:, 2])
        zstart = torch.where(jump_now, p[:, 2], zstart)
        jumping = jumping | jump_now
        held = held | jump_now
        ground = ground & ~jump_now
        left = left | jump_now
        tjump = torch.where(jump_now, torch.full_like(tjump, float(t)), tjump)
        if aimt is not None:
            to = aimt - p[:, :2]
            tol = torch.linalg.norm(to, dim=1, keepdim=True)
            steer = (~ground & (t - tjump >= turnt) & (tol[:, 0] > 4)).unsqueeze(1)
            wdir = torch.where(steer, to / tol.clamp(min=1e-6), wdir0)
        else:
            wdir = wdir0
        # the Force hold (in the air, rising, jump held, level > 0)
        fh = ~ground & ~jump_now & jumping & held & (v[:, 2] > 0) & (lvl > 0) & active
        cur = p[:, 2] - zstart
        push = JUMP_V + (H - cur) / H * S / 10.0
        cap = torch.minimum(v[:, 2], torch.full_like(v[:, 2], JUMP_V))
        nv = torch.where(cur < H, push, torch.where((cur > FJ_H[0]) & (cur < H - FJ_H[0]), cap, torch.zeros_like(cur)))
        v[:, 2] = torch.where(fh, nv, v[:, 2])
        # horizontal: ground friction + accel, air accel (wish keeps its speed)
        hv = v[:, :2]
        spd = torch.linalg.norm(hv, dim=1)
        drop = torch.clamp(spd, min=STOPSPEED) * FRICTION * dt
        scale = torch.where(spd > 0, torch.clamp(spd - drop, min=0) / spd.clamp(min=1e-6), torch.zeros_like(spd))
        hv = torch.where(ground.unsqueeze(1), hv * scale.unsqueeze(1), hv)
        acc = torch.where(ground, torch.full_like(spd, ACC_G), torch.full_like(spd, ACC_A))
        cur_s = (hv * wdir).sum(1)
        add = wl - cur_s
        accs = torch.minimum(acc * dt * wl, add.clamp(min=0))
        hv = hv + wdir * accs.unsqueeze(1)
        v = torch.cat([hv, v[:, 2:]], 1)
        # gravity (half before the move, as PM_StepSlideMove)
        vz0 = v[:, 2].clone()
        vz1 = torch.where(ground, torch.zeros_like(vz0), vz0 - GRAV * dt)
        mv = torch.stack([v[:, 0] * dt, v[:, 1] * dt, (vz0 + vz1) * 0.5 * dt], 1)
        v[:, 2] = vz1
        mv = torch.where(active.unsqueeze(1), mv, torch.zeros_like(mv))
        # move axis by axis against the boxes
        for ax in range(3):
            np_ = p.clone()
            np_[:, ax] = p[:, ax] + mv[:, ax]
            inside = ((np_.unsqueeze(1) > lo + 0.01) & (np_.unsqueeze(1) < hi - 0.01)).all(2)      # [B,N]
            if ax < 2:
                pos = mv[:, ax] > 0
                lim_pos = torch.where(inside, lo[..., ax] - 0.02, torch.full_like(inside, 1e9, dtype=f32)).min(1).values
                lim_neg = torch.where(inside, hi[..., ax] + 0.02, torch.full_like(inside, -1e9, dtype=f32)).max(1).values
                hit = inside.any(1)
                newc = torch.where(pos, torch.minimum(np_[:, ax], lim_pos), torch.maximum(np_[:, ax], lim_neg))
                np_[:, ax] = torch.where(hit, newc, np_[:, ax])
                v[:, ax] = torch.where(hit, torch.zeros_like(v[:, ax]), v[:, ax])
            else:
                down = mv[:, 2] <= 0
                top = torch.where(inside, hi[..., 2], torch.full_like(inside, -1e9, dtype=f32)).max(1).values
                bot = torch.where(inside, lo[..., 2], torch.full_like(inside, 1e9, dtype=f32)).min(1).values
                hit = inside.any(1)
                land_now = hit & down & ~ground & left
                ceil_now = hit & ~down
                impact = torch.where(land_now, -vz0.clamp(max=0) + 0 * impact, impact)
                np_[:, 2] = torch.where(hit & down, top, torch.where(ceil_now, bot - 0.02, np_[:, 2]))
                v[:, 2] = torch.where(hit, torch.zeros_like(v[:, 2]), v[:, 2])
                hitceil = hitceil | (ceil_now & active)
                landed = landed | land_now
                ground = ground | (hit & down)
            p = np_
        # walked off an edge (a standing body with no floor under it): falls
        if True:
            probe = p.clone()
            probe[:, 2] -= 0.5
            under = ((probe.unsqueeze(1) > lo + 0.01) & (probe.unsqueeze(1) < hi - 0.01)).all(2).any(1)
            ground = ground & under
        apex = torch.maximum(apex, p[:, 2])
        if record:
            path.append(p.clone())
        if fr % 16 == 15 and bool((landed | (p[:, 2] < -400)).all()):
            break
    out = {"landed": landed, "pos": p, "apex": apex, "impact": impact, "holdms": holdf * frame_ms, "hitceil": hitceil}
    if record:
        out["path"] = torch.stack(path, 0)
    return out


def on_piece(piece, pos, margin=MARGIN):
    """landed on this piece's top with this much of it left round the feet"""
    x, y, z = pos
    r = piece["rect"]
    if abs(z - piece["z"]) > 1.0:
        return False, 0.0
    m = min(x - r[0], r[2] - x, y - r[1], r[3] - y)
    return m >= margin - 16, m + 16          # feet centre: the box edge is 16 out; margin counts from the box edge


# ---------------------------------------------------------------- teacher

PAD_BOX = [1e6, 1e6, 1e6, 1e6 + 1, 1e6 + 1, 1e6 + 1]      # far away: pads a level's box list


def teach_levels(levels, device=DEV):
    """several levels in one simulator batch (keeps the GPU busy): [(P, C, labels)] per level, seeded by its seed"""
    built, rows_all, rl = [], [], []
    for li, lev in enumerate(levels):
        P, C = candidates(lev, random.Random(lev["seed"]))
        rows = teacher_rows(C)
        built.append((P, C, rows))
        rows_all += [(li,) + r for r in rows]
    if not rows_all:
        return [(P, C, []) for P, C, _ in built]
    nmax = max(len(l["boxes"]) for l in levels)
    boxes = np.array([l["boxes"] + [PAD_BOX] * (nmax - len(l["boxes"])) for l in levels], np.float32)
    arrs = teacher_arrays([r[1:] for r in rows_all], [built[r[0]][1][r[1]] for r in rows_all])
    r = simulate(boxes, *arrs[:4], until_z=arrs[4], device=device, aim=arrs[5], turn_ms=arrs[6],
                 row_level=np.array([q[0] for q in rows_all], np.int64))
    landed, pos, impact, holdms = (r[k].cpu().numpy() for k in ("landed", "pos", "impact", "holdms"))
    out, k0 = [], 0
    for P, C, rows in built:
        n = len(rows)
        labels, _ = teacher_label(P, C, rows, landed[k0:k0 + n], pos[k0:k0 + n], impact[k0:k0 + n], holdms[k0:k0 + n], False)
        out.append((P, C, labels))
        k0 += n
    return out


def teacher_rows(C):
    rows = []      # (ci, lvl, speed, clear, yaw, turn)
    for ci, c in enumerate(C):
        vmax = speed_after(c["runup"])
        for L in range(4):
            for s in SPEEDS:
                if s > vmax + 1:
                    continue
                for cl in (CLEARS if L > 0 else [None]):
                    for st in (STEERS if s > 0 else STEERS[:1]):
                        rows.append((ci, L, s, cl, st[0], st[1]))
    return rows


def teacher_arrays(rows, cands):
    n = len(rows)
    start = np.zeros((n, 3), np.float32); vel = np.zeros((n, 3), np.float32); wish = np.zeros((n, 2), np.float32)
    lv = np.zeros(n, np.int64); untz = np.zeros(n, np.float32); aim = np.zeros((n, 2), np.float32); turn = np.zeros(n, np.float32)
    for k, ((ci, L, s, cl, yaw, tm), c) in enumerate(zip(rows, cands)):
        d = rot(c["dir"], yaw)
        start[k] = c["takeoff"]; vel[k, :2] = d * s; wish[k] = d * max(s, 1.0); lv[k] = L
        untz[k] = (c["aim"][2] + cl) if cl is not None else -1e9
        aim[k] = c["aim"][:2]; turn[k] = tm
    return start, vel, wish, lv, untz, aim, turn


def teacher_label(P, C, rows, landed, pos, impact, holdms, keep_tries):
    best, tries = {}, {}
    for k, (ci, L, s, cl, yaw, tm) in enumerate(rows):
        c = C[ci]
        ok, m = False, 0.0
        if landed[k] and impact[k] < MAX_IMPACT:
            ok, m = on_piece(P[c["to"]], pos[k])
        if keep_tries:
            tries.setdefault((ci, L), []).append((k, bool(ok)))
        if not ok:
            continue
        key = (holdms[k] if L > 0 else 0.0, abs(yaw), s, -m)
        cur = best.get((ci, L))
        if cur is None or key < cur[0]:
            best[(ci, L)] = (key, {"speed": s, "holdMs": float(holdms[k]), "margin": float(m), "k": k,
                                   "yaw": yaw, "turnMs": tm, "landing": pos[k].tolist()})
    labels = [(ci, L, best[(ci, L)][1] if (ci, L) in best else None) for ci in range(len(C)) for L in range(4)]
    return labels, tries


def teach_level(level, rng, keep_tries=False, device=DEV):
    """every candidate x Force level: the best plan by brute force (speeds x holds), as a label"""
    P, C = candidates(level, rng)
    if not C:
        return P, C, []
    rows = []      # (ci, lvl, speed, clear)
    for ci, c in enumerate(C):
        vmax = speed_after(c["runup"])
        for L in range(4):
            for s in SPEEDS:
                if s > vmax + 1:
                    continue
                for cl in (CLEARS if L > 0 else [None]):
                    for st in (STEERS if s > 0 else STEERS[:1]):
                        rows.append((ci, L, s, cl, st[0], st[1]))
    n = len(rows)
    start = np.zeros((n, 3), np.float32)
    vel = np.zeros((n, 3), np.float32)
    wish = np.zeros((n, 2), np.float32)
    lv = np.zeros(n, np.int64)
    untz = np.zeros(n, np.float32)
    aim = np.zeros((n, 2), np.float32)
    turn = np.zeros(n, np.float32)
    for k, (ci, L, s, cl, yaw, tm) in enumerate(rows):
        c = C[ci]
        start[k] = c["takeoff"]
        d = rot(c["dir"], yaw)
        vel[k, :2] = d * s
        wish[k] = d * max(s, 1.0)
        lv[k] = L
        untz[k] = (c["aim"][2] + cl) if cl is not None else -1e9
        aim[k] = c["aim"][:2]
        turn[k] = tm
    r = simulate(level["boxes"], start, vel, wish, lv, until_z=untz, record=keep_tries, device=device, aim=aim, turn_ms=turn)
    landed = r["landed"].cpu().numpy()
    pos = r["pos"].cpu().numpy()
    impact = r["impact"].cpu().numpy()
    holdms = r["holdms"].cpu().numpy()
    best = {}
    tries = {}
    for k, (ci, L, s, cl, yaw, tm) in enumerate(rows):
        c = C[ci]
        ok, m = False, 0.0
        if landed[k] and impact[k] < MAX_IMPACT:
            ok, m = on_piece(P[c["to"]], pos[k])
        if keep_tries:
            tries.setdefault((ci, L), []).append((k, bool(ok)))
        if not ok:
            continue
        key = (holdms[k] if L > 0 else 0.0, abs(yaw), s, -m)
        cur = best.get((ci, L))
        if cur is None or key < cur[0]:
            best[(ci, L)] = (key, {"speed": s, "holdMs": float(holdms[k]), "margin": float(m), "k": k,
                                   "yaw": yaw, "turnMs": tm, "landing": pos[k].tolist()})
    labels = []
    for ci in range(len(C)):
        for L in range(4):
            b = best.get((ci, L))
            labels.append((ci, L, b[1] if b else None))
    extra = {"rows": rows, "result": r, "tries": tries} if keep_tries else None
    return P, C, labels if not keep_tries else (labels, extra)


def plan_check(level, C, P, plans, device=DEV, record=True):
    """simulate model plans: list of (ci, L, speed, holdMs, yaw, turnMs) -> results with arcs"""
    if not plans:
        return []
    n = len(plans)
    start = np.zeros((n, 3), np.float32); vel = np.zeros((n, 3), np.float32); wish = np.zeros((n, 2), np.float32)
    lv = np.zeros(n, np.int64); hold = np.zeros(n, np.float32)
    aim = np.zeros((n, 2), np.float32); turn = np.zeros(n, np.float32)
    for k, (ci, L, s, h, yaw, tm) in enumerate(plans):
        c = C[ci]
        d = rot(c["dir"], yaw)
        start[k] = c["takeoff"]; vel[k, :2] = d * s; wish[k] = d * max(s, 1.0)
        lv[k] = L; hold[k] = h; aim[k] = c["aim"][:2]; turn[k] = tm
    r = simulate(level["boxes"], start, vel, wish, lv, hold_ms=hold, record=record, device=device, aim=aim, turn_ms=turn)
    landed = r["landed"].cpu().numpy(); pos = r["pos"].cpu().numpy(); impact = r["impact"].cpu().numpy()
    path = r["path"].cpu().numpy() if record else None
    out = []
    for k, (ci, L, s, h, yaw, tm) in enumerate(plans):
        ok, m = False, 0.0
        if landed[k] and impact[k] < MAX_IMPACT:
            ok, m = on_piece(P[C[ci]["to"]], pos[k])
        arc = None
        if record:
            arc = trim_arc(path[:, k, :])
        out.append({"ok": bool(ok), "margin": float(m), "landing": pos[k].tolist(), "arc": arc})
    return out


def rot(d, deg):
    a = math.radians(deg)
    return np.array([d[0] * math.cos(a) - d[1] * math.sin(a), d[0] * math.sin(a) + d[1] * math.cos(a)], np.float32)


def trim_arc(path, every=2):
    """the per-frame feet points until it stops moving, every 2nd frame, rounded"""
    last = len(path) - 1
    while last > 1 and np.allclose(path[last], path[last - 1]):
        last -= 1
    pts = path[: last + 1: every].tolist()
    if (last % every) != 0:
        pts.append(path[last].tolist())
    return [[round(a, 1) for a in q] for q in pts]
