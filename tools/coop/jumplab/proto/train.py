"""Train the jump model on teacher labels (MPS), and write what the viewer shows: progress.json (curves),
showcase-<seed>.json (levels, teacher jumps), tries-<seed>.json (every try of the teacher), epoch-NNN.json (what the
model proposes at that epoch, checked by the simulator, with arcs).

python3.11 train.py --run ~/jedi-coop/jumplab/proto-run [--epochs 40]"""
import argparse, json, math, os, random, sys, time
import numpy as np
import torch
import torch.nn as nn
sys.path.insert(0, os.path.dirname(__file__))
import sim

SHOWCASE = [9001, 9002, 9003, 9004, 9005, 9006]
YAWS = [0.0, -50.0, -25.0, 25.0, 50.0]        # sim.STEERS' takeoff turns (class heads)
TURNS = [150.0, 350.0]
NOUT = 3 + len(YAWS) + len(TURNS)            # logit, hold, speed, yaw classes, turn classes


class Net(nn.Module):
    def __init__(self, nin=sim.NFEAT, h=128):
        super().__init__()
        self.f = nn.Sequential(nn.Linear(nin, h), nn.ReLU(), nn.Linear(h, h), nn.ReLU(), nn.Linear(h, h), nn.ReLU(), nn.Linear(h, NOUT))

    def forward(self, x):
        return self.f(x)


def wjson(path, obj):
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(obj, f, separators=(",", ":"))
    replace_retry(tmp, path)


def replace_retry(tmp, path):
    """os.replace, again a moment later while another program has the file open (Windows refuses then)"""
    for i in range(50):
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            time.sleep(0.1)
    os.replace(tmp, path)


def best_device():
    """an NVIDIA GPU (CUDA), else the Mac's GPU (MPS), else the CPU"""
    if torch.cuda.is_available():
        return torch.device("cuda")
    return torch.device("mps" if torch.backends.mps.is_available() else "cpu")


def showcase(run):
    """the showcase levels: teacher labels, teacher arcs, all tries (written once)"""
    out = {}
    dev = best_device()
    for seed in SHOWCASE:
        lev = sim.gen_level(seed)
        if os.path.exists(os.path.join(run, f"showcase-{seed}.json")) and os.path.exists(os.path.join(run, f"tries-{seed}.json")):
            P, C = sim.candidates(lev, random.Random(seed))         # written already (same seed: same candidates)
            try:
                with open(os.path.join(run, f"showcase-{seed}.json")) as f:
                    same = len(json.load(f)["cands"]) == len(C)
            except Exception:
                same = False
            if same:                                                # (a sim.py with other candidates: made again)
                out[seed] = (lev, P, C)
                continue
        P, C, (labels, extra) = sim.teach_level(lev, random.Random(seed), keep_tries=True, device=dev)
        best = {}
        for ci, L, b in labels:
            if b:
                best.setdefault(ci, {})[L] = b
        # teacher arcs at each candidate's lowest working Force level
        plans, idx = [], []
        for ci in range(len(C)):
            if ci in best:
                L = min(best[ci])
                b = best[ci][L]
                plans.append((ci, L, b["speed"], b["holdMs"], b["yaw"], b["turnMs"]))
                idx.append(ci)
        res = sim.plan_check(lev, C, P, plans, device=dev)
        cands = []
        for ci, c in enumerate(C):
            e = {k: c[k] for k in ("from", "to", "takeoff", "aim", "dir", "runup", "landDepth", "dist", "dz")}
            e["teacher"] = {str(L): {"speed": b["speed"], "holdMs": b["holdMs"], "margin": round(b["margin"], 1), "yaw": b["yaw"], "turnMs": b["turnMs"]} for L, b in best.get(ci, {}).items()}
            e["teacherMinL"] = min(best[ci]) if ci in best else None
            cands.append(e)
        for (ci, L, s, h, yw, tm), r in zip(plans, res):
            cands[ci]["teacherArc"] = r["arc"]
            cands[ci]["teacherReplayOk"] = r["ok"]
        wjson(os.path.join(run, f"showcase-{seed}.json"), {"seed": seed, "boxes": lev["boxes"], "pieces": P, "cands": cands})
        # every try for each candidate at its lowest working level (or Force 2 when none works)
        path = extra["result"]["path"].cpu().numpy()
        tries = {}
        for (ci, L), lst in extra["tries"].items():
            want = min(best[ci]) if ci in best else 2
            if L != want:
                continue
            tries[str(ci)] = [{"ok": ok, "speed": extra["rows"][k][2], "clear": extra["rows"][k][3], "yaw": extra["rows"][k][4], "turnMs": extra["rows"][k][5],
                               "arc": sim.trim_arc(path[:, k, :], every=3)} for k, ok in lst]
        wjson(os.path.join(run, f"tries-{seed}.json"), tries)
        out[seed] = (lev, P, C)
    return out


def propose(net, mu, sd, C, dev):
    """per candidate: the lowest Force level the model says works, and its plan"""
    X = np.array([sim.features(c, L) for c in C for L in range(4)], np.float32)
    with torch.no_grad():
        o = net(torch.tensor((X - mu) / sd, device=dev)).cpu().numpy()
    p = 1 / (1 + np.exp(-np.clip(o[:, 0], -60, 60)))
    out = []
    for ci in range(len(C)):
        pick = None
        for L in range(4):
            k = ci * 4 + L
            if p[k] > 0.5:
                ya = np.argsort(-o[k, 3:3 + len(YAWS)])[:2]
                tu = int(np.argmax(o[k, 3 + len(YAWS):]))
                pick = (L, float(p[k]), max(0.0, float(o[k, 1]) * 1000), min(250.0, max(0.0, float(o[k, 2]) * 250)),
                        [YAWS[j] for j in ya], TURNS[tu])
                break
        best_p = float(p[ci * 4: ci * 4 + 4].max())
        out.append((pick, best_p))
    return out


def check(lev, P, C, proposals):
    """the simulator check of each proposal, with neighbours (hold +-1 frame, speed +-10%); first that works wins"""
    plans, owner = [], []
    for ci, (pick, _) in enumerate(proposals):
        if not pick:
            continue
        L, p, h, s, yaws, tm = pick
        q = sim.DECIDE_MS                       # the bot holds jump in whole server frames (50 ms)
        hf = max(q, round(h / q) * q)
        y0 = yaws[0]
        tries = [(hf, s, y0), (max(q, hf - q), s, y0), (hf + q, s, y0), (hf, s * 0.9, y0), (hf, min(250.0, s * 1.1), y0), (hf, s, yaws[1])]
        for hh, ss, yy in tries:
            plans.append((ci, L, ss, max(0.0, hh), yy, tm if yy != 0 else 0.0))
            owner.append(ci)
    res = sim.plan_check(lev, C, P, plans) if plans else []
    first = {}
    for k, ci in enumerate(owner):
        if ci not in first:
            first[ci] = (k, res[k])                       # the model's own plan, kept if nothing passes
        if res[k]["ok"] and not first[ci][1]["ok"]:
            first[ci] = (k, res[k])
        elif res[k]["ok"] and first[ci][1]["ok"] and first[ci][0] == k:
            pass
    return {ci: (plans[k], r) for ci, (k, r) in first.items()}


CPU = torch.device("cpu")      # the brush simulator: CPU (MPS is very slow for it)


def game_show_load(run, data, mapname, n):
    """the game-level showcase (written once): the farm's candidate list for the map (its saved level when --data has
    it, else built with the farm's seed), a fixed sample of n, the teacher's lowest working Force level + plan + arc"""
    import pickle, zlib
    import gamesim
    t0 = time.time()
    import glob
    dirs = [data] + sorted({os.path.dirname(os.path.realpath(f)) for f in glob.glob(os.path.join(data, "*.npz"))})
    blob = next((b for b in (os.path.join(d, f"gamelevel-{mapname}.pkl.z") for d in dirs) if os.path.exists(b)), None)
    if blob:                                    # the farm's saved level (also behind symlinked training files)
        with open(blob, "rb") as f:
            g = pickle.loads(zlib.decompress(f.read()))
        level, C = g["level"], g["C"]
        level["atlas"] = gamesim.atlas(g["P"])
    else:
        level = gamesim.load_game_level(mapname)
        _, C = gamesim.game_candidates(level, random.Random(zlib.crc32(mapname.encode())))
    idx = sorted(random.Random(7).sample(range(len(C)), min(n, len(C))))
    S = [C[i] for i in idx]
    path = os.path.join(run, f"game-show-{mapname}.json")
    doc = None
    try:                                        # written by an earlier start: the same sample, teacher kept
        with open(path) as f:
            old = json.load(f)
        if old.get("idx") == idx and old.get("ncands") == len(C):
            doc = old
    except Exception:
        pass
    if doc is None:
        best = {}
        for ci, L, b in gamesim.teach_game(level, list(range(len(S))), CPU, C=S):
            if b and ci not in best:            # labels come L0..L3: the first that works is the lowest
                best[ci] = (L, b)
        plans = [(ci, L, b["speed"], b["holdMs"], b["yaw"], b["turnMs"]) for ci, (L, b) in sorted(best.items())]
        res = game_check_plans(level, S, plans)
        cands = []
        for ci, c in enumerate(S):
            cands.append({"i": idx[ci], "from": c["from"], "to": c["to"], "takeoff": [round(v, 1) for v in c["takeoff"]],
                          "aim": [round(v, 1) for v in c["aim"]], "dist": round(c["dist"], 1), "dz": round(c["dz"], 1),
                          "teacher": None})
        for (ci, L, s, h, yw, tm), r in zip(plans, res):
            cands[ci]["teacher"] = {"L": L, "holdMs": round(h), "speed": round(s), "yaw": yw, "turnMs": tm,
                                    "replayOk": r["ok"], "arc": r["arc"]}
        doc = {"map": mapname, "ncands": len(C), "idx": idx, "cands": cands}
        wjson(path, doc)
    found = sum(1 for c in doc["cands"] if c["teacher"])
    print(f"game showcase {mapname}: {len(S)} of {len(C)} candidates, teacher can do {found} ({time.time() - t0:.1f}s)", flush=True)
    return {"map": mapname, "level": level, "C": S, "teach": [c["teacher"] is not None for c in doc["cands"]]}


def game_check_plans(level, C, plans):
    """gamesim.simulate_game on (ci, L, speed, holdMs, yaw, turnMs) plans, hold mode, landing checked like
    gamesim.game_label -> [{"ok", "margin", "arc"}]"""
    import gamesim
    if not plans:
        return []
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
    r = gamesim.simulate_game(level, start, vel, wish, lv, hold_ms=hold, record=True, device=CPU, aim=aim,
                              turn_ms=turn, kill_z=kz)
    landed, pos, hurt = r["landed"].numpy(), r["pos"].numpy(), r["hurt"].numpy()
    path = r["path"].numpy()
    sd, zs = gamesim.lookup(level["atlas"], to, pos[:, 0], pos[:, 1])
    ok = landed.astype(bool) & ~hurt.astype(bool) & (np.abs(pos[:, 2] - zs) <= gamesim.ZTOL) & (sd >= sim.MARGIN - 16)
    return [{"ok": bool(ok[k]), "margin": float(sd[k] + 16) if ok[k] else 0.0, "arc": sim.trim_arc(path[:, k, :])}
            for k in range(n)]


def game_show_epoch(gs, net, mu, sd, dev):
    """the network's proposals on the game showcase, checked by the brush simulator (hold +-1 server frame)"""
    C = gs["C"]
    pr = propose(net, mu, sd, C, dev)
    plans, owner = [], []
    q = sim.DECIDE_MS
    for ci, (pick, _) in enumerate(pr):
        if not pick:
            continue
        L, p, h, s, yaws, tm = pick
        hf = max(q, round(h / q) * q)
        for hh in (hf, hf - q, hf + q) if L > 0 else (hf,):
            if hh >= q:
                plans.append((ci, L, s, float(hh), yaws[0], tm if yaws[0] != 0 else 0.0))
                owner.append(ci)
    nt = torch.get_num_threads()
    torch.set_num_threads(min(nt, 4))          # (fastest on a busy Mac: 2.9 s vs 4.2 s with 10 threads)
    try:
        res = game_check_plans(gs["level"], C, plans)
    finally:
        torch.set_num_threads(nt)
    first = {}
    for k, ci in enumerate(owner):
        if ci not in first or (res[k]["ok"] and not res[first[ci]]["ok"]):
            first[ci] = k
    items, kept, refused, missed = [], 0, 0, 0
    for ci, (pick, bp) in enumerate(pr):
        e = {"p": round(bp, 3)}
        if pick:
            k = first[ci]
            plan, r = plans[k], res[k]
            e.update({"L": pick[0], "holdMs": round(plan[3]), "speed": round(plan[2]), "yaw": plan[4], "turnMs": plan[5],
                      "ok": r["ok"], "arc": r["arc"], "predHoldMs": round(pick[2])})
            kept += r["ok"]
            refused += not r["ok"]
        if gs["teach"][ci] and not e.get("ok"):
            missed += 1
        items.append(e)
    return items, {"gameKept": kept, "gameRefused": refused, "gameMissed": missed, "gameFound": sum(gs["teach"])}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", default=os.path.expanduser("~/jedi-coop/jumplab/proto-run"))
    ap.add_argument("--epochs", type=int, default=40)
    ap.add_argument("--batch", type=int, default=4096)
    ap.add_argument("--data", default=None, help="where train*.npz and val.npz are (default: --run)")
    ap.add_argument("--grow", action="store_true", help="before each epoch, take in the train*.npz files that appeared since")
    ap.add_argument("--no-showcase", action="store_true", help="skip the box-level showcase (game-level runs)")
    ap.add_argument("--game-show", default=None, metavar="MAP", help="also show the model's jumps on this game map each epoch")
    ap.add_argument("--game-show-n", type=int, default=300, help="how many of the map's candidates the game showcase checks")
    a = ap.parse_args()
    if a.no_showcase:
        SHOWCASE.clear()
    dev = best_device()
    import glob
    loaded = set()

    def new_shards():
        """the train*.npz files not taken in yet (one still being written fails to open: next time)"""
        xs, ys = [], []
        for f in sorted(glob.glob(os.path.join(a.data or a.run, "train*.npz"))):
            if f in loaded:
                continue
            try:
                with np.load(f) as q:
                    x, y = q["X"], q["Y"]
            except Exception:
                continue
            loaded.add(f)
            xs.append(x)
            ys.append(y)
        return xs, ys
    xs, ys = new_shards()
    shards = sorted(loaded)
    Xtr, Ytr = np.concatenate(xs), np.concatenate(ys)
    vfiles = sorted(glob.glob(os.path.join(a.data or a.run, "val*.npz")))   # val.npz, or val-game-<map>-NNN.npz
    vas = [np.load(f) for f in vfiles]
    Xva, Yva = np.concatenate([v["X"] for v in vas]), np.concatenate([v["Y"] for v in vas])
    print(f"{len(shards)} training shards", flush=True)
    mu, sd = Xtr.mean(0), Xtr.std(0) + 1e-3
    mu[-4:], sd[-4:] = 0, 1
    t = lambda x: torch.tensor(x, device=dev)
    # on an NVIDIA card the training rows stay in the computer's memory and go to the card a batch at a time
    # (the farm's level workers share the card's memory); on the Mac (shared memory) they sit on the GPU
    store = torch.device("cpu") if dev.type == "cuda" else dev
    ts = lambda x: torch.tensor(x, device=store)
    Xt, Yt = ts((Xtr - mu) / sd), ts(Ytr)
    Xv, Yv = t((Xva - mu) / sd), t(Yva)
    print(f"device {dev}, train {len(Xtr)}, val {len(Xva)}, feasible {Ytr[:, 0].mean():.1%}", flush=True)
    prog = {"status": "preparing showcase", "device": str(dev), "train": int(len(Xtr)), "val": int(len(Xva)),
            "epochs": a.epochs, "frameMs": sim.FRAME_MS, "showcase": SHOWCASE, "history": [], "started": time.time()}
    wjson(os.path.join(a.run, "progress.json"), prog)
    shows = showcase(a.run)
    gshow = None
    if a.game_show:
        prog["status"] = f"preparing the {a.game_show} showcase"
        prog["gameShow"] = a.game_show
        wjson(os.path.join(a.run, "progress.json"), prog)
        gshow = game_show_load(a.run, a.data or a.run, a.game_show, a.game_show_n)
    prog["status"] = "training"
    wjson(os.path.join(a.run, "progress.json"), prog)
    torch.manual_seed(1)
    net = Net().to(dev)
    opt = torch.optim.AdamW(net.parameters(), lr=3e-3, weight_decay=1e-4)
    steps = a.epochs * math.ceil(len(Xt) / a.batch)
    if a.grow:      # the data grows, so the schedule follows the epochs: a short warm-up, then cosine down
        where = {"p": 0.0}
        sched = torch.optim.lr_scheduler.LambdaLR(opt, lambda _: min(1.0, where["p"] / 0.03 + 0.01) *
                                                  (0.03 + 0.97 * 0.5 * (1 + math.cos(math.pi * min(1.0, where["p"])))))
    else:
        sched = torch.optim.lr_scheduler.OneCycleLR(opt, max_lr=3e-3, total_steps=steps, pct_start=0.1)
    bce = nn.BCEWithLogitsLoss()
    ce = nn.CrossEntropyLoss()
    yaw_t = torch.tensor(YAWS, device=dev)
    yaw_cls = lambda v: (v.unsqueeze(1) - yaw_t.unsqueeze(0)).abs().argmin(1)
    done_steps = 0
    prog["steps"] = steps
    for ep in range(a.epochs):
        t0 = time.time()
        if a.grow and ep:
            xs, ys = new_shards()
            if xs:
                Xn, Yn = np.concatenate(xs), np.concatenate(ys)
                Xt = torch.cat([Xt, ts((Xn - mu) / sd)])
                Yt = torch.cat([Yt, ts(Yn)])
                prog["train"] = int(len(Xt))
                print(f"epoch {ep}: {len(xs)} new files, {len(Xn)} more rows, {len(Xt)} in all", flush=True)
            steps = done_steps + (a.epochs - ep) * math.ceil(len(Xt) / a.batch)
            prog["steps"] = steps
        net.train()
        perm = torch.randperm(len(Xt), device=store)
        tot = 0.0
        for i in range(0, len(Xt), a.batch):
            idx = perm[i:i + a.batch]
            if a.grow:
                where["p"] = (ep + i / len(Xt)) / a.epochs
            x, y = Xt[idx].to(dev, non_blocking=True), Yt[idx].to(dev, non_blocking=True)
            o = net(x)
            feas = y[:, 0]
            loss = bce(o[:, 0], feas)
            m = feas > 0.5
            if m.any():
                loss = loss + 2.0 * (o[m, 1] - y[m, 1] / 1000).abs().mean() + (o[m, 2] - y[m, 2] / 250).abs().mean()
                loss = loss + 0.5 * ce(o[m, 3:3 + len(YAWS)], yaw_cls(y[m, 4]))
                mt = m & (y[:, 4] != 0)
                if mt.any():
                    loss = loss + 0.3 * ce(o[mt, 3 + len(YAWS):], (y[mt, 5] > 200).long())
            opt.zero_grad()
            loss.backward()
            opt.step()
            sched.step()
            tot += loss.item() * len(idx)
            done_steps += 1
            if done_steps % 40 == 0:
                prog["step"] = done_steps
                prog["percent"] = round(100.0 * (where["p"] if a.grow else done_steps / steps), 1)
                prog["epochNow"] = ep
                wjson(os.path.join(a.run, "progress.json"), prog)
        net.eval()
        with torch.no_grad():
            o = net(Xv)
            pv = torch.sigmoid(o[:, 0]) > 0.5
            fv = Yv[:, 0] > 0.5
            acc = (pv == fv).float().mean().item()
            rec = (pv & fv).float().sum().item() / max(1, fv.sum().item())
            prec = (pv & fv).float().sum().item() / max(1, pv.sum().item())
            herr = (o[fv, 1] * 1000 - Yv[fv, 1]).abs()
            serr = (o[fv, 2] * 250 - Yv[fv, 2]).abs()
            yacc = (o[fv, 3:3 + len(YAWS)].argmax(1) == yaw_cls(Yv[fv, 4])).float().mean().item() if fv.any() else 0
            steer_share = (Yv[fv, 4] != 0).float().mean().item() if fv.any() else 0
            vloss = (bce(o[:, 0], Yv[:, 0]) + 2.0 * (o[fv, 1] - Yv[fv, 1] / 1000).abs().mean() + (o[fv, 2] - Yv[fv, 2] / 250).abs().mean()).item()
        # the showcase: model proposals, checked
        ep_out, found, kept, missed, refused = {}, 0, 0, 0, 0
        for seed, (lev, P, C) in shows.items():
            pr = propose(net, mu, sd, C, dev)
            chk = check(lev, P, C, pr)
            items = []
            for ci, (pick, bp) in enumerate(pr):
                teach = any(True for _ in [0]) and None
                e = {"p": round(bp, 3)}
                if pick:
                    plan, r = chk[ci]
                    e.update({"L": pick[0], "holdMs": round(plan[3]), "speed": round(plan[2]), "yaw": plan[4], "turnMs": plan[5], "ok": r["ok"], "arc": r["arc"],
                              "margin": round(r["margin"], 1), "predHoldMs": round(pick[2]), "predSpeed": round(pick[3])})
                    kept += r["ok"]
                    refused += not r["ok"]
                items.append(e)
            ep_out[str(seed)] = items
        # recall on the showcase against the teacher (candidates the teacher can do at any level)
        for seed, (lev, P, C) in shows.items():
            sc = json.load(open(os.path.join(a.run, f"showcase-{seed}.json")))
            for ci, c in enumerate(sc["cands"]):
                if c["teacherMinL"] is not None:
                    found += 1
                    e = ep_out[str(seed)][ci]
                    if not e.get("ok"):
                        missed += 1
        wjson(os.path.join(a.run, f"epoch-{ep:03d}.json"), ep_out)
        h = {"epoch": ep, "trainRows": int(len(Xt)), "loss": tot / len(Xt), "valLoss": vloss, "acc": acc, "recall": rec, "precision": prec,
             "holdErrMedMs": herr.median().item() if len(herr) else 0, "holdWithinFrame": (herr <= sim.DECIDE_MS / 2).float().mean().item() if len(herr) else 0,
             "speedErrMed": serr.median().item() if len(serr) else 0, "yawAcc": yacc, "steerShare": steer_share,
             "showKept": kept, "showRefused": refused, "showTeacher": found, "showRecall": (found - missed) / max(1, found),
             "sec": time.time() - t0}
        if gshow:
            tg = time.time()
            items, cnt = game_show_epoch(gshow, net, mu, sd, dev)
            wjson(os.path.join(a.run, f"game-epoch-{ep:03d}.json"), {"map": gshow["map"], "epoch": ep, "cands": items})
            h.update(cnt)
            h["gameSec"] = round(time.time() - tg, 2)
            print(f"  game {gshow['map']}: kept {cnt['gameKept']} refused {cnt['gameRefused']} missed {cnt['gameMissed']} "
                  f"of {cnt['gameFound']} ({h['gameSec']:.1f}s)", flush=True)
        prog["history"].append(h)
        prog["lastEpoch"] = ep
        prog["step"] = done_steps
        prog["percent"] = round(100.0 * done_steps / steps, 1)
        # checkpoints: every epoch kept (ckpt-NNN.pt), model.pt = the newest, best.pt = the lowest validation loss so far
        ck = {"state": net.state_dict(), "mu": mu, "sd": sd, "epoch": ep, "valLoss": vloss, "acc": acc,
              "trainRows": int(len(Xt)), "time": time.time()}
        for name in [f"ckpt-{ep:03d}.pt", "model.pt"] + (["best.pt"] if vloss <= min(e["valLoss"] for e in prog["history"]) else []):
            torch.save(ck, os.path.join(a.run, name + ".tmp"))
            replace_retry(os.path.join(a.run, name + ".tmp"), os.path.join(a.run, name))
        wjson(os.path.join(a.run, "progress.json"), prog)
        print(f"{prog['percent']:5.1f}% ep {ep:2d} loss {h['loss']:.4f} val {vloss:.4f} acc {acc:.3f} rec {rec:.3f} prec {prec:.3f} hold±{h['holdErrMedMs']:.0f}ms yaw {yacc:.2f} (steered {steer_share:.0%}) "
              f"within1f {h['holdWithinFrame']:.2f} show {kept}/{found} refused {refused} ({h['sec']:.1f}s)", flush=True)
    prog["status"] = "done"
    prog["percent"] = 100.0
    prog["finished"] = time.time()
    wjson(os.path.join(a.run, "progress.json"), prog)


if __name__ == "__main__":
    main()
