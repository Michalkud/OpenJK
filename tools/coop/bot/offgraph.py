"""Walking where the level's waypoint graph does not reach (artus_mine's spawn bowl and the slope to the mine).

The game's bot walks straight to a goal only when Bot_ClearWalk passes (codeJK2/game/g_coop_bot.cpp): one box trace
from where it stands to the goal and floor under the line every 16 units. Otherwise it plans over the waypoint graph.
Here the supervisor plans a walk over the map's brushes (route-tools/bsp.py) itself and hands the bot short straight
legs, each one clear by that same rule, so the bot walks every leg straight.

- trace(): the engine's box trace against the map's brushes (CM_TraceThroughBrush, SURFACE_CLIP_EPSILON 0.125).
  Curved patches are not modelled: the supervisor watches the game's own verdict (goal.how "nav") for those.
- clear_walk(): Bot_ClearWalk, plus a climb limit (the trace says nothing about a slope too steep to walk up).
- Grid: a lazily filled 16-unit grid of standing spots per map (the player box dropped onto the floor) and A* over
  it; the cells and edges stay cached for the map, so a second plan costs little.
- legs(): the path cut into straight legs of up to 250 units, each one clear from the bot's real place.
"""
import heapq
import math
import time

PLAYER_MINS, PLAYER_MAXS = (-16, -16, -24), (16, 16, 40)    # the game's player box (g_client.cpp playerMins)
WALK_ROOM = 1                       # a straight check's box is this much wider each way: a line 16 from a jamb jams
                                    # in game; 1 refuses artus_detention's tram rows, 34 apart, which the game walks
WALK_MINS = (-16 - WALK_ROOM, -16 - WALK_ROOM, -6)    # Bot_ClearWalk: the player box with its bottom 18 up (steps)
WALK_MAXS = (16 + WALK_ROOM, 16 + WALK_ROOM, 40)
BOX_WALK_MINS, BOX_WALK_MAXS = (-16, -16, -6), (16, 16, 40)    # the game's own box, bottom 18 up
FOOT_MINS, FOOT_MAXS = (-12, -12, 0), (12, 12, 1)
SOLID = 0x11                        # JK2 CONTENTS_SOLID | CONTENTS_PLAYERCLIP (supervisor.PLAYER_SOLID)
WATER = 0x4 | 0x2 | 0x20000         # MASK_WATER: water, lava, slime count as floor for the probe
EPS = 0.125                         # SURFACE_CLIP_EPSILON
CLIMB = 18                          # the most the floor may rise from one 16-unit floor sample to the next
DROP = 64                           # the most a grid step may go down (the game's pit guard stops bigger falls)
LEG_MIN, LEG_MAX = 100, 250
BODY = 36                           # a leg passing this near the partner's origin hits its box (2 x 16, and room)
RISE_COST = 2.0                     # each unit climbed costs as much as 2 walked: the flat floor before a hump
AVOID_COST = 400                    # a cell on a leg the game would not walk: a detour, not a wall (it may pass)
JUMP_UP = 48                        # a jump (about 32) and the step-up on landing (18): onto a seat, up a 24 step
JUMP_COST = 64                      # a jump costs as much as 64 units walked
RAISES = range(8, 89, 8)            # how much higher a jump leg's goal is sent (Bot_ClearWalk's line clears the edge,
                                    # its floor probe, 96 down, still reaches the floor at the end)


def _brushes(world, lo, hi):
    """World brushes in the BSP leaves the box lo..hi touches."""
    leaves, todo = set(), [0]
    nodes, planes = world.nodes, world.planes
    while todo:
        node = todo.pop()
        if node < 0:
            leaves.add(-node - 1)
            continue
        a, b, c, d = planes[nodes[node][0]]
        near = a * (lo[0] if a > 0 else hi[0]) + b * (lo[1] if b > 0 else hi[1]) + c * (lo[2] if c > 0 else hi[2])
        if near - d >= 0:
            todo.append(nodes[node][1])
            continue
        far = a * (hi[0] if a > 0 else lo[0]) + b * (hi[1] if b > 0 else lo[1]) + c * (hi[2] if c > 0 else lo[2])
        if far - d < 0:
            todo.append(nodes[node][2])
        else:
            todo += [nodes[node][1], nodes[node][2]]
    out = set()
    for leaf in leaves:
        first, count = world.leafs[leaf][10], world.leafs[leaf][11]
        out.update(world.leafbrushes[first:first + count])
    return out


def _clip(planes, a, b, mins, maxs):
    """One brush against the box swept a->b: None (missed), 'start' (starts inside) or the enter fraction."""
    enter, leave, startout = -1.0, 1.0, False
    for nx, ny, nz, d in planes:
        dist = d - (nx * (maxs[0] if nx < 0 else mins[0]) + ny * (maxs[1] if ny < 0 else mins[1])
                    + nz * (maxs[2] if nz < 0 else mins[2]))
        d1 = nx * a[0] + ny * a[1] + nz * a[2] - dist
        d2 = nx * b[0] + ny * b[1] + nz * b[2] - dist
        if d1 > 0:
            startout = True
            if d2 >= EPS or d2 >= d1:
                return None
        if d1 <= 0 and d2 <= 0:
            continue
        if d1 > d2:
            f = (d1 - EPS) / (d1 - d2)
            if f > enter:
                enter = f
        else:
            f = (d1 + EPS) / (d1 - d2)
            if f < leave:
                leave = f
    if not startout:
        return "start"
    if enter < leave and enter > -1:
        return max(enter, 0.0)
    return None


def _bounds(world):
    """Every brush's box (from its axial planes, which every BSP brush has), worked out once per map."""
    cached = getattr(world, "offgraph_bounds", None)
    if cached is None:
        cached = []
        for _contents, planes in world.bplanes:
            lo, hi = [-1e9] * 3, [1e9] * 3
            for plane in planes:
                for i in range(3):
                    if plane[i] == 1 and plane[(i + 1) % 3] == 0 and plane[(i + 2) % 3] == 0:
                        hi[i] = min(hi[i], plane[3])
                    elif plane[i] == -1 and plane[(i + 1) % 3] == 0 and plane[(i + 2) % 3] == 0:
                        lo[i] = max(lo[i], -plane[3])
            cached.append((lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]))
        world.offgraph_bounds = cached
    return cached


def trace(world, a, b, mins=PLAYER_MINS, maxs=PLAYER_MAXS, mask=SOLID, movers=()):
    """(fraction, startsolid) of the box mins..maxs swept from a to b through the map's brushes and the movers'
    ((model number, offset) as supervisor.solid_movers gives them)."""
    lo = [min(a[i], b[i]) + mins[i] - 1 for i in range(3)]
    hi = [max(a[i], b[i]) + maxs[i] + 1 for i in range(3)]
    fraction, start = 1.0, False
    groups = [(_brushes(world, lo, hi), (0, 0, 0))]
    for model, offset in movers:
        m = world.models[model]
        ox, oy, oz = offset
        if (m[0] + ox > hi[0] or m[3] + ox < lo[0] or m[1] + oy > hi[1] or m[4] + oy < lo[1]
                or m[2] + oz > hi[2] or m[5] + oz < lo[2]):
            continue        # nowhere near this trace
        groups.append((range(m[8], m[8] + m[9]), offset))
    bounds = _bounds(world)
    for brushes, off in groups:
        la = (a[0] - off[0], a[1] - off[1], a[2] - off[2])
        lb = (b[0] - off[0], b[1] - off[1], b[2] - off[2])
        x0, y0, z0 = lo[0] - off[0], lo[1] - off[1], lo[2] - off[2]
        x1, y1, z1 = hi[0] - off[0], hi[1] - off[1], hi[2] - off[2]
        for brush in brushes:
            bx0, by0, bz0, bx1, by1, bz1 = bounds[brush]
            if bx0 > x1 or bx1 < x0 or by0 > y1 or by1 < y0 or bz0 > z1 or bz1 < z0:
                continue        # the brush's box is nowhere near the swept box
            contents, planes = world.bplanes[brush]
            if not contents & mask or not planes:
                continue
            hit = _clip(planes, la, lb, mins, maxs)
            if hit == "start":
                start = True
            elif hit is not None and hit < fraction:
                fraction = hit
    return fraction, start


def stand(world, x, y, z, drop, movers=()):
    """The origin z of the player box dropped from (x, y, z) onto the floor within `drop` units; None when the box
    starts in a brush or meets no floor."""
    fraction, start = trace(world, (x, y, z), (x, y, z - drop), movers=movers)
    if start or fraction >= 1:
        return None
    return z - drop * fraction


def floor_under(world, p, movers=()):
    """The floor height under the footprint at p within 96 units (Bot_ClearWalk's probe); None when there is none."""
    fraction, start = trace(world, p, (p[0], p[1], p[2] - 96), FOOT_MINS, FOOT_MAXS, SOLID | WATER, movers)
    if start:
        return p[2]
    return None if fraction >= 1 else p[2] - 96 * fraction


def _floors(world, a, b, movers=(), partner=None, room=False):
    """Bot_ClearWalk from a to b (player origins): the box, its bottom 18 up, moves the whole way (98 %), and there
    is floor under the line every 16 units and at the end. The floor heights found, or None when it fails (or the
    line passes through the partner's box, an origin)."""
    fraction, start = trace(world, a, b, BOX_WALK_MINS, BOX_WALK_MAXS, SOLID, movers)
    if start or fraction < 0.98:
        return None
    flat = math.dist(a[:2], b[:2])
    if room and WALK_ROOM and flat > 1:
        # a leg the bot walks straight: WALK_ROOM to spare once off the start (where the bot already stands, as close
        # to a wall as it may be); the grid's walks between neighbours take the game's own box
        k = min(16.0, flat / 2) / flat
        a2 = tuple(a[i] + (b[i] - a[i]) * k for i in range(3))
        fraction, start = trace(world, a2, b, WALK_MINS, WALK_MAXS, SOLID, movers)
        if start or fraction < 0.98:
            return None
    if partner is not None and body_in_way(a, b, partner):
        return None
    n = min(128, max(1, math.ceil(math.dist(a[:2], b[:2]) / 16)))
    floors = []
    for k in range(1, n + 1):
        at = (a[0] + (b[0] - a[0]) * k / n, a[1] + (b[1] - a[1]) * k / n, a[2] + (b[2] - a[2]) * k / n)
        floor = floor_under(world, at, movers)
        if floor is None:
            return None
        floors.append(floor)
    return floors


def _climbs(a, b, floors, jump):
    """No rise steeper than CLIMB per 16 units along the floor (the trace lets a slope no player walks up pass); with
    `jump` one rise of up to JUMP_UP."""
    step = max(1.0, math.dist(a[:2], b[:2]) / max(1, len(floors)) / 16)
    last, jumped = a[2] - 24, False
    for floor in floors:
        if floor - last > CLIMB * step:
            if not jump or jumped or floor - last > JUMP_UP:
                return False
            jumped = True
        last = floor
    return True


def clear_walk(world, a, b, movers=(), partner=None, room=False):
    """Bot_ClearWalk from a to b, and a floor a player walks up (_floors, _climbs). room: a straight leg the bot
    walks, with WALK_ROOM to spare beside the box."""
    floors = _floors(world, a, b, movers, partner, room)
    # and the end no higher than a walk climbs over the distance (the foot probe misses a 16-wide box's last units
    # on a ledge: kejim_base's claw top, 48 up in 16, is a jump)
    return floors is not None and _climbs(a, b, floors, False) and \
        b[2] - a[2] <= CLIMB * max(1.0, math.dist(a[:2], b[:2]) / 16) + 1


def jump_walk(world, a, b, movers=(), partner=None, room=False):
    """A leg with one jump on it (a seat, a 24-unit step), which Bot_ClearWalk refuses as it is: the least height
    (RAISES) the goal b is sent higher so that it passes, with the floor climbing one jump at most, or None. The
    bot walks it straight, and the supervisor taps jump where it stalls."""
    if b[2] - a[2] > JUMP_UP + 8:
        return None
    for h in RAISES:
        floors = _floors(world, a, (b[0], b[1], b[2] + h), movers, partner, room)
        if floors is not None and floors[-1] <= b[2] - 4 and _climbs(a, b, floors, True):
            return h
    return None


def body_in_way(a, b, other, room=BODY):
    """True when the segment a->b passes within `room` units (flat) of the origin `other` at about the same height,
    ahead of a."""
    if abs(other[2] - (a[2] + b[2]) / 2) > 64 + abs(a[2] - b[2]) / 2:
        return False
    dx, dy = b[0] - a[0], b[1] - a[1]
    length = dx * dx + dy * dy
    ahead = (other[0] - a[0]) * dx + (other[1] - a[1]) * dy
    if ahead <= 0:
        return False        # behind the start (both spawned in artus_detention's tram slot): walking away from it
    t = 0.0 if not length else min(1.0, ahead / length)
    return math.dist((a[0] + dx * t, a[1] + dy * t), other[:2]) < room


class Grid:
    """Standing spots on a 16-unit grid and the walks between neighbours, filled in as plans ask, kept per map (and
    per set of movers where they stand: a tram, a lift)."""

    NUDGES = ((0, 0), (8, 0), (-8, 0), (0, 8), (0, -8))
    STEPS = ((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (1, -1), (-1, 1), (-1, -1),
             (2, 0), (-2, 0), (0, 2), (0, -2), (2, 2), (2, -2), (-2, 2), (-2, -2))   # 32 units: steps, lips

    def __init__(self, world, cell=16, movers=()):
        self.world, self.cell, self.movers = world, cell, tuple(movers)
        self.near = self.movers     # the movers by the current plan's area (path())
        self.spots = {}         # (ix, iy, height key) -> the standing origin (x, y, z) for that cell, or None
        self.edges = {}         # (spot, spot) -> None (no walk), 0 (a walk) or the raise of a jump leg
        self.failed = {}        # (start key, goal key) -> why: plans that found nothing are not searched again
        self.avoid_cells = {}   # (ix, iy) -> extra cost: on a leg the game did not walk (a patch, a slope)

    def avoid(self, a, b, skip=32):
        """The cells along the leg a->b (past the first `skip` units, where the bot stands) cost AVOID_COST more."""
        flat = math.dist(a[:2], b[:2])
        for k in range(0, int(flat) + 1, 8):
            if k < skip:
                continue
            x, y = a[0] + (b[0] - a[0]) * k / (flat or 1), a[1] + (b[1] - a[1]) * k / (flat or 1)
            cell = (round(x / self.cell), round(y / self.cell))
            self.avoid_cells[cell] = AVOID_COST

    def spot(self, ix, iy, z):
        """The standing origin in grid cell (ix, iy) reached from origin height z: the box dropped from up to
        JUMP_UP above (a low ceiling: from lower), DROP below at most; at the cell's corner point or, where the box
        does not fit there (a tram's seat rows, 34 units apart), up to 8 units beside it."""
        key = (ix, iy, round(z / 8))
        if key not in self.spots:
            found = None
            for dx, dy in self.NUDGES:
                x, y = ix * self.cell + dx, iy * self.cell + dy
                for up in (JUMP_UP + 4, 20, 4):
                    got = stand(self.world, x, y, z + up, up + DROP + 8, self.near)
                    if got is not None:
                        if got >= z - DROP:
                            found = (x, y, round(got + 0.5, 1))
                        break
                if found:
                    break
            self.spots[key] = found
        return self.spots[key]

    def edge(self, a, b):
        key = (a, b)
        if key not in self.edges:
            if clear_walk(self.world, a, b, self.near):
                self.edges[key] = 0
            elif abs(b[2] - a[2]) <= JUMP_UP:     # a step, a seat, a lip at a drop: a jump leg?
                self.edges[key] = jump_walk(self.world, a, b, self.near)
            else:
                self.edges[key] = None
        return self.edges[key]

    def snap(self, p):
        """The grid spot nearest to the origin p that a straight walk (or a jump) from p reaches; None when there is
        none near."""
        ix0, iy0 = round(p[0] / self.cell), round(p[1] / self.cell)
        best = None
        for dx in range(-3, 4):
            for dy in range(-3, 4):
                s = self.spot(ix0 + dx, iy0 + dy, p[2])
                if s is None:
                    continue
                d = math.dist(s, p)
                if (best is None or d < best[0]) and (d < 4 or clear_walk(self.world, tuple(p), s, self.near)
                                                      or jump_walk(self.world, tuple(p), s, self.near)):
                    best = (d, s, (ix0 + dx, iy0 + dy))
        return (best[1], best[2]) if best else (None, None)

    def path(self, a, b, seconds=4.0, limit=40000, margin=800, weight=2.0):
        """A* from origin a to origin b over the grid: the spots in order (a and b first and last), or (None, why).
        Bounded by `seconds` and `limit` expansions; a failure is remembered for the pair's cells. The heuristic is
        weighted (`weight`): a walk a little longer than the shortest, found searching far fewer spots across open
        ground; the legs straighten it again."""
        fail_key = (round(a[0] / 64), round(a[1] / 64), round(a[2] / 64), round(b[0] / 64), round(b[1] / 64),
                    round(b[2] / 64))
        if fail_key in self.failed:
            return None, self.failed[fail_key] + " (remembered)"
        lo = [min(a[i], b[i]) - margin for i in range(2)]
        hi = [max(a[i], b[i]) + margin for i in range(2)]
        models = self.world.models
        self.near = tuple((n, o) for n, o in self.movers
                          if models[n][0] + o[0] <= hi[0] + 64 and models[n][3] + o[0] >= lo[0] - 64
                          and models[n][1] + o[1] <= hi[1] + 64 and models[n][4] + o[1] >= lo[1] - 64)
        (start, scell), (goal, gcell) = self.snap(a), self.snap(b)
        if start is None or goal is None:
            why = f"no standing spot by the {'start' if start is None else 'goal'}"
            self.failed[fail_key] = why
            return None, why
        sk = scell + (round(start[2] / 16),)
        best, prev, spots = {sk: 0.0}, {}, {sk: start}
        queue = [(weight * math.dist(start, goal), 0.0, sk)]
        began, n = time.time(), 0
        while queue:
            _, d, k = heapq.heappop(queue)
            if d > best.get(k, 1e18):
                continue
            here = spots[k]
            if k[:2] == gcell and abs(here[2] - goal[2]) < 32:
                out = [here]
                while k in prev:
                    k = prev[k]
                    out.append(spots[k])
                out.reverse()
                body = out[:-1] if math.dist(out[0], a) > 4 else out[1:-1]    # the start spot too: it may be a jump
                return [tuple(a)] + body + [goal] + ([tuple(b)] if math.dist(goal, b) > 4 else []), round(d)
            n += 1
            if n > limit or (n % 200 == 0 and time.time() - began > seconds):
                why = f"no walk found within {limit if n > limit else f'{seconds:g} s'} ({n} spots searched)"
                self.failed[fail_key] = why
                return None, why
            for dx, dy in self.STEPS:
                nx, ny = k[0] + dx, k[1] + dy
                if not (lo[0] <= nx * self.cell <= hi[0] and lo[1] <= ny * self.cell <= hi[1]):
                    continue
                there = self.spot(nx, ny, here[2])
                if there is None:
                    continue
                if max(abs(dx), abs(dy)) == 2 and abs(there[2] - here[2]) <= 12:
                    continue        # the long step only up or down (a run-up to a step, over a lip): not on the flat
                raise_by = self.edge(here, there)
                if raise_by is None:
                    continue
                nk = (nx, ny, round(there[2] / 16))
                nd = (d + math.dist(here, there) + RISE_COST * max(0.0, there[2] - here[2])
                      + (JUMP_COST if raise_by else 0) + self.avoid_cells.get((nx, ny), 0))
                if nd < best.get(nk, 1e18):
                    best[nk], prev[nk], spots[nk] = nd, k, there
                    heapq.heappush(queue, (nd + weight * math.dist(there, goal), nd, nk))
        why = f"no walk ({n} spots searched)"
        self.failed[fail_key] = why
        return None, why


def next_leg(world, here, path, at, partner=None, movers=(), longest=LEG_MAX):
    """The next leg from the bot's place `here` along `path` (spots), whose index `at` is the first one not passed
    yet: (index, point, raise). The furthest spot up to `longest` units away that clear_walk reaches from here (not
    through the partner, not ending within BODY of it), raise 0; else the furthest within 96 units a jump leg reaches
    (jump_walk: the goal is sent `raise` higher). None when neither is there."""
    if at >= len(path):
        return None
    far = None
    for i in range(at, len(path)):
        if math.dist(here, path[i]) > longest:
            break
        far = i
    if far is None:
        far = at

    stacked = partner is not None and math.dist(here, partner) < 16   # one spawn spot for both: one has to go

    def free(p):
        return (partner is None or stacked or math.dist(p[:2], partner[:2]) >= BODY + 4
                or abs(p[2] - partner[2]) >= 64)
    for i in range(far, at - 1, -1):
        p = path[i]
        if free(p) and (math.dist(here, p) < 4 or clear_walk(world, here, p, movers, partner, room=True)):
            return i, p, 0
    for i in range(far, at - 1, -1):
        p = path[i]
        if free(p) and math.dist(here, p) <= 96:
            h = jump_walk(world, here, p, movers, partner, room=True)
            if h:
                return i, p, h
    return None


def cut_legs(world, path, movers=()):
    """The legs a bot standing at the path's start walks (no partner): (point, raise) in order."""
    out, here, at = [], path[0], 1
    while at < len(path):
        leg = next_leg(world, here, path, at, movers=movers)
        i, p, h = leg if leg else (at, path[at], 0)       # the grid's own edge
        out.append((p, h))
        here, at = p, i + 1
    return out


def game_metric(node_origin, p):
    """Bot_NearestNode's measure: squared distance, a height difference counted 10 times (a node on another floor
    is not near)."""
    return math.dist(node_origin, p) ** 2 + 9 * (node_origin[2] - p[2]) ** 2


def off_graph(world, nodes, floored, p, reach=900):
    """Why the player origin p is off the waypoint graph (a text), or None. nodes: [(id, origin)]; floored: the
    origins (tuples) with floor under them (Supervisor.grounded). Off: the nearest waypoint with floor is more than
    `reach` units away (Bot_NearestNode takes a clear one only within 900), or the nearest waypoint has no floor and
    no waypoint with floor within `reach` is a clear walk from p (artus_mine: waypoint 187 in mid-air). kejim_post's
    route goals 300-820 units from a waypoint walk fine today, so `reach` is not 300."""
    if not nodes:
        return None
    standing = [n for n in nodes if tuple(n[1]) in floored]
    if not standing:
        return None
    best = min(standing, key=lambda n: game_metric(n[1], p))
    gap = math.dist(best[1], p)
    if gap > reach:
        return f"the nearest waypoint with floor ({best[0]}) is {round(gap)} units away"
    nearest = min(nodes, key=lambda n: game_metric(n[1], p))
    if tuple(nearest[1]) not in floored:
        near = sorted((n for n in standing if math.dist(n[1], p) <= reach), key=lambda n: game_metric(n[1], p))
        if not any(clear_walk(world, tuple(p), tuple(n[1])) for n in near[:12]):
            return (f"the nearest waypoint ({nearest[0]}) has no floor and no waypoint with floor within {reach} "
                    f"is a straight walk away")
    return None


def start_off(world, nodes, floored, p, movers=(), gap=300, reach=900):
    """Why a level's start p (the spawn: artus_detention's tram) is off the graph, or None: more than `gap` units from
    every waypoint with floor and none within `reach` a clear walk away (the game then has no waypoint to start
    from). Only for a bot's first walk on a level: kejim_post's route walks from places the graph took the bots to
    (lifts, the pedestal) look the same and walk fine."""
    if not any(tuple(n[1]) in floored for n in nodes) or not far_from_floor(nodes, floored, p, gap):
        return None         # no waypoints with floor at all: nothing to be off
    near = sorted((n for n in nodes if tuple(n[1]) in floored and math.dist(n[1], p) <= reach),
                  key=lambda n: game_metric(n[1], p))
    if any(clear_walk(world, tuple(p), tuple(n[1]), movers) for n in near[:12]):
        return None
    return f"the start is {gap}+ units from every waypoint with floor and none within {reach} is a straight walk away"


def far_from_floor(nodes, floored, p, gap=300):
    """True when no waypoint with floor is within `gap` units of p (a stuck bot with nothing in its way there is
    off the graph)."""
    return not any(math.dist(n[1], p) <= gap for n in nodes if tuple(n[1]) in floored)
