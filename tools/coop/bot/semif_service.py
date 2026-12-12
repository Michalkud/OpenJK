#!/usr/bin/env python3
"""SemIf (formerly OpenJev) as a small local service for the bot supervisor.

Run it with the SemIf environment's Python:
  HF_HOME=~/jedi-coop/tools/semif/hf ~/jedi-coop/tools/semif/.venv/bin/python semif_service.py [--bits 4]

POST http://127.0.0.1:8778/decide  {"state": ..., "question": "...", "options": [{"id","description"}, ...]}
  -> {"choice": "<id>", "probabilities": {"<id>": p, ...}, "seconds": 0.12}
GET  /health -> {"ok": true}

The model is loaded once and kept in memory. One decision runs at a time.
"""
import argparse
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from semif_phase1 import mlx_backend

MODEL = "Qwen/Qwen3.5-4B"
REVISION = "851bf6e806efd8d0a36b00ddf55e13ccb7b8cd0a"
lock = threading.Lock()
loaded = {}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, code, data):
        body = json.dumps(data).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.reply(200, {"ok": True, "model": MODEL, "decisions": loaded.get("count", 0)})

    def do_POST(self):
        try:
            row = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))))
            row.setdefault("id", "bot")
            started = time.perf_counter()
            with lock:
                result = mlx_backend.score(loaded["model"], loaded["tokenizer"], row, loaded["metadata"])
                loaded["count"] = loaded.get("count", 0) + 1
            probabilities = dict(zip(result["option_ids"], result["probabilities"]))
            self.reply(200, {"choice": max(probabilities, key=probabilities.get), "probabilities": probabilities,
                             "seconds": round(time.perf_counter() - started, 3)})
        except Exception as error:  # a bad request must not take the service down
            self.reply(400, {"error": str(error)})


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=8778)
    parser.add_argument("--bits", type=int, default=4, choices=(4, 8), help="in-memory quantization, to leave RAM for two games")
    args = parser.parse_args()
    loaded["model"], loaded["tokenizer"], loaded["metadata"] = mlx_backend.load_model(MODEL, REVISION, args.bits)
    print(f"SemIf ready on http://127.0.0.1:{args.port}", flush=True)
    ThreadingHTTPServer(("127.0.0.1", args.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
