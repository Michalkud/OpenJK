"""Teacher data: many random levels -> features + labels (npz). python3.11 gen.py --seeds 1 3000 --out DIR/train.npz"""
import argparse, os, random, sys, time
import numpy as np
from multiprocessing import Pool
sys.path.insert(0, os.path.dirname(__file__))


def work(seed):
    import torch
    torch.set_num_threads(1)
    import sim
    lev = sim.gen_level(seed)
    P, C, labels = sim.teach_level(lev, random.Random(seed))
    X, Y = [], []
    for ci, L, b in labels:
        X.append(sim.features(C[ci], L))
        Y.append([1.0, b["holdMs"], b["speed"], b["margin"]] if b else [0.0, 0.0, 0.0, 0.0])
    return seed, X, Y


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--seeds", nargs=2, type=int, required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--procs", type=int, default=max(1, (os.cpu_count() or 4) - 2))
    a = ap.parse_args()
    seeds = list(range(a.seeds[0], a.seeds[1] + 1))
    t0 = time.time()
    X, Y, S = [], [], []
    with Pool(a.procs) as pool:
        for i, (seed, x, y) in enumerate(pool.imap_unordered(work, seeds, chunksize=4)):
            X += x; Y += y; S += [seed] * len(x)
            if (i + 1) % 100 == 0:
                el = time.time() - t0
                print(f"{i + 1}/{len(seeds)} levels, {len(X)} records, {el:.0f}s, eta {el / (i + 1) * (len(seeds) - i - 1):.0f}s", flush=True)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    np.savez_compressed(a.out, X=np.array(X, np.float32), Y=np.array(Y, np.float32), seed=np.array(S, np.int32))
    Y = np.array(Y)
    print(f"done: {len(X)} records, feasible {Y[:, 0].mean():.2%}, {time.time() - t0:.0f}s -> {a.out}")
