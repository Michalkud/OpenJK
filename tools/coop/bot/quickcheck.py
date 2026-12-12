#!/usr/bin/env python3
"""Quick check: does co-op work on every level? Two bots are teleported through each level, several levels at once.

  quickcheck.py [--lanes 6] [--maps a,b] [--app APP]     the whole campaign (or some levels), then a report
  quickcheck.py one --map M --port P --out FILE          one level (the runner starts these)

Per level, at normal speed and without drawing: both players meet, the tour (the level's task route, every walk a
teleport, god mode), the guest dies and must come back, the host saves and loads and both must be back, they leave by
the level's own exit (else coop_skiplevel, reported) and both must stand in the next level. The supervisor's rules
(crash, hang, lost link, engine error, host and guest disagreeing) run all the time.

Verdicts: works / suspect / broken (design: docs/superpowers/specs/2026-12-10-quick-check-design.md). A level that does
not work is played once more; trouble seen only once is "flaky". Everything goes to bot-state/quickcheck/<stamp>/:
teleported results never touch status.json or the real bug list.
"""
import argparse
import json
import math
import os
import signal
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.environ.get("JEDI_COOP_ROOT", os.path.expanduser("~/jedi-coop"))
QC_DIR = f"{ROOT}/bot-state/quickcheck"
HARD = ("crash", "hang", "disconnect", "error", "coop", "join", "transition", "respawn", "load")
TRIGGERS = {"yavin_courtyard": [("Walk up to the door", "final_squad")]}    # spawns Desann, whom the next scene needs
LOST_FIGHT = {"artus_topside"}      # its end scene is a fight Kyle must lose: not in god mode
END_SCENE = {"ns_starpad": "cinematic20_script"}      # after the nine of Reelo's thugs
TOUR_SECONDS = 480          # the tour of one level is cut after this
BASE_PORT = 30300


# ------------------------------------------------------------------ one level

def one_level(argv):
    sys.path.insert(0, HERE)
    import supervisor as S

    class QuickCheck(S.Supervisor):
        result, note = None, ""
        tour_done = tour_total = effects_ok = effects_bad = 0
        missed, left_by, reloads, stages = [], "", 0, {}
        pictures, photos, drawing, drawn_since = False, {}, False, 0

        # Photos for the bug board (dashboard /bugs). The games do not draw (r_norefresh), but for 2 s in every 12, so
        # there is always a fresh picture from before a crash; after a bug they draw until its picture is taken.
        def tick(self):
            try:
                super().tick()
            finally:
                self.take_photos()

        def take_photos(self):
            if not self.pictures:
                return
            t = time.time()
            due = [i for i, at in self.photos.items() if at]
            want = bool(due) or t % 12 < 2
            if want != self.drawing:
                self.drawing, self.drawn_since = want, t
                for side in self.sides:
                    side.send(f"r_norefresh {0 if want else 1}")
            for photo_id in due:
                if want and t - max(self.photos[photo_id], self.drawn_since) > 2.5:
                    self.keep_photo(photo_id)

        def keep_photo(self, photo_id):
            self.photos[photo_id] = 0
            for side in self.sides:
                try:
                    os.makedirs(f"{S.STATE_DIR}/photos", exist_ok=True)
                    S.shutil.copy(side.frame_file, f"{S.STATE_DIR}/photos/{photo_id}-{side.name}.jpg")
                except OSError:
                    pass

        def bug(self, kind, key, title, detail, evidence=None):
            bug_id = super().bug(kind, key, title, detail, evidence)
            self.photos.setdefault(bug_id, time.time())
            return bug_id

        # results stay out of status.json
        def save_map_result(self, result, note=""):
            self.result, self.note = result, note

        def jump_to(self, side, point):
            o = side.origin()       # exactly there: a switch or a panel is pressed from where the route stands
            if o and math.dist(o[:2], point[:2]) <= 6 and abs(o[2] - point[2]) < 24:
                return
            side.send("bot_stop")
            side.shortcuts += 1
            self.trail.setdefault(side.name, S.collections.deque()).clear()
            self.teleport(side, point)

        def go(self, sides, point, radius, timeout, allow_shortcut=True):
            """Every walk is a teleport."""
            if self.left_map():
                return False
            for side in sides:
                self.jump_to(side, point)
            self.wait(0.9)
            return not self.left_map()

        def both_in(self, mapname=None, timeout=120):
            want = mapname or self.map
            return self.wait_for(lambda: all(
                s.state and s.state.get("map") == want and (args.solo or s.state.get("partnerInWorld"))
                and time.time() - s.state_seen < 2 and s.state.get("time", 0) > 3000 for s in self.sides), timeout)

        def cutscene_over(self, timeout=90):
            return self.wait_for(lambda: self.left_map() or not any(
                (s.state or {}).get("inCamera") for s in self.sides), timeout)

        def left_map(self):
            m = (self.host.state or {}).get("map")
            return bool(m) and m != self.map

        def god_on(self, sides):
            for side in sides:
                for _ in range(2):
                    try:
                        size = os.path.getsize(side.log_file)
                        side.send("god")
                        self.wait(1.0)
                        with open(side.log_file, "rb") as f:
                            f.seek(size)
                            said = f.read()
                    except OSError:
                        break
                    if b"godmode ON" in said:
                        break
                else:
                    self.event(f"{side.name}: no god mode", "warn")

        def god_off(self, sides):
            for side in sides:
                for _ in range(2):      # "god" switches, and a save keeps it: on, then off
                    try:
                        size = os.path.getsize(side.log_file)
                        side.send("god")
                        self.wait(1.0)
                        with open(side.log_file, "rb") as f:
                            f.seek(size)
                            said = f.read()
                    except OSError:
                        break
                    if b"godmode OFF" in said:
                        break

        def lose_fight(self):
            self.cutscene_over(60)
            if self.left_map():
                return
            self.step_text = "the last fight: lost on purpose, as the story wants it"
            self.event(self.step_text)
            self.god_off(self.sides)
            end = time.time() + 120
            while time.time() < end and not self.left_map():
                foe = [e["origin"] for e in self.dump_ents(self.host, "fight") if e.get("isClient") and e["num"] > 1
                       and "desann" in str(e.get("targetname", "")) and e.get("health", 0) > 0]
                if foe:                 # a bot does not walk up to the enemy
                    for n, side in enumerate(self.sides):
                        self.teleport(side, [foe[0][0] + (90 if n else -90), foe[0][1], foe[0][2]])
                self.wait_for(self.left_map, 8)

        def clear_exit(self, at):
            """The exit's place, but not on top of an NPC (a teleport kills it: bespin_undercity's droid ends the level)."""
            ents = self.dump_ents(self.host, "exit")
            npcs = [e["origin"] for e in ents if e.get("isClient") and e["num"] > 1 and e.get("health", 0) > 0
                    and abs(e["origin"][2] - at[2]) < 80]
            if all(math.dist(n[:2], at[:2]) > 44 for n in npcs):
                return at
            spots = []
            for e in ents:
                if e["classname"].startswith("trigger") and all(
                        abs(c - a) <= z / 2 + 8 for c, a, z in zip(e["center"], at, e["size"])):
                    cx, cy, w, h = e["center"][0], e["center"][1], e["size"][0] / 2 + 8, e["size"][1] / 2 + 8
                    spots += [[cx + w * i / 4, cy + h * j / 4, at[2]] for i in range(-4, 5) for j in range(-4, 5)]
            spots = [p for p in spots if all(math.dist(n[:2], p[:2]) > 44 for n in npcs)]
            if not spots:
                self.event(f"an NPC stands in the exit at {at} and there is no room next to it", "warn")
                return at
            return min(spots, key=lambda p: math.dist(p, at))

        # -------------------------------------------------- the stages

        def tour_step(self, step):
            """One step of the task route, shortened. True/False: its check held or not; None: it had none."""
            step = dict(step)
            do, until = step["do"], step.get("until")
            if do == "leg":
                step = {"do": "goto", "who": step.get("who", "both"), "at": step["to"]}
            elif do == "ride":
                step = {"do": "goto", "who": step.get("who", "both"), "at": step["off"]}
            elif do == "wait":
                if "seconds" in step:
                    step["seconds"] = min(step["seconds"], 5)
                elif until.get("type") == "enemies_dead":
                    super().run_step({"do": "kill_npc", "unless": until, "timeout": 1, "after": 1.0})
                    step["timeout"] = 3
                elif until.get("type") not in ("camera_off", "map", "game_end", "game_ended"):
                    step["timeout"] = min(step.get("timeout", 60), 6)
            elif do == "use":
                step["until_timeout"] = min(step.get("until_timeout", 10), 5)
            if do == "use" and until:
                # hands off the fight while pressing, and again when the press missed
                for side in self.sides:
                    side.send("bot_fight 0")
                ok = self.condition(until)
                for _ in range(3):
                    if ok or self.left_map():
                        break
                    ok = super().run_step(step)
                for side in self.sides:
                    side.send("bot_fight 1")
                return bool(ok)
            ok = super().run_step(step)
            return ok if until else None

        def tour(self):
            route = S.read_json(f"{HERE}/tasks/{self.map}.route.json") or {"steps": []}
            # the "on the way" walks lead to the next step's place: the teleport goes there anyway
            steps = [s for s in route["steps"] if not (s.get("text") or "").startswith("on the way")
                     and s["do"] not in ("skip", "checkpoint")]
            exits = [s for s in steps if s["do"] == "exit"]
            steps = [s for s in steps if s["do"] != "exit"]
            # a tail that fires or waits for the level change belongs to leaving, not to the tour
            tail = []
            while steps and (steps[-1].get("until") or {}).get("type") == "map" or (
                    steps and steps[-1]["do"] == "fire" and tail):
                tail.insert(0, steps.pop())
            self.route = {"kind": "quick check", "steps": steps + tail + exits}
            self.tour_total = len(steps)
            end = time.time() + TOUR_SECONDS
            for i, step in enumerate(steps):
                if time.time() > end or self.left_map() or self.game_end_line:
                    break
                self.step_index, self.step_text = i, step.get("text") or f"{step['do']} {step.get('at', '')}"
                self.event(f"tour {i + 1}/{len(steps)}: {self.step_text}")
                for text, target in TRIGGERS.get(self.map, ()):
                    if text in self.step_text:
                        super().run_step({"do": "fire", "target": target, "timeout": 2, "after": 2.0})
                ok = self.tour_step(step)
                self.cutscene_over(60)
                if ok is False:
                    self.effects_bad += 1
                    self.missed.append(self.step_text[:100])
                elif ok:
                    self.effects_ok += 1
                self.tour_done = i + 1
            for side in self.sides:         # a tour cut inside an aiming or a hold-fire stretch
                side.send("bot_look off")
                side.send("bot_fight 1")
            return exits + tail

        def settle(self):
            """Both stand still together at normal speed, longer than the disagreement rules wait."""
            self.step_text = "standing still: do both games agree?"
            self.event(self.step_text)
            self.wait_for(lambda: self.left_map() or self.game_end_line, 26)

        def check_respawn(self):
            self.step_text = "the guest dies and comes back"
            self.event(self.step_text)
            self.wait(6)            # the game refuses "kill" for 5 s after a spawn
            before = self.guest.deaths
            self.guest.send("kill")
            if not self.wait_for(lambda: self.guest.deaths > before, 10):
                self.event("the guest did not die on 'kill': not checked", "warn")
                return "not checked"
            ok = self.wait_for(lambda: self.left_map() or (self.guest.state or {}).get("health", 0) > 0, 45)
            if not ok:
                self.bug("respawn", "guest", "the guest did not come back within 45 s after a death", "")
                return "failed"
            self.god_on([self.guest])
            return "ok"

        def check_load(self):
            self.step_text = "save and load"
            self.event(self.step_text)
            self.cutscene_over(60)
            if self.left_map():
                return "not checked"
            made = f"{self.host.dir}/base/saves/qc.sav"
            try:
                os.remove(made)             # the one of the first check
            except OSError:
                pass
            self.host.send("save qc")
            if not self.wait_for(lambda: os.path.exists(made) and os.path.getsize(made) > 0, 15):
                self.event("the save was not written: not checked", "warn")
                return "not checked"
            self.wait(2)
            self.host.send("load qc")
            self.wait(6)
            if not self.both_in(timeout=90):
                self.bug("load", "world", "both players were not back within 90 s after loading a save",
                         f"host {(self.host.state or {}).get('map')}, guest {(self.guest.state or {}).get('map')}")
                return "failed"
            self.wait(3)
            self.god_on(self.sides)
            return "ok"

        def leave(self, exits):
            """Out of the level: its own way first, then the game's skip."""
            self.step_text = "leaving the level"
            for step in exits:
                if self.left_map() or self.game_end_line:
                    break
                self.event(f"exit: {step.get('text')}")
                if step["do"] == "exit" and step.get("at"):
                    step = dict(step, at=self.clear_exit(step["at"]))
                if self.map in LOST_FIGHT:
                    for side in self.sides:
                        self.teleport(side, step["at"])
                    if self.wait_for(lambda: self.left_map() or any((s.state or {}).get("inCamera") for s in self.sides), 8):
                        self.lose_fight()
                        continue
                super().run_step(dict(step, load=min(step.get("load", 60), 60), timeout=min(step.get("timeout", 60), 60)))
                if self.left_map() or self.game_end_line or not step.get("at"):
                    continue
                # the route's place may lie behind the trigger (a walk crosses it, a teleport does not): into it
                for e in self.dump_ents(self.host, "exit"):
                    if e["classname"].startswith("trigger") and not e["svFlags"] & 2 and e["classname"] != "trigger_hurt" \
                            and max(abs(a - b) for a, b in zip(e["center"], step["at"])) < 200:
                        low, high = e["center"][2] - e["size"][2] / 2, e["center"][2] + e["size"][2] / 2
                        z = step["at"][2] if low - 20 < step["at"][2] < high else e["center"][2]
                        for side in self.sides:
                            self.teleport(side, [e["center"][0], e["center"][1], z])
                        if self.wait_for(lambda: self.left_map() or self.game_end_line or any(
                                (s.state or {}).get("inCamera") for s in self.sides), 8):
                            self.wait_for(lambda: self.left_map() or self.game_end_line, 60)
                            break
            if self.left_map() or self.game_end_line:
                return "own exit"
            if self.map in END_SCENE:       # a fight no bot can win sets off the scene that ends the level: the scene itself
                self.event(f"SHORTCUT host: the level's last scene ({END_SCENE[self.map]}) fired", "shortcut")
                super().run_step({"do": "fire", "target": END_SCENE[self.map], "timeout": 2, "after": 1.0})
                if self.wait_for(lambda: self.left_map() or self.game_end_line, 150):
                    return "own exit"
            if self.map == "yavin_final":
                return "own exit" if self.finish_game() else "not left"
            self.photos.setdefault(f"{self.map}-exit", time.time())
            ents = self.dump_ents(self.host, "exit-failed")     # evidence: where the triggers and the players are
            for step in exits:
                if step.get("at"):
                    near = [(e["num"], e["classname"], e["targetname"], e["target"], e["center"], e["size"], e["svFlags"])
                            for e in ents if e["classname"].startswith("trigger")
                            and max(abs(a - b) for a, b in zip(e["center"], step["at"])) < 200]
                    self.event(f"exit evidence: wanted {step['at']}, Kyle at {self.host.origin()}, Jan at "
                               f"{self.guest.origin()}, triggers there: {near}", "warn")
            self.wait(6)            # its picture
            if self.left_map():
                return "own exit"
            self.event("SHORTCUT host: the exit did not work, coop_skiplevel", "shortcut")
            self.host.send("coop_skiplevel")
            return "skip" if self.wait_for(self.left_map, 90) else "not left"

        def finish_game(self):
            """The last level ends when Desann dies: hurt every Desann there is until the credits run."""
            super().run_step({"do": "fire", "target": "real_desann", "timeout": 2, "after": 4.0})
            end = time.time() + 60
            while time.time() < end and not self.game_end_line and not any(
                    (s.state or {}).get("inCamera") for s in self.sides):
                for e in self.dump_ents(self.host, "desann"):
                    if e.get("isClient") and e.get("targetname") != "fakedesann" and "desann" in str(e.get("npcType", "")).lower() and e.get("health", 0) > 0:
                        self.host.send(f"coop_hurt {e['num']} {e['health'] + 100}")
                self.wait(5)
            if not self.game_end_line and not any((s.state or {}).get("inCamera") for s in self.sides):
                self.event("SHORTCUT host: the real Desann did not die, the end scene fired", "shortcut")
                super().run_step({"do": "fire", "target": "run_cin35_spawner", "timeout": 2, "after": 1.0})
            return bool(self.wait_for(lambda: self.game_end_line, 150))

        def arrive(self):
            """Both stand in the next level, linked, for a while."""
            if self.game_end_line:
                return "game end"
            nxt = self.host.state.get("map")
            if not self.both_in(nxt, 150):
                self.bug("transition", "next", f"both players did not arrive in {nxt} within 150 s",
                         f"host {(self.host.state or {}).get('map')}, guest {(self.guest.state or {}).get('map')}")
                return "failed"
            self.event(f"both arrived in {nxt}")
            self.wait(10)
            return nxt

        def play_map(self):
            self.map_started = time.time()
            self.step_text = "waiting for both players in the world"
            level = self.map
            if not self.both_in():
                self.bug("join", "world", "both players were not in the map together after 120 s",
                         f"host {(self.host.state or {}).get('map')}, guest {(self.guest.state or {}).get('map')}")
                self.result = "done"
                return None
            for side in self.sides:
                side.send("r_norefresh 1")
                side.send("r_streamMsec 1000")
            self.pictures = True
            self.stages["join"] = "ok"
            self.cutscene_over()
            if not self.left_map():
                self.wait(2)
                self.god_on(self.sides)
                # dying and loading first: a tour can set off the level's end. Both again after it, with doors open
                # and scripts run, when the level is still there
                if not args.solo:
                    self.stages["respawn"] = self.check_respawn()
                if not args.solo and not self.left_map():
                    self.stages["load"] = self.check_load()
                exits = self.tour()
                self.stages["tour"] = f"{self.tour_done}/{self.tour_total}"
                if args.solo:
                    self.result = "done"
                    return None
                if not self.left_map() and not self.game_end_line:
                    self.cutscene_over(60)
                    self.settle()
                    if not self.left_map() and self.stages["load"] != "failed":
                        again = self.check_load()
                        if again == "failed" or self.stages["load"] == "not checked":
                            self.stages["load"] = again
            else:
                exits = []
            self.stages["exit"] = self.leave(exits)
            if self.stages["exit"] == "not left":
                self.bug("transition", "exit", f"{level} could not be left, not even with coop_skiplevel", "")
            else:
                self.stages["arrive"] = self.arrive()
            self.result = "done"
            return None

    parser = S.build_parser()
    parser.add_argument("--out", required=True)
    parser.add_argument("--solo", action="store_true")
    args = parser.parse_args(argv)
    # the guest joins after the host's level is up, as the brother does
    S.RESPAWN_DELAY, S.TEST_LOADOUT = 0, 1
    sup = QuickCheck(args)
    if args.solo:       # the host alone, what the same tour does without a partner: nobody plays the guest
        class NoGuest:
            name = "guest"
            start = stop = lambda self, *a, **k: None

            def __getattr__(self, key):
                return getattr(sup.host, key)
        sup.guest, sup.sides = NoGuest(), [sup.host]

    def stop(*_):
        sup.stopping = True
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    level, started = args.map, time.time()
    final, error = "", None
    try:
        final = sup.run()
    except Exception as e:                  # the tool broke, not the game: said so in the report
        import traceback
        error = traceback.format_exc()[-1500:]
        final = f"tool error: {type(e).__name__}: {e}"
    for photo_id in [i for i, at in sup.photos.items() if at]:
        sup.keep_photo(photo_id)            # a crash ended the run before its picture: the last one drawn
    bugs = []
    for bug_id in sup.bugs_this_run:
        b = S.read_json(f"{S.BUGS_DIR}/{bug_id}.json") or {}
        known = S.read_json(f"{ROOT}/bot-state/bugs/{bug_id}.json") or {}
        bugs.append({"id": bug_id, "kind": b.get("kind"), "title": b.get("title"), "detail": str(b.get("detail"))[:300],
                     "step": b.get("step"), "known": known.get("status")})
    S.write_json(args.out, {
        "map": level, "seconds": round(time.time() - started), "final": final, "finished": sup.result == "done",
        "stages": sup.stages, "bugs": bugs, "effects": [sup.effects_ok, sup.effects_bad], "missed": sup.missed[:40],
        "photos": sorted(sup.photos), "at": S.now(), "deaths": sup.host.deaths + sup.guest.deaths, "run": sup.run_dir, "error": error})
    return 0


# ------------------------------------------------------------------ the whole campaign

def verdict(doc):
    """("works"|"suspect"|"broken"|"tool error", [reasons]) of one level's result."""
    if not doc:
        return "tool error", ["no result file"]
    if doc.get("error"):
        return "tool error", [doc["final"]]
    hard = [b for b in doc["bugs"] if b["kind"] in HARD]
    # a disagreement looked into before and found to be no bug (bot-state/bugs) does not count again
    soft = [b for b in doc["bugs"] if b["kind"] not in HARD and b.get("known") != "not a bug"]
    why = [f"{b['title']}" for b in hard + soft]
    if hard:
        return "broken", why
    if not doc["finished"]:
        return "suspect", why + [doc["final"]]
    untested = [k for k in ("respawn", "load") if doc["stages"].get(k) in (None, "not checked")]
    if untested and doc["map"] != "valley":         # valley is one cutscene
        why.append(f"not tested: {' and '.join(untested)}")
    if doc["stages"].get("exit") == "skip":
        why.append("its own exit did not work for the bots (left with coop_skiplevel)")
    return ("suspect" if why else "works"), why


def overall(docs):
    """One level's verdict from its one or two plays: trouble seen only once still counts, as flaky."""
    got = [verdict(d) for d in docs]
    if not got:
        return "not played", []
    v, why = got[-1]
    if len(got) > 1 and v != got[0][0]:
        why = [f"flaky: {got[0][0]}, then {v}"] + got[0][1] + why
        v = "broken" if "broken" in (got[0][0], v) else "suspect"
    return v, why


def build_of():
    """The commit the tested game was built from, as far as the bot branch says."""
    try:
        return subprocess.run(["git", "-C", f"{ROOT}/wt/bot", "log", "-1", "--format=%h"], capture_output=True,
                              text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""


def campaign(argv):
    sys.path.insert(0, HERE)
    from common import CAMPAIGN, journal, read_json, write_json
    p = argparse.ArgumentParser()
    p.add_argument("--lanes", type=int, default=6)
    p.add_argument("--maps", default=None)
    p.add_argument("--app", default=None)
    p.add_argument("--max-minutes", type=float, default=15, help="per level")
    p.add_argument("--solo", action="store_true", help="the tours by the host alone, to compare with (no verdicts)")
    p.add_argument("--no-repeat", action="store_true", help="do not play a level that failed a second time")
    args = p.parse_args(argv)
    maps = args.maps.split(",") if args.maps else list(CAMPAIGN)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    folder = f"{QC_DIR}{'-solo' if args.solo else ''}/{stamp}"
    os.makedirs(folder)
    write_json(f"{folder}/meta.json", {"maps": maps, "build": build_of(), "lanes": args.lanes, "pid": os.getpid()})
    started, procs, lock, stopping = time.time(), {}, threading.Lock(), []
    docs = {m: [] for m in maps}

    def stop(*_):
        stopping.append(1)
        for proc in list(procs.values()):
            if proc.poll() is None:
                proc.send_signal(signal.SIGTERM)
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)

    def play(mapname, lane, attempt):
        out, state = f"{folder}/{mapname}-{attempt}.json", f"{folder}/state-{mapname}-{attempt}"
        cmd = [sys.executable, os.path.abspath(__file__), "one", "--map", mapname, "--port", str(BASE_PORT + 10 * lane),
               "--out", out, "--max-minutes", str(args.max_minutes)] + (["--app", args.app] if args.app else []) + (
            ["--solo"] if args.solo else [])
        with open(f"{folder}/{mapname}-{attempt}.log", "w") as log:
            proc = procs[lane] = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                                                  env=dict(os.environ, BOT_STATE_DIR=state, BOT_LANE=str(50 + lane)))
            try:
                proc.wait(args.max_minutes * 60 + 120)
            except subprocess.TimeoutExpired:
                proc.send_signal(signal.SIGTERM)
                proc.wait(60)
        doc = read_json(out)
        docs[mapname].append(doc)
        v, why = verdict(doc)
        print(f"[{time.strftime('%H:%M:%S')}] {mapname:17} {v:10} {(doc or {}).get('seconds', '?')} s  "
              f"{'; '.join(why)[:170]}", flush=True)

    def round_of(names, attempt):
        queue = list(names)

        def lane_loop(lane):
            time.sleep(lane * 4)            # loading a level is the heavy part
            while not stopping:
                with lock:
                    if not queue:
                        return
                    mapname = queue.pop(0)
                play(mapname, lane, attempt)
        threads = [threading.Thread(target=lane_loop, args=(n,)) for n in range(min(args.lanes, len(queue)))]
        for t in threads:
            t.start()
        while any(t.is_alive() for t in threads):
            time.sleep(0.5)

    journal("run", f"quick check starts: {len(maps)} levels, {args.lanes} at a time")
    round_of(maps, 1)
    again = [m for m in maps if docs[m] and verdict(docs[m][-1])[0] != "works"]
    if again and not args.solo and not args.no_repeat and not stopping:
        print(f"--- once more: {', '.join(again)}", flush=True)
        round_of(again, 2)

    rows = []
    for m in maps:
        v, why = overall(docs[m])
        last = next((d for d in reversed(docs[m]) if d), {}) or {}
        rows.append({"map": m, "verdict": v, "why": why, "stages": last.get("stages"), "run": last.get("run"),
                     "seconds": last.get("seconds"), "effects": last.get("effects")})
    count = {k: sum(r["verdict"] == k for r in rows) for k in ("works", "suspect", "broken", "tool error", "not played")}
    minutes = round((time.time() - started) / 60, 1)
    head = f"{count['works']} of {len(maps)} levels work, {count['suspect']} suspect, {count['broken']} broken" + (
        f", {count['tool error']} tool errors" if count["tool error"] else "") + f" ({minutes} min)"
    write_json(f"{folder}/report.json", {"at": stamp, "minutes": minutes, "head": head, "levels": rows})
    if not args.solo:
        write_json(f"{QC_DIR}/latest.json", {"folder": folder, "head": head, "levels": rows})
    journal("result", f"quick check: {head}")
    print("\n" + head)
    for r in rows:
        print(f"{r['map']:17} {r['verdict']:10} {json.dumps(r['stages'])}  {'; '.join(r['why'])[:260]}")
    print(f"report: {folder}/report.json")
    return 0


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "one":
        sys.exit(one_level(sys.argv[2:]))
    sys.exit(campaign(sys.argv[1:]))
