#!/usr/bin/env python3
"""Jedi Academy coop smoke test: does each campaign map's exit fire with a host and a guest, and does the guest
follow to the next map? Headless (no window, no sound), many maps at once, the game clock sped up.

  smoke.py <app> [maps...] [--drive host,guest] [--jobs 6] [--speed 8] [--timeout 150] [--work DIR] [--keep]

  app      an installed .../openjk_sp.arm64.app with code/game/g_coop_test.cpp (any branch that has it)
  maps     default: the whole campaign (routes.CAMPAIGN); route data from tools/ja/routes/<map>.json
  --drive  who does the route's actions: host, guest or both (two runs per map)
  --fire   plumbing baseline only: the host fires the exit's targetname itself (never counts as a pass)

For each map and driver: the host starts the map (devmap), the guest joins, both get god mode and timescale
--speed, then the driver does the route's actions (coop_test touch/use/kill: teleport into a trigger, use, kill)
that the host's live entity list shows as there and active, round after round, until the exit fires. Pass:
the host fires a target_level_change (or the closing credits run), and for a level change the guest loads the
next map too. Everything is read from the logs: events.log of each side (written by g_coop_test.cpp) and the
engine logs host.log / guest.log. See docs/coop/ja-testing.md for what this proves and what it does not.
"""
import argparse
import concurrent.futures as cf
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import routes  # noqa: E402

PORTS = tuple(int(x) for x in os.environ.get("JA_SMOKE_PORTS", "29500-29600").split("-"))
_port_lock = threading.Lock()
_next_port = [PORTS[0]]


def next_port():
    with _port_lock:
        p = _next_port[0]
        _next_port[0] = PORTS[0] + (p + 1 - PORTS[0]) % (PORTS[1] - PORTS[0])
        return p


def headless_copy(app, work):
    """A copy of the app marked LSUIElement (no Dock icon, no focus change), made once and only when the build is
    newer: the app may sit in another worktree that is not ours to write into."""
    app = os.path.abspath(app.rstrip("/"))
    key = hashlib.sha1(app.encode()).hexdigest()[:10]
    dest = os.path.join(work, "apps", key, "openjk_sp-headless.app")
    stamp = dest + ".copied"
    newest = max(os.path.getmtime(os.path.join(d, f)) for d, _, fs in os.walk(app) for f in fs)
    if not os.path.exists(stamp) or os.path.getmtime(stamp) < newest:
        shutil.rmtree(dest, ignore_errors=True)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        subprocess.run(["ditto", app, dest], check=True)
        plist = os.path.join(dest, "Contents", "Info.plist")
        if subprocess.run(["/usr/libexec/PlistBuddy", "-c", "Add :LSUIElement bool true", plist],
                          capture_output=True).returncode:
            subprocess.run(["/usr/libexec/PlistBuddy", "-c", "Set :LSUIElement true", plist], check=True)
        subprocess.run(["codesign", "--force", "--deep", "-s", "-", dest], check=True, capture_output=True)
        open(stamp, "w").close()
    bins = [f for f in os.listdir(os.path.join(dest, "Contents", "MacOS")) if f.startswith("openjk_sp")]
    return os.path.join(dest, "Contents", "MacOS", bins[0])


class Side:
    """One game process (host or guest) with its console on stdin and its test events in <dir>/events.log."""

    def __init__(self, name, job_dir):
        self.name = name
        self.home = os.path.join(job_dir, name)
        self.tdir = os.path.join(job_dir, name + "-t")
        self.log = os.path.join(job_dir, name + ".log")
        os.makedirs(os.path.join(self.home, "base"), exist_ok=True)
        os.makedirs(self.tdir, exist_ok=True)
        self.proc = None
        self.events = []        # (real ms, level ms, map, text)
        self._pos = 0

    def start(self, binary, gamedata, port, speed, extra):
        args = [binary, "+set", "fs_basepath", gamedata, "+set", "fs_homepath", self.home,
                "+set", "vid_hidden", "1", "+set", "s_initsound", "0", "+set", "in_mouse", "0",
                "+set", "r_fullscreen", "0", "+set", "r_mode", "-1", "+set", "r_customwidth", "320",
                "+set", "r_customheight", "240", "+set", "com_skipIntroVideo", "1", "+set", "developer", "1",
                "+set", "coop_port", str(port), "+set", "coop_test_dir", self.tdir,
                "+set", "coop_test_speed", str(speed), "+set", "coop_name", self.name.capitalize()] + \
            (["+set", "coop_videoMax", "1"] if speed > 1 else []) + extra + os.environ.get("JA_SMOKE_EXTRA", "").split()   # a video holds the world 1 s, then speeds up
        env = dict(os.environ, SDL_MAC_BACKGROUND_APP="1")
        self.proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=open(self.log, "wb"),
                                     stderr=subprocess.STDOUT, env=env, start_new_session=True)

    def send(self, cmd):
        if self.alive():
            try:
                self.proc.stdin.write((cmd + "\n").encode())
                self.proc.stdin.flush()
            except OSError:
                pass

    def alive(self):
        return self.proc is not None and self.proc.poll() is None

    def poll(self):
        """New events since the last look."""
        path = os.path.join(self.tdir, "events.log")
        try:
            with open(path, "rb") as f:
                f.seek(self._pos)
                data = f.read()
        except OSError:
            return []
        cut = data.rfind(b"\n") + 1
        self._pos += cut
        new = []
        for line in data[:cut].decode("latin-1").splitlines():
            parts = line.split(" ", 3)
            if len(parts) == 4:
                new.append((int(parts[0]), int(parts[1]), parts[2], parts[3]))
        self.events += new
        return new

    def seen(self, text, since=0):
        self.poll()
        return any(e[3].startswith(text) for e in self.events[since:])

    def dump(self, timeout=5.0):
        """The live entity list (coop_test dump) as {"head": {...}, "ents": [...]}, or None."""
        n = len(self.events)
        self.send("coop_test dump")
        end = time.time() + timeout
        while time.time() < end:
            if self.seen("dumped", n):
                try:
                    with open(os.path.join(self.tdir, "ents.json"), encoding="latin-1") as f:
                        lines = [json.loads(x) for x in f if x.strip()]
                    return {"head": lines[0], "ents": lines[1:]}
                except (OSError, ValueError, IndexError):
                    return None
            if not self.alive():
                return None
            time.sleep(0.03)
        return None

    def log_tail(self, n=3):
        try:
            with open(self.log, "rb") as f:
                f.seek(max(0, os.path.getsize(self.log) - 4000))
                lines = f.read().decode("latin-1").splitlines()
            return " | ".join(x[20:] if x[:2] == "20" else x for x in lines[-n:])
        except OSError:
            return ""

    def log_has(self, text):
        try:
            with open(self.log, "rb") as f:
                return text.encode() in f.read()
        except OSError:
            return False

    def kill(self):
        if self.proc and self.proc.poll() is None:
            self.proc.kill()
            try:
                self.proc.wait(5)
            except subprocess.TimeoutExpired:
                pass


def matches(ent, sel):
    s = sel.lower()
    if s.startswith("#"):
        return str(ent["n"]) == s[1:]
    if s.startswith("*"):
        return ent.get("model", "").lower() == s
    if s.startswith("%"):
        return ent.get("npc", "").lower() == s[1:] and ent["n"] > 1
    if s.startswith("@"):       # @classname@x,y,z: unnamed, found by class and place
        cls, _, at = s[1:].partition("@")
        point = [float(v) for v in at.split(",")]
        return ent.get("cls", "").lower() == cls and sum((a - b) ** 2 for a, b in zip(ent.get("o", ent["c"]), point)) < 64 ** 2
    return any(ent.get(k, "").lower() == s for k in ("tn", "stn")) or (ent.get("ntn", "").lower() == s and "npc" in ent)


class Job:
    def __init__(self, args, binary, m, driver):
        self.args, self.binary, self.m, self.driver = args, binary, m, driver
        self.dir = os.path.join(args.work, "runs", f"{m}-{driver}")
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        path = os.path.join(HERE, "routes", f"{m}.json")
        self.route = json.load(open(path)) if os.path.exists(path) else routes.Route(routes.Data(), m).build()
        self.steps = []         # what was done, for the report
        self.notes = []
        self.unfired = set()    # trigger_once selectors that were touched and stayed

    def log(self, text):
        self.steps.append(f"{time.time() - self.t0:6.1f}s {text}")

    def result(self, status, reason):
        r = {"map": self.m, "driver": self.driver, "status": status, "reason": reason,
             "secs": round(time.time() - self.t0, 1), "steps": self.steps, "notes": self.notes,
             "actions": len(self.route["actions"])}
        with open(os.path.join(self.dir, "result.json"), "w") as f:
            json.dump(r, f, indent=1)
        return r

    def run(self):
        self.t0 = time.time()
        host, guest = Side("host", self.dir), Side("guest", self.dir)
        try:
            return self._run(host, guest)
        except Exception as e:      # a harness bug must not stop the other maps
            return self.result("error", f"harness: {type(e).__name__}: {e}")
        finally:
            host.kill()
            guest.kill()
            if not self.args.keep:
                for s in (host, guest):
                    shutil.rmtree(s.home, ignore_errors=True)

    def wait(self, cond, timeout, sides=()):
        end = time.time() + timeout
        while time.time() < end:
            if cond():
                return True
            for s in sides:
                if not s.alive():
                    return False
            time.sleep(0.05)
        return cond()

    def died(self, *sides):
        for s in sides:
            if not s.alive():
                return f"{s.name} process ended (code {s.proc.returncode}): {s.log_tail()}"
        return None

    def _run(self, host, guest):
        a, m = self.args, self.m
        port = next_port()
        speed = a.speed
        solo = self.driver == "solo"
        host.start(self.binary, a.gamedata, port, speed, ([] if solo else ["+coop_host"]) + ["+devmap", m])
        if not self.wait(lambda: host.seen(f"ready {m} role {'solo' if solo else 'host'}"), 90, [host]):
            return self.result("fail", self.died(host) or "host: the map did not start in 90 s")
        self.log("host in the map")
        if not solo:
            if a.late_guest:    # the guest joins a level that has already left (academy5/6 by themselves)
                self.wait(lambda: self.exit_fired(host), 60, [host])
            guest.start(self.binary, a.gamedata, port, speed, ["+coop_connect", f"127.0.0.1:{port}"])
        # a level-start video stands the host still and sets timescale 1: timescale again skips through it
        end = time.time() + 120
        # a level that leaves by itself (academy5/6: a video, then a menu) may do so while the guest is still joining:
        # the host's menu holds its game, so no "partner 1" comes from the host's side
        def joined():
            return guest.seen("partner 1") and (host.seen("partner 1") or
                                                (self.exit_fired(host) and host.log_has("COOP: guest entered")))
        while not solo and time.time() < end and not joined():
            if self.died(host, guest):
                return self.result("fail", "joining: " + self.died(host, guest))
            for s in (host, guest):
                s.send(f"timescale {speed:g}")
            time.sleep(0.4)
        if not solo:
            if not joined():
                return self.result("fail", "the guest did not get into the host's world in 120 s")
            # the host's puppet of the guest comes a moment later: an action before it has no activator
            self.wait(lambda: host.log_has("COOP: guest synced"), 10, [host])
        self.log("alone in the world" if solo else "both in the world")
        for s in (host,) if solo else (host, guest):
            s.send("coop_test god")
        drv = guest if self.driver == "guest" else host
        self.solo = solo
        exits = self.route["exits"]
        if not exits:
            return self.result("skip", "the map has no exit in its data")
        if a.fire:
            for x in exits:
                if x.get("targetname"):
                    host.send(f"coop_test fire {x['targetname']}")
        status = self.drive(host, guest, drv)
        if status:
            return status
        return self.finish(host, guest)

    # the route ---------------------------------------------------------------

    def exit_fired(self, host):
        return host.seen("exit ") or host.log_has("COOP: the end credits run")

    def ready(self, live, act, rounds):
        """The live entities this action can be done on now (empty: not now)."""
        ents = [e for e in live["ents"] if matches(e, act["sel"])]
        if act["op"] == "kill":
            ents = [e for e in ents if e.get("hp", 0) > 0 and (e.get("dmg") or "npc" in e)]
            if "pain" in act["flags"] and not rounds:
                ents = [e for e in ents if e.get("undying")]   # its pain script needs it undying (a script sets it)
        if act["op"] == "key":
            ents = [e for e in ents if e.get("hp", 0) <= 0]
        if act["op"] == "touch":
            ents = [e for e in ents if not e.get("inactive") and e.get("trig", 1)]     # trig 0: a used trigger_once
        return ents

    def drive(self, host, guest, drv):
        """One action at a time, each chosen on a fresh look at the host's entities: the first action of the route
        (deepest first) that can be done now and has not been done. When none can, wait --idle for scripts and
        cutscenes, then allow every action once more (a switch handed a new script, a trigger_multiple again), up to
        --retries times."""
        a = self.args
        deadline = self.t0 + a.timeout
        done = {}                       # action index -> times done
        rounds = 0                      # times nothing was left to do
        last_touch = None               # (action, entity number) of the last trigger_once touched
        last_time = 0                   # the host's level time at the last action
        while time.time() < deadline:
            if self.exit_fired(host):
                return None
            d = self.died(*((host,) if self.solo else (host, guest)))
            if d:
                return self.result("fail", d)
            live = host.dump()
            if not live:
                continue
            if last_touch:
                act, num = last_touch
                if any(e["n"] == num and matches(e, act["sel"]) and e.get("trig") for e in live["ents"]):
                    bug = drv is guest and "playeronly" in act["flags"]
                    self.notes.append(f"{self.driver} touched {act['sel']} ({act['cls']}{' PLAYERONLY' if bug else ''}):"
                                      f" it did not fire")
                    self.unfired.add(act["sel"])
                last_touch = None
            if live["head"].get("cam"):
                time.sleep(0.1)         # a cutscene: the player cannot act (it is short at --speed)
                continue
            limit = 1 + rounds
            pick = None
            for i, act in enumerate(self.route["actions"]):
                if done.get(i, 0) < (limit * 8 if act["op"] == "kill" else limit):     # hits until it dies
                    ents = self.ready(live, act, rounds)
                    if ents:
                        pick = (i, act, ents)
                        break
            if pick:
                i, act, ents = pick
                # a deeper action not done yet may still come (a door opens, an NPC spawns, a trigger switches on
                # after a cutscene): give it --patience game seconds after the last action before going on
                deeper = any(b["depth"] > act["depth"] and not done.get(j) for j, b in enumerate(self.route["actions"]))
                if deeper and live["head"].get("time", 0) - last_time < a.patience * 1000:
                    time.sleep(0.1)
                    continue
                done[i] = done.get(i, 0) + 1
                self.do(host, guest, drv, act, ents)
                if act["op"] == "touch" and act["cls"] == "trigger_once":
                    last_touch = (act, ents[0]["n"])
                # let the game run --settle game seconds: script waits, a scriptrunner's own wait between uses
                t_act = last_time = live["head"].get("time", 0)
                end = time.time() + max(1.0, 3 * a.settle / a.speed)
                while time.time() < end and not self.exit_fired(host):
                    time.sleep(min(0.25, a.settle / a.speed / 2))
                    now_ = host.dump()
                    if not now_:
                        continue
                    if now_["head"].get("map") != live["head"].get("map") or \
                            now_["head"].get("time", 0) - t_act >= a.settle * 1000:
                        break
                continue
            # nothing to do now: scripts, cutscenes or the level change itself may still be running
            self.wait(lambda: self.exit_fired(host), min(a.idle, max(0, deadline - time.time())), [host] if self.solo else [host, guest])
            rounds += 1
            if rounds > a.retries:
                break
        if self.exit_fired(host):
            return None
        d = self.died(*((host,) if self.solo else (host, guest)))
        if d:
            return self.result("fail", d)
        live = host.dump() or {"ents": []}
        pending = []
        for act in self.route["actions"][::-1]:
            ents = [e for e in live["ents"] if matches(e, act["sel"])]
            state = "absent" if not ents else "inactive" if act["op"] == "touch" and all(e.get("inactive") for e in ents) \
                else "used" if act["op"] == "touch" and not any(e.get("trig", 1) for e in ents) \
                else "dead" if act["op"] == "kill" and all(e.get("hp", 0) <= 0 for e in ents) else "there"
            if act["sel"] in self.unfired:
                state = "touched, did not fire" + (", PLAYERONLY" if "playeronly" in act["flags"] else "")
            pending.append(f"{act['op']} {act['sel']} ({state})")
        why = "timeout" if time.time() >= deadline else "stuck"
        if not pending:
            return self.result("fail", f"{why}: no exit, the route has no actions")
        return self.result("fail", f"{why}: no exit after {sum(done.values())} actions; nearest the exit: "
                           + "; ".join(pending[:3]))

    def do(self, host, guest, drv, act, ents):
        op, sel = act["op"], act["sel"]
        n = len(drv.events)
        if op == "move":        # step forward: backs out of a security camera's view
            drv.send("+forward")
            time.sleep(0.3)
            drv.send("-forward")
            self.log(f"{self.driver} move (after {sel})")
            return
        if op == "key":     # the body is the host's: there the guest's part is its puppet
            host.send(f"coop_test key {sel}{' partner' if drv is guest else ''}")
            drv, n = host, len(host.events)
        elif drv is guest:
            # the guest's copies of the host's NPCs carry no names: name them by entity number, the same on both
            # machines for everything but the players (0 and 1 swap), as a player names them by aiming at them
            for e in (ents[:1] if op == "touch" else ents):
                drv.send(f"coop_test {op} #{ {0: 1, 1: 0}.get(e['n'], e['n']) }")
        else:
            drv.send(f"coop_test {op} {sel}")
        if op == "touch":
            self.wait(lambda: drv.seen("touch ", n) or drv.seen("nomatch", n), 5, [drv])
            if drv is guest:
                # the touch counts on the host only where its puppet of the guest stands: look while the guest holds
                time.sleep(0.15)
                touch = next((e[3] for e in drv.events[n:] if e[3].startswith("touch ")), "")
                at = touch.split(" at ")[-1].split() if " at " in touch else None
                live = host.dump()
                puppet = next((e for e in (live or {}).get("ents", []) if e["n"] == 1), None)
                if at and puppet:
                    dist = sum((float(x) - y) ** 2 for x, y in zip(at, puppet["o"])) ** 0.5
                    if dist > 100:
                        self.notes.append(f"touch {sel}: the host's puppet of the guest was {dist:.0f} units away")
            self.wait(lambda: drv.seen("touched", n) or drv.seen("nomatch", n), 5, [drv])
        else:
            self.wait(lambda: drv.seen("", n), 3, [drv])
        res = [e[3] for e in drv.events[n:]]
        self.log(f"{self.driver} {op} {sel} [{act.get('cls', '')}{' ' + ','.join(act['flags']) if act['flags'] else ''}]"
                 f" -> {'; '.join(r for r in res if not r.startswith('dumped'))[:160]}")

    def finish(self, host, guest):
        """The exit fired on the host: is it a real one, and does the guest follow?"""
        ev = next((e[3] for e in host.events if e[3].startswith("exit ")), None)
        if ev is None:
            self.log("the closing credits run on the host")
            return self.result("pass", "end credits (host)")
        parts = ev.split()
        nxt = parts[1] if len(parts) > 1 and not parts[1].startswith("activator") else ""
        self.log(ev)
        if " dead 1" in ev or " killtimer 1" in ev:
            return self.result("fail", f"exit fired but the game refuses the level change: {ev}")
        if nxt.startswith("+") or not nxt:
            # a menu (mission select, weapon select): JA's tier flow; the guest side is not checked here
            if not self.solo and nxt[1:] in ("ingameForceSelect", "ingameWpnSelect", "saberstyleMenu", "saberMenu"):
                # a screen both players choose on: the guest must get it too
                if not self.wait(lambda: guest.log_has(f"COOP: choosing on {nxt[1:]}"), 20, [host, guest]):
                    return self.result("fail", f"exit to menu {nxt} on the host, the guest did not get the screen")
                return self.result("pass", f"exit to menu {nxt}, the guest chooses on it too")
            return self.result("pass", f"exit to menu {nxt} on the host (guest side not checked)")
        if self.solo:
            ok = self.wait(lambda: host.seen(f"ready {nxt} role solo"), 60, [host])
            return self.result("pass" if ok else "fail", f"exit to {nxt}, solo loaded it: {ok}")
        ok_h = self.wait(lambda: host.seen(f"ready {nxt} role host"), 60, [host])
        ok_g = self.wait(lambda: guest.seen(f"ready {nxt} role guest"), 60, [guest])
        if ok_h and ok_g:
            self.log(f"both in {nxt}")
            return self.result("pass", f"exit to {nxt}, host and guest loaded it")
        d = self.died(host, guest)
        return self.result("fail", f"exit to {nxt} fired; host loaded {ok_h}, guest loaded {ok_g}" + (f"; {d}" if d else ""))


def verdict(runs):
    """One line per map: the classification rule of docs/coop/ja-testing.md."""
    runs = [r for r in runs if r]
    ok = {r["driver"]: r["status"] == "pass" for r in runs}
    menu = any("not checked" in r["reason"] for r in runs if r["status"] == "pass")
    tail = " (menu exit: guest side not checked)" if menu else ""
    fails = [r for r in runs if r["status"] != "pass"]
    if not fails:
        return "ok" + tail
    why = fails[0]["reason"]
    if ok.get("host") and not ok.get("guest", True):
        return f"CO-OP BUG? works host-driven, not guest-driven: {why[:110]}"
    if not ok.get("host", True) and ok.get("guest"):
        return f"odd: guest-driven passes, host-driven not: {why[:110]}"
    return f"route/harness limit? {why[:120]}"


def main():
    global PORTS
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("app")
    p.add_argument("maps", nargs="*")
    p.add_argument("--drive", default="both", choices=("host", "guest", "both", "solo"),
                   help="solo: the same route in single player (no coop, no guest), for comparison")
    p.add_argument("--ports", help="port range first-last (default 29500-29599)")
    p.add_argument("--jobs", type=int, default=6, help="map runs at once (each is two game processes)")
    p.add_argument("--speed", type=float, default=8, help="timescale (1 = real time)")
    p.add_argument("--timeout", type=float, default=150, help="real seconds per map run")
    p.add_argument("--idle", type=float, default=8, help="real seconds to wait when no action can be done")
    p.add_argument("--retries", type=int, default=3, help="rounds of doing every action again when stuck")
    p.add_argument("--settle", type=float, default=5, help="game seconds after each action")
    p.add_argument("--patience", type=float, default=15,
                   help="game seconds to wait for a deeper action of the route before a shallower one")
    p.add_argument("--work", default=os.environ.get("JA_SMOKE_WORK", os.path.join(tempfile.gettempdir(), "ja-smoke")))
    p.add_argument("--gamedata", default=routes.GAMEDATA)
    p.add_argument("--keep", action="store_true", help="keep the homepaths (saves, configs) of each run")
    p.add_argument("--fire", action="store_true", help="plumbing baseline: the host fires the exit itself")
    p.add_argument("--table", action="store_true", help="only print the table of <work>/results.json again")
    p.add_argument("--late-guest", action="store_true", help="the guest joins only after the level's exit fired")
    p.add_argument("--port", type=int, default=PORTS[0], help="first UDP port (runs beside another smoke test)")
    a = p.parse_args()
    PORTS = (a.port, a.port + 30 if a.port != PORTS[0] else PORTS[1])
    _next_port[0] = a.port
    a.work = os.path.abspath(a.work)
    maps = a.maps or routes.CAMPAIGN
    drivers = ["host", "guest"] if a.drive == "both" else [a.drive]
    if a.ports:
        first, last = (int(x) for x in a.ports.split("-"))
        globals()["PORTS"] = (first, last + 1)
        _next_port[0] = first
    if a.table:
        old = json.load(open(os.path.join(a.work, "results.json")))
        print_table(old["results"], maps, drivers, old["wall"], a)
        return
    binary = headless_copy(a.app, a.work)
    t0 = time.time()
    jobs = [(m, d) for m in maps for d in drivers]
    results = []
    with cf.ThreadPoolExecutor(a.jobs) as pool:
        futs = {pool.submit(Job(a, binary, m, d).run): (m, d) for m, d in jobs}
        for f in cf.as_completed(futs):
            r = f.result()
            results.append(r)
            print(f"  {r['map']:12s} {r['driver']:5s} {r['status'].upper():5s} {r['secs']:6.1f}s  {r['reason'][:150]}",
                  flush=True)
    wall = time.time() - t0
    with open(os.path.join(a.work, "results.json"), "w") as f:
        json.dump({"app": a.app, "speed": a.speed, "wall": round(wall, 1), "results": results}, f, indent=1)
    print_table(results, maps, drivers, wall, a)


def print_table(results, maps, drivers, wall, a):
    print(f"\n{'map':12s} " + " ".join(f"{d:12s}" for d in drivers) + " verdict")
    by = {(r["map"], r["driver"]): r for r in results}
    for m in maps:
        cells = []
        for d in drivers:
            r = by.get((m, d))
            cells.append(f"{r['status'].upper():5s} {r['secs']:4.0f}s" if r else "-")
        print(f"{m:12s} " + " ".join(f"{c:12s}" for c in cells) + " " + verdict([by.get((m, d)) for d in drivers]))
    n_pass = sum(r["status"] == "pass" for r in results)
    print(f"\n{n_pass}/{len(results)} runs passed, wall time {wall:.0f} s, {a.jobs} at once, timescale {a.speed:g}")
    print(f"details: {a.work}/results.json and {a.work}/runs/<map>-<driver>/")


if __name__ == "__main__":
    main()
