"""A map's jumps for the game: the jump network proposes, the brush simulator verifies, a text file the game loads.

python3.11 tools/coop/jumplab/jumplist.py yavin_trial --model ~/jedi-coop/jumplab/run-game/best.pt \
    --out ~/jedi-coop/jumplab/walk/yavin_trial.jumps [--max-force 3]

Writes <out> (one verified jump per line, format in the header comment below) and <out minus .jumps>.pieces
(one standable point per piece). Both are game-derived: never commit them.

.jumps line (Quake world units, feet points = origin z + mins z):
  J <L> <runX> <runY> <runZ> <toX> <toY> <toZ> <landX> <landY> <landZ> <yawDeg> <speed> <holdMs> <turnMs>
    <aimX> <aimY> <aimZ> <apexZ> <fromPiece> <toPiece>
L: the lowest Force level the jump was verified at (bots with Force >= L). speed: horizontal speed at takeoff, what
the stick f = round(127 speed / 250) runs at (250 f / 127). yawDeg: the world facing at takeoff (the velocity's
direction). run*: where the run-up starts (standing there, stick f toward yawDeg reaches speed at to*)."""
import argparse, math, os, random, sys, time, zlib
import numpy as np
import torch

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "proto"))
import sim, gamesim, train          # noqa: E402

CPU = torch.device("cpu")
FALLBACK = os.path.join(HERE, "models", "maps-partial-best.pt")
CHUNK = 40000


def load_model(path):
    """(net, mu, sd, file used): path, else the fallback when it is missing or unreadable (mid-write)"""
    for p in (path, FALLBACK):
        if not p or not os.path.exists(p):
            continue
        try:
            ck = torch.load(p, map_location="cpu", weights_only=False)
            net = train.Net()
            net.load_state_dict(ck["state"])
            net.eval()
            return net, np.asarray(ck["mu"], np.float32), np.asarray(ck["sd"], np.float32), p
        except Exception as e:
            print(f"model {p}: {e!r}; trying the fallback", flush=True)
    sys.exit("no usable model")


def real_speed(s):
    """the speed the bot's stick reaches: 250 f / 127 for f = round(127 s / 250)"""
    return sim.RUN * sim.stick(s) / 127.0


def runup_dist(speed):
    """ground distance from a stand to `speed` with the stick that runs at it (sim.ctl_step's ground friction and
    accel at FRAME_MS: wishspeed 250 f / 127)"""
    ws = real_speed(speed)
    if ws <= 0:
        return 0.0
    dt = sim.FRAME_MS / 1000.0
    v, d = 0.0, 0.0
    for _ in range(10000):
        if v >= ws - 0.01:
            break
        v = max(0.0, v - max(v, sim.STOPSPEED) * sim.FRICTION * dt)
        v = v + min(sim.ACC_G * dt * ws, max(0.0, ws - v))
        d += v * dt
    return d


def propose_all(net, mu, sd, C, max_force):
    """train.propose's math for every Force level <= max_force with p > 0.5: {(ci, L): (p, hold, speed, yaws, turn)}"""
    X = np.array([sim.features(c, L) for c in C for L in range(4)], np.float32)
    o = []
    with torch.no_grad():
        for i in range(0, len(X), 65536):
            o.append(net(torch.tensor((X[i:i + 65536] - mu) / sd)).numpy())
    o = np.concatenate(o) if o else np.zeros((0, train.NOUT), np.float32)
    p = 1 / (1 + np.exp(-np.clip(o[:, 0], -60, 60)))
    out = {}
    ny = len(train.YAWS)
    for ci in range(len(C)):
        for L in range(max_force + 1):
            k = ci * 4 + L
            if p[k] > 0.5:
                ya = np.argsort(-o[k, 3:3 + ny])[:2]
                tu = int(np.argmax(o[k, 3 + ny:]))
                out[(ci, L)] = (float(p[k]), max(0.0, float(o[k, 1]) * 1000), min(250.0, max(0.0, float(o[k, 2]) * 250)),
                                [train.YAWS[j] for j in ya], train.TURNS[tu])
    return out


def check_tries(prop):
    """train.check's tries for one proposal -> [(speed, holdMs, yaw, turnMs)], speeds as the stick reaches them"""
    _, h, s, yaws, tm = prop
    q = sim.DECIDE_MS
    hf = max(q, round(h / q) * q)
    y0 = yaws[0]
    tries = [(hf, s, y0), (max(q, hf - q), s, y0), (hf + q, s, y0), (hf, s * 0.9, y0), (hf, min(250.0, s * 1.1), y0),
             (hf, s, yaws[1])]
    return [(real_speed(ss), float(max(q, hh)), yy, tm if yy != 0 else 0.0) for hh, ss, yy in tries]


def simulate_plans(level, C, plans):
    """plans [(ci, L, speed, holdMs, yaw, turnMs)] -> ok, margin, landing pos [N,3], apex [N] (train.game_check_plans'
    simulation and landing rule, gamesim.game_label's test)"""
    n = len(plans)
    start = np.zeros((n, 3), np.float32); vel = np.zeros((n, 3), np.float32); wish = np.zeros((n, 2), np.float32)
    lv = np.zeros(n, np.int64); hold = np.zeros(n, np.float32); aim = np.zeros((n, 2), np.float32)
    turn = np.zeros(n, np.float32); kz = np.zeros(n, np.float32); to = np.zeros(n, np.int64)
    for k, (ci, L, s, h, yaw, tm) in enumerate(plans):
        c = C[ci]
        d = sim.rot(c["dir"], yaw)
        start[k] = c["takeoff"]; vel[k, :2] = d * s; wish[k] = d * sim.stick(s)
        lv[k] = L; hold[k] = h; aim[k] = c["aim"][:2]; turn[k] = tm; to[k] = c["to"]
        kz[k] = min(c["takeoff"][2], c["aim"][2]) - gamesim.KILL_BELOW
    return run_sim(level, start, vel, wish, lv, hold, aim, turn, kz, to)


def run_sim(level, start, vel, wish, lv, hold, aim, turn, kz, to):
    oks, ms, ps, aps = [], [], [], []
    for i in range(0, len(start), CHUNK):
        sl = slice(i, i + CHUNK)
        r = gamesim.simulate_game(level, start[sl], vel[sl], wish[sl], lv[sl], hold_ms=hold[sl], device=CPU,
                                  aim=aim[sl], turn_ms=turn[sl], kill_z=kz[sl])
        landed, pos, hurt, apex = (r[k].numpy() for k in ("landed", "pos", "hurt", "apex"))
        sd, zs = gamesim.lookup(level["atlas"], to[sl], pos[:, 0], pos[:, 1])
        ok = landed.astype(bool) & ~hurt.astype(bool) & (np.abs(pos[:, 2] - zs) <= gamesim.ZTOL) & (sd >= sim.MARGIN - 16)
        oks.append(ok); ms.append(np.where(ok, sd + 16, 0.0)); ps.append(pos); aps.append(apex)
    if not oks:
        return np.zeros(0, bool), np.zeros(0), np.zeros((0, 3)), np.zeros(0)
    return np.concatenate(oks), np.concatenate(ms), np.concatenate(ps), np.concatenate(aps)


def runup_start(A, c, d, speed):
    """the run-up start for takeoff direction d, or None when the run-up leaves the takeoff piece. The full length
    (distance + 16) first, then without the 16 of margin."""
    x, y, z = c["takeoff"]
    need = runup_dist(speed)
    if need <= 0:
        return [x, y, z]
    for L in (need + 16.0, need):
        if gamesim.march(A, c["from"], x, y, -d[0], -d[1], maxd=L + 4.0) >= L:
            rx, ry = x - d[0] * L, y - d[1] * L
            _, rz = gamesim.lookup(A, np.array([c["from"]]), [rx], [ry])
            return [rx, ry, float(rz[0])]
    return None


def reverify(level, jumps):
    """the jumps as the file writes them (rounded), simulated again from those fields alone the way the game reads
    them (facing from yawDeg, stick from speed): kept when they still land; landing, apex, margin from this run"""
    r1 = lambda v: round(float(v), 1)
    for j in jumps:
        for k in ("run", "to", "aim"):
            j[k] = [r1(v) for v in j[k]]
        j["yaw"] = round(j["yaw"], 2)
        j["speed"] = round(j["speed"], 2)
    n = len(jumps)
    if n == 0:
        return []
    yaw = np.radians([j["yaw"] for j in jumps])
    d = np.stack([np.cos(yaw), np.sin(yaw)], 1)
    f = np.array([sim.stick(j["speed"]) for j in jumps])
    start = np.array([j["to"] for j in jumps], np.float32)
    vel = np.zeros((n, 3), np.float32); vel[:, :2] = d * (sim.RUN * f / 127.0)[:, None]
    wish = (d * f[:, None]).astype(np.float32)
    lv = np.array([j["L"] for j in jumps], np.int64)
    hold = np.array([j["hold"] for j in jumps], np.float32)
    aim = np.array([j["aim"][:2] for j in jumps], np.float32)
    turn = np.array([j["turn"] for j in jumps], np.float32)
    kz = np.array([min(j["to"][2], j["aim"][2]) - gamesim.KILL_BELOW for j in jumps], np.float32)
    to = np.array([j["topiece"] for j in jumps], np.int64)
    ok, margin, pos, apex = run_sim(level, start, vel, wish, lv, hold, aim, turn, kz, to)
    out = []
    for k, j in enumerate(jumps):
        if ok[k]:
            j.update(land=[r1(v) for v in pos[k]], apex=r1(apex[k]), margin=float(margin[k]))
            out.append(j)
    return out


def piece_points(P):
    """a standable point near each piece's middle: of the cells at least min(16, maxsd - 4) in, the nearest to the
    mean of all cells"""
    out = []
    for i, pc in enumerate(P):
        cells, csd = pc["cells"], pc["csd"]
        sel = np.nonzero(csd >= min(16.0, pc["maxsd"] - 4.0))[0]
        if len(sel) == 0:
            sel = np.arange(len(cells))
        m = cells[:, :2].mean(0)
        k = sel[np.argmin(np.hypot(cells[sel, 0] - m[0], cells[sel, 1] - m[1]))]
        out.append((i, cells[k], pc["area"]))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("map")
    ap.add_argument("--model", default=os.path.expanduser("~/jedi-coop/jumplab/run-game/best.pt"))
    ap.add_argument("--out", default=None)
    ap.add_argument("--max-force", type=int, default=3)
    ap.add_argument("--threads", type=int, default=4)
    a = ap.parse_args()
    out = os.path.expanduser(a.out or f"~/jedi-coop/jumplab/walk/{a.map}.jumps")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    torch.set_num_threads(a.threads)
    t0 = time.time()
    net, mu, sd, mfile = load_model(os.path.expanduser(a.model))
    level = gamesim.load_game_level(a.map)
    P, C = gamesim.game_candidates(level, random.Random(zlib.crc32(a.map.encode())))
    A = level["atlas"]
    t1 = time.time()
    print(f"{a.map}: {len(P)} pieces, {len(C)} candidates ({t1 - t0:.1f}s), model {mfile}", flush=True)

    props = propose_all(net, mu, sd, C, a.max_force)
    plans, owner = [], []
    for (ci, L), pr in sorted(props.items()):
        for s, h, yw, tm in check_tries(pr):
            plans.append((ci, L, s, h, yw, tm))
            owner.append((ci, L))
    ok, margin, pos, apex = simulate_plans(level, C, plans) if plans else simulate_plans(level, C, [])
    t2 = time.time()
    print(f"{len(props)} proposals, {len(plans)} simulated rows ({t2 - t1:.1f}s)", flush=True)

    # per (ci, L): the first try that works (train.check's order); per candidate: the lowest such L with a run-up
    first = {}
    for k, key in enumerate(owner):
        if ok[k] and key not in first:
            first[key] = k
    verified = {L: 0 for L in range(a.max_force + 1)}
    for (ci, L) in first:
        verified[L] += 1
    jumps = {}
    for (ci, L), k in sorted(first.items()):
        if ci in jumps:
            continue
        c = C[ci]
        _, _, s, h, yw, tm = plans[k]
        d = sim.rot(c["dir"], yw)
        run = runup_start(A, c, d, s)
        if run is None:
            continue
        jumps[ci] = {"L": L, "run": run, "to": c["takeoff"], "land": pos[k].tolist(),
                     "yaw": math.degrees(math.atan2(float(d[1]), float(d[0]))), "speed": s, "hold": h, "turn": tm,
                     "aim": c["aim"], "apex": float(apex[k]), "from": c["from"], "topiece": c["to"],
                     "margin": float(margin[k])}
    noroom = len({ci for ci, _ in first}) - len(jumps)
    good = reverify(level, list(jumps.values()))
    unround = len(jumps) - len(good)
    jumps = {i: j for i, j in enumerate(good)}
    # at most 2 per (from piece, to piece): lowest Force level, then the widest margin
    by_pair = {}
    for ci, j in jumps.items():
        by_pair.setdefault((j["from"], j["topiece"]), []).append(j)
    kept = []
    for pair in sorted(by_pair):
        kept += sorted(by_pair[pair], key=lambda j: (j["L"], -j["margin"]))[:2]

    f = lambda v: f"{v:.1f}"
    lines = [f"# coopjumps 1 {a.map} model {os.path.basename(mfile)} force<={a.max_force}"]
    for j in kept:
        lines.append(" ".join(["J", str(j["L"])] + [f(v) for v in j["run"]] + [f(v) for v in j["to"]] +
                              [f(v) for v in j["land"]] + [f"{j['yaw']:.2f}", f"{j['speed']:.2f}", str(int(j["hold"])),
                              str(int(j["turn"]))] + [f(v) for v in j["aim"]] + [f(j["apex"]), str(j["from"]),
                              str(j["topiece"])]))
    tmp = out + ".tmp"
    with open(tmp, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    os.replace(tmp, out)
    pout = (out[:-6] if out.endswith(".jumps") else out) + ".pieces"
    with open(pout + ".tmp", "w", encoding="utf-8") as fh:
        fh.write(f"# coopjumps-pieces 1 {a.map}\n")
        for i, q, area in piece_points(P):
            fh.write(f"P {i} {q[0]:.1f} {q[1]:.1f} {q[2]:.1f} {area:.0f}\n")
    os.replace(pout + ".tmp", pout)

    pl = {L: sum(1 for (_, l) in props if l == L) for L in range(a.max_force + 1)}
    kl = {L: sum(1 for j in kept if j["L"] == L) for L in range(a.max_force + 1)}
    print(f"candidates {len(C)}; proposals per Force level {pl}; verified per Force level {verified}; "
          f"candidates with a verified jump {len(jumps) + noroom + unround} (no run-up room {noroom}, fail when "
          f"replayed from the file's rounded fields {unround}); kept after dedupe "
          f"{len(kept)} {kl}; {time.time() - t0:.1f}s", flush=True)
    print(f"wrote {out}\nwrote {pout}", flush=True)


if __name__ == "__main__":
    main()
