"""Jump lab farm: other computers make teacher data for the Mac.

On the Mac (coordinator):  python3.11 farm.py serve --data ~/jedi-coop/jumplab/data-max [--port 8793] [--first-seed 100001]
On another computer (needs Python 3.10+ with numpy and torch):
    curl -o farm.py http://<mac>:8793/farm.py
    python farm.py work http://<mac>:8793
The worker downloads sim.py from the coordinator (same code), asks for batches of level seeds, simulates them (CUDA GPU
if there is one, else all CPU cores) and sends the features + labels back. The coordinator writes them as
train-farm-NNN.npz next to the Mac's own shards, where train.py picks them up.
"""
import io, json, os, socket, sys, threading, time

CHUNK_CPU, CHUNK_GPU = 4, 16          # levels per job
FLUSH = 400                           # levels per shard file
REISSUE_S = 900                       # a job not back in 15 min goes out again
MAX_GPU_WORKERS = 3                   # per GPU

# Worker settings: farm_settings.json next to farm.py (made on the first run). Change it while the worker runs:
# it is read again after every batch, so a change takes effect within seconds, no restart.
#   cpu_percent  0-100  share of the CPU cores used for simulating (0: CPU workers pause)
#   gpu_percent  0-100  how hard the GPU works (0: GPU workers pause; below 100 they also rest between batches)
#   priority     "low" | "below_normal" | "normal" | "high"   (low/below_normal: games and other programs come first)
DEFAULT_SETTINGS = {"cpu_percent": 50, "gpu_percent": 100, "priority": "below_normal"}


# ---------------------------------------------------------------- coordinator

def serve(data, port, first_seed):
    from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
    import numpy as np
    here = os.path.dirname(os.path.abspath(__file__))
    lock = threading.Lock()
    st = {"next": first_seed, "out": {}, "X": [], "Y": [], "S": [], "pending": 0, "levels": 0, "records": 0, "hosts": {},
          "shard": len([f for f in os.listdir(data) if f.startswith("train-farm-")]), "started": time.time()}
    for f in os.listdir(data):
        if f.startswith("train-farm-") and f.endswith(".npz") and ".tmp" not in f:
            st["next"] = max(st["next"], int(np.load(os.path.join(data, f))["seed"].max()) + 1)

    def flush(force=False):
        if not st["X"] or (st["pending"] < FLUSH and not force):
            return
        path = os.path.join(data, f"train-farm-{st['shard']:03d}.npz")
        np.savez_compressed(path + ".tmp.npz", X=np.concatenate(st["X"]), Y=np.concatenate(st["Y"]), seed=np.concatenate(st["S"]))
        os.replace(path + ".tmp.npz", path)
        print(f"wrote {path}", flush=True)
        st["shard"] += 1
        st["X"], st["Y"], st["S"] = [], [], []
        st["pending"] = 0

    def progress():
        now = time.time()
        hosts = {h: {"levels": v["levels"], "perSec": round(v["levels"] / max(1, now - v["first"]), 2),
                     "lastSeen": round(now - v["last"]), "device": v["device"], "procs": v["procs"]} for h, v in st["hosts"].items()}
        p = {"levels": st["levels"], "records": st["records"], "inFlight": len(st["out"]), "hosts": hosts, "time": now}
        with open(os.path.join(data, "farm-progress.json.tmp"), "w") as f:
            json.dump(p, f)
        os.replace(os.path.join(data, "farm-progress.json.tmp"), os.path.join(data, "farm-progress.json"))

    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def send(self, code, body, kind="application/json"):
            b = body if isinstance(body, bytes) else json.dumps(body).encode()
            self.send_response(code)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)

        def do_GET(self):
            path, _, q = self.path.partition("?")
            args = dict(kv.split("=", 1) for kv in q.split("&") if "=" in kv)
            if path in ("/farm.py", "/sim.py"):
                return self.send(200, open(os.path.join(here, path[1:]), "rb").read(), "text/x-python")
            if path == "/job":
                n = max(1, min(32, int(args.get("n", CHUNK_CPU))))
                host = args.get("host", self.client_address[0])
                with lock:
                    now = time.time()
                    stale = [j for j, (s, t, h) in st["out"].items() if now - t > REISSUE_S]
                    if stale:
                        j = stale[0]
                        seeds = st["out"][j][0]
                        st["out"][j] = (seeds, now, host)
                    else:
                        seeds = list(range(st["next"], st["next"] + n))
                        st["next"] += n
                        j = f"{seeds[0]}-{seeds[-1]}"
                        st["out"][j] = (seeds, now, host)
                    hv = st["hosts"].setdefault(host, {"levels": 0, "first": now, "last": now, "device": args.get("device", "?"), "procs": args.get("procs", "?")})
                    hv["last"] = now
                return self.send(200, {"job": j, "seeds": seeds})
            if path == "/status":
                with lock:
                    progress()
                return self.send(200, json.load(open(os.path.join(data, "farm-progress.json"))))
            return self.send(404, {"error": "no such path"})

        def do_POST(self):
            path, _, q = self.path.partition("?")
            args = dict(kv.split("=", 1) for kv in q.split("&") if "=" in kv)
            if path != "/result":
                return self.send(404, {"error": "no such path"})
            body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
            try:
                z = np.load(io.BytesIO(body), allow_pickle=False)
                X, Y, S = z["X"].astype(np.float32), z["Y"].astype(np.float32), z["seed"].astype(np.int32)
                assert X.ndim == 2 and X.shape[1] == 24 and Y.shape == (len(X), 6) and len(S) == len(X)
            except Exception as e:
                return self.send(400, {"error": f"bad result: {e}"})
            host = args.get("host", self.client_address[0])
            with lock:
                job = st["out"].pop(args.get("job", ""), None)
                if job is None:
                    return self.send(200, {"ok": True, "dup": True})
                st["X"].append(X); st["Y"].append(Y); st["S"].append(S)
                nl = len(job[0])
                st["levels"] += nl
                st["pending"] += nl
                st["records"] += len(X)
                hv = st["hosts"].setdefault(host, {"levels": 0, "first": time.time(), "last": time.time(), "device": "?", "procs": "?"})
                hv["levels"] += nl
                hv["last"] = time.time()
                flush()
                progress()
            return self.send(200, {"ok": True})

    srv = ThreadingHTTPServer(("0.0.0.0", port), H)
    ips = sorted({a[4][0] for a in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)} | {lan_ip()})
    print(f"farm coordinator on port {port}, data {data}, seeds from {first_seed}", flush=True)
    for ip in ips:
        print(f"  on another computer:  curl -o farm.py http://{ip}:{port}/farm.py  &&  python farm.py work http://{ip}:{port}", flush=True)
    try:
        srv.serve_forever()
    finally:
        with lock:
            flush(force=True)


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("192.168.0.1", 9))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


# ---------------------------------------------------------------- worker

def settings_path():
    return os.path.join(os.path.dirname(os.path.abspath(__file__)), "farm_settings.json")


def read_settings():
    try:
        with open(settings_path()) as f:
            v = json.load(f)
        out = dict(DEFAULT_SETTINGS)
        out.update({k: v[k] for k in DEFAULT_SETTINGS if k in v})
        out["cpu_percent"] = max(0, min(100, float(out["cpu_percent"])))
        out["gpu_percent"] = max(0, min(100, float(out["gpu_percent"])))
        return out
    except Exception:
        return dict(DEFAULT_SETTINGS)


def set_priority(name):
    """this process's priority (Windows: priority class; elsewhere: nice, which can only go down without root)"""
    try:
        if os.name == "nt":
            import ctypes
            cls = {"low": 0x40, "below_normal": 0x4000, "normal": 0x20, "high": 0x80}.get(name, 0x4000)
            k = ctypes.windll.kernel32
            k.SetPriorityClass(k.GetCurrentProcess(), cls)
        else:
            want = {"low": 19, "below_normal": 10, "normal": 0, "high": -5}.get(name, 10)
            cur = os.getpriority(os.PRIO_PROCESS, 0)
            if want > cur or os.geteuid() == 0:
                os.setpriority(os.PRIO_PROCESS, 0, want)
    except Exception:
        pass


def worker_loop(url, idx, device_name, chunk, host, sim_dir, procs, slot, slots):
    """slot: this worker's number among those of its kind (CPU or GPU); slots: how many of that kind there are"""
    import urllib.request
    import numpy as np
    import torch
    torch.set_num_threads(1)
    sys.path.insert(0, sim_dir)
    import sim
    dev = torch.device(device_name)
    gpu = device_name != "cpu"
    prio = None
    while True:
        cfg = read_settings()
        if cfg["priority"] != prio:
            prio = cfg["priority"]
            set_priority(prio)
        pct = cfg["gpu_percent"] if gpu else cfg["cpu_percent"]
        active = (0 if pct <= 0 else max(1, -(-slots * pct // 100))) if gpu else int(round(slots * pct / 100))
        if slot >= active:                      # this worker is off at the current share
            time.sleep(5)
            continue
        duty = min(1.0, pct / 100 * slots / active) if active else 0
        try:
            job = json.load(urllib.request.urlopen(f"{url}/job?n={chunk}&host={host}&device={device_name}&procs={procs}", timeout=30))
        except Exception as e:
            print(f"[{idx}] coordinator not reachable ({e}); retrying in 10 s", flush=True)
            time.sleep(10)
            continue
        t0 = time.time()
        levs = [sim.gen_level(s) for s in job["seeds"]]
        X, Y, S = [], [], []
        for lev, (P, C, labels) in zip(levs, sim.teach_levels(levs, device=dev)):
            for ci, L, b in labels:
                X.append(sim.features(C[ci], L))
                Y.append([1.0, b["holdMs"], b["speed"], b["margin"], b["yaw"], b["turnMs"]] if b else [0.0] * 6)
                S.append(lev["seed"])
        buf = io.BytesIO()
        np.savez_compressed(buf, X=np.array(X, np.float32), Y=np.array(Y, np.float32), seed=np.array(S, np.int32))
        for attempt in range(30):
            try:
                req = urllib.request.Request(f"{url}/result?job={job['job']}&host={host}", data=buf.getvalue(), method="POST")
                urllib.request.urlopen(req, timeout=60).read()
                break
            except Exception as e:
                print(f"[{idx}] upload failed ({e}); retrying", flush=True)
                time.sleep(10)
        took = time.time() - t0
        print(f"[{idx}] {device_name}: levels {job['job']} done, {len(X)} jumps, {took:.1f} s", flush=True)
        if duty < 1.0:                          # rest between batches: busy about `duty` of the time
            time.sleep(min(120.0, took * (1.0 / max(duty, 0.05) - 1.0)))


def work(url, procs=None, gpus=None, cpu=None, gpu=None, priority=None):
    import multiprocessing as mp
    import tempfile, urllib.request
    url = url.rstrip("/")
    sim_dir = tempfile.mkdtemp(prefix="jumplab-")
    with open(os.path.join(sim_dir, "sim.py"), "wb") as f:
        f.write(urllib.request.urlopen(f"{url}/sim.py", timeout=30).read())
    cfg = read_settings()
    for k, v in (("cpu_percent", cpu), ("gpu_percent", gpu), ("priority", priority)):
        if v is not None:
            cfg[k] = v
    with open(settings_path(), "w") as f:
        json.dump(cfg, f, indent=2)
    set_priority(cfg["priority"])
    import torch
    host = socket.gethostname()
    ncpu = os.cpu_count() or 4
    cuda = torch.cuda.is_available()
    ngpu = gpus if gpus is not None else (MAX_GPU_WORKERS * torch.cuda.device_count() if cuda else 0)
    ncpu_workers = procs if procs is not None else max(1, ncpu - 1)
    plan = [(f"cuda:{i % torch.cuda.device_count()}", CHUNK_GPU) for i in range(ngpu)] if cuda else []
    plan += [("cpu", CHUNK_CPU)] * ncpu_workers
    nproc = len(plan)
    print(f"{host}: {nproc} workers ({sum(1 for p in plan if p[0] != 'cpu')} on GPU"
          f"{' ' + torch.cuda.get_device_name(0) if cuda else ''}, the rest on CPU) -> {url}", flush=True)
    kinds = [d != "cpu" for d, c in plan]
    slot_of = [sum(1 for k in kinds[:i] if k == kinds[i]) for i in range(len(plan))]
    slots = {True: sum(kinds), False: len(kinds) - sum(kinds)}
    ps = [mp.Process(target=worker_loop, args=(url, i, d, c, host, sim_dir, nproc, slot_of[i], slots[kinds[i]]), daemon=True)
          for i, (d, c) in enumerate(plan)]
    print(f"settings {settings_path()}: CPU {cfg['cpu_percent']:g}%, GPU {cfg['gpu_percent']:g}%, priority {cfg['priority']}"
          f"  (edit the file while it runs; Ctrl+C stops)", flush=True)
    for p in ps:
        p.start()
    try:
        for p in ps:
            p.join()
    except KeyboardInterrupt:
        print("stopped", flush=True)


if __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "serve":
        import argparse
        ap = argparse.ArgumentParser()
        ap.add_argument("cmd")
        ap.add_argument("--data", default=os.path.expanduser("~/jedi-coop/jumplab/data-max"))
        ap.add_argument("--port", type=int, default=8793)
        ap.add_argument("--first-seed", type=int, default=100001)
        a = ap.parse_args()
        serve(os.path.expanduser(a.data), a.port, a.first_seed)
    elif len(sys.argv) >= 3 and sys.argv[1] == "work":
        import argparse
        ap = argparse.ArgumentParser()
        ap.add_argument("cmd")
        ap.add_argument("url")
        ap.add_argument("--procs", type=int, default=None, help="CPU worker processes at 100%% (default: cores - 1)")
        ap.add_argument("--gpus", type=int, default=None, help="GPU worker processes at 100%% (default: 3 per GPU)")
        ap.add_argument("--cpu", type=float, default=None, help="CPU share in %% (saved in farm_settings.json)")
        ap.add_argument("--gpu", type=float, default=None, help="GPU share in %% (saved in farm_settings.json)")
        ap.add_argument("--priority", choices=["low", "below_normal", "normal", "high"], default=None)
        a = ap.parse_args()
        work(a.url, a.procs, a.gpus, a.cpu, a.gpu, a.priority)
    else:
        print(__doc__)
