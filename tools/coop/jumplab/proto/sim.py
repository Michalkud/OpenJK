"""Jump lab prototype: test levels of boxes, a batched JK2 jump simulator (torch), candidates, features, teacher.

Physics follows codeJK2/game/bg_pmove.cpp as written up in docs/coop/jump-physics.md (section 2; section 5 rows 1-7
and 13 are modelled here): one Pmove per 8 ms usercmd; the bot's inputs (jump held, facing) change only on 50 ms
server frames counted from the press; jump velocity 225 plus the Force push on the press frame; Force jump hold
(METROID_JUMP branch of PM_CheckJump): while jump is held and rising, vz = 225 + (H - cur) / H * S / 10 until the
rise over the takeoff reaches H, which needs Force points above 32 (5 per 150 ms of level time); the apex cap after
release (vz = 0 once the next move would pass H); air control in command units (wishspeed = the stick, x1.35 against
the velocity); air step-up (18) when blocked and falling; fall damage from the drop below the takeoff only.
Not modelled (section 5): special jumps (8, the executor presses with f >= 0, r == 0), ground trace 0.25 (10), swept
3D collision with clipping (11), per-map gravity (12), crouch in the air (15), zstart == 0 truthiness (16), the 250 ms
unclipped slide after a hard landing (17).
Points are feet positions (Quake units, z up); the player box is x,y +-16, z 0..64 over the feet.
"""
import math, random, json
import numpy as np
import torch

JUMP_V, GRAV, RUN = 225.0, 800.0, 250.0
ACC_G, ACC_A, FRICTION, STOPSPEED = 12.0, 4.0, 6.0, 100.0
AIR_DECEL = 1.35                        # pm_airDecelRate: air wish against the velocity
FJ_H = [32.0, 96.0, 192.0, 384.0]
FJ_S = [225.0, 420.0, 590.0, 840.0]
HALF, HEIGHT = 16.0, 64.0
STEPSIZE = 18.0
FRAME_MS = 8                            # one Pmove per client frame (com_maxfps 125)
MAX_FRAMES = 380                        # ceil(3040 / FRAME_MS)
DECIDE_MS = 50                          # the bot's inputs change only on server frames (sv_fps 20), from the press
FP0 = 100.0                             # Force points at the press (full bar)
FALL_FREE, FALL_HURT = 128.0, 100.0     # damage iff drop below takeoff >= max(FALL_FREE, H) + FALL_HURT
SPEEDS = [0.0, 88.6, 169.3, 250.0]      # run speed 250 * f / 127 for the stick f = 0, 45, 86, 127
CLEARS = [None, 12.0, 40.0, 90.0]       # height-based hold: hold until feet rise this far over the target's top
# direction change: take off turned by YAW degrees from the line to the aim, then from TURN ms after takeoff face the
# aim point (same stick f: air accel 4 with wishspeed f, PM_AirMove). (0, 0) is the straight jump.
STEERS = [(0.0, 0.0)] + [(y, t) for y in (-50.0, -25.0, 25.0, 50.0) for t in (150.0, 350.0)]
NFEAT = 24
MARGIN = 8.0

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
            if dz > 420 or dz < -484:              # Force 3 lands drops down to 484 unhurt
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


def stick(s):
    """the forwardmove that runs at speed s (ground speed 250 * f / 127); the bot keeps it in the air"""
    return float(round(127.0 * min(max(float(s), 0.0), RUN) / RUN))


def hurt_rule(zstart, z, H):
    """fall damage (bg_pmove.cpp PM_CrashLand, player): the drop below the takeoff, not the landing speed"""
    return (zstart - z) >= torch.clamp(H, min=FALL_FREE) + FALL_HURT


def ctl_init(start, vel, wish, level, hold_ms=None, until_z=None, aim=None, turn_ms=None, fp0=FP0, device=DEV,
             jump=True):
    """per-row state of the jump controller (shared by simulate and gamesim.simulate_game)"""
    f32 = torch.float32
    t = lambda a, dt=f32: torch.as_tensor(np.asarray(a), dtype=dt, device=device).clone()
    st = {"p": t(start), "v": t(vel), "lvl": t(level, torch.long)}
    B = len(st["p"])
    st["H"] = torch.tensor(FJ_H, device=device)[st["lvl"]]
    st["S"] = torch.tensor(FJ_S, device=device)[st["lvl"]]
    w = t(wish)
    st["wl"] = torch.linalg.norm(w, dim=1)                         # stick length (command units)
    st["wdir"] = w / st["wl"].clamp(min=1e-6).unsqueeze(1)          # facing; turns to the aim after turn_ms
    if hold_ms is not None:     # hold mode: released on the first server frame at or after hold_ms (at least one)
        hq = torch.ceil(t(hold_ms) / DECIDE_MS) * DECIDE_MS
        st["hold"] = hq.clamp(min=DECIDE_MS) if jump else hq
    else:                       # height mode: the decision made on each server frame, kept in between
        st["untz"] = t(until_z)
        st["dec"] = torch.full((B,), bool(jump), dtype=torch.bool, device=device)
    st["aim"] = t(aim) if aim is not None else None
    st["turn"] = t(turn_ms) if turn_ms is not None else None
    z = torch.zeros(B, dtype=torch.bool, device=device)
    st["ground"] = ~z
    for k in ("jumping", "held", "released", "left", "landed", "hitceil", "lev"):
        st[k] = z.clone()
    st["zstart"] = st["p"][:, 2].clone(); st["apex"] = st["p"][:, 2].clone()
    st["impact"] = torch.zeros(B, device=device)
    st["holdq"] = torch.zeros(B, device=device)                    # 50 ms decisions that held jump
    st["tjump"] = torch.full((B,), 1e9, device=device)
    st["fp"] = torch.as_tensor(fp0, dtype=f32, device=device).expand(B).clone()
    st["levdeb"] = torch.full((B,), -1e9, device=device)
    st["regdeb"] = torch.full((B,), -1e9, device=device)
    return st


def ctl_step(st, fr, frame_ms, active, jump=True):
    """one usercmd up to the move: inputs, Force power update, PM_CheckJump (press, push, hold), friction, accel, the
    apex cap, gravity. Updates st["v"], st["ground"] and the flags; returns the move [B,3] and vz before gravity."""
    t = fr * frame_ms
    dt = frame_ms / 1000.0
    p, v, ground = st["p"], st["v"], st["ground"]
    lt = float((t // DECIDE_MS) * DECIDE_MS)                        # level.time: the last server frame
    nb = 1 if fr == 0 else t // DECIDE_MS - (t - frame_ms) // DECIDE_MS     # server frames since the last usercmd
    if "hold" in st:
        up = t < st["hold"]
    else:
        if nb and fr > 0:
            st["dec"] = (p[:, 2] < st["untz"]) & (t < 1500)
        up = st["dec"]
    up = up & ~st["released"] & active
    st["released"] = st["released"] | (~up & st["left"])
    if nb:
        st["holdq"] = st["holdq"] + (up & active).float() * (DECIDE_MS * nb)
    lvl, H, S = st["lvl"], st["H"], st["S"]
    # WP_ForcePowersUpdate (before Pmove): levitation drains 5 per 150 ms of level time while held and rising
    fju = ~ground & st["jumping"] & (v[:, 2] > 0) & (lvl > 0)
    lev = st["lev"] & fju & up
    drain = lev & (st["levdeb"] < lt)
    st["fp"] = torch.where(drain, (st["fp"] - 5).clamp(min=0), st["fp"])
    st["levdeb"] = torch.where(drain, torch.full_like(st["levdeb"], lt + 100), st["levdeb"])
    regen = ~lev & (st["regdeb"] < lt) & active
    st["fp"] = torch.where(regen, (st["fp"] + 1).clamp(max=100), st["fp"])
    st["regdeb"] = torch.where(regen, torch.full_like(st["regdeb"], lt + 100), st["regdeb"])
    # PM_CheckJump: on the ground, a press (not still held) jumps
    held = st["held"] & up
    jump_now = ground & up & ~held & active
    v[:, 2] = torch.where(jump_now, torch.full_like(v[:, 2], JUMP_V), v[:, 2])
    st["zstart"] = torch.where(jump_now, p[:, 2], st["zstart"])
    st["jumping"] = st["jumping"] | jump_now
    st["held"] = held = held | jump_now
    ground = ground & ~jump_now
    st["left"] = st["left"] | jump_now
    st["tjump"] = torch.where(jump_now, torch.full_like(st["tjump"], float(t)), st["tjump"])
    # the Force hold (METROID_JUMP; on the press frame too: vz = 225 + S/10). Not modelled: the fjc flag (only after
    # a stop while still held, never with these inputs)
    fh = ~ground & st["jumping"] & held & (v[:, 2] > 0) & (lvl > 0) & active
    cur = p[:, 2] - st["zstart"]
    pushok = ((cur <= FJ_H[0]) | (st["fp"] > 0)) & (cur < H)
    push = JUMP_V + (H - cur) / H * S / 10.0
    cap = torch.minimum(v[:, 2], torch.full_like(v[:, 2], JUMP_V))
    nv = torch.where(pushok, push, torch.where((cur > FJ_H[0]) & (cur < H - FJ_H[0]), cap, torch.zeros_like(cur)))
    v[:, 2] = torch.where(fh, nv, v[:, 2])
    st["lev"] = lev | (fh & pushok & (cur > FJ_H[0]))
    # facing: from turn_ms after takeoff, toward the aim point, set on server frames
    if st["aim"] is not None and nb:
        to = st["aim"] - p[:, :2]
        tol = torch.linalg.norm(to, dim=1, keepdim=True)
        steer = (~ground & (t - st["tjump"] >= st["turn"]) & (tol[:, 0] > 4)).unsqueeze(1)
        st["wdir"] = torch.where(steer, to / tol.clamp(min=1e-6), st["wdir"])
    wdir, wl = st["wdir"], st["wl"]
    # horizontal: ground friction + accel (wishspeed 250 f / 127), air accel (wishspeed f, x1.35 against the velocity)
    hv = v[:, :2]
    spd = torch.linalg.norm(hv, dim=1)
    drop = torch.clamp(spd, min=STOPSPEED) * FRICTION * dt
    scale = torch.where(spd > 0, torch.clamp(spd - drop, min=0) / spd.clamp(min=1e-6), torch.zeros_like(spd))
    hv = torch.where(ground.unsqueeze(1), hv * scale.unsqueeze(1), hv)
    cur_s = (hv * wdir).sum(1)
    ws = torch.where(ground, wl * (RUN / 127.0), wl * torch.where(cur_s < 0, AIR_DECEL, 1.0))
    acc = torch.where(ground, torch.full_like(spd, ACC_G), torch.full_like(spd, ACC_A))
    accs = torch.minimum(acc * dt * ws, (ws - cur_s).clamp(min=0))
    hv = hv + wdir * accs.unsqueeze(1)
    v = torch.cat([hv, v[:, 2:]], 1)
    # the apex cap (PM_AirMove, Force >= 1, held or not)
    cap3 = ~ground & st["jumping"] & (lvl > 0) & (v[:, 2] > 0) & (p[:, 2] - st["zstart"] + v[:, 2] * dt >= H)
    v[:, 2] = torch.where(cap3, torch.zeros_like(v[:, 2]), v[:, 2])
    # gravity (half before the move, as PM_StepSlideMove)
    vz0 = v[:, 2].clone()
    vz1 = torch.where(ground, torch.zeros_like(vz0), vz0 - GRAV * dt)
    mv = torch.stack([v[:, 0] * dt, v[:, 1] * dt, (vz0 + vz1) * 0.5 * dt], 1)
    v[:, 2] = vz1
    mv = torch.where(active.unsqueeze(1), mv, torch.zeros_like(mv))
    st["v"], st["ground"] = v, ground
    return mv, vz0


def _inside(q, lo, hi):
    return ((q.unsqueeze(1) > lo + 0.01) & (q.unsqueeze(1) < hi - 0.01)).all(2)      # [B,N]


def _axis_move(q, d, ax, lo, hi):
    """move points q along horizontal axis ax by d; stop at the first box entered (backed off 0.02) -> coord, hit"""
    np_ = q.clone()
    np_[:, ax] = q[:, ax] + d
    inside = _inside(np_, lo, hi)
    pos = d > 0
    lim_pos = torch.where(inside, lo[..., ax] - 0.02, torch.full_like(inside, 1e9, dtype=torch.float32)).min(1).values
    lim_neg = torch.where(inside, hi[..., ax] + 0.02, torch.full_like(inside, -1e9, dtype=torch.float32)).max(1).values
    hit = inside.any(1)
    newc = torch.where(pos, torch.minimum(np_[:, ax], lim_pos), torch.maximum(np_[:, ax], lim_neg))
    return torch.where(hit, newc, np_[:, ax]), hit


def _step_up(p, d, ax, newc, rows, lo, hi):
    """PM_StepSlideMove on boxes for blocked rows: up 18 (to a ceiling), the axis move, down by the lift; kept where
    it got further -> (axis coord, z)"""
    ov = ((p[:, None, 0] > lo[..., 0] + 0.01) & (p[:, None, 0] < hi[..., 0] - 0.01) &
          (p[:, None, 1] > lo[..., 1] + 0.01) & (p[:, None, 1] < hi[..., 1] - 0.01))
    above = ov & (lo[..., 2] >= p[:, None, 2] - 0.01)
    zc = torch.minimum(p[:, 2] + STEPSIZE,
                       torch.where(above, lo[..., 2] - 0.02, torch.full_like(above, 1e9, dtype=torch.float32)).min(1).values)
    zc = torch.maximum(zc, p[:, 2])
    pu = p.clone(); pu[:, 2] = zc
    ac, _ = _axis_move(pu, d, ax, lo, hi)
    pu[:, ax] = ac
    ov = ((pu[:, None, 0] > lo[..., 0] + 0.01) & (pu[:, None, 0] < hi[..., 0] - 0.01) &
          (pu[:, None, 1] > lo[..., 1] + 0.01) & (pu[:, None, 1] < hi[..., 1] - 0.01))
    under = ov & (hi[..., 2] <= zc[:, None] + 0.01) & (hi[..., 2] >= p[:, None, 2])
    zd = torch.maximum(p[:, 2], torch.where(under, hi[..., 2], torch.full_like(under, -1e9, dtype=torch.float32)).max(1).values)
    better = rows & ((ac - p[:, ax]).abs() > (newc - p[:, ax]).abs() + 1e-3)
    return torch.where(better, ac, newc), torch.where(better, zd, p[:, 2]), better


def sim_out(st, frame_ms):
    hurt = st["landed"] & hurt_rule(st["zstart"], st["p"][:, 2], st["H"])
    return {"landed": st["landed"], "pos": st["p"], "apex": st["apex"], "impact": st["impact"], "hurt": hurt,
            "holdms": st["holdq"], "hitceil": st["hitceil"], "fp": st["fp"]}


def simulate(boxes, start, vel, wish, level, hold_ms=None, until_z=None, record=False, frame_ms=FRAME_MS, device=DEV,
             aim=None, turn_ms=None, row_level=None, fp0=FP0):
    """B jumps at once. start [B,3] feet on the ground, vel [B,3], wish [B,2] the stick in the air (command units:
    facing direction * forwardmove f, see stick()), level [B] Force level. Jump is pressed on frame 0 and held while
    (t < hold_ms, at least one 50 ms server frame) or, height mode, while feet z < until_z (decided on server frames,
    capped 1500 ms). Returns dict of tensors (landed, land pos, apex, impact speed, hurt (fall damage), hold ms (a
    multiple of 50), hit ceiling, Force points left) and optionally the per-frame feet positions [F,B,3]."""
    f32 = torch.float32
    bx = torch.as_tensor(np.asarray(boxes, np.float32), device=device)     # [N,6], or [NL,N,6] with row_level
    lo = bx[..., :3] - torch.tensor([HALF, HALF, HEIGHT], device=device)   # feet-space expanded boxes
    hi = bx[..., 3:] + torch.tensor([HALF, HALF, 0.0], device=device)
    if row_level is not None:                                               # several levels in one batch: per row
        rl = torch.as_tensor(row_level, dtype=torch.long, device=device)
        lo, hi = lo[rl], hi[rl]                                             # [B,N,3]
    else:
        lo, hi = lo.unsqueeze(0), hi.unsqueeze(0)                           # [1,N,3]
    st = ctl_init(start, vel, wish, level, hold_ms, until_z, aim, turn_ms, fp0, device)
    path = [] if record else None
    for fr in range(MAX_FRAMES):
        active = ~st["landed"]
        mv, vz0 = ctl_step(st, fr, frame_ms, active)
        p, v, ground = st["p"], st["v"], st["ground"]
        # move axis by axis against the boxes
        for ax in range(3):
            if ax < 2:
                newc, hit = _axis_move(p, mv[:, ax], ax, lo, hi)
                np_ = p.clone()
                rows = hit & active & ~ground & st["left"] & (v[:, 2] <= 0)     # falling and blocked: step up (D7)
                stepped = torch.zeros_like(hit)
                if bool(rows.any()):
                    newc, np_[:, 2], stepped = _step_up(p, mv[:, ax], ax, newc, rows, lo, hi)
                np_[:, ax] = newc
                v[:, ax] = torch.where(hit & ~stepped, torch.zeros_like(v[:, ax]), v[:, ax])
            else:
                np_ = p.clone()
                np_[:, 2] = p[:, 2] + mv[:, 2]
                inside = _inside(np_, lo, hi)
                down = mv[:, 2] <= 0
                top = torch.where(inside, hi[..., 2], torch.full_like(inside, -1e9, dtype=f32)).max(1).values
                bot = torch.where(inside, lo[..., 2], torch.full_like(inside, 1e9, dtype=f32)).min(1).values
                hit = inside.any(1)
                land_now = hit & down & ~ground & st["left"]
                ceil_now = hit & ~down
                st["impact"] = torch.where(land_now, -vz0.clamp(max=0), st["impact"])
                np_[:, 2] = torch.where(hit & down, top, torch.where(ceil_now, bot - 0.02, np_[:, 2]))
                v[:, 2] = torch.where(hit, torch.zeros_like(v[:, 2]), v[:, 2])
                st["hitceil"] = st["hitceil"] | (ceil_now & active)
                st["landed"] = st["landed"] | land_now
                ground = ground | (hit & down)
            p = np_
        # walked off an edge (a standing body with no floor under it): falls
        probe = p.clone()
        probe[:, 2] -= 0.5
        ground = ground & _inside(probe, lo, hi).any(1)
        st["p"], st["v"], st["ground"] = p, v, ground
        st["apex"] = torch.maximum(st["apex"], p[:, 2])
        if record:
            path.append(p.clone())
        if fr % 16 == 15 and bool((st["landed"] | (p[:, 2] < st["zstart"] - 600)).all()):
            break
    out = sim_out(st, frame_ms)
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
    landed, pos, hurt, holdms = (r[k].cpu().numpy() for k in ("landed", "pos", "hurt", "holdms"))
    out, k0 = [], 0
    for P, C, rows in built:
        n = len(rows)
        labels, _ = teacher_label(P, C, rows, landed[k0:k0 + n], pos[k0:k0 + n], hurt[k0:k0 + n], holdms[k0:k0 + n], False)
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
        start[k] = c["takeoff"]; vel[k, :2] = d * s; wish[k] = d * stick(s); lv[k] = L
        untz[k] = (c["aim"][2] + cl) if cl is not None else -1e9
        aim[k] = c["aim"][:2]; turn[k] = tm
    return start, vel, wish, lv, untz, aim, turn


def teacher_label(P, C, rows, landed, pos, hurt, holdms, keep_tries):
    """hurt: simulate's "hurt" (fall damage). ok = landed, unhurt, on the target piece"""
    best, tries = {}, {}
    for k, (ci, L, s, cl, yaw, tm) in enumerate(rows):
        c = C[ci]
        ok, m = False, 0.0
        if landed[k] and not hurt[k]:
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
        wish[k] = d * stick(s)
        lv[k] = L
        untz[k] = (c["aim"][2] + cl) if cl is not None else -1e9
        aim[k] = c["aim"][:2]
        turn[k] = tm
    r = simulate(level["boxes"], start, vel, wish, lv, until_z=untz, record=keep_tries, device=device, aim=aim, turn_ms=turn)
    landed = r["landed"].cpu().numpy()
    pos = r["pos"].cpu().numpy()
    hurt = r["hurt"].cpu().numpy()
    holdms = r["holdms"].cpu().numpy()
    best = {}
    tries = {}
    for k, (ci, L, s, cl, yaw, tm) in enumerate(rows):
        c = C[ci]
        ok, m = False, 0.0
        if landed[k] and not hurt[k]:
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
        start[k] = c["takeoff"]; vel[k, :2] = d * s; wish[k] = d * stick(s)
        lv[k] = L; hold[k] = h; aim[k] = c["aim"][:2]; turn[k] = tm
    r = simulate(level["boxes"], start, vel, wish, lv, hold_ms=hold, record=record, device=device, aim=aim, turn_ms=turn)
    landed = r["landed"].cpu().numpy(); pos = r["pos"].cpu().numpy(); hurt = r["hurt"].cpu().numpy()
    path = r["path"].cpu().numpy() if record else None
    out = []
    for k, (ci, L, s, h, yaw, tm) in enumerate(plans):
        ok, m = False, 0.0
        if landed[k] and not hurt[k]:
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
