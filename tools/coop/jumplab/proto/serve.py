"""The viewer: python3.11 serve.py --run ~/jedi-coop/jumplab/proto-run [--port 8791] -> http://127.0.0.1:8791"""
import argparse, functools, os
from http.server import ThreadingHTTPServer, SimpleHTTPRequestHandler

class H(SimpleHTTPRequestHandler):
    run = None
    def translate_path(self, path):
        path = path.split("?", 1)[0]
        if path.startswith("/data/"):
            return os.path.join(self.run, os.path.basename(path))
        return super().translate_path(path)
    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()
    def log_message(self, *a):
        pass

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", default=os.path.expanduser("~/jedi-coop/jumplab/proto-run"))
    ap.add_argument("--port", type=int, default=8791)
    a = ap.parse_args()
    H.run = os.path.abspath(os.path.expanduser(a.run))
    srv = ThreadingHTTPServer(("127.0.0.1", a.port), functools.partial(H, directory=os.path.join(os.path.dirname(os.path.abspath(__file__)), "viewer")))
    print(f"jump lab viewer: http://127.0.0.1:{a.port}  (run {H.run})", flush=True)
    srv.serve_forever()
