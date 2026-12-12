#!/usr/bin/env python3
"""Segment playbooks: one checked plan per level, played with no cheats (playbooks/README.md has the format).

  playbook.py --map M [--segment ID] [--only] [--playbook FILE] [supervisor options]
      plays the level's playbook from the start (or from segment ID's start save) on to the end (or only that one)
  playbook.py try --map M --segment ID --playbook FILE [--to ID] [--port P] [--minutes N]
      one strict headless trial of a segment (segwriter's Claude uses it); prints the verdict and what happened

A segment starts at the level start (the first) or from the save the segment before it left behind. Its steps are
play only: every cheat console command (supervisor.cheat_word) is refused by the sides, so a teleport the walking
code wanted shows as "refused" and the step fails instead. It passes when its steps went through and its `done`
condition holds; then the host saves the game (pb_<map>_<id>), the save is kept in bot-state/saves/<map>/ with the
hash of the playbook up to it, and the next segment starts from there. A save whose hash no longer matches (an
earlier segment changed) is not used. Results per segment: bot-state/playbooks/<map>.json.
"""
import argparse
import contextlib
import glob
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time

import oscompat

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import supervisor as S  # noqa: E402
from common import ROOT, STATE_DIR, STATUS, journal, locked, now, read_json, write_json  # noqa: E402

PLAYBOOK_DIR = f"{HERE}/playbooks"
RESULTS_DIR = f"{STATE_DIR}/playbooks"
SAVES_DIR = f"{STATE_DIR}/saves"                    # where this run keeps the saves it makes
REAL_SAVES_DIR = f"{ROOT}/bot-state/saves"          # proven saves (a trial reads them, never writes them)
RUN_LOCK = f"{ROOT}/bot-state/helper-run.lock"
ID_RE = re.compile(r"^[a-z0-9_]{1,24}$")
STEP_KINDS = {"goto", "use", "wait", "ride", "exit", "force", "attack", "look", "weapon", "tap", "console"}
FORCE = {"push": "force_throw", "pull": "force_pull", "speed": "force_speed", "heal": "force_heal",
         "grip": "force_grip", "mindtrick": "force_distract"}
TAPS = {"use", "attack", "alt", "force", "jump", "crouch"}
CONSOLE_OK = {"bot_fight", "bot_straight", "bot_look", "bot_stop", "bot_goto", "bot_tap", "bot_weapon", "weapon",
              "force_throw", "force_pull", "force_speed", "force_heal", "force_grip", "force_distract"}
NAME_RE = re.compile(r"^[A-Za-z0-9_]{1,64}$")
NUMBER_FIELDS = ("radius", "msec", "times", "after", "timeout", "until_timeout", "seconds", "yaw")
COND_TYPES = {"camera_on", "camera_off", "objective", "enemies_dead", "map", "ent", "map_changed", "game_end",
              "near", "all", "any", "health_above"}
END_TYPES = {"map_changed", "game_end"}             # a segment that ends the level makes no save
WHO = {"both", "host", "guest", "alt"}


# ------------------------------------------------------------------ the format

def playbook_path(mapname):
    return f"{PLAYBOOK_DIR}/{mapname}.json"


def load_playbook(mapname, path=None):
    """The playbook of a map (or the file `path`); None when there is none or it does not parse."""
    try:
        with open(path or playbook_path(mapname)) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def _check_cond(cond, where, errors):
    if not isinstance(cond, dict) or cond.get("type") not in COND_TYPES:
        errors.append(f"{where}: condition needs a type out of {sorted(COND_TYPES)}")
        return
    kind = cond["type"]
    if kind in ("all", "any"):
        parts = cond.get("of")
        if not isinstance(parts, list) or not parts:
            errors.append(f"{where}: '{kind}' needs a non-empty list 'of'")
            return
        for i, part in enumerate(parts):
            _check_cond(part, f"{where}.of[{i}]", errors)
    elif kind == "objective" and "id" not in cond:
        errors.append(f"{where}: objective needs 'id'")
    elif kind == "ent" and "num" not in cond:
        errors.append(f"{where}: ent needs 'num'")
    elif kind == "near" and not _point(cond.get("at")):
        errors.append(f"{where}: near needs 'at' [x, y, z]")
    elif kind == "map" and not cond.get("map"):
        errors.append(f"{where}: map needs 'map'")


def _point(p):
    return isinstance(p, list) and len(p) == 3 and all(isinstance(c, (int, float)) for c in p)


def _check_step(step, where, errors):
    if not isinstance(step, dict):
        errors.append(f"{where}: a step is an object")
        return
    do = step.get("do")
    if do not in STEP_KINDS:
        errors.append(f"{where}: step kind '{do}' is not play (allowed: {sorted(STEP_KINDS)})")
        return
    if step.get("who", "both") not in WHO:
        errors.append(f"{where}: who must be one of {sorted(WHO)}")
    if "fallback" in step:
        errors.append(f"{where}: 'fallback' fires a targetname directly, a cheat: not in a playbook")
    if do in ("goto", "use", "exit") and not _point(step.get("at")):
        errors.append(f"{where}: {do} needs 'at' [x, y, z]")
    if do == "ride" and (not (isinstance(step.get("mover"), int) or NAME_RE.match(str(step.get("mover", ""))))
                         or not _point(step.get("off"))):
        errors.append(f"{where}: ride needs 'mover' (a targetname or entity number) and 'off' [x, y, z]")
    for field in NUMBER_FIELDS:
        if field in step and (not isinstance(step[field], (int, float)) or isinstance(step[field], bool)):
            errors.append(f"{where}: '{field}' must be a number")
    if do == "force" and step.get("power") not in FORCE:
        errors.append(f"{where}: force needs 'power' out of {sorted(FORCE)}")
    if do in ("force", "attack", "look", "use") and "look" in step and step["look"] != "off" and not _point(step["look"]):
        errors.append(f"{where}: 'look' is [x, y, z]")
    if do == "attack" and not _point(step.get("look")):
        errors.append(f"{where}: attack needs 'look' [x, y, z] (what to hit)")
    if do == "weapon" and not isinstance(step.get("n"), int):
        errors.append(f"{where}: weapon needs 'n' (the weapon number)")
    if do == "tap" and step.get("button") not in TAPS:
        errors.append(f"{where}: tap needs 'button' out of {sorted(TAPS)}")
    if do == "wait" and "seconds" not in step and "until" not in step:
        errors.append(f"{where}: wait needs 'seconds' or 'until'")
    if do == "console":
        cmd = str(step.get("cmd", "")).strip()
        if cmd.split(" ", 1)[0] not in CONSOLE_OK or S.cheat_word(cmd) or any(c in cmd for c in ';\n\r"'):
            errors.append(f"{where}: console '{cmd}' is not allowed (one of {sorted(CONSOLE_OK)}, no ';' or quotes)")
    if "until" in step:
        _check_cond(step["until"], f"{where}.until", errors)


def validate(pb):
    """The problems of a playbook (an empty list: good)."""
    errors = []
    if not isinstance(pb, dict):
        return ["a playbook is a JSON object"]
    if not isinstance(pb.get("map"), str) or not pb["map"]:
        errors.append("'map' is missing")
    segs = pb.get("segments")
    if not isinstance(segs, list) or not segs:
        return errors + ["'segments' must be a non-empty list"]
    seen = set()
    for i, seg in enumerate(segs):
        where = f"segment {i + 1}"
        if not isinstance(seg, dict):
            errors.append(f"{where}: a segment is an object")
            continue
        sid = seg.get("id")
        if not isinstance(sid, str) or not ID_RE.match(sid):
            errors.append(f"{where}: id must match {ID_RE.pattern}")
        elif sid in seen:
            errors.append(f"{where}: id '{sid}' is used twice")
        seen.add(sid)
        where = f"segment '{sid}'"
        if not isinstance(seg.get("steps"), list):
            errors.append(f"{where}: 'steps' must be a list")
        else:
            for j, step in enumerate(seg["steps"]):
                _check_step(step, f"{where} step {j + 1}", errors)
        if "done" not in seg:
            errors.append(f"{where}: 'done' (the game state that proves the segment) is missing")
        else:
            _check_cond(seg["done"], f"{where}.done", errors)
            if isinstance(seg["done"], dict) and seg["done"].get("type") in END_TYPES and i != len(segs) - 1:
                errors.append(f"{where}: only the last segment can end the level")
    return errors


def segment_hash(pb, upto_id):
    """A hash of the map and every segment up to and including `upto_id` (what a save after it depends on)."""
    segs = []
    for seg in pb["segments"]:
        segs.append(seg)
        if seg.get("id") == upto_id:
            break
    else:
        raise KeyError(upto_id)
    text = json.dumps({"map": pb["map"], "segments": segs}, sort_keys=True)
    return hashlib.sha1(text.encode()).hexdigest()[:16]


def save_name(mapname, seg_id):
    return f"pb_{mapname}_{seg_id}"


def build_id(app):
    """The game build a save belongs to (a save from another build may not load): the game library's size and time."""
    try:
        st = os.stat(f"{app}/Contents/MacOS/OpenJK/jospgamearm64.dylib")
        return f"{st.st_size}-{int(st.st_mtime)}"
    except OSError:
        return "unknown"


def kept_base(folder, pb, seg_id):
    """bot-state/saves/<map>/pb_<map>_<id>-<hash>: a save is kept per playbook hash, so a draft's proof and the live
    playbook never overwrite each other's."""
    return f"{folder}/{pb['map']}/{save_name(pb['map'], seg_id)}-{segment_hash(pb, seg_id)}"


def find_save(pb, seg_id, dirs=None, build=None):
    """The kept save made after segment `seg_id` for the playbook as it is now (and this game build when `build` is
    given): its .sav path, or None."""
    for folder in dirs or [SAVES_DIR, REAL_SAVES_DIR]:
        base = kept_base(folder, pb, seg_id)
        meta = read_json(base + ".json", None)
        if meta and os.path.exists(base + ".sav") and (build is None or meta.get("build") == build):
            return base + ".sav"
    return None


def saves_on():
    """False when bot-state/settings.json says "playbook_saves": false (the real state folder, also for trials)."""
    if os.environ.get("BOT_PLAYBOOK_SAVES") in ("0", "1"):     # a test's own choice (repro of the save-load bug)
        return os.environ["BOT_PLAYBOOK_SAVES"] == "1"
    return (read_json(f"{ROOT}/bot-state/settings.json", {}) or {}).get("playbook_saves", True) is not False


def start_index(pb, seg_id, dirs=None, build=None):
    """Where a run asked to start at `seg_id` really starts: that segment when the save before it is usable, else
    the earliest segment from which every later start save is missing (0: the level start)."""
    ids = [s["id"] for s in pb["segments"]]
    index = ids.index(seg_id) if seg_id else 0
    while index > 0 and not find_save(pb, ids[index - 1], dirs, build):
        index -= 1
    return index


def record_result(mapname, pb, seg, status, why, run_id, results_dir=None, suffix=""):
    """Adds one segment result to bot-state/playbooks/<map>.json (a draft's proof: <map>.proof.json): status, why,
    passes, fails, streak (passes in a row with this hash), lastRun, at. A changed segment starts its counts again."""
    path = f"{results_dir or RESULTS_DIR}/{mapname}{suffix}.json"
    with locked(path):
        doc = read_json(path, {}) or {}
        h = segment_hash(pb, seg["id"])
        entry = doc.get(seg["id"]) or {}
        if entry.get("hash") != h:
            entry = {"hash": h, "passes": 0, "fails": 0, "streak": 0}
        entry["passes" if status == "passed" else "fails"] += 1
        entry["streak"] = entry["streak"] + 1 if status == "passed" else 0
        entry.update(status=status, why=why, lastRun=run_id, at=now(), text=seg.get("text", ""))
        doc[seg["id"]] = entry
        write_json(path, doc)
    return entry


def summary(mapname, pb, results_dir=None):
    """(passed, total, first segment not passed or None) from the results file, for the current playbook."""
    doc = read_json(f"{results_dir or RESULTS_DIR}/{mapname}.json", {}) or {}
    passed, first = 0, None
    for seg in pb["segments"]:
        entry = doc.get(seg["id"]) or {}
        if entry.get("hash") == segment_hash(pb, seg["id"]) and entry.get("status") == "passed":
            passed += 1
        elif first is None:
            first = seg["id"]
    return passed, len(pb["segments"]), first


# ------------------------------------------------------------------ playing it

class PlaybookSupervisor(S.Supervisor):
    def __init__(self, args):
        super().__init__(args)
        for side in self.sides:
            side.strict = True
        self.pb = load_playbook(args.map, args.playbook)
        self.no_shortcuts = True    # go() does not even try a teleport (a strict side would refuse it)
        self.suffix = ".proof" if args.proof else ""
        self.build = build_id(args.app)
        self.current_seg = None     # the segment being played (an abort records it failed)
        self.segment_log = f"{self.run_dir}/segments.jsonl"
        self.outcome = []           # [(seg id, status, why)] of this run

    # -- conditions and steps a playbook adds

    def condition(self, until):
        kind = until.get("type")
        h = self.host.state or {}
        if kind == "all":
            return all(self.condition(c) for c in until["of"])
        if kind == "any":
            return any(self.condition(c) for c in until["of"])
        if kind == "map_changed":
            return bool(h.get("map")) and h.get("map") != self.map
        if kind == "game_end":
            return getattr(self, "game_ended", False) or (bool(h.get("map")) and h.get("map") != self.map)
        if kind == "near":
            within = until.get("within", 96)
            return all(S.dist(s.origin(), until["at"]) <= within for s in self.who(until))
        if kind == "health_above":
            return all((s.state or {}).get("health", 0) > until.get("value", 0) for s in self.who(until))
        return super().condition(until)

    def run_step(self, step):
        do = step["do"]
        sides = self.who(step)
        if do == "goto":
            return self.go(sides, step["at"], step.get("radius", 64), step.get("timeout", 60), allow_shortcut=False)
        if do == "look":
            look = step.get("look", "off")
            for side in sides:
                side.send("bot_look off" if look == "off" else f"bot_look {look[0]} {look[1]} {look[2]}")
            self.wait(step.get("after", 0.5))
            return True
        if do == "weapon":
            for side in sides:
                side.send(f"bot_weapon {step['n']}")
            self.wait(step.get("after", 1.0))
            return True
        if do == "tap":
            for side in sides:
                side.send(f"bot_tap {step['button']} {step.get('msec', 200)}")
            self.wait(step.get("after", 0.5) + step.get("msec", 200) / 1000)
            return self._until(step)
        if do == "force":
            look = step.get("look")
            if look:
                for side in sides:
                    side.send(f"bot_look {look[0]} {look[1]} {look[2]}")
                self.wait(0.6)
            for _ in range(step.get("times", 1)):
                for side in sides:
                    side.send(FORCE[step["power"]])
                self.wait(step.get("after", 1.0))
                if "until" in step and self.condition(step["until"]):
                    break
            if look:
                for side in sides:
                    side.send("bot_look off")
            return self._until(step)
        if do == "attack":
            look, button, msec = step["look"], "alt" if step.get("alt") else "attack", step.get("msec", 300)
            for side in sides:
                side.send(f"bot_look {look[0]} {look[1]} {look[2]}")
            self.wait(0.6)
            since, timeout = self.mark(), step.get("timeout", 10)
            ok = False
            for _ in range(step.get("times", 1 if "until" not in step else 999)):
                for side in sides:
                    side.send(f"bot_tap {button} {msec}")
                self.wait(msec / 1000 + 0.3)
                if "until" in step and self.condition(step["until"]):
                    ok = True
                    break
                if self.game_elapsed(since) > timeout:
                    break
            for side in sides:
                side.send("bot_look off")
            return ok if "until" in step else True
        if do == "use" and "fallback" in step:
            return False            # validate() refuses it; never fire a targetname
        return super().run_step(step)

    def _until(self, step):
        until = step.get("until")
        return True if not until else self.wait_for(lambda: self.condition(until), step.get("until_timeout", 10))

    # -- the run

    def seg_event(self, seg, status, why):
        line = {"at": now(), "segment": seg["id"], "status": status, "why": why, "run": self.run_id}
        with open(self.segment_log, "a") as f:
            f.write(json.dumps(line) + "\n")
        self.outcome.append((seg["id"], status, why))
        self.event(f"SEGMENT {seg['id']}: {status}" + (f" ({why})" if why else ""), "result")

    def players_in(self, timeout=150):
        return self.wait_for(lambda: all(s.state and s.state.get("map") == self.map and s.state.get("partnerInWorld")
                                         and time.time() - s.state_seen < 2 and s.state.get("time", 0) > 3000
                                         for s in self.sides), timeout)

    def sim_mode(self):
        """--sim N: the game clock N times faster and no 3D drawing (r_norefresh), sent once the level is up (both are
        cheat cvars: set on the command line they are reset before devmap turns cheats on). Again after a load."""
        if getattr(self.args, "sim", 0):
            n = float(self.args.sim)
            for side in self.sides:
                side.send(f"timescale {n:g}")
                side.send("r_norefresh 1")
                side.send("r_streamMsec 60000")     # no dashboard picture worth taking: one a minute
                # the state file is written on real time: N times as often, so the supervisor sees game time as finely
                side.send(f"bot_stateMsec {max(20, int(250 / n))}")
                # BOT_SIM_FPS sets com_maxfps (tests); the default 125 did better at 8x than 1000 (3/3 against 1/2)
                if os.environ.get("BOT_SIM_FPS"):
                    side.send(f"com_maxfps {int(os.environ['BOT_SIM_FPS'])}")
            self.speed = n
            S.TICK = 0.25 / n           # the supervisor looks N times as often
            self.sim_sent = time.time()
            self.event(f"simulation mode: timescale {n:g}, no drawing, waits in game time" if n > 1 else
                       "normal speed without drawing (--sim 1)")

    # The game clock. With --sim every wait and timeout of the runner is in game seconds, counted from the level times
    # in the state files: the game itself puts timescale back to 1 (after a cutscene, a saber kill's slow motion), and
    # a busy Mac gives it less than N, so real time / N would be wrong. Each side's advance is summed per state file
    # (a load, a death reload or a map change makes `time` jump: such a step counts as little); the slower side counts.
    # A wait never takes longer in real time than at normal speed (the level clock stops in places).

    def tick(self):
        super().tick()
        self.count_game_time(time.time())

    def count_game_time(self, now_):
        """Adds what the state files' level times moved since the last look (see above); sets timescale again."""
        if not hasattr(self, "game_seen"):
            self.game_seen, self.game_sums = {}, {}
        if getattr(self, "speed", 1.0) <= 1.0:
            self.game_seen = {}         # a load or a save on real time: count afresh after it
            return
        for side in self.sides:
            t = (side.state or {}).get("time")
            last = self.game_seen.get(side.name)
            if t is None or (last and t == last[0]):
                continue
            if last:
                cap = max(0.3, (now_ - last[1]) * self.speed * 1.25)    # no more than N x real time
                self.game_sums[side.name] = self.game_sums.get(side.name, 0.0) + min(max((t - last[0]) / 1000, 0), cap)
            self.game_seen[side.name] = (t, now_)
        # the game puts timescale back to 1 itself: once a real second, outside cutscenes, it is set again
        if now_ - getattr(self, "sim_sent", 0) > 1 and not any((s.state or {}).get("inCamera") for s in self.sides):
            for side in self.sides:
                side.send(f"timescale {self.speed:g}")
            self.sim_sent = now_

    def write_live(self, final=None):
        """The base heartbeat plus what the dashboard shows for a playbook run without a picture: the speed asked
        and the speed got (game seconds per real second over the last few seconds), the segments and where it is."""
        super().write_live(final)
        try:
            now_, g = time.time(), self.game_time()
            hist = getattr(self, "speed_hist", [])
            if g is not None:
                hist = [h for h in hist if now_ - h[0] < 6] + [(now_, g)]
            self.speed_hist = hist
            got = None
            if len(hist) > 1 and hist[-1][0] - hist[0][0] > 1:
                got = round((hist[-1][1] - hist[0][1]) / (hist[-1][0] - hist[0][0]), 1)
            pb = getattr(self, "pb", None) or {}
            seg = getattr(self, "current_seg", None)
            live = read_json(S.LIVE, {}) or {}
            live["playbook"] = {
                "sim": float(getattr(self.args, "sim", 0) or 0), "speed": getattr(self, "speed", 1.0),
                "gameSpeed": got, "trial": bool(self.args.trial), "proof": bool(self.args.proof),
                "segment": seg["id"] if seg else None,
                "segments": [s["id"] for s in pb.get("segments", [])],
                "results": [list(o) for o in getattr(self, "outcome", [])],
                "segStep": getattr(self, "step_index", None) if seg else None,
                "segSteps": len(seg["steps"]) if seg else None,
                "stepTexts": [st.get("text") or f"{st.get('do')} {st.get('at', '')}".strip() for st in seg["steps"]]
                if seg else [],
                "segTexts": {s["id"]: s.get("text") or "" for s in pb.get("segments", [])}}
            write_json(S.LIVE, live)
        except Exception:
            pass        # the heartbeat must never stop a run

    def game_time(self):
        """Game seconds counted so far (the slower side); None before both sides have reported twice."""
        sums = getattr(self, "game_sums", {})
        return min(sums.values()) if len(sums) == len(self.sides) else None

    def game_elapsed(self, since):
        """Game seconds since `since` = (game_time(), time.time()) taken earlier; real seconds at normal speed."""
        g0, r0 = since
        real = time.time() - r0
        g = self.game_time()
        if getattr(self, "speed", 1.0) <= 1.0 or g is None or g0 is None:
            return real
        return max(g - g0, real / self.speed)      # never slower than real time / N: a stalled clock still ends

    def mark(self):
        return (self.game_time(), time.time())

    def wait(self, seconds):
        if getattr(self, "speed", 1.0) <= 1.0:
            return super().wait(seconds)
        since, end = self.mark(), time.time() + seconds
        while time.time() < end and self.game_elapsed(since) < seconds:
            self.tick()

    def wait_for(self, condition, timeout):
        if getattr(self, "speed", 1.0) <= 1.0:
            return super().wait_for(condition, timeout)
        since, end = self.mark(), time.time() + timeout
        while time.time() < end and self.game_elapsed(since) < timeout:
            self.tick()
            if condition():
                return True
            if getattr(self, "game_ended", None):
                return False
        return False

    @contextlib.contextmanager
    def real_time(self, game=False):
        """The runner's waits on real time inside (a file to wait for); with game=True the games also play at normal
        speed (a load, a save: the world must not run on 8x while the bots stand). Restored after, also on Abort."""
        speed = getattr(self, "speed", 1.0)
        if speed <= 1.0:
            yield
            return
        if game:
            for side in self.sides:
                side.send("timescale 1")
        self.speed = 1.0
        try:
            yield
        finally:
            self.speed = speed
            if game:
                for side in self.sides:
                    side.send(f"timescale {speed:g}")
                self.sim_sent = time.time()

    # the base class waits for files the games write (entity dumps, probes) with short timeouts: real time for those
    def dump_ents(self, *a, **k):
        with self.real_time():
            return super().dump_ents(*a, **k)

    def nearby(self, *a, **k):
        with self.real_time():
            return super().nearby(*a, **k)

    def off_graph_nodes(self, *a, **k):
        with self.real_time():
            return super().off_graph_nodes(*a, **k)

    def kill_targets(self, *a, **k):
        with self.real_time():
            return super().kill_targets(*a, **k)

    def bug(self, kind, key, title, detail, evidence=None):
        if getattr(self.args, "sim", 0) > 1:
            detail = f"{detail} [seen in a run at simulation speed --sim {self.args.sim:g}: check it at normal speed]"
        return super().bug(kind, key, title, detail, evidence)

    def load_start(self, save):
        """Loads a kept save on the host (the guest follows the host's map). True when both are back in."""
        name = os.path.basename(save)[:-4].rsplit("-", 1)[0]
        folder = f"{self.host.dir}/base/saves"
        os.makedirs(folder, exist_ok=True)
        shutil.copy(save, f"{folder}/{name}.sav")
        self.event(f"loading the start save {name}")
        with self.real_time(game=True):         # loading runs on real time, the settling too
            self.host.send(f"load {name}")
            self.wait(6)
            ok = self.players_in(150)
            self.wait(3)
        self.reloaded = None
        self.sim_mode()
        return ok

    def keep_save(self, seg):
        """After a passed segment: the host saves; the save goes to bot-state/saves/<map>/ with its hash."""
        name = save_name(self.map, seg["id"])
        made = f"{self.host.dir}/base/saves/{name}.sav"
        try:
            os.remove(made)
        except OSError:
            pass
        with self.real_time(game=True):         # writing the file takes real time
            self.host.send(f"save {name}")
            written = self.wait_for(lambda: os.path.exists(made) and os.path.getsize(made) > 0, 20)
            if written:
                self.wait(1.5)
        if not written:
            self.event(f"the save {name} was not written", "warn")
            return False
        base = kept_base(SAVES_DIR, self.pb, seg["id"])
        os.makedirs(os.path.dirname(base), exist_ok=True)
        tmp = f"{base}.sav.{os.getpid()}.tmp"
        shutil.copy(made, tmp)
        os.replace(tmp, base + ".sav")
        write_json(base + ".json", {"hash": segment_hash(self.pb, seg["id"]), "build": self.build, "run": self.run_id,
                                    "at": now(), "host": self.host.origin(), "guest": self.guest.origin()})
        return True

    def play_segment(self, seg):
        self.current_seg = seg
        started, refused0 = self.mark(), sum(len(s.refused) for s in self.sides)
        since = now()            # the event list keeps only its last 200: filter by time
        deaths0 = self.host.deaths + self.guest.deaths
        self.reloaded = None
        self.dump_ents(self.host, f"seg-{seg['id']}-start")
        limit = seg.get("timeout", 600)
        for j, step in enumerate(seg["steps"]):
            self.step_index = j
            self.step_text = f"[{seg['id']}] " + (step.get("text") or f"{step['do']} {step.get('at', '')}")
            self.event(f"step {seg['id']}.{j + 1}/{len(seg['steps'])}: {self.step_text}")
            before = self.map
            ok = self.run_step(step)
            if getattr(self, "reloaded", None):
                return "failed", f"step {j + 1}: the game reloaded (both players died?)"
            if self.host.state and self.host.state.get("map") != before:
                break           # left the level: the done check says if that was the end
            if not ok and not step.get("optional"):
                refused = [c for s in self.sides for c in s.refused][refused0:]
                stuck = [e["text"] for e in self.events if e["at"] >= since and "stuck" in e["text"].lower()]
                return "failed", f"step {j + 1} ({step.get('text') or step['do']}) did not work" + (
                    f"; last trouble: {stuck[-1][:200]}" if stuck else "") + (
                    f"; the walking code wanted to cheat: {refused[-3:]}" if refused else "")
            if self.game_elapsed(started) > limit:     # the limit is in game seconds
                return "failed", f"over the segment's {limit} s at step {j + 1}"
        if not self.wait_for(lambda: self.condition(seg["done"]), seg.get("done_timeout", 30)):
            return "failed", f"steps done, but its done condition {json.dumps(seg['done'])} does not hold"
        deaths = self.host.deaths + self.guest.deaths - deaths0
        took = f"{int(self.game_elapsed(started))} s" + (
            f" ({int(time.time() - started[1])} s real)" if getattr(self, "speed", 1.0) > 1.0 else "")
        return "passed", took + (f", {deaths} deaths" if deaths else "")

    def play_map(self):
        self.map_started = time.time()
        self.route = {"kind": "playbook", "steps": []}
        self.tasks = None
        self.step_text = "waiting for both players in the world"
        if not self.pb or validate(self.pb):
            self.event(f"no usable playbook for {self.map}: {validate(self.pb) if self.pb else 'none'}", "warn")
            return None
        if not self.players_in(150):
            self.bug("join", "world", "both players were not in the map together after 150 s", "")
            return None
        # sim speed before the intro cutscene: the game puts timescale back to 1 when the cutscene ends, and the game
        # clock (count_game_time) sets it again within a second
        self.sim_mode()
        self.wait_for(lambda: not (self.host.state or {}).get("inCamera"), 90)
        self.wait(2)
        segs = self.pb["segments"]
        index = start_index(self.pb, self.args.segment, build=self.build)
        if self.args.segment and index > 0 and not saves_on():
            # loading a co-op save is off (bot-state/settings.json "playbook_saves": false, e.g. while a load bug is
            # open): every run plays from the level start, the segments before --segment as its lead-in
            self.event(f"starting saves are off: the level start, then up to {self.args.segment}", "warn")
            index = 0
        elif self.args.segment and segs[index]["id"] != self.args.segment:
            self.event(f"no usable save before {self.args.segment}: starting at {segs[index]['id']}", "warn")
            if self.args.only:
                self.seg_event(segs[[s['id'] for s in segs].index(self.args.segment)], "untested",
                               "its start save is missing or out of date: the segments before it must pass first")
                return None
        if index > 0:
            save = find_save(self.pb, segs[index - 1]["id"], build=self.build)
            if not self.load_start(save):
                # never again: the next run starts from the segment before (or the level start)
                for ext in (".sav", ".json"):
                    try:
                        os.replace(save[:-4] + ext, save[:-4] + ext + ".bad")
                    except OSError:
                        pass
                self.record(segs[index], "failed", "its start save did not load with both players back (set aside)")
                return None
        self.route = {"kind": "playbook", "steps": [st for s in segs for st in s["steps"]]}
        for seg in segs[index:]:
            status, why = self.play_segment(seg)
            if status == "passed" and seg["done"].get("type") not in END_TYPES and not self.keep_save(seg):
                status, why = "failed", f"{why}; but the game did not write the save after it"
            self.record(seg, status, why)
            if status != "passed":
                break
            if seg["done"].get("type") not in END_TYPES:
                self.dump_ents(self.host, f"seg-{seg['id']}-end")
            if self.args.only and seg["id"] == (self.args.to or self.args.segment):
                break
            if self.args.to and seg["id"] == self.args.to:
                break
        self.finish_map()
        h = self.host.state or {}
        return h.get("map") if h.get("map") and h.get("map") != self.map and not self.args.only else None

    def record(self, seg, status, why):
        self.seg_event(seg, status, why)
        self.current_seg = None
        if getattr(self.args, "sim", 0) > 1 and status != "passed":
            # a failure at simulation speed is not the run of record: segwriter plays it again at normal speed
            self.event(f"segment {seg['id']} {status} at --sim {self.args.sim:g}: not recorded", "warn")
            return
        if not self.args.trial:
            record_result(self.map, self.pb, seg, status, why, self.run_id, suffix=self.suffix)

    def save_map_result(self, result, note=""):
        if self.current_seg is not None:
            # the run broke off inside a segment (a crash, a hang, the time limit): that segment failed
            self.record(self.current_seg, "failed", f"the run ended inside it: {note}")
        if self.args.trial or self.args.proof or (getattr(self.args, "sim", 0) > 1 and result != "passed"):
            self.event(f"map {self.map}: {result} {note} (a trial, proof or simulation-speed failure: status.json "
                       f"not touched)", "result")
            return
        super().save_map_result(result, note)

    def finish_map(self):
        if self.args.trial or self.args.proof:
            return
        passed, total, first = summary(self.map, self.pb)
        last = self.outcome[-1] if self.outcome else None
        left = bool((self.host.state or {}).get("map")) and (self.host.state or {}).get("map") != self.map
        teleports = len(self.host.cheats) + len(self.guest.cheats)
        with locked(STATUS):
            status = S.load_status()
            entry = status["maps"].setdefault(self.map, {})
            entry["segments"] = f"{passed}/{total} passed"
            entry["playbook"] = {"passed": passed, "total": total, "firstOpen": first, "run": self.run_id, "at": now(),
                                 "last": last}
            write_json(STATUS, status)
        if left and passed == total and teleports == 0 and not self.args.segment:
            self.save_map_result("passed", f"playbook: all {total} segments on foot, 0 cheat commands")
        elif last and last[1] != "passed":
            self.save_map_result("failed", f"playbook: segment {last[0]} {last[1]}: {last[2]}")


# ------------------------------------------------------------------ command line

def build_parser():
    parser = S.build_parser()
    # the guest resends its connect for 15 s (code/coop/coop_link.cpp), so it can start right after the host
    parser.set_defaults(guest_delay=2)
    parser.add_argument("--playbook", default=None, help="a playbook file in place of playbooks/<map>.json")
    parser.add_argument("--segment", default=None, help="start at this segment (from the save before it)")
    parser.add_argument("--to", default=None, help="stop after this segment")
    parser.add_argument("--only", action="store_true", help="play only --segment (to --to)")
    parser.add_argument("--trial", action="store_true", help="a trial: no results or status written")
    parser.add_argument("--sim", type=float, default=0, help="simulation mode: game clock this many times faster, no drawing (1: normal speed, no drawing)")
    parser.add_argument("--proof", action="store_true", help="a proof of a draft: results and saves kept, status.json not touched")
    return parser


def run_main(argv):
    args = build_parser().parse_args(argv)
    S.RESPAWN_DELAY = args.respawn_delay
    S.TEST_LOADOUT = 0 if args.no_test_loadout else 1
    if args.until_map is None:
        args.until_map = args.map
    sup = PlaybookSupervisor(args)

    def stop(*_):
        sup.stopping = True
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    final = sup.run()
    print("RESULT:", final, "| segments:", sup.outcome, "| bugs:", sup.bugs_this_run)
    return sup


def try_main(argv):
    """One strict trial of a segment, headless, under the helper run lock: prints what Claude needs to judge it."""
    p = argparse.ArgumentParser(prog="playbook.py try")
    p.add_argument("--map", required=True)
    p.add_argument("--segment", required=True)
    p.add_argument("--to", default=None)
    p.add_argument("--playbook", required=True)
    p.add_argument("--port", type=int, default=int(os.environ.get("BOT_TRY_PORT", 29940)))
    p.add_argument("--minutes", type=float, default=6)
    p.add_argument("--app", default=os.environ.get("BOT_APP", S.DEFAULT_APP))
    p.add_argument("--sim", type=float, default=float(os.environ.get("BOT_SIM") or 8),
                   help="game speed of the trial (8: eight times faster, no drawing; 0: normal)")
    a = p.parse_args(argv)
    pb = load_playbook(a.map, a.playbook)
    errors = validate(pb) if pb else ["the playbook file does not parse"]
    if errors:
        print("INVALID PLAYBOOK:\n- " + "\n- ".join(errors))
        return 2
    if a.segment not in [s["id"] for s in pb["segments"]]:
        print(f"no segment '{a.segment}' in {a.playbook}")
        return 2
    state = os.environ.get("BOT_STATE_DIR") or f"{ROOT}/bot-state/segjobs/try-state"
    env = dict(os.environ, BOT_STATE_DIR=state, BOT_LANE="0")
    cmd = [sys.executable, os.path.abspath(__file__), "--map", a.map, "--segment", a.segment, "--only", "--trial",
           "--playbook", os.path.abspath(a.playbook), "--port", str(a.port), "--max-minutes", str(a.minutes),
           "--app", a.app] + (["--to", a.to] if a.to else []) + (["--sim", str(a.sim)] if a.sim else [])
    from oscompat import fcntl
    try:
        os.remove(f"{state}/live.json")         # a runner that dies at start-up must not leave the last trial's verdict
    except OSError:
        pass
    with open(os.environ.get("BOT_RUN_LOCK", RUN_LOCK) + ".lock", "a") as lock:
        deadline = time.time() + 60
        while True:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError:
                if time.time() > deadline:
                    print("BUSY: another trial holds the game lock; try again in a minute")
                    return 3
                time.sleep(3)
        proc = subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                start_new_session=True)

        def stop(*_):
            # the trial's runner stops its own two games on SIGTERM; never leave them running on the try port
            try:
                oscompat.killpg(proc.pid)
            except OSError:
                pass
            try:
                proc.wait(60)
            except subprocess.TimeoutExpired:
                oscompat.killpg(proc.pid, hard=True)
            sys.exit(4)
        signal.signal(signal.SIGTERM, stop)
        signal.signal(signal.SIGINT, stop)
        signal.signal(signal.SIGHUP, stop)
        try:
            stdout, stderr = proc.communicate(timeout=a.minutes * 60 + 90)
        except subprocess.TimeoutExpired:
            print("TIMEOUT: the trial ran over its time and was stopped")
            stop()
        out = subprocess.CompletedProcess(cmd, proc.returncode, stdout, stderr)
    live = read_json(f"{state}/live.json", {}) or {}
    run_dir = live.get("runDir", "")
    segs = [json.loads(x) for x in open(f"{run_dir}/segments.jsonl")] if os.path.exists(f"{run_dir}/segments.jsonl") else []
    events = [json.loads(x)["text"] for x in open(f"{run_dir}/events.jsonl")] if os.path.exists(f"{run_dir}/events.jsonl") else []
    print("SEGMENTS:", json.dumps(segs, indent=1) if segs else "none finished (see the events)")
    print("FINAL:", live.get("final"))
    for name, side in (live.get("sides") or {}).items():
        st = side.get("state") or {}
        print(f"{name.upper()} at end: origin {st.get('origin')} health {st.get('health')} weapon {st.get('weapon')} "
              f"forcePower {st.get('forcePower')} objectives {st.get('objectives')} last: {st.get('lastEvent')}")
    print(f"RUN FOLDER: {run_dir} (events.jsonl, host.log, guest.log, seg-*-start-host.jsonl = entities at the start)")
    print("EVENTS (last 80):")
    for text in events[-80:]:
        print("  " + text)
    if out.returncode not in (0, None):
        print("RUNNER OUTPUT (tail):\n" + "\n".join(out.stdout.splitlines()[-15:] + out.stderr.splitlines()[-15:]))
    return 0 if segs and all(s["status"] == "passed" for s in segs) else 1


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "try":
        sys.exit(try_main(sys.argv[2:]))
    run_main(sys.argv[1:])
