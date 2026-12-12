"""Jump lab farm: other computers make teacher data for the Mac.

On the Mac (coordinator):  python3.11 farm.py serve --data ~/jedi-coop/jumplab/data-max [--port 8793] [--first-seed 100001]
On another computer (needs Python 3.10+ with numpy and torch):
    curl -o farm.py http://<mac>:8793/farm.py
    python farm.py work http://<mac>:8793
The worker downloads sim.py from the coordinator (same code), asks for batches of level seeds, simulates them (CUDA GPU
if there is one, else all CPU cores) and sends the features + labels back. The coordinator writes them as
train-farm-NNN.npz next to the Mac's own shards, where train.py picks them up.
"""
import hashlib, io, json, os, socket, subprocess, sys, threading, time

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

TRAIN_DATA = __import__("re").compile(r"^(train[\w-]*|val[\w-]*)\.npz$")
TRAIN_RUN_IN = __import__("re").compile(r"^(showcase|tries)-\d+\.json$")
TRAIN_RUN_OUT = __import__("re").compile(r"^(progress\.json|epoch-\d{3}\.json|model\.pt|best\.pt|ckpt-\d{3}\.pt|(showcase|tries)-\d+\.json|train\.log)$")


GAME_BLOCK = 48          # candidates per game-level job
GAME_FLUSH = 20000       # rows per train-game-<map>-NNN.npz


def serve(data, port, first_seed, run=None, game_maps=(), val_maps=()):
    """game_maps: real levels to make training data from; val_maps: real levels kept for validation only (their rows
    go to val-game-<map>-NNN.npz, made first). With any game level given, the farm makes game data only."""
    game_maps = tuple(val_maps) + tuple(m for m in game_maps if m not in val_maps)
    from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
    import numpy as np
    here = os.path.dirname(os.path.abspath(__file__))
    lock = threading.Lock()
    hb, want, local = {}, {}, {"gpuUtil": None}
    runs = [os.path.expanduser(p) for p in ("~/jedi-coop/jumplab/proto-run", "~/jedi-coop/jumplab/data-max", "~/jedi-coop/jumplab/proto-run-max")]

    def mac_gpu_sampler():                     # this Mac's GPU use (ioreg), every 2 s
        while True:
            try:
                out = subprocess.run(["ioreg", "-r", "-d", "1", "-c", "IOAccelerator"], capture_output=True, text=True, timeout=5).stdout
                i = out.find('"Device Utilization %"=')
                local["gpuUtil"] = int(out[i + 23:].split(",")[0].split("}")[0]) if i >= 0 else None
            except Exception:
                local["gpuUtil"] = None
            time.sleep(2)
    def mac_jobs_sampler():                    # this Mac's CPU use per job (ps), every 3 s
        ncpu = os.cpu_count() or 1
        kinds = (("gen.py", "making training data"), ("train.py", "training"), ("farm.py work", "farm worker"),
                 ("farm.py serve", "farm coordinator"), ("serve.py", "3D view server"), ("openjo_sp", "game / bots"),
                 ("supervisor.py", "bot supervisor"), ("dashboard.py", "bot dashboard"))
        while True:
            try:
                out = subprocess.run(["ps", "-Ao", "pid=,ppid=,pcpu=,command="], capture_output=True, text=True, timeout=5).stdout
                procs = {}
                for line in out.splitlines():
                    f = line.split(None, 3)
                    if len(f) == 4:
                        procs[int(f[0])] = (int(f[1]), float(f[2]), f[3])
                total = sum(v[1] for v in procs.values())

                def job_of(pid, depth=0):
                    if pid not in procs or depth > 6:
                        return None
                    cmd = procs[pid][2]
                    for key, name in kinds:
                        if key in cmd and "multiprocessing" not in cmd:
                            return name
                    return job_of(procs[pid][0], depth + 1)
                jobs = {}
                for pid, (pp, cpu, cmd) in procs.items():
                    name = job_of(pid)
                    if name:
                        j = jobs.setdefault(name, {"cpu": 0.0, "procs": 0})
                        j["cpu"] += cpu
                        j["procs"] += 1
                for j in jobs.values():
                    j["cpu"] = round(j["cpu"] / ncpu, 1)         # share of the whole machine
                local["cpuUtil"] = round(min(100.0, total / ncpu), 1)
                local["cpuCount"] = ncpu
                local["jobs"] = jobs
            except Exception:
                pass
            time.sleep(3)
    if sys.platform == "darwin":
        threading.Thread(target=mac_gpu_sampler, daemon=True).start()
        threading.Thread(target=mac_jobs_sampler, daemon=True).start()
    st = {"next": first_seed, "out": {}, "X": [], "Y": [], "S": [], "pending": 0, "levels": 0, "records": 0, "hosts": {},
          "shard": len([f for f in os.listdir(data) if f.startswith("train-farm-")]), "started": time.time()}
    for f in os.listdir(data):
        if f.startswith("train-farm-") and f.endswith(".npz") and ".tmp" not in f:
            st["next"] = max(st["next"], int(np.load(os.path.join(data, f))["seed"].max()) + 1)

    games = {}               # map -> {"blob", "total", "next", "done": set of block starts, "X", "Y", "S", "rows", "shard"}

    def game_done_path(m, key=None):
        """the finished blocks of a map, per candidate list: blocks are positions in that list, so a changed list
        (new candidate rules) must not reuse them"""
        key = key if key is not None else games[m]["key"]
        return os.path.join(data, f"game-{m}-{key:08x}-done.json")

    def prepare_games():
        import pickle, random as _r, zlib
        sys.path.insert(0, here)
        import gamesim
        for m in game_maps:
            try:
                t0 = time.time()
                level = gamesim.load_game_level(m)
                P, C = gamesim.game_candidates(level, _r.Random(zlib.crc32(m.encode())))
                # without the caches a worker rebuilds (torch tensors, the piece atlas, a second candidate list):
                # 384 MB -> ~11 MB compressed on kejim_post. Kept on disk, not in memory (45 maps)
                slim = {k: v for k, v in level.items() if k not in ("_t", "atlas", "cands")}
                blob_path = os.path.join(data, f"gamelevel-{m}.pkl.z")
                with open(blob_path + ".tmp", "wb") as f:
                    f.write(zlib.compress(pickle.dumps({"map": m, "level": slim, "P": P, "C": C}, protocol=4), 6))
                os.replace(blob_path + ".tmp", blob_path)
                blob = blob_path
                del level, slim
                key = zlib.crc32(json.dumps([[c["from"], c["to"], [round(v, 1) for v in c["takeoff"]], [round(v, 1) for v in c["aim"]]]
                                             for c in C]).encode())
                try:
                    with open(game_done_path(m, key)) as f:
                        done = set(json.load(f))
                except Exception:
                    done = set()
                shard = len([f for f in os.listdir(data) if f.startswith(f"train-game-{m}-") or f.startswith(f"val-game-{m}-")])
                with lock:
                    games[m] = {"blob": blob, "key": key, "v": int(time.time()), "total": len(C), "next": 0, "done": done, "X": [], "Y": [], "S": [],
                                "rows": 0, "shard": shard, "records": 0}
                print(f"game level {m}: {len(P)} pieces, {len(C)} candidates, {len(done) * GAME_BLOCK} done "
                      f"({time.time() - t0:.0f} s)", flush=True)
            except Exception as e:
                import traceback
                traceback.print_exc()
                print(f"game level {m}: not available ({e})", flush=True)
    if game_maps:
        threading.Thread(target=prepare_games, daemon=True).start()

    def game_flush(m, force=False):
        g = games[m]
        if not g["X"] or (g["rows"] < GAME_FLUSH and not force):
            return
        kind = "val" if m in val_maps else "train"
        path = os.path.join(data, f"{kind}-game-{m}-{g['shard']:03d}.npz")
        np.savez_compressed(path + ".tmp.npz", X=np.concatenate(g["X"]), Y=np.concatenate(g["Y"]), seed=np.concatenate(g["S"]))
        os.replace(path + ".tmp.npz", path)
        print(f"wrote {path}", flush=True)
        g["shard"] += 1
        g["X"], g["Y"], g["S"], g["rows"] = [], [], [], 0
        with open(game_done_path(m), "w") as f:
            json.dump(sorted(g["done"]), f)

    def next_game_job(now, host):
        """a block of a game level's candidates not done and not out (game levels go first)"""
        for m, g in games.items():
            out = {v[0]["cands"][0] for v in st["out"].values() if v[0].get("game") == m}
            while g["next"] < g["total"] and (g["next"] in g["done"] or g["next"] in out):
                g["next"] += GAME_BLOCK
            if g["next"] < g["total"]:
                a = g["next"]
                g["next"] += GAME_BLOCK
                payload = {"game": m, "v": g["v"], "cands": [a, min(a + GAME_BLOCK, g["total"])]}
                j = f"g:{m}:{a}"
                st["out"][j] = (payload, now, host)
                return j, payload
        return None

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
                     "lastSeen": round(now - v["last"]), "device": v["device"], "procs": v["procs"], "jobsByDevice": v.get("devices", {}),
                     "cands": v.get("cands", 0), "candsPerSec": round(v.get("cands", 0) / max(1, now - v["first"]), 1)} for h, v in st["hosts"].items()}
        for h, v in hosts.items():
            v["devRate"] = {d: round(n / max(1, now - st["hosts"][h]["first"]), 2) for d, n in st["hosts"][h].get("devLevels", {}).items()}
            v["heartbeat"] = hb.get(h)
            v["want"] = want.get(h)
            v["online"] = (now - hb[h]["time"] < 20) if h in hb else (now - st["hosts"][h]["last"] < 60)
        mac = {"gpuUtil": local["gpuUtil"], "cpuUtil": local.get("cpuUtil"), "cpuCount": local.get("cpuCount"),
               "jobs": local.get("jobs", {}), "gen": {}, "train": {}}
        for r in runs:
            for name, key in (("gen-progress.json", "gen"), ("progress.json", "train")):
                try:
                    with open(os.path.join(r, name)) as f:
                        d = json.load(f)
                    mac[key][os.path.basename(r)] = {k: d.get(k) for k in ("percent", "levels", "of", "records", "etaSec", "out", "status", "epochs", "lastEpoch", "time")}
                except Exception:
                    pass
        p = {"levels": st["levels"], "records": st["records"], "inFlight": len(st["out"]), "hosts": hosts, "time": now,
             "shards": st["shard"], "started": st["started"], "mac": mac,
             "games": {m: {"total": g["total"], "done": len(g["done"]) * GAME_BLOCK, "records": g["records"],
                           "out": sum(1 for v in st["out"].values() if v[0].get("game") == m) * GAME_BLOCK} for m, g in games.items()},
             "trainer": dict(st["trainer"], ago=round(now - st["trainer"]["last"])) if st.get("trainer") else None}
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
            if path == "/farm.py" or path[1:] in CODE_FILES:
                f = os.path.join(here, path[1:])
                if not os.path.exists(f):
                    return self.send(404, {"error": "no such file"})
                return self.send(200, open(f, "rb").read(), "text/x-python")
            if path.startswith("/gamelevel/"):           # a game level's geometry and candidates (pickled; the LAN's own coordinator)
                name = path[len("/gamelevel/"):]
                g = games.get(name)
                if not g or not g.get("blob"):
                    return self.send(404, {"error": "not ready"})
                with open(g["blob"], "rb") as f:
                    return self.send(200, f.read(), "application/octet-stream")
            if path in ("/", "/farm"):
                return self.send(200, open(os.path.join(here, "viewer", "farm.html"), "rb").read(), "text/html; charset=utf-8")
            if path == "/version":
                return self.send(200, {"version": code_version(here)})
            if path == "/train.py":
                return self.send(200, open(os.path.join(here, "train.py"), "rb").read(), "text/x-python")
            if path == "/trainfiles":                # what a remote trainer needs: the data files and the showcase
                files = [{"name": f, "size": os.path.getsize(os.path.join(data, f)), "kind": "data"}
                         for f in sorted(os.listdir(data)) if TRAIN_DATA.match(f)]
                if run:
                    files += [{"name": f, "size": os.path.getsize(os.path.join(run, f)), "kind": "run"}
                              for f in sorted(os.listdir(run)) if TRAIN_RUN_IN.match(f)]
                return self.send(200, {"files": files})
            if path.startswith("/data/") and TRAIN_DATA.match(path[6:]):
                f = os.path.join(data, path[6:])
                if os.path.exists(f):
                    return self.send(200, open(f, "rb").read(), "application/octet-stream")
            if path.startswith("/runfile/") and run and TRAIN_RUN_IN.match(path[9:]):
                f = os.path.join(run, path[9:])
                if os.path.exists(f):
                    return self.send(200, open(f, "rb").read(), "application/json")
            if path == "/job":
                n = max(1, min(32, int(args.get("n", CHUNK_CPU))))
                host = args.get("host", self.client_address[0])
                with lock:
                    now = time.time()
                    stale = [j for j, (s, t, h) in st["out"].items() if now - t > REISSUE_S]
                    if stale:
                        j = stale[0]
                        payload = st["out"][j][0]
                        st["out"][j] = (payload, now, host)
                    else:
                        got = next_game_job(now, host)
                        if got:
                            j, payload = got
                        elif game_maps:              # game data only: nothing to hand out right now
                            return self.send(200, {"wait": 20, "job": ""})
                        else:
                            seeds = list(range(st["next"], st["next"] + n))
                            st["next"] += n
                            j = f"{seeds[0]}-{seeds[-1]}"
                            payload = {"seeds": seeds}
                            st["out"][j] = (payload, now, host)
                    hv = st["hosts"].setdefault(host, {"levels": 0, "first": now, "last": now, "device": args.get("device", "?"), "procs": args.get("procs", "?")})
                    hv["last"] = now
                    dv = hv.setdefault("devices", {})
                    dv[args.get("device", "?")] = dv.get(args.get("device", "?"), 0) + 1
                return self.send(200, dict(payload, job=j))
            if path == "/status":
                with lock:
                    progress()
                return self.send(200, json.load(open(os.path.join(data, "farm-progress.json"))))
            return self.send(404, {"error": "no such path"})

        def do_POST(self):
            path, _, q = self.path.partition("?")
            args = dict(kv.split("=", 1) for kv in q.split("&") if "=" in kv)
            body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
            if path == "/heartbeat":                 # a worker's state; it gets back the settings wanted for it
                host = args.get("host", self.client_address[0])
                try:
                    d = json.loads(body)
                except Exception:
                    return self.send(400, {"error": "bad json"})
                d["time"] = time.time()
                with lock:
                    hb[host] = d
                    w = want.get(host)
                return self.send(200, {"settings": w, "version": code_version(here)})
            if path == "/settings":                  # the dashboard sets a computer's CPU/GPU share and priority
                host = args.get("host", "")
                try:
                    d = json.loads(body)
                    cur = dict((hb.get(host) or {}).get("settings") or DEFAULT_SETTINGS)
                    cur.update(want.get(host) or {})
                    for k in ("cpu_percent", "gpu_percent"):
                        if k in d:
                            cur[k] = max(0, min(100, float(d[k])))
                    if d.get("priority") in ("low", "below_normal", "normal", "high"):
                        cur["priority"] = d["priority"]
                except Exception as e:
                    return self.send(400, {"error": str(e)})
                with lock:
                    want[host] = cur
                return self.send(200, {"ok": True, "settings": cur})
            if path == "/trainout":                  # a remote trainer's files, into the run folder the 3D view shows
                name, session, host = args.get("name", ""), args.get("session", ""), args.get("host", "?")
                if not run or not TRAIN_RUN_OUT.match(name):
                    return self.send(400, {"error": "not a training file"})
                marker = os.path.join(run, ".remote-trainer")
                try:
                    with open(marker) as f:
                        known = f.read().strip()
                except OSError:
                    known = ""
                if known != f"{host} {session}":         # a new remote training: it replaces what ran here
                    subprocess.run(["pkill", "-f", f"train.py --run {run}"], capture_output=True)
                    for f in os.listdir(run):
                        if f.startswith("epoch-") and f.endswith(".json"):
                            os.remove(os.path.join(run, f))
                    with open(marker, "w") as f:
                        f.write(f"{host} {session}")
                    print(f"remote training from {host} (session {session}) replaces the local one in {run}", flush=True)
                tmp = os.path.join(run, f".{name}.part")
                with open(tmp, "wb") as f:
                    f.write(body)
                os.replace(tmp, os.path.join(run, name))
                with lock:
                    st["trainer"] = {"host": host, "session": session, "last": time.time()}
                return self.send(200, {"ok": True})
            if path != "/result":
                return self.send(404, {"error": "no such path"})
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
                if job[0].get("game"):
                    m, (a, b) = job[0]["game"], job[0]["cands"]
                    g = games[m]
                    g["X"].append(X); g["Y"].append(Y); g["S"].append(S)
                    g["rows"] += len(X)
                    g["records"] += len(X)
                    g["done"].add(a)
                    st["records"] += len(X)
                    finished = len(g["done"]) >= -(-g["total"] // GAME_BLOCK)
                    hv = st["hosts"].setdefault(host, {"levels": 0, "first": time.time(), "last": time.time(), "device": "?", "procs": "?"})
                    hv["last"] = time.time()
                    hv["cands"] = hv.get("cands", 0) + (b - a)
                    dl = hv.setdefault("devCands", {})
                    dl[args.get("device", "?")] = dl.get(args.get("device", "?"), 0) + (b - a)
                    game_flush(m, force=finished)         # a finished map's last rows go to disk at once
                    progress()
                    return self.send(200, {"ok": True})
                st["X"].append(X); st["Y"].append(Y); st["S"].append(S)
                nl = len(job[0]["seeds"])
                st["levels"] += nl
                st["pending"] += nl
                st["records"] += len(X)
                hv = st["hosts"].setdefault(host, {"levels": 0, "first": time.time(), "last": time.time(), "device": "?", "procs": "?"})
                hv["levels"] += nl
                hv["last"] = time.time()
                dl = hv.setdefault("devLevels", {})
                dl[args.get("device", "?")] = dl.get(args.get("device", "?"), 0) + nl
                flush()
                progress()
            return self.send(200, {"ok": True})

    srv = ThreadingHTTPServer(("0.0.0.0", port), H)
    ips = sorted({a[4][0] for a in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)} | {lan_ip()})
    print(f"farm coordinator on port {port}, data {data}, seeds from {first_seed}", flush=True)
    for ip in ips:
        print(f"  on another computer:  curl -o farm.py http://{ip}:{port}/farm.py  &&  python farm.py work http://{ip}:{port}", flush=True)
        print(f"  dashboard:            http://{ip}:{port}/", flush=True)
    try:
        srv.serve_forever()
    finally:
        with lock:
            flush(force=True)
            for m in games:
                game_flush(m, force=True)


CODE_FILES = ("sim.py", "gamesim.py", "gamelevel.py")     # downloaded by workers next to farm.py's own copy


def code_version(here):
    return code_version_of(os.path.join(here, "farm.py"), here)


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


_GAMES = {}


def _game(url, job, code_dir):
    """a game level's geometry and candidates, downloaded once per coordinator run and kept (two maps at most)"""
    import pickle
    import urllib.request
    import zlib
    import gamesim
    m = job["game"]
    m_key = f"{m}-{job.get('v', 0)}"           # a new coordinator run may have rebuilt the level
    if m_key not in _GAMES:
        while len(_GAMES) >= 2:                 # the farm goes map by map: keep the last two in memory
            _GAMES.pop(next(iter(_GAMES)))
        cache = os.path.join(code_dir, f"gamelevel-{m_key}.pkl.z")
        if not os.path.exists(cache):
            body = urllib.request.urlopen(f"{url}/gamelevel/{m}", timeout=600).read()
            with open(cache + f".{os.getpid()}", "wb") as f:
                f.write(body)
            os.replace(cache + f".{os.getpid()}", cache)
        with open(cache, "rb") as f:
            g = pickle.loads(zlib.decompress(f.read()))
        g["level"]["atlas"] = gamesim.atlas(g["P"])     # left out of the download (rebuilt in ~0.01 s)
        _GAMES[m_key] = g
    return _GAMES[m_key]


def game_batch(url, jobs, device_name, code_dir):
    """blocks of one game level's candidates: the teacher's labels as training rows, one (X, Y, S) per job.
    The brush sim is launch-bound on Apple GPUs (CPU is faster there); on CUDA a batch of blocks runs on the GPU."""
    import torch
    import gamesim
    import sim
    g = _game(url, jobs[0], code_dir)
    idx = [i for j in jobs for i in range(*j["cands"])]
    cuda = device_name.startswith("cuda")
    lab = None
    if cuda:
        try:
            lab = gamesim.teach_game(g["level"], idx, torch.device(device_name), C=g["C"], chunk_rows=120000)
        except Exception as e:
            print(f"{device_name}: labelling on the GPU failed ({e}); this batch on the CPU", flush=True)
    if lab is None:
        lab = gamesim.teach_game(g["level"], idx, torch.device("cpu"), C=g["C"])
    out = []
    for j in jobs:
        a, b = j["cands"]
        X, Y = [], []
        for ci, L, bb in lab:
            if a <= ci < b:
                X.append(sim.features(g["C"][ci], L))
                Y.append([1.0, bb["holdMs"], bb["speed"], bb["margin"], bb["yaw"], bb["turnMs"]] if bb else [0.0] * 6)
        out.append((X, Y, [a] * len(X)))
    return out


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
    carry = None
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
            if carry:                               # a job fetched while batching, of another map: do it now
                job, carry = carry, None
            else:
                job = json.load(urllib.request.urlopen(f"{url}/job?n={chunk}&host={host}&device={device_name}&procs={procs}", timeout=30))
            if job.get("wait"):
                time.sleep(job["wait"])
                continue
            if job.get("game"):
                t0 = time.time()
                jobs = [job]
                while device_name.startswith("cuda") and len(jobs) < 6:     # a bigger batch keeps the GPU busy
                    more = json.load(urllib.request.urlopen(f"{url}/job?n={chunk}&host={host}&device={device_name}&procs={procs}", timeout=30))
                    if more.get("game") != job["game"] or more.get("v") != job.get("v"):
                        if more.get("job"):
                            carry = more
                        break
                    jobs.append(more)
                results = game_batch(url, jobs, device_name, sim_dir)
                took = time.time() - t0
                for jb, (X, Y, S) in zip(jobs, results):
                    buf = io.BytesIO()
                    np.savez_compressed(buf, X=np.array(X, np.float32).reshape(-1, 24), Y=np.array(Y, np.float32).reshape(-1, 6),
                                        seed=np.array(S, np.int32))
                    for attempt in range(30):
                        try:
                            req = urllib.request.Request(f"{url}/result?job={jb['job']}&host={host}&device={device_name}", data=buf.getvalue(), method="POST")
                            urllib.request.urlopen(req, timeout=60).read()
                            break
                        except Exception as e:
                            print(f"[{idx}] upload failed ({e}); retrying", flush=True)
                            time.sleep(10)
                print(f"[{idx}] {device_name}: {job['game']} {len(jobs)} blocks from {jobs[0]['cands'][0]} done, "
                      f"{sum(b_[1] - b_[0] for b_ in (j_['cands'] for j_ in jobs))} candidates, {took:.1f} s", flush=True)
                if duty < 1.0:
                    time.sleep(min(120.0, took * (1.0 / max(duty, 0.05) - 1.0)))
                continue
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
                req = urllib.request.Request(f"{url}/result?job={job['job']}&host={host}&device={device_name}", data=buf.getvalue(), method="POST")
                urllib.request.urlopen(req, timeout=60).read()
                break
            except Exception as e:
                print(f"[{idx}] upload failed ({e}); retrying", flush=True)
                time.sleep(10)
        took = time.time() - t0
        print(f"[{idx}] {device_name}: levels {job['job']} done, {len(X)} jumps, {took:.1f} s", flush=True)
        if duty < 1.0:                          # rest between batches: busy about `duty` of the time
            time.sleep(min(120.0, took * (1.0 / max(duty, 0.05) - 1.0)))


def code_version_of(farm_path, code_dir):
    h = hashlib.sha1()
    for p in [farm_path] + [os.path.join(code_dir, n) for n in CODE_FILES]:
        if os.path.exists(p):
            with open(p, "rb") as f:
                h.update(f.read())
    return h.hexdigest()[:12]


def nvidia_stats():
    """per GPU: utilization %, memory used / total MiB, temperature (nvidia-smi, which comes with the NVIDIA driver)"""
    try:
        out = subprocess.run(["nvidia-smi", "--query-gpu=name,utilization.gpu,memory.used,memory.total,temperature.gpu,power.draw",
                              "--format=csv,noheader,nounits"], capture_output=True, text=True, timeout=5).stdout
        gpus = []
        for line in out.strip().splitlines():
            f = [x.strip() for x in line.split(",")]
            num = lambda v: float(v) if v.replace(".", "", 1).isdigit() else None
            gpus.append({"name": f[0], "util": num(f[1]), "memUsed": num(f[2]), "memTotal": num(f[3]), "temp": num(f[4]), "power": num(f[5])})
        return gpus
    except Exception:
        return []


_cpu_last = {}


def cpu_util():
    """the whole computer's CPU use in % since the last call (Windows: GetSystemTimes; elsewhere: load / cores)"""
    try:
        if os.name == "nt":
            import ctypes
            idle, kern, user = (ctypes.c_ulonglong(), ctypes.c_ulonglong(), ctypes.c_ulonglong())
            ctypes.windll.kernel32.GetSystemTimes(ctypes.byref(idle), ctypes.byref(kern), ctypes.byref(user))
            now = (idle.value, kern.value + user.value)           # kernel time includes idle
            last = _cpu_last.get("t")
            _cpu_last["t"] = now
            if not last or now[1] == last[1]:
                return None
            return round(100.0 * (1 - (now[0] - last[0]) / (now[1] - last[1])), 1)
        return round(min(100.0, 100.0 * os.getloadavg()[0] / (os.cpu_count() or 1)), 1)
    except Exception:
        return None


UPDATING = {"on": False}
CHILDREN = []          # the trainer's train.py: stopped too when the code updates


def heartbeat(url, host, info, ps):
    """every 3 s: tell the coordinator how this computer is doing; take the settings it wants; update when the code changes"""
    import urllib.request
    while True:
        try:
            cfg = read_settings()
            body = dict(info, settings=cfg, gpus=nvidia_stats(), cpuUtil=cpu_util(), alive=sum(1 for p in ps if p.is_alive()))
            req = urllib.request.Request(f"{url}/heartbeat?host={host}", data=json.dumps(body).encode(), method="POST",
                                         headers={"Content-Type": "application/json"})
            r = json.load(urllib.request.urlopen(req, timeout=10))
            w = r.get("settings")
            if w and any(w.get(k) != cfg.get(k) for k in DEFAULT_SETTINGS):
                cfg.update({k: w[k] for k in DEFAULT_SETTINGS if k in w})
                with open(settings_path(), "w") as f:
                    json.dump(cfg, f, indent=2)
                print(f"settings from the dashboard: CPU {cfg['cpu_percent']:g}%, GPU {cfg['gpu_percent']:g}%, priority {cfg['priority']}", flush=True)
            if r.get("version") and r["version"] != info["version"]:
                print("new code on the coordinator: updating and restarting", flush=True)
                new = urllib.request.urlopen(f"{url}/farm.py", timeout=30).read()
                with open(os.path.abspath(__file__), "wb") as f:
                    f.write(new)
                UPDATING["on"] = True
                for p in ps:
                    p.terminate()
                for c in CHILDREN:
                    try:
                        c.terminate()
                    except Exception:
                        pass
                if os.name == "nt":
                    os._exit(subprocess.call([sys.executable, os.path.abspath(__file__)] + sys.argv[1:]))
                os.execv(sys.executable, [sys.executable, os.path.abspath(__file__)] + sys.argv[1:])
        except Exception as e:
            print(f"heartbeat: {type(e).__name__}: {e}", flush=True)
        time.sleep(3)


def train_remote(url, epochs=30, batch=8192):
    """trains the jump model on this computer's GPU from the coordinator's data; its progress goes back to the
    coordinator's run folder (the 3D view). New data files come down while it trains (train.py --grow)."""
    import urllib.request
    host = socket.gethostname()
    base = os.path.join(os.path.dirname(os.path.abspath(__file__)), "farm_train")
    code, data, run = (os.path.join(base, d) for d in ("code", "data", "run"))
    for d in (code, data, run):
        os.makedirs(d, exist_ok=True)
    for f in os.listdir(run):                       # a fresh run: nothing from an earlier one goes up
        if f.startswith(("epoch-", "ckpt-")) or f in ("progress.json", "model.pt", "best.pt"):
            os.remove(os.path.join(run, f))
    session = str(int(time.time()))
    get = lambda path, timeout=120: urllib.request.urlopen(f"{url}{path}", timeout=timeout).read()
    for name in ("sim.py", "train.py"):
        with open(os.path.join(code, name), "wb") as f:
            f.write(get(f"/{name}"))

    def sync_down():
        n = 0
        files = json.loads(get("/trainfiles"))["files"]
        names = {e["name"] for e in files if e["kind"] == "data"}
        for f in os.listdir(data):                  # data from an earlier farm (e.g. box levels) must not mix in
            if TRAIN_DATA.match(f) and f not in names:
                os.remove(os.path.join(data, f))
        for e in files:
            if e["kind"] != "data":
                continue                            # the showcase is made here, with this sim.py, and sent up
            dest = os.path.join(data, e["name"])
            if os.path.exists(dest) and os.path.getsize(dest) == e["size"]:
                continue
            body = get(("/data/" if e["kind"] == "data" else "/runfile/") + e["name"], 600)
            with open(dest + ".part", "wb") as f:
                f.write(body)
            os.replace(dest + ".part", dest)
            n += 1
        return n
    print(f"trainer: downloading the training data from {url}", flush=True)
    while True:                                     # train.py needs some training and some validation data
        print(f"trainer: {sync_down()} files", flush=True)
        have = os.listdir(data)
        if any(f.startswith("train") for f in have) and any(f.startswith("val") for f in have):
            break
        print("trainer: waiting for training and validation data", flush=True)
        time.sleep(60)
    log = open(os.path.join(base, "train.log"), "w")
    proc = subprocess.Popen([sys.executable, "train.py", "--run", run, "--data", data, "--epochs", str(epochs),
                             "--batch", str(batch), "--grow"], cwd=code, stdout=log, stderr=subprocess.STDOUT)
    CHILDREN.append(proc)
    print(f"trainer: training started ({epochs} epochs; log {os.path.join(base, 'train.log')})", flush=True)
    sent = {}
    last_down = time.time()
    while True:
        done = proc.poll() is not None
        log.flush()
        for name in sorted(os.listdir(run)) + ["../train.log"]:
            path = os.path.normpath(os.path.join(run, name))
            name = os.path.basename(path)
            if not TRAIN_RUN_OUT.match(name) or not os.path.exists(path):
                continue
            m = os.path.getmtime(path)
            if sent.get(name) == m:
                continue
            try:
                with open(path, "rb") as f:
                    body = f.read()
                req = urllib.request.Request(f"{url}/trainout?name={name}&host={host}&session={session}", data=body, method="POST")
                urllib.request.urlopen(req, timeout=120).read()
                sent[name] = m
            except Exception as e:
                print(f"trainer: upload of {name} failed ({e})", flush=True)
        if done:
            print(f"trainer: training ended (exit {proc.returncode})", flush=True)
            return
        if time.time() - last_down > 60:
            try:
                n = sync_down()
                if n:
                    print(f"trainer: {n} new data files", flush=True)
            except Exception as e:
                print(f"trainer: data sync failed ({e})", flush=True)
            last_down = time.time()
        time.sleep(5)


def work(url, procs=None, gpus=None, cpu=None, gpu=None, priority=None, train=False, epochs=30):
    for k in ("OMP_NUM_THREADS", "MKL_NUM_THREADS", "OPENBLAS_NUM_THREADS", "NUMEXPR_NUM_THREADS", "VECLIB_MAXIMUM_THREADS"):
        os.environ.setdefault(k, "1")             # one thread per worker process: the workers are the parallelism
    import multiprocessing as mp
    import tempfile, urllib.request
    url = url.rstrip("/")
    sim_dir = tempfile.mkdtemp(prefix="jumplab-")
    for name in CODE_FILES[1:]:
        try:
            body = urllib.request.urlopen(f"{url}/{name}", timeout=60).read()
            with open(os.path.join(sim_dir, name), "wb") as f:
                f.write(body)
        except Exception:
            pass                                    # (an older coordinator without game levels)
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
    mps = not cuda and torch.backends.mps.is_available()
    ngpu = gpus if gpus is not None else (MAX_GPU_WORKERS * torch.cuda.device_count() if cuda else MAX_GPU_WORKERS if mps else 0)
    ncpu_workers = procs if procs is not None else max(1, ncpu - 1)
    plan = [(f"cuda:{i % torch.cuda.device_count()}", CHUNK_GPU) for i in range(ngpu)] if cuda else \
        [("mps", CHUNK_GPU)] * ngpu if mps else []
    plan += [("cpu", CHUNK_CPU)] * ncpu_workers
    nproc = len(plan)
    print(f"{host}: {nproc} workers ({sum(1 for p in plan if p[0] != 'cpu')} on GPU"
          f"{' ' + torch.cuda.get_device_name(0) if cuda else ''}, the rest on CPU) -> {url}", flush=True)
    kinds = [d != "cpu" for d, c in plan]
    slot_of = [sum(1 for k in kinds[:i] if k == kinds[i]) for i in range(len(plan))]
    slots = {True: sum(kinds), False: len(kinds) - sum(kinds)}
    ps = [mp.Process(target=worker_loop, args=(url, i, d, c, host, sim_dir, nproc, slot_of[i], slots[kinds[i]]), daemon=True)
          for i, (d, c) in enumerate(plan)]
    my_version = code_version_of(os.path.abspath(__file__), sim_dir)
    info = {"cuda": cuda, "gpuNames": [torch.cuda.get_device_name(i) for i in range(torch.cuda.device_count())] if cuda else [],
            "cpuCount": ncpu, "workers": {"gpu": sum(kinds), "cpu": len(kinds) - sum(kinds)}, "torch": torch.__version__,
            "platform": sys.platform, "version": my_version}
    threading.Thread(target=heartbeat, args=(url, host, info, ps), daemon=True).start()
    if train:
        threading.Thread(target=train_remote, args=(url, epochs), daemon=True).start()
    print(f"settings {settings_path()}: CPU {cfg['cpu_percent']:g}%, GPU {cfg['gpu_percent']:g}%, priority {cfg['priority']}"
          f"  (edit the file while it runs; Ctrl+C stops)", flush=True)
    for p in ps:
        p.start()
    try:
        for p in ps:
            p.join()
        while UPDATING["on"]:                       # the heartbeat thread runs the updated code
            time.sleep(1)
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
        ap.add_argument("--run", default=os.path.expanduser("~/jedi-coop/jumplab/proto-run-max"),
                        help="where a remote trainer's progress goes (the 3D view's run folder)")
        ap.add_argument("--game", default="", help="game levels to make data from, comma separated (e.g. kejim_post)")
        ap.add_argument("--val-game", default="", help="game levels for validation only, comma separated")
        a = ap.parse_args()
        serve(os.path.expanduser(a.data), a.port, a.first_seed, os.path.expanduser(a.run),
              tuple(m for m in a.game.split(",") if m), tuple(m for m in a.val_game.split(",") if m))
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
        ap.add_argument("--train", action="store_true", help="also train the model on this computer's GPU")
        ap.add_argument("--epochs", type=int, default=30)
        a = ap.parse_args()
        work(a.url, a.procs, a.gpus, a.cpu, a.gpu, a.priority, a.train, a.epochs)
    elif len(sys.argv) >= 3 and sys.argv[1] == "train":
        import argparse
        ap = argparse.ArgumentParser()
        ap.add_argument("cmd")
        ap.add_argument("url")
        ap.add_argument("--epochs", type=int, default=30)
        a = ap.parse_args()
        train_remote(a.url, a.epochs)
    else:
        print(__doc__)
