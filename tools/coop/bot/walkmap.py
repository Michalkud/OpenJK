"""A level's walk map: where the waypoint graph falls apart, the walks over the map's brushes that join its pieces.

The game's waypoint graph (bot_dump's "node" lines) comes in pieces on most levels: kejim_base has 8, joined in the
game only by lifts, jumps and doors the graph knows nothing of. This builds, once per level, links between the pieces
that a player can really make, and saves them as bot-state/nav/<map>.walk.json for taskgen.py (and, later, the
supervisor) to plan with.

- The moves (a 16-unit grid of standing spots, offgraph.py's player box traces against the map's brushes):
  walk   Bot_ClearWalk to a neighbour cell (offgraph.clear_walk), a step up to 18 per 16 units;
  jump   one rise up to 48 on the way (offgraph.jump_walk): a seat, a crate, a high step;
  drop   off a ledge down to SAFE_DROP below (no fall damage), or down to HURT_DROP at HURT_DROP_COST more (the
         game's own link limits) where nothing else gets there;
  gap    a running jump over a pit, 48 to 96 units across, landing at most 24 higher and 96 lower, with a run-up
         of RUNUP_MIN to RUNUP units of floor behind the takeoff (the leg carries the run-up point);
  crouch a step to a neighbour cell only a crouching player passes (bg_public.h: standing 64 tall, maxs 40;
         crouched 40 tall, maxs 16): a vent, a crawlspace, a low pipe. The link says "crouch": true.
- Solid: the map's brushes and every solid brush entity of the newest live dump where it stands, except the ones a
  level opens (doors, force fields, windows, breakable walls): those are left open and named in the link's
  "cut_by", so a planner keeps the link shut until they are open.
- Hurt: no spot inside a trigger_hurt that is on from the start (electrified water, a cold floor, a death pit).
- Movers a script moves (facts.py's mover stops and turns, not lifts): a second pass places them where the script
  leaves them, turned too, and joins what that joins; the link is cut by the mover (its entity number) until the
  task that moves it is done. "moved": {num: {"model", "yaw", "end", "scripts"}}.
- Pieces are joined nearest pair first; a pair already joined by links no gate cuts is not tried again.

    python3 tools/bot/walkmap.py <map>|--all [--seconds N]

The file: {"map", "built", "dump", "nodes", "pieces_before", "pieces_after", "pieces_after_open", "dead": [[a, b, why]], "climbs": [[a, b, why]], "pieces_walkable", "links": [{"a", "b",
"cost", "moves": {"walk": n, "jump": n, "drop": n, "gap": n, "crouch": n}, "crouch": bool, "legs": [[x, y, z, how],
...], "cut_by": [entity numbers], "movers": [moved movers it needs]}], "moved", "hurt", "hurt_gates", "tried",
"seconds"}. A gap leg carries its run-up point [x, y, z] fifth, a jump leg the goal's raise. pieces_after counts the links no gate cuts that go both ways; pieces_after_open all of them (one-way drops too).
"""
import argparse
import heapq
import json
import math
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import offgraph  # noqa: E402
from common import CAMPAIGN, RUNS_DIR, STATE_DIR  # noqa: E402

CELL = 16
SAFE_DROP = 150         # coop_move.h COOP_MOVE_SAFE_DROP: below fall damage
HURT_DROP = 200         # capped below coop_move.h COOP_MOVE_HURT_DROP (340): deeper than SAFE_DROP hurts, deeper than this is no
HURT_DROP_COST = 400    # link; a hurting drop is taken only where nothing else gets there (kejim_base's coolant pit, 160)
GAP_CELLS = (3, 4, 5, 6)    # 48..96 units across
GAP_UP, GAP_DOWN = 24, 96
JOIN_RANGE = 700        # waypoints of two pieces this close (flat) are tried
JOIN_DZ = 256
PAIRS_PER_JOIN = 3
COST = {"walk": 0, "jump": 64, "drop": 32, "gap": 96, "crouch": 32}     # a crouch step also counts its length twice
CROUCH_MAXS = (17, 17, 16)      # bg_public.h CROUCH_MAXS_2 16: a crouching player is 40 tall (standing: 64)
CROUCH_STEP = 18                # the most a crouch step rises (a step up, no jump crouched)
RUNUP, RUNUP_MIN = 64, 32       # a gap's run-up: floor this far behind the takeoff (at least RUNUP_MIN)
BODY_MINS, BODY_MAXS = offgraph.PLAYER_MINS, offgraph.PLAYER_MAXS
OPENABLE = ("func_door", "func_glass", "func_breakable", "func_usable", "func_wall", "func_plat", "func_static",
            "func_train", "func_rotating", "func_bobbing", "func_pendulum", "misc_model_breakable")
GATES = ("func_door", "func_glass", "func_breakable", "func_usable", "func_wall", "misc_model_breakable")
DIRS = ((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (1, -1), (-1, 1), (-1, -1))


def nav_path(map_name, state_dir=None):
    return os.path.join(state_dir or STATE_DIR, "nav", f"{map_name}.walk.json")


def refused_path(map_name, state_dir=None):
    """Legs the game would not walk straight (the supervisor's leg steps, goal.how "nav": a curved patch or a model
    the map's brushes do not show): [{"from", "to", "how", "run", "at"}]. A build makes their cells dearer."""
    return os.path.join(state_dir or STATE_DIR, "nav", f"{map_name}.walk-refused.json")


def read_refused(map_name, state_dir=None):
    try:
        with open(refused_path(map_name, state_dir)) as f:
            return json.load(f) or []
    except (OSError, ValueError):
        return []


def newest_dump(map_name):
    import glob
    dumps = glob.glob(f"{RUNS_DIR}/*/{map_name}-host-ents.jsonl")
    return max(dumps, key=os.path.getmtime) if dumps else None


def read_dump(path):
    ents, nodes = [], []
    path = os.path.expanduser(path) if path else path
    if not path or not os.path.exists(path):
        return ents, nodes
    with open(path) as f:
        for line in f:
            if line.startswith('{"num"'):
                ents.append(json.loads(line))
            elif line.startswith('{"node"'):
                nodes.append(json.loads(line))
    return ents, nodes


def load_world(map_name):
    tools = os.path.join(HERE, "route-tools")
    if tools not in sys.path:
        sys.path.append(tools)
    import bsp
    return bsp.BSP(map_name)


# ------------------------------------------------------------------ the waypoint graph's pieces

def pieces(nodes):
    """Connected pieces of the waypoint graph (links taken both ways): {node: piece number}."""
    adj = {n["node"]: set() for n in nodes}
    for n in nodes:
        for m in n.get("edges", []):
            if m in adj and m != n["node"]:
                adj[n["node"]].add(m)
                adj[m].add(n["node"])
    out, k = {}, 0
    for start in adj:
        if start in out:
            continue
        stack = [start]
        out[start] = k
        while stack:
            a = stack.pop()
            for b in adj[a]:
                if b not in out:
                    out[b] = k
                    stack.append(b)
        k += 1
    return out


class Union:
    def __init__(self, items):
        self.up = {i: i for i in items}

    def find(self, a):
        while self.up[a] != a:
            self.up[a] = self.up[self.up[a]]
            a = self.up[a]
        return a

    def join(self, a, b):
        self.up[self.find(a)] = self.find(b)

    def count(self):
        return len({self.find(a) for a in self.up})


# ------------------------------------------------------------------ solid things

def sealed_door(e):
    """A locked func_door no targetname names: nothing can unlock it (kejim_base's door 19), a wall for good."""
    return e.get("classname") == "func_door" and bool(int(e.get("spawnflags") or 0) & 16) and not e.get("targetname")


def solid_ents(world, ents):
    """(fixed movers, gates): (model, offset) of the solid brush entities that stay where they are, and
    {num: (box mins, box maxs, classname)} of those a level opens (left out of the traces, named in cut_by)."""
    fixed, gates = [], {}
    for e in ents:
        model = str(e.get("model") or "")
        if not model.startswith("*") or not model[1:].isdigit() or not e.get("contents", 0) & offgraph.SOLID:
            continue
        n = int(model[1:])
        if not 0 < n < len(world.models) or not e.get("center"):
            continue
        if e.get("classname") in GATES and not sealed_door(e):     # a locked door nothing names never opens: a wall
            c, s = e["center"], e.get("size") or [0, 0, 0]
            gates[e["num"]] = ([c[i] - s[i] / 2 for i in range(3)], [c[i] + s[i] / 2 for i in range(3)],
                               e.get("classname"))
            continue
        mins, maxs = world.models[n][0:3], world.models[n][3:6]
        fixed.append((n, tuple(round(e["center"][i] - (mins[i] + maxs[i]) / 2, 1) for i in range(3))))
    return tuple(sorted(fixed)), gates


def segment_hits_box(a, b, mins, maxs, pad=16):
    """True when the segment a-b passes through the box grown by `pad` (slab test)."""
    t0, t1 = 0.0, 1.0
    for i in range(3):
        lo, hi = mins[i] - pad, maxs[i] + pad
        d = b[i] - a[i]
        if abs(d) < 1e-9:
            if a[i] < lo or a[i] > hi:
                return False
            continue
        u0, u1 = (lo - a[i]) / d, (hi - a[i]) / d
        if u0 > u1:
            u0, u1 = u1, u0
        t0, t1 = max(t0, u0), min(t1, u1)
        if t0 > t1:
            return False
    return True


def cut_by(legs, gates):
    out = set()
    for a, b in zip(legs, legs[1:]):
        for num, (mins, maxs, _) in gates.items():
            if segment_hits_box(a[:3], b[:3], mins, maxs):
                out.add(num)
    return sorted(out)


HURT_COST = 400         # a step into a bad hurt box something can turn off: walked only when there is no other way
MILD_HURT_COST = 48     # a step into a mild one (kejim_base's cold floor, 3 a second): walked through, not lingered in
HURT_RATE = 10          # health a second above which a hurt box is bad (a death pit, a generator's arcs)


def hurt_boxes(ents, keys=None):
    """The trigger_hurt boxes on from the start (spawnflags 1: START_OFF): [{"num", "box": (mins, maxs), "rate",
    "bad", "removable"}]. rate: health a second (the map's dmg, 5 if none, every wait seconds, 1 if none); bad: above
    HURT_RATE, never walked through (a gate if removable: it has a name, so a script can take it away); a mild one
    costs MILD_HURT_COST a step. keys: {model: the map's entity keys} (bspents), for dmg and wait."""
    out = []
    for e in ents:
        if e.get("classname") != "trigger_hurt" or int(e.get("spawnflags") or 0) & 1:
            continue
        c, s = e.get("center"), e.get("size")
        if not c or not s or not any(s):
            continue
        k = (keys or {}).get(str(e.get("model") or ""), {})
        try:
            rate = float(k.get("dmg") or 5) / max(float(k.get("wait") or 1), 0.1)
        except ValueError:
            rate = 5.0
        out.append({"num": e["num"], "box": ([c[i] - s[i] / 2 for i in range(3)], [c[i] + s[i] / 2 for i in range(3)]),
                    "rate": round(rate, 1), "bad": rate > HURT_RATE, "removable": bool(e.get("targetname"))})
    return out


def map_keys(map_name):
    """{"*n": entity keys} of a map's brush entities (bspents), {} without the map's files."""
    try:
        import bspents
        return {e["model"]: e for e in bspents.entities(map_name) if str(e.get("model", "")).startswith("*")}
    except (SystemExit, Exception):
        return {}


def in_hurt(p, boxes):
    """The player standing at origin p touches one of the hurt boxes ([(mins, maxs)])."""
    return any(all(p[i] + BODY_MINS[i] < hi[i] and p[i] + BODY_MAXS[i] > lo[i] for i in range(3)) for lo, hi in boxes)


def hurt_cuts(path, hurt):
    """The removable hurt boxes a path stands in: their entity numbers (gates on the link)."""
    return sorted({h["num"] for h in hurt if h.get("bad", True) and h["removable"]
                   and any(in_hurt(p, [h["box"]]) for p in path)})


LEG_ROOM = 0            # a walk leg's room beside offgraph's straight-check box (16 each way, the game's, and 1 to
                        # spare: WALK_ROOM); lines 16 from a jamb passed a 15 box and jammed in game
TIGHT_COST = 200        # a walk cell without even that room beside the box: only where there is no other way
WALL_ROOM, WALL_COST = 6, 24    # a walk cell with less room than this beside the box costs this much more (a path
                                # through the middle of a window or corridor, not along its frame: kejim_base's 720 -624)
DROP_BACK, DROP_PAST = 0, 24      # a drop's takeoff this far before the edge, its landing this far past it, across
        # (the takeoff is a standing spot: the cell behind it walks to it, never drops, so a margin here loses drops)
DROP_SKEW = 8           # the edge 12 to either side of the line at most this much nearer or farther: crossed square
UNSETTLED_COST = 2000   # a landing settle() refuses, in the fallback pass only: the dearest way there is
DROP_PLAY = 6           # a drop's hole lets the player box fall this far off its spot each way: a bot on the move
                        # walks over a slot it only fits centred (kejim_base's 880 -1536: 5 units of play)
SETTLE_NEAR = 24        # a landing this near an edge or a slope is not safe: the body slides on (kejim_base's drop at
SETTLE_DZ = 4           # (-496 -1152) caught a lip at z 4.9 and slid to -40); the floor under its middle within this
SETTLE_STEP = 18        # around it, a floor at most a step (18) down: deeper is an edge or a slope it slides down
SETTLE_RING = ((SETTLE_NEAR, 0), (-SETTLE_NEAR, 0), (0, SETTLE_NEAR), (0, -SETTLE_NEAR),
               (17, 17), (17, -17), (-17, 17), (-17, -17))
PROBE_MINS, PROBE_MAXS = (-1, -1, 0), (1, 1, 1)


def roomy(world, a, b, movers=(), pad=LEG_ROOM):
    """A walk from a to b keeps `pad` units of room each side of the player box (its bottom 18 up: the steps)."""
    z = max(a[2], b[2]) + 2
    mins = (offgraph.WALK_MINS[0] - pad, offgraph.WALK_MINS[1] - pad, offgraph.WALK_MINS[2])
    maxs = (offgraph.WALK_MAXS[0] + pad, offgraph.WALK_MAXS[1] + pad, offgraph.WALK_MAXS[2])
    fraction, start = offgraph.trace(world, (a[0], a[1], z), (b[0], b[1], z), mins, maxs, offgraph.SOLID, movers)
    return not start and fraction >= 1


def object_boxes(ents):
    """The boxes of solid model entities (a misc_model_breakable tube on kejim_base's claw walk, 656 -1280): no
    brushes, only their box in the dump. As (mins, maxs) of the player origins that would touch one: grown by the
    player box's half (and 1) across, by its height under it, and a step over it (an origin this high walks on)."""
    out = []
    for e in ents:
        model = str(e.get("model") or "")
        if model.startswith("*") or not int(e.get("contents") or 0) & offgraph.SOLID or not e.get("center") or \
                not e.get("size") or e.get("num", 0) < 32 or str(e.get("classname", "")).startswith(("NPC", "player")):
            continue
        c, size = e["center"], e["size"]
        if min(size) <= 0 or size[2] < 18:
            continue            # nothing to walk into, or stepped over
        lo = [c[i] - size[i] / 2 for i in range(3)]
        hi = [c[i] + size[i] / 2 for i in range(3)]
        out.append(((lo[0] - 16, lo[1] - 16, lo[2] - offgraph.PLAYER_MAXS[2]),
                    (hi[0] + 16, hi[1] + 16, hi[2] - offgraph.PLAYER_MINS[2] - 18)))
    return out


def settle(world, p, movers=(), came_from=None):
    """Where the player box that came down at p (an origin) comes to rest, or None when that is not a safe landing.
    The floor under its middle is traced down to: a box resting on a lip above it slides off. Out SETTLE_NEAR each
    way a floor at most a step down (a wall or a step up is fine): no edge or slope it slides down. A gap's landing
    (came_from: its takeoff) is not checked on the side it came over: the pit behind it is the gap."""
    x, y, z = p
    bottom = z + BODY_MINS[2]
    fraction, start = offgraph.trace(world, (x, y, bottom + 8), (x, y, bottom - 64), PROBE_MINS, PROBE_MAXS,
                                     offgraph.SOLID, movers)
    if start or fraction >= 1:
        return None
    floor = bottom + 8 - 72 * fraction
    if abs(floor - bottom) > SETTLE_DZ:
        return None             # hanging on a lip, the floor under its middle lower: it slides on
    for dx, dy in SETTLE_RING:
        if came_from is not None and dx * (x - came_from[0]) + dy * (y - came_from[1]) < 0:
            continue
        fraction, start = offgraph.trace(world, (x + dx, y + dy, floor + 8), (x + dx, y + dy, floor - SETTLE_STEP),
                                         PROBE_MINS, PROBE_MAXS, offgraph.SOLID, movers)
        if not start and fraction >= 1:
            return None         # no floor there within a step: an edge, or a slope down
    return (x, y, round(floor - BODY_MINS[2] + 0.5, 1))


def runup(world, takeoff, landing, movers=()):
    """Where a gap's run starts: the farthest point up to RUNUP back from the takeoff, away from the landing, with
    floor under it and a clear walk to the takeoff (16-unit steps); None when there is not RUNUP_MIN of it."""
    flat = math.dist(takeoff[:2], landing[:2])
    if not flat:
        return None
    ux, uy = (takeoff[0] - landing[0]) / flat, (takeoff[1] - landing[1]) / flat
    for back in range(RUNUP, RUNUP_MIN - 1, -16):
        x, y = takeoff[0] + ux * back, takeoff[1] + uy * back
        z = offgraph.stand(world, x, y, takeoff[2] + offgraph.CLIMB + 2, offgraph.CLIMB * 2 + 8, movers)
        if z is not None and offgraph.clear_walk(world, (x, y, z), tuple(takeoff[:3]), movers):
            return (round(x), round(y), round(z + 0.5))
    return None


# ------------------------------------------------------------------ the search

def crouch_stand(world, x, y, z, drop, movers=()):
    """offgraph.stand with the crouching box: the origin z dropped onto the floor within `drop`, or None."""
    fraction, start = offgraph.trace(world, (x, y, z), (x, y, z - drop), maxs=CROUCH_MAXS, movers=movers)
    if start or fraction >= 1:
        return None
    return z - drop * fraction


def crouch_walk(world, a, b, movers=()):
    """offgraph.clear_walk with the crouching box: the box, its bottom 18 up and its top at the crouch height, moves
    from a to b (98 %), with floor under the line every 16 units and no rise steeper than a step."""
    fraction, start = offgraph.trace(world, a, b, offgraph.WALK_MINS, CROUCH_MAXS, offgraph.SOLID, movers)
    if start or fraction < 0.98:
        return False
    n = min(128, max(1, math.ceil(math.dist(a[:2], b[:2]) / 16)))
    floors = []
    for k in range(1, n + 1):
        floor = offgraph.floor_under(world, (a[0] + (b[0] - a[0]) * k / n, a[1] + (b[1] - a[1]) * k / n,
                                             a[2] + (b[2] - a[2]) * k / n), movers)
        if floor is None:
            return False
        floors.append(floor)
    return offgraph._climbs(a, b, floors, False)


class Search(offgraph.Grid):
    """offgraph.Grid's standing spots and walk/jump edges, plus drops off ledges, running jumps over pits and crouch
    steps (crouch=False: none)."""

    def __init__(self, world, movers=(), crouch=True, hurt=()):
        super().__init__(world, cell=CELL, movers=movers)
        self.near = self.movers
        self.extra = {}
        self.blocked = set()    # (ix, iy) the game would not walk over (refused legs: a patch the brushes miss)
        self.objects = ()       # (mins, maxs) of origins that walk into a solid model (object_boxes)
        self.unsettled_ok = False   # a drop or gap may land where settle() refuses (the fallback pass)
        self.unsettled = set()  # such landings found (they cost UNSETTLED_COST)
        self.crouch = crouch
        hurt = list(hurt)       # hurt_boxes(): no spot in one for good, a dear one in one that can be turned off
        self.hurt = [h["box"] for h in hurt if h.get("bad", True) and not h["removable"]]
        self.soft_hurt = [h["box"] for h in hurt if h.get("bad", True) and h["removable"]]
        self.mild_hurt = [h["box"] for h in hurt if not h.get("bad", True)]

    def crouch_spot(self, ix, iy, z):
        """The origin in cell (ix, iy) a crouching player stands at, reached from origin height z (a step up at most,
        DROP below at most), or None."""
        key = ("cspot", ix, iy, round(z / 8))
        if key not in self.extra:
            found = None
            for dx, dy in self.NUDGES:
                x, y = ix * self.cell + dx, iy * self.cell + dy
                for up in (CROUCH_STEP + 2, 4):
                    got = crouch_stand(self.world, x, y, z + up, up + offgraph.DROP + 8, self.near)
                    if got is not None:
                        if got >= z - offgraph.DROP:
                            found = (x, y, round(got + 0.5, 1))
                        break
                if found:
                    break
            self.extra[key] = found
        return self.extra[key]

    def snap(self, p):
        """offgraph.Grid.snap, and in a crawlspace (no standing spot near) the nearest crouching spot a crouch walk
        from p reaches."""
        spot, cell = super().snap(p)
        if spot is not None or not self.crouch:
            return spot, cell
        ix0, iy0 = round(p[0] / self.cell), round(p[1] / self.cell)
        best = None
        for dx in range(-2, 3):
            for dy in range(-2, 3):
                s = self.crouch_spot(ix0 + dx, iy0 + dy, p[2])
                if s is None:
                    continue
                d = math.dist(s, p)
                if (best is None or d < best[0]) and (d < 4 or crouch_walk(self.world, tuple(p), s, self.near)):
                    best = (d, s, (ix0 + dx, iy0 + dy))
        return (best[1], best[2]) if best else (None, None)

    def crouch_step(self, a, ix, iy):
        """The spot in the neighbour cell (ix, iy) that a crouch walk from spot a reaches where a standing walk does
        not (a low ceiling between, or none to stand under), or None."""
        key = ("crouch", a, ix, iy)
        if key not in self.extra:
            got = None
            b = self.crouch_spot(ix, iy, a[2])
            # up a step at most; down as far as a grid step goes (kejim_base's shaft ends 24 above the security booth's
            # floor, under a ceiling too low to stand and drop)
            if b is not None and -offgraph.DROP <= b[2] - a[2] <= CROUCH_STEP and \
                    crouch_walk(self.world, a, b, self.near):
                got = b
            self.extra[key] = got
        return self.extra[key]

    def block(self, a, b):
        """The cells between a and b (not the ends, where the bot stood) are not walked over, at the leg's height
        (blocked_at): kejim_base's refused walk past the tube at z 9 left the claw's walkway 144 above it open."""
        flat = math.dist(a[:2], b[:2])
        for k in range(12, max(13, int(flat) - 7), 8):
            t = k / flat
            self.blocked.add((round((a[0] + (b[0] - a[0]) * t) / self.cell),
                              round((a[1] + (b[1] - a[1]) * t) / self.cell),
                              round((a[2] + (b[2] - a[2]) * t) / BLOCK_DZ)))

    def floor_at(self, x, y, top, mins=PROBE_MINS, maxs=PROBE_MAXS):
        """The floor height under the point (x, y) (a thin probe from `top` down 400; `top` itself in a brush: a lip,
        a rail); None when none."""
        fraction, start = offgraph.trace(self.world, (x, y, top), (x, y, top - 400), mins, maxs, offgraph.SOLID,
                                         self.near)
        return top if start else None if fraction >= 1 else top - 400 * fraction

    def edge_ahead(self, a, u, most=48):
        """How far ahead of a along u the floor under a ends (more than a step lower) for a slice of the footprint
        across u (14 each way; 8 on a diagonal); None past `most`."""
        top = a[2] - 24 + 8
        if abs(u[0]) < 0.01 or abs(u[1]) < 0.01:
            wide = (1, 14) if abs(u[0]) > abs(u[1]) else (14, 1)
        else:
            wide = (8, 8)
        mins, maxs = (-wide[0], -wide[1], 0), (wide[0], wide[1], 1)
        for t in range(0, most + 1, 2):
            f = self.floor_at(a[0] + u[0] * t, a[1] + u[1] * t, top, mins, maxs)
            if f is None or f < a[2] - 24 - 18:
                return t
        return None

    def drop(self, a, ix, iy):
        """The spot below the edge toward cell (ix, iy): off a ledge down to HURT_DROP, or None. The edge crossed
        square (DROP_SKEW), from a takeoff DROP_BACK before it to a landing DROP_PAST past it (or 8 or 16 more),
        where the box falls with DROP_PLAY to spare each way and rests (settle)."""
        key = ("drop", a, ix, iy, self.unsettled_ok)
        if key not in self.extra:
            self.extra[key] = self._drop(a, ix, iy)
        return self.extra[key]

    def _drop(self, a, ix, iy):
        d = math.hypot(ix * CELL - a[0], iy * CELL - a[1])
        if d < 1:
            return None
        u = ((ix * CELL - a[0]) / d, (iy * CELL - a[1]) / d)
        edge = self.edge_ahead(a, u)
        if edge is None or edge < DROP_BACK - 2:
            return None         # no edge near, or the takeoff hangs over it (the cell behind takes off)
        for side in (1, -1):    # along the edge, not across it: the edge 12 to the side is much nearer or farther
            b = (a[0] - u[1] * 12 * side, a[1] + u[0] * 12 * side, a[2])
            other = self.edge_ahead(b, u, edge + DROP_SKEW + 2)
            if other is None or abs(other - edge) > DROP_SKEW:
                return None
        fallback = None
        for past in (DROP_PAST, DROP_PAST + 8, DROP_PAST + 16):
            x, y = a[0] + u[0] * (edge + past), a[1] + u[1] * (edge + past)
            mins, maxs = offgraph.WALK_MINS, offgraph.WALK_MAXS
            fraction, start = offgraph.trace(self.world, a, (x, y, a[2]), mins, maxs, offgraph.SOLID, self.near)
            if (start or fraction < 0.98) and self.crouch:      # out of a vent, crouched to the edge
                fraction, start = offgraph.trace(self.world, a, (x, y, a[2]), mins, CROUCH_MAXS, offgraph.SOLID,
                                                 self.near)
            if start or fraction < 0.98:
                return None
            z = offgraph.stand(self.world, x, y, a[2], HURT_DROP + 8, self.near)
            if z is None or not 48 < a[2] - z <= HURT_DROP:     # no deeper than the cap
                continue
            if not all((low := offgraph.stand(self.world, x + dx, y + dy, a[2], HURT_DROP + 8, self.near)) is not None
                       and a[2] - low > 48 for dx, dy in ((DROP_PLAY, 0), (-DROP_PLAY, 0), (0, DROP_PLAY),
                                                          (0, -DROP_PLAY))):
                continue        # a slot it only falls through centred
            got = settle(self.world, (x, y, z), self.near)       # where the body rests, if it rests
            if got is not None:
                return (round(got[0]), round(got[1]), got[2])
            if self.unsettled_ok and fallback is None:
                fallback = (round(x), round(y), round(z + 0.5, 1))
        if fallback is not None:
            self.unsettled.add(fallback)
        return fallback

    def gap(self, a, dx, dy, k):
        """A running jump k cells along (dx, dy) over a pit, or None."""
        key = ("gap", a, dx, dy, k, self.unsettled_ok)
        if key not in self.extra:
            got = None
            ix, iy = round(a[0] / CELL), round(a[1] / CELL)
            x, y = (ix + dx * k) * CELL, (iy + dy * k) * CELL
            z = offgraph.stand(self.world, x, y, a[2] + GAP_UP + 4, GAP_UP + GAP_DOWN + 8, self.near)
            b = settle(self.world, (x, y, z), self.near, came_from=a) if z is not None else None
            if b is None and z is not None and self.unsettled_ok:
                b = (x, y, round(z + 0.5, 1))       # the fallback pass: where it lands, resting or not
                self.unsettled.add(b)
                mid = ((a[0] + x) / 2, (a[1] + y) / 2, max(a[2], b[2]) + 40)
                pit = all(offgraph.floor_under(self.world, (a[0] + (x - a[0]) * j / k, a[1] + (y - a[1]) * j / k,
                                                            a[2]), self.near) is None for j in range(1, k))
                if pit:
                    up = offgraph.trace(self.world, a, mid, movers=self.near)
                    down = offgraph.trace(self.world, mid, b, movers=self.near) if up[0] >= 1 and not up[1] else (0, 1)
                    if down[0] >= 1 and not down[1] and runup(self.world, a, b, self.near) is not None:
                        got = b
            self.extra[key] = got
        return self.extra[key]

    def room_at(self, p, room=WALL_ROOM):
        """The player box at spot p has `room` units of room around it."""
        cache = self.__dict__.setdefault("rooms", {})
        key = tuple(round(c) for c in p) + (room,)
        if key not in cache:
            mins = (offgraph.WALK_MINS[0] - room, offgraph.WALK_MINS[1] - room, offgraph.WALK_MINS[2])
            maxs = (offgraph.WALK_MAXS[0] + room, offgraph.WALK_MAXS[1] + room, offgraph.WALK_MAXS[2])
            q = (p[0], p[1], p[2] + 2)
            cache[key] = not offgraph.trace(self.world, q, q, mins, maxs, offgraph.SOLID, self.near)[1]
        return cache[key]

    def moves(self, here, k):
        """(cell key, spot, how, length) for each move from spot `here` in cell key k; none onto or over a blocked
        cell."""
        for key, there, how, length in self._moves(here, k):
            if self.blocked and (blocked_at(self.blocked, key[0], key[1], there[2]) or
                                 crosses(here, there, self.blocked, self.cell)):
                continue
            if self.hurt and in_hurt(there, self.hurt):
                continue
            if self.objects and any(segment_hits_box(here, there, lo, hi, pad=0) for lo, hi in self.objects):
                continue        # into a solid model (a tube)
            if how == "walk" and not self.room_at(there):
                length += WALL_COST     # along a wall or a frame: through the middle where there is one
                if not self.room_at(there, LEG_ROOM):
                    length += TIGHT_COST    # the game's box jams here
            if how in ("drop", "gap") and tuple(there[:3]) in self.unsettled:
                length += UNSETTLED_COST    # only where nothing else joins
            if self.soft_hurt and in_hurt(there, self.soft_hurt):
                length += HURT_COST
            elif self.mild_hurt and in_hurt(there, self.mild_hurt):
                length += MILD_HURT_COST
            yield key, there, how, length

    def _moves(self, here, k):
        for dx, dy in DIRS + tuple((2 * a, 2 * b) for a, b in DIRS):
            nx, ny = k[0] + dx, k[1] + dy
            there = self.spot(nx, ny, here[2])
            if there is not None and not (max(abs(dx), abs(dy)) == 2 and abs(there[2] - here[2]) <= 12):
                raise_by = self.edge(here, there)
                if raise_by is not None:
                    yield (nx, ny, round(there[2] / 16)), there, "jump" if raise_by else "walk", math.dist(here, there)
                    continue
            if max(abs(dx), abs(dy)) != 1:
                continue
            low = self.crouch_step(here, nx, ny) if self.crouch else None
            if low is not None:
                yield (nx, ny, round(low[2] / 16)), low, "crouch", 2 * math.dist(here, low)
                continue
            low = self.drop(here, nx, ny)
            if low is not None:
                yield (round(low[0] / CELL), round(low[1] / CELL), round(low[2] / 16)), low, "drop", math.dist(here, low) + (
                    HURT_DROP_COST if here[2] - low[2] > SAFE_DROP else 0)
            elif there is None:
                for n in GAP_CELLS:
                    far = self.gap(here, dx, dy, n)
                    if far is not None:
                        yield (k[0] + dx * n, k[1] + dy * n, round(far[2] / 16)), far, "gap", math.dist(here, far)
                        break

    def route(self, a, b, seconds=4.0, limit=30000, margin=400, weight=1.5):
        """A* from origin a to origin b: [(x, y, z, how), ...] or None."""
        (start, scell), (goal, gcell) = self.snap(a), self.snap(b)
        if start is None or goal is None:
            return None
        lo = [min(a[i], b[i]) - margin for i in range(2)]
        hi = [max(a[i], b[i]) + margin for i in range(2)]
        sk = scell + (round(start[2] / 16),)
        best, prev, spots = {sk: 0.0}, {}, {sk: (start, "walk")}
        queue = [(weight * math.dist(start, goal), 0.0, sk)]
        began, n = time.time(), 0
        while queue:
            _, d, k = heapq.heappop(queue)
            if d > best.get(k, 1e18):
                continue
            here = spots[k][0]
            if k[:2] == gcell and abs(here[2] - goal[2]) < 32:
                out = []
                while True:
                    p, how = spots[k]
                    out.append((p[0], p[1], p[2], how))
                    if k not in prev:
                        break
                    k = prev[k]
                out.reverse()
                return [(a[0], a[1], a[2], "walk")] + out + [(b[0], b[1], b[2], "walk")]
            n += 1
            if n > limit or (n % 200 == 0 and time.time() - began > seconds):
                return None
            for nk, there, how, length in self.moves(here, k):
                if not (lo[0] <= nk[0] * CELL <= hi[0] and lo[1] <= nk[1] * CELL <= hi[1]):
                    continue
                nd = d + length + COST[how] + offgraph.RISE_COST * max(0.0, there[2] - here[2])
                if nd < best.get(nk, 1e18):
                    best[nk], prev[nk], spots[nk] = nd, k, (there, how)
                    heapq.heappush(queue, (nd + weight * math.dist(there, goal), nd, nk))
        return None


def dead_links(world, search, nodes, ents, fixed):
    """Waypoint links no player can walk even with every door open: a wall of the map itself in the way (a sealed
    prop door, a link drawn through a window frame); and the links that climb or drop more than 40 units past a
    wall, which only a Force jump makes (kept in the graph, listed). Links by a brush entity (a lift, a door, a train), a teleporter
    or a push pad are left alone (a push zone bigger than a room is no pad). [(a, b, why)]."""
    pos = {n["node"]: tuple(n["origin"]) for n in nodes}
    things = []
    for e in ents:
        c, s = e.get("center"), e.get("size")
        cls = e.get("classname", "")
        if not c or not s or s == [0, 0, 0]:
            continue
        if str(e.get("model") or "").startswith("*") and not cls.startswith("trigger_") or \
                cls in ("trigger_teleport", "trigger_push") and max(s[0], s[1]) <= 512:
            things.append(([c[i] - s[i] / 2 for i in range(3)], [c[i] + s[i] / 2 for i in range(3)]))
    out, climbs, seen = [], [], set()
    for n in nodes:
        a = n["node"]
        for b in n.get("edges", []):
            if b == a or b not in pos or (b, a) in seen:
                continue
            seen.add((a, b))
            pa, pb = pos[a], pos[b]
            if offgraph.clear_walk(world, pa, pb, fixed) or offgraph.jump_walk(world, pa, pb, fixed) is not None:
                continue
            if any(segment_hits_box(pa, pb, lo, hi, pad=64) for lo, hi in things):
                continue        # a mover, a door, a push: the brushes alone do not tell
            fraction, start = offgraph.trace(world, pa, pb, offgraph.WALK_MINS, offgraph.WALK_MAXS, offgraph.SOLID,
                                             fixed)
            if fraction >= 0.98 and not start:
                continue        # nothing in the way, only the floor (a drop, a slope): not a wall
            up = offgraph.trace(world, (pa[0], pa[1], pa[2] + 48), (pb[0], pb[1], pb[2] + 48), movers=fixed)
            if up[0] >= 0.98 and not up[1]:
                continue        # clear 48 higher: a hump of the ground (terrain), which players walk over
            if search.route(pa, pb, seconds=1.5, limit=4000, margin=200) is not None:
                continue
            hit = [round(pa[i] + (pb[i] - pa[i]) * fraction) for i in range(3)]
            if abs(pb[2] - pa[2]) > 40:
                climbs.append((a, b, f"{round(pb[2] - pa[2])} units {'up' if pb[2] > pa[2] else 'down'} past "
                                     f"{hit}: a Force jump"))
                continue        # higher than a jump without the Force: left in, listed
            out.append((a, b, f"a wall of the map at {hit}"))
    return out, climbs


LEG_MAX = 240       # a walk leg's longest stretch


BLOCK_DZ = 48    # a refused leg's cells block this band of height (and the bands either side): not a floor far above


def blocked_at(cells, ix, iy, z=None):
    """Cell (ix, iy) at height z is one of `cells` ((ix, iy, z band) from Search.block); any height when z is None."""
    if z is None:
        return any(c[0] == ix and c[1] == iy for c in cells)
    band = round(z / BLOCK_DZ)
    return (ix, iy, band) in cells or (ix, iy, band - 1) in cells or (ix, iy, band + 1) in cells


def crosses(a, b, cells, size=16):
    """The straight a-b passes over one of `cells` (Search.block's, on a grid of `size`) at its height (2-d points:
    at any height)."""
    if not cells:
        return False
    flat = math.dist(a[:2], b[:2])
    for k in range(0, int(flat) + 1, 8):
        t = k / flat if flat else 0
        z = a[2] + (b[2] - a[2]) * t if len(a) > 2 and len(b) > 2 else None
        if blocked_at(cells, round((a[0] + (b[0] - a[0]) * t) / size), round((a[1] + (b[1] - a[1]) * t) / size), z):
            return True
    return False


def legs_of(path, world=None, movers=(), avoid=None):
    """The path cut down to legs a bot walks one by one: each walk leg straight and clear by the bot's own walk check
    (offgraph.clear_walk: Bot_ClearWalk, so the game walks it direct) and at most LEG_MAX long; each jump or drop a
    leg of its own, from the cell before it; a crouch run straightened the same way by the crouching box
    (crouch_walk), never joined to a walk. Without a world: the points where the move changes, and every 160 units
    of walking (unchecked)."""
    if world is not None:
        out, i = [[round(c) for c in path[0][:3]] + [path[0][3]]], 0
        while i < len(path) - 1:
            kind = path[i + 1][3]
            if kind not in ("walk", "crouch"):
                i += 1
                leg = [round(c) for c in path[i][:3]] + [kind]
                if kind == "gap":
                    start = runup(world, path[i - 1], path[i], movers)
                    if start is not None:
                        leg.append(list(start))     # where the run starts, behind the takeoff
                elif kind == "jump":
                    lift = offgraph.jump_walk(world, tuple(path[i - 1][:3]), tuple(path[i][:3]), movers)
                    if lift:
                        leg.append(lift)            # how much higher to send the goal (the movers where they stand)
                out.append(leg)
                continue
            clear = offgraph.clear_walk if kind == "walk" else crouch_walk
            j = i + 1
            while (j + 1 < len(path) and path[j + 1][3] == kind and math.dist(path[i][:3], path[j + 1][:3]) <= LEG_MAX
                   and clear(world, tuple(path[i][:3]), tuple(path[j + 1][:3]), movers)
                   and (kind != "walk" or roomy(world, path[i], path[j + 1], movers))
                   and not crosses(path[i], path[j + 1], avoid)):
                j += 1
            out.append([round(c) for c in path[j][:3]] + [kind])
            i = j
        return out
    out, last = [list(path[0])], path[0]
    for i, p in enumerate(path[1:], 1):
        nxt = path[i + 1] if i + 1 < len(path) else None
        if p[3] != "walk" or nxt is None or nxt[3] != "walk" or math.dist(last[:3], p[:3]) >= 160:
            out.append([round(p[0]), round(p[1]), round(p[2]), p[3]])
            last = p
    return out


# ------------------------------------------------------------------ building

def build(map_name, seconds=300.0, dump=None, log=print):
    dump = dump or newest_dump(map_name)
    ents, nodes = read_dump(dump)
    doc = {"map": map_name, "built": time.strftime("%Y-%m-%d %H:%M:%S"), "dump": dump, "nodes": len(nodes),
           "links": [], "tried": 0}
    if not nodes:
        doc.update(pieces_before=0, pieces_after=0, pieces_after_open=0, seconds=0, note="no waypoints in the dump")
        return doc
    world = load_world(map_name)
    fixed, gates = solid_ents(world, ents)
    hurt = hurt_boxes(ents, map_keys(map_name))
    doc["hurt"] = {"bad": sum(h["bad"] for h in hurt), "mild": sum(not h["bad"] for h in hurt)}
    doc["hurt_gates"] = [h["num"] for h in hurt if h["bad"] and h["removable"]]
    search = Search(world, movers=fixed, hurt=hurt)
    refused = read_refused(map_name)
    for leg in refused:
        if leg.get("from") and leg.get("to"):
            search.block(leg["from"], leg["to"])    # the game would not walk it: not walked over
    no_link = {tuple(r["link"]) for r in refused if r.get("link")}     # a whole link refused: {"link": [a, b]}
    search.objects = object_boxes(ents)     # solid model entities: not walked into
    doc["objects"] = len(search.objects)
    search.no_link = no_link
    doc["refused"] = len(refused)
    pos = {n["node"]: tuple(n["origin"]) for n in nodes}
    doc["dead"], doc["climbs"] = dead_links(world, search, nodes, ents, fixed)
    for a, b, why in doc["dead"]:
        log(f"  {map_name}: waypoint link {a} -> {b} cannot be walked: {why}")
    doc["pieces_before"] = len(set(pieces(nodes).values()))
    dead = {(a, b) for a, b, _ in doc["dead"]} | {(b, a) for a, b, _ in doc["dead"]}
    piece = pieces([dict(n, edges=[m for m in n.get("edges", []) if (n["node"], m) not in dead]) for n in nodes])
    doc["pieces_walkable"] = len(set(piece.values()))     # without the dead links
    free, opened = Union(set(piece.values())), Union(set(piece.values()))
    # the nearest node pairs between pieces, nearest first
    by_piece = {}
    for n, k in piece.items():
        by_piece.setdefault(k, []).append(n)
    cands = {}
    for a, pa in pos.items():
        for b, pb in pos.items():
            if piece[a] >= piece[b]:
                continue
            d = math.hypot(pa[0] - pb[0], pa[1] - pb[1])
            if d <= JOIN_RANGE and abs(pa[2] - pb[2]) <= JOIN_DZ:
                cands.setdefault((piece[a], piece[b]), []).append((d + abs(pa[2] - pb[2]), a, b))
    order = sorted((min(v)[0], key) for key, v in cands.items())
    began = time.time()
    for fallback in (False, True):
        # first the landings where the body rests (settle); then, for pieces nothing joins, the best refused one
        search.unsettled_ok = fallback
        for _, key in order:
            if time.time() - began > seconds:
                doc["note"] = f"stopped after {seconds:g} s"
                break
            if free.find(key[0]) == free.find(key[1]) or (fallback and opened.find(key[0]) == opened.find(key[1])):
                continue
            for _, a, b in sorted(cands[key])[:PAIRS_PER_JOIN]:
                doc["tried"] += 1
                path = search.route(pos[a], pos[b], seconds=8.0, limit=80000) if (a, b) not in no_link else None
                back = search.route(pos[b], pos[a], seconds=8.0, limit=80000) if (b, a) not in no_link else None
                if path is None and back is not None:
                    path, back, a, b = back, None, b, a
                if path is None:
                    continue
                legs = legs_of(path, world, fixed, search.blocked)
                cuts = sorted(set(cut_by([list(p) for p in path], gates)) | set(hurt_cuts(path, hurt)))
                moves = {}
                for p in path[1:]:
                    moves[p[3]] = moves.get(p[3], 0) + 1
                doc["links"].append({"a": a, "b": b, "cost": round(sum(math.dist(p[:3], q[:3]) for p, q in
                                                                       zip(path, path[1:]))),
                                     "moves": moves, "crouch": "crouch" in moves, "legs": legs, "cut_by": cuts,
                                     "both": back is not None,
                                     **({"back": legs_of(back, world, fixed, search.blocked),
                                         "back_cut_by": sorted(set(cut_by([list(p) for p in back], gates)) |
                                                               set(hurt_cuts(back, hurt)))}
                                        if back is not None else {}),
                                     **({"fallback": "over a landing the settle check refused (near an edge or a "
                                                     "slope): the only way found"} if fallback else {})})
                opened.join(piece[a], piece[b])
                if not cuts and back is not None:
                    free.join(piece[a], piece[b])
                log(f"  {map_name}: waypoints {a} (piece {piece[a]}) {'-' if back else '->'} {b} (piece {piece[b]}): "
                    f"{', '.join(f'{v} {k}' for k, v in moves.items())}" + (f"; through {cuts}" if cuts else ""))
                break
    # second pass: the movers a script moves, where the script leaves them
    moved = scripted_movers(map_name, ents, world, fixed)
    doc["moved"] = {str(num): {k: v for k, v in m.items() if k in ("model", "yaw", "end", "scripts", "name")}
                    for num, m in moved.items()}
    if moved and time.time() - began < seconds:
        mover_links(doc, world, search, moved, fixed, gates, pos, piece, cands, opened, hurt,
                    began + seconds, log, map_name)
    doc["pieces_after"] = free.count()
    doc["pieces_after_open"] = opened.count()
    doc["seconds"] = round(time.time() - began, 1)
    return doc


MOVER_NEAR = 1200       # the second pass tries waypoint pairs this near (flat) to a moved mover


def turned_model(world, model, yaw):
    """A copy of brush model `model` turned `yaw` degrees about its origin, added to the world's brushes (once):
    its model number, for offgraph.trace's movers."""
    cache = world.__dict__.setdefault("walkmap_turned", {})
    key = (model, round(yaw % 360, 3))
    if key in cache:
        return cache[key]
    if key[1] == 0:
        return model
    c, s = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))

    def snap(v):
        r = round(v)
        return float(r) if abs(v - r) < 1e-6 else v
    m = world.models[model]
    first = len(world.bplanes)
    bounds = getattr(world, "offgraph_bounds", None)
    for b in range(m[8], m[8] + m[9]):
        contents, planes = world.bplanes[b]
        turned = [(snap(nx * c - ny * s), snap(nx * s + ny * c), nz, d) for nx, ny, nz, d in planes]
        world.bplanes.append((contents, turned))
        if bounds is not None:
            lo, hi = [-1e9] * 3, [1e9] * 3
            for plane in turned:
                for i in range(3):
                    if plane[i] == 1 and plane[(i + 1) % 3] == 0 and plane[(i + 2) % 3] == 0:
                        hi[i] = min(hi[i], plane[3])
                    elif plane[i] == -1 and plane[(i + 1) % 3] == 0 and plane[(i + 2) % 3] == 0:
                        lo[i] = max(lo[i], -plane[3])
            bounds.append((lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]))
    corners = [(x * c - y * s, x * s + y * c) for x in (m[0], m[3]) for y in (m[1], m[4])]
    lo = (min(p[0] for p in corners), min(p[1] for p in corners), m[2])
    hi = (max(p[0] for p in corners), max(p[1] for p in corners), m[5])
    world.models.append(tuple(lo) + tuple(hi) + (0, 0, first, m[9]) + tuple(m[10:]))
    cache[key] = len(world.models) - 1
    return cache[key]


def scripted_movers(map_name, ents, world, fixed):
    """The solid brush movers a script moves to one place and leaves there (facts.py: one stop at most, or a turn;
    a lift with two stops or more is taskgen's ride): {num: {"model", "yaw", "end", "offset", "box", "scripts",
    "name"}}, "offset" where offgraph.trace puts the (turned) model, "box" its box there."""
    try:
        import bspents
        import facts
        entities = bspents.entities(map_name)
        objects = facts.build_from(map_name, entities, facts.load_scripts(entities), ents)["objects"]
    except (SystemExit, Exception):
        return {}
    where = {n: o for n, o in fixed}
    out = {}
    for o in objects:
        m = o.get("mover")
        model = str(o.get("model") or "")
        if o.get("kind") != "mover" or not m or not m.get("moved_by") or not model[1:].isdigit():
            continue
        n = int(model[1:])
        if n not in where or len(m.get("stops") or []) > 1:
            continue        # not solid where it stands, or a lift
        turns = m.get("turns") or []
        if any(abs(t[0]) > 0.5 or abs(t[2]) > 0.5 for t in turns):
            continue        # tipped over: not a floor to plan on
        yaw = sum(t[1] for t in turns)
        stops = [s["origin"] for s in m.get("stops") or [] if s.get("origin")]
        if not stops and abs(yaw % 360) < 0.5:
            continue
        end = tuple(stops[-1]) if stops else tuple(where[n])     # the script moves the origin onto the tag
        placed = turned_model(world, n, yaw)
        mm = world.models[placed]
        out[o["num"]] = {"model": n, "yaw": round(yaw, 1), "end": [round(c, 1) for c in end], "offset": end,
                         "placed": placed, "scripts": list(m["moved_by"]), "name": o.get("targetname"),
                         "box": ([mm[i] + end[i] for i in range(3)], [mm[3 + i] + end[i] for i in range(3)])}
    return out


def mover_links(doc, world, search, moved, fixed, gates, pos, piece, cands, opened, hurt, deadline, log, map_name):
    """Links found with the moved movers where their scripts leave them, between waypoints near them: piece pairs
    the first pass left apart, and the way back up a one-way link. Kept only when the walk touches a moved mover:
    its "cut_by" names the mover, which a planner keeps shut until the task that moves it is done."""
    models = {m["model"] for m in moved.values()}
    placed = tuple(sorted([(n, o) for n, o in fixed if n not in models] +
                          [(m["placed"], tuple(m["offset"])) for m in moved.values()]))
    s2 = Search(world, movers=placed, hurt=hurt)
    s2.blocked = search.blocked
    s2.objects = search.objects

    def near(a):
        return any(math.hypot(pos[a][0] - (m["box"][0][0] + m["box"][1][0]) / 2,
                              pos[a][1] - (m["box"][0][1] + m["box"][1][1]) / 2) <= MOVER_NEAR for m in moved.values())
    tries = []
    for key, pairs in cands.items():
        if opened.find(key[0]) != opened.find(key[1]):
            tries += [(a, b) for _, a, b in sorted(pairs)[:PAIRS_PER_JOIN]]
    for link in list(doc["links"]):
        if not link.get("both"):
            tries.append((link["b"], link["a"]))
    done = set()
    for a, b in tries:
        if (a, b) in getattr(search, "no_link", ()):
            continue
        if time.time() > deadline:
            doc["note"] = "the mover pass stopped at the time budget"
            break
        if (piece[a], piece[b]) in done or not (near(a) or near(b)):
            continue
        doc["tried"] += 1
        path = s2.route(pos[a], pos[b], seconds=15.0, limit=150000, margin=800)    # (the wall costs: more to search)
        if path is None:
            continue
        touched = sorted(num for num, m in moved.items()
                         if any(segment_hits_box(p[:3], q[:3], m["box"][0], m["box"][1], pad=32)
                                for p, q in zip(path, path[1:])))
        if not touched:
            continue
        done.add((piece[a], piece[b]))
        legs = legs_of(path, world, placed, s2.blocked)
        moves = {}
        for p in path[1:]:
            moves[p[3]] = moves.get(p[3], 0) + 1
        cuts = sorted(set(cut_by([list(p) for p in path], gates)) | set(touched) | set(hurt_cuts(path, hurt)))
        doc["links"].append({"a": a, "b": b, "cost": round(sum(math.dist(p[:3], q[:3]) for p, q in zip(path, path[1:]))),
                             "moves": moves, "crouch": "crouch" in moves, "legs": legs, "cut_by": cuts,
                             "movers": touched, "both": False})
        opened.join(piece[a], piece[b])
        log(f"  {map_name}: waypoints {a} (piece {piece[a]}) -> {b} (piece {piece[b]}) once "
            f"{', '.join(str(moved[n]['name'] or n) for n in touched)} moved: "
            f"{', '.join(f'{v} {k}' for k, v in moves.items())}; through {cuts}")


def save(doc, state_dir=None):
    path = nav_path(doc["map"], state_dir)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = f"{path}.tmp{os.getpid()}"
    with open(tmp, "w") as f:
        json.dump(doc, f, indent=1)
    os.replace(tmp, path)
    return path


def load(map_name, state_dir=None):
    try:
        with open(nav_path(map_name, state_dir)) as f:
            doc = json.load(f)
    except (OSError, ValueError):
        return None
    return doc if isinstance(doc, dict) and isinstance(doc.get("links"), list) else None


# ------------------------------------------------------------------ using it

def reverse_legs(legs):
    """A link's legs walked the other way, each point labelled with the move that reaches it (the move of the point
    after it the first way round; a drop walked back up is a jump)."""
    if not legs:
        return []
    out = [list(legs[-1][:3]) + ["walk"]]
    for i in range(len(legs) - 2, -1, -1):
        how = legs[i + 1][3] if len(legs[i + 1]) > 3 else "walk"
        out.append(list(legs[i][:3]) + ["jump" if how == "drop" else how])
    return out


class Paths:
    """The waypoint graph and the walk map's links, for path questions: route(a, b, closed) -> node list or None.
    closed: entity numbers of gates still shut; a waypoint link through one's box and a walk link it cuts are
    left out, and so are the dead waypoint links."""

    def __init__(self, nodes, doc, ents=()):
        self.pos = {n["node"]: tuple(n["origin"]) for n in nodes}
        self.edges = {n["node"]: {m for m in n.get("edges", []) if m != n["node"]} for n in nodes}
        for a, b, _ in (doc or {}).get("dead", []):
            self.edges.get(a, set()).discard(b)
            self.edges.get(b, set()).discard(a)
        self.walk = {}
        for link in (doc or {}).get("links", []):
            a, b = link["a"], link["b"]
            if a in self.pos and b in self.pos:
                self.walk[(a, b)] = link
                if link.get("both"):
                    self.walk[(b, a)] = dict(link, legs=link.get("back") or reverse_legs(link["legs"]),
                                             cut_by=link.get("back_cut_by", link["cut_by"]))
        self.boxes, self.sealed = {}, set()
        for e in ents:
            if e.get("classname") in GATES and e.get("center") and e.get("size"):
                c, s = e["center"], e["size"]
                self.boxes[e["num"]] = ([c[i] - s[i] / 2 for i in range(3)], [c[i] + s[i] / 2 for i in range(3)])
                if sealed_door(e):
                    self.sealed.add(e["num"])       # never opens: always shut

    def nearest(self, p, among=None):
        pool = among if among is not None else self.pos
        return min(pool, key=lambda n: offgraph.game_metric(self.pos[n], p)) if pool else None

    def route(self, a, b, closed=()):
        closed = set(closed) | self.sealed
        start, goal = self.nearest(a), self.nearest(b)
        if start is None or goal is None:
            return None
        dist, prev, heap = {start: 0.0}, {}, [(0.0, start)]
        while heap:
            d, n = heapq.heappop(heap)
            if n == goal:
                out = [goal]
                while out[-1] != start:
                    out.append(prev[out[-1]])
                return out[::-1]
            if d > dist.get(n, 1e18):
                continue
            nexts = [(m, math.dist(self.pos[n], self.pos[m])) for m in self.edges.get(n, ())
                     if m in self.pos and not any(segment_hits_box(self.pos[n], self.pos[m], *self.boxes[g], pad=2)
                                                  for g in closed if g in self.boxes)]
            nexts += [(m, link["cost"]) for (x, m), link in self.walk.items()
                      if x == n and not closed & set(link["cut_by"])]
            for m, w in nexts:
                if d + w < dist.get(m, 1e18):
                    dist[m], prev[m] = d + w, n
                    heapq.heappush(heap, (d + w, m))
        return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("map", nargs="?")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--seconds", type=float, default=300.0, help="search budget per level")
    ap.add_argument("--dump", help="a bot_dump file (default: the newest for the map)")
    args = ap.parse_args()
    maps = CAMPAIGN if args.all else [args.map]
    if not maps or maps == [None]:
        ap.error("a map or --all")
    for m in maps:
        doc = build(m, args.seconds, None if args.all else args.dump)
        path = save(doc)
        print(f"{m}: {doc['nodes']} waypoints, {len(doc.get('dead', []))} dead links, {len(doc.get('climbs', []))} Force "
              f"jump links, pieces {doc['pieces_before']} "
              f"(walkable {doc.get('pieces_walkable', doc['pieces_before'])}) -> {doc['pieces_after']} "
              f"({doc['pieces_after_open']} with every door open), {len(doc['links'])} links of {doc['tried']} tried, "
              f"{doc['seconds']} s -> {path}", flush=True)


if __name__ == "__main__":
    main()
