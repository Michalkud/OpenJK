"""Teacher data: many random levels -> features + labels (npz). python3.11 gen.py --seeds 1 3000 --out DIR/train.npz"""
import argparse, json, os, random, sys, time
import numpy as np
from multiprocessing import Pool
sys.path.insert(0, os.path.dirname(__file__))


_DEV = None


def init(counter, gpus):
    """the first `gpus` workers simulate on the GPU (MPS), the rest on one CPU thread each"""
    global _DEV
    import torch
    torch.set_num_threads(1)
    with counter.get_lock():
        i = counter.value
        counter.value += 1
    _DEV = torch.device("mps" if i < gpus and torch.backends.mps.is_available() else "cpu")


def work(seeds):
    """a chunk of levels in one simulator batch (on the GPU this keeps it busy)"""
    import sim
    out = []
    levs = [sim.gen_level(sd) for sd in seeds]
    for lev, (P, C, labels) in zip(levs, sim.teach_levels(levs, device=_DEV)):
        X, Y = [], []
        for ci, L, b in labels:
            X.append(sim.features(C[ci], L))
            Y.append([1.0, b["holdMs"], b["speed"], b["margin"], b["yaw"], b["turnMs"]] if b else [0.0] * 6)
        out.append((lev["seed"], X, Y))
    return out


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--seeds", nargs=2, type=int, required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--procs", type=int, default=max(1, (os.cpu_count() or 4) - 1))
    ap.add_argument("--gpus", type=int, default=3)
    ap.add_argument("--chunk", type=int, default=6, help="levels per simulator batch")
    a = ap.parse_args()
    seeds = list(range(a.seeds[0], a.seeds[1] + 1))
    t0 = time.time()
    X, Y, S = [], [], []
    from multiprocessing import Value
    with Pool(a.procs, initializer=init, initargs=(Value("i", 0), a.gpus)) as pool:
        chunks = [seeds[i:i + a.chunk] for i in range(0, len(seeds), a.chunk)]
        i = -1
        for res in pool.imap_unordered(work, chunks):
          for seed, x, y in res:
            i += 1
            X += x; Y += y; S += [seed] * len(x)
            if (i + 1) % 10 == 0:
                el = time.time() - t0
                gp = {"percent": round(100 * (i + 1) / len(seeds), 1), "levels": i + 1, "of": len(seeds), "records": len(X),
                      "etaSec": el / (i + 1) * (len(seeds) - i - 1), "out": os.path.basename(a.out), "time": time.time()}
                with open(os.path.join(os.path.dirname(os.path.abspath(a.out)), "gen-progress.json.tmp"), "w") as f:
                    json.dump(gp, f)
                os.replace(os.path.join(os.path.dirname(os.path.abspath(a.out)), "gen-progress.json.tmp"),
                           os.path.join(os.path.dirname(os.path.abspath(a.out)), "gen-progress.json"))
            if (i + 1) % 50 == 0:
                el = time.time() - t0
                print(f"{100 * (i + 1) / len(seeds):5.1f}% {i + 1}/{len(seeds)} levels, {len(X)} records, {el:.0f}s, eta {el / (i + 1) * (len(seeds) - i - 1):.0f}s", flush=True)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    np.savez_compressed(a.out, X=np.array(X, np.float32), Y=np.array(Y, np.float32), seed=np.array(S, np.int32))
    Y = np.array(Y)
    print(f"done: {len(X)} records, feasible {Y[:, 0].mean():.2%}, {time.time() - t0:.0f}s -> {a.out}")
