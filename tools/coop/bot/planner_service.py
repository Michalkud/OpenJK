#!/usr/bin/env python3
"""The level planner's model (planner.py) as a small local service, next to SemIf (8778, untouched).

Run it with the SemIf environment's Python (MLX, mlx_lm):
  HF_HOME=~/jedi-coop/tools/semif/hf ~/jedi-coop/tools/semif/.venv/bin/python tools/bot/planner_service.py
  BOT_PLANNER_MODEL=mlx-community/Qwen3.8-27B-4bit ... planner_service.py  # the 27B: needs about 16.5 GB free

The default is Qwen3.5-9B at 4 bits (peak about 6.5 GB). Before loading it checks `memory_pressure` and vm_stat:
when free plus inactive memory is below what the model needs (weights on disk + 0.75 GB for the prompt) it tries the
fallback (BOT_PLANNER_FALLBACK, the 9B), and when nothing fits it exits (2), unless --force. Measured 2026-12-08:
loading the 27B next to the main pair pushed swap up 5 GB in 9 s and stalled a game 3 s, so it is not the default.

POST http://127.0.0.1:8780/plan {"system", "prompt", "prefix_chars", "max_tokens", "temperature", "stream"}
  stream: one JSON line per piece, {"delta": "..."}, then {"done": true, "text", "seconds", "prompt_tokens",
  "cached_tokens", "tokens", "prompt_tps", "generation_tps", "peak_gb", "active_gb"}; without stream only that line.
  prefix_chars: the fixed head of "prompt" (the level's walkthrough). The system prompt plus that head are run once
  per level and kept (prompt cache), so each decision only reads its own part.
GET  /health -> {"ok", "model", "decisions", "active_gb", "peak_gb", "rss_gb"}

Qwen's thinking mode is off (enable_thinking false): the prompt asks for 2-4 spoken sentences before the JSON answer,
which planner.py streams into live.json. One answer at a time; low temperature.
"""
import argparse
import glob
import queue
import json
import os
import re
import resource
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MODEL = os.environ.get("BOT_PLANNER_MODEL", "mlx-community/Qwen3.5-9B-MLX-4bit")
FALLBACK = os.environ.get("BOT_PLANNER_FALLBACK", "mlx-community/Qwen3.5-9B-MLX-4bit")
REVISIONS = {   # pinned: the cache never changes under a running fleet
    "mlx-community/Qwen3.5-9B-MLX-4bit": "938d8919941c6e7efd3c7150eff7fe9d12afa631",
    "mlx-community/Qwen3.8-27B-4bit": "b935172e4bb5dcd0543774a34748fb92422e3027",
    "mlx-community/Qwen3.6-27B-4bit": "c000ac2c2057d94be3fa931000c31723aac53282",
}
jobs = queue.Queue()        # (row, replies): every MLX call runs on the one worker thread that loaded the model
loaded = {"count": 0, "prefixes": []}     # [(tokens, [cache states])]: the last PREFIXES fixed heads, newest last
PREFIXES = 3        # one per level in play: the main pair and a test pair on other maps do not push each other out


def gb(n):
    return round(n / 1024 ** 3, 2)


def memory():
    import mlx.core as mx
    return {"active_gb": gb(mx.get_active_memory()), "peak_gb": gb(mx.get_peak_memory()),
            "rss_gb": gb(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss)}     # macOS: bytes


def free_bytes():
    """(free bytes, RAM, what was seen): the larger of memory_pressure's free percentage of the RAM and vm_stat's free
    plus inactive pages (inactive pages are given back at once when a program asks)."""
    total = int(subprocess.run(["sysctl", "-n", "hw.memsize"], capture_output=True, text=True).stdout)
    out = subprocess.run(["memory_pressure"], capture_output=True, text=True).stdout
    pct = re.search(r"free percentage:\s*(\d+)%", out)
    by_pressure = total * int(pct.group(1)) / 100 if pct else 0
    vm = subprocess.run(["vm_stat"], capture_output=True, text=True).stdout
    page = int(re.search(r"page size of (\d+)", vm).group(1))
    pages = {k.strip(): int(v) for k, v in re.findall(r"^(.+?):\s+(\d+)\.?$", vm, re.M)}
    by_vm = (pages.get("Pages free", 0) + pages.get("Pages inactive", 0) + pages.get("Pages purgeable", 0)) * page
    return max(by_pressure, by_vm), total, {"memory_pressure_free_gb": gb(by_pressure), "free_inactive_gb": gb(by_vm)}


def needed_bytes(path):
    weights = sum(os.path.getsize(f) for f in glob.glob(f"{path}/*.safetensors"))
    return weights + 0.75 * 1024 ** 3       # the weights plus a 3-4k token prompt (measured: 9B peak 6.5 GB on 5.6 GB)


def restore(states):
    from mlx_lm.models.cache import make_prompt_cache
    cache = make_prompt_cache(loaded["model"])
    for c, s in zip(cache, states):
        c.state = s
    return cache


def prefill(tokens):
    """Runs the fixed head through the model once; returns its cache states."""
    import mlx.core as mx
    from mlx_lm.models.cache import make_prompt_cache
    cache = make_prompt_cache(loaded["model"])
    step = 512
    for k in range(0, len(tokens), step):
        loaded["model"](mx.array(tokens[k:k + step])[None], cache=cache)
        mx.eval([c.state for c in cache])
    return [c.state for c in cache]


def generate(row, on_delta):
    from mlx_lm import stream_generate
    from mlx_lm.sample_utils import make_sampler
    tokenizer = loaded["tokenizer"]
    user = row["prompt"]
    messages = [{"role": "system", "content": row.get("system") or ""}, {"role": "user", "content": user}]
    text = tokenizer.apply_chat_template(messages, add_generation_prompt=True, tokenize=False, enable_thinking=False)
    tokens = tokenizer.encode(text, add_special_tokens=False)
    cache, cached = None, 0
    head = int(row.get("prefix_chars") or 0)
    at = text.find(user)
    if head > 0 and at >= 0:
        prefix = tokenizer.encode(text[:at + head], add_special_tokens=False)
        if len(prefix) < len(tokens) and tokens[:len(prefix)] == prefix:
            kept = loaded["prefixes"]
            hit = next((k for k in kept if k[0] == prefix), None)
            if hit:
                kept.remove(hit)
            else:
                hit = (prefix, prefill(prefix))
            kept.append(hit)
            del kept[:-PREFIXES]
            cache, cached = restore(hit[1]), len(prefix)
    temp = float(row.get("temperature", 0.2))
    sampler = make_sampler(temp=temp, top_p=0.9 if temp else 0.0)
    started, out_text, last = time.perf_counter(), "", None
    for piece in stream_generate(loaded["model"], tokenizer, tokens[cached:], max_tokens=int(row.get("max_tokens", 260)),
                                 sampler=sampler, prompt_cache=cache):
        out_text += piece.text
        last = piece
        on_delta(piece.text)
        if "{" in out_text and out_text.rstrip().endswith("}"):
            try:
                json.loads(out_text[out_text.rfind("{", 0, out_text.rfind("}")):].strip())
                break       # the answer object is complete: no more tokens
            except ValueError:
                pass
    out = {"done": True, "text": out_text, "seconds": round(time.perf_counter() - started, 2), "model": MODEL,
           "prompt_tokens": len(tokens), "cached_tokens": cached}
    if last is not None:
        out.update(tokens=last.generation_tokens, prompt_tps=round(last.prompt_tps, 1),
                   generation_tps=round(last.generation_tps, 1))
    out.update(memory())
    return out


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, *args):
        pass

    def send_line(self, data):
        self.wfile.write((json.dumps(data) + "\n").encode())
        self.wfile.flush()

    def do_GET(self):
        body = json.dumps({"ok": True, "model": MODEL, "decisions": loaded["count"], **loaded.get("memory", {})}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        try:
            row = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))))
            stream = bool(row.get("stream"))
            self.send_response(200)
            self.send_header("Content-Type", "application/x-ndjson")
            self.end_headers()
            replies = queue.Queue()
            jobs.put((row, replies))
            while True:
                msg = replies.get()
                if "delta" in msg:
                    if stream:
                        self.send_line(msg)
                    continue
                self.send_line(msg)
                break
        except (BrokenPipeError, ConnectionResetError):
            pass        # the supervisor went away: the answer is dropped
        except Exception as error:  # a bad request must not take the service down
            try:
                self.send_line({"error": f"{type(error).__name__}: {error}"})
            except OSError:
                pass


def worker(path, ready):
    """Loads the model and runs every answer, one after another: MLX's streams belong to the thread that made them
    (a second thread meets "There is no Stream(gpu, N) in current thread")."""
    import mlx.core as mx
    from mlx_lm import load
    try:
        mx.set_cache_limit(512 * 1024 ** 2)     # freed buffers go back to the system, not into MLX's cache
        started = time.perf_counter()
        loaded["model"], loaded["tokenizer"] = load(path)
        mx.eval(loaded["model"].parameters())
        loaded["memory"] = memory()
        print(f"planner model {MODEL} loaded in {time.perf_counter() - started:.0f} s, {loaded['memory']}", flush=True)
    except Exception as error:
        print(f"loading failed: {type(error).__name__}: {error}", flush=True)
        ready.set()
        return
    ready.set()
    while True:
        row, replies = jobs.get()
        try:
            result = generate(row, lambda d: replies.put({"delta": d}))
            loaded["count"] += 1
            loaded["memory"] = memory()
        except Exception as error:      # a bad request must not take the service down
            result = {"error": f"{type(error).__name__}: {error}"}
        replies.put(result)


def main():
    global MODEL
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=8780)
    parser.add_argument("--model", default=MODEL)
    parser.add_argument("--revision", default=None)
    parser.add_argument("--force", action="store_true", help="load even when memory_pressure shows too little free")
    args = parser.parse_args()
    from huggingface_hub import snapshot_download
    path = None
    for name in [args.model] + ([FALLBACK] if FALLBACK != args.model else []):
        try:
            where = snapshot_download(name, revision=(args.revision if name == args.model else None)
                                      or REVISIONS.get(name), local_files_only=True,
                                      allow_patterns=["*.json", "*.safetensors", "*.jinja", "*.txt"])
        except Exception as error:
            print(f"{name}: not in the cache ({type(error).__name__})", flush=True)
            continue
        free, total, seen = free_bytes()
        need = needed_bytes(where)
        print(f"memory: {gb(free)} GB free of {gb(total)} GB {seen}; {name} needs about {gb(need)} GB", flush=True)
        if free >= need or args.force:
            MODEL, path = name, where
            break
        print(f"not loading {name}: too little free memory", flush=True)
    if not path:
        print("no planner model loaded: close apps, or --force", flush=True)
        sys.exit(2)
    ready = threading.Event()
    threading.Thread(target=worker, args=(path, ready), daemon=True).start()
    ready.wait()
    if "model" not in loaded:
        sys.exit(1)
    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    server.daemon_threads = True
    server.serve_forever()


if __name__ == "__main__":
    main()
