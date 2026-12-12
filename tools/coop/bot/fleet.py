#!/usr/bin/env python3
"""Runs several bot pairs side by side. Each lane is one supervisor with its own host and guest; the lanes take
maps from one queue and share what they learn (bot-state/nav/<map>.json, bugs, map results).

  fleet.py --lanes 3                         every campaign map once, three pairs at a time
  fleet.py --lanes 3 --maps kejim_base --repeat 6 --roam
                                             six roams of one map, three at a time, each starting from what
                                             the earlier ones learnt
  fleet.py --lanes 3 --from ns_streets      the campaign from that map on

Lane n plays on port base+10n and writes bot-state/live-<n>.json (the dashboard shows every lane). The lone
run (supervisor.py without fleet) stays lane 0, the only one with sound. Stop with Ctrl-C or SIGTERM: each
supervisor stops its own two games.
"""
import argparse
import os
import signal
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import CAMPAIGN, FLEET, STATE_DIR, journal, now, read_json, write_json  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))


class Fleet:
    def __init__(self, args):
        self.args = args
        maps = args.maps.split(",") if args.maps else CAMPAIGN[CAMPAIGN.index(args.start):]
        self.queue = [m for m in maps for _ in range(args.repeat)]
        self.total = len(self.queue)
        self.lock = threading.Lock()
        self.lanes = {n: {"lane": n, "map": None, "pid": None, "since": None, "jobs": 0} for n in range(1, args.lanes + 1)}
        self.results = []
        self.procs = {}
        self.stopping = False
        self.final = None
        self.started = time.time()

    def save(self):
        with self.lock:
            write_json(FLEET, {"pid": os.getpid(), "started": self.started, "at": time.time(), "total": self.total,
                               "left": len(self.queue), "roam": self.args.roam, "lanes": list(self.lanes.values()),
                               "results": self.results[-60:], "final": self.final})

    def next_job(self):
        with self.lock:
            return self.queue.pop(0) if self.queue and not self.stopping else None

    def lane(self, n):
        time.sleep((n - 1) * self.args.stagger)        # loading a map is the heavy part: do not load all at once
        while not self.stopping:
            mapname = self.next_job()
            if not mapname:
                break
            port = self.args.base_port + 10 * n
            cmd = [sys.executable, f"{HERE}/supervisor.py", "--map", mapname, "--until-map", mapname,
                   "--port", str(port), "--max-minutes", str(self.args.max_minutes)]
            if self.args.roam:
                cmd.append("--roam")
            if self.args.app:
                cmd += ["--app", self.args.app]
            if self.args.both_args:
                cmd += ["--both-args", self.args.both_args]
            log = open(f"{STATE_DIR}/fleet-lane{n}.log", "a")
            proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, env=dict(os.environ, BOT_LANE=str(n)))
            self.procs[n] = proc
            self.lanes[n].update({"map": mapname, "pid": proc.pid, "since": time.time()})
            self.lanes[n]["jobs"] += 1
            self.save()
            proc.wait()
            result = (read_json(f"{STATE_DIR}/live-{n}.json") or {}).get("final") or f"exit {proc.returncode}"
            with self.lock:
                self.results.append({"at": now(), "lane": n, "map": mapname, "result": result,
                                     "seconds": int(time.time() - self.lanes[n]["since"])})
            self.lanes[n].update({"map": None, "pid": None, "since": None})
            self.save()

    def stop(self, *_):
        self.stopping = True
        for proc in list(self.procs.values()):
            if proc.poll() is None:
                proc.send_signal(signal.SIGTERM)

    def run(self):
        journal("run", f"fleet starts: {self.total} jobs on {len(self.lanes)} lanes"
                       f"{' (roaming)' if self.args.roam else ''}")
        self.save()
        threads = [threading.Thread(target=self.lane, args=(n,), daemon=True) for n in self.lanes]
        for thread in threads:
            thread.start()
        while any(t.is_alive() for t in threads):
            time.sleep(2)
            self.save()
        done = len(self.results)
        journal("run", f"fleet ends: {done} of {self.total} jobs played in {int((time.time() - self.started) / 60)} min")
        self.final = "stopped" if self.stopping else "done"
        self.stopping = True
        self.save()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lanes", type=int, default=3)
    parser.add_argument("--maps", default=None, help="comma-separated maps (default: the campaign)")
    parser.add_argument("--start", default=CAMPAIGN[0], help="with no --maps: the campaign from this map on")
    parser.add_argument("--repeat", type=int, default=1, help="play each map this many times")
    parser.add_argument("--roam", action="store_true")
    parser.add_argument("--max-minutes", type=float, default=20, help="per job")
    parser.add_argument("--base-port", type=int, default=29300)
    parser.add_argument("--stagger", type=float, default=25, help="seconds between lane starts")
    parser.add_argument("--both-args", default="")
    parser.add_argument("--app", default=None, help="the game app (default: the supervisor's, wt/bot's install)")
    args = parser.parse_args()
    fleet = Fleet(args)
    signal.signal(signal.SIGTERM, fleet.stop)
    signal.signal(signal.SIGINT, fleet.stop)
    fleet.run()


if __name__ == "__main__":
    main()
