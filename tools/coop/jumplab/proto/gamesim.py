"""The jump simulator and teacher on a real Jedi Outcast level (its BSP brushes), for training data from game maps.

  python3.11 gamesim.py kejim_post            # pieces, candidates, teacher timings, a sample, the 3D-view json
  python3.11 gamesim.py --equiv 1 2 3         # box levels as brushes: labels vs sim.teach_levels

Collision: the world's convex brushes, each an AABB (the BSP's axial bevel sides) plus its other planes; brushes are
grouped by that plane count (TIERS: <= 4, <= 12, more), each group padded to its own count with its own cell lists. Feet-space: every plane is pushed out by the player box's
support (16|nx| + 16|ny| + 64 max(0, -nz)), so the player is a point. Movement is the box sim's axis-by-axis scheme:
each axis' move stops at the first brush it enters (swept, exact for slanted planes), x/y backed off 0.02, a fall
snapped onto the surface. A downward contact counts as landing when its normal z >= 0.7 (MIN_WALK_NORMAL).
Each row only looks at the brushes of its 64-unit grid cell (lists built over the expanded brushes + a move margin).

Pieces (the navmesh-like regions to jump between) come from rasterizing the standable faces at 8 units: one sample
per cell and height layer, kept where the player box fits, joined with 4-neighbours on the same plane (+-2 units),
each connected component one piece when a 32x32 usable square fits on it.
"""
import argparse
import json
import math
import os
import random
import sys
import time

import numpy as np
import torch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sim  # noqa: E402

HALF, HEIGHT = sim.HALF, sim.HEIGHT
EPS = 0.01
STEPSIZE = sim.STEPSIZE
MIN_WALK_NORMAL = 0.7
GCELL = 64.0            # collision grid cell
GMARGIN = 24.0          # a row moves < this per frame (incl. a step up): its cell's list covers it
FCELL = 32.0            # free-space grid: chessboard distance (cells) to the nearest expanded brush AABB
RES = 8.0               # piece raster
ZTOL = 1.0              # landing: feet this close to the piece's surface (sim.on_piece uses 1.0)
PADC = 4                # piece raster border (cells) so lookups just outside a piece still find it
KILL_BELOW = 500.0      # a row this far under both its takeoff and its aim is falling to nowhere
OUT_DIR = os.path.expanduser("~/jedi-coop/jumplab/gamelevels")


# ================================================================ brushes and the collision grid

TIERS = (4, 12, 64)     # brushes grouped by their count of non-axial planes; each group has its own cell lists


def _axial(pl):
    return max(abs(pl[0]), abs(pl[1]), abs(pl[2])) > 0.999


def _pack(lo, hi, planes):
    pm = max(1, max(len(p) for p in planes))
    n = len(lo)
    pn = np.zeros((n, pm, 3)); pd = np.full((n, pm), 1e9)
    for i, ps in enumerate(planes):
        for k, p in enumerate(ps):
            pn[i, k] = p[:3]; pd[i, k] = p[3]
    return {"lo": np.asarray(lo, np.float64), "hi": np.asarray(hi, np.float64), "pn": pn, "pd": pd,
            "np": np.array([len(p) for p in planes], np.int64)}


def brushes_from_planes(solids):
    """gamelevel solids (with planes) -> lo[N,3], hi[N,3] (the AABB: the BSP's axial bevel sides), the other planes
    pn[N,P,3], pd[N,P] (inside: n.p < d; pads n=0, d=1e9), np[N] their count"""
    return _pack([s["lo"] for s in solids], [s["hi"] for s in solids],
                 [[p for p in s["planes"] if not _axial(p)] for s in solids])


def brushes_from_boxes(boxes):
    b = np.asarray(boxes, np.float64)
    return _pack(b[:, :3], b[:, 3:], [[] for _ in b])


def expand(br, ids, npl):
    """feet-space: these brushes grown by the player box (planes padded to npl); one dummy brush (never hit) appended"""
    elo = br["lo"][ids] - [HALF, HALF, HEIGHT]
    ehi = br["hi"][ids] + [HALF, HALF, 0.0]
    pn = np.zeros((len(ids), npl, 3)); pd = np.full((len(ids), npl), 1e9)
    k = min(npl, br["pn"].shape[1])
    pn[:, :k] = br["pn"][ids, :k]; pd[:, :k] = br["pd"][ids, :k]
    pde = pd + HALF * np.abs(pn[..., 0]) + HALF * np.abs(pn[..., 1]) + HEIGHT * np.clip(-pn[..., 2], 0, None)
    elo = np.vstack([elo, [[1e8, 1e8, 1e8]]]); ehi = np.vstack([ehi, [[1e8 + 1, 1e8 + 1, 1e8 + 1]]])
    pn = np.concatenate([pn, np.zeros((1, npl, 3))]); pde = np.concatenate([pde, np.full((1, npl), 1e9)])
    return {"elo": elo, "ehi": ehi, "pn": pn, "pde": pde, "ids": np.asarray(ids)}


def build_grid(ex, org, dims, cell=GCELL, margin=GMARGIN):
    """cell -> list of the expanded brushes within `margin` of it (deduplicated lists, CSR; list 0 is empty)"""
    elo, ehi = ex["elo"][:-1], ex["ehi"][:-1]
    a = np.floor((elo - margin - org) / cell).astype(np.int64).clip(0, dims - 1)
    b = np.floor((ehi + margin - org) / cell).astype(np.int64).clip(0, dims - 1)
    cells, ids = [np.zeros(0, np.int64)], [np.zeros(0, np.int64)]
    for i in range(len(elo)):
        gx, gy, gz = np.meshgrid(np.arange(a[i, 0], b[i, 0] + 1), np.arange(a[i, 1], b[i, 1] + 1),
                                 np.arange(a[i, 2], b[i, 2] + 1), indexing="ij")
        c = ((gx * dims[1] + gy) * dims[2] + gz).ravel()
        cells.append(c); ids.append(np.full(len(c), i, np.int64))
    cells = np.concatenate(cells); ids = np.concatenate(ids)
    o = np.lexsort((ids, cells))
    cells, ids = cells[o], ids[o]
    uc, start, cnt = np.unique(cells, return_index=True, return_counts=True)
    lists = {}
    cellmap = np.zeros(int(dims.prod()), np.int32)
    loff, llen, flat = [0], [0], [np.zeros(1, np.int64)]
    pos = 1
    for c, s0, n in zip(uc, start, cnt):
        key = ids[s0:s0 + n].tobytes()
        lid = lists.get(key)
        if lid is None:
            lid = len(loff)
            lists[key] = lid
            loff.append(pos); llen.append(n); flat.append(ids[s0:s0 + n]); pos += n
        cellmap[c] = lid
    return {"cellmap": cellmap, "loff": np.array(loff, np.int64), "llen": np.array(llen, np.int64),
            "flat": np.concatenate(flat), "maxlen": int(max(llen)), "nlists": len(loff)}


def make_coll(br):
    allo = br["lo"] - [HALF, HALF, HEIGHT]
    org = allo.min(0) - GCELL
    dims = (np.ceil((br["hi"].max(0) + [HALF, HALF, 0] - org) / GCELL) + 2).astype(np.int64)
    tiers, prev = [], -1
    for npl in TIERS:
        ids = np.nonzero((br["np"] > prev) & (br["np"] <= npl))[0]
        prev = npl
        if len(ids) == 0 and tiers:
            continue
        ex = expand(br, ids, max(1, min(npl, int(br["np"][ids].max()) if len(ids) else 1)))
        ex["grid"] = build_grid(ex, org, dims)
        tiers.append(ex)
    assert prev >= br["np"].max(), "a brush has more planes than the last tier"
    # free space: per 32-unit cell, the chessboard distance in cells to one that touches an expanded brush
    from scipy import ndimage
    fd = (np.ceil(dims * GCELL / FCELL)).astype(np.int64)
    occ = np.zeros(fd, bool)
    a = np.floor((allo - EPS - org) / FCELL).astype(np.int64).clip(0, fd - 1)
    b = np.floor((br["hi"] + [HALF, HALF, 0] + EPS - org) / FCELL).astype(np.int64).clip(0, fd - 1)
    for i in range(len(a)):
        occ[a[i, 0]:b[i, 0] + 1, a[i, 1]:b[i, 1] + 1, a[i, 2]:b[i, 2] + 1] = True
    free = ndimage.distance_transform_cdt(~occ, metric="chessboard").astype(np.int16) if occ.any() else \
        np.full(fd, 1000, np.int16)
    return {"br": br, "org": org, "dims": dims, "tiers": tiers, "free": free}


class TColl:
    """a level's collision arrays on one device"""

    def __init__(self, coll, device):
        f = lambda a, dt=torch.float32: torch.as_tensor(np.asarray(a), dtype=dt, device=device)
        self.dev = device
        self.org, self.cell = f(coll["org"]), GCELL
        self.dims = [int(x) for x in coll["dims"]]
        self.free = f(coll["free"], torch.int32).reshape(-1)
        self.fdims = [int(x) for x in coll["free"].shape]
        self.pmax = max(ex["pn"].shape[1] for ex in coll["tiers"])
        self.tiers = []
        for ex in coll["tiers"]:
            g = ex["grid"]
            self.tiers.append({"elo": f(ex["elo"]), "ehi": f(ex["ehi"]), "pn": f(ex["pn"]), "pde": f(ex["pde"]),
                               "dummy": len(ex["elo"]) - 1, "cellmap": f(g["cellmap"], torch.long),
                               "loff": f(g["loff"], torch.long), "llen": f(g["llen"], torch.long),
                               "flat": f(g["flat"], torch.long)})

    def safe_frames(self, p, v, dt):
        """frames each row can move without meeting a brush (0: check collision now): the free distance F around
        its cell against k frames of travel at <= V (its fastest axis, >= the Force push 310, + steering) plus gravity"""
        c = torch.floor((p - self.org) / FCELL).long()
        inb = (c >= 0).all(1) & (c[:, 0] < self.fdims[0]) & (c[:, 1] < self.fdims[1]) & (c[:, 2] < self.fdims[2])
        c = torch.where(inb.unsqueeze(1), c, torch.zeros_like(c))
        D = self.free[(c[:, 0] * self.fdims[1] + c[:, 1]) * self.fdims[2] + c[:, 2]]
        F = (D - 1).clamp(min=0).float() * FCELL
        V = v.abs().amax(1).clamp(min=310.0) + 40.0
        g = sim.GRAV
        k = torch.floor((torch.sqrt(V * V + 2 * g * F) - V) / (g * dt)).int()
        return torch.where(inb, k, torch.zeros_like(k))

    def lists(self, p):
        """per row and tier: its cell's list id and length; and whether the row is inside the grid"""
        c = torch.floor((p - self.org) / self.cell).long()
        inb = (c >= 0).all(1) & (c[:, 0] < self.dims[0]) & (c[:, 1] < self.dims[1]) & (c[:, 2] < self.dims[2])
        c = torch.where(inb.unsqueeze(1), c, torch.zeros_like(c))
        cid = (c[:, 0] * self.dims[1] + c[:, 1]) * self.dims[2] + c[:, 2]
        out = []
        for t in self.tiers:
            lid = torch.where(inb, t["cellmap"][cid], torch.zeros_like(cid))
            out.append((lid, t["llen"][lid]))
        return out, inb

    def gather(self, k, lid, ln, m):
        t = self.tiers[k]
        ar = torch.arange(m, device=self.dev)
        idx = (t["loff"][lid].unsqueeze(1) + ar).clamp(max=len(t["flat"]) - 1)
        ids = torch.where(ar < ln.unsqueeze(1), t["flat"][idx], torch.full_like(idx, t["dummy"]))
        return t["elo"][ids], t["ehi"][ids], t["pn"][ids], t["pde"][ids]

    def pairs(self, L, ms, slo, shi):
        """broad phase: the (row, brush) pairs whose expanded AABB overlaps the row's box of this frame's movement
        [slo, shi]; per tier: (rows, LO, HI, PN, PD) with a leading pair axis and a brush axis of 1"""
        out = []
        for k, ((lid, ln), m) in enumerate(zip(L, ms)):
            if m == 0:
                continue
            t = self.tiers[k]
            ar = torch.arange(m, device=self.dev)
            valid = ar < ln.unsqueeze(1)
            idx = (t["loff"][lid].unsqueeze(1) + ar).clamp(max=len(t["flat"]) - 1)
            ids = torch.where(valid, t["flat"][idx], torch.full_like(idx, t["dummy"]))
            ov = valid & ((shi.unsqueeze(1) > t["elo"][ids] + EPS) & (slo.unsqueeze(1) < t["ehi"][ids] - EPS)).all(2)
            r, c = torch.nonzero(ov, as_tuple=True)
            if len(r) == 0:
                continue
            b = ids[r, c]
            pn, pd = t["pn"][b], t["pde"][b]
            k2 = self.pmax - pn.shape[1]
            if k2:
                pn = torch.cat([pn, torch.zeros(len(b), k2, 3, device=self.dev)], 1)
                pd = torch.cat([pd, torch.full((len(b), k2), 1e9, device=self.dev)], 1)
            out.append((r, t["elo"][b], t["ehi"][b], pn, pd))
        if len(out) > 1:          # one set (fewer kernels): planes padded to the longest tier's
            out = [tuple(torch.cat([o[i] for o in out], 0) for i in range(5))]
        return [(r, lo.unsqueeze(1), hi.unsqueeze(1), pn.unsqueeze(1), pd.unsqueeze(1)) for r, lo, hi, pn, pd in out]


def tcoll(level, device):
    cache = level.setdefault("_t", {})
    k = str(device)
    if k not in cache:
        cache[k] = TColl(level["coll"], device)
    return cache[k]


def _sweep_set(p, d, dd, ax, LO, HI, PN, PD):
    """per brush of one set: hit [B,m], entry fraction [B,m], contact normal z [B,m] (ax 2), started inside [B]"""
    pa = p[:, ax:ax + 1]
    pos = dd > 0
    sgn = torch.where(pos, 1.0, -1.0)
    lo_a, hi_a = LO[..., ax], HI[..., ax]
    near = torch.where(pos, lo_a, hi_a)
    far = torch.where(pos, hi_a, lo_a)
    t_in = (near + sgn * EPS - pa) / dd
    t_out = (far - sgn * EPS - pa) / dd
    t_in0 = (near - pa) / dd
    st = torch.ones_like(t_in, dtype=torch.bool)
    for o in range(3):
        if o != ax:
            st = st & (p[:, o:o + 1] > LO[..., o] + EPS) & (p[:, o:o + 1] < HI[..., o] - EPS)
    f0 = (PN * p[:, None, None, :]).sum(-1) - PD                                       # [B,m,P]
    dn = PN[..., ax] * dd.unsqueeze(2)
    enter, leave = dn < 0, dn > 0
    dns = torch.where(dn == 0, torch.ones_like(dn), dn)
    tk = (-EPS - f0) / dns
    tk0 = -f0 / dns
    ninf = torch.full_like(tk, -1e30)
    pin = torch.where(enter, tk, ninf).amax(-1)
    pin0, parg = torch.where(enter, tk0, ninf).max(-1)
    pout = torch.where(leave, tk, -ninf).amin(-1)
    sout = ((dn == 0) & (f0 >= -EPS)).any(-1)
    T_in = torch.maximum(t_in, pin)
    T_out = torch.minimum(t_out, pout)
    live = st & ~sout & (T_in < T_out)
    hitb = live & (T_in >= 0) & (T_in < 1)
    started = (live & (T_in < 0) & (T_out > 0)).any(1)
    T0 = torch.maximum(t_in0, pin0).clamp(min=0.0)
    nzb = None
    if ax == 2:
        pnz = torch.gather(PN[..., 2], 2, parg.unsqueeze(2))[..., 0]
        nzb = torch.where(pin0 > t_in0, pnz, torch.where(dd < 0, 1.0, -1.0))
    return hitb, T0, nzb, started


def sweep_pairs(p, d, ax, pairs):
    """move the feet points p [B,3] by d [B] along axis ax: stop at the first brush entered, checking only the
    broad-phase pairs (TColl.pairs). -> new coordinate on that axis, hit [B], contact normal z [B] (ax 2), started-inside"""
    B = len(p)
    dd = torch.where(d.abs() < 1e-7, torch.full_like(d, 1e-7), d).unsqueeze(1)
    tmin = torch.full((B,), 1e30, device=p.device)
    started = torch.zeros(B, device=p.device)
    res = []
    for r, LO, HI, PN, PD in pairs:
        hitb, T0, nzb, st = _sweep_set(p[r], d[r], dd[r], ax, LO, HI, PN, PD)
        val = torch.where(hitb[:, 0], T0[:, 0], torch.full_like(T0[:, 0], 1e30))
        tmin = tmin.scatter_reduce(0, r, val, "amin", include_self=True)
        started = started.scatter_reduce(0, r, st.float(), "amax", include_self=True)
        res.append((r, val, nzb))
    hit = tmin < 1e29
    tc = torch.where(hit, tmin.clamp(max=1.0), torch.ones_like(tmin))
    dflat = dd[:, 0]
    if ax < 2:
        back = torch.where(dflat > 0, 0.02, -0.02)
    else:
        back = torch.where(dflat > 0, 0.02, 0.0)
    newc = torch.where(hit, p[:, ax] + d * tc - back, p[:, ax] + d)
    nz = None
    if ax == 2:
        nz = torch.zeros(B + 1, device=p.device)
        for r, val, nzb in res:
            first = (val == tmin[r]) & (val < 1e29)
            nz = nz.scatter(0, torch.where(first, r, torch.full_like(r, B)), nzb[:, 0])
        nz = nz[:B]
    return newc, hit, nz, started > 0


def inside_any(level, pts, device=None, chunk=65536):
    """feet points [N,3] (numpy) inside some expanded brush (the player box overlaps a solid)"""
    device = device or torch.device("cpu")
    T = tcoll(level, device)
    out = np.zeros(len(pts), bool)
    for s in range(0, len(pts), chunk):
        p = torch.as_tensor(np.asarray(pts[s:s + chunk], np.float32), device=device)
        L, inb = T.lists(p)
        ins = torch.zeros(len(p), dtype=torch.bool, device=device)
        for k, (lid, ln) in enumerate(L):
            m = int(ln.max())
            if m == 0:
                continue
            LO, HI, PN, PD = T.gather(k, lid, ln, m)
            i2 = ((p[:, None, :] > LO + EPS) & (p[:, None, :] < HI - EPS)).all(2)
            f0 = (PN * p[:, None, None, :]).sum(-1) - PD
            ins = ins | (i2 & (f0 < -EPS).all(-1)).any(1)
        out[s:s + chunk] = ins.cpu().numpy()
    return out


# ================================================================ the simulator

def simulate_game(level, start, vel, wish, lvl, hold_ms=None, until_z=None, record=False, frame_ms=sim.FRAME_MS,
                  device=sim.DEV, aim=None, turn_ms=None, kill_z=None, compact=True, stats=None, jump=True,
                  max_frames=sim.MAX_FRAMES, fp0=sim.FP0):
    """sim.simulate on a brush level: same inputs (level instead of boxes), same controller (sim.ctl_step), same
    outputs (+ "landnz"). jump=False: no forced press on frame 0 (with hold 0: the rows just run with their wish, for
    ground tests)."""
    T = tcoll(level, device)
    B = len(start)
    st = sim.ctl_init(start, vel, wish, lvl, hold_ms, until_z, aim, turn_ms, fp0, device, jump=jump)
    if kill_z is None:
        kill_z = np.asarray(start, np.float32)[:, 2] - KILL_BELOW
    st["killz"] = torch.as_tensor(np.asarray(kill_z), dtype=torch.float32, device=device).clone()
    st["dead"] = torch.zeros(B, dtype=torch.bool, device=device)
    st["landnz"] = torch.zeros(B, device=device)
    st["row"] = torch.arange(B, device=device)
    st["safe"] = torch.zeros(B, dtype=torch.int32, device=device)
    keys_out = ("landed", "p", "apex", "impact", "holdq", "hitceil", "landnz", "zstart", "H", "fp")
    full = {k: st[k].clone() for k in keys_out}
    dt = frame_ms / 1000.0
    path = [] if record else None
    nstarted = torch.zeros((), device=device)
    nframes = 0
    for fr in range(max_frames):
        active = ~st["landed"] & ~st["dead"]
        mv, vz0 = sim.ctl_step(st, fr, frame_ms, active, jump=jump)
        p, v, ground = st["p"], st["v"], st["ground"]
        safe = torch.where(st["safe"] <= 0, T.safe_frames(p, v, dt), st["safe"])
        check = active & ((safe <= 0) | ground)
        R = torch.nonzero(check, as_tuple=True)[0]                  # (syncs) the rows that may touch a brush
        sync = torch.stack([(ground & active).any().float(), active.sum().float()]).tolist()
        anyg, nact = sync[0] > 0, int(sync[1])
        if nact == 0:
            break
        nframes += 1
        if stats is not None:
            stats["rowframes"] = stats.get("rowframes", 0) + nact
            stats["checked"] = stats.get("checked", 0) + len(R)
        # may step up (PM_StepSlideMove): on the ground, or falling in the air (D7)
        stepper = active & (ground | (~ground & st["left"] & (v[:, 2] <= 0)))
        sets = []
        if len(R):
            pR, mR = p[R], mv[R]
            slo, shi = torch.minimum(pR, pR + mR), torch.maximum(pR, pR + mR)
            if anyg:            # room for the ground probe
                gq = ground[R].float()
                slo = slo - torch.stack([gq * 0, gq * 0, gq * 2.5], 1)
            Ls, inbR = T.lists(pR)
            ms = [int(x) for x in torch.stack([ln.max() for _, ln in Ls]).tolist()]
            sets = [(R[r],) + tuple(x) for r, *x in T.pairs(Ls, ms, slo - 0.05, shi + 0.05)]
        for ax in range(3):
            newc, hit, nz, started = sweep_pairs(p, mv[:, ax], ax, sets)
            nstarted = nstarted + started.sum()
            if ax < 2:
                np_ = p.clone()
                rows = hit & stepper
                if len(sets) and bool(rows.any()):
                    newc, np_[:, 2] = step_up(p, mv[:, ax], ax, newc, rows, step_sets(T, p, mv[:, ax], ax, rows), ground)
                np_[:, ax] = newc
                blocked = hit & ((newc - (p[:, ax] + mv[:, ax])).abs() > 1e-4)
                v[:, ax] = torch.where(blocked, torch.zeros_like(v[:, ax]), v[:, ax])
                p = np_
            else:
                down = mv[:, 2] <= 0
                walk = nz >= MIN_WALK_NORMAL
                land_now = hit & down & ~ground & st["left"] & walk
                ceil_now = hit & ~down
                st["impact"] = torch.where(land_now, -vz0.clamp(max=0), st["impact"])
                st["landnz"] = torch.where(land_now, nz, st["landnz"])
                np_ = p.clone()
                np_[:, 2] = newc
                v[:, 2] = torch.where(hit, torch.zeros_like(v[:, 2]), v[:, 2])
                st["hitceil"] = st["hitceil"] | (ceil_now & active)
                st["landed"] = st["landed"] | land_now
                ground = ground | (hit & down & walk)
                st["dead"] = st["dead"] | (hit & down & ~walk & active)     # on a slope too steep to stand: fails
                p = np_
        if anyg:                    # still on the ground: something walkable within 2 under the feet
            g = ground & active
            newc, hit, nz, _ = sweep_pairs(p, torch.where(g, torch.full_like(p[:, 2], -2.0), torch.zeros_like(p[:, 2])),
                                           2, sets)
            keep = hit & (nz >= MIN_WALK_NORMAL)
            p = p.clone()
            p[:, 2] = torch.where(g & keep, newc, p[:, 2])
            ground = torch.where(g, keep, ground)
        st["ground"] = ground
        st["p"], st["v"] = p, v
        st["apex"] = torch.maximum(st["apex"], p[:, 2])
        st["safe"] = safe - 1
        c = torch.floor((p - T.org) / T.cell)
        inb = (c >= 0).all(1) & (c[:, 0] < T.dims[0]) & (c[:, 1] < T.dims[1]) & (c[:, 2] < T.dims[2])
        # dead: under its kill height, off the grid, or so far under its takeoff that landing hurts (even after a
        # step up of 18)
        fall = (st["zstart"] - p[:, 2]) >= st["H"].clamp(min=sim.FALL_FREE) + sim.FALL_HURT + STEPSIZE
        st["dead"] = st["dead"] | ((p[:, 2] < st["killz"]) | ~inb | (fall & st["left"])) & ~st["landed"]
        if record:
            path.append(p.clone())
        if compact and not record and fr % 8 == 7 and nact < 0.6 * len(p):
            keep = ~st["landed"] & ~st["dead"]
            rows = st["row"]
            for k in keys_out:
                full[k][rows] = st[k]
            idx = torch.nonzero(keep)[:, 0]
            for k, val in list(st.items()):
                if isinstance(val, torch.Tensor) and val.dim() >= 1 and val.shape[0] == len(rows):
                    st[k] = val[idx]
    rows = st["row"]
    for k in keys_out:
        full[k][rows] = st[k]
    if stats is not None:
        stats["frames"] = stats.get("frames", 0) + nframes
        stats["started_inside"] = stats.get("started_inside", 0) + int(nstarted)
    out = sim.sim_out(full, frame_ms)
    out["landnz"] = full["landnz"]
    if record:
        out["path"] = torch.stack(path, 0)
    return out


def step_sets(T, p, d, ax, rows):
    """broad-phase pairs for the rows that try a step: their move raised by up to STEPSIZE and lowered by 2"""
    Rs = torch.nonzero(rows, as_tuple=True)[0]
    pR = p[Rs]
    e = pR.clone(); e[:, ax] = e[:, ax] + d[Rs]
    slo, shi = torch.minimum(pR, e), torch.maximum(pR, e)
    slo = slo - torch.tensor([0.0, 0.0, 2.5], device=p.device)
    shi = shi + torch.tensor([0.0, 0.0, STEPSIZE + 0.5], device=p.device)
    Ls, _ = T.lists(pR)
    ms = [int(x) for x in torch.stack([ln.max() for _, ln in Ls]).tolist()]
    return [(Rs[r],) + tuple(x) for r, *x in T.pairs(Ls, ms, slo - 0.05, shi + 0.05)]


def step_up(p, d, ax, newc, rows, sets, ground):
    """rows blocked: up STEPSIZE, the move, down again (on the ground 2 further, to find the floor; in the air by the
    lift); kept where it got further -> (axis coord, z)"""
    up = torch.where(rows, torch.full_like(d, STEPSIZE), torch.zeros_like(d))
    zc, _, _, _ = sweep_pairs(p, up, 2, sets)
    pu = p.clone(); pu[:, 2] = zc
    ac, _, _, _ = sweep_pairs(pu, torch.where(rows, d, torch.zeros_like(d)), ax, sets)
    pu[:, ax] = ac
    dn = torch.where(rows, -(zc - p[:, 2]) - torch.where(ground, 2.0, 0.0), torch.zeros_like(d))
    zd, hit, nz, _ = sweep_pairs(pu, dn, 2, sets)
    better = rows & ((ac - p[:, ax]).abs() > (newc - p[:, ax]).abs() + 1e-3)
    return torch.where(better, ac, newc), torch.where(better, zd, p[:, 2])


# ================================================================ pieces (rasterized standable surfaces)

def _pip_convex(px, py, poly):
    """points inside a convex polygon (xy), any winding"""
    n = len(poly)
    s = None
    inside_pos = np.ones(len(px), bool); inside_neg = np.ones(len(px), bool)
    for i in range(n):
        ax, ay = poly[i][0], poly[i][1]
        bx, by = poly[(i + 1) % n][0], poly[(i + 1) % n][1]
        c = (bx - ax) * (py - ay) - (by - ay) * (px - ax)
        inside_pos &= c >= -1e-6
        inside_neg &= c <= 1e-6
    return inside_pos | inside_neg


def build_pieces(level, walk, min_cells=16, device=None):
    """standable faces -> pieces: raster samples (8 units) joined by plane-continuity, split by walls (box must fit)"""
    from scipy import ndimage
    from scipy.sparse import coo_matrix
    from scipy.sparse.csgraph import connected_components
    IX, IY, ZA, ZB, ZC, FID = [], [], [], [], [], []
    for fi, w in enumerate(walk):
        poly = w["poly"]
        n = w["n"]
        if n[2] < MIN_WALK_NORMAL:
            continue
        d = sum(n[k] * poly[0][k] for k in range(3))
        de = d + HALF * abs(n[0]) + HALF * abs(n[1])          # feet plane: the box rests on its corner
        xs = [q[0] for q in poly]; ys = [q[1] for q in poly]
        ix = np.arange(math.floor(min(xs) / RES), math.ceil(max(xs) / RES) + 1)
        iy = np.arange(math.floor(min(ys) / RES), math.ceil(max(ys) / RES) + 1)
        gx, gy = np.meshgrid(ix, iy, indexing="ij")
        gx, gy = gx.ravel(), gy.ravel()
        cx, cy = (gx + 0.5) * RES, (gy + 0.5) * RES
        ins = _pip_convex(cx, cy, poly)
        if not ins.any():
            continue
        a, b, c = -n[0] / n[2], -n[1] / n[2], de / n[2]
        IX.append(gx[ins]); IY.append(gy[ins]); FID.append(np.full(ins.sum(), fi))
        ZA.append(np.full(ins.sum(), a)); ZB.append(np.full(ins.sum(), b)); ZC.append(np.full(ins.sum(), c))
    IX, IY, FID = np.concatenate(IX), np.concatenate(IY), np.concatenate(FID)
    ZA, ZB, ZC = np.concatenate(ZA), np.concatenate(ZB), np.concatenate(ZC)
    X, Y = (IX + 0.5) * RES, (IY + 0.5) * RES
    Z = ZA * X + ZB * Y + ZC
    # one sample per cell and height (overlapping coplanar faces)
    key = (IX.astype(np.int64) + 100000) * 200000 + (IY.astype(np.int64) + 100000)
    o = np.lexsort((np.round(Z * 2), key))
    keep = np.ones(len(o), bool)
    keep[1:] = ~((key[o][1:] == key[o][:-1]) & (np.abs(Z[o][1:] - Z[o][:-1]) < 1.0))
    s = o[keep]
    IX, IY, FID, ZA, ZB, ZC, X, Y, Z, key = (a[s] for a in (IX, IY, FID, ZA, ZB, ZC, X, Y, Z, key))
    # the player box fits standing here
    free = ~inside_any(level, np.stack([X, Y, Z + 0.25], 1), device)
    s = np.nonzero(free)[0]
    IX, IY, FID, ZA, ZB, ZC, X, Y, Z, key = (a[s] for a in (IX, IY, FID, ZA, ZB, ZC, X, Y, Z, key))
    n = len(X)
    o = np.argsort(key, kind="stable")
    ks = key[o]
    src, dst = [], []
    for dx, dy in ((1, 0), (0, 1)):
        nk = key + dx * 200000 + dy
        lo = np.searchsorted(ks, nk, "left"); hi = np.searchsorted(ks, nk, "right")
        cnt = hi - lo
        a = np.repeat(np.arange(n), cnt)
        b = o[np.repeat(lo, cnt) + (np.arange(cnt.sum()) - np.repeat(np.cumsum(cnt) - cnt, cnt))]
        ok = (np.abs(Z[b] - (ZA[a] * X[b] + ZB[a] * Y[b] + ZC[a])) <= 2.0) & \
             (np.abs(Z[a] - (ZA[b] * X[a] + ZB[b] * Y[a] + ZC[b])) <= 2.0) & \
             (np.abs(ZA[a] - ZA[b]) < 0.05) & (np.abs(ZB[a] - ZB[b]) < 0.05)
        src.append(a[ok]); dst.append(b[ok])
    src, dst = np.concatenate(src), np.concatenate(dst)
    ncomp, lab = connected_components(coo_matrix((np.ones(len(src)), (src, dst)), shape=(n, n)), directed=False)
    order = np.argsort(lab, kind="stable")
    bounds = np.searchsorted(lab[order], np.arange(ncomp + 1))
    pieces = []
    for cpi in range(ncomp):
        mem = order[bounds[cpi]:bounds[cpi + 1]]
        if len(mem) < min_cells:
            continue
        ix0, iy0 = IX[mem].min() - PADC, IY[mem].min() - PADC
        w, h = IX[mem].max() - ix0 + 1 + PADC, IY[mem].max() - iy0 + 1 + PADC
        mask = np.zeros((w, h), bool)
        mask[IX[mem] - ix0, IY[mem] - iy0] = True
        if not ndimage.binary_erosion(mask, structure=np.ones((4, 4), bool)).any():
            continue
        pieces.append({"mem": mem, "ix0": int(ix0), "iy0": int(iy0), "mask": mask})
    # the piece rasters: signed distance to the edge (+ inside), the surface plane of the nearest inside cell
    out = []
    for pid, pc in enumerate(pieces):
        mem, mask = pc["mem"], pc["mask"]
        w, h = mask.shape
        pa = np.zeros((w, h, 3), np.float64)
        pa[IX[mem] - pc["ix0"], IY[mem] - pc["iy0"]] = np.stack([ZA[mem], ZB[mem], ZC[mem]], 1)
        din = ndimage.distance_transform_edt(mask)
        dout, (ni, nj) = ndimage.distance_transform_edt(~mask, return_indices=True)
        sd = np.where(mask, (din - 0.5) * RES, -(dout - 0.5) * RES)
        pa = pa[ni, nj]                      # outside cells: the plane of the nearest inside cell
        zs = Z[mem]
        faces = sorted(set(FID[mem].tolist()))
        out.append({"id": pid, "ix0": pc["ix0"], "iy0": pc["iy0"], "mask": mask, "sd": sd, "plane": pa,
                    "cells": np.stack([X[mem], Y[mem], Z[mem]], 1), "csd": sd[IX[mem] - pc["ix0"], IY[mem] - pc["iy0"]],
                    "z": float(np.median(zs)), "zmin": float(zs.min()), "zmax": float(zs.max()),
                    "lo": [float(X[mem].min()), float(Y[mem].min())], "hi": [float(X[mem].max()), float(Y[mem].max())],
                    "area": float(len(mem) * RES * RES), "maxsd": float(sd.max()), "faces": faces,
                    "n": [float(-ZA[mem].mean()), float(-ZB[mem].mean()), 1.0]})
    return out


def rect_pieces(level, P):
    """sim.pieces' rects as raster pieces (for the equivalence check of the raster landing test)"""
    from scipy import ndimage
    out = []
    for pid, pc in enumerate(P):
        r, z = pc["rect"], pc["z"]
        ix = np.arange(math.floor(r[0] / RES), math.ceil(r[2] / RES))
        iy = np.arange(math.floor(r[1] / RES), math.ceil(r[3] / RES))
        gx, gy = np.meshgrid(ix, iy, indexing="ij")
        cx, cy = (gx + 0.5) * RES, (gy + 0.5) * RES
        ins = (cx >= r[0]) & (cx <= r[2]) & (cy >= r[1]) & (cy <= r[3])
        ix0, iy0 = int(ix[0]) - PADC, int(iy[0]) - PADC
        mask = np.zeros((len(ix) + 2 * PADC, len(iy) + 2 * PADC), bool)
        mask[gx[ins] - ix0, gy[ins] - iy0] = True
        din = ndimage.distance_transform_edt(mask)
        dout = ndimage.distance_transform_edt(~mask)
        sd = np.where(mask, (din - 0.5) * RES, -(dout - 0.5) * RES)
        pa = np.zeros(mask.shape + (3,)); pa[..., 2] = z
        out.append({"id": pid, "ix0": ix0, "iy0": iy0, "mask": mask, "sd": sd, "plane": pa, "z": z})
    return out


def atlas(pieces):
    """all piece rasters in flat arrays for vectorized lookups"""
    off, ix0, iy0, W, H = [], [], [], [], []
    sd, pl = [], []
    o = 0
    for pc in pieces:
        w, h = pc["mask"].shape
        off.append(o); ix0.append(pc["ix0"]); iy0.append(pc["iy0"]); W.append(w); H.append(h)
        sd.append(pc["sd"].ravel()); pl.append(pc["plane"].reshape(-1, 3))
        o += w * h
    return {"off": np.array(off), "ix0": np.array(ix0), "iy0": np.array(iy0), "w": np.array(W), "h": np.array(H),
            "sd": np.concatenate(sd), "plane": np.concatenate(pl)}


def lookup(A, pid, x, y):
    """-> signed distance to the piece's edge (+ inside, -1e9 off its raster), surface z there"""
    pid = np.asarray(pid); x = np.asarray(x, np.float64); y = np.asarray(y, np.float64)
    ix = np.floor(x / RES).astype(np.int64) - A["ix0"][pid]
    iy = np.floor(y / RES).astype(np.int64) - A["iy0"][pid]
    inb = (ix >= 0) & (iy >= 0) & (ix < A["w"][pid]) & (iy < A["h"][pid])
    k = A["off"][pid] + np.where(inb, ix * A["h"][pid] + iy, 0)
    sd = np.where(inb, A["sd"][k], -1e9)
    pl = A["plane"][k]
    zs = pl[..., 0] * x + pl[..., 1] * y + pl[..., 2]
    return sd, zs


# ================================================================ candidates

def march(A, pid, x, y, dx, dy, maxd=400.0, step=4.0, start=0.0):
    """how far from (x, y) along (dx, dy) the feet stay on the piece (from `start`)"""
    ts = np.arange(start, maxd + step, step)
    sd, _ = lookup(A, np.full(len(ts), pid), x + dx * ts, y + dy * ts)
    out = np.nonzero(sd < 0)[0]
    if len(out) == 0:
        return float(maxd)
    return float(max(0.0, ts[out[0]] - step / 2 - start))


def _depth_on(A, pid, x, y, dx, dy, reach):
    """landDepth: from where the line (x, y) + t (dx, dy), t <= reach, first gets onto the piece, how far it stays on"""
    ts = np.arange(0.0, reach + 4.0, 4.0)
    sd, _ = lookup(A, np.full(len(ts), pid), x + dx * ts, y + dy * ts)
    inn = np.nonzero(sd >= 0)[0]
    if len(inn) == 0:
        return None
    t0 = ts[inn[0]]
    return march(A, pid, x + dx * t0, y + dy * t0, dx, dy, 400.0)


def column_profiles(level, segs, n=8, device=None):
    """sim.column_profile for many segments (x0, y0, z0, x1, y1) against the brushes: vertical probes with the
    player's +-16 footprint; -> obst [N,n], ceil [N,n] (relative to z0)"""
    br = level["coll"]["br"]
    lo, hi, pn, pd = br["lo"], br["hi"], br["pn"], br["pd"]
    pdx = pd + HALF * np.abs(pn[..., 0]) + HALF * np.abs(pn[..., 1])
    g = level.setdefault("_col", None)
    C2 = 64.0
    if g is None:
        org = lo[:, :2].min(0) - C2
        dims = (np.ceil((hi[:, :2].max(0) - org) / C2) + 2).astype(np.int64)
        a = np.floor((lo[:, :2] - HALF - org) / C2).astype(np.int64)
        b = np.floor((hi[:, :2] + HALF - org) / C2).astype(np.int64)
        cells = {}
        for i in range(len(lo)):
            for cx in range(a[i, 0], b[i, 0] + 1):
                for cy in range(a[i, 1], b[i, 1] + 1):
                    cells.setdefault(cx * dims[1] + cy, []).append(i)
        g = level["_col"] = {"org": org, "dims": dims, "cells": cells}
    segs = np.asarray(segs, np.float64)
    N = len(segs)
    t = (np.arange(n) + 0.5) / n
    px = segs[:, 0:1] + (segs[:, 3:4] - segs[:, 0:1]) * t
    py = segs[:, 1:2] + (segs[:, 4:5] - segs[:, 1:2]) * t
    z0 = np.repeat(segs[:, 2:3], n, 1)
    px, py, z0 = px.ravel(), py.ravel(), z0.ravel()
    ci = (np.floor((px - g["org"][0]) / C2).astype(np.int64) * g["dims"][1] + np.floor((py - g["org"][1]) / C2).astype(np.int64))
    obst = np.full(len(px), -256.0); ceil = np.full(len(px), 512.0)
    # group probes by cell
    order = np.argsort(ci, kind="stable")
    uc, st = np.unique(ci[order], return_index=True)
    st = list(st) + [len(order)]
    for k, c in enumerate(uc):
        ids = np.array(g["cells"].get(int(c), []), np.int64)
        if len(ids) == 0:
            continue
        q = order[st[k]:st[k + 1]]
        x, y, zz = px[q, None], py[q, None], z0[q, None]
        foot = (x + HALF > lo[ids, 0]) & (x - HALF < hi[ids, 0]) & (y + HALF > lo[ids, 1]) & (y - HALF < hi[ids, 1])
        zl = np.broadcast_to(lo[ids, 2], foot.shape).copy(); zh = np.broadcast_to(hi[ids, 2], foot.shape).copy()
        for k2 in range(int(br["np"][ids].max())):
            nx, ny, nz, dd = pn[ids, k2, 0], pn[ids, k2, 1], pn[ids, k2, 2], pdx[ids, k2]
            rhs = dd - nx * x - ny * y
            with np.errstate(divide="ignore", invalid="ignore"):
                lim = rhs / nz
            zh = np.where(nz > 1e-9, np.minimum(zh, lim), zh)
            zl = np.where(nz < -1e-9, np.maximum(zl, lim), zl)
            foot &= ~((np.abs(nz) <= 1e-9) & (rhs <= 0))
        ok = foot & (zl < zh)
        top, bot = zh - zz, zl - zz
        ob = np.where(ok & (top < 600) & (bot < HEIGHT + 8), top, -256.0).max(1)
        ce = np.where(ok & (bot > 8), bot, 512.0).min(1)
        obst[q] = np.clip(ob, -256.0, 600.0)
        ceil[q] = np.minimum(ce, 512.0)
    return obst.reshape(N, n), ceil.reshape(N, n)


def game_candidates(level, rng, max_per_pair=4):
    """(pieces, candidates): sim.candidates' rules on raster pieces. C entries have sim.features' dict shape."""
    from scipy.spatial import cKDTree
    P = level["pieces"]
    A = level["atlas"]
    trees, deep = {}, {}

    def tree(i):
        if i not in trees:
            trees[i] = cKDTree(P[i]["cells"][:, :2])
        return trees[i]

    def deep_tree(i):          # the cells at least 40 in (or the deepest ones on a narrow piece)
        if i not in deep:
            th = min(40.0, P[i]["maxsd"] - 4.0)
            sel = np.nonzero(P[i]["csd"] >= th)[0]
            deep[i] = (cKDTree(P[i]["cells"][sel, :2]), sel)
        return deep[i]
    out = []
    pend = []          # (cand, piece a, piece b) waiting for column profiles
    for ia, a in enumerate(P):
        for ib, b in enumerate(P):
            if ia == ib:
                continue
            if b["zmin"] - a["zmax"] > 420 or b["zmax"] - a["zmin"] < -300:
                continue
            gx = max(b["lo"][0] - a["hi"][0], a["lo"][0] - b["hi"][0], 0)
            gy = max(b["lo"][1] - a["hi"][1], a["lo"][1] - b["hi"][1], 0)
            if math.hypot(gx, gy) > REACH_G:
                continue
            ca, cb = a["cells"], b["cells"]
            # a's cells near b (bbox), with the whole box on a (16 in, or the deepest on a narrow piece)
            near = (ca[:, 0] > b["lo"][0] - REACH_G) & (ca[:, 0] < b["hi"][0] + REACH_G) & \
                   (ca[:, 1] > b["lo"][1] - REACH_G) & (ca[:, 1] < b["hi"][1] + REACH_G)
            if not near.any():
                continue
            sdb, _ = lookup(A, np.full(len(ca), ib), ca[:, 0], ca[:, 1])
            over = near & (sdb >= -8)                    # a's cells over/under b (footprints touch)
            n = 0
            if over.any() and b["z"] < a["z"]:
                # b is under a: step off a's edges onto b
                ins = a["csd"]
                edge = np.nonzero(near & (ins >= 12) & (ins <= 20))[0]
                if len(edge) == 0:
                    continue
                rng.shuffle(edge)
                gxx, gyy = np.gradient(a["sd"])
                chosen = []
                for e in edge:
                    if n >= max_per_pair:
                        break
                    x, y, z = ca[e]
                    if any(math.hypot(x - q[0], y - q[1]) < 96 for q in chosen):
                        continue
                    i0, j0 = int(np.floor(x / RES)) - a["ix0"], int(np.floor(y / RES)) - a["iy0"]
                    dx, dy = -gxx[i0, j0], -gyy[i0, j0]
                    dl = math.hypot(dx, dy)
                    if dl < 1e-6:
                        continue
                    dx, dy = dx / dl, dy / dl
                    ax_, ay_ = x + dx * (16 + sim.DROP_OUT), y + dy * (16 + sim.DROP_OUT)
                    sd2, zb = lookup(A, [ib], [ax_], [ay_])
                    if sd2[0] < 16 or zb[0] > z - 8 or zb[0] - z < -300:
                        continue
                    if inside_any(level, np.array([[ax_, ay_, zb[0] + 0.25]]))[0]:
                        continue
                    chosen.append((x, y))
                    c = {"from": ia, "to": ib, "takeoff": [float(x), float(y), float(z)],
                         "aim": [float(ax_), float(ay_), float(zb[0])], "dir": [float(dx), float(dy)],
                         "runup": march(A, ia, x, y, -dx, -dy, 400.0),
                         "landDepth": _depth_on(A, ib, x + dx * 16.5, y + dy * 16.5, dx, dy, 48.0 + 64.0),
                         "dist": 16.0, "dz": float(zb[0] - z)}
                    pend.append(c)
                    n += 1
                continue
            th = min(16.0, a["maxsd"] - 4.0)
            cand = np.nonzero(near & (a["csd"] >= th) & (sdb < -20))[0]
            if len(cand) == 0:
                continue
            dist_b, nb = tree(ib).query(ca[cand, :2])
            spots = []
            cxb, cyb = cb[:, 0].mean(), cb[:, 1].mean()
            spots.append(cand[np.argmin(np.hypot(ca[cand, 0] - cxb, ca[cand, 1] - cyb))])   # nearest to b's middle
            r = cb[rng.randrange(len(cb))]
            spots.append(cand[np.argmin(np.hypot(ca[cand, 0] - r[0], ca[cand, 1] - r[1]))])  # nearest to a spot of b
            spots.append(cand[np.argmin(dist_b)])                                          # nearest to b
            close = np.nonzero(dist_b < 260)[0]
            if len(close):
                spots.append(cand[close[rng.randrange(len(close))]])
            uniq = []
            for s in spots:
                if all(math.hypot(ca[s, 0] - ca[u, 0], ca[s, 1] - ca[u, 1]) > 24 for u in uniq):
                    uniq.append(s)
            dmap = dict(zip(cand.tolist(), dist_b.tolist()))
            dt_, sel = deep_tree(ib)
            for s in uniq:
                if n >= max_per_pair:
                    break
                x, y, z = ca[s]
                dist = max(0.0, dmap[s] - RES / 2)
                if dist > sim.REACH + 20:
                    continue
                _, k = dt_.query([x, y])
                ax_, ay_, az = cb[sel[k]]
                dz = az - z
                if dz > 420 or dz < -484:              # Force 3 lands drops down to 484 unhurt
                    continue
                dx, dy = ax_ - x, ay_ - y
                dl = math.hypot(dx, dy)
                if dl < 8:
                    continue
                dx, dy = dx / dl, dy / dl
                runup = march(A, ia, x, y, -dx, -dy, 400.0)
                land_depth = _depth_on(A, ib, x, y, dx, dy, dl + 4.0)
                if land_depth is None:
                    continue
                pend.append({"from": ia, "to": ib, "takeoff": [float(x), float(y), float(z)],
                             "aim": [float(ax_), float(ay_), float(az)], "dir": [float(dx), float(dy)],
                             "runup": runup, "landDepth": land_depth, "dist": float(dist), "dz": float(dz)})
                n += 1
    if pend:
        segs = [[c["takeoff"][0], c["takeoff"][1], c["takeoff"][2], c["aim"][0], c["aim"][1]] for c in pend]
        ob, ce = column_profiles(level, segs)
        for c, o, e in zip(pend, ob, ce):
            c["obst"] = [float(v) for v in o]
            c["ceil"] = [float(v) for v in e]
            out.append(c)
    return P, out


REACH_G = sim.REACH + 20


# ================================================================ teacher

def game_label(level, C, rows, landed, pos, hurt, holdms, pieces_atlas=None):
    """sim.teacher_label (same tie-break) with the raster landing check; vectorized. hurt: simulate's fall damage"""
    A = pieces_atlas or level["atlas"]
    n = len(rows)
    if n == 0:
        return [(ci, L, None) for ci in range(len(C)) for L in range(4)]
    R = np.array([(r[0], r[1], r[2], r[4], r[5]) for r in rows], np.float64)
    ci, L, s, yaw, tm = R[:, 0].astype(np.int64), R[:, 1].astype(np.int64), R[:, 2], R[:, 3], R[:, 4]
    to = np.array([c["to"] for c in C], np.int64)[ci]
    sd, zs = lookup(A, to, pos[:, 0], pos[:, 1])
    ok = landed.astype(bool) & ~hurt.astype(bool) & (np.abs(pos[:, 2] - zs) <= ZTOL) & (sd >= sim.MARGIN - 16)
    m = sd + 16
    h = np.where(L > 0, holdms, 0.0)
    k = np.nonzero(ok)[0]
    best = {}
    if len(k):
        o = k[np.lexsort((k, -m[k], s[k], np.abs(yaw[k]), h[k], L[k], ci[k]))]
        g = ci[o] * 4 + L[o]
        first = np.ones(len(o), bool); first[1:] = g[1:] != g[:-1]
        for j in o[first]:
            best[(int(ci[j]), int(L[j]))] = {"speed": float(s[j]), "holdMs": float(holdms[j]), "margin": float(m[j]),
                                             "k": int(j), "yaw": float(yaw[j]), "turnMs": float(tm[j]),
                                             "landing": pos[j].tolist()}
    return [(c, l, best.get((c, l))) for c in range(len(C)) for l in range(4)]


def _run_rows(level, C, rows, device, record=False, stats=None):
    arrs = sim.teacher_arrays(rows, [C[r[0]] for r in rows])
    kz = np.array([min(C[r[0]]["takeoff"][2], C[r[0]]["aim"][2]) - KILL_BELOW for r in rows], np.float32)
    return simulate_game(level, *arrs[:4], until_z=arrs[4], device=device, aim=arrs[5], turn_ms=arrs[6], kill_z=kz,
                         record=record, stats=stats)


def teach_game(level, cand_indices, device=sim.DEV, stats=None, chunk_rows=40000, C=None):
    """the teacher for some candidates (of C, default the level's own list): [(ci, L, best or None)], best like
    teach_levels'"""
    Call = C if C is not None else level["cands"]
    out = []
    cand_indices = list(cand_indices)
    # chunks of candidates (keeps the batch at ~chunk_rows rows)
    i = 0
    while i < len(cand_indices):
        sub, nrows = [], 0
        while i < len(cand_indices) and (nrows < chunk_rows or not sub):
            sub.append(cand_indices[i]); nrows += 364; i += 1
        C = [Call[j] for j in sub]
        rows = sim.teacher_rows(C)
        r = _run_rows(level, C, rows, device, stats=stats)
        landed, pos, hurt, holdms = (r[k].cpu().numpy() for k in ("landed", "pos", "hurt", "holdms"))
        for ci, L, b in game_label(level, C, rows, landed, pos, hurt, holdms):
            out.append((sub[ci], L, b))
    return out


def game_rows(level, cand_indices, device=sim.DEV, P=None, C=None):
    """training rows like gen.py / farm.py: X float32 [N,24], Y float32 [N,6]. C: a candidate list from
    game_candidates (default the one load_game_level stored); P is accepted for the farm's call, the landing check
    uses the level's own pieces (game_candidates returns those same pieces)."""
    C = C if C is not None else level["cands"]
    X, Y = [], []
    for ci, L, b in teach_game(level, cand_indices, device, C=C):
        X.append(sim.features(C[ci], L))
        Y.append([1.0, b["holdMs"], b["speed"], b["margin"], b["yaw"], b["turnMs"]] if b else [0.0] * 6)
    return np.array(X, np.float32).reshape(-1, sim.NFEAT), np.array(Y, np.float32).reshape(-1, 6)


# ================================================================ loading

def load_game_level(mapname, seed=1, max_per_pair=4, verbose=False):
    """a game map: collision brushes + grid, pieces, candidates (fixed seed: every farm worker gets the same list)"""
    import gamelevel
    t0 = time.time()
    lev = gamelevel.build(mapname, keep_planes=True)
    t1 = time.time()
    br = brushes_from_planes(lev["solids"])
    level = {"map": mapname, "coll": make_coll(br), "walk": lev["walk"], "bounds": lev["bounds"]}
    t2 = time.time()
    level["pieces"] = build_pieces(level, lev["walk"])
    level["atlas"] = atlas(level["pieces"])
    t3 = time.time()
    P, C = game_candidates(level, random.Random(seed), max_per_pair)
    level["cands"] = C
    t4 = time.time()
    level["timing"] = {"bsp": t1 - t0, "coll": t2 - t1, "pieces": t3 - t2, "cands": t4 - t3}
    if verbose:
        tiers = ", ".join(f"{len(t['ids'])} with <= {t['pn'].shape[1]} planes: {t['grid']['nlists']} lists, longest {t['grid']['maxlen']}"
                          for t in level["coll"]["tiers"])
        print(f"{mapname}: {len(br['lo'])} brushes ({tiers}); grid {[int(x) for x in level['coll']['dims']]}; "
              f"{len(level['pieces'])} pieces; {len(C)} candidates; "
              + ", ".join(f"{k} {v:.1f}s" for k, v in level["timing"].items()), flush=True)
    return level


def box_level(level):
    """a sim.gen_level box level as a brush level (for the equivalence check)"""
    return {"map": f"seed{level['seed']}", "coll": make_coll(brushes_from_boxes(level["boxes"]))}


# ================================================================ checks / report

def equiv(seeds, device):
    """box levels: sim.teach_levels' labels vs this simulator (sim.on_piece landing, then the raster landing)"""
    tot = {"n": 0, "feas_same": 0, "plan_same": 0, "raster_feas_same": 0, "both_feas": 0, "prof": 0, "prof_n": 0}
    for sd in seeds:
        lev = sim.gen_level(sd)
        P, C, lab0 = sim.teach_levels([lev], device=device)[0]
        if not C:
            continue
        gl = box_level(lev)
        rows = sim.teacher_rows(C)
        st = {}
        r = _run_rows(gl, C, rows, torch.device("cpu"), stats=st)      # (this simulator is faster on CPU)
        landed, pos, hurt, holdms = (r[k].cpu().numpy() for k in ("landed", "pos", "hurt", "holdms"))
        lab1, _ = sim.teacher_label(P, C, rows, landed, pos, hurt, holdms, False)
        A = atlas(rect_pieces(gl, P))
        lab2 = game_label(gl, C, rows, landed, pos, hurt, holdms, pieces_atlas=A)
        fs = ps = rs = bf = 0
        for (c0, l0, b0), (c1, l1, b1), (c2, l2, b2) in zip(lab0, lab1, lab2):
            fs += (b0 is None) == (b1 is None)
            rs += (b0 is None) == (b2 is None)
            if b0 and b1:
                bf += 1
                ps += all(abs(b0[k] - b1[k]) < 1e-3 for k in ("speed", "holdMs", "yaw", "turnMs"))
        # column profiles: brush probes vs sim.column_profile
        segs = [[c["takeoff"][0], c["takeoff"][1], c["takeoff"][2], c["aim"][0], c["aim"][1]] for c in C]
        ob, ce = column_profiles(gl, segs)
        pm = sum(np.allclose(ob[i], C[i]["obst"], atol=0.01) and np.allclose(ce[i], C[i]["ceil"], atol=0.01) for i in range(len(C)))
        n = len(lab0)
        print(f"seed {sd}: {len(C)} cands, {n} labels: feasible same {fs / n:.1%}, plan same {ps}/{bf}, "
              f"raster-landing feasible same {rs / n:.1%}, column profiles {pm}/{len(C)}, started-inside {st.get('started_inside')}",
              flush=True)
        tot["n"] += n; tot["feas_same"] += fs; tot["plan_same"] += ps; tot["both_feas"] += bf
        tot["raster_feas_same"] += rs; tot["prof"] += pm; tot["prof_n"] += len(C)
    n = max(1, tot["n"])
    print(f"ALL: feasible same {tot['feas_same'] / n:.2%}, plan same {tot['plan_same']}/{tot['both_feas']} "
          f"({tot['plan_same'] / max(1, tot['both_feas']):.2%}), raster landing feasible same {tot['raster_feas_same'] / n:.2%}, "
          f"column profiles {tot['prof']}/{tot['prof_n']}")
    return tot


def report(mapname, devices, ntime=200, nsample=400, out_json=None):
    level = load_game_level(mapname, verbose=True)
    P, C = level["pieces"], level["cands"]
    pairs = len({(c["from"], c["to"]) for c in C})
    print(f"pieces {len(P)}, candidates {len(C)}, pairs {pairs}, drops {sum(1 for c in C if c['dist'] == 16.0)}")
    rng = random.Random(7)
    idx = sorted(rng.sample(range(len(C)), min(ntime, len(C))))
    labels = None
    for dn in devices:
        dev = torch.device(dn)
        teach_game(level, idx[:20], dev)      # warm up
        st = {}
        t0 = time.time()
        lab = teach_game(level, idx, dev, stats=st)
        el = time.time() - t0
        feas = sum(1 for _, _, b in lab if b) / max(1, len(lab))
        print(f"{dn}: {len(idx)} candidates in {el:.2f}s = {el / len(idx) * 100:.2f}s per 100, {len(idx) / el:.0f} cand/s; "
              f"feasible {feas:.1%}; frames {st.get('frames')}, row-frames {st.get('rowframes')}, "
              f"mean list len {st.get('mframes', 0) / max(1, st.get('rowframes', 1)):.1f}, started-inside {st.get('started_inside')}",
              flush=True)
        labels = labels or lab
    return level, idx, labels


def view_json(level, n=400, device=sim.DEV, path=None, seed=3):
    """pieces (face polygons) + a sample of candidates with the teacher's arc, for the 3D view"""
    P, C = level["pieces"], level["cands"]
    walk = level["walk"]
    rng = random.Random(seed)
    idx = sorted(rng.sample(range(len(C)), min(n, len(C))))
    lab = teach_game(level, idx, device)
    by = {}
    for ci, L, b in lab:
        by.setdefault(ci, []).append((L, b))
    plans = []          # per candidate: the plan with the lowest Force level that works, else a full L3 try
    for ci in idx:
        ok = [(L, b) for L, b in by[ci] if b]
        if ok:
            L, b = ok[0]
            plans.append((ci, L, b["speed"], b["holdMs"], b["yaw"], b["turnMs"], True))
        else:
            vmax = sim.speed_after(C[ci]["runup"])
            s = max(x for x in sim.SPEEDS if x <= vmax + 1)
            plans.append((ci, 3, s, 1500.0, 0.0, 0.0, False))
    n_ = len(plans)
    start = np.array([C[p[0]]["takeoff"] for p in plans], np.float32)
    vel = np.zeros((n_, 3), np.float32); wish = np.zeros((n_, 2), np.float32)
    for k, p in enumerate(plans):
        d = sim.rot(C[p[0]]["dir"], p[4])
        vel[k, :2] = d * p[2]; wish[k] = d * sim.stick(p[2])
    r = simulate_game(level, start, vel, wish, np.array([p[1] for p in plans]), hold_ms=np.array([p[3] for p in plans], np.float32),
                      record=True, device=device, aim=np.array([C[p[0]]["aim"][:2] for p in plans], np.float32),
                      turn_ms=np.array([p[5] for p in plans], np.float32),
                      kill_z=np.array([min(C[p[0]]["takeoff"][2], C[p[0]]["aim"][2]) - KILL_BELOW for p in plans], np.float32))
    arcs = r["path"].cpu().numpy()
    landed, pos, hurt = r["landed"].cpu().numpy(), r["pos"].cpu().numpy(), r["hurt"].cpu().numpy()
    jumps, replay_ok = [], 0
    for k, (ci, L, s, h, yaw, tm, ok) in enumerate(plans):
        c = C[ci]
        sd, zs = lookup(level["atlas"], [c["to"]], [pos[k, 0]], [pos[k, 1]])
        re = bool(landed[k] and not hurt[k] and abs(pos[k, 2] - zs[0]) <= ZTOL and sd[0] >= sim.MARGIN - 16)
        replay_ok += re == ok
        jumps.append({"from": c["from"], "to": c["to"], "takeoff": [round(v, 1) for v in c["takeoff"]],
                      "aim": [round(v, 1) for v in c["aim"]], "ok": ok, "L": L, "holdMs": h if ok else None,
                      "speed": s, "yaw": yaw, "turnMs": tm, "dist": round(c["dist"], 1), "dz": round(c["dz"], 1),
                      "arc": sim.trim_arc(arcs[:, k, :])})
    pieces = []
    for pc in P:
        pieces.append({"id": pc["id"], "z": round(pc["z"], 1), "area": pc["area"],
                       "poly": [[[round(v, 1) for v in q] for q in walk[f]["poly"]] for f in pc["faces"]]})
    doc = {"map": level["map"], "pieces": pieces, "jumps": jumps}
    path_out = path or os.path.join(OUT_DIR, f"{level['map']}-jumps.json")
    os.makedirs(os.path.dirname(path_out), exist_ok=True)
    with open(path_out + ".tmp", "w") as f:
        json.dump(doc, f, separators=(",", ":"))
    os.replace(path_out + ".tmp", path_out)
    print(f"view: {len(pieces)} pieces, {len(jumps)} jumps ({sum(j['ok'] for j in jumps)} ok), replay agrees {replay_ok}/{len(jumps)} "
          f"-> {path_out} {os.path.getsize(path_out) // 1024} KB")
    return doc


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("map", nargs="?", default="kejim_post")
    ap.add_argument("--equiv", nargs="*", type=int)
    ap.add_argument("--devices", nargs="*", default=["cpu", "mps"])
    ap.add_argument("--ntime", type=int, default=200)
    a = ap.parse_args()
    torch.set_num_threads(1)
    if a.equiv is not None:
        equiv(a.equiv or [1, 2, 3, 4, 5], torch.device(a.devices[-1]))
    else:
        level, idx, lab = report(a.map, a.devices, a.ntime)
        view_json(level, device=torch.device(a.devices[-1]))
