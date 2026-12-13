#!/usr/bin/env python3
"""Coop bot supervisor: starts a hidden host and guest, walks both bots through a map's route,
checks the coop rules the whole time and records every bug it sees.

  supervisor.py --map kejim_post [--until-map kejim_base] [--port 29210] [--max-minutes 30]

Nothing here opens a window: the game runs from the LSUIElement copy of the app with vid_hidden.
Results: bot-state/status.json, bot-state/bugs/*.json, bot-state/live.json (heartbeat), bot-runs/<run>/.
"""
import argparse
import glob
import heapq
import json
import math
import os
import re
import shutil
import signal
import subprocess
import sys
import time
import urllib.request
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import (BUGS_DIR, CAMPAIGN, DEFAULT_APP, GAME_BASE, LANE, LIVE, ROUTES_DIR, RUNS_DIR, locked,  # noqa: E402
                    STATE_DIR, journal, load_status, now, read_json, write_json, STATUS)
import worldcheck  # noqa: E402
import linkmem  # noqa: E402
import unstick  # noqa: E402
import collections  # noqa: E402
import copy  # noqa: E402
try:
    import offgraph  # noqa: E402  walking where the waypoint graph does not reach
except Exception:   # an extra: without it every walk goes on as before
    offgraph = None
try:
    import tasklist  # noqa: E402  the level's task list (tasks/<map>.json): live status, bot-state/tasks/ progress
except Exception:   # an extra: without it a run goes on as before
    tasklist = None
# BOT_OFFGRAPH_START=1: also walk off the graph from a spawn 300+ units from floored waypoints (the first walk on a
# map), and jump out of a partner stacked on the same spawn spot. Off by default: it did not yet get both bots out
# of artus_detention's tram, and it would take over ns_starpad's and bespin_streets' first walks, which work today
OFFGRAPH_START = os.environ.get("BOT_OFFGRAPH_START") == "1"
try:
    import walkmap  # noqa: E402  bot-state/nav/<map>.walk.json: walks the waypoints miss, waypoint links no one walks
except Exception:   # an extra: without it every walk goes on as before
    walkmap = None
try:
    import planner  # noqa: E402  the level planner (planner.py): off unless --planner or BOT_PLANNER=1
except Exception:   # an extra: without it everything goes on as before
    planner = None

AUDIO_PORTS = {"host": 8781, "guest": 8782}     # UDP on this Mac: game sound to the dashboard
SEMIF_URL = "http://127.0.0.1:8778/decide"
TICK = 0.25


# Console commands that change the world for the bots instead of the bots playing it (teleports, firing a targetname,
# hurting an NPC, skipping the level, cheats). Every one sent counts against the map's result ("teleports"); a strict
# side (a playbook run) never sends them at all. bot_*, force_*, load and save are play, not cheats.
CHEAT_WORDS = {"setviewpos", "use", "coop_hurt", "coop_skiplevel", "give", "god", "noclip", "notarget", "npc", "kill",
               "setobjective", "devmap", "map"}


# The end of the game (yavin_final: Desann dies, cinematics 35-37, SET_CLOSINGCREDITS, the credits, outcast.roq, the
# menu). The host says "the end credits run" when cg_endcredits latches and closes the link with "game finished" when
# its server shuts down; the guest's link closes with "peer left (game finished)" and it goes to its menu
# (code/coop/coop_session.cpp, coop_leave.cpp). With no guest linked: outcast.roq, then the server shutdown.
GAME_END_LINES = ("COOP: the end credits run, the game is over", "COOP: link closed: game finished",
                  "COOP: link closed: peer left (game finished)")


def game_end_seen(side, text, outcast_seen=False):
    """"ended" when this log line (its time stamp cut off) says the game is over, "outcast" for the host's
    outcast.roq (the game is over at the server shutdown after it), else None."""
    t = text.strip()
    if t.startswith(GAME_END_LINES):
        return "ended"
    if side == "host":
        if t.startswith("CIN_PlayCinematic( video/outcast.roq )"):
            return "outcast"
        if outcast_seen and t.startswith("==== ShutdownGame ===="):
            return "ended"
    return None


def cheat_word(command):
    """The cheat a console command is (its first word, lower case), or None when it is play."""
    word = command.strip().split(" ", 1)[0].lower() if command and command.strip() else ""
    return word if word in CHEAT_WORDS else None


def headless_app(app):
    """The copy of the app that never shows a Dock icon or takes focus (same recipe as loopback-test.sh).
    Windows: the game's exe as it is (vid_hidden keeps its window hidden)."""
    if os.name == "nt" or app.lower().endswith(".exe"):
        return app
    test_app = os.path.join(os.path.dirname(app), "openjo_sp-headless.app")
    binary = "Contents/MacOS/openjo_sp.arm64"
    with locked(test_app):          # the fleet's lanes start together: one copies, the others wait for it
        return _headless_copy(app, test_app, binary)


PLAYER_MINS, PLAYER_MAXS = (-16, -16, -24), (16, 16, 40)     # the player's box around its origin (g_client.cpp)
# what stops a player in JK2 (codeJK2/game/surfaceflags.h): CONTENTS_SOLID 0x1 | CONTENTS_PLAYERCLIP 0x10, as bsp.py's
# default mask (kejim_post's core ledge is a JK2 playerclip brush; Quake 3's 0x10000 is JK2's CONTENTS_OUTSIDE)
PLAYER_SOLID = 0x11


def box_in_solid(world, p, movers=(), mins=PLAYER_MINS, maxs=PLAYER_MAXS, mask=PLAYER_SOLID):
    """True when the player box at origin p overlaps a solid or playerclip brush of the map (route-tools/bsp.py's
    BSP): the box goes down the BSP tree to every leaf it touches, and a brush holds it when the box's nearest corner
    is inside every one of the brush's planes (the brushes carry their bevel planes). movers: (model number, offset)
    of the brush entities where they are now (a lift, a door, kejim_post's lowered core): their own brushes, moved."""
    for model, offset in movers:
        first, count = world.models[model][8], world.models[model][9]
        local = [p[i] - offset[i] for i in range(3)]
        if _box_in_brushes(world, range(first, first + count), local, mins, maxs, mask):
            return True
    lo = [p[i] + mins[i] for i in range(3)]
    hi = [p[i] + maxs[i] for i in range(3)]

    def near(a, b, c):      # the box corner furthest against the plane normal (a, b, c)
        return a * (lo[0] if a > 0 else hi[0]) + b * (lo[1] if b > 0 else hi[1]) + c * (lo[2] if c > 0 else hi[2])

    def far(a, b, c):
        return a * (hi[0] if a > 0 else lo[0]) + b * (hi[1] if b > 0 else lo[1]) + c * (hi[2] if c > 0 else lo[2])
    leaves, todo = set(), [0]
    while todo:
        node = todo.pop()
        if node < 0:
            leaves.add(-node - 1)
            continue
        a, b, c, d = world.planes[world.nodes[node][0]]
        if near(a, b, c) - d >= 0:
            todo.append(world.nodes[node][1])
        elif far(a, b, c) - d < 0:
            todo.append(world.nodes[node][2])
        else:
            todo += [world.nodes[node][1], world.nodes[node][2]]
    brushes = {b for leaf in leaves
               for b in world.leafbrushes[world.leafs[leaf][10]:world.leafs[leaf][10] + world.leafs[leaf][11]]}
    return _box_in_brushes(world, brushes, p, mins, maxs, mask)


def _box_in_brushes(world, brushes, p, mins, maxs, mask):
    lo = [p[i] + mins[i] for i in range(3)]
    hi = [p[i] + maxs[i] for i in range(3)]
    for brush in brushes:
        contents, planes = world.bplanes[brush]
        # inside when the box corner deepest into the brush is behind every plane (more than 1/8 unit)
        if contents & mask and planes and all(
                a * (lo[0] if a > 0 else hi[0]) + b * (lo[1] if b > 0 else hi[1]) + c * (lo[2] if c > 0 else hi[2]) - d
                < -0.125 for a, b, c, d in planes):
            return True
    return False


def solid_movers(world, ents):
    """(model number, offset) of the solid brush entities in a bot_dump's lines (their "model" "*N"): the offset
    moves the model's brushes to where the entity is now (its box centre against the model's own)."""
    out = []
    for ent in ents:
        model = str(ent.get("model") or "")
        if not model.startswith("*") or not model[1:].isdigit() or not (ent.get("contents", 0) & PLAYER_SOLID):
            continue
        n = int(model[1:])
        if 0 < n < len(world.models) and ent.get("center"):
            mins, maxs = world.models[n][0:3], world.models[n][3:6]
            out.append((n, [ent["center"][i] - (mins[i] + maxs[i]) / 2 for i in range(3)]))
    return out


def clear_spot(world, p, movers=(), reach=64):
    """p when the player box there is clear, else the nearest clear spot within `reach` units: straight up first
    (8 to 64), then rings of 16 to 64 units around it (at its height, then 16 higher). None when there is none."""
    tries = [(0, 0, 0)] + [(0, 0, dz) for dz in range(8, reach + 1, 8)]
    for radius in range(16, reach + 1, 16):
        points = max(8, radius // 2)
        for dz in (0, 16):
            tries += [(round(radius * math.cos(2 * math.pi * k / points)), round(radius * math.sin(2 * math.pi * k / points)),
                       dz) for k in range(points)]
    for dx, dy, dz in tries:
        spot = [p[0] + dx, p[1] + dy, p[2] + dz]
        if not box_in_solid(world, spot, movers):
            return spot
    return None


def roam_capped(elapsed, cap, index, steps):
    """The step a roam jumps to once it has run `cap` seconds (0: no cap) and a goal is next: the last step, the
    level's exit. None: go on. Big maps' roams (48-69 goals) otherwise take 30-50 minutes."""
    last = len(steps) - 1
    if cap and elapsed >= cap and steps and steps[last].get("do") != "goto" and index < last \
            and steps[index].get("do") == "goto":
        return last
    return None


def roam_cut(reached, index, steps):
    """The step a roam jumps to when its first 2 goals were both not reached (reached: one bool per goto tried so
    far): the last step, the level's exit. None: go on (a goal was reached, fewer than 2 tried, or the exit is next)."""
    last = len(steps) - 1
    if list(reached) == [False, False] and steps and steps[last].get("do") != "goto" and index < last - 1:
        return last
    return None


def segment_hits_box(a, b, mins, maxs):
    """True when the segment a->b passes through the box mins..maxs (the slab test, as the game's own)."""
    t0, t1 = 0.0, 1.0
    for i in range(3):
        d = b[i] - a[i]
        if abs(d) < 1e-9:
            if a[i] < mins[i] or a[i] > maxs[i]:
                return False
            continue
        lo, hi = sorted(((mins[i] - a[i]) / d, (maxs[i] - a[i]) / d))
        t0, t1 = max(t0, lo), min(t1, hi)
        if t0 > t1:
            return False
    return True


STRAIGHT_LINE_SIDE = 44     # the game's bot_straight partner check (COOP_STRAIGHT_WAY_SIDE 40), 4 to spare
STRAIGHT_LINE_PAST = 32     # how far past the landing it looks (COOP_STRAIGHT_WAY_AHEAD's end)
STRAIGHT_LINE_AHEAD = 256   # COOP_STRAIGHT_WAY_AHEAD
STRAIGHT_LINE_DZ = 64       # a bot this far above or below the line is on another floor


def in_straight_line(p, a, b):
    """p is where the game's bot_straight from a to b waits for a partner: within STRAIGHT_LINE_SIDE of the line,
    ahead of a (at most STRAIGHT_LINE_AHEAD) and at most STRAIGHT_LINE_PAST past b, on its floor."""
    dx, dy = b[0] - a[0], b[1] - a[1]
    length = math.hypot(dx, dy)
    if length < 1e-6:
        return math.dist(p[:2], a[:2]) <= STRAIGHT_LINE_SIDE and abs(p[2] - a[2]) <= STRAIGHT_LINE_DZ
    t = ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / length
    if t < -16 or t > min(length + STRAIGHT_LINE_PAST, STRAIGHT_LINE_AHEAD):
        return False
    # on its floor: between the ends' heights (a drop's line falls the whole way down), give or take
    return abs((p[0] - a[0]) * dy - (p[1] - a[1]) * dx) / length <= STRAIGHT_LINE_SIDE and \
        min(a[2], b[2]) - STRAIGHT_LINE_DZ <= p[2] <= max(a[2], b[2]) + STRAIGHT_LINE_DZ


def flat_dir(a, b):
    """The unit vector from a to b across (x, y); None when they are at the same place."""
    d = math.hypot(b[0] - a[0], b[1] - a[1])
    return None if d < 1 else ((b[0] - a[0]) / d, (b[1] - a[1]) / d)


COMPASS = [(1, 0), (0.7071, 0.7071), (0, 1), (-0.7071, 0.7071), (-1, 0), (-0.7071, -0.7071), (0, -1), (0.7071, -0.7071)]


STRAIGHT_SHORT = 24         # bot_straight reports reached this far short of its point: a spot off a line is off it
                            # this much nearer too


def off_line_spot(center, legs, dirs, world=None, movers=(), dists=(72, 88, 104), start=None, clear=(), keep=None):
    """A spot `dists` from center along the first of the directions (then the compass) that is in no leg's line
    (in_straight_line), nor STRAIGHT_SHORT nearer center, and, with the brushes, has floor within a step and a
    straight walk from center. A bot walking there from `start` has none of the `clear` points (the partner) in its
    own line. Without the brushes the first spot out of the lines. keep(p) False rules a spot out (in a live
    turret's sight). None when there is none."""
    for dist in dists:
        for ux, uy in [d for d in dirs if d] + COMPASS:
            p = [round(center[0] + ux * dist), round(center[1] + uy * dist), center[2]]
            short = [center[0] + ux * (dist - STRAIGHT_SHORT), center[1] + uy * (dist - STRAIGHT_SHORT), center[2]]
            if any(in_straight_line(q, leg["from"], leg["to"]) for leg in legs for q in (p, short)):
                continue
            if start is not None and any(q and math.dist(q[:2], start[:2]) > 32 and in_straight_line(q, start, p)
                                         for q in clear):
                continue        # the partner stands in the way there
            if world is not None and offgraph is not None:
                z = offgraph.stand(world, p[0], p[1], center[2] + 18, 18 + 26, movers)
                if z is None:
                    continue
                p[2] = round(z + 0.5, 1)
                if not offgraph.clear_walk(world, tuple(center), tuple(p), movers):
                    continue
            if keep is not None and not keep(p):
                continue
            return p
    return None


def door_links(graph, center, size, margin=2):
    """The waypoint links (from, to) that pass through a door's box (a dump's center and size): 2 units of margin,
    as the game's Bot_DoorOnLink, so a waypoint next to the door is not behind it."""
    mins = [c - s / 2 - margin for c, s in zip(center, size)]
    maxs = [c + s / 2 + margin for c, s in zip(center, size)]
    nodes = {n["node"]: n for n in graph}
    return [(n["node"], o) for n in graph for o in n.get("edges", [])
            if o != n["node"] and o in nodes and segment_hits_box(n["origin"], nodes[o]["origin"], mins, maxs)]


def reach(graph, starts, cut=()):
    """The waypoints the graph's links lead to from the start waypoints, without the cut links."""
    nodes = {n["node"]: n for n in graph}
    cut = {tuple(link) for link in cut}
    seen = {s for s in starts if s in nodes}
    queue = list(seen)
    while queue:
        a = queue.pop()
        for b in nodes[a].get("edges", []):
            if b in nodes and b not in seen and (a, b) not in cut:
                seen.add(b)
                queue.append(b)
    return seen


def _newer_file(folder, than):
    for root, _dirs, files in os.walk(folder):
        for f in files:
            try:
                if os.path.getmtime(os.path.join(root, f)) > than:
                    return True
            except OSError:
                pass
    return False


def _headless_copy(app, test_app, binary):
    marker = f"{test_app}.copied"        # beside the bundle: codesign refuses unsealed files in its root
    if not os.path.isfile(marker) or _newer_file(app, os.path.getmtime(marker)):
        # any file of the build newer than the copy counts: a rebuild may change only the game library
        shutil.rmtree(test_app, ignore_errors=True)
        subprocess.run(["ditto", app, test_app], check=True)
        open(marker, "w").close()
        plist = f"{test_app}/Contents/Info.plist"
        if subprocess.run(["/usr/libexec/PlistBuddy", "-c", "Add :LSUIElement bool true", plist],
                          capture_output=True).returncode:
            subprocess.run(["/usr/libexec/PlistBuddy", "-c", "Set :LSUIElement true", plist], check=True)
        subprocess.run(["codesign", "--force", "--deep", "-s", "-", test_app], check=True, capture_output=True)
    return f"{test_app}/{binary}"


RESPAWN_DELAY = 0           # seconds before a dead bot respawns (main() sets it from --respawn-delay)
TEST_LOADOUT = 1            # a fresh level start gets the campaign's weapons and Force (main(): --no-test-loadout)

class Side:
    """One game process and its bot."""

    def __init__(self, name, run_dir):
        self.name = name
        self.dir = f"{run_dir}/{name}"
        os.makedirs(f"{self.dir}/base", exist_ok=True)
        self.state_file = f"{run_dir}/{name}.json"
        self.cmd_file = f"{run_dir}/{name}.cmd"
        self.frame_file = f"{run_dir}/{name}.jpg"
        self.log_file = f"{run_dir}/{name}.log"
        self.proc = None
        self.state = None
        self.state_seen = time.time()   # when the state last changed
        self.sampled_for = None         # the state_seen of the stall we took a stack sample of
        self.sample_file = None         # that sample (run folder), for the hang record
        self.log_pos = 0
        self.pending = []               # console commands not yet picked up
        self.shortcuts = 0
        self.deaths = 0
        self.strict = False             # a playbook run: cheat commands are refused, not sent
        self.cheats = []                # cheat commands sent on this map (cheat_word)
        self.refused = []               # cheat commands a strict side did not send
        self.was_dead = False
        self.dead_since = 0

    def start(self, binary, port, extra):
        args = [binary,
                "+set", "fs_basepath", GAME_BASE, "+set", "fs_homepath", self.dir,
                "+set", "vid_hidden", "1", "+set", "in_mouse", "0",
                # the GL renderer: the game's default is Vulkan, but only rd-vanilla writes r_streamFile's frames
                "+set", "cl_renderer", "rdjosp-vanilla",
                "+set", "r_fullscreen", "0", "+set", "r_mode", "-1",
                "+set", "r_customwidth", "640", "+set", "r_customheight", "480",
                "+set", "com_skipIntroVideo", "1", "+set", "developer", "1", "+set", "coop_port", str(port),
                "+set", "bot_enable", "1", "+set", "bot_stateFile", self.state_file,
                "+set", "bot_cmdFile", self.cmd_file, "+set", "r_streamFile", self.frame_file,
                "+set", "r_streamMsec", "40", "+set", "coop_name", self.name.capitalize(),
                # a dead bot comes back at once: the 10 s countdown only slows the tests down (--respawn-delay)
                "+set", "coop_respawnDelay", str(RESPAWN_DELAY),
                # a fresh level start (devmap) gets what the campaign carries into it (base/coop/testloadout.txt,
                # tools/bot/loadout.py); a real level change or a save keeps its own. A build without it ignores it.
                "+set", "coop_testLoadout", str(TEST_LOADOUT)] + extra
        # Sound never reaches the Mac's speakers: SDL's dummy audio device. The real run (not a trial with its own
        # BOT_STATE_DIR) still mixes it and sends it to the dashboard, which plays it in the browser on request.
        if "BOT_STATE_DIR" in os.environ or LANE:
            args += ["+set", "s_initsound", "0"]     # one sound port per side: only the main run sends sound
        else:
            args += ["+set", "s_initsound", "1", "+set", "s_sdlSpeed", "44100", "+set", "s_sdlBits", "16",
                     "+set", "s_sdlChannels", "2", "+set", "s_streamPort", str(AUDIO_PORTS[self.name])]
        env = dict(os.environ, SDL_MAC_BACKGROUND_APP="1", SDL_AUDIODRIVER="dummy")
        self.proc = subprocess.Popen(args, stdout=open(self.log_file, "wb"), stderr=subprocess.STDOUT, env=env)
        self.state_seen = time.time()

    def alive(self):
        return self.proc is not None and self.proc.poll() is None

    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(3)
            except subprocess.TimeoutExpired:
                self.proc.kill()

    def send(self, command):
        guard = getattr(self, "guard", None)        # Supervisor.walker_filter on a map with an AT-ST
        if guard is not None:
            command = guard(self, command)
            if not command:
                return
        if self.strict and any(c in command for c in ';\n\r"'):
            # the game runs the command file as console text: a ';' or a new line would start a second command
            self.refused.append(command)
            return
        if cheat_word(command):
            if self.strict:
                self.refused.append(command)
                return
            self.cheats.append(command)
        self.pending.append(command)

    def flush(self):
        """Hands queued console commands to the game once it has taken the previous file."""
        if not self.pending or os.path.exists(self.cmd_file):
            return
        tmp = self.cmd_file + ".tmp"
        with open(tmp, "w") as f:
            f.write("\n".join(self.pending) + "\n")
        os.replace(tmp, self.cmd_file)
        self.pending = []

    def poll(self):
        state = read_json(self.state_file)
        if state and (not self.state or state.get("seq") != self.state.get("seq")
                      or state.get("map") != self.state.get("map")):
            if self.state and state.get("map") != self.state.get("map"):
                self.pending = []           # commands meant for the previous map must not run in the new one
                try:
                    os.remove(self.cmd_file)
                except OSError:
                    pass
            self.state = state
            self.state_seen = time.time()
            dead = state.get("health", 1) <= 0
            if dead and not self.was_dead:
                self.deaths += 1
            if dead and not self.was_dead:
                self.dead_since = time.time()
            self.was_dead = dead
        self.flush()

    def new_log_lines(self):
        try:
            with open(self.log_file, "rb") as f:
                f.seek(self.log_pos)
                data = f.read()
        except OSError:
            return []
        cut = data.rfind(b"\n")
        if cut < 0:
            return []
        self.log_pos += cut + 1
        return data[:cut].decode("utf-8", "replace").split("\n")

    def origin(self):
        return self.state["origin"] if self.state else None


def dist(a, b):
    return math.dist(a, b) if a and b else 1e9


class Supervisor:
    def __init__(self, args):
        self.args = args
        self.run_id = f"{time.strftime('%Y%m%d-%H%M%S')}-{os.getpid()}"   # two supervisors may start in the same second
        self.run_dir = f"{RUNS_DIR}/{self.run_id}"
        os.makedirs(self.run_dir, exist_ok=True)
        self.host = Side("host", self.run_dir)
        self.guest = Side("guest", self.run_dir)
        self.sides = [self.host, self.guest]
        self.events = []
        self.decisions = []
        self.bugs_this_run = []
        self.map = args.map
        self.map_started = time.time()
        self.world_last = {}
        self.world_pending = None
        self.step_index = 0
        self.step_text = "starting"
        self.route = None
        self.mismatch_since = {}
        self.stopping = False
        # the log line that said the game is over (game_end_seen): nothing to check after it. Only game_end_seen sets
        # it; game_ended (True with it) is for playbook.py's game_end condition and never read here
        self.game_end_line = None
        self.started = time.time()
        self.last_live = 0
        self.maps_done = []
        self.world_check_at = 0
        self.world_pending = None
        self.world_last = {}
        self.trail = {s.name: collections.deque() for s in self.sides}   # (time, origin) of the last 15 s
        self.last_hop = {}          # side -> (time, hop): the last link hop seen (the state drops it once stuck)
        self.case_count = 0         # stuck cases of this process: every 5th is a control case (unstick.is_control)
        self.in_case = set()        # sides working through their own stuck case
        self.walk_sides = []        # the sides of the current go(): partner_first only with a partner on the same walk
        self.tasks = None           # tasklist.Progress of the current map, when it has tasks/<map>.json
        self.planner = planner.Planner(self) if planner and planner.enabled(args) else None

    # ------------------------------------------------------------ bookkeeping

    def event(self, text, kind="info"):
        line = {"at": now(), "kind": kind, "map": self.map, "text": text}
        self.events.append(line)
        self.events = self.events[-200:]
        with open(f"{self.run_dir}/events.jsonl", "a") as f:
            f.write(json.dumps(line) + "\n")
        print(f"[{line['at']}] {kind}: {text}", flush=True)

    def write_live(self, final=None):
        write_json(LIVE, {
            "pid": os.getpid(), "run": self.run_id, "runDir": self.run_dir, "at": time.time(), "started": self.started,
            "map": self.map, "step": self.step_index, "steps": len(self.route["steps"]) if self.route else 0,
            "stepText": self.step_text, "routeKind": self.route.get("kind", "route") if self.route else "",
            "final": final, "mapsDone": self.maps_done,
            "lead": getattr(self.args, "lead", "host"), "port": getattr(self.args, "port", None),
            "sides": {s.name: {"state": s.state, "alive": s.alive(), "frame": s.frame_file, "shortcuts": s.shortcuts,
                               "deaths": s.deaths, "stale": round(time.time() - s.state_seen, 1)} for s in self.sides},
            "events": self.events[-60:], "decisions": self.decisions[-20:], "bugs": self.bugs_this_run,
            **({"tasks": self.tasks_live()} if getattr(self, "tasks", None) else {}),
            **({"planner": self.planner.live()} if getattr(self, "planner", None) else {}),
        })

    # ------------------------------------------------------------ the level's task list (tasklist.py)

    def tasks_load(self):
        """tools/bot/tasks/<map>.json, with a route or without (a roam still shows which tasks got done)."""
        self.tasks_end()
        try:
            doc = tasklist.load_list(self.map) if tasklist else None
            if doc:
                self.tasks = tasklist.Progress(doc, self.run_id)
                self.tasks.set_route(self.route["steps"] if self.route else [])
                self.tasks.save(STATE_DIR)
                self.event(f"task list for {self.map}: {len(self.tasks.tasks)} tasks")
        except Exception as error:      # a bad task list never stops a run
            self.tasks = None
            self.event(f"task list for {self.map} not loaded ({type(error).__name__}: {error})", "warn")

    def tasks_end(self, keep=False):
        """The map is over: tasks still doing become failed, and the progress file is written."""
        tasks = getattr(self, "tasks", None)
        if not keep:
            self.tasks = None
        if tasks:
            try:
                tasks.finish()
                tasks.save(STATE_DIR)
            except Exception:
                pass

    def tasks_live(self):
        try:
            return self.tasks.live()
        except Exception:
            return None

    def task_step(self, index, step, ok):
        """A route step's "task": doing when the step starts (ok None), done or failed when it ends."""
        if not getattr(self, "tasks", None) or not step.get("task"):
            return
        try:
            # shortcuts and planned jumps so far: one taken during the step means it was not done on foot
            count = sum(getattr(s, "shortcuts", 0) + getattr(s, "jumps", 0) for s in (self.host, self.guest))
            if ok is None:
                self.task_shortcuts = count
                self.tasks.step_started(index, step)
            else:
                self.tasks.step_ended(index, step, ok, shortcut=count > getattr(self, "task_shortcuts", count))
            if self.tasks.changed:
                self.tasks.save(STATE_DIR)
        except Exception as error:
            self.event(f"task status not kept ({type(error).__name__}: {error})", "warn")

    def tasks_check(self):
        """Every 3 s: the tasks' own done checks (objective, map and door from the states; ent from one entity dump
        of the host's, its own file, apart from the steps' probe)."""
        if not getattr(self, "tasks", None) or time.time() - getattr(self, "tasks_checked", 0) < 3:
            return
        self.tasks_checked = time.time()
        try:
            pending = self.tasks.pending()
            if not pending:
                return
            ents = None
            if any(check["type"] == "ent" for _, check in pending):
                probe = f"{self.run_dir}/tasks-probe.jsonl"
                ask = not os.path.exists(probe)
                if not ask:
                    ents = tasklist.read_dump(probe)
                    if ents is not None or time.time() - os.path.getmtime(probe) > 10:
                        os.remove(probe)
                        ask = True
                if ask:
                    self.host.send(f"bot_dump {probe}")
            for tid in self.tasks.settle(self.condition, ents):
                self.event(f"task {tid} done: " + next((t["title"] for t in self.tasks.tasks if t["id"] == tid), ""))
            if self.tasks.changed:
                self.tasks.save(STATE_DIR)
        except Exception as error:
            self.event(f"task checks stopped ({type(error).__name__}: {error})", "warn")
            self.tasks_checked = time.time() + 60

    def after_reload(self, index):
        """The game reloaded its save (both players died, or a load): the world is as the save had it. Every done
        task whose own done check (an entity, an objective, a door) fails in a fresh dump of the host's (a mover back
        home, a switch's trigger back) is not done any more, and its route steps before `index` run again, in route
        order: their step indices. A done task with no check of its own stays done."""
        self.reloaded = None
        self.wait_for(lambda: all(s.state and s.state.get("map") == self.map and time.time() - s.state_seen < 2
                                  and not s.state.get("dead") for s in self.sides), 60)
        self.wait(3)
        tasks = getattr(self, "tasks", None)
        if not tasks or not tasklist:
            return []
        ents = {e["num"]: e for e in self.dump_ents(self.host, "reload") if "num" in e}
        undone = []
        for t in tasks.tasks:
            item, check = tasks.items[t["id"]], t.get("done")
            if item["status"] not in ("done", "skipped") or not isinstance(check, dict) or \
                    check.get("type") not in tasklist.BACKGROUND:
                continue
            if check["type"] == "ent":
                if not ents or tasklist.ent_matches(check, ents):
                    continue        # no dump: nothing known
            elif self.condition(check):
                continue
            item.update(status="todo", at=tasklist.clock(), by="reload")
            tasks.changed = True
            undone.append(t["id"])
            self.__dict__.setdefault("legs_broken", set()).discard((self.map, t["id"]))
        # a pickup an undone task needs (a key for a door): its item went with the reload too. The state has no
        # inventory, so a take task without a check of its own goes back with the task that needs it.
        by_id = {t["id"]: t for t in tasks.tasks}
        todo = list(undone)
        while todo:
            for need in by_id.get(todo.pop(), {}).get("needs") or []:
                t = by_id.get(need)
                if t and t.get("kind") == "take" and not t.get("done") and need not in undone and \
                        tasks.items[need]["status"] in ("done", "skipped"):
                    tasks.items[need].update(status="todo", at=tasklist.clock(), by="reload")
                    tasks.changed = True
                    undone.append(need)
                    todo.append(need)
        if tasks.changed:
            tasks.save(STATE_DIR)
        steps = (getattr(self, "route", None) or {}).get("steps") or []
        redo = {i for i, step in enumerate(steps[:index]) if step.get("task") in undone}
        # the save put the players back where it was made: the route's walk from the step nearest them on to `index`
        # runs again too (kejim_base, run 9658: back at the start after the reload, the run went on with a walk from
        # there straight across the level, into the turrets behind the locked scenario2_door)
        # the undone tasks' steps leave them by the last of those: the walk on from there. With none undone, from the
        # step nearest where they are (run 29569: the reload came mid-step, which went on to its goal, then the redo
        # took them back to the start and the run went on with one goto across the level)
        here = self.host.origin() if hasattr(self.host, "origin") else None
        travel, start = [], max(redo) if redo else None
        if start is None and here:
            placed = [(math.dist(p[:3], here[:3]), -i, i) for i, step in enumerate(steps[:index])
                      for p in [step.get("to") or step.get("at") or step.get("off")] if p and len(p) >= 3]
            near = [x for x in placed if x[0] <= 160]
            if placed:
                start = max(x[2] for x in near) if near else min(placed)[2]
        if start is not None:
            travel = [i for i in range(start + 1, index) if steps[i].get("do") in ("goto", "leg", "ride")
                      and i not in redo]
            redo |= set(travel)
        redo = sorted(redo)
        self.event(f"after the reload: {len(undone)} done tasks undone ({', '.join(undone) or 'none'}); "
                   f"{len(redo) - len(travel)} of their steps and {len(travel)} steps of the walk from where the "
                   f"save put the players run again first", "warn" if undone else "info")
        return redo

    def redo_steps(self, redo, index):
        """The route steps of the tasks a reload undid (after_reload), in route order, then on from `index`.
        False when the map changed meanwhile."""
        steps, before = self.route["steps"], set(getattr(self, "steps_done_early", ()))
        task_step = getattr(self, "task_step", lambda *a: None)
        for i in redo:
            if self.left_map():
                return False
            if i in set(getattr(self, "steps_done_early", ())) - before:
                continue        # walked with an earlier leg of the same walk
            step = steps[i]
            self.step_index = i
            self.step_text = step.get("text") or f"{step['do']} {step.get('at', '')}"
            self.event(f"REDO step {i + 1}/{len(steps)}: {self.step_text} (undone by the reload)")
            task_step(i, step, None)
            ok = self.run_step(step)
            task_step(i, step, ok)
            if self.host.state and self.host.state.get("map") != self.map:
                return False
        self.step_index = index
        return True

    def bug(self, kind, key, title, detail, evidence=None):
        """Records a bug once per map and kind+key. Returns the bug id."""
        os.makedirs(BUGS_DIR, exist_ok=True)
        bug_id = f"{self.map}-{kind}-{key}".replace(" ", "_").replace("/", "_")[:80]
        path = f"{BUGS_DIR}/{bug_id}.json"
        with locked(f"{BUGS_DIR}/all"):
            return self.record_bug(bug_id, path, kind, title, detail, evidence)

    def record_bug(self, bug_id, path, kind, title, detail, evidence):
        existing = read_json(path)
        record = existing or {"id": bug_id, "map": self.map, "kind": kind, "title": title, "status": "open",
                              "firstSeen": now(), "seen": 0, "fix": None}
        if record.get("status") == "fixed":
            record["status"] = "reopened"
        record["seen"] += 1
        record["lastSeen"] = now()
        record["lastRun"] = self.run_id
        record["detail"] = detail
        record["step"] = self.step_text
        record["evidence"] = evidence or {}
        record["evidence"]["hostState"] = self.host.state
        record["evidence"]["guestState"] = self.guest.state
        record["evidence"]["hostLogTail"] = tail(self.host.log_file, 40)
        record["evidence"]["guestLogTail"] = tail(self.guest.log_file, 40)
        write_json(path, record)
        if bug_id not in self.bugs_this_run:
            self.bugs_this_run.append(bug_id)
            self.event(f"BUG {bug_id}: {title}", "bug")
        return bug_id

    def record_start(self):
        """Films the host's picture of this map through ffmpeg: an MP4 (H.264, 640 wide, 25 frames a second) that
        phones and browsers play. The game writes about 21 to 24 new frames a second; ffmpeg fills up to 25."""
        import shutil, subprocess, threading
        self.record_stop(False)
        lane = os.environ.get("BOT_LANE", "0") or "0"
        if (lane != "0" and not getattr(self.args, "record", False)) or not shutil.which("ffmpeg"):
            return              # only the main pair films itself (disk and CPU), unless --record
        out = f"{self.run_dir}/{self.map}.mp4"
        try:
            proc = subprocess.Popen(["ffmpeg", "-loglevel", "error", "-y", "-use_wallclock_as_timestamps", "1",
                                     "-f", "image2pipe", "-c:v", "mjpeg", "-i", "-", "-vf", "scale=640:-2:out_range=tv,format=yuv420p", "-color_range", "tv", "-r", "25",
                                     "-c:v", "libx264", "-preset", "veryfast", "-crf", "28", "-pix_fmt", "yuv420p",
                                     "-movflags", "+faststart", "-f", "mp4", out + ".part"],
                                    stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except OSError:
            return
        stop = threading.Event()

        def pump():
            last = None
            while not stop.is_set():
                try:
                    stamp = os.stat(self.host.frame_file).st_mtime_ns
                    if stamp != last:
                        with open(self.host.frame_file, "rb") as f:
                            frame = f.read()
                        if frame.startswith(b"\xff\xd8"):
                            proc.stdin.write(frame)
                            last = stamp
                except (OSError, ValueError):
                    pass
                stop.wait(0.015)

        thread = threading.Thread(target=pump, daemon=True)
        thread.start()
        self.recording = (proc, stop, thread, out, self.map)

    def record_stop(self, keep):
        """Ends the film. It is written as <map>.mp4.part and renamed when ffmpeg closed it cleanly; a film that
        was cut off stays only if ffprobe can read it. `keep` also puts it in the state folder as videos/<map>.mp4
        (one film per map, 2 GB in all) for the dashboard."""
        import shutil, subprocess
        recording, self.recording = getattr(self, "recording", None), None
        if not recording:
            return None
        proc, stop, thread, out, name = recording
        stop.set()
        thread.join(2)
        clean = False
        try:
            proc.stdin.close()
            clean = proc.wait(60) == 0
        except Exception:
            proc.kill()
        part = out + ".part"
        if not os.path.exists(part):
            return None
        if not clean:
            try:
                clean = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", part],
                                       capture_output=True, timeout=20).returncode == 0
            except Exception:
                clean = False
        if not clean or os.path.getsize(part) < 10000:
            os.remove(part)
            return None
        os.replace(part, out)
        if not keep:
            return None
        os.makedirs(f"{STATE_DIR}/videos", exist_ok=True)
        shutil.copyfile(out, f"{STATE_DIR}/videos/{name}.mp4.part")
        os.replace(f"{STATE_DIR}/videos/{name}.mp4.part", f"{STATE_DIR}/videos/{name}.mp4")
        os.remove(out)
        films = sorted(glob.glob(f"{STATE_DIR}/videos/*.mp4"), key=os.path.getmtime)
        while len(films) > 1 and sum(os.path.getsize(f) for f in films) > 2 * 1024 ** 3:
            os.remove(films.pop(0))     # at most 2 GB of films: the oldest go first
        return f"videos/{name}.mp4"

    def save_map_result(self, result, note=""):
        self.video = self.record_stop(True)     # every level keeps its latest film, failed ones too: those show the bugs
        with locked(STATUS):
            self.write_map_result(result, note)
        self.maps_done.append({"map": self.map, "status": result, "note": note})
        self.event(f"map {self.map}: {result} {note}", "result")

    def write_map_result(self, result, note):
        status = load_status()
        entry = status["maps"].setdefault(self.map, {})
        kind = self.route.get("kind", "route") if self.route else "none"
        teleports = len(self.host.cheats) + len(self.guest.cheats)
        if kind == "exit only" and entry.get("routeKind") not in (None, "exit only", "none"):
            # an exit-only pass says nothing about the level's route or playbook: kept apart, never over their result
            entry["exitOnly"] = {"status": result, "note": note, "run": self.run_id, "at": now(), "teleports": teleports}
            write_json(STATUS, status)
            return
        if getattr(self, "video", None):
            entry["video"] = self.video     # the film of the last finished run, shown by the dashboard
        entry.update({
            "status": result, "note": note, "lastRun": self.run_id, "at": now(),
            "runs": entry.get("runs", 0) + 1,
            "shortcuts": self.host.shortcuts + self.guest.shortcuts,
            "deaths": self.host.deaths + self.guest.deaths,
            "seconds": int(time.time() - self.map_started),
            "routeKind": kind,
            "teleports": teleports,
            "bugs": [b for b in self.bugs_this_run if b.startswith(self.map + "-")],
        })
        write_json(STATUS, status)

    # ------------------------------------------------------------ SemIf

    def decide(self, question, state_text, options, default, log=True):
        """Asks SemIf to pick one option. Falls back to `default` when the service is away or slow.
        log=False: the record is only kept in self.last_decision (unstick writes it once the move's outcome is known)."""
        chosen, probs, source = default, None, "default"
        try:
            body = json.dumps({"state": state_text, "question": question,
                               "options": [{"id": k, "description": v} for k, v in options.items()]}).encode()
            request = urllib.request.Request(SEMIF_URL, body, {"Content-Type": "application/json"})
            with urllib.request.urlopen(request, timeout=4) as reply:
                answer = json.load(reply)
            if answer.get("choice") in options:
                chosen, probs, source = answer["choice"], answer.get("probabilities"), "semif"
        except Exception:  # service not running, slow or broken: the coded default stands
            pass
        record = {"at": now(), "question": question, "state": state_text, "choice": chosen, "source": source,
                  "probabilities": probs, "default": default}
        self.last_decision = record
        if log:
            self.log_decision(record)
        return chosen

    def log_decision(self, record):
        self.decisions.append(record)
        with open(f"{self.run_dir}/decisions.jsonl", "a") as f:
            f.write(json.dumps(record) + "\n")

    # ------------------------------------------------------------ game loop pieces

    def tick(self):
        """One poll of both games plus the rule checks. Raises Abort when the run cannot go on."""
        time.sleep(TICK)
        for side in self.sides:
            side.poll()
            for line in side.new_log_lines():
                self.check_log_line(side, line)
            self.note_trail(side)
            if getattr(self, "map", None) and not getattr(self, "game_end_line", None):
                try:
                    self.leave_hurt(side)
                except Abort:
                    raise
                except Exception as error:
                    self.event(f"{side.name}: the hurt volume check failed ({type(error).__name__}: {error})", "warn")
                    self.hurt_cache = {self.map: ([], {})}     # not again on this map
                try:
                    self.walker_guard(side)
                except Abort:
                    raise
                except Exception as error:
                    self.event(f"{side.name}: the AT-ST check failed ({type(error).__name__}: {error})", "warn")
                    self.__dict__.setdefault("atst_maps", {})[self.map] = False     # not again on this map
                try:
                    self.chute_guard(side)
                except Abort:
                    raise
                except Exception as error:
                    self.event(f"{side.name}: the death chute check failed ({type(error).__name__}: {error})", "warn")
                    self.__dict__.setdefault("chute_cache", {})[self.map] = []     # not again on this map
        ended = getattr(self, "game_end_line", None)
        if not ended:
            # once the game is over both games sit in their menus: no state files (no "hung"), no world to compare
            self.check_rules()
            self.check_world()
            self.sync_nav_memory()
            self.sync_link_memory()
            if hasattr(self, "tasks_check"):
                self.tasks_check()
        if time.time() - self.last_live > 1:
            self.last_live = time.time()
            self.write_live()
        if getattr(self, "planner", None) and not ended:
            self.planner.tick()     # the stall watch; a stall answer is acted on here
        if time.time() - self.started > self.args.max_minutes * 60:
            raise Abort("time limit of the run reached")
        if self.stopping:
            raise Abort("stopped")

    def wait(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            self.tick()

    def wait_for(self, condition, timeout):
        end = time.time() + timeout
        while time.time() < end:
            self.tick()
            if condition():
                return True
            if getattr(self, "game_end_line", None):
                return False        # the game is over: nothing else will happen
        return False

    def check_log_line(self, side, line):
        text = line[20:] if len(line) > 20 and line[4] == "-" else line
        low = text.lower()
        if text.startswith("BOT: stuck") or text.startswith("BOT: arrived"):
            self.event(f"{side.name}: {text[5:]}")
        if text.startswith("BOT: straight"):
            side.straight_ok = True         # the game has bot_straight
            if text.startswith("BOT: straight reached") or text.startswith("BOT: straight failed"):
                side.straight = text[5:]    # the verdict leg() waits for
                self.event(f"{side.name}: {text[5:]}")
        if text.startswith("COOP: both players are dead") or "Loading game" in text:
            # the game reloads its save: the world as the save had it (the main loop re-checks the done tasks)
            if not getattr(self, "reloaded", None):
                self.event(f"{side.name}: the game reloads ({text[:60]}): the done tasks are checked again after it")
            self.reloaded = time.time()
        end = game_end_seen(side.name, text, getattr(self, "outcast_seen", False))
        if end == "outcast":
            self.outcast_seen = True
        elif end and not getattr(self, "game_end_line", None):
            self.game_end_line = f"{side.name}: {text.strip()[:90]}"
            self.game_ended = True
            self.event(f"GAME END ({self.game_end_line}): the campaign is complete")
        if "link closed" in low and "quit" not in low and not self.stopping \
                and "game finished" not in low and not getattr(self, "game_end_line", None):   # our own stop closes it too
            self.bug("disconnect", side.name, f"the coop link closed on the {side.name}", text)
        if low.startswith("error:") or "com_error" in low or "err_drop" in low:
            self.bug("error", stable_key(text), f"engine error on the {side.name}: {text[:100]}", text)
        if "COOP:" in text and ("corrupt" in low or "timed out" in low or "refused" in low or "lost" in low):
            self.bug("coop", stable_key(text), f"{side.name}: {text[:110]}", text)

    def sample_game(self, side):
        """A game whose state file went stale: `sample` its stack for 5 s in the background, into the run folder.
        A hang record points at it; the game is killed only after 90 s, so the sample is long done by then."""
        path = f"{self.run_dir}/{side.name}-stall-{time.strftime('%H%M%S')}.txt"
        try:
            if sys.platform != "darwin":
                return None
            subprocess.Popen(["sample", str(side.proc.pid), "5", "-file", path],
                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except OSError as e:
            self.event(f"{side.name} has not reported for 10 s; sampling its stack failed: {e}", "warn")
            return None
        self.event(f"{side.name} has not reported for 10 s: sampling its stack into {os.path.basename(path)}", "warn")
        return path

    def check_rules(self):
        for side in self.sides:
            if side.proc and side.proc.poll() is not None:
                if self.stopping:
                    raise Abort("stopped")      # our own stop (SIGTERM to the run) ended it: no crash
                code = side.proc.returncode
                self.bug("crash", side.name, f"the {side.name} game process ended (exit {code})",
                         f"exit code {code}", {"crashReports": recent_crash_reports(self.started)})
                raise Abort(f"{side.name} process ended")
            stale = time.time() - side.state_seen
            if side.state and stale > 10 and side.sampled_for != side.state_seen and side.alive():
                side.sampled_for = side.state_seen     # once per stall
                side.sample_file = self.sample_game(side)
            if side.state and stale > 90:
                sample = side.sample_file if side.sampled_for == side.state_seen else None
                self.bug("hang", side.name, f"the {side.name} stopped reporting for 90 s", "state file not updated",
                         {"stackSample": sample} if sample else None)
                raise Abort(f"{side.name} hung")
        h, g = self.host.state, self.guest.state
        if not h or not g or h.get("map") != g.get("map") or not h.get("partnerInWorld") or not g.get("partnerInWorld"):
            self.mismatch_since.clear()
            return
        for side, other in ((self.host, self.guest), (self.guest, self.host)):
            # a bot that left the map (a shortcut put it over a hole) falls forever: bring it back to its partner
            if max(abs(c) for c in side.state["origin"]) > 60000 and abs(other.state["origin"][2]) < 60000:
                if time.time() - self.mismatch_since.get("fell-" + side.name, 0) > 5:
                    self.mismatch_since["fell-" + side.name] = time.time()
                    self.shortcut(side, other.state["origin"], "fell out of the map")
                return
        hd, gd = h["digest"], g["digest"]
        checks = {
            "objectives": (h["objectives"] != g["objectives"], 15, f"host {h['objectives']} guest {g['objectives']}"),
            "npc-count": (hd["npcAlive"] != gd["npcAlive"], 20, f"alive NPCs: host {hd['npcAlive']}, guest {gd['npcAlive']}"),
            "enemy-count": (hd["enemyAlive"] != gd["enemyAlive"], 20,
                            f"alive enemies: host {hd['enemyAlive']}, guest {gd['enemyAlive']}"),
            "cutscene": (h["inCamera"] != g["inCamera"], 20, f"in cutscene: host {h['inCamera']}, guest {g['inCamera']}"),
            "guest-position": (dist(h.get("partner", {}).get("origin"), g["origin"]) > 300, 10,
                               f"host sees the guest at {h.get('partner', {}).get('origin')}, the guest is at {g['origin']}"),
            "host-position": (dist(g.get("partner", {}).get("origin"), h["origin"]) > 300, 10,
                              f"guest sees the host at {g.get('partner', {}).get('origin')}, the host is at {h['origin']}"),
        }
        for name, (bad, grace, detail) in checks.items():
            if not bad:
                self.mismatch_since.pop(name, None)
                continue
            since = self.mismatch_since.setdefault(name, time.time())
            if time.time() - since > grace and self.mismatch_since.get(name + "!") != since:
                self.mismatch_since[name + "!"] = since
                self.bug("mismatch", name, f"host and guest disagree for over {grace} s: {name}", detail)

    def check_world(self):
        """Every 30 s both games dump their entities; doors, lifts and other movers must be in the same place
        on both. One that is somewhere else in two checks in a row is a bug."""
        h, g = self.host.state, self.guest.state
        if self.world_pending:
            stamp, files = self.world_pending
            if all(os.path.exists(f) for f in files):
                self.world_pending = None
                self.compare_world(*files)
            elif time.time() - stamp > 10:
                self.world_pending = None
            return
        if (not h or not g or h.get("map") != self.map or g.get("map") != self.map or h["inCamera"] or g["inCamera"]
                or not h.get("partnerInWorld") or not g.get("partnerInWorld") or time.time() < self.world_check_at):
            return
        self.world_check_at = time.time() + 30
        stamp = int(time.time())
        files = [f"{self.run_dir}/world-{side.name}-{stamp}.jsonl" for side in self.sides]
        for side, name in zip(self.sides, files):
            side.send(f"bot_dump {name}")
        self.world_pending = (time.time(), files)

    def nav_file(self, mapname):
        return f"{STATE_DIR}/nav/{mapname}.json"

    def link_file(self, mapname):
        return f"{STATE_DIR}/links/{mapname}.json"

    def sync_link_memory(self):
        """The extra links (learnt walks, walks across each link) kept per map between runs and shared by the fleet:
        sent as bot_link when a bot's level (re)starts; this bot's changes merged back (linkmem.merge) under the
        lock, so other pairs on the same map keep theirs."""
        for side in self.sides:
            state = side.state
            if not state or not state.get("map") or time.time() - side.state_seen > 2 or "moveLinksLoaded" not in state:
                continue
            mapname = state["map"]
            side.link_tables = getattr(side, "link_tables", {})
            if not state.get("moveLinksLoaded"):
                side.link_tables.pop(mapname, None)
                if getattr(side, "links_sent", None) != (mapname, state.get("seq", 0) // 20):
                    side.links_sent = (mapname, state.get("seq", 0) // 20)   # resend about every 5 s until it is in
                    with locked(self.link_file(mapname)):
                        # links not tried for a day count half (written back: a new try counts against the halves)
                        memory = linkmem.decay(read_json(self.link_file(mapname), {}) or {}, time.time())
                        if memory:
                            write_json(self.link_file(mapname), memory)
                    for line in linkmem.lines(memory):
                        side.send(line)
                continue
            table = linkmem.table(state.get("linkStats", []))
            if mapname not in side.link_tables:
                side.link_tables[mapname] = table     # what it holds once loaded: the memory itself, not news
                continue
            before = side.link_tables[mapname]
            if before == table:
                continue
            side.link_tables[mapname] = table
            with locked(self.link_file(mapname)):
                memory = read_json(self.link_file(mapname), {}) or {}
                write_json(self.link_file(mapname), linkmem.merge(memory, before, table, now=time.time()))

    def sync_nav_memory(self):
        """Links of the waypoint graph the bots got stuck on, kept per map between runs: sent to a bot when its
        level (re)starts, saved whenever a bot's counts change."""
        for side in self.sides:
            state = side.state
            if not state or not state.get("map") or time.time() - side.state_seen > 2:
                continue
            mapname = state["map"]
            if not state.get("linksLoaded"):
                if getattr(side, "nav_sent", None) != (mapname, state.get("seq", 0) // 20):
                    side.nav_sent = (mapname, state.get("seq", 0) // 20)   # resend about every 5 s until it is in
                    memory = read_json(self.nav_file(mapname), {}) or {}
                    lines = [f"bot_badlink {k.replace('-', ' ')} {n}" for k, n in memory.items() if n > 0]
                    lines += self.dead_link_lines(mapname, memory)
                    for line in lines or ["bot_badlink none"]:
                        side.send(line)
                continue
            table = {f"{a}-{b}": n for a, b, n in state.get("badLinks", [])}
            side.nav_tables = getattr(side, "nav_tables", {})
            if side.nav_tables.get(mapname) == table:
                continue
            before = side.nav_tables.get(mapname, {})
            side.nav_tables[mapname] = table
            with locked(self.nav_file(mapname)):
                # only what this bot changed: other pairs on the same map write their own changes
                memory = read_json(self.nav_file(mapname), {}) or {}
                for key in before.keys() | table.keys():
                    if table.get(key, 0) != before.get(key, 0):
                        memory[key] = table.get(key, 0)
                write_json(self.nav_file(mapname), {k: n for k, n in memory.items() if n > 0})

    def compare_world(self, host_file, guest_file):
        def movers(path, skip_hidden):
            found = {}
            for line in open(path):
                if '"num"' not in line:
                    continue
                ent = json.loads(line)
                if skip_hidden and ent.get("svFlags", 0) & 1:
                    continue    # SVF_NOCLIENT: the host does not send it, the guest keeps its own hidden copy
                if ent["eType"] == 4 and ent["classname"] not in ("func_train", "func_rotating", "func_bobbing", "func_pendulum"):
                    found.setdefault((ent["classname"], ent["targetname"], tuple(ent["size"])), []).append(ent)
            return found
        try:
            host, guest = movers(host_file, True), movers(guest_file, False)
        finally:
            for path in (host_file, guest_file):
                if os.path.dirname(path) == self.run_dir and "world-" in path:
                    os.remove(path)
        apart = {}
        for key in host.keys() & guest.keys():
            if len(host[key]) != 1 or len(guest[key]) != 1:
                continue        # several identical pieces: cannot tell which is which
            # a moving one is compared at the host's dump time when both games dump their moves (worldcheck.py)
            h, g = host[key][0], guest[key][0]
            gap = worldcheck.mover_mismatch(h, g)
            if gap is not None:
                gp = [round(v) for v in worldcheck.where_guest(h, g)]
                apart[key] = (h["center"], gp, round(gap), h, worldcheck.has_move(h) and worldcheck.has_move(g))
        for key, (hp, gp, gap, h, moved) in apart.items():
            if key in self.world_last:      # the same one was apart 30 s ago too
                name, title = worldcheck.record_name(h, self.world_last[key][0])
                when = " at the host's dump time" if moved else ""
                self.bug("mover", name, f"a {key[0]} {title or ''} is in different places on host and guest",
                         f"host has it at {hp}, the guest at {gp}{when} ({gap} units apart), twice 30 s apart")
        self.world_last = apart

    # ------------------------------------------------------------ route steps

    def who(self, step):
        want = step.get("who", "both")
        if want == "alt":
            want = "host" if self.step_index % 2 == 0 else "guest"
        if getattr(getattr(self, "args", None), "lead", "host") == "guest" and want in ("host", "guest"):
            # --lead guest: the guest (the client) does everything the route gives the host, and the other way round
            want = "guest" if want == "host" else "host"
        return [s for s in self.sides if want in ("both", s.name)]

    def shortcut(self, side, point, why):
        if getattr(self, "game_end_line", None):
            return          # the game is over: no map to jump in
        side.shortcuts += 1
        self.trail.setdefault(side.name, collections.deque()).clear()     # a where10s from before a jump means nothing
        self.event(f"SHORTCUT {side.name}: jumps to {point} ({why})", "shortcut")
        self.teleport(side, point)

    def world(self):
        """The map's brushes (route-tools/bsp.py), read once per map; None when they cannot be read."""
        worlds = self.__dict__.setdefault("worlds", {})
        if self.map not in worlds:
            try:
                tools = os.path.join(os.path.dirname(os.path.abspath(__file__)), "route-tools")
                if tools not in sys.path:
                    sys.path.append(tools)
                import bsp
                worlds[self.map] = bsp.BSP(self.map)
            except Exception as error:
                worlds[self.map] = None
                self.event(f"cannot read the brushes of {self.map} ({type(error).__name__}: {error}): teleports "
                           f"are not checked for walls", "warn")
        return worlds[self.map]

    def dump_ents(self, side, name):
        """The entities of a fresh bot_dump from the bot's own game (bot-runs/<run>/<name>-<side>.jsonl); [] when
        none came within 3 s."""
        path = f"{self.run_dir}/{name}-{side.name}.jsonl"
        try:
            os.remove(path)
        except OSError:
            pass
        side.send(f"bot_dump {path}")
        sizes = []

        def written():
            try:
                sizes.append(os.path.getsize(path))
            except OSError:
                return False
            return len(sizes) >= 2 and sizes[-1] == sizes[-2] and sizes[-1] > 0
        self.wait_for(written, 3)
        ents = []
        try:
            for line in open(path):
                if line.startswith('{"num"'):
                    try:
                        ents.append(json.loads(line))
                    except ValueError:
                        pass
        except OSError:
            pass
        return ents

    def teleport(self, side, at, yaw=0):
        """setviewpos to the player origin `at` (sent 8 higher, as always). When the player box there is inside the
        map's brushes (the bot would be stuck in the wall, and a partner revived onto it too), the nearest clear box
        within 64 units instead: up first, then rings around it."""
        target = [at[0], at[1], at[2] + 8]
        world = self.world()
        if world is not None:
            try:
                spot = clear_spot(world, target, solid_movers(world, self.dump_ents(side, "teleport")))
            except Exception as error:      # a teleport must never fail on the check
                spot = target
                self.event(f"TELEPORT {side.name}: the wall check failed ({type(error).__name__}: {error})", "warn")
            if spot is None:
                self.event(f"TELEPORT {side.name}: the player box at {target} is inside the map's brushes and no clear "
                           f"box is within 64 units: teleported there anyway", "warn")
            elif spot != target:
                self.event(f"TELEPORT {side.name}: the player box at {target} is inside the map's brushes: moved "
                           f"{round(math.dist(spot, target))} units to {spot}", "info")
                target = spot
        side.send(f"setviewpos {target[0]} {target[1]} {target[2]} {yaw}")

    def describe(self, side):
        s = side.state
        blocked = s.get("blockedBy")
        door = s.get("blockDoor")
        return (f"Bot {side.name} on map {s['map']} is at {s['origin']} with health {s['health']}. "
                + (f"In its way: a {blocked['classname']} named '{blocked['targetname'] or 'unnamed'}'. " if blocked else "")
                + (f"Every route is closed by door {door['num']} '{door['targetname'] or 'unnamed'}' ({door['words']}). "
                   if door else "")
                +
                f"Its goal is {s['goal']['point']}, {s['goal']['dist']} units away; the walk is '{s['goal']['status']}' "
                f"after {s['goal']['age']} ms using '{s['goal']['how']}' steering. "
                f"Enemies alive nearby: {len(s['enemies'])}. In a cutscene: {'yes' if s['inCamera'] else 'no'}. "
                f"Last event: {s['lastEvent']}.")

    # ------------------------------------------------------------ the local step: getting a stuck bot moving

    def near(self, side, point, radius):
        o = side.origin()
        return bool(o) and math.dist(o[:2], point[:2]) <= radius + 24 and abs(o[2] - point[2]) < 110

    def note_trail(self, side):
        """Where each bot was over the last 15 s (a case's where10s), and the last link hop it was on."""
        state = side.state
        if not state or not state.get("origin"):
            return
        trail = self.trail.setdefault(side.name, collections.deque())
        if state.get("health", 1) <= 0:
            trail.clear()       # dead: where it was before means nothing after the respawn
            self.__dict__.setdefault("stood_anchor", {}).pop(side.name, None)
            return
        stamp = time.time()
        if not trail or trail[-1][1] != state["origin"] or stamp - trail[-1][0] > 1:
            trail.append((stamp, list(state["origin"])))
        # where it stood still for STOOD_FOR s or more (dry_spot's fall-back spots), per map; not cleared by a jump
        here = getattr(self, "map", None)
        anchors = self.__dict__.setdefault("stood_anchor", {})
        anchor = anchors.get(side.name)
        if anchor is None or anchor[2] != here or math.dist(anchor[1][:3], state["origin"][:3]) > 16:
            if anchor is not None and anchor[2] == here and stamp - anchor[0] >= self.STOOD_FOR:
                self.__dict__.setdefault("stood", {}).setdefault(side.name, collections.deque(maxlen=40)).append(
                    (here, list(anchor[1])))
            anchors[side.name] = (stamp, list(state["origin"]), here)
        while trail and stamp - trail[0][0] > 15:
            trail.popleft()
        if state.get("hop"):
            self.last_hop[side.name] = (stamp, dict(state["hop"]))

    def where_ago(self, side, seconds):
        """The bot's place `seconds` ago: the newest trail entry at least that old, else the oldest one."""
        trail = self.trail.get(side.name) or []
        old = [o for t, o in trail if time.time() - t >= seconds]
        if old:
            return old[-1]
        return trail[0][1] if trail else side.origin()

    def nearby(self, side):
        """Movers within 256 units of the bot (a fresh bot_dump from its own game) and the partner's state."""
        origin = side.origin() or [0, 0, 0]
        path = f"{self.run_dir}/unstick-{side.name}.jsonl"
        try:
            os.remove(path)
        except OSError:
            pass
        side.send(f"bot_dump {path}")
        sizes = []

        def written():
            try:
                sizes.append(os.path.getsize(path))
            except OSError:
                return False
            return len(sizes) >= 2 and sizes[-1] == sizes[-2] and sizes[-1] > 0
        self.wait_for(written, 3)
        movers = []
        try:
            lines = open(path).read().split("\n")
        except OSError:
            lines = []
        for line in lines:
            if not line.startswith('{"num"'):
                continue
            try:
                ent = json.loads(line)
            except ValueError:
                continue
            if ent.get("eType") != 4 or ent.get("classname") in ("func_rotating", "func_pendulum", "func_bobbing"):
                continue
            reach = 256 + max(ent.get("size", [0, 0])[:2]) / 2
            gap = math.dist(ent["center"], origin)
            if gap <= reach:
                movers.append({"num": ent["num"], "classname": ent["classname"], "targetname": ent.get("targetname"),
                               "center": ent["center"], "dist": round(gap)})
        movers.sort(key=lambda m: m["dist"])
        partner = next((s for s in self.walk_sides if s is not side), None)
        free = (partner is not None and partner.name not in self.in_case and (partner.state or {}).get("health", 0) > 0
                and not (partner.state or {}).get("inCamera"))
        return {"movers": movers, "partner": "on the same walk and free to go first" if free else None,
                "partnerSide": partner if free else None}

    def current_link(self, side):
        """The link hop the bot was on in the last 15 s, as (from, to, kind number, need, ok, fail), or None."""
        seen = self.last_hop.get(side.name)
        if not seen or time.time() - seen[0] > 15:
            return None
        hop = seen[1]
        kind = {"walk": 1, "crouch": 2, "drop": 3, "jump": 4, "ride": 5}.get(hop.get("kind"))
        a, b = hop.get("from", -1), hop.get("to", -1)
        if kind is None or a is None or b is None or a < 0 or b < 0:
            return None
        for f, t, k, need, ok, fail, _source in (side.state or {}).get("linkStats", []):
            if (f, t) == (a, b):
                return a, b, k, need, ok, fail
        return a, b, kind, 0, 0, 0

    def offered_moves(self, side, nearby):
        moves = [m for m in unstick.MOVES if m not in ("ride", "avoid_link", "partner_first")]
        if nearby.get("movers"):
            moves.append("ride")
        if self.current_link(side):
            moves.append("avoid_link")
        if nearby.get("partnerSide"):
            moves.append("partner_first")
        return moves

    def run_move(self, side, move, point, radius, nearby):
        """One move as bot commands. Returns the seconds to wait for arrival or progress after it."""
        o = side.origin() or point
        goto = f"bot_goto {point[0]} {point[1]} {point[2]} {radius}"
        seconds = unstick.MOVE_SECONDS

        def toward(d):
            # the point d units from the bot toward the goal (negative: away from it), at the bot's height
            flat = math.dist(o[:2], point[:2]) or 1
            return [round(o[0] + (point[0] - o[0]) * d / flat), round(o[1] + (point[1] - o[1]) * d / flat), o[2]]

        def walk_first(at, limit):
            side.send(f"bot_goto {at[0]} {at[1]} {at[2]} 16")
            self.wait(0.5)
            self.wait_for(lambda: self.near(side, at, 0) or (side.state or {}).get("health", 1) <= 0
                          or abs((side.origin() or o)[2] - o[2]) > 48
                          or (side.state or {}).get("goal", {}).get("status") in ("stuck", "unreachable", "arrived"),
                          limit)
        if move == "jump":
            side.send(f"bot_look {point[0]} {point[1]} {point[2]}")
            side.send("bot_tap jump 250")
            side.send(goto)
            self.wait(0.6)
            side.send("bot_look off")
        elif move == "crouch":
            side.send("bot_tap crouch 1500")
            side.send(goto)
        elif move == "drop":
            walk_first(toward(96), 3)
            side.send(goto)
        elif move == "ride":
            mover = nearby["movers"][0]
            side.send(f"bot_ride {mover['num']} {point[0]} {point[1]} {point[2]}")
            seconds = 20        # waiting for the lift to come is part of a ride
        elif move == "use":
            side.send(f"bot_look {point[0]} {point[1]} {point[2]}")
            self.wait(0.4)
            side.send("bot_tap use 200")
            self.wait(0.5)
            side.send("bot_look off")
            side.send(goto)
        elif move == "back_up":
            walk_first(toward(-64), 2.5)
            side.send(goto)
        elif move == "avoid_link":
            link = self.current_link(side)
            if link:
                a, b, kind, need, ok, fail = link
                # given up the way plan 2's memory gives a link up (CoopMove_LinkDropped: fail >= 3 and > 2 ok);
                # its walks so far kept, so the merge into the fleet's memory adds only these fails
                side.send(f"bot_link {a} {b} {kind} {need} {ok} {max(fail + 3, 2 * ok + 1)}")
            side.send("bot_stop")
            self.wait(0.3)
            side.send(goto)
        elif move == "wait":
            side.send("bot_stop")
            self.wait(5)
            side.send(goto)
        elif move == "partner_first":
            partner = nearby["partnerSide"]
            side.send("bot_stop")
            partner.send(f"bot_goto {point[0]} {point[1]} {point[2]} 64")
            self.wait(8)
            partner.send(goto)
            side.send(goto)
        return seconds

    def next_case_number(self):
        """The stuck cases' running count over all runs, kept in bot-state/unstick/counters/control.json (fleet runs
        overlap: under its lock): every 5th case is a control case (unstick.is_control)."""
        path = f"{STATE_DIR}/unstick/counters/control.json"
        with locked(path):
            n = (read_json(path, {}) or {}).get("cases", 0)
            write_json(path, {"cases": n + 1})
        return n

    def unstick(self, side, point, radius, status):
        """A stuck case: up to 3 moves (remembered, the model's, or the coded order in a control case) before the
        shortcut. Each is recorded in bot-state/unstick/<map>.json and decisions.jsonl. True when a move got the bot
        to the goal or at least 48 units closer, without dying. A case on a level that changed under it is dropped
        (its place is on the new level, its goal on the old one)."""
        if self.left_map():
            return False
        state = side.state or {}
        door = state.get("blockDoor")
        key = unstick.spot_key(self.map, state.get("origin") or point, point)
        store = f"{STATE_DIR}/unstick/{self.map}.json"
        with locked(store):
            before = read_json(store, {}) or {}
        was_opus = unstick.opus_case(before.get(key))
        cases = copy.deepcopy(before)
        case = cases.setdefault(key, unstick.new_case())
        for field, value in unstick.new_case().items():
            case.setdefault(field, value)
        kind = (state.get("blockedBy") or {}).get("kind") or ("door" if door else "")
        case.update({"where10s": self.where_ago(side, 10), "goal": list(point), "radius": radius, "kind": kind,
                     "side": side.name, "map": self.map, "lastSeen": now(), "lastRun": self.run_id,
                     "roam": bool(self.route and self.route.get("kind") == "roam")})
        case["statuses"] = dict(case["statuses"], **{status: case["statuses"].get(status, 0) + 1})
        if not unstick.opus_worthy(status, door):
            case["noOpus"] = f"a door with a reason: {door.get('words')}" if door else "not a case for Opus"
        control = unstick.is_control(self.next_case_number())
        self.case_count += 1
        self.in_case.add(side.name)
        tried, moved, last = [], False, None
        question = "Which move gets the stuck bot moving toward its goal?"
        try:
            while True:
                if (side.state or {}).get("health", 1) <= 0 or (side.state or {}).get("inCamera") or self.left_map():
                    break       # dead, in a cutscene or on another level: go() handles it as for any walk
                if tried and unstick.door_reason((side.state or {}).get("blockDoor")):
                    break       # a door no move opens closes the way now: no more moves (go() closes it for a roam)
                nearby = self.nearby(side)
                text = unstick.state_text(side.state, point, tried, {k: v for k, v in nearby.items()
                                                                     if k != "partnerSide"})
                options_seen = {}

                def ask(options):
                    default = next(m for m in unstick.coded_order(kind) + list(unstick.MOVES) if m in options)
                    options_seen["default"] = default
                    chosen = self.decide(question, text, options, default, log=False)
                    return chosen, self.last_decision["source"]
                offered = [m for m in self.offered_moves(side, nearby) if m not in case.get("deadly", [])]
                pick = unstick.next_move(case["moves"], kind, tried, control, ask, offered)
                if not pick:
                    break
                move, source = pick
                tried.append(move)
                start = side.origin() or point
                before_dist = math.dist(start, point)
                deaths = side.deaths
                seconds = self.run_move(side, move, point, radius, nearby)
                self.wait(0.5)
                self.wait_for(lambda: self.near(side, point, radius) or side.deaths > deaths
                              or math.dist(side.origin() or start, point) <= before_dist - unstick.PROGRESS, seconds)
                if self.left_map():
                    break       # the level changed during the move: its outcome is not this spot's
                after = side.origin() or start
                ok = unstick.moved_on(before_dist, math.dist(after, point), self.near(side, point, radius),
                                      side.deaths > deaths)
                again = self.blocked_again(side, point, radius, door) if ok else None
                if again and not self.left_map():
                    # closer, but up against the same door again (cairn_bay's door 219): not unstuck
                    ok = False
                    self.event(f"{side.name}: {move} got {round(before_dist - math.dist(after, point))} units closer, "
                               f"but door {again['num']} {again.get('targetname') or ''} blocks it again within "
                               f"{unstick.MOVE_SECONDS} s: not unstuck", "info")
                unstick.record(cases, key, move, ok, source, self.run_id, at=time.time(), died=side.deaths > deaths)
                decision = dict(self.last_decision) if source in ("semif", "default") else {
                    "at": now(), "question": question, "state": text, "choice": move, "source": source,
                    "probabilities": None, "default": options_seen.get("default")}
                decision.update({"kind": "unstick", "outcome": ok, "case": key, "control": control, "move": move,
                                 "side": side.name, "status": status,
                                 "proof": bool(self.route and self.route.get("proof"))})
                if again:
                    decision["blockedAgain"] = again.get("num")
                self.log_decision(decision)
                last = (move, source)
                if again and unstick.door_reason(again):
                    break       # no further move opens that door either
                if ok:
                    moved = True
                    break
        finally:
            self.in_case.discard(side.name)
            if self.left_map():
                merged = before         # nothing kept: see the docstring
            else:
                with locked(store):
                    merged = unstick.merge_cases(read_json(store, {}) or {}, before, cases)
                    write_json(store, merged)
        if self.left_map():
            if getattr(self, "game_end_line", None):
                return False
            self.event(f"{side.name}'s stuck case at {key} dropped: the level changed to "
                       f"{self.host.state.get('map')} during it", "info")
            return False
        where = " ".join(str(round(c)) for c in (state.get("origin") or point))
        if moved:
            self.event(f"UNSTUCK {side.name}: {last[0]} ({last[1]}) at {key}", "info")
            journal_text = None
        else:
            self.event(f"STILL STUCK {side.name} at {key} after {', '.join(tried) or 'no move'}", "warn")
            journal_text = (f"Opus case: {side.name} stuck at {self.map} {where} on the way to "
                            f"{' '.join(str(round(c)) for c in point)} ({kind or status}); the local moves failed")
        if journal_text and not was_opus and unstick.opus_case(merged.get(key)):
            journal("dev", journal_text, spot=key)
        return moved

    def bot_node(self, side):
        """The roam graph's waypoint a bot is at: the game's own (state "waypoint") or else the nearest one with floor."""
        graph, state = self.roam_graph or [], side.state or {}
        ids = {n["node"] for n in graph}
        if state.get("waypoint", -1) in ids:
            return state["waypoint"]
        origin = state.get("origin")
        if not origin or not graph:
            return None
        standing = getattr(self, "roam_standing", set())
        return min([n for n in graph if tuple(n["origin"]) in standing] or graph,
                   key=lambda n: math.dist(n["origin"], origin))["node"]

    def close_door(self, side, door):
        """A roam walk blocked by a door with a reason (locked, a key, opened elsewhere: unstick.door_reason): the door
        stays closed for the rest of this map's roam. The waypoint links through its box (a fresh dump) are cut, every
        roam goal they made reachable from the bots' waypoints is dropped (said once), and the bots are told the links
        are bad (bot_badlink, count 10) so their own planning goes around. Returns the dropped goals' points."""
        closed = self.__dict__.setdefault("closed_doors", {})
        if door["num"] in closed:
            return closed[door["num"]]
        closed[door["num"]] = set()
        graph = getattr(self, "roam_graph", None)
        if not graph:
            return set()
        ent = next((e for e in self.dump_ents(side, f"door{door['num']}") if e.get("num") == door["num"]), None)
        cut = door_links(graph, ent["center"], ent["size"]) if ent and ent.get("size") else []
        starts = {self.bot_node(s) for s in self.sides} - {None}
        done = self.__dict__.setdefault("roam_cut_links", set())
        before = reach(graph, starts, done)
        done.update(cut)
        behind = before - reach(graph, starts, done)
        dropped = set()
        for step in self.route["steps"][self.step_index:]:
            if step.get("do") == "goto" and not step.get("dropped") and step.get("node") in behind:
                step["dropped"] = f"behind door {door['num']}"
                dropped.add(tuple(step["at"]))
        closed[door["num"]] = dropped
        self.event(f"door {door['num']} {door.get('targetname') or ''} stays closed ({door.get('words')}): "
                   f"{len(dropped)} roam goals behind it dropped"
                   + (f" (waypoint links {', '.join(f'{a}>{b}' for a, b in cut)} cut)" if cut
                      else " (no waypoint link passes through it)" if ent else " (not in the dump)"), "info")
        for s in self.sides:
            if (s.state or {}).get("linksLoaded"):      # before its saved links are in, this would stand for them
                for a, b in cut:
                    s.send(f"bot_badlink {a} {b} 10")
        return dropped

    def blocked_again(self, side, point, radius, case_door, seconds=None):
        """After a move that got the bot closer: the door that blocks it again within the next seconds (a door with
        a reason, or the case's own door), None when it arrived or walked on unblocked."""
        def again():
            door = (side.state or {}).get("blockDoor")
            if door and (unstick.door_reason(door) or (case_door and door.get("num") == case_door.get("num"))):
                return door
            return None
        self.wait_for(lambda: again() or self.near(side, point, radius) or self.left_map()
                      or (side.state or {}).get("health", 1) <= 0, seconds or unstick.MOVE_SECONDS)
        return None if self.near(side, point, radius) else again()

    def left_map(self):
        """True once the host (the server) is on another level than the one being played (self.map), or once the game
        is over (the end credits ran): no level is left to play, so every walk and move loop ends (p24 hung in go()
        after the end: the guest's last state said inCamera, which kept the walk's deadline moving)."""
        if getattr(self, "game_end_line", None):
            return True
        current = (self.host.state or {}).get("map")
        return bool(current) and current != self.map

    # ------------------------------------------------------------ walking off the waypoint graph (offgraph.py)

    def off_graph_nodes(self):
        """The level's waypoints as [(id, origin)] and the origins with floor under them, read once per map: the
        roam's graph, else a fresh bot_dump of the host. ([], set()) when there are none or they cannot be read."""
        cache = self.__dict__.setdefault("offgraph_nodes", {})
        if self.map not in cache:
            nodes, floored = [], set()
            try:
                if getattr(self, "roam_graph", None):
                    nodes = [(n["node"], n["origin"]) for n in self.roam_graph]
                    floored = set(getattr(self, "roam_standing", set()))
                    path = f"{self.run_dir}/{self.map}-host-ents.jsonl"
                else:
                    path = f"{self.run_dir}/{self.map}-offgraph-host.jsonl"
                    self.host.send(f"bot_dump {path}")
                    self.wait_for(lambda: os.path.exists(path) and os.path.getsize(path) > 0, 5)
                    self.wait(0.5)      # the dump is written in one go; a moment for the last lines
                    graph = [json.loads(line) for line in open(path) if line.startswith('{"node"')]
                    nodes = [(n["node"], n["origin"]) for n in graph]
                    import types
                    quiet = types.SimpleNamespace(map=self.map, event=lambda *a, **k: None)
                    floored = {tuple(p) for p in Supervisor.grounded(quiet, [n[1] for n in nodes], path)}
                world = self.world()
                if world is not None:       # the movers where they stand (a tram is one): for start_off's walks
                    ents = [json.loads(line) for line in open(path) if line.startswith('{"num"')]
                    self.__dict__.setdefault("offgraph_movers", {})[self.map] = solid_movers(world, ents)
            except Abort:
                raise
            except Exception as error:
                self.event(f"off the waypoint graph: cannot read the waypoints of {self.map} "
                           f"({type(error).__name__}: {error})", "warn")
            cache[self.map] = (nodes, floored)
        return cache[self.map]

    def off_graph_why(self, side, point):
        """Why this side's walk to `point` cannot use the waypoint graph (offgraph.off_graph for where it stands or
        for the goal), or None: no reason, a door in the way (the door handling goes first), or a straight walk."""
        state = side.state or {}
        origin = state.get("origin")
        if offgraph is None or not origin or state.get("blockDoor") or state.get("health", 1) <= 0:
            return None
        world = self.world()
        if world is None:
            return None
        try:
            nodes, floored = self.off_graph_nodes()
            why = offgraph.off_graph(world, nodes, floored, origin)
            if (not why and OFFGRAPH_START
                    and side.name not in self.__dict__.setdefault("offgraph_walked", {}).get(self.map, set())):
                # its first walk here, from the spawn (artus_detention's tram)
                why = offgraph.start_off(world, nodes, floored, origin,
                                         self.__dict__.get("offgraph_movers", {}).get(self.map, ()))
            if why:
                why = f"the start: {why}"
            else:
                why = offgraph.off_graph(world, nodes, floored, point)
                why = why and f"the goal: {why}"
            if why and offgraph.clear_walk(world, tuple(origin), tuple(point)):
                return None         # the bot walks it straight by itself
            return why
        except Abort:
            raise
        except Exception as error:
            self.event(f"off the waypoint graph: the check failed ({type(error).__name__}: {error})", "warn")
            return None

    def stuck_off_graph(self, side):
        """A stuck bot with nothing in its way, more than 300 units from every waypoint with floor."""
        state = side.state or {}
        if offgraph is None or "in the way: nothing seen" not in (state.get("lastEvent") or "") or not state.get("origin"):
            return False
        nodes, floored = self.off_graph_nodes()
        return bool(nodes) and offgraph.far_from_floor(nodes, floored, state["origin"])

    def walk_off_graph(self, sides, point, radius, why):
        """_walk_off_graph, which must never break a run: on an error the walk goes on as it would have without it."""
        try:
            return self._walk_off_graph(sides, point, radius, why)
        except Abort:
            raise
        except Exception as error:
            self.event(f"the walk off the waypoint graph failed ({type(error).__name__}: {error})", "warn")
            return False

    def _walk_off_graph(self, sides, point, radius, why):
        """Walks the sides to `point` over the map's brushes, not the waypoint graph: an A* walk (offgraph.Grid,
        cached per map) handed to each bot as straight legs of up to 250 units, each one clear by the bot's own
        Bot_ClearWalk from where it stands. A leg with a jump on it (onto artus_detention's tram seats, its 24-unit
        steps) is sent with its goal raised so that Bot_ClearWalk passes, and jump is tapped where the bot stalls.
        The one with more walk left follows: it waits while the other is within 128 units, and no leg passes through
        or ends on the partner. A leg the game will not walk (its goal.how "nav": a curved patch; no headway) is
        stopped at once, that stretch costs more, and a new walk is planned. Never a teleport.
        True when every side got near the point; on any failure the caller goes on as it would have without this."""
        world = self.world()
        if world is None or offgraph is None:
            return False
        try:
            movers = solid_movers(world, self.dump_ents(self.host, "offgraph-movers"))
        except Exception:
            movers = []
        # one grid per map and per place of its movers (a tram, a lift that has moved: another grid)
        grids = self.__dict__.setdefault("offgraph_grids", {})
        key = (self.map, tuple(sorted((n, tuple(round(c) for c in o)) for n, o in movers)))
        grid = grids.setdefault(key, offgraph.Grid(world, movers=movers))
        grids[self.map] = grid
        goal = tuple(point)
        walkers = {}
        for side in sides:
            origin = side.origin()
            if not origin:
                continue
            began = time.time()
            path, info = grid.path(tuple(origin), goal)
            took = time.time() - began
            if path is None:
                self.event(f"{side.name}: no walk off the waypoint graph from {[round(c) for c in origin]} to "
                           f"{list(point)} ({info}, {took:.1f} s): the usual walk", "info")
                continue
            legs = offgraph.cut_legs(world, path, movers)
            jumps = sum(1 for _, h in legs if h)
            self.event(f"{side.name}: walking off the waypoint graph: {len(legs)} legs"
                       + (f" ({jumps} with a jump)" if jumps else "") + f", {info} units to {list(point)} "
                       f"(planned in {took:.1f} s; {why.get(side.name, why) if isinstance(why, dict) else why})",
                       "info")
            walkers[side.name] = {"side": side, "path": path, "at": 1, "leg": None, "index": 0, "sent": 0.0,
                                  "fails": 0, "longest": offgraph.LEG_MAX, "legs": 0, "replans": 0,
                                  "since": time.time(), "end": time.time() + 30 + info / 100, "held": None}
        if not walkers:
            return False
        done = set()

        def left(w):        # path length still to go
            p, i = w["path"], w["at"]
            return sum(math.dist(p[k], p[k + 1]) for k in range(i - 1, len(p) - 1)) if i <= len(p) else 0

        def give_up(name, text):
            w = walkers.pop(name)
            w["side"].send("bot_stop")
            self.event(f"{name}: the walk off the waypoint graph gives up after {w['legs']} legs: {text}", "warn")

        while walkers:
            self.tick()
            if self.left_map():
                return False
            for name, w in list(walkers.items()):
                side = w["side"]
                state = side.state or {}
                origin = side.origin()
                if self.near(side, point, radius):
                    done.add(name)
                    walkers.pop(name)
                    self.event(f"{name}: off the waypoint graph at {list(point)} after {w['legs']} legs, "
                               f"{int(time.time() - w['since'])} s", "info")
                    continue
                if state.get("health", 1) <= 0:
                    give_up(name, "died")
                    continue
                if state.get("inCamera"):
                    w["end"] += TICK
                    continue
                if time.time() > w["end"]:
                    give_up(name, "out of time")
                    continue
                partner = next((s for s in self.sides if s is not side), None)
                other = partner.origin() if partner and (partner.state or {}).get("health", 0) > 0 else None
                leg = w["leg"]
                if leg is not None and w.get("resend") and time.time() - w["resend"] >= 0.2:
                    # the jump off the stacked partner is on: the leg now, from up in the air
                    w["resend"] = None
                    w["sent"] = w["headway"] = time.time()
                    side.send(f"bot_goto {w['goal'][0]} {w['goal'][1]} {w['goal'][2]} 24")
                    continue
                if leg is not None:
                    goal_state = state.get("goal", {})
                    ours = goal_state.get("point") and math.dist(goal_state["point"], w["goal"]) < 2
                    # a jump leg is done on the new height only (the raised goal is nearly above the bot)
                    reached = (math.dist(origin[:2], leg[:2]) <= (24 if w["raise"] else 40)
                               and abs(origin[2] - leg[2]) < (16 if w["raise"] else 64))
                    bad = None
                    if not reached and ours and goal_state.get("how") == "nav":
                        # at once: on the waypoints from here it walks off somewhere (artus_detention: into the pit)
                        bad = "the game does not walk it straight (goal.how nav)"
                    elif not reached and ours and time.time() - w["sent"] > 0.5:
                        if goal_state.get("status") == "arrived" and not w["raise"]:
                            reached = True
                        elif goal_state.get("status") in ("stuck", "unreachable"):
                            bad = f"the bot is {goal_state.get('status')} on it"
                    gap = math.dist(origin, leg)
                    if gap < w["best"] - 16:
                        w["best"], w["headway"] = gap, time.time()
                    if (not reached and not bad and w["raise"] and w["taps"] < 3 and time.time() - w["headway"] > 0.6
                            and time.time() - w["tapped"] > 0.8):
                        side.send("bot_tap jump 250")     # at the seat, the step: the jump the leg was raised for
                        w["taps"] += 1
                        w["tapped"] = time.time()
                    if not reached and not bad and time.time() - w["headway"] > 4:
                        bad = "no headway in 4 s"
                    if reached:
                        w.update(at=w["index"] + 1, leg=None, fails=0, longest=offgraph.LEG_MAX)
                    elif bad and OFFGRAPH_START and other and math.dist(origin, other) < 16 and w["fails"] < 3:
                        # both on one spawn spot (artus_detention's tram): Bot_ClearWalk starts inside the partner's
                        # body and refuses every leg, though the two can walk out of each other. The partner
                        # crouches (its box top 16 up), this one jumps, and the leg goes again near the top of the
                        # jump, where the trace box (its bottom 6 below the origin) is above the partner's
                        w["fails"] += 1
                        partner.send("bot_tap crouch 1500")
                        side.send("bot_tap jump 250")
                        w["resend"] = time.time()
                        self.event(f"{name}: leg to {[round(c) for c in leg]}: {bad}, standing inside {partner.name}: "
                                   f"{partner.name} crouches, {name} jumps and goes ({w['fails']} of 4)", "info")
                        continue
                    elif bad:
                        # a curved patch or a slope the brushes do not show: that stretch costs more from now on
                        # (for this map), and a new walk from where the bot stands, with shorter legs
                        side.send("bot_stop")
                        w["fails"] += 1
                        w["longest"] = max(48, min(w["longest"], math.dist(origin, leg)) / 2)
                        w["leg"] = None
                        grid.avoid(origin, leg)
                        path, info = grid.path(tuple(origin), goal) if w["fails"] < 4 else (None, "")
                        self.event(f"{name}: leg to {[round(c) for c in leg]}: {bad}; "
                                   + (f"a new walk around it, {len(offgraph.cut_legs(world, path, movers))} legs "
                                      f"({w['fails']} of 4)" if path else "no new walk"), "info")
                        if path is None:
                            give_up(name, f"{w['fails']} legs in a row failed at {[round(c) for c in origin]}"
                                    + (f" ({info})" if info else ""))
                        else:
                            w.update(path=path, at=1)
                        continue
                    else:
                        continue
                # the next leg: the follower waits while the leader is near and still walking
                lead = walkers.get(partner.name) if partner else None
                if (lead is not None and other and math.dist(origin, other) < 128
                        and (left(lead) < left(w) - 1 or (abs(left(lead) - left(w)) <= 1 and name == "guest"))):
                    continue        # (the same walk left, both on one spawn spot: the host goes first)
                pick = offgraph.next_leg(world, tuple(origin), w["path"], w["at"], other, movers, w["longest"])
                if pick is None:
                    blocked = other and offgraph.next_leg(world, tuple(origin), w["path"], w["at"], None, movers,
                                                          w["longest"]) is not None
                    if blocked:
                        w["held"] = w["held"] or time.time()
                        if time.time() - w["held"] > 10:
                            give_up(name, "the partner stands in the way")
                        continue
                    if w["replans"] >= 3:
                        give_up(name, f"off its path at {[round(c) for c in origin]} after 3 new plans")
                        continue
                    w["replans"] += 1
                    path, info = grid.path(tuple(origin), goal)
                    if path is None:
                        give_up(name, f"no walk from {[round(c) for c in origin]} ({info})")
                        continue
                    self.event(f"{name}: off its path at {[round(c) for c in origin]}: a new walk, "
                               f"{len(offgraph.cut_legs(world, path, movers))} legs", "info")
                    w.update(path=path, at=1, longest=offgraph.LEG_MAX)
                    continue
                w["held"] = None
                w["index"], w["leg"], w["raise"] = pick
                w["sent"] = w["headway"] = time.time()
                w["best"] = math.dist(origin, pick[1])
                w["legs"] += 1
                w["taps"], w["tapped"] = 0, 0.0
                leg = [round(pick[1][0]), round(pick[1][1]), round(pick[1][2] + pick[2])]
                w["goal"] = leg
                side.send(f"bot_goto {leg[0]} {leg[1]} {leg[2]} 24")
        return len(done) == len(sides)

    # ------------------------------------------------------------------ the walk map (walkmap.py)

    HURT_STALL = 1.5        # a bot that moved under 24 units in this many seconds inside a hurt volume walks out
    HEALTH_LOW = 40         # under this, a walk through a hurt volume waits for a health item first
    HEALTH_ITEMS = ("item_medpak_instant",)     # picked up by touch: health at once
    HEALTH_REACH = 1500     # an item this near (flat) is tried on foot

    def hurt_info(self):
        """(hurt boxes, waypoints) of the map: the walk map's dump's trigger_hurt volumes on from the start
        (walkmap.hurt_boxes, the mild ones too) and its waypoints {node: (origin, edges, wet)}. Read once per map."""
        cache = self.__dict__.setdefault("hurt_cache", {})
        if self.map not in cache:
            cache[self.map] = ([], {})
            doc, _ = self.walk_map()
            if walkmap is not None and doc and doc.get("dump"):
                ents, nodes = walkmap.read_dump(doc["dump"])
                boxes = walkmap.hurt_boxes(ents, walkmap.map_keys(self.map))
                # the links taskgen closed (a trap field's trigger turns it on as the bots pass: kejim_base's
                # 68-69): no dry way runs over them either
                route = getattr(self, "route", None) or {}
                closed = {frozenset(l) for l in route.get("closed_links", []) if len(l) == 2} \
                    if route.get("map") in (None, self.map) else set()
                cache[self.map] = (boxes, {n["node"]: (tuple(n["origin"]),
                                                       [m for m in n.get("edges", [])
                                                        if frozenset((n["node"], m)) not in closed],
                                                       walkmap.in_hurt(n["origin"], [h["box"] for h in boxes]))
                                           for n in nodes})
        return cache[self.map]

    STOOD_FOR = 1.0         # a fall-back spot is one the bot stood still on this long (no ledge it slid off)
    HURT_EDGE = 64          # ... and this far (on the flat) from every hurt volume: not a ledge over the pit

    @staticmethod
    def flat_off(p, boxes):
        """How far p is from the nearest hurt box on the flat (x, y only: a ledge over a pit is in it); 0 inside."""
        return min((math.hypot(max(mn[0] - p[0], 0, p[0] - mx[0]), max(mn[1] - p[1], 0, p[1] - mx[1]))
                    for mn, mx in boxes), default=float("inf"))

    def safe_spot(self, p, boxes, world=None, movers=()):
        """A fall-back spot out of a hurt volume: HURT_EDGE or more from every hurt box on the flat, and, with the
        map, a floor the walk map's settle check keeps the player box on (no lip, no edge or slope it slides off)."""
        if self.flat_off(p, boxes) < self.HURT_EDGE:
            return False
        if world is not None and walkmap is not None:
            return walkmap.settle(world, tuple(p[:3]), movers) is not None
        return True

    def step_goal(self):
        """Where the route goes on from here: the current step's place (to, at, off), else the next step's."""
        steps = (getattr(self, "route", None) or {}).get("steps") or []
        at = getattr(self, "step_index", None)
        if not isinstance(at, int):
            return None
        for step in steps[at:at + 6]:
            p = step.get("to") or step.get("at") or step.get("off")
            if p and len(p) >= 3:
                return list(p[:3])
        return None

    def way_dry(self, p, goal, boxes, nodes):
        """True when the waypoint walk from p on to goal (nearest waypoint to each, the shortest way between) runs
        over no hurt box: a spot whose way on goes back across the pit is no way out (kejim_base run 46049, the
        ledge over the cell pit: back in it 4 s later, four times). True when it cannot tell (no goal, no way)."""
        if not goal or not nodes or walkmap is None:
            return True
        a = min(nodes, key=lambda n: math.dist(nodes[n][0], p))
        b = min(nodes, key=lambda n: math.dist(nodes[n][0], goal))
        dist, prev, heap = {a: 0.0}, {}, [(0.0, a)]
        while heap:
            d, n = heapq.heappop(heap)
            if n == b:
                break
            if d > dist.get(n, 1e18):
                continue
            for m in nodes[n][1]:
                if m in nodes and d + math.dist(nodes[n][0], nodes[m][0]) < dist.get(m, 1e18):
                    dist[m], prev[m] = d + math.dist(nodes[n][0], nodes[m][0]), n
                    heapq.heappush(heap, (dist[m], m))
        if b not in dist:
            return True
        way, n = [b], b
        while n != a:
            n = prev[n]
            way.append(n)
        points = [list(p)] + [list(nodes[n][0]) for n in reversed(way)] + [list(goal)]
        return not any(walkmap.segment_hits_box(points[i], points[i + 1], mn, mx, 0)
                       for i in range(len(points) - 1) for mn, mx in boxes)

    def dry_spot(self, o, boxes, side=None):
        """Where a bot stalled in a hurt volume goes (spot, how). A spot it stood still on for STOOD_FOR s or more
        (not a ledge it slid off), HURT_EDGE clear of every hurt volume on the flat, on a settled floor, whose
        waypoint way on to the route's next place runs over no hurt volume, a straight walk or one jump from o:
        (spot, "walk"|"jump"). Else the dry waypoint on the way on (nearest to o plus nearest to the next place,
        the same checks): (spot, "goto") when a waypoint in the volume o walks straight to joins it, else
        (spot, "shortcut") (kejim_base's cell pit: no walk out). (None, None) when there is no such waypoint."""
        world = self.world()
        movers = self.__dict__.get("offgraph_movers", {}).get(self.map, ())
        nodes = self.hurt_info()[1]
        goal = self.step_goal()
        if world is not None and offgraph is not None and side is not None:
            stood = [p for m, p in self.__dict__.get("stood", {}).get(side.name, ()) if m == self.map]
            anchor = self.__dict__.get("stood_anchor", {}).get(side.name)
            if anchor and anchor[2] == self.map and time.time() - anchor[0] >= self.STOOD_FOR:
                stood.append(list(anchor[1]))
            for p in sorted(stood, key=lambda q: math.dist(q, o)):
                if walkmap.in_hurt(p, boxes) or not self.safe_spot(p, boxes, world, movers) or \
                        not self.way_dry(p, goal, boxes, nodes):
                    continue
                if offgraph.clear_walk(world, tuple(o), tuple(p), movers):
                    return [round(c, 1) for c in p], "walk"
                if offgraph.jump_walk(world, tuple(o), tuple(p), movers) is not None:
                    return [round(c, 1) for c in p], "jump"
        dry = [n for n, (q, _, wet) in nodes.items() if not wet and self.safe_spot(q, boxes, world, movers)]
        if not dry:
            return None, None
        on = [n for n in dry if self.way_dry(nodes[n][0], goal, boxes, nodes)] or dry
        near = [n for n in on if math.dist(nodes[n][0], o) <= 800] or on
        target = min(near, key=lambda n: math.dist(nodes[n][0], o) + (math.dist(nodes[n][0], goal) if goal else 0))
        spot = list(nodes[target][0])
        # a waypoint in the volume o walks straight to, joined to the target on the waypoint links: walked there
        wet_near = sorted((math.dist(q, o), n) for n, (q, _, wet) in nodes.items() if wet and math.dist(q, o) <= 400)
        for _, n in wet_near[:4]:
            if world is not None and offgraph is not None and not offgraph.clear_walk(world, tuple(o), nodes[n][0]):
                continue
            seen, todo = {n}, [n]
            while todo:
                a = todo.pop()
                if a == target:
                    return spot, "goto"
                for b in nodes[a][1]:
                    if b in nodes and b not in seen:
                        seen.add(b)
                        todo.append(b)
        return spot, "shortcut"

    CHUTE_REACH = 400       # how far from the bot a floor out of a death chute is looked for
    CHUTE_TIMES = 6         # chute shortcuts a bot gets on one map

    def death_chutes(self):
        """The trigger_push volumes that carry a player into a lethal trigger_hurt (100 or more a second), read once
        per map: [(mins, maxs)]. ns_hideout's garbage conveyor: trigger_push *35 pushes toward the grinder's
        trigger_hurt *21 (dmg 10000); both bots, dumped on it at the start, died there every time (in the
        single-player game Kyle throws the saber at the bars beside it and jumps through)."""
        cache = self.__dict__.setdefault("chute_cache", {})
        if self.map in cache:
            return cache[self.map]
        cache[self.map] = []
        if walkmap is None:
            return []
        doc, _ = self.walk_map()
        dump = (doc or {}).get("dump")
        if not dump:
            tasks = read_json(f"{os.path.dirname(ROUTES_DIR)}/tasks/{self.map}.json") or {}
            dump = tasks.get("dump")
        if not dump or not os.path.exists(dump):
            return []
        ents, _ = walkmap.read_dump(dump)
        keys = walkmap.map_keys(self.map)
        lethal = [h["box"] for h in walkmap.hurt_boxes(ents, keys) if h["rate"] >= 100]
        spots = {}
        try:
            import bspents
            for e in bspents.entities(self.map):
                if e.get("targetname") and e.get("origin"):
                    spots.setdefault(e["targetname"], [float(v) for v in e["origin"].split()])
        except (SystemExit, Exception):
            return []
        for e in ents:
            c, size, to = e.get("center"), e.get("size"), spots.get(e.get("target") or "")
            if e.get("classname") != "trigger_push" or not c or not size or not any(size) or not to:
                continue
            if any(walkmap.segment_hits_box(c, to, mn, mx, pad=0) for mn, mx in lethal):
                cache[self.map].append(([c[i] - size[i] / 2 for i in range(3)], [c[i] + size[i] / 2 for i in range(3)]))
        if cache[self.map]:
            self.event(f"death chutes on {self.map}: {len(cache[self.map])} trigger_push volume(s) into a lethal "
                       f"trigger_hurt; a bot in one is taken out of it", "info")
        return cache[self.map]

    def chute_spot(self, o, chutes):
        """The nearest floor out of every death chute and hurt volume, within CHUTE_REACH on the flat and 160 up or
        down of o; None when there is none."""
        world = self.world()
        if world is None:
            return None
        boxes = [h["box"] for h in self.hurt_info()[0]]
        top = max(mx[2] for _, mx in chutes)
        best = None
        for r in range(32, self.CHUTE_REACH + 1, 32):
            for k in range(max(8, r // 16)):
                a = 2 * math.pi * k / max(8, r // 16)
                x, y = o[0] + r * math.cos(a), o[1] + r * math.sin(a)
                z = world.stand(x, y, o[2] + 96, maxdrop=256)
                if z is None or abs(z - o[2]) > 160:
                    continue
                p = [round(x), round(y), round(z)]
                if any(all(mn[i] - 24 <= p[i] <= mx[i] + 24 for i in range(3)) for mn, mx in chutes):
                    continue
                if walkmap.in_hurt(p, boxes) or p[2] > top:
                    continue        # in a hurt volume, or above the chute (back where the bot fell from)
                if not any(self.chute_sight(world, o, p, h) for h in (8, 40, 56)):
                    continue        # behind a wall: another room (an opening, or bars a brush entity, is seen through)
                d = math.dist(p, o)
                if best is None or d < best[0]:
                    best = (d, p)
            if best is not None:
                return best[1]
        return None

    @staticmethod
    def chute_sight(world, a, b, h):
        """True when the line from a to b, both h above the origin, runs clear of the map's brushes (8-unit steps)."""
        n = max(1, int(math.dist(a, b) / 8))
        return not any(world.solid((a[0] + (b[0] - a[0]) * i / n, a[1] + (b[1] - a[1]) * i / n,
                                    a[2] + h + (b[2] - a[2]) * i / n)) for i in range(n + 1))

    def chute_guard(self, side):
        """Every tick: a living bot inside a death chute (death_chutes) is taken out of it at once, to the nearest
        floor beside it (a logged shortcut, CHUTE_TIMES a map at most)."""
        state = side.state or {}
        o = state.get("origin")
        if not o or state.get("health", 1) <= 0 or state.get("inCamera") or state.get("map") != self.map:
            return
        chutes = self.death_chutes()
        if not chutes or not any(all(mn[i] <= o[i] <= mx[i] for i in range(3)) for mn, mx in chutes):
            return
        done = self.__dict__.setdefault("chute_done", {})
        key = (self.map, side.name)
        times, last = done.get(key, (0, 0.0))
        if times >= self.CHUTE_TIMES or time.time() - last < 3:
            return
        spot = self.chute_spot(o, chutes)
        if spot is None:
            # none from here (still falling in, or past the last opening): looked for again next tick, said once
            said = self.__dict__.setdefault("chute_said", set())
            if key not in said:
                said.add(key)
                self.event(f"CHUTE {side.name}: in a trigger_push into a lethal trigger_hurt at {o}: no floor out "
                           f"of it in sight within {self.CHUTE_REACH} yet", "warn")
            return
        done[key] = (times + 1, time.time())
        side.send("bot_stop")
        self.shortcut(side, spot, f"carried by a trigger_push into a lethal trigger_hurt at {[round(c) for c in o]}")

    def leave_hurt(self, side):
        """Every tick: a living bot inside a hurt volume that has stalled or waits (moved under 24 units in
        HURT_STALL s) and is losing health there walks at once to the nearest dry place (dry_spot), before any other
        unstick move: kejim_base's cell pit (trigger_hurt 135) killed both bots, stuck for 15 s. Losing health: a
        volume a switch has turned off (kejim_base's hurtbrushes) leaves a waiting bot alone. Not again for 4 s."""
        state = side.state or {}
        o = state.get("origin")
        if not o or state.get("health", 1) <= 0 or walkmap is None:
            return
        now = time.time()
        seen = self.__dict__.setdefault("health_seen", {}).setdefault(side.name, collections.deque())
        life = state.get("health", 0) + (state.get("armor") or 0)     # damage takes armor first
        if state.get("health") is not None and (not seen or seen[-1][1] != life or now - seen[-1][0] > 1):
            seen.append((now, life))
        while seen and now - seen[0][0] > 6:
            seen.popleft()
        if now < getattr(side, "hurt_left", 0):
            return
        boxes = [h["box"] for h in self.hurt_info()[0]]
        if not boxes or not walkmap.in_hurt(o, boxes):
            return
        trail = self.trail.get(side.name) or []
        if not trail or time.time() - trail[0][0] < self.HURT_STALL:
            return      # just came in: it may be walking through
        before = self.where_ago(side, self.HURT_STALL)
        if before and math.dist(before[:3], o[:3]) > 24:
            return      # walking through
        then = [h for t, h in seen if now - t >= self.HURT_STALL]
        if not then or life >= then[-1]:
            return      # not losing health: the volume is off, or hurts something else
        side.hurt_left = time.time() + 4
        nums = [h["num"] for h in self.hurt_info()[0] if walkmap.in_hurt(o, [h["box"]])]
        spot, how = self.dry_spot(o, boxes, side)
        if spot is None:
            self.event(f"{side.name}: stalled in trigger_hurt {nums} at {[round(c) for c in o]}, no dry place "
                       f"found near", "warn")
            return
        text = " ".join(f"{c:g}" for c in spot)
        if how == "shortcut":
            if getattr(self, "no_shortcuts", False):
                self.event(f"{side.name}: stalled in trigger_hurt {nums} at {[round(c) for c in o]}: no walk out, and "
                           f"no shortcuts in this run", "warn")
                return
            side.shortcuts = getattr(side, "shortcuts", 0) + 1
            self.trail.setdefault(side.name, collections.deque()).clear()
            self.event(f"SHORTCUT {side.name}: jumps to {spot} (stalled in trigger_hurt {nums}: no walk out)",
                       "shortcut")
            side.send(f"setviewpos {spot[0]:g} {spot[1]:g} {spot[2] + 8:g} 0")
        elif how == "goto" or getattr(side, "straight_ok", None) is False:
            side.send(f"bot_goto {text} 24")
        else:
            side.send(f"bot_straight {text} {how} 3")
        self.event(f"LEAVE HURT {side.name}: stalled in trigger_hurt {nums} at {[round(c) for c in o]} (health "
                   f"{state.get('health')}): to {spot} ({how})", "warn")

    TURRET_STALL = 3.0      # a bot standing this long in a live turret's sight moves to cover
    TURRET_EYE = 31         # the turret aims at the eye: origin + view height 26, + 5 (g_turret.cpp)
    TURRET_MARGIN = 64      # its range (BSP "radius", 512 by default) and this much

    def map_turrets(self):
        """The map's misc_turret entities from the walk map's dump: [{num, origin, radius, flip}] (radius from the
        BSP's "radius" key, matched by origin; 512 when none). Read once per map."""
        cache = self.__dict__.setdefault("turret_cache", {})
        if self.map in cache:
            return cache[self.map]
        cache[self.map] = []
        doc, _ = self.walk_map()
        if walkmap is None or not doc or not doc.get("dump"):
            return []
        ents, _ = walkmap.read_dump(doc["dump"])
        radius = {}
        try:
            import bspents
            for e in bspents.entities(self.map):
                if e.get("classname") == "misc_turret" and e.get("origin"):
                    radius[tuple(round(float(c)) for c in e["origin"].split())] = float(e.get("radius") or 512)
        except Exception:
            pass
        cache[self.map] = [{"num": e["num"], "origin": list(e["origin"]), "flip": bool(e.get("spawnflags", 0) & 2),
                            "radius": next((r for p, r in radius.items() if math.dist(p, e["origin"]) <= 16), 512.0)}
                           for e in ents if e.get("classname") == "misc_turret" and e.get("origin")]
        return cache[self.map]

    def live_turrets(self):
        """The numbers of the turrets that are on now (health left, the start-off flag 1 cleared: turret2 on
        kejim_base after its trigger), from the host's dump to its own file, asked for at most every 3 s and read
        on the next call (never waits). None until the first dump came."""
        probe = f"{self.run_dir}/turret-probe.jsonl"
        if os.path.exists(probe) and tasklist is not None:
            ents = tasklist.read_dump(probe)
            if ents is not None:
                self.turrets_on = {n for n, e in ents.items() if e.get("classname") == "misc_turret"
                                   and e.get("health", 0) > 0 and not e.get("spawnflags", 0) & 1}
                self.turrets_seen = time.time()
                os.remove(probe)
            elif time.time() - os.path.getmtime(probe) > 10:
                os.remove(probe)
        if not os.path.exists(probe) and time.time() - getattr(self, "turrets_asked", 0) > 3:
            self.turrets_asked = time.time()
            self.host.send(f"bot_dump {probe}")
        return getattr(self, "turrets_on", None)

    ATST_AVOID = 200        # no goal, aside spot or wait this near (across) a live AT-ST: it crushes (mod 36, 100 a
    #                         frame; artus_topside run 20261209-002130-30129: 8 deaths under atst1)
    ATST_BACK = 280         # a bot nearer than this backs off ...
    ATST_TO = 480           # ... to this far from it
    ATST_SEEN = 1500        # an AT-ST this near: the heaviest ranged weapon the bot carries, in hand
    ATST_PROBE = 2.0        # the host's dump for where they are, at most this often
    # (weapon, its ammo index): heaviest ranged first. The bot picked its stun baton (13) and walked up to atst1.
    RANGED = ((9, 5), (6, 4), (8, 4), (7, 3), (10, 7), (5, 3), (4, 3), (3, 2), (2, 2))

    def map_has_atst(self):
        """The map spawns an AT-ST (an NPC spawner or NPC whose type is atst): only then are the dumps asked for."""
        cache = self.__dict__.setdefault("atst_maps", {})
        if self.map not in cache:
            found = False
            try:
                import bspents
                found = any("atst" in str(e.get("classname", "")).lower() or
                            str(e.get("NPC_type", "")).lower() == "atst" for e in bspents.entities(self.map))
            except Exception:
                pass
            cache[self.map] = found
        return cache[self.map]

    def live_walkers(self):
        """[(num, origin)] of the live AT-STs (an NPC of type atst with health left), from the host's dump to its own
        file, asked for at most every ATST_PROBE s and read on the next call (never waits)."""
        probe = f"{self.run_dir}/walker-probe.jsonl"
        if os.path.exists(probe) and tasklist is not None:
            ents = tasklist.read_dump(probe)
            if ents is not None:
                self.walkers_on = [(n, list(e["origin"])) for n, e in ents.items()
                                   if str(e.get("npcType", "")).lower() == "atst" and e.get("health", 0) > 0 and
                                   e.get("isClient") and e.get("origin")]
                os.remove(probe)
            elif time.time() - os.path.getmtime(probe) > 10:
                os.remove(probe)
        if not os.path.exists(probe) and time.time() - getattr(self, "walkers_asked", 0) > self.ATST_PROBE:
            self.walkers_asked = time.time()
            self.host.pending.append(f"bot_dump {probe}")
        return getattr(self, "walkers_on", [])

    def ranged_weapon(self, side):
        """The heaviest ranged weapon the bot carries with ammo left (RANGED), or None."""
        st = side.state or {}
        have, ammo = int(st.get("weapons") or 0), list(st.get("ammo") or [])
        for weapon, index in self.RANGED:
            if have & (1 << weapon) and index < len(ammo) and ammo[index] > 0:
                return weapon
        return None

    def walker_filter(self, side, command):
        """A bot_goto or bot_straight to within ATST_AVOID of a live AT-ST goes to the edge of that ring instead."""
        parts = command.split()
        if not parts or parts[0] not in ("bot_goto", "bot_straight") or len(parts) < 4:
            return command
        try:
            p = [float(parts[1]), float(parts[2]), float(parts[3])]
        except ValueError:
            return command
        for num, at in getattr(self, "walkers_on", []):
            d = math.hypot(p[0] - at[0], p[1] - at[1])
            if d >= self.ATST_AVOID or abs(p[2] - at[2]) > 300:
                continue
            o = side.origin() or p
            ux, uy = (p[0] - at[0], p[1] - at[1]) if d > 1 else (o[0] - at[0], o[1] - at[1])
            n = math.hypot(ux, uy) or 1.0
            q = [round(at[0] + ux / n * (self.ATST_AVOID + 64)), round(at[1] + uy / n * (self.ATST_AVOID + 64)),
                 round(p[2])]
            if time.time() - getattr(side, "atst_said", 0) > 5:
                side.atst_said = time.time()
                self.event(f"ATST AVOID {side.name}: {parts[0]} to {[round(c) for c in p]} is {d:.0f} from the AT-ST "
                           f"{num} at {[round(c) for c in at]}: to {q} instead", "info")
            return " ".join([parts[0]] + [f"{c:g}" for c in q] + parts[4:])
        return command

    def walker_guard(self, side):
        """On a map with an AT-ST: the heaviest ranged weapon in hand while one is near (bot_weapon), back off when
        one comes within ATST_BACK, and no goal within ATST_AVOID of one (walker_filter on every command)."""
        if not getattr(self, "map", None) or not self.map_has_atst():
            if getattr(side, "guard", None) is not None:
                side.guard = None
            if getattr(side, "weapon_forced", None):
                side.pending.append("bot_weapon 0")
                side.weapon_forced = None
            return
        side.guard = self.walker_filter
        walkers = self.live_walkers() if side is self.host else getattr(self, "walkers_on", [])
        o = side.origin()
        if not o:
            return
        near = sorted((math.hypot(at[0] - o[0], at[1] - o[1]), num, at) for num, at in walkers
                      if abs(at[2] - o[2]) <= 400)
        near = [x for x in near if x[0] <= self.ATST_SEEN]
        forced = getattr(side, "weapon_forced", None)
        if near:
            pick = self.ranged_weapon(side)
            if pick and pick != forced:
                side.pending.append(f"bot_weapon {pick}")
                side.weapon_forced = pick
                self.event(f"ATST {side.name}: the AT-ST {near[0][1]} is {near[0][0]:.0f} away: weapon {pick} in hand",
                           "info")
        elif forced:
            side.pending.append("bot_weapon 0")
            side.weapon_forced = None
        if not near or near[0][0] >= self.ATST_BACK or time.time() - getattr(side, "backed_at", 0) < 1.5:
            return
        d, num, at = near[0]
        ux, uy = (o[0] - at[0], o[1] - at[1]) if d > 1 else (1.0, 0.0)
        n = math.hypot(ux, uy) or 1.0
        world = self.world() if hasattr(self, "world") else None
        spot = None
        for turn in (0, 30, -30, 60, -60, 90, -90, 135, -135):
            a = math.atan2(uy, ux) + math.radians(turn)
            q = [at[0] + math.cos(a) * self.ATST_TO, at[1] + math.sin(a) * self.ATST_TO, o[2]]
            if world is None or offgraph is None:
                spot = q
                break
            z = offgraph.stand(world, q[0], q[1], o[2] + 18, 18 + 64)
            if z is None:
                continue
            q[2] = round(z + 0.5, 1)
            if offgraph.clear_walk(world, tuple(o), tuple(q)):
                spot = q
                break
        side.backed_at = time.time()
        if spot is None:
            spot = [at[0] + ux / n * self.ATST_TO, at[1] + uy / n * self.ATST_TO, o[2]]
            side.pending.append(f"bot_goto {spot[0]:.0f} {spot[1]:.0f} {spot[2]:.0f} 48")
        else:
            side.pending.append(f"bot_straight {spot[0]:.0f} {spot[1]:.0f} {spot[2]:g} walk 3")
        self.event(f"ATST BACK OFF {side.name}: the AT-ST {num} is {d:.0f} away at {[round(c) for c in at]}: to "
                   f"{[round(c) for c in spot]}", "warn")

    def turret_sight(self, p, on, wide=False):
        """The live turrets (numbers in `on`) that see p: in range, and a trace with solid brushes only (a player
        clip lets shots through) from the turret's muzzle (origin 20 down, 20 up hung upside down) to the eye.
        wide: the eye 16 to each side too (a cover spot: no shoulder round the corner)."""
        world = self.world()
        if world is None or offgraph is None or not p:
            return []
        eyes = [(p[0] + dx, p[1] + dy, p[2] + self.TURRET_EYE)
                for dx, dy in ([(0, 0), (16, 0), (-16, 0), (0, 16), (0, -16)] if wide else [(0, 0)])]
        seen = []
        for t in self.map_turrets():
            if t["num"] not in on:
                continue
            o = t["origin"]
            muzzle = (o[0], o[1], o[2] + (20 if t["flip"] else -20))
            for eye in eyes:
                if math.dist(muzzle, eye) > t["radius"] + self.TURRET_MARGIN:
                    continue
                fraction, start = offgraph.trace(world, muzzle, eye, (0, 0, 0), (0, 0, 0), 1)
                if not start and fraction >= 1:
                    seen.append(t["num"])
                    break
        return seen

    def cover_spot(self, o, on):
        """The nearest place out of every live turret's sight: a floor a straight walk from o (rings of 32 to 512),
        out of the hurt volumes, (spot, "walk"); else the nearest dry waypoint within 1500 out of sight, (spot,
        "goto"); (None, None) when there is none."""
        world = self.world()
        movers = self.__dict__.get("offgraph_movers", {}).get(self.map, ())
        boxes = [h["box"] for h in self.hurt_info()[0]] if walkmap is not None else []
        if world is not None and offgraph is not None:
            for r in range(32, 513, 32):
                for k in range(16):
                    x = round(o[0] + r * math.cos(2 * math.pi * k / 16))
                    y = round(o[1] + r * math.sin(2 * math.pi * k / 16))
                    z = offgraph.stand(world, x, y, o[2] + offgraph.JUMP_UP + 4, offgraph.JUMP_UP + 4 + 64, movers)
                    if z is None:
                        continue
                    p = (x, y, round(z + 0.5, 1))
                    if (boxes and walkmap.in_hurt(p, boxes)) or self.turret_sight(p, on, wide=True):
                        continue
                    if offgraph.clear_walk(world, tuple(o), p, movers):
                        return list(p), "walk"
        nodes = self.hurt_info()[1]
        near = sorted((math.dist(q, o), q) for q, _, wet in nodes.values() if not wet and math.dist(q[:2], o[:2]) <= 1500)
        for _, q in near:
            if not self.turret_sight(q, on, wide=True):
                return list(q), "goto"
        return None, None

    def turret_cover(self, side, why, goal=None, reached=False):
        """A bot that has stood still TURRET_STALL s (a door wait, the partner's step, the partner's walk) in the
        sight of a live misc_turret walks to the nearest place out of it (cover_spot), logged as TURRET COVER
        (kejim_base run 46049: the guest, waiting by the host at the locked sec2 door, was shot dead six times by
        turret2). Not again for 8 s. goal/reached: the walk it waits in (go), which counts it as there."""
        turrets = self.map_turrets() if walkmap is not None else []
        state = side.state or {}
        o = state.get("origin")
        if not turrets or not o or state.get("health", 1) <= 0 or time.time() < getattr(side, "cover_left", 0):
            return False
        if not any(math.dist(t["origin"], o) <= t["radius"] + self.TURRET_MARGIN + 64 for t in turrets):
            return False
        trail = self.trail.get(side.name) or []
        if not trail or time.time() - trail[0][0] < self.TURRET_STALL:
            return False
        before = self.where_ago(side, self.TURRET_STALL)
        if before and math.dist(before[:3], o[:3]) > 24:
            return False        # walking: not standing in its sight
        on = self.live_turrets()
        if not on:
            return False
        seen = self.turret_sight(o, on)
        if not seen:
            return False
        side.cover_left = time.time() + 8
        spot, how = self.cover_spot(o, on)
        if spot is None:
            self.event(f"{side.name}: in the sight of misc_turret {seen} at {[round(c) for c in o]} ({why}): no "
                       f"cover found near", "warn")
            return False
        if how == "walk" and getattr(side, "straight_ok", None) is not False:
            side.send(f"bot_straight {spot[0]:g} {spot[1]:g} {spot[2]:g} walk 3")
        else:
            side.send(f"bot_goto {spot[0]:g} {spot[1]:g} {spot[2]:g} 24")
        side.in_cover = {"goal": tuple(goal) if goal else None, "reached": reached, "at": time.time()}
        self.event(f"TURRET COVER {side.name}: in the sight of misc_turret {seen} at {[round(c) for c in o]} "
                   f"(health {state.get('health')}, {why}): to {spot} ({how})", "warn")
        return True

    def own_door(self):
        """The door the current step's until waits for (a switch that unlocks it): a walk blocked by that very
        door has nothing to wait for (kejim_base's sec2 switch, behind sec2: 80 s at it in turret2's sight)."""
        steps = (getattr(self, "route", None) or {}).get("steps") or []
        at = getattr(self, "step_index", None)
        if not isinstance(at, int) or at >= len(steps):
            return None
        until = steps[at].get("until") or {}
        if until.get("type") == "door" or (until.get("type") == "ent" and until.get("classname") == "func_door"):
            return until.get("num")
        return None

    def health_before_hurt(self, step):
        """A step whose planned walk crosses a hurt volume ("hurt", taskgen: no dry way): a bot under HEALTH_LOW
        health first takes a medpak within HEALTH_REACH on foot; with none, it waits for the partner and goes anyway.
        Logged either way."""
        low = [s for s in self.who(step) if 0 < (s.state or {}).get("health", 100) < self.HEALTH_LOW]
        done = self.__dict__.setdefault("health_checked", set())
        key = (self.map, step.get("task"), tuple(step["hurt"]))
        if not low or key in done:
            return
        done.add(key)       # once per task: its walk has dozens of legs
        tried = self.__dict__.setdefault("health_tried", set())
        boxes = [h["box"] for h in self.hurt_info()[0]] if walkmap is not None else []
        items = []
        try:
            items = [e for e in self.dump_ents(self.host, "health")
                     if e.get("classname") in self.HEALTH_ITEMS and e.get("origin")
                     and (self.map, tuple(e["origin"])) not in tried
                     and not (boxes and walkmap.in_hurt(e["origin"], boxes))]
        except Exception:
            pass
        for side in low:
            o = side.origin()
            health = (side.state or {}).get("health")
            near = sorted((e for e in items if o and math.dist(e["origin"][:2], o[:2]) <= self.HEALTH_REACH),
                          key=lambda e: math.dist(e["origin"], o))
            got = False
            for e in near[:2]:
                tried.add((self.map, tuple(e["origin"])))
                self.event(f"{side.name}: health {health} before a walk through trigger_hurt {step['hurt']}: takes "
                           f"the {e['classname']} at {[round(c) for c in e['origin']]} first")
                self.go([side], list(e["origin"]), 16, 30, allow_shortcut=False)
                if (side.state or {}).get("health", 0) > health:
                    got = True
                    self.event(f"{side.name}: health {(side.state or {}).get('health')} now")
                    break
            if not got:
                partner = next((p for p in self.sides if p is not side), None)
                self.event(f"{side.name}: health {health} before a walk through trigger_hurt {step['hurt']}: no "
                           f"health item taken on foot; waits for the partner and goes anyway", "warn")
                if partner and partner.origin() and o and math.dist(partner.origin()[:2], o[:2]) > 256:
                    self.go([side], partner.origin(), 96, 30, allow_shortcut=False)

    def walk_map(self, mapname=None):
        """(doc, walkmap.Paths) of bot-state/nav/<map>.walk.json, read once per map; (None, None) when the map has
        none (then nothing here does anything)."""
        mapname = mapname or self.map
        cache = self.__dict__.setdefault("walk_maps", {})
        if mapname not in cache:
            cache[mapname] = (None, None)
            if walkmap is not None and mapname:
                try:
                    doc = walkmap.load(mapname)
                    if doc and doc.get("dump"):
                        ents, nodes = walkmap.read_dump(doc["dump"])     # the waypoints it was built on
                        if nodes:
                            cache[mapname] = (doc, walkmap.Paths(nodes, doc, ents))
                except Exception as error:
                    self.event(f"walk map of {mapname} not read: {error}", "warn")
        return cache[mapname]

    def dead_link_lines(self, mapname, memory):
        """bot_badlink for the walk map's dead links (a waypoint link through a wall of the map: doom_detention's
        sealed door) both ways, count 10, so a bot's own planning goes round them. A count, not a ban."""
        doc, _ = self.walk_map(mapname)
        out = []
        for a, b, _why in (doc or {}).get("dead", []):
            for x, y in ((a, b), (b, a)):
                if memory.get(f"{x}-{y}", 0) < 10:
                    out.append(f"bot_badlink {x} {y} 10")
        return out

    STRAIGHT_TAKEN = 1.5        # seconds for a game to show it took bot_straight (goal.how "straight", its event)
    STRAIGHT_KEEP = ("no nearer", "more than", "out of time")   # failed so (stalled, fell, timed out): kept as refused
    STRAIGHT_SHORT = STRAIGHT_SHORT     # (module) how short of its point bot_straight says reached
    STRAIGHT_BESIDE = 96        # a bot the partner kept off the landing (it stands there) this near it: got there

    def leg(self, sides, step, chain=None, after=None, step_on=False):
        """A route's leg of a walk the game's waypoints do not have (the walk map's links, a way through an opened
        window), with the route's leg steps right after it on from its landing (the same task): the walk map link
        walked one bot after the other, each leg by the game's bot_straight in its mode (walk, crouch, drop, jump,
        gap; a gap with its run-up point, "runup"), which ends "straight reached" or "straight failed (<why>)". One
        after the other because the game has a bot wait while its partner stands in its line: the second bot is
        kept off the last landings by the first one standing there, and near it (STRAIGHT_BESIDE) got there. Only a
        bot whose bot_straight reports failed otherwise is teleported to that leg's landing (a logged planned move,
        counted with the jumps) and goes on from there; a leg that stalled, fell or ran out of time is kept as
        refused for the next walk map build. No answer: the bot stops, the rest of the task's walk is skipped. A
        game without bot_straight (no straight event, goal.how never "straight") gets the old bot_goto legs
        (leg_goto). The legs after this one are marked done (steps_done_early). A bot not at the start walks there
        first, on the waypoints, without a shortcut, then straight onto it. While one bot walks, the other keeps out
        of the game's partner check: a bot that will follow waits about 48 to the side of the start (off_line_spot:
        on floor, in no leg's line), one standing in a leg's line moves off it, and the bot that walked steps 48 on
        from the last landing (along the next step's way, or aside), so the last one is not kept off it. A caller
        with its own legs (the walk-map detour) gives them as `chain`, the point after them as `after`, and
        `step_on` to step off the landing even with no follower. True when every side got to the last landing."""
        def there(side, p, r):
            o = side.origin()
            return bool(o) and math.dist(o[:2], p[:2]) <= r + 8 and abs(o[2] - p[2]) <= 28

        def command(leg):
            p, mode = leg["to"], leg.get("how", "walk")
            line = f"bot_straight {p[0]} {p[1]} {p[2]} {mode}"
            if leg.get("seconds"):
                line += f" {leg['seconds']}"
            if mode == "gap" and leg.get("runup"):
                r = leg["runup"]
                line += f" {r[0]} {r[1]} {r[2]}"     # it goes back there first and runs at the edge
            return line

        broken = self.__dict__.setdefault("legs_broken", set())
        task = (self.map, step.get("task"))
        if step.get("task") and task in broken:
            return False        # an earlier leg of this task was not walked: the rest of its walk goes with it
        # the legs walked together: this one and those right after it on from its landing, of the same task
        if chain is None:
            chain, steps, at = [step], (getattr(self, "route", None) or {}).get("steps") or [], \
                getattr(self, "step_index", None)
            if isinstance(at, int) and at < len(steps) and steps[at] is step:
                for nxt in steps[at + 1:]:
                    if nxt.get("do") != "leg" or nxt.get("task") != step.get("task") or \
                            math.dist(nxt["from"][:2], chain[-1]["to"][:2]) > 32:
                        break
                    chain.append(nxt)
                if len(chain) > 1:
                    self.__dict__.setdefault("steps_done_early", set()).update(range(at + 1, at + len(chain)))
                if at + len(chain) < len(steps):
                    nxt = steps[at + len(chain)]
                    after = nxt.get("to") or nxt.get("at")
        last = list(chain[-1]["to"])
        everyone = list(getattr(self, "sides", None) or sides)
        sides = [s for s in sides if not there(s, last, chain[-1].get("radius", 24))]
        if not sides:
            return True
        if self.left_map():
            return False
        world = self.world()
        movers = self.__dict__.get("offgraph_movers", {}).get(self.map, ())
        way = flat_dir(chain[-1]["from"], last)
        on = [flat_dir(last, after) if after else None, way] + ([(-way[1], way[0]), (way[1], -way[0])] if way else [])

        def move_off(side, center, dirs, why):
            partner = [s.origin() for s in everyone if s is not side]
            spot = None
            live = getattr(self, "turrets_on", None) if hasattr(self, "turret_sight") else None
            if live:
                # out of the sight of every live turret (kb11: the guest waited aside in turret2's line, six deaths)
                spot = off_line_spot(center, chain, dirs, world, movers, start=side.origin(), clear=partner,
                                     keep=lambda q: not self.turret_sight(q, live, wide=True))
                if spot is None:
                    self.event(f"TURRET COVER {side.name}: no aside spot out of the turrets' sight near "
                               f"{[round(c) for c in center]}: the nearest one off the line", "warn")
            if spot is None:
                spot = off_line_spot(center, chain, dirs, world, movers, start=side.origin(), clear=partner)
            if spot is None:
                self.event(f"{side.name}: no floor off the walk's line near {[round(c) for c in center]}", "warn")
                return False
            return self.straight_to(side, spot, why)

        for other in everyone:      # not walking, but in a leg's line (on the last landing): off it first
            o = other not in sides and other.origin()
            if o and any(in_straight_line(o, leg["from"], leg["to"]) for leg in chain):
                move_off(other, o, on if there(other, last, 48) else [], "off the walk's line, to")
        ok = True
        for i, side in enumerate(sides):
            frm = list(step["from"])
            if i == 0 and len(sides) > 1:       # the followers wait to the side of the start, out of every line
                first = flat_dir(frm, chain[0]["to"]) or (1, 0)
                left, right = (-first[1], first[0]), (first[1], -first[0])
                back = [(-first[0] + d[0], -first[1] + d[1]) for d in (left, right)]
                aside = [left, right] + [(x / math.hypot(x, y), y / math.hypot(x, y)) for x, y in back] + \
                    [(-first[0], -first[1])]
                for follower in sides[1:]:      # (one far off walks in on the waypoints on its turn)
                    o = follower.origin()
                    if o and (there(follower, frm, 64) or any(in_straight_line(o, leg["from"], leg["to"])
                                                              for leg in chain)):
                        move_off(follower, frm, aside, "waits off the walk's line, at")
            if not there(side, frm, 48):
                self.go([side], frm, 32, min(step.get("timeout", 20), 20), allow_shortcut=False)
            o = side.origin()
            if o and math.dist(o[:2], frm[:2]) > 16 and there(side, frm, 64):
                self.straight_to(side, frm, "onto the walk's start")
            done = 0
            for leg in chain:
                if self.left_map():
                    return False
                if getattr(side, "straight_ok", None) is False:
                    if not self.leg_goto([side], leg):
                        break
                    done += 1
                    continue
                got = self.straight_leg(side, leg, command(leg), last)
                if got == "old":
                    self.event(f"{side.name} did not take bot_straight: the legs by bot_goto instead", "warn")
                    if not self.leg_goto([side], leg):
                        break
                elif got == "missed":
                    break
                elif got == "beside":
                    done = len(chain)
                    break
                done += 1
            if done < len(chain):
                ok = False
                if step.get("task"):
                    broken.add(task)
                o = side.origin()
                self.event(f"{side.name}: the walk map's legs to {last} were not walked (at "
                           f"{[round(c) for c in o] if o else '?'}, {done} of {len(chain)}): the route goes on", "warn")
            elif len(chain) > 1:
                self.event(f"{side.name}: {len(chain)} walk map legs to {last} done")
            if done == len(chain) and (i < len(sides) - 1 or (step_on and len(everyone) > 1)):
                move_off(side, side.origin() or last, on, "steps off the landing, to")
        return ok

    def straight_to(self, side, p, why):
        """A short walk off a walk's line (no refusal, no teleport, nothing counted): bot_straight walk, bot_goto in a
        game without it. True when the bot got there."""
        text = " ".join(f"{c:g}" for c in p)
        if getattr(side, "straight_ok", None) is False:
            side.send(f"bot_goto {text} 8")
            end = time.time() + 6
            while time.time() < end and not self.left_map() and not self.near(side, p, 8):
                self.wait(0.25)
        else:
            side.straight = None
            side.send(f"bot_straight {text} walk 4")
            began = time.time()
            while time.time() < began + 6 and not self.left_map() and not getattr(side, "straight", None):
                if ((side.state or {}).get("goal") or {}).get("how") == "straight":
                    side.straight_ok = True
                if not getattr(side, "straight_ok", None) and time.time() - began > self.STRAIGHT_TAKEN:
                    side.straight_ok = False        # an older game: no bot_straight
                    return self.straight_to(side, p, why)
                self.wait(0.25)
            if not getattr(side, "straight", None):
                side.send("bot_stop")
        o = side.origin()
        got = str(getattr(side, "straight", None) or "").startswith("straight reached") or \
            (bool(o) and math.dist(o[:2], p[:2]) <= self.STRAIGHT_SHORT and abs(o[2] - p[2]) <= 28)
        self.event(f"{side.name}: {why} {list(p)}" + ("" if got else
                   f" (not there: at {[round(c) for c in o] if o else '?'})"))
        return got

    def straight_leg(self, side, leg, line, last):
        """One leg by bot_straight for one bot: "reached", "beside" (the partner kept it off the landing, near it or
        near the last landing of the walk), "teleported" (it failed: a planned move to the landing), "missed" (no
        answer: stopped) or "old" (the game has no bot_straight)."""
        frm, to, how = list(leg["from"]), list(leg["to"]), leg.get("how", "walk")
        timeout = leg.get("timeout", 20)
        side.straight = None
        side.send(line)
        began = time.time()
        while time.time() < began + timeout and not self.left_map():
            if getattr(side, "straight", None):
                break
            if ((side.state or {}).get("goal") or {}).get("how") == "straight":
                side.straight_ok = True
            if not getattr(side, "straight_ok", None) and time.time() - began > self.STRAIGHT_TAKEN:
                side.straight_ok = False        # an older game: no bot_straight
                return "old"
            self.wait(0.25)
        verdict = getattr(side, "straight", None) or ""
        if verdict.startswith("straight reached"):
            return "reached"
        if not verdict.startswith("straight failed"):
            side.send("bot_stop")
            self.event(f"{side.name}: no answer from bot_straight to {to} in {timeout} s", "warn")
            return "missed"
        why = verdict[len("straight failed ("):].split(",")[0].split(")")[0].strip()
        o = side.origin()
        if why.startswith("the partner") and o:
            for p in (last, to):
                if math.dist(o[:2], p[:2]) <= self.STRAIGHT_BESIDE and abs(o[2] - p[2]) <= 28:
                    self.event(f"{side.name}: at {[round(c) for c in o]}, beside the partner on the landing {p}")
                    return "beside" if p is last else "reached"
        if why.startswith(self.STRAIGHT_KEEP):
            self.refuse_leg(frm, to, how)       # the next walk map build goes round it
        side.jumps = getattr(side, "jumps", 0) + 1
        self.trail.setdefault(side.name, collections.deque()).clear()
        self.event(f"PLANNED JUMP {side.name}: to {to} (bot_straight failed: {why}, on the walk map's {how} leg "
                   f"from {frm})", "jump")
        self.teleport(side, to)
        return "teleported"

    def leg_goto(self, sides, step):
        """leg() for a game without bot_straight: from `from` to `to`, straight. walk: bot_goto (the leg is clear by the bot's own walk check, so the
        game walks it direct); jump: the goal raised (offgraph.jump_walk) and jump tapped where the bot stalls; drop:
        bot_goto off the edge, and when the game will not walk off it, a logged planned drop (counted with the
        jumps); gap: a logged planned jump (no run-and-jump move in the game yet); crouch: bot_goto with crouch held
        (bot_tap crouch, sent again while it goes), and when the game plans it on its waypoints (its walk check is
        the standing box) or stalls, a logged planned move; never kept as refused. A bot not at the start walks
        there first, on the waypoints, without a shortcut. True when every side got to `to`."""
        frm, to, how = list(step["from"]), list(step["to"]), step.get("how", "walk")
        # (a jump step may carry "raise", worked out by the walk map with the moved movers in place (a claw to
        # climb), and a gap step "runup", where its run starts: for the game's straight move, not used yet)
        radius, timeout = step.get("radius", 24), step.get("timeout", 20)

        def there(side, p, r):
            o = side.origin()
            return bool(o) and math.dist(o[:2], p[:2]) <= r + 8 and abs(o[2] - p[2]) <= 28

        def planned(side, what):
            side.jumps = getattr(side, "jumps", 0) + 1
            self.trail.setdefault(side.name, collections.deque()).clear()
            self.event(f"PLANNED JUMP {side.name}: to {to} ({what} on the walk map's leg from {frm})", "jump")
            side.send("bot_stop")
            self.teleport(side, to)

        broken = self.__dict__.setdefault("legs_broken", set())
        task = (self.map, step.get("task"))
        if step.get("task") and task in broken:
            return False        # an earlier leg of this task was not walked: the rest of its walk goes with it
        sides = [s for s in sides if not there(s, to, radius)]
        for side in sides:
            if not there(side, frm, 48):
                self.go([side], frm, 32, min(timeout, 20), allow_shortcut=False)
        if self.left_map():
            return False
        if how == "gap":
            for side in sides:
                planned(side, "a gap to run and jump")
            self.wait(1.0)
            return True
        world = self.world() if how == "jump" and offgraph is not None else None
        sent, taps = {}, {}
        for side in sides:
            goal = list(to)
            if how == "jump":
                o = side.origin() or frm
                try:
                    lift = step.get("raise") or (
                        offgraph.jump_walk(world, tuple(o), tuple(to)) if world is not None else None)
                except Exception:
                    lift = None
                goal[2] += lift if lift else 24       # raised so that the game's walk check passes; jump tapped below
                side.send(f"bot_look {to[0]} {to[1]} {to[2] + 40}")
            if how == "crouch":
                side.send("bot_tap crouch 1000")
            side.send(f"bot_goto {goal[0]} {goal[1]} {goal[2]} {radius}")
            sent[side.name], taps[side.name] = time.time(), 0
        end = time.time() + timeout
        self.wait(0.5)
        while time.time() < end and not self.left_map():
            left = [s for s in sides if not there(s, to, radius)]
            if not left:
                break
            if how in ("walk", "jump") and time.time() - sent[min(sent, key=sent.get)] > 1.5 and all(
                    ((s.state or {}).get("goal") or {}).get("how") == "nav" for s in left):
                # the game plans it on its waypoints, not straight: something the walk map does not see (a curved
                # patch) is in the way. Given up now, not after the timeout
                self.event(f"the game does not walk the walk map's {how} leg to {to} straight (goal.how nav)", "warn")
                break
            for side in left:
                status = ((side.state or {}).get("goal") or {}).get("status")
                stalled = status in ("stuck", "unreachable", "arrived") or time.time() - sent[side.name] > 3
                if how == "jump" and stalled and taps[side.name] < 3:
                    side.send("bot_tap jump 250")
                    taps[side.name] += 1
                    sent[side.name] = time.time()
                elif how == "crouch":
                    side.send("bot_tap crouch 1000")        # held: crouch is a deadline in the game, not a toggle
                    goal_how = ((side.state or {}).get("goal") or {}).get("how")
                    if stalled and time.time() - sent[side.name] > 4 and goal_how != "direct":
                        planned(side, "a crouch leg the game does not walk straight (its walk check stands up)")
                        sent[side.name] = time.time()
                elif how == "drop" and stalled and time.time() - sent[side.name] > 4:
                    o = side.origin() or frm
                    if o[2] > to[2] + 48:       # still up there: the game does not walk off a ledge it plans no drop on
                        planned(side, "a drop the game would not walk off")
                    sent[side.name] = time.time()
            self.wait(0.3)
        if how == "jump":
            for side in sides:
                side.send("bot_look off")
        missed = [s for s in sides if not there(s, to, radius)]
        if missed and step.get("task"):
            broken.add(task)
        if missed and how in ("walk", "jump") and any(there(s, frm, 48) or
                                                     ((s.state or {}).get("goal") or {}).get("how") == "nav"
                                                     for s in missed):
            self.refuse_leg(frm, to, how)       # the next walk map build goes round it
        for side in missed:
            o = side.origin()
            self.event(f"{side.name}: the walk map's {how} leg to {to} was not walked (at "
                       f"{[round(c) for c in o] if o else '?'}): the route goes on", "warn")
        return not missed

    def refuse_leg(self, frm, to, how):
        """A leg the game would not walk, kept in bot-state/nav/<map>.walk-refused.json for the next walk map build
        (walkmap.py makes its cells dearer)."""
        if walkmap is None or not self.map:
            return
        path = walkmap.refused_path(self.map)
        try:
            with locked(path):
                refused = walkmap.read_refused(self.map)
                if not any(r.get("from") == list(frm) and r.get("to") == list(to) for r in refused):
                    refused.append({"from": list(frm), "to": list(to), "how": how,
                                    "run": os.path.basename(getattr(self, "run_dir", "") or ""),
                                    "at": time.strftime("%Y-%m-%d %H:%M:%S")})
                    write_json(path, refused)
        except Exception as error:
            self.event(f"refused leg not kept: {error}", "warn")

    def walk_map_detour(self, side, point, radius, door=None):
        """Before a shortcut: a way to `point` over the walk map's links (bot-state/nav/<map>.walk.json), with the
        door the bot is blocked by shut, that the waypoints alone do not have. Walked link by link (the waypoints
        between them, the links' legs); once per side and point. True when the side got near the point. Nothing
        happens on a map with no walk map."""
        doc, paths = self.walk_map()
        if paths is None:
            return False
        tried = self.__dict__.setdefault("walk_map_tried", set())
        key = (self.map, side.name, tuple(round(c) for c in point))
        if key in tried:
            return False
        tried.add(key)
        origin = side.origin()
        if not origin:
            return False
        closed = {door["num"]} if door and door.get("num") is not None else set()
        try:
            # every gate shut now: a locked door, a solid field, glass not yet broken (a walk-up door opens itself)
            for e in self.dump_ents(self.host, "walkmap-gates"):
                if e.get("num") not in paths.boxes:
                    continue
                cls = e.get("classname")
                if (cls == "func_door" and int(e.get("spawnflags") or 0) & 16) or \
                        (cls != "func_door" and int(e.get("contents") or 0) & 1):
                    closed.add(e["num"])
        except Exception:
            pass
        route = paths.route(origin, point, closed)
        hops = list(zip(route, route[1:])) if route else []
        links = [(a, b) for a, b in hops if (a, b) in paths.walk]
        if not links:
            return False        # no way, or the waypoints' own (the game has tried those)
        self.event(f"{side.name}: the walk map has a way to {list(point)} over {len(links)} of its links"
                   + (f" with door {door['num']} shut" if door and door.get("num") is not None else
                      f" with {len(closed)} gates shut" if closed else "") + ": walked, not a shortcut", "info")
        for a, b in links:
            legs = paths.walk[(a, b)].get("legs") or []
            if not legs:
                continue
            if not self.go([side], legs[0][:3], 48, 60, allow_shortcut=False):
                self.event(f"{side.name}: did not get to the walk map link's start {legs[0][:3]}", "warn")
                return False
            chain = []
            for prev, leg in zip(legs, legs[1:]):
                how = leg[3] if len(leg) > 3 else "walk"
                chain.append({"from": prev[:3], "to": leg[:3], "how": how})
                if how == "gap" and len(leg) > 4 and isinstance(leg[4], list):
                    chain[-1]["runup"] = leg[4]         # where the run starts, behind the takeoff
            k = links.index((a, b))
            later = [paths.walk[x].get("legs") for x in links[k + 1:] if paths.walk[x].get("legs")]
            if chain:
                self.leg([side], chain[0], chain=chain, after=later[0][0][:3] if later else list(point), step_on=True)
            if self.left_map():
                return False
        self.go([side], point, radius, 60, allow_shortcut=False)
        return self.near(side, point, radius)

    def go(self, sides, point, radius, timeout, allow_shortcut=True):
        """Walks the given bots to a point. Stuck or late bots try again, then take a logged shortcut."""
        tries = {s.name: 0 for s in sides}
        pushed = {s.name: 0 for s in sides}     # "arrived" but not near: pushed off the spot, walked again
        cases = {s.name: 0 for s in sides}      # stuck cases (unstick) of this walk: at most 2 per side
        self.walk_sides = list(sides)
        if self.left_map():
            return False        # this map's goal is never sent on another level
        # off the waypoint graph (artus_mine's spawn): legs over the brushes first, once per side and walk
        off_graph = offgraph is not None and hasattr(self, "walk_off_graph")     # (not on the tests' stand-ins)
        off = {s.name: why for s in sides for why in [off_graph and self.off_graph_why(s, point)] if why}
        tried_off = set(off)
        if off:
            self.walk_off_graph([s for s in sides if s.name in off], point, radius, off)
            if self.left_map():
                return False
        for side in sides:
            if side.name not in off or not self.near(side, point, radius):
                side.send(f"bot_goto {point[0]} {point[1]} {point[2]} {radius}")
        end = time.time() + timeout
        self.wait(0.6)

        def near(side):
            cover = getattr(side, "in_cover", None)
            if cover and cover.get("reached") and cover.get("goal") == tuple(point):
                return True     # it got there and stepped into cover from a turret: there for this walk
            return self.near(side, point, radius)

        def try_unstick(side, status):
            """The local moves before a shortcut or a give-up (a roam). True: the bot got moving (the walk goes on);
            False: still stuck; None: not tried here (no case, or 2 cases this walk already)."""
            if cases[side.name] >= 2:
                return None
            door = (side.state or {}).get("blockDoor")
            if unstick.door_reason(door):
                # no local move opens it (a key, a switch elsewhere, a script): the case ends at once, as for Opus
                told = self.__dict__.setdefault("told_doors", set())
                if (side.name, door["num"], "moves") not in told:
                    told.add((side.name, door["num"], "moves"))
                    self.event(f"{side.name}: no local moves at door {door['num']} {door.get('targetname') or ''} "
                               f"({door.get('words')}): none of them opens it", "info")
                return False
            if not unstick.opens_case(status, door):
                return None
            cases[side.name] += 1
            try:
                return self.unstick(side, point, radius, status)
            except Abort:
                raise
            except Exception as error:      # the local step must never break a run: today's behaviour goes on
                self.event(f"unstick failed for {side.name}: {type(error).__name__}: {error}", "warn")
                return None

        while True:
            self.tick()
            if self.left_map():
                if getattr(self, "game_end_line", None):
                    return False        # the game is over: the walk ends with it (play_map leaves the later steps)
                # a cutscene or a trigger changed the level: this map's goal means nothing there (play_map moves on)
                self.event(f"the level changed to {self.host.state.get('map')} during the walk to {point} in "
                           f"{self.map}: the walk ends", "info")
                return False
            waiting = [s for s in sides if not near(s)]
            # the bots that stand while this walk goes on (the partner of a one-bot step, one already there for the
            # other, one at a locked door): out of a live turret's sight
            cover = getattr(self, "turret_cover", None)
            for s in (getattr(self, "sides", None) or []) if cover else []:
                if s not in sides:
                    cover(s, "waits through the partner's step")
                elif s not in waiting and len(waiting):
                    cover(s, "waits for the partner at the walk's goal", point, True)
                elif (s.state or {}).get("blockDoor"):
                    cover(s, f"waits at door {(s.state or {})['blockDoor'].get('num')}", point)
            if not waiting:
                # walked on this level: its later walks start where the graph took it (off_graph_why's start rule)
                self.__dict__.setdefault("offgraph_walked", {}).setdefault(self.map, set()).update(s.name for s in sides)
                return True
            late = time.time() > end
            for side in waiting:
                state = side.state or {}
                cover = getattr(side, "in_cover", None)
                if cover and cover.get("goal") == tuple(point) and not cover.get("reached"):
                    if not late:
                        continue        # in cover from a turret: the walk goes on when the wait is over
                    side.in_cover = None
                    side.send(f"bot_goto {point[0]} {point[1]} {point[2]} {radius}")
                    end = time.time() + 5
                    continue
                if state.get("health", 1) <= 0 and time.time() - side.dead_since > 60:
                    self.bug("respawn", side.name, f"the {side.name} player stayed dead for over 60 s",
                             f"dead since {int(time.time() - side.dead_since)} s at {state.get('origin')}; "
                             f"partner health {(self.guest if side is self.host else self.host).state.get('health')}")
                    return False
                if state.get("inCamera") or state.get("health", 1) <= 0:
                    end = max(end, time.time() + 5)     # cutscenes and deaths do not count against the walk
                    continue
                status = state.get("goal", {}).get("status")
                door = state.get("blockDoor")
                if door:
                    told = self.__dict__.setdefault("told_doors", set())
                    if (side.name, door["num"]) not in told:
                        told.add((side.name, door["num"]))
                        self.event(f"{side.name} is blocked by door {door['num']} {door['targetname'] or ''} "
                                   f"({door['words']})", "warn")
                    if unstick.door_reason(door) and self.route and self.route.get("kind") == "roam":
                        if tuple(point) in self.close_door(side, door):
                            return False    # this goal is behind it: on to the next one that is not
                if (side.name not in tried_off and not door and off_graph
                        and (status == "unreachable" or (status == "stuck" and self.stuck_off_graph(side)))):
                    # the graph does not get it there: legs over the brushes, then (if they fail) as before
                    tried_off.add(side.name)
                    along = [o for o in waiting if o is not side and o.name not in tried_off and o.origin()
                             and (o.state or {}).get("health", 1) > 0 and offgraph.far_from_floor(
                                 *self.off_graph_nodes(), o.origin())]
                    tried_off.update(o.name for o in along)
                    if self.walk_off_graph([side] + along, point, radius, f"{side.name} is {status} on the waypoints"):
                        end = time.time() + timeout
                        continue
                    if not self.left_map():
                        side.send(f"bot_goto {point[0]} {point[1]} {point[2]} {radius}")
                        self.wait(0.8)
                    end = time.time() + timeout
                    continue
                if status == "blocked":
                    if not allow_shortcut:
                        moved = try_unstick(side, status)
                        if moved:
                            end = time.time() + timeout
                            continue
                        return False    # roaming: a door we cannot open closes the way, try the next spot
                    own = door and hasattr(self, "own_door") and door.get("num") == self.own_door()
                    if own:
                        told = self.__dict__.setdefault("told_doors", set())
                        if (side.name, door["num"], "own") not in told:
                            told.add((side.name, door["num"], "own"))
                            self.event(f"{side.name}: door {door['num']} {door.get('targetname') or ''} is what this "
                                       f"step opens: no wait at it", "info")
                    if not late and not own:
                        continue        # waiting at the door: a script, a panel or the partner may open it
                if status in ("stuck", "unreachable") and not allow_shortcut:
                    moved = try_unstick(side, status)
                    if moved:
                        end = time.time() + timeout
                        continue
                    return False        # roaming: this spot cannot be walked to, try the next one
                if status == "arrived" and not late and pushed[side.name] < 3:
                    # the bot stopped where it was asked and was pushed off since (the partner, a door, a mover):
                    # walk it back; not a failed try
                    pushed[side.name] += 1
                    self.event(f"{side.name} was pushed off {point} (at {side.origin()}): walking back "
                               f"({pushed[side.name]} of 3)", "info")
                    side.send(f"bot_goto {point[0]} {point[1]} {point[2]} {radius}")
                    self.wait(0.8)
                    continue
                if status in ("stuck", "unreachable", "blocked") or late or status in ("none", "arrived"):
                    tries[side.name] += 1
                    # goal.falls: the bot fell into a pit on the way (kept until the goal changes). Unreachable after
                    # two falls: those were the tries (the bot walked it again after the first), the shortcut says why
                    falls = state.get("goal", {}).get("falls", 0)
                    if status == "unreachable" and falls:
                        self.event(f"{side.name} fell into a pit {falls} times on the way to {point}: a failed walk", "warn")
                    choice = "retry" if tries[side.name] <= 1 and status != "unreachable" else "shortcut"
                    if tries[side.name] > 3:
                        choice = "shortcut"
                    if choice == "shortcut":
                        # the local moves first (remembered, the model's, or the control order); a move that got
                        # the bot moving lets the walk go on, not counted as a try
                        moved = try_unstick(side, status if status in ("stuck", "unreachable", "blocked") else "late")
                        if moved:
                            tries[side.name] -= 1
                            end = time.time() + timeout
                            continue
                        if moved is False and (side.state or {}).get("health", 1) <= 0:
                            end = max(end, time.time() + 5)     # died during a move: the death handling above
                            continue
                        if not allow_shortcut or getattr(self, "no_shortcuts", False):    # a planner detour: on foot
                            return False
                        if getattr(self, "planner", None) and self.planner.before_shortcut(side, point, radius, status):
                            tries[side.name] -= 1       # the planner's action got it there: no shortcut
                            end = time.time() + timeout
                            continue
                        if hasattr(self, "walk_map_detour") and \
                                self.walk_map_detour(side, point, radius, door if status == "blocked" else None):
                            tries[side.name] -= 1       # the walk map's way got it there: no shortcut
                            end = time.time() + timeout
                            continue
                        wet = []
                        try:
                            if walkmap is not None:
                                wet = [h["num"] for h in self.hurt_info()[0]
                                       if h.get("bad", True) and walkmap.in_hurt(point, [h["box"]])]
                        except Exception:
                            wet = []
                        key = (self.map, tuple(round(c) for c in point[:3]))
                        jumped = self.__dict__.setdefault("hurt_jumps", {})
                        if wet and jumped.get(key, 0) >= 1:
                            # kb13: after a reload the key4 step's goal, a body in the toxic room's gas (trigger_hurt
                            # 225), was jumped into, left (LEAVE HURT), jumped into again: 40 shortcuts, 10 deaths
                            self.event(f"{side.name}: no second shortcut into trigger_hurt {wet} at {point}: the step "
                                       f"gives up", "warn")
                            return False
                        if wet:
                            jumped[key] = jumped.get(key, 0) + 1
                        self.shortcut(side, point, f"walk blocked by door {door['num']}" if status == "blocked" and door
                                      else f"walk {status or 'late'}" + (f" (fell into a pit {falls} times)" if falls else ""))
                        self.wait(1.0)
                        if not near(side):
                            self.event(f"{side.name} is not at {point} even after the shortcut", "warn")
                            return False
                    else:
                        side.send("bot_tap jump 250")
                        side.send(f"bot_goto {point[0]} {point[1]} {point[2]} {radius}")
                        self.wait(0.8)
                    end = time.time() + timeout

    def condition(self, until):
        h, g = self.host.state or {}, self.guest.state or {}
        kind = until.get("type")
        if kind in ("game_ended", "game_end"):
            return bool(getattr(self, "game_end_line", None))
        if kind == "camera_off":
            return not h.get("inCamera") and not g.get("inCamera")
        if kind == "camera_on":
            return bool(h.get("inCamera"))
        if kind == "objective":
            return any(o["id"] == until["id"] and o["status"] == until.get("status", 1) for o in h.get("objectives", []))
        if kind == "enemies_dead":
            limit = until.get("within", 900)
            return not any(e["dist"] < limit for s in (h, g) for e in s.get("enemies", []))
        if kind == "map":
            return h.get("map") == until["map"]
        if kind == "ent":
            return self.ent_check(until)
        if kind == "door":
            # a door by number as both bots see it (their state files' "doors"): passable or not, on both sides
            want = until.get("passable", True)

            def seen(state):
                for door in state.get("doors", []):
                    if door[0] == until["num"]:
                        return (door[1] <= 5 or door[1] == 10) == want   # 0-5 (open .. Force) and 10 (the bot presses its switch) let a player through
                return False
            return seen(h) and seen(g)
        return True

    def kill_targets(self, step):
        """[(num, npcType, health)] of the live NPCs a kill_npc step means, from a fresh host dump: those whose
        targetname (the spawner's NPC_targetname) is step["name"], or without a name the live enemies (team 2,
        TEAM_ENEMY) within the step's `unless` range of a bot. None when the dump did not come."""
        probe = f"{self.run_dir}/kill-probe.jsonl"
        if tasklist is None:
            return None
        try:
            os.remove(probe)
        except OSError:
            pass
        self.host.send(f"bot_dump {probe}")
        got = {}

        def dumped():
            got["ents"] = tasklist.read_dump(probe)
            return got["ents"] is not None
        if not self.wait_for(dumped, 10):
            return None
        name = step.get("name")
        within = (step.get("unless") or {}).get("within", 900)
        bots = [s.origin() for s in self.sides if s.origin()]
        out = []
        for num, e in sorted(got["ents"].items()):
            if not e.get("isClient") or e.get("classname") != "NPC" or e.get("health", 0) <= 0:
                continue
            if name:
                if str(e.get("targetname", "")).lower() != name.lower():
                    continue
            elif e.get("team") != 2 or not any(dist(e.get("origin"), b) < within for b in bots):
                continue
            out.append((num, e.get("npcType", ""), e["health"]))
        return out

    def ent_check(self, until):
        """A host entity by number, from a fresh `bot_dump`: "gone" (freed, or the number now holds another
        classname), "from"+"by" (its centre moved at least `by` away from `from`), "at"+"within" (its centre is
        that close to `at`), "flag_clear" (those spawnflag bits are off, e.g. 16 for a locked door)."""
        probe = f"{self.run_dir}/probe.jsonl"
        if time.time() - getattr(self, "probe_used", 0) > 1.5 and os.path.exists(probe):
            os.remove(probe)        # left from an earlier step: never judge by an old dump
        self.probe_used = time.time()
        if time.time() - getattr(self, "probe_asked", 0) > 0.7:
            self.probe_asked = time.time()
            self.host.send(f"bot_dump {probe}")
        try:
            lines = open(probe).read().split("\n")
        except OSError:
            return False
        if not any('"node"' in line for line in lines[-3:]):
            return False            # the dump is still being written
        ent = None
        for line in lines:
            if line.startswith(f'{{"num":{until["num"]},'):
                ent = json.loads(line)
                break
        if ent and until.get("classname") and ent["classname"] != until["classname"]:
            ent = None
        if "gone" in until:
            # a broken crate or breakable the game keeps (health 0, no contents) is gone too (tasklist.ent_gone)
            gone = tasklist.ent_gone(ent) if tasklist is not None else ent is None
            return gone == bool(until["gone"])
        if ent is None:
            return False
        if "flag_clear" in until:
            return not ent["spawnflags"] & until["flag_clear"]
        if "svflag_clear" in until:     # 2: SVF_INACTIVE off (a trigger a target_activate has turned on)
            return not (ent.get("svFlags") or 0) & until["svflag_clear"]
        if "contents" in until:     # 0: a trigger_once that has fired (it stays in the game without contents)
            return ent["contents"] == until["contents"]
        if "from" in until:
            return dist(ent["center"], until["from"]) >= until.get("by", 16)
        if "at" in until:
            return dist(ent["center"], until["at"]) <= until.get("within", 16)
        return True

    def run_step(self, step):
        do = step["do"]
        timeout = step.get("timeout", 60)
        if do == "goto":
            return self.go(self.who(step), step["at"], step.get("radius", 64), timeout,
                           allow_shortcut=not step.get("noshortcut"))
        if do == "use":
            sides = self.who(step)
            ok = self.go(sides, step["at"], step.get("radius", 40), timeout)
            for side in sides:
                look = step.get("look", step["at"])
                side.send(f"bot_look {look[0]} {look[1]} {look[2]}")
            self.wait(0.7)
            for side in sides:
                side.send("bot_tap use 200")
            self.wait(step.get("after", 1.0))
            for side in sides:
                side.send("bot_look off")
            until = step.get("until")
            if until and not self.wait_for(lambda: self.condition(until), step.get("until_timeout", 10)):
                if step.get("fallback"):
                    self.host.shortcuts += 1
                    self.event(f"SHORTCUT: pressing did nothing, firing '{step['fallback']}' directly", "shortcut")
                    self.host.send(f"use {step['fallback']}")
                    return self.wait_for(lambda: self.condition(until), 10)
                return False
            return ok
        if do == "wait":
            if "seconds" in step:
                self.wait(step["seconds"])
                return True
            return self.wait_for(lambda: self.condition(step["until"]), timeout)
        if do == "console":
            for side in self.who(step):
                side.send(step["cmd"])
            self.wait(step.get("after", 0.5))
            return True
        if do == "exit":
            current = self.map
            self.go(self.who(step), step["at"], step.get("radius", 64), timeout)
            return self.wait_for(lambda: self.host.state and self.host.state.get("map") != current, step.get("load", 60))
        if do == "checkpoint":
            return True         # a place to come back to: play_map remembers it
        if do == "ride":
            # bot_ride: wait by the lift, ride it, and once it has moved and stopped walk off to `off`; no shortcut
            sides, off = self.who(step), step["off"]
            for side in sides:
                side.send(f"bot_ride {step['mover']} {off[0]} {off[1]} {off[2]}")

            def riding(side):
                state = side.state or {}
                return "ride" in state or state.get("goal", {}).get("how") == "ride"

            self.wait_for(lambda: all(riding(s) for s in sides), 2.0)
            old = [s for s in sides if not riding(s)]
            if old:
                # a game without bot_ride (an older build): the old way, a walk to `off` (its own fallback applies)
                self.event(f"{', '.join(s.name for s in old)} did not take bot_ride: walking to {off} instead", "warn")
                if len(old) == len(sides):
                    return self.go(old, off, step.get("radius", 24), timeout)
                self.go(old, off, step.get("radius", 24), timeout)
                sides = [s for s in sides if s not in old]

            def off_at(side):
                # at `off`, or (the game's "arrived": beside the partner who stands on it) close by
                o, st = side.origin(), (side.state or {}).get("goal", {}).get("status")
                return bool(o) and abs(o[2] - off[2]) < 64 and (
                    math.dist(o[:2], off[:2]) <= 48 or (st == "arrived" and math.dist(o[:2], off[:2]) <= 80))

            def done(side):
                return off_at(side) or (side.state or {}).get("goal", {}).get("status") == "stuck"

            self.wait_for(lambda: all(done(s) for s in sides), timeout)
            ok = True
            for side in sides:
                o = side.origin()
                if not off_at(side):
                    ok = False
                    self.event(f"{side.name} did not ride {step['mover']} to {off} (at {o}, "
                               f"{(side.state or {}).get('lastEvent')})", "warn")
            return ok
        if do == "leg":
            return self.leg(self.who(step), step)
        if do == "jump":
            # a planned teleport over a stretch the route does not test on foot: logged and counted apart from shortcuts
            at = step["at"]
            for side in self.who(step):
                side.jumps = getattr(side, "jumps", 0) + 1
                self.trail.setdefault(side.name, collections.deque()).clear()
                self.event(f"PLANNED JUMP {side.name}: to {at}", "jump")
                side.send("bot_stop")
                self.teleport(side, at, step.get("yaw", 0))
            self.wait(step.get("after", 1.2))
            return True
        if do == "fire":
            # fires a targetname directly on the host (a logged shortcut), unless the `unless` condition already holds
            if step.get("unless") and self.wait_for(lambda: self.condition(step["unless"]), step.get("timeout", 3)):
                return True
            self.host.shortcuts += 1
            self.event(f"SHORTCUT: firing '{step['target']}' directly", "shortcut")
            self.host.send(f"use {step['target']}")
            self.wait(step.get("after", 1.0))
            return True
        if do == "kill_npc":
            # an NPC the bots could not kill (an AT-ST the single-player game kills with the laser cannons): a logged
            # shortcut, unless the `unless` condition already holds. Never the game's cheat `npc kill`: JK2's
            # NPC_Kill_f (codeJK2/game/NPC_spawn.cpp, stock) frees EVERY NPC spawner of the level whatever name or
            # team it is given. On artus_topside that took the end cutscene's cinematic9_kyle spawner, so the
            # switched-on exit trigger ran end_cinematic for nothing and the level never ended (runs
            # 20261209-015512-17830, -024138-53690, -041757-25149). Instead each live NPC it means is found by number
            # in a fresh dump and hurt past its health (coop_hurt: our player's hit, so its death targets still fire).
            if step.get("unless") and self.wait_for(lambda: self.condition(step["unless"]), step.get("timeout", 3)):
                return True
            what = step.get("name") or "the live enemies near the bots"
            self.host.shortcuts += 1
            self.event(f"SHORTCUT host: kill {what} ({step.get('text', 'an NPC the bots could not kill')})", "shortcut")
            for _ in range(3):
                targets = self.kill_targets(step)
                if not targets:
                    if targets is None:
                        self.event(f"kill_npc: no entity dump from the host, {what} not killed", "warn")
                    elif _ == 0:
                        self.event(f"kill_npc: no live NPC is {what}", "warn")
                    break
                for num, kind, health in targets:
                    self.event(f"SHORTCUT host: coop_hurt {num} ({kind}, health {health})", "shortcut")
                    self.host.send(f"coop_hurt {num} {health + 100}")
                self.wait(1.0)
            self.wait(step.get("after", 2.0))
            return True
        if do == "skip":
            current = self.map
            self.host.shortcuts += 1
            self.event("SHORTCUT host: coop_skiplevel", "shortcut")
            self.host.send("coop_skiplevel")
            return self.wait_for(lambda: self.host.state and self.host.state.get("map") != current, step.get("load", 90))
        self.event(f"unknown step '{do}'", "warn")
        return False

    # ------------------------------------------------------------ maps

    def load_route(self):
        route = None if self.args.roam and not self.args.task_routes else read_json(
            self.args.route if self.args.route and self.map == self.args.map else f"{ROUTES_DIR}/{self.map}.json")
        if not route and self.args.task_routes:
            # no hand-checked route: the generated draft from the level's task list (taskgen.py), shortcuts allowed
            route = read_json(f"{os.path.dirname(ROUTES_DIR)}/tasks/{self.map}.route.json")
            if route:
                self.event(f"{self.map}: no hand-checked route, playing the generated task route", "info")
        if route:
            route.setdefault("kind", "route")
            return route
        # no hand-checked route yet: go straight for the level's exit (tests loading, joining and the transition only)
        dump = f"{self.run_dir}/{self.map}-host-ents.jsonl"
        self.host.send(f"bot_dump {dump}")
        self.guest.send(f"bot_dump {self.run_dir}/{self.map}-guest-ents.jsonl")
        self.wait_for(lambda: os.path.exists(dump), 10)
        ents = [json.loads(line) for line in open(dump) if '"num"' in line] if os.path.exists(dump) else []
        if self.args.roam:
            return self.roam_route(dump)
        changes = [e for e in ents if e["classname"] == "target_level_change"]
        steps = []
        for change in changes:
            names = {change["targetname"]}
            triggers = [e for e in ents if e["target"] in names and e["classname"].startswith("trigger")]
            if triggers:
                steps.append({"do": "exit", "at": triggers[0]["center"], "radius": 48, "timeout": 20,
                              "text": f"exit trigger to {change['message']}"})
                break
        if not steps and changes:
            # the level ends from a script, not a trigger a player walks into: ask the game to take its own exit
            steps.append({"do": "skip", "text": f"no exit trigger, the host asks for the level's own exit to {changes[0]['message']}"})
        return {"map": self.map, "kind": "exit only", "steps": steps}

    def roam_route(self, dump):
        """No route: the bots walk the map's waypoints one after another, on foot only, fighting what they meet."""
        graph = [json.loads(line) for line in open(dump) if line.startswith('{"node"')]
        here = self.host.state["origin"]
        # only waypoints the graph connects to where we stand: no targets on floors we cannot walk to
        if not graph:
            self.event(f"{self.map} has no waypoints to roam", "warn")
            return {"map": self.map, "kind": "roam", "steps": [
                {"do": "skip", "text": "no waypoints here, on to the next level", "optional": True}]}
        # the search starts from the nearest waypoint with floor under it (a mid-air island of flying NPCs' waypoints
        # can be the nearest one, and would leave only itself to roam)
        standing = {tuple(p) for p in self.grounded([n["origin"] for n in graph], dump)}
        start = min([n for n in graph if tuple(n["origin"]) in standing] or graph,
                    key=lambda n: math.dist(n["origin"], here))["node"]
        seen, queue = {start}, [start]
        while queue:
            for other in graph[queue.pop()].get("edges", []):
                if 0 <= other < len(graph) and other not in seen:
                    seen.add(other)
                    queue.append(other)
        # kept for the doors that stay closed (close_door): the links through one are cut, the goals behind dropped
        self.roam_graph, self.roam_standing = graph, standing
        ids = {tuple(n["origin"]): n["node"] for n in graph if n["node"] in seen}
        nodes = [n["origin"] for n in graph if n["node"] in seen and tuple(n["origin"]) in standing]
        steps, left = [], nodes[:]
        while left and len(steps) < 400:
            # the nearest waypoint at least a room away, so the walk keeps moving outwards
            far = [n for n in left if math.dist(n, here) > 350] or left
            here = min(far, key=lambda n: math.dist(n, here))
            left = [n for n in left if math.dist(n, here) > 250]
            steps.append({"do": "goto", "at": here, "radius": 72, "timeout": 25, "noshortcut": True, "optional": True,
                          "node": ids.get(tuple(here)), "text": f"roaming to waypoint {here}"})
        # everything walkable seen: on to the next level by the game's own exit
        steps.append({"do": "skip", "text": "nothing left to walk to here, on to the next level", "optional": True})
        return {"map": self.map, "kind": "roam", "steps": steps}

    def grounded(self, points, dump):
        """The waypoints a player can stand at: solid floor (the map's own brushes, route-tools/bsp.py) or the top of
        a mover within 88 units below (a waypoint sits about 24 above the floor: 64 above it is the limit). A waypoint
        in mid-air (flying NPCs' waypoints) is no roam goal. Any trouble reading the map keeps every waypoint."""
        try:
            tools = os.path.join(os.path.dirname(os.path.abspath(__file__)), "route-tools")
            if tools not in sys.path:
                sys.path.append(tools)
            import bsp
            world = bsp.BSP(self.map)
            movers = []
            for line in open(dump):
                if line.startswith('{"num"'):
                    ent = json.loads(line)
                    if ent.get("eType") == 4:
                        movers.append(ent)
        except Exception as error:
            self.event(f"roam: cannot read the floor of {self.map} ({type(error).__name__}: {error}); "
                       "every waypoint stays a goal", "warn")
            return points

        def on_mover(x, y, z):
            for ent in movers:
                (cx, cy, cz), (sx, sy, sz) = ent["center"], ent["size"]
                if abs(x - cx) <= sx / 2 + 16 and abs(y - cy) <= sy / 2 + 16 and z - 88 <= cz + sz / 2 <= z + 32:
                    return True
            return False

        def floor_near(p):
            x, y, z = p
            judged = False
            for dx, dy in ((0, 0), (12, 0), (-12, 0), (0, 12), (0, -12)):
                for dz in (0, 16, 32):          # a waypoint just inside a brush: judged from a little above
                    if world.solid((x + dx, y + dy, z + dz)):
                        continue
                    judged = True
                    if world.floor(x + dx, y + dy, z + dz, maxdrop=88 + dz) is not None:
                        return True
                    break
            return not judged or on_mover(x, y, z)

        kept = [p for p in points if floor_near(p)]
        if len(kept) < len(points):
            dropped = [p for p in points if p not in kept]
            self.event(f"roam: {len(dropped)} of {len(points)} waypoints have no floor within 64 units, not goals: "
                       + ", ".join(" ".join(str(round(c)) for c in p) for p in dropped[:8])
                       + (" ..." if len(dropped) > 8 else ""), "info")
        return kept

    def restore(self, step):
        """Puts both bots at a checkpoint step's places ("at": {"host": [x, y, z], "guest": [x, y, z]})."""
        self.wait_for(lambda: all((s.state or {}).get("health", 0) > 0 for s in self.sides)
                      and not (self.host.state or {}).get("inCamera"), 45)
        for side in self.sides:
            at = step.get("at", {}).get(side.name)
            if at:
                side.send("bot_stop")
                side.send("bot_look off")
                side.send("bot_fight 1")
                self.teleport(side, at)
        self.wait(2)

    def play_map(self):
        self.map_started = time.time()
        self.step_index = 0
        self.step_text = "waiting for both players in the world"
        ready = self.wait_for(lambda: all(s.state and s.state.get("map") == self.map and s.state.get("partnerInWorld")
                                          and time.time() - s.state_seen < 2 and s.state.get("time", 0) > 3000
                                          for s in self.sides), 120)
        if not ready:
            self.bug("join", "world", "both players were not in the map together after 120 s",
                     f"host map {self.host.state and self.host.state.get('map')}, guest map "
                     f"{self.guest.state and self.guest.state.get('map')}")
            self.save_map_result("failed", "players never met in the map")
            return None
        self.wait(2)
        self.roam_graph, self.roam_standing, self.roam_cut_links, self.closed_doors = None, set(), set(), {}
        self.steps_done_early = set()      # route steps the planner's do_task_first has done already
        self.route = self.load_route()
        if hasattr(self, "tasks_load"):     # a test's stand-in supervisor has no task list
            self.tasks_load()
        self.record_start()
        self.event(f"both players are in {self.map}; {len(self.route['steps'])} steps ({self.route['kind']})")
        for command in self.route.get("setup", []):
            # cheats a route asks for (for example "god"): each one counts as a shortcut in the result
            self.host.shortcuts += 1
            self.event(f"SHORTCUT both: setup command '{command}'", "shortcut")
            for side in self.sides:
                side.send(command)
        if not self.route["steps"]:
            self.save_map_result("no route", "no route file and no exit found")
            return None
        steps = self.route["steps"]
        checkpoint, came_back, self.resumes, index = None, set(), 0, 0
        reached = []        # a roam's goto steps so far: reached or not (roam_cut)
        roam_started = time.time()
        start = getattr(self.args, "from_checkpoint", None)
        if start:
            found = [i for i, s in enumerate(steps) if s.get("do") == "checkpoint" and s.get("name") == start]
            if not found:
                self.save_map_result("failed", f"no checkpoint '{start}' in the route")
                return None
            # a fresh game: rebuild the world with the 'fresh' commands of every checkpoint up to this one
            self.wait_for(lambda: not (self.host.state or {}).get("inCamera"), 90)
            for s in steps[:found[0] + 1]:
                for command in s.get("fresh", []) if s.get("do") == "checkpoint" else []:
                    self.host.send(command)
                    self.wait(1.5)
            checkpoint = index = found[0]
            self.resumes += 1
            self.event(f"RESUME: the run starts at checkpoint '{start}' (step {index + 1})", "shortcut")
            self.restore(steps[index])
        while index < len(steps):
            step = steps[index]
            if index in getattr(self, "steps_done_early", ()):
                index += 1          # done already in a planner detour (do_task_first)
                continue
            if self.route["kind"] == "roam":
                capped = roam_capped(time.time() - roam_started, getattr(self.args, "roam_cap", 600), index, steps)
                if capped is not None:
                    self.event(f"roam: {int(time.time() - roam_started)} s on {self.map} (--roam-cap "
                               f"{self.args.roam_cap}); the other {capped - index} goals are dropped, on to the "
                               f"level's exit", "info")
                    index = capped
                    continue
                if step.get("dropped"):
                    index += 1          # behind a door that stays closed (close_door): said once there
                    continue
            if step.get("do") == "checkpoint":
                checkpoint = index
            self.step_index = index
            self.step_text = step.get("text") or f"{step['do']} {step.get('at', '')}"
            self.event(f"step {index + 1}/{len(self.route['steps'])}: {self.step_text}")
            before = self.map
            task_step = getattr(self, "task_step", lambda *a: None)
            task_step(index, step, None)
            if step.get("hurt"):
                self.health_before_hurt(step)
            ok = self.run_step(step)
            task_step(index, step, ok)
            if getattr(self, "game_end_line", None):
                break           # the game is over: the steps after this one have no world to play in
            if self.host.state and self.host.state.get("map") != before:
                break
            if getattr(self, "reloaded", None) and time.time() - self.reloaded > 2:
                # the save's world: the tasks it undid first (their steps before this one), then on
                if not self.redo_steps(self.after_reload(index), index):
                    break
            if getattr(self, "planner", None):
                ok = self.planner.after_step(step, ok, index)   # a failed step: the planner acts, the step runs again
                task_step(index, step, ok)
                if self.host.state and self.host.state.get("map") != before:
                    break
            if self.route["kind"] == "roam" and step.get("do") == "goto" and not step.get("dropped"):
                reached.append(bool(ok))        # a goal dropped behind a closed door says nothing of the spawn
                cut = roam_cut(reached, index, steps)
                if cut is not None:
                    # the goals are out of reach from here (artus_mine's spawn has no waypoint near it): not every one
                    self.event(f"roam: the first 2 goals were not reached; the other {cut - index - 1} are dropped, "
                               f"on to the level's exit", "info")
                    index = cut
                    continue
            if not ok and not step.get("optional") and checkpoint is not None and checkpoint not in came_back:
                # once per checkpoint: go back to it and play that stretch again, not the whole map
                came_back.add(checkpoint)
                self.resumes += 1
                self.event(f"RESUME: step {index + 1} failed ({self.step_text}); back to checkpoint "
                           f"'{steps[checkpoint].get('name')}' (step {checkpoint + 1})", "shortcut")
                self.restore(steps[checkpoint])
                self.steps_done_early = {i for i in getattr(self, "steps_done_early", set()) if i <= checkpoint}
                index = checkpoint + 1
                continue
            index += 1
            if not ok and not step.get("optional"):
                index -= 1
                self.bug("progress", f"step{index + 1}", f"the bots could not finish step {index + 1}: {self.step_text}",
                         json.dumps(step))
                self.save_map_result("failed", f"stopped at step {index + 1}: {self.step_text}")
                return None
        next_map = self.host.state.get("map") if self.host.state else None
        ended = getattr(self, "game_end_line", None)     # the last level: the end credits ran, no next map
        if self.route["kind"] == "roam" and not ended:
            self.maps_done.append({"map": self.map, "status": "roamed", "note": ""})
            self.event(f"roamed {self.map} for {int(time.time() - self.map_started)} s", "result")
            return next_map if next_map and next_map != self.map else None
        if not ended and (not next_map or next_map == self.map):
            self.save_map_result("failed", "the route ended without leaving the map")
            return None
        shortcuts = self.host.shortcuts + self.guest.shortcuts
        bugs = [b for b in self.bugs_this_run if b.startswith(self.map + "-")]
        # strict: any cheat command sent on the map (shortcuts, planned jumps, resumes, fires, kills, skips) means the
        # level was not played through; "passed" is only a level the bots finished with none
        teleports = len(self.host.cheats) + len(self.guest.cheats)
        if self.route["kind"] != "route" and not ended:
            result = "transition only"
        elif bugs:
            result = "finished with bugs"
        else:
            result = "passed with shortcuts" if teleports or shortcuts or self.resumes else "passed"
        jumps = getattr(self.host, "jumps", 0) + getattr(self.guest, "jumps", 0)
        self.save_map_result(result, f"{teleports} cheat commands, {shortcuts} shortcuts, {len(bugs)} bugs"
                             + (f", {jumps} planned jumps" if jumps else "")
                             + (f", {self.resumes} resumes from a checkpoint" if self.resumes else "")
                             + ("; the game is complete (the end credits ran)" if ended else ""))
        if ended:
            self.game_complete = True
            return None
        return next_map

    def run(self):
        binary = headless_app(self.args.app)
        journal("run", f"bot run {self.run_id} starts on {self.map}", run=self.run_id)
        self.host.start(binary, self.args.port, self.args.host_args.split() + self.args.both_args.split() + ["+coop_host", "+devmap", self.map])
        final = "ended"
        try:
            self.wait(self.args.guest_delay)
            self.guest.start(binary, self.args.port, self.args.both_args.split() + ["+coop_connect", f"127.0.0.1:{self.args.port}"])
            while True:
                next_map = self.play_map()
                if not next_map:
                    final = (f"game finished on {self.map}" if getattr(self, "game_complete", False)
                             else "stopped on " + self.map)
                    break
                if next_map not in CAMPAIGN:
                    self.event(f"{next_map} is not in the campaign list (common.py CAMPAIGN): playing it anyway", "warn")
                if self.map == self.args.until_map:
                    final = f"reached {next_map}"
                    self.map = next_map
                    break
                for side in self.sides:
                    side.shortcuts = side.deaths = side.jumps = 0
                    side.cheats, side.refused = [], []
                self.map = next_map
        except Abort as abort:
            final = f"aborted: {abort}"
            self.event(final, "warn")
            if not self.args.roam and load_status()["maps"].get(self.map, {}).get("lastRun") != self.run_id:
                self.save_map_result("failed", final)
        finally:
            try:
                self.record_stop(True)      # a film still open (the run was cut off): close it so that it plays
            except Exception:
                pass
            for side in self.sides:
                side.stop()
            if hasattr(self, "tasks_end"):
                self.tasks_end(keep=True)
            self.write_live(final)
            journal("run", f"bot run {self.run_id} {final}; bugs: {', '.join(self.bugs_this_run) or 'none'}", run=self.run_id)
        return final


class Abort(Exception):
    pass


def stable_key(text):
    """The same message gives the same key on every run (numbers in it do not count)."""
    return format(zlib.crc32(re.sub(r"[0-9]+", "N", text[:80]).encode()) & 0xffff, "04x")


def tail(path, count):
    try:
        with open(path, "rb") as f:
            f.seek(0, 2)
            f.seek(max(0, f.tell() - 16000))
            return f.read().decode("utf-8", "replace").split("\n")[-count:]
    except OSError:
        return []


def recent_crash_reports(since):
    reports = glob.glob(os.path.expanduser("~/Library/Logs/DiagnosticReports/openjo_sp*.ips"))
    return [r for r in reports if os.path.getmtime(r) >= since]


def main():
    args = build_parser().parse_args()
    global RESPAWN_DELAY, TEST_LOADOUT
    RESPAWN_DELAY = args.respawn_delay
    TEST_LOADOUT = 0 if args.no_test_loadout else 1
    supervisor = Supervisor(args)

    def stop(*_):
        supervisor.stopping = True
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    final = supervisor.run()
    print("RESULT:", final, "| bugs:", supervisor.bugs_this_run)


def build_parser():
    """The supervisor's command line (playbook.py adds its own options to it)."""
    parser = argparse.ArgumentParser()
    parser.add_argument("--map", default="kejim_post")
    parser.add_argument("--until-map", default=None, help="stop after finishing this map")
    parser.add_argument("--route", default=None, help="a route file to use for --map in place of routes/<map>.json")
    parser.add_argument("--from-checkpoint", default=None, help="start --map at this checkpoint of its route (a resumed run)")
    parser.add_argument("--record", action="store_true", help="film this run's maps even on a fleet lane")
    parser.add_argument("--roam", action="store_true", help="no route: walk the waypoints and fight (does not change a map's result)")
    parser.add_argument("--roam-cap", type=int, default=600,
                        help="seconds a roam may walk one map before its other goals are dropped for the exit (0: no cap)")
    parser.add_argument("--port", type=int, default=29210)
    parser.add_argument("--lead", choices=["host", "guest"], default=os.environ.get("BOT_LEAD", "host"),
                        help="who does the steps a route or playbook gives the host (guest: the client plays them)")
    parser.add_argument("--app", default=DEFAULT_APP)
    parser.add_argument("--guest-delay", type=float, default=15)
    parser.add_argument("--both-args", default="", help="extra start-up arguments for both games, e.g. '+set bot_navCosts 0'")
    parser.add_argument("--respawn-delay", type=int, default=0,
                        help="seconds a dead player waits to respawn (the game's default is 10; tests skip the wait)")
    parser.add_argument("--no-test-loadout", action="store_true",
                        help="a fresh level start gets only what the game gives (not the campaign's weapons and Force)")
    parser.add_argument("--host-args", default="", help="extra start-up arguments for the host, e.g. '+set bot_deadPress 0'")
    parser.add_argument("--max-minutes", type=float, default=30)
    parser.add_argument("--task-routes", action="store_true",
                        help="a map with no routes/<map>.json plays tools/bot/tasks/<map>.route.json (taskgen's draft) if there "
                             "is one; with --roam, maps without either still roam")
    parser.add_argument("--planner", action="store_true",
                        help="ask the level planner (planner.py, planner_service.py on :8780) when a task stalls; also BOT_PLANNER=1")
    return parser


if __name__ == "__main__":
    main()
