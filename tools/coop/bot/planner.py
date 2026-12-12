"""The level planner: a local Qwen (planner_service.py on :8780) picks what a bot pair tries next when a level task
stalls. Off by default (supervisor.py --planner or BOT_PLANNER=1); with it off nothing here runs.

When it is asked (at most once every 30 s per pair; the bots keep running while it thinks):
  - a route step failed (Planner.after_step), the step is then run once more after the action;
  - a walk is about to take its shortcut, after unstick's local moves (Planner.before_shortcut);
  - no task progress for 60 s while both bots are alive and out of cutscenes (Planner.tick).

What it sees (build_prompt, a few thousand tokens): the level's tasks (tools/bot/tasks/<map>.json, progress from the
live "tasks" block; without a task list the route step is the task), the stalling task and its past attempts, both
bots' state, the last supervisor events, the walkthrough (tools/bot/tasks/walkthrough/<map>.md), and the actionable
entities within 1500 units from a fresh bot_dump, with what opens a blocking door (door_chain).

What it answers (one JSON object after 2-4 spoken sentences, which stream into live.json as "thinking"):
  goto <#ent | x y z>, use <#ent>, ride <#mover>, wait <seconds | objective N | door N>, swap, skip_task,
  needs_person. validate() checks the entity (number and class), that the spot is standable (route-tools/bsp.py),
  and that nothing is a teleport, noclip or cheat. An invalid answer is asked again once with the error; then the
  supervisor goes on as it would without the planner.

The executor sends only bot_goto, bot_look, bot_tap, bot_ride and bot_stop, and walks with go(allow_shortcut=False).
Memory: bot-state/planner/<map>.json, {key: {"actions": {sig: {"ok", "fail", "answer"}}, "history": [...]}}, key
"<task>|<situation>"; an action that worked there before is tried first, without asking the model.
"""
import json
import math
import os
import re
import threading
import time
import urllib.request

from common import LIVE, ROOT, STATE_DIR, journal, locked, now, read_json

URL = os.environ.get("BOT_PLANNER_URL", "http://127.0.0.1:8780")
MODEL = os.environ.get("BOT_PLANNER_MODEL", "mlx-community/Qwen3.5-9B-MLX-4bit")   # the name if the service does not say
TASKS_DIR = f"{os.path.dirname(os.path.abspath(__file__))}/tasks"
MEMORY_DIR = f"{STATE_DIR}/planner"
GAP = 30                # seconds between two requests of one pair
STALL = 60              # seconds without task progress (bots alive, no cutscene) before it is asked
NEAR = 1500             # entities this close to a bot or the task are shown
MAX_ENTS = 40
OUTCOME_WAIT = 60       # a stall decision worked when the task moves on within this
ASK_TIMEOUT = 240       # seconds for one model answer
PROMPT_CHARS = 14000    # about 3500 tokens
HISTORY = 50
CHAIN = 3               # decisions in a row for one blocked walk
ACTIONS = ("goto", "use", "ride", "fire", "wait", "swap", "do_task_first", "skip_task", "needs_person")
BREAKABLE = {"func_glass": "breakable glass", "func_breakable": "breakable"}    # brushes: walls for the reach
FIREABLE = dict(BREAKABLE, misc_exploding_crate="exploding crate", misc_model_breakable="breakable object")
SKIP_AFTER = 2          # failed actions on a task (this run) before skip_task is allowed
BLOCKING = (6, 7, 8, 9)   # door verdicts no walk or press at the door gets through (DOOR_WORDS)
ALLOWED_COMMANDS = ("bot_goto", "bot_look", "bot_tap", "bot_ride", "bot_stop", "bot_fight")
FORBIDDEN = re.compile(r"setviewpos|noclip|\bgod\b|\bgive\b|teleport|coop_skiplevel|devmap|notarget|\bkill\b"
                       r"|\buse\s+[a-z_]\w*\s*$|bot_link|\bmap\b\s+\w", re.I)
DOOR_WORDS = ["open", "moving", "closed: opens when you walk up", "closed: opens with the use key",
              "closed: opens when shot", "closed: opens with Force push or pull", "locked: needs a key",
              "locked: something else unlocks it", "switched off: a script turns it on",
              "closed: a switch, trigger or script elsewhere opens it", "closed: a use switch by it opens it"]
PHYSICAL = ("func_usable", "func_button", "func_glass", "misc_security_panel", "trigger_multiple", "trigger_once", "trigger_use",
            "misc_panel_turret", "misc_turret", "func_breakable", "misc_model_breakable")
LOGIC = ("target_relay", "target_delay", "target_scriptrunner", "target_activate", "target_deactivate",
         "target_counter", "trigger_relay", "target_random")


def enabled(args=None):
    return bool(getattr(args, "planner", False)) or os.environ.get("BOT_PLANNER") == "1"


# ------------------------------------------------------------------ small pure helpers

def _p(point):
    return " ".join(str(int(round(c))) for c in (point or [0, 0, 0])[:3])


def ent_point(ent):
    """Where an entity is: a brush entity's centre, a point entity's origin (its centre is 0 0 0)."""
    center = ent.get("center") or [0, 0, 0]
    if any(center) and any(ent.get("size") or [0]):
        return list(center)
    return list(ent.get("origin") or center)


def is_mover(ent):
    return ent.get("eType") == 4 and ent.get("classname") not in ("func_rotating", "func_pendulum")


def parse_dump(lines):
    ents = []
    for line in lines:
        if line.startswith('{"num"'):
            try:
                ents.append(json.loads(line))
            except ValueError:
                pass
    return ents


def intact(ent):
    """A breakable brush still standing: solid (a broken one is freed or loses its contents)."""
    return bool((ent.get("contents") or 0) & 1) and bool(ent.get("size")) and any(ent["size"])


def breakables(ents):
    """{num: "breakable glass #N" | "breakable #N"} of the intact breakable brushes of a dump."""
    return {e["num"]: f"{BREAKABLE[e['classname']]} #{e['num']}" for e in ents
            if e.get("classname") in BREAKABLE and intact(e)}


def barriers(ents):
    """{num: "barrier #N 'name'"} of the solid func_usable brushes (force fields a switch turns off): a wall for the
    reach while they stand; a small switch on a wall is solid too, but no waypoint link runs through one."""
    return {e["num"]: f"barrier #{e['num']}" + (f" '{e['targetname']}'" if e.get("targetname") else "") for e in ents
            if e.get("classname") == "func_usable" and intact(e)}


def door_chain(ents, door_num, depth=4):
    """What opens a door: the physical entities (switches, panels, triggers, NPCs) whose target leads to it, back
    through relays and script runners. [(ent, "how")]; [] for an unnamed door."""
    by_num = {e["num"]: e for e in ents}
    door = by_num.get(door_num)
    if not door or not door.get("targetname"):
        return []
    found, seen = [], set()

    def back(name, path, left):
        if left <= 0 or name in seen:
            return
        seen.add(name)
        for e in ents:
            if name not in (e.get("target"), e.get("target2")) or e["num"] == door_num:
                continue
            how = f"{e['classname']} #{e['num']}" + (f" '{e['targetname']}'" if e.get("targetname") else "")
            if e["classname"] in LOGIC or (e["classname"].startswith("target_") and e.get("targetname")):
                if e.get("targetname"):
                    back(e["targetname"], [how] + path, left - 1)
            else:
                found.append((e, " -> ".join([how] + path)))
    back(door["targetname"], [f"door #{door_num}"], depth)
    return found


def actionable(ents, centres, doors=None, chain_nums=(), radius=NEAR, limit=MAX_ENTS):
    """The entities a bot could act on near the bots and the task: doors (with the bots' verdicts), switches, panels,
    use triggers, movers, living NPCs, key items. [{num, class, targetname, target, at, dist, verdict?, note?}]."""
    doors = doors or {}
    out = []
    for e in ents:
        cls = e.get("classname") or ""
        if cls in ("player", "worldspawn", "noclass", "path_corner", "info_notnull", "NPC_goal"):
            continue
        pick = (cls.startswith("func_door") or cls in PHYSICAL or is_mover(e) or e["num"] in chain_nums
                or (cls.startswith("NPC") and e.get("health", 0) > 0)
                or (cls.startswith("item_") and ("key" in cls or "goodie" in cls or "security" in cls)))
        if cls.startswith("trigger_") and not (e.get("spawnflags", 0) & 4) and e["num"] not in chain_nums:
            pick = False        # a walk-in trigger is not something to act on, unless it opens the door in the way
        if cls in ("misc_model_breakable", "misc_exploding_crate"):
            pick = e["num"] in chain_nums or intact(e)       # one standing that can be shot
        if not pick:
            continue
        at = ent_point(e)
        if not any(at):
            continue
        gap = min(math.dist(at, c) for c in centres) if centres else 0
        if gap > radius and e["num"] not in chain_nums:
            continue
        item = {"num": e["num"], "class": cls, "targetname": e.get("targetname") or "", "target": e.get("target") or "",
                "at": [round(c) for c in at], "dist": round(gap)}
        if e["num"] in doors:
            item["verdict"] = doors[e["num"]]
        if cls in FIREABLE and intact(e):
            item["note"] = "intact: fire at it to break it"
        if cls.startswith("NPC"):
            item["note"] = f"{e.get('npcType') or ''} alive" + (f", carries key '{e['message']}' (drops it when killed)"
                                                                  if e.get("message") else "")
        if e["num"] in chain_nums:
            item["note"] = (item.get("note", "") + " opens the blocking door").strip()
        out.append(item)
    out.sort(key=lambda i: (0 if "opens the blocking door" in i.get("note", "") else 1, i["dist"]))
    return out[:limit]


def walkthrough_lines(mapname, base=None, limit=26):
    base = base or TASKS_DIR
    try:
        text = open(f"{base}/walkthrough/{mapname}.md").read()
    except OSError:
        return []
    lines = []
    for line in text.split("\n"):
        line = line.strip()
        if line.lower().startswith("## sources"):
            break
        if line and not line.startswith("#") and not line.startswith("- http"):
            lines.append(line[:220])
    return lines[:limit]


def load_tasks(mapname, base=None):
    data = read_json(f"{base or TASKS_DIR}/{mapname}.json")
    return data.get("tasks") if isinstance(data, dict) and isinstance(data.get("tasks"), list) else None


def spoken(text, limit=700):
    """The model's reasoning as plain spoken English: no JSON, no brackets, coordinates left out, numbers rounded."""
    text = text.split("{")[0]
    text = re.sub(r"(?i)^\s*(thinking|reasoning)\s*:\s*", "", text)
    text = re.sub(r"\(?\s*-?\d+(\.\d+)?[ ,]+-?\d+(\.\d+)?([ ,]+-?\d+(\.\d+)?)?\s*\)?", " that spot ", text)
    text = re.sub(r"#(\d+)", r"entity \1", text)
    text = re.sub(r"(\d+)\.\d+", r"\1", text)
    text = re.sub(r"[\[\]{}()\"`*_<>|\\]", " ", text)
    text = re.sub(r"\s+", " ", text).strip()
    text = re.sub(r"(that spot\s*){2,}", "that spot ", text)
    if len(text) > limit:
        cut = text[:limit].rfind(". ")
        text = text[:cut + 1] if cut > 80 else text[:limit]
    return text


def parse_answer(text):
    """(thinking, answer dict) from the model's text, or (thinking, None, error)."""
    thinking = spoken(text)
    starts = [m.start() for m in re.finditer(r"\{", text)]
    for start in reversed(starts):
        end = text.find("}", start)
        while end != -1:
            try:
                answer = json.loads(text[start:end + 1])
                if isinstance(answer, dict):
                    return thinking, answer, None
            except ValueError:
                pass
            end = text.find("}", end + 1)
    return thinking, None, "no JSON object in the answer"


def clear_line(world, a, b, stop=12, step=4):
    """No map brush between a and b (the last `stop` units before b not checked: b is the thing itself)."""
    length = math.dist(a, b)
    n = int(max(0, length - stop) / step)
    for i in range(1, n + 1):
        t = i * step / length
        if world.solid((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t)):
            return False
    return True


# ------------------------------------------------------------------ reachability on the waypoint graph

def parse_graph(lines):
    """The waypoint lines of a bot_dump: [{"node", "origin", "edges"}]."""
    graph = []
    for line in lines:
        if line.startswith('{"node"'):
            try:
                graph.append(json.loads(line))
            except ValueError:
                pass
    return graph


def segment_hits_box(a, b, mins, maxs):
    """True when the segment a->b passes through the box (the slab test; as supervisor.segment_hits_box)."""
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


def door_links(graph, center, size, margin=2):
    """The waypoint links (from, to) through a door's box (as supervisor.door_links)."""
    mins = [c - s / 2 - margin for c, s in zip(center, size)]
    maxs = [c + s / 2 + margin for c, s in zip(center, size)]
    nodes = {n["node"]: n for n in graph}
    return [(n["node"], o) for n in graph for o in n.get("edges", [])
            if o != n["node"] and o in nodes and segment_hits_box(n["origin"], nodes[o]["origin"], mins, maxs)]


def graph_reach(graph, starts, cut=()):
    """The waypoints the links lead to from the start waypoints, without the cut links (as supervisor.reach)."""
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


def near_nodes(graph, point, world=None, limit=256, tries=4, keep=3):
    """The waypoints a point belongs to, nearest first: up to `keep` of the `tries` nearest within `limit` units with
    a clear line to it (when the world is known). A door's place has one on each side."""
    if not graph or not is_point(point):
        return []
    out = []
    for n in sorted(graph, key=lambda n: math.dist(n["origin"], point))[:tries]:
        if math.dist(n["origin"], point) > limit:
            break
        if world is None or clear_line(world, n["origin"], point, stop=24, step=8):
            out.append(n["node"])
    return out[:keep]


def nearest_node(graph, point, world=None, limit=256, tries=4):
    """The nearest of near_nodes, or None."""
    found = near_nodes(graph, point, world, limit, tries, keep=1)
    return found[0] if found else None


def is_point(value):
    return (isinstance(value, (list, tuple)) and len(value) == 3
            and all(isinstance(c, (int, float)) and not isinstance(c, bool) for c in value))


def reach_table(graph, door_ents, blocking, starts, targets, world=None, cache=None):
    """Whether each target is reachable on foot now from each bot, on the waypoint graph with the blocking doors'
    (and intact breakables') links cut. blocking: door numbers, or {num: "breakable glass #N", ...}. starts
    {bot: waypoint}, targets {key: point}. {key: {bot: "yes" | "no (behind door #N)" | "no (behind breakable glass #N)"
    | "no (behind locked doors)" | "unknown"}}. cache: point -> waypoint, kept per map."""
    cache = {} if cache is None else cache
    labels = dict(blocking) if isinstance(blocking, dict) else {num: f"door #{num}" for num in blocking}
    links, boxes = {}, []
    for num in blocking:
        ent = door_ents.get(num) or {}
        if ent.get("size") and any(ent["size"]):
            center, size = ent.get("center") or [0, 0, 0], ent["size"]
            boxes.append(([c - s / 2 - 2 for c, s in zip(center, size)], [c + s / 2 + 2 for c, s in zip(center, size)]))
            found = door_links(graph, center, size)
            if found:
                links[num] = set(found)
    origins = {n["node"]: n["origin"] for n in graph}
    cut = set().union(*links.values()) if links else set()
    bots = {}
    for bot, start in starts.items():
        if start is None:
            continue
        closed = graph_reach(graph, [start], cut)
        opened = graph_reach(graph, [start])
        alone = {num: graph_reach(graph, [start], cut - own) for num, own in links.items()}
        bots[bot] = (closed, opened, alone)
    out = {}
    for key, point in targets.items():
        spot = tuple(round(c) for c in point) if is_point(point) else None
        if spot not in cache:
            cache[spot] = near_nodes(graph, point, world) if spot else []
        # a waypoint across a closed door, a force field or whole glass from the place is not where it is reached
        walls = [(lo, hi) for lo, hi in boxes if not all(lo[i] <= point[i] <= hi[i] for i in range(3))] if spot else []
        nodes = [n for n in cache[spot] if not any(segment_hits_box(origins[n], point, lo, hi) for lo, hi in walls)]
        row = {}
        for bot, (closed, opened, alone) in bots.items():
            node = next((n for n in nodes if n in opened), None)
            if node is None:
                row[bot] = "unknown"
            elif any(n in closed for n in nodes):
                row[bot] = "yes"
            else:
                doors = sorted(num for num, seen in alone.items() if node in seen)
                row[bot] = (f"no (behind {' or '.join(labels[d] for d in doors)})" if doors
                            else "no (behind locked doors)")
        out[key] = row
    return out


def best_reach(rows):
    """One bot's reach over several places of one task (a lift's two stops): yes when any is; else the first no;
    else unknown."""
    out = {}
    for bot in {b for row in rows for b in row}:
        seen = [row[bot] for row in rows if bot in row]
        out[bot] = "yes" if "yes" in seen else next((w for w in seen if w != "unknown"), "unknown")
    return out


def solid_movers(world, ents, mask=0x11):
    """(model number, offset) of the solid brush entities (doors, lifts) where they stand now; as
    supervisor.solid_movers, for offgraph.Grid."""
    out = []
    for ent in ents:
        model = str(ent.get("model") or "")
        if not model.startswith("*") or not model[1:].isdigit() or not (ent.get("contents", 0) & mask):
            continue
        n = int(model[1:])
        if 0 < n < len(world.models) and ent.get("center"):
            mins, maxs = world.models[n][0:3], world.models[n][3:6]
            out.append((n, [ent["center"][i] - (mins[i] + maxs[i]) / 2 for i in range(3)]))
    return out


def reach_words(row):
    """One bot's or both bots' reach as a few words: "yes", "no (behind door #293)", "host yes, guest no (...)";
    "" when nothing is known."""
    row = {b: v for b, v in (row or {}).items() if v != "unknown"}
    if not row:
        return ""
    if len(set(row.values())) == 1:
        return next(iter(row.values()))
    return ", ".join(f"{b} {v}" for b, v in sorted(row.items()))


def stand_spot(world, point, near=None, rings=(0, 40, 72, 104, 140), below=96, above=64, sight=True):
    """A standable player origin at or around `point` (route-tools/bsp.py stand), None when there is none: its floor
    at most about a step below the thing (no floor of the storey under it), the thing in plain sight from it (not
    behind a wall), the ring nearest the thing first, then the one nearest `near` (the acting bot)."""
    if world is None:
        return None
    x, y, z = point[:3]
    found = []
    for ring, r in enumerate(rings):
        steps = 1 if r == 0 else 8
        for k in range(steps):
            a = 2 * math.pi * k / steps
            px, py = x + r * math.cos(a), y + r * math.sin(a)
            for lift in (32, 72):
                try:
                    st = world.stand(px, py, z + lift, maxdrop=lift + below)
                except Exception:
                    st = None
                if st is None or not z - below <= st <= z + above:
                    continue
                spot = [round(px), round(py), round(st)]
                try:
                    seen = not sight or r == 0 or clear_line(world, [spot[0], spot[1], spot[2] + 16], point)
                except Exception:
                    seen = True
                if seen:
                    found.append((ring, math.dist(spot, near) if near else 0, spot))
                break
        if found:
            break           # the nearest ring with a spot wins; within it, the one nearest the bot
    return min(found)[2] if found else None


def _ent_ref(value):
    """An entity number from '#123', '123', 'door 123', 123; None otherwise."""
    if isinstance(value, int):
        return value
    m = re.fullmatch(r"\s*(?:#|ent(?:ity)?\s*|door\s*#?|mover\s*#?)?(\d+)\s*", str(value or ""), re.I)
    return int(m.group(1)) if m else None


def _xyz(value):
    if isinstance(value, (list, tuple)) and len(value) == 3:
        try:
            return [float(c) for c in value]
        except (TypeError, ValueError):
            return None
    nums = re.findall(r"-?\d+(?:\.\d+)?", str(value or ""))
    if len(nums) == 3 and not str(value).strip().startswith("#"):
        return [float(n) for n in nums]
    return None


def validate(answer, ctx, world):
    """(plan, None) or (None, error). ctx: {"ents": full dump, "offered": [actionable items], "sides": [names],
    "stalled": side name, "task_at": point or None}. plan: {"action", "who", "point"?, "look"?, "ent"?, "seconds"?,
    "until"?, "reason", "sig"}."""
    if not isinstance(answer, dict):
        return None, "the answer is not a JSON object"
    action = str(answer.get("action") or "").strip().lower()
    if action not in ACTIONS:
        return None, f"action must be one of {', '.join(ACTIONS)}"
    for field, value in answer.items():
        if field not in ("reason", "note") and FORBIDDEN.search(str(value)):
            return None, f"'{value}' is a teleport, noclip or cheat: never allowed"
    extra = set(answer) - {"action", "target", "who", "seconds", "reason", "off", "note"}
    if extra:
        return None, f"unknown fields {sorted(extra)}"
    reason = str(answer.get("reason") or answer.get("note") or "")[:160]
    who = str(answer.get("who") or ctx.get("stalled") or "both").lower()
    if who not in ("host", "guest", "both"):
        return None, "who must be host, guest or both"
    bot = ((ctx.get("bots") or {}).get(who if who != "both" else ctx.get("stalled")) or {}).get("origin")
    plan = {"action": action, "who": who, "reason": reason,
            "answer": {k: answer[k] for k in ("action", "target", "who", "seconds", "off") if k in answer}}
    by_num = {e["num"]: e for e in ctx.get("ents") or []}
    offered = {i["num"]: i for i in ctx.get("offered") or []}
    target = answer.get("target")

    def entity(kind):
        num = _ent_ref(target)
        if num is None:
            name = str(target or "").strip().strip("'\"")
            named = [e for e in by_num.values() if name and e.get("targetname") == name]
            if len(named) == 1:
                num = named[0]["num"]
        if num is None or num not in by_num:
            return None, f"{kind} needs an entity from the list, as #number; '{target}' is not one"
        ent = by_num[num]
        if num in offered and offered[num]["class"] != ent.get("classname"):
            return None, f"entity #{num} is now a {ent.get('classname')}, not the {offered[num]['class']} listed"
        return ent, None

    if action == "fire":
        ent, error = entity("fire")
        if error:
            return None, error
        if ent.get("classname") not in FIREABLE:
            return None, (f"fire only at a breakable ({', '.join(FIREABLE)}); #{ent['num']} is a "
                          f"{ent.get('classname')}")
        if not intact(ent):
            return None, f"#{ent['num']} is broken already"
        at = ent_point(ent)
        spot = stand_spot(world, at, bot, rings=(48, 96, 160, 240))
        if spot is None:
            return None, f"there is no standable spot in sight of #{ent['num']}"
        plan.update(ent=ent["num"], point=spot, look=[round(c) for c in at], sig=f"fire #{ent['num']}")
    elif action in ("goto", "use", "ride"):
        if action == "goto" and _ent_ref(target) is None and _xyz(target):
            point = _xyz(target)
            spot = stand_spot(world, point, bot, rings=(0, 24, 48), below=120, sight=False)
            if spot is None:
                return None, f"{_p(point)} is not a place a player can stand"
            plan.update(point=spot, sig=f"goto {_p([round(c / 64) * 64 for c in spot])}")
        else:
            ent, error = entity(action)
            if error:
                return None, error
            row = ((ctx.get("reach") or {}).get("ents") or {}).get(ent["num"]) or {}
            acting = [b for b in row if who in ("both", b)]
            if acting and all(row[b].startswith("no") for b in acting):
                return None, (f"#{ent['num']} is not reachable on foot now ({reach_words({b: row[b] for b in acting})}):"
                              " pick something marked reach: yes, or do_task_first a reachable task that leads there")
            at = ent_point(ent)
            if action == "ride" and not is_mover(ent):
                return None, f"#{ent['num']} ({ent.get('classname')}) is not a mover"
            if action == "ride":
                off = _xyz(answer.get("off")) or ctx.get("task_at")
                spot = stand_spot(world, off, bot, rings=(0, 24, 48), below=120, sight=False) if off else None
                if spot is None:
                    return None, "ride needs an 'off' place to walk to after the ride, and it must be standable"
                plan.update(ent=ent["num"], point=spot, sig=f"ride #{ent['num']}")
            else:
                spot = stand_spot(world, at, bot)
                if spot is None:
                    return None, f"there is no standable spot next to #{ent['num']} ({ent.get('classname')})"
                plan.update(ent=ent["num"], point=spot, look=[round(c) for c in at], sig=f"{action} #{ent['num']}")
    elif action == "wait":
        seconds = answer.get("seconds")
        text = str(target or "")
        m = re.match(r"\s*(objective|door)\s*#?\s*(\d+)", text, re.I)
        if m:
            kind, num = m.group(1).lower(), int(m.group(2))
            if kind == "door" and num not in by_num:
                return None, f"door #{num} does not exist"
            if kind == "door":
                in_way = sorted({(s or {}).get("blockDoor", {}).get("num") for s in (ctx.get("bots") or {}).values()
                                 if (s or {}).get("blockDoor")} - {None})
                name = by_num[num].get("targetname") or ""
                named = any((t.get("ent") or {}).get("num") == num
                            or (name and re.search(rf"(?<![\w-]){re.escape(name)}(?![\w-])",
                                                   f"{t.get('title', '')} {(t.get('ent') or {}).get('targetname') or ''}"))
                            for t in ctx.get("tasks") or [])
                if num not in in_way and not named:
                    return None, (f"door #{num} is not the door in the way"
                                  + (f" (that is #{', #'.join(str(d) for d in in_way)})" if in_way else "")
                                  + ": wait only for the blocking door, or for a door the task list names")
            plan.update(until={"type": kind, ("id" if kind == "objective" else "num"): num},
                        seconds=min(60, max(5, int(seconds or 45))), sig=f"wait {kind} {num}")
        else:
            try:
                seconds = float(seconds if seconds not in (None, "") else text)
            except (TypeError, ValueError):
                return None, "wait needs seconds, 'objective N' or 'door N'"
            if not 1 <= seconds <= 60:
                return None, "wait seconds must be 1 to 60"
            plan.update(seconds=seconds, sig=f"wait {int(seconds)}")
    elif action == "do_task_first":
        tid = str(target or "").strip().strip("'\"#")
        tasks = {t.get("id"): t for t in ctx.get("tasks") or []}
        if tid not in tasks:
            return None, f"do_task_first needs a task id from TASKS, for example t8; '{target}' is not one"
        if tid == ctx.get("task_id"):
            return None, f"{tid} is the stalled task itself: pick another task to do first"
        if tasks[tid].get("status") == "done":
            return None, f"{tid} is done already"
        if ctx.get("route_tasks") is not None and tid not in ctx["route_tasks"]:
            return None, f"the route has no steps for {tid}"
        living = [b for b, s in (ctx.get("bots") or {}).items() if (s or {}).get("health", 0) > 0]
        row = ((ctx.get("reach") or {}).get("tasks") or {}).get(tid) or {}
        row = {b: v for b, v in row.items() if b in living} if living else row
        how = "the waypoints"
        if not row or any(v != "yes" for v in row.values()):
            points, check = (ctx.get("task_points") or {}).get(tid) or [], ctx.get("walk_check")
            if not (points and check and not any(v.startswith("no") for v in row.values())
                    and any(check(p) for p in points[:2])):
                return None, (f"{tid} is not reachable on foot now for both bots ({reach_words(row) or 'unknown'}): "
                              "pick a task marked reach: yes")
            how = "a walk off the waypoints"
        plan.update(task=tid, who="both", sig=f"do_task_first {tid}", reach=how)
        if ctx.get("detour_ok") is False:
            plan["deferred"] = True     # asked by the stall watch, mid-walk: it runs when this walk gives up
    elif action == "swap":
        if len(ctx.get("sides") or []) < 2 or not ctx.get("stalled"):
            return None, "swap needs a stalled bot and its partner"
        plan.update(who="guest" if ctx["stalled"] == "host" else "host", sig="swap")
    elif action == "skip_task":
        failed = ctx.get("failed_actions", SKIP_AFTER)
        if failed < SKIP_AFTER:
            return None, (f"skip_task is the last resort: allowed after {SKIP_AFTER} failed actions for this task "
                          f"({failed} so far in this run); pick another action from the menu")
        plan.update(sig="skip_task")
    else:
        plan.update(sig="needs_person", note=str(answer.get("note") or reason)[:300])
    if plan["sig"] in (ctx.get("no_repeat") or ()):
        return None, (f"'{plan['sig']}' was already tried for this task and did not get it moving: pick a different "
                      "action, or skip_task or needs_person")
    return plan, None


# ------------------------------------------------------------------ the prompt

SYSTEM = """You plan for two bots playing a level of the game Jedi Outcast together: the host (Kyle) and the guest (Jan).
A level task has stalled. Pick ONE next action from this menu:
- goto: walk to an entity "#N" or a place "x y z".
- use: walk next to entity "#N" and press use on it (a switch, panel, console, usable door).
- ride: ride mover "#N"; give "off": "x y z", where to walk off after the ride.
- fire: shoot breakable "#N" (glass, breakable wall, exploding crate or breakable object, listed as intact) from a
  spot in sight of it, to break it.
- wait: wait "seconds" (1-60), or target "objective N" or "door N" (until it opens).
- swap: the other bot tries the stalled task.
- do_task_first: target a task id "tN" from TASKS that is not done and marked reach: yes. The pair does that task
  now and then comes back to the stalled one (for example a lift ride that leads round behind the locked door).
- skip_task: the last resort: give this task up and go on with the next one. Refused until two other actions
  have failed for this task in this run.
- needs_person: nothing on the menu helps; put a short note in "reason".
Rules: only entities from the list. No teleport, noclip or cheats, ever. A door "locked" or "opened elsewhere"
does not open by walking or pressing at it: find what opens it (listed as "opens the blocking door") or what the
walkthrough says. "reach: no (behind door #N)" means no walk gets there until door N opens: do not pick it, find what
opens that door or do_task_first a reachable task that leads round. "behind breakable glass #N": fire at #N first. "wait" with "door N" only for the door in the way.
A key: an NPC listed as carrying it drops it when it dies (the bots shoot enemies they see by
themselves); walking over the dropped key picks it up; then use the security panel of the door. Prefer what worked
before. Do not repeat an action that failed for this task.
Answer format: first two to four short plain English sentences, spoken aloud to a listener: what is wrong and what you
will try. No numbers lists, no coordinates in the sentences. Then on its own line one JSON object, for example:
{"action": "use", "target": "#123", "who": "host", "reason": "the panel by the door opens it"}
Fields: action, target, who (host, guest or both), seconds, off, reason."""


def build_prompt(ctx, limit=PROMPT_CHARS):
    """The user message: level, tasks, the stalled task and its attempts, the bots, events, walkthrough, entities."""
    bots = []
    for name, s in (ctx.get("bots") or {}).items():
        s = s or {}
        goal = s.get("goal") or {}
        door = s.get("blockDoor")
        line = (f"{name}: at {_p(s.get('origin'))}, health {s.get('health')}"
                + (", DEAD" if (s.get("health") or 0) <= 0 else "") + (", in a cutscene" if s.get("inCamera") else "")
                + f", walk '{goal.get('status', 'none')}' to {_p(goal.get('point'))}")
        if door:
            line += f"; blocked by door #{door.get('num')} '{door.get('targetname') or ''}': {door.get('words')}"
        if s.get("blockedBy"):
            b = s["blockedBy"]
            line += f"; in the way: {b.get('kind')} {b.get('classname') or ''} '{b.get('targetname') or ''}'"
        for field in ("inventory", "keys", "items"):
            if s.get(field):
                line += f"; {field}: {json.dumps(s[field])[:120]}"
        if s.get("lastEvent"):
            line += f"; last: {str(s['lastEvent'])[:80]}"
        bots.append(line)
    objectives = sorted({(o.get("id"), o.get("status")) for s in (ctx.get("bots") or {}).values()
                         for o in (s or {}).get("objectives", [])})
    tasks = []
    for t in ctx.get("tasks") or []:
        ent = t.get("ent") or {}
        mark = " <== STALLED" if t.get("id") == ctx.get("task_id") else ""
        row = ((ctx.get("reach") or {}).get("tasks") or {}).get(t.get("id"))
        words = (reach_words(row) or ("unknown" if row else "")) if t.get("status") != "done" else ""
        tasks.append(f"{t.get('id')} [{t.get('status', 'todo')}] {t.get('kind', '')}: {t.get('title', '')}"
                     + (f" (#{ent.get('num')} {ent.get('classname') or ''} '{ent.get('targetname') or ''}')" if ent else "")
                     + (f" at {_p(t['at'])}" if t.get("at") else "") + (f", reach: {words}" if words else "") + mark)
    ents = []
    for i in ctx.get("offered") or []:
        line = f"#{i['num']} {i['class']}"
        if i.get("targetname"):
            line += f" '{i['targetname']}'"
        if i.get("target"):
            line += f" -> {i['target']}"
        line += f" at {_p(i['at'])}, {i['dist']} away"
        words = reach_words(((ctx.get("reach") or {}).get("ents") or {}).get(i["num"]))
        if words:
            line += f", reach: {words}"
        if "verdict" in i:
            v = i["verdict"]
            line += f", {DOOR_WORDS[v] if isinstance(v, int) and 0 <= v < len(DOOR_WORDS) else v}"
        if i.get("note"):
            line += f" ({i['note']})"
        ents.append(line)
    sections = [
        ("WALKTHROUGH", ctx.get("walkthrough") or []),
        ("LEVEL", [f"{ctx.get('map')}; asked because: {ctx.get('trigger')}"
                   + ("; the bots are mid-walk: a do_task_first starts when this walk gives up"
                      if ctx.get("detour_ok") is False else "")]),
        ("STALLED TASK", [ctx.get("task_text") or "?"] + [f"tried: {a}" for a in ctx.get("attempts") or []]
         + [f"worked here before: {a}" for a in ctx.get("remembered") or []]),
        ("BOTS", bots + ([f"game objectives (id, status 1 = done): {objectives}"] if objectives else [])),
        ("WHAT OPENS THE BLOCKING DOOR", ctx.get("chain") or []),
        ("ENTITIES NEAR (#number class 'targetname' -> target)", ents),
        ("TASKS", tasks),
        ("LAST EVENTS", [str(e)[:150] for e in ctx.get("events") or []]),
    ]
    sections = [(h, body) for h, body in sections if body]

    def render(secs):
        return "\n\n".join(f"{h}:\n" + "\n".join(body) for h, body in secs)
    text = render(sections)
    # over the budget: the long sections lose their far end first (walkthrough, events, tasks, entities)
    for name in ("WALKTHROUGH", "LAST EVENTS", "TASKS", "ENTITIES NEAR (#number class 'targetname' -> target)"):
        while len(text) > limit:
            idx = next((k for k, (h, _) in enumerate(sections) if h == name), None)
            if idx is None or len(sections[idx][1]) <= 4:
                break
            sections[idx] = (name, sections[idx][1][:-1] if name != "LAST EVENTS" else sections[idx][1][1:])
            text = render(sections)
    return text[:limit]


def prompt_head(text):
    """The fixed head of a prompt: its WALKTHROUGH section (the same for every decision on a level)."""
    if not text.startswith("WALKTHROUGH:"):
        return 0
    cut = text.find("\n\n")
    return cut + 2 if cut > 0 else 0


# ------------------------------------------------------------------ memory

def situation(state):
    """What the stall looks like, coarse enough to meet again whatever asked (the stall watch or the walk): the
    blocking door and a 256-unit cell."""
    state = state or {}
    door = state.get("blockDoor") or {}
    cell = ",".join(str(int(math.floor(c / 256))) for c in (state.get("origin") or [0, 0, 0])[:3])
    return f"door{door.get('num', '-')}:{door.get('verdict', '-')}|{cell}"


def memory_key(task_id, sit):
    return f"{task_id}|{sit}"


def remember(store, key, sig, ok, answer=None, run=None, result=None):
    case = store.setdefault(key, {"actions": {}, "history": []})
    count = case["actions"].setdefault(sig, {"ok": 0, "fail": 0})
    count["ok" if ok else "fail"] += 1
    if answer:
        count["answer"] = answer
    case["history"] = (case["history"] + [{"sig": sig, "ok": bool(ok), "result": result, "run": run,
                                           "at": now()}])[-HISTORY:]
    return store


def remembered(store, key, tried=()):
    """The actions that worked at this key (more ok than fail), best first, not those tried in this stall."""
    actions = (store.get(key) or {}).get("actions", {})
    good = [(c.get("ok", 0) - c.get("fail", 0), sig) for sig, c in actions.items()
            if c.get("ok", 0) > c.get("fail", 0) and sig not in tried]
    return [sig for _, sig in sorted(good, reverse=True)]


def task_history(store, task_id, limit=6):
    out = []
    for key, case in store.items():
        if key.split("|")[0] == task_id:
            out += [f"{h['sig']} -> {'worked' if h['ok'] else (h.get('result') or 'failed')}"
                    for h in case.get("history", [])]
    return out[-limit:]


def merge_memory(disk, before, after):
    """This run's changes (before -> after) onto the shared store on disk, as unstick.merge_cases does."""
    out = {k: {"actions": {s: dict(c) for s, c in v.get("actions", {}).items()}, "history": list(v.get("history", []))}
           for k, v in (disk or {}).items()}
    for key, new in (after or {}).items():
        old = (before or {}).get(key) or {"actions": {}, "history": []}
        if new == old:
            continue
        case = out.setdefault(key, {"actions": {}, "history": []})
        for sig, count in new.get("actions", {}).items():
            was = old.get("actions", {}).get(sig, {})
            mem = case["actions"].setdefault(sig, {"ok": 0, "fail": 0})
            for field in ("ok", "fail"):
                mem[field] = max(0, mem.get(field, 0) + count.get(field, 0) - was.get(field, 0))
            if count.get("answer"):
                mem["answer"] = count["answer"]
        seen = {json.dumps(h, sort_keys=True) for h in case["history"] + old.get("history", [])}
        case["history"] = (case["history"] + [h for h in new.get("history", [])
                                               if json.dumps(h, sort_keys=True) not in seen])[-HISTORY:]
    return out


class RateLimit:
    """At most one request every `gap` seconds."""

    def __init__(self, gap=GAP, clock=time.time):
        self.gap, self.clock, self.last = gap, clock, None

    def wait_left(self):
        return 0.0 if self.last is None else max(0.0, self.gap - (self.clock() - self.last))

    def ready(self):
        return self.wait_left() <= 0

    def mark(self):
        self.last = self.clock()


# ------------------------------------------------------------------ the model service client

def ask_model(system, prompt, on_text=None, url=None, timeout=ASK_TIMEOUT):
    """Streams the answer from planner_service.py. on_text(text so far). Returns (text, info)."""
    body = json.dumps({"system": system, "prompt": prompt, "prefix_chars": prompt_head(prompt), "max_tokens": 260,
                       "temperature": 0.2, "stream": True}).encode()
    request = urllib.request.Request(f"{url or URL}/plan", body, {"Content-Type": "application/json"})
    text, info = "", {}
    with urllib.request.urlopen(request, timeout=timeout) as reply:
        for raw in reply:
            line = raw.decode("utf-8", "replace").strip()
            if not line:
                continue
            msg = json.loads(line)
            if msg.get("error"):
                raise RuntimeError(msg["error"])
            if "delta" in msg:
                text += msg["delta"]
                if on_text:
                    on_text(text)
            if msg.get("done"):
                info = msg
                text = msg.get("text", text)
    return text, info


# ------------------------------------------------------------------ the planner in a supervisor

class Planner:
    """Attached to a Supervisor (sup). The hooks run on the supervisor's thread; only the model call runs in a
    background thread. ask(system, prompt, on_text) -> (text, info) is the model (a fake one in the tests)."""

    def __init__(self, sup, ask=None, clock=time.time, world=None):
        self.sup = sup
        self.ask = ask or ask_model
        self.clock = clock
        self.rate = RateLimit(GAP, clock)
        self.world_override = world
        self.busy = False               # an action or a consult runs: no other planner work (no re-entry)
        self.pending = None             # a stall request in flight: {"thread", "result", "ctx", ...}
        self.outcome = None             # a stall decision waiting for task progress
        self.stall_since = clock()
        self.stall_sig = None
        self.stall_asks = {}            # step index -> stall requests
        self.walk_asks = {}             # (side, point) -> requests before a shortcut
        self.skipped = set()
        self.attempts = {}              # task id -> ["sig -> result"] of this run
        self.memory_before, self.memory, self.memory_map = {}, {}, None
        self.current = None             # live.json "planner"
        self.seq = 0
        self.stats = {"asked": 0, "worked": 0, "failed": 0, "skipped": 0, "needs_person": 0, "invalid": 0,
                      "fallback": 0, "remembered": 0}
        self.live_lock = threading.Lock()
        self.tasks_cache = (0, None)
        self.down_said = False
        self.deferred = None            # a stall watch's do_task_first, kept for when the step's walk gives up

    # ---------------------------------------------------------- live.json
    def live(self):
        if not self.current:
            return None
        return dict(self.current, stats=dict(self.stats), seq=self.seq)

    def publish(self, **fields):
        """Updates the live "planner" block and merges it into live.json at once (the supervisor's own write also
        carries it). The other fields of live.json are kept."""
        with self.live_lock:
            self.current = dict(self.current or {}, **fields)
            self.seq += 1
            data = read_json(LIVE, {}) or {}
            if data.get("pid") not in (None, os.getpid()) or data.get("final") or getattr(self.sup, "stopping", False):
                return          # another supervisor's live file, or the run has ended: its last write stays
            data["planner"] = self.live()
            tmp = f"{LIVE}.tmp{os.getpid()}-planner"
            try:
                with open(tmp, "w") as f:
                    json.dump(data, f, indent=1)
                os.replace(tmp, LIVE)
            except OSError:
                pass

    # ---------------------------------------------------------- level facts
    def eligible(self):
        route = self.sup.route
        return bool(route) and route.get("kind") != "roam" and not self.sup.left_map()

    def task_items(self):
        """Task progress from the live "tasks" block ({id: status}); read at most every 2 s."""
        stamp, items = self.tasks_cache
        if self.clock() - stamp > 2:
            block = None
            if getattr(self.sup, "tasks", None) and hasattr(self.sup, "tasks_live"):
                block = self.sup.tasks_live()        # the supervisor's own progress (tasklist.Progress)
            if block is None:
                block = (read_json(LIVE, {}) or {}).get("tasks")
            block = block or {}
            items = {i.get("id"): i.get("status") for i in block.get("items", [])} if block.get("map") == self.sup.map else {}
            self.tasks_cache = (self.clock(), items)
        return items or {}

    def task_for(self, step=None):
        """(id, text, at, tasks with status) of the task in hand. Without a task list, the route step is the task."""
        step = step or self.current_step() or {}
        tasks = load_tasks(self.sup.map)
        progress = self.task_items()
        if tasks:
            tasks = [dict(t, status=progress.get(t.get("id"), "skipped" if t.get("id") in self.skipped else "todo"))
                     for t in tasks]
            pick = None
            if step.get("task"):
                pick = next((t for t in tasks if t.get("id") == step["task"]), None)
            # a step without a task (a hand-written route): the task a step has started, else the step itself. Not
            # the first task not done: on a route that never marks its tasks that is the level's first one.
            pick = pick or next((t for t in tasks if t["status"] == "doing"), None)
            if pick:
                return pick["id"], f"{pick['id']}: {pick.get('title')} ({pick.get('kind')})", pick.get("at"), tasks
        sid = f"step{self.sup.step_index + 1}"
        return sid, f"{sid}: {step.get('do', '?')} - {self.sup.step_text}", step.get("at"), tasks or []

    def current_step(self):
        route = self.sup.route or {}
        steps = route.get("steps") or []
        return steps[self.sup.step_index] if 0 <= self.sup.step_index < len(steps) else None

    def world(self):
        if self.world_override is not None:
            return self.world_override
        try:
            return self.sup.world()
        except Exception:
            return None

    def load_memory(self):
        if self.memory_map != self.sup.map:
            path = f"{MEMORY_DIR}/{self.sup.map}.json"
            with locked(path):
                self.memory_before = read_json(path, {}) or {}
            self.memory = json.loads(json.dumps(self.memory_before))
            self.memory_map = self.sup.map
        return self.memory

    def save_memory(self):
        path = f"{MEMORY_DIR}/{self.memory_map}.json"
        from common import write_json
        with locked(path):
            merged = merge_memory(read_json(path, {}) or {}, self.memory_before, self.memory)
            write_json(path, merged)
        self.memory_before = json.loads(json.dumps(self.memory))

    def stalled_side(self):
        def score(side):
            s = side.state or {}
            st = (s.get("goal") or {}).get("status")
            return (2 if s.get("blockDoor") else 0) + (1 if st in ("stuck", "blocked", "unreachable") else 0)
        return max(self.sup.sides, key=score)

    def context(self, trigger, side, step=None):
        """Everything the prompt needs, gathered on the supervisor's thread (a fresh bot_dump of the host)."""
        task_id, task_text, task_at, tasks = self.task_for(step)
        ents = self.sup.dump_ents(self.sup.host, "planner") if hasattr(self.sup, "dump_ents") else []
        doors = {}
        for s in self.sup.sides:
            for d in (s.state or {}).get("doors", []):
                doors.setdefault(d[0], d[1])
        centres = [list(s.origin()) for s in self.sup.sides if s.origin()] + ([list(task_at)] if task_at else [])
        chain, nums = [], set()
        for s in self.sup.sides:
            door = (s.state or {}).get("blockDoor")
            if door and door.get("num") is not None:
                for ent, how in door_chain(ents, door["num"]):
                    if ent["num"] not in nums:
                        nums.add(ent["num"])
                        chain.append(f"#{ent['num']} {ent['classname']} at {_p(ent_point(ent))}: {how}")
        offered = actionable(ents, centres, doors, nums)
        reach, route_tasks = self.reachability(ents, offered, tasks)
        memory = self.load_memory()
        key = memory_key(task_id, situation(side.state))
        return {"map": self.sup.map, "trigger": trigger, "task_id": task_id, "task_text": task_text,
                "task_at": list(task_at) if task_at else None, "tasks": tasks, "ents": ents, "offered": offered,
                "chain": chain[:12], "bots": {s.name: s.state for s in self.sup.sides},
                "events": [f"{e.get('at', '')[-8:]} {e.get('text')}" for e in self.sup.events[-25:]],
                "walkthrough": walkthrough_lines(self.sup.map), "sides": [s.name for s in self.sup.sides],
                "stalled": side.name, "key": key, "reach": reach, "route_tasks": route_tasks,
                "detour_ok": not trigger.startswith("no task progress"),
                "task_points": self.task_points(tasks, ents), "walk_check": self.walk_check(ents),
                "attempts": self.attempts.get(task_id, []) + task_history(memory, task_id),
                "failed_actions": self.failed_actions(task_id),
                "remembered": remembered(memory, key), "no_repeat": self.no_repeat(task_id, key)}

    def task_points(self, tasks, ents):
        """Where each not-done task is done: {id: [points]}. Its first route step with a place (a ride: where it gets
        off and the lift itself, either stop will do), else the task's own place or entity."""
        steps = (self.sup.route or {}).get("steps") or []
        by_num = {e["num"]: e for e in ents}
        points = {}
        for t in tasks:
            if t.get("status") == "done":
                continue
            found = []
            for s in steps:
                if s.get("task") != t.get("id"):
                    continue
                if s.get("do") == "ride":
                    lift = by_num.get(_ent_ref(s.get("mover")))
                    found = [p for p in (s.get("off"), ent_point(lift) if lift else None) if is_point(p)]
                elif is_point(s.get("at")):
                    found = [s["at"]]
                if found:
                    break
            ent = by_num.get((t.get("ent") or {}).get("num"))
            found = found or [p for p in (t.get("at") or (ent_point(ent) if ent else None),) if is_point(p)]
            if found:
                points[t["id"]] = [list(p) for p in found]
        return points

    def walk_check(self, ents):
        """point -> True when the off-graph planner (offgraph.Grid) finds a walk there from a living bot, the doors
        either bot sees as locked or opened elsewhere and every lift a wall (a walk-up door is not); False when not;
        None when it cannot tell. At most 2 searches per decision, 2 s each."""
        blocking = {d[0] for s in self.sup.sides for d in (s.state or {}).get("doors", [])
                    if len(d) > 1 and d[1] in BLOCKING}
        ents = [e for e in ents if not (str(e.get("classname") or "").startswith("func_door") and e["num"] not in blocking)]
        world = self.world()
        try:
            import offgraph
        except Exception:
            return None
        if world is None or not hasattr(world, "models"):
            return None
        origins = [tuple(s.origin()) for s in self.sup.sides if s.origin() and (s.state or {}).get("health", 0) > 0]
        left, grid = [8], []        # walks searched per decision: 3 tasks before the ask, the rest for checks

        def check(point):
            """True when every living bot has a walk there."""
            if left[0] < len(origins) or not origins:
                return None
            left[0] -= len(origins)
            try:
                if not grid:        # this decision's own grid: no other thread's, no remembered time-outs
                    grid.append(offgraph.Grid(world, movers=solid_movers(world, ents)))
                return all(grid[0].path(o, tuple(point), seconds=1.5)[0] for o in origins)
            except Exception:
                return None
        return check

    def reachability(self, ents, offered, tasks):
        """({"ents": {num: {bot: words}}, "tasks": {id: {bot: words}}}, the route's task ids): the waypoint graph of
        the planner's own dump, cut at the doors either bot sees as locked or opened elsewhere. Once per decision;
        the waypoint of a place is kept per map."""
        steps = (self.sup.route or {}).get("steps") or []
        route_tasks = sorted({s["task"] for s in steps if s.get("task")})
        try:
            path = f"{self.sup.run_dir}/planner-{self.sup.host.name}.jsonl"
            graph = parse_graph(open(path))
        except (AttributeError, OSError):
            graph = []
        if not graph:
            return {}, route_tasks
        if getattr(self, "reach_map", None) != self.sup.map:
            self.reach_map, self.reach_cache = self.sup.map, {}
        world = self.world()
        ids = {n["node"] for n in graph}
        starts = {}
        for s in self.sup.sides:
            state = s.state or {}
            wp = state.get("waypoint", -1)
            starts[s.name] = wp if wp in ids else nearest_node(graph, state.get("origin"), world, limit=300)
        blocking = {d[0]: f"door #{d[0]}" for s in self.sup.sides for d in (s.state or {}).get("doors", [])
                    if len(d) > 1 and d[1] in BLOCKING}
        blocking.update(breakables(ents))       # intact glass is a wall until shot; a broken one is gone
        blocking.update(barriers(ents))         # a force field (func_usable) is a wall until its switch
        door_ents = {e["num"]: e for e in ents if e["num"] in blocking}
        targets = {("ent", i["num"]): i["at"] for i in offered}
        points = self.task_points(tasks, ents)
        for tid, places in points.items():
            targets.update({("task", tid, k): p for k, p in enumerate(places)})
        try:
            table = reach_table(graph, door_ents, blocking, starts, targets, world, self.reach_cache)
        except Exception as error:
            self.sup.event(f"planner: reachability not worked out ({type(error).__name__}: {error})", "warn")
            return {}, route_tasks
        return ({"ents": {k[1]: v for k, v in table.items() if k[0] == "ent"},
                 "tasks": {tid: best_reach([v for k, v in table.items() if k[:2] == ("task", tid)])
                           for tid in points}}, route_tasks)

    def resolve_unknown(self, ctx, limit=3):
        """Before the ask (in the asking thread): the nearest not-done route tasks the waypoints cannot tell about get
        one off-graph walk search each, so the prompt says reach yes or no for them (do_task_first needs a yes)."""
        check, points = ctx.get("walk_check"), ctx.get("task_points") or {}
        rows = (ctx.setdefault("reach", {})).setdefault("tasks", {})
        living = [b for b, s in (ctx.get("bots") or {}).items() if (s or {}).get("health", 0) > 0]
        if not check or not living:
            return
        here = ((ctx.get("bots") or {}).get(ctx.get("stalled")) or {}).get("origin") or [0, 0, 0]
        route = set(ctx.get("route_tasks") or ())
        todo = [t["id"] for t in ctx.get("tasks") or []
                if t.get("status") != "done" and t.get("id") != ctx.get("task_id") and t.get("id") in points
                and (not route or t["id"] in route)
                and all(v == "unknown" for v in (rows.get(t["id"]) or {}).values())]
        todo.sort(key=lambda tid: math.dist(points[tid][0], here))
        for tid in todo[:limit]:
            found = check(points[tid][0])
            if found is None:
                break           # no search left, or none possible
            rows[tid] = {b: "yes" if found else "no (no walk found)" for b in living}

    def failed_actions(self, task_id):
        """Distinct actions that failed for a task in this run (one of a chain counts when it did not get the bot on)."""
        out = set()
        for a in self.attempts.get(task_id, []):
            sig, _, result = a.partition(" -> ")
            if " then " not in sig and (result == "failed" or "still cannot walk on" in result):
                out.add(sig)
        return len(out)

    def no_repeat(self, task_id, key):
        """Actions not to pick again: tried for this task in this run, or failed at this key and never worked."""
        out = {a.split(" -> ")[0] for a in self.attempts.get(task_id, []) if " then " not in a}
        for sig, c in (self.memory.get(key) or {}).get("actions", {}).items():
            if c.get("fail", 0) and not c.get("ok", 0):
                out.add(sig)
        out.discard("skip_task")
        out.discard("needs_person")
        return sorted(out)

    # ---------------------------------------------------------- deciding
    def decide(self, ctx, on_text=None):
        """(plan, source, info): a remembered action first, else the model (asked again once with the error).
        plan None: no valid answer (the caller goes on as without the planner). Runs in any thread."""
        tried = [a.split(" -> ")[0] for a in self.attempts.get(ctx["task_id"], [])]
        for sig in remembered(self.memory, ctx["key"], tried):
            answer = (self.memory.get(ctx["key"], {}).get("actions", {}).get(sig) or {}).get("answer")
            plan, error = validate(answer, ctx, self.world()) if answer else (None, "no answer kept")
            if plan:
                return plan, "remembered", {"thinking": f"This worked here before: {sig}. I will do it again."}
        self.resolve_unknown(ctx)
        prompt = build_prompt(ctx)
        info, error, tries = {}, None, []
        for attempt in range(2):
            ask_text = prompt if not error else (prompt + f"\n\nYOUR LAST ANSWER WAS INVALID: {error}. "
                                                 "Answer again with one valid action.")
            started = time.time()
            text, info = self.ask(SYSTEM, ask_text, on_text)
            info = dict(info or {}, seconds=round(time.time() - started, 1), system=SYSTEM, prompt=ask_text,
                        answer=text, earlier=list(tries))
            thinking, answer, error = parse_answer(text)
            info["thinking"] = thinking
            tries.append({"answer": text, "error": None})
            if answer is not None:
                plan, error = validate(answer, ctx, self.world())
                if plan:
                    return plan, "model" if attempt == 0 else "model, second ask", info
            info["error"] = error
            tries[-1]["error"] = error
            self.stats["invalid"] += 1
        return None, "invalid", info

    def start(self, trigger, side, step=None):
        """Gathers the context here and asks in a background thread. Returns the request."""
        ctx = self.context(trigger, side, step)
        self.rate.mark()
        self.stats["asked"] += 1
        req = {"trigger": trigger, "side": side, "ctx": ctx, "result": None, "done": threading.Event(),
               "step_index": self.sup.step_index}
        self.publish(at=now(), task=ctx["task_id"], trigger=trigger, action=None, reason=None, result="thinking",
                     thinking="")
        last = [0.0]

        def on_text(text):
            if time.time() - last[0] >= 0.5:
                last[0] = time.time()
                self.publish(thinking=spoken(text))

        def run():
            try:
                req["result"] = self.decide(ctx, on_text)
            except Exception as error:
                req["result"] = (None, "error", {"error": f"{type(error).__name__}: {error}"})
            req["done"].set()
        req["thread"] = threading.Thread(target=run, daemon=True)
        req["thread"].start()
        return req

    def wait_answer(self, req, limit=ASK_TIMEOUT + 10):
        """Waits for the answer while the supervisor keeps ticking (the bots keep playing)."""
        self.sup.wait_for(lambda: req["done"].is_set(), limit)
        return req["result"] or (None, "timeout", {"error": "no answer in time"})

    def consult(self, trigger, side, step=None):
        """Asks synchronously (ticking while it thinks); (plan, source, ctx) or (None, why, ctx). A stall request
        already in flight is waited for and used, not asked again."""
        kept = self.deferred
        if kept and kept["where"] == (self.sup.map, self.sup.step_index):
            self.deferred = None        # the stall watch's do_task_first: now is when it can run
            self.last_req = kept["req"]
            self.sup.event(f"planner: the walk gave up: {kept['plan']['sig']} now (chosen {kept['req']['ctx']['task_id']}"
                           f" earlier)")
            self.publish(action=kept["plan"]["sig"], reason=kept["plan"]["reason"], result="doing")
            return kept["plan"], kept["source"], kept["req"]["ctx"]
        if self.pending:
            req, self.pending = self.pending, None
        else:
            if self.rate.wait_left() > 0:
                self.sup.wait(self.rate.wait_left())
            req = self.start(trigger, side, step)
        plan, source, info = self.wait_answer(req)
        self.last_req = req
        return self.settle(req, plan, source, info)

    def settle(self, req, plan, source, info):
        ctx = req["ctx"]
        req["info"] = info or {}
        if source == "remembered":
            self.stats["remembered"] += 1
        thinking = (info or {}).get("thinking") or ""
        if not plan:
            self.stats["fallback"] += 1
            why = (info or {}).get("error") or source
            if "URLError" in why or "Connection refused" in why or "timed out" in why:
                if not self.down_said:
                    self.down_said = True
                    self.sup.event(f"planner: the model service at {URL} does not answer ({why}): going on without it",
                                   "warn")
            else:
                self.sup.event(f"planner: no valid answer ({why}) -> fallback", "warn")
            self.publish(result="fallback", thinking=thinking, reason=why[:160])
            self.log(req, None, source, info, "fallback")
            self.train_log(req, None, source, "fallback")
            return None, why, ctx
        self.publish(action=plan["sig"], reason=plan["reason"], result="doing", thinking=thinking, source=source,
                     seconds=(info or {}).get("seconds"), model=(info or {}).get("model"))
        return plan, source, ctx

    def log(self, req, plan, source, info, result):
        ctx = req["ctx"]
        record = {"at": now(), "kind": "planner", "trigger": req["trigger"], "task": ctx["task_id"], "key": ctx["key"],
                  "source": source, "action": plan and plan["sig"], "reason": plan and plan["reason"],
                  "result": result, "seconds": (info or {}).get("seconds"), "error": (info or {}).get("error"),
                  "thinking": (info or {}).get("thinking"), "model": (info or {}).get("model") or MODEL,
                  "promptTokens": (info or {}).get("prompt_tokens"), "tokens": (info or {}).get("tokens")}
        try:
            self.sup.log_decision(record)
        except Exception:
            pass

    def train_log(self, req, plan, source, result):
        """One row per decision in bot-state/planner/decisions.jsonl, for a later fine-tune: the full prompt, the full
        answer (the spoken sentences and the JSON), the action, the outcome, the map and the model."""
        info, ctx = req.get("info") or {}, req["ctx"]
        row = {"at": now(), "run": getattr(self.sup, "run_id", None), "map": ctx.get("map"),
               "model": info.get("model") or (None if source == "remembered" else MODEL),
               "trigger": req.get("trigger"), "task": ctx.get("task_id"), "key": ctx.get("key"), "source": source,
               "system": info.get("system"), "prompt": info.get("prompt"), "answer": info.get("answer"),
               "earlier": info.get("earlier"), "error": info.get("error"),
               "action": plan and plan["sig"], "plan": plan and {k: v for k, v in plan.items() if k != "answer"},
               "outcome": result, "progressed": result == "worked", "outcomeWindow": OUTCOME_WAIT,
               "seconds": info.get("seconds"), "promptTokens": info.get("prompt_tokens"),
               "cachedTokens": info.get("cached_tokens"), "tokens": info.get("tokens")}
        path = f"{MEMORY_DIR}/decisions.jsonl"
        try:
            os.makedirs(MEMORY_DIR, exist_ok=True)
            with locked(path):
                with open(path, "a") as f:
                    f.write(json.dumps(row) + "\n")
        except OSError as error:
            self.sup.event(f"planner: decisions.jsonl not written ({error})", "warn")

    def finish(self, req, plan, source, info, ok, result=None, note=True):
        """Records the outcome: events.jsonl, live.json, decisions.jsonl (run and planner/) and the memory."""
        ctx = req["ctx"]
        info = dict(req.get("info") or {}, **{k: v for k, v in (info or {}).items() if v is not None})
        result = result or ("worked" if ok else "failed")
        counted = {"worked": "worked", "failed": "failed", "skipped": "skipped", "needs a person": "needs_person"}
        self.stats[counted.get(result, "failed")] += 1
        if note:
            self.attempts.setdefault(ctx["task_id"], []).append(f"{plan['sig']} -> {result}")
        self.train_log(dict(req, info=info), plan, source, result)
        self.sup.event(f"planner: {plan['sig']} ({plan['reason'] or source}) -> {result}",
                       "info" if ok else "warn")
        self.publish(result=result)
        self.log(req, plan, source, info, result)
        if result in ("worked", "failed"):
            answer = {k: v for k, v in (plan.get("answer") or {}).items()}
            remember(self.memory, ctx["key"], plan["sig"], ok, answer or None, getattr(self.sup, "run_id", None),
                     result)
            try:
                self.save_memory()
            except Exception as error:
                self.sup.event(f"planner: memory not saved ({type(error).__name__}: {error})", "warn")

    # ---------------------------------------------------------- doing
    def send(self, side, command):
        if command.split()[0] not in ALLOWED_COMMANDS:
            raise ValueError(f"planner command not allowed: {command}")
        side.send(command)

    def sides_for(self, who):
        return [s for s in self.sup.sides if who in ("both", s.name)]

    def execute(self, plan, ctx, step=None):
        """Runs the plan. True when the action itself went through (not yet that the task moved on)."""
        sup = self.sup
        walk_sides = list(getattr(sup, "walk_sides", []))
        sides = self.sides_for(plan["who"])
        try:
            action = plan["action"]
            if action == "swap":
                step = step or self.current_step() or {}
                at = step.get("at") or ctx.get("task_at")
                if not at:
                    return False
                ok = sup.go(sides, at, step.get("radius", 64), 45, allow_shortcut=False)
                if step.get("do") == "use":
                    self.press(sides, step.get("look", at))
                return ok
            if action == "goto":
                return sup.go(sides, plan["point"], 64, 45, allow_shortcut=False)
            if action == "use":
                ok = sup.go(sides, plan["point"], 48, 45, allow_shortcut=False)
                self.press(sides, plan["look"])
                return ok
            if action == "ride":
                off = plan["point"]
                for side in sides:
                    self.send(side, f"bot_ride {plan['ent']} {off[0]} {off[1]} {off[2]}")
                return sup.wait_for(lambda: all(sup.near(s, off, 48) for s in sides), 45)
            if action == "do_task_first":
                return self.detour(plan["task"], ctx)
            if action == "fire":
                return self.fire(sides, plan)
            if action == "wait":
                if plan.get("until"):
                    return sup.wait_for(lambda: sup.condition(plan["until"]), plan["seconds"])
                sup.wait(plan["seconds"])
                return True
            return False
        finally:
            sup.walk_sides = walk_sides

    def detour_steps(self, tid, ctx):
        """The route steps do_task_first runs for task `tid`: its own and those of the not-done tasks it needs (the
        task list's "needs", a lift's trigger before its ride), in route order; never the stalled task's."""
        steps = (self.sup.route or {}).get("steps") or []
        tasks = {t.get("id"): t for t in ctx.get("tasks") or []}
        want, queue = set(), [tid]
        while queue:
            t = queue.pop()
            if t in want or t == ctx.get("task_id") or (t != tid and (tasks.get(t) or {}).get("status") == "done"):
                continue
            want.add(t)
            queue += list((tasks.get(t) or {}).get("needs") or [])
        early = getattr(self.sup, "steps_done_early", set())
        return [i for i, s in enumerate(steps) if s.get("task") in want and i not in early]

    def detour(self, tid, ctx):
        """do_task_first: the route's steps for task `tid` (detour_steps) now, on foot only (no shortcut, no fired
        fallback, no planned jump), then back to the stalled step. When every one went through, the route skips them
        when it gets there (supervisor.steps_done_early); else none is skipped."""
        sup = self.sup
        steps = (sup.route or {}).get("steps") or []
        here = sup.step_index
        todo = self.detour_steps(tid, ctx)
        if not todo:
            return False
        saved = (sup.step_index, sup.step_text, getattr(sup, "task_shortcuts", None), getattr(sup, "no_shortcuts", False))
        task_step = getattr(sup, "task_step", None)
        ok, done_here = True, []
        jumps = sum(getattr(s, "jumps", 0) for s in sup.sides)
        sup.no_shortcuts = True
        try:
            for i in todo:
                step = steps[i]
                sup.step_index = i
                sup.step_text = step.get("text") or f"{step.get('do')} {step.get('at', '')}"
                sup.event(f"planner: do_task_first {tid}: step {i + 1}/{len(steps)}: {sup.step_text}")
                if step.get("do") == "leg" and step.get("how") == "gap":
                    step = dict(step, do="jump")    # a planned jump: not on foot (below)
                if step.get("do") in ("jump", "fire", "skip", "checkpoint", "console"):
                    done = step.get("do") in ("checkpoint", "console") and not FORBIDDEN.search(str(step.get("cmd")))
                    if not done:
                        sup.event(f"planner: do_task_first {tid}: step {i + 1} is a '{step.get('do')}', not on foot: "
                                  "the detour stops", "warn")
                        ok = False
                        break
                if task_step:
                    task_step(i, step, None)
                done = sup.run_step({k: v for k, v in step.items() if k != "fallback"})
                if task_step:
                    task_step(i, step, done)
                if sup.left_map():
                    return True
                if done and sum(getattr(s, "jumps", 0) for s in sup.sides) > jumps:
                    sup.event(f"planner: do_task_first {tid}: step {i + 1} took a planned jump (a drop the game would "
                              "not walk off): not on foot, the detour stops", "warn")
                    ok = False
                    break
                if done:
                    done_here.append(i)
                elif not step.get("optional") or step.get("do") in ("goto", "use", "ride", "exit", "leg"):
                    ok = False      # a walk, a press or a ride that did not go through: not done, optional or not
                    break
        finally:
            sup.step_index, sup.step_text = saved[0], saved[1]
            if saved[2] is not None:
                sup.task_shortcuts = saved[2]
            sup.no_shortcuts = saved[3]
        if ok:
            sup.__dict__.setdefault("steps_done_early", set()).update(done_here)
        sup.event(f"planner: do_task_first {tid} {'done' if ok else 'did not finish'}; back to step {here + 1}: "
                  f"{sup.step_text}", "info" if ok else "warn")
        return ok

    def fire(self, sides, plan):
        """Walks in sight of the breakable, holds the bots' own fighting, aims and fires 2 s (as taskgen's shoot
        steps). True when the host's next dump has it broken."""
        sup = self.sup
        sup.go(sides, plan["point"], 48, 45, allow_shortcut=False)
        look = plan["look"]
        for side in sides:
            self.send(side, "bot_fight 0")
            self.send(side, f"bot_look {look[0]} {look[1]} {look[2]}")
        sup.wait(0.5)
        for side in sides:
            self.send(side, "bot_tap attack 2000")
        sup.wait(2.5)
        for side in sides:
            self.send(side, "bot_look off")
            self.send(side, "bot_fight 1")
        sup.wait(0.3)
        ents = sup.dump_ents(sup.host, "planner-fire") if hasattr(sup, "dump_ents") else []
        ent = next((e for e in ents if e["num"] == plan["ent"]), None)
        return ent is None or ent.get("classname") not in FIREABLE or not intact(ent)

    def press(self, sides, look):
        for side in sides:
            self.send(side, f"bot_look {look[0]} {look[1]} {look[2]}")
        self.sup.wait(0.7)
        for side in sides:
            self.send(side, "bot_tap use 200")
        self.sup.wait(1.0)
        for side in sides:
            self.send(side, "bot_look off")

    def shortcuts(self):
        return sum(s.shortcuts for s in self.sup.sides)

    # ---------------------------------------------------------- the hooks
    def before_shortcut(self, side, point, radius, status):
        """go() is about to teleport `side` to `point` (unstick's moves are spent). One case per walk and side: up to
        CHAIN decisions one after another (a key first, then its panel), each followed by a look whether the bot can
        walk on. True: the bot got there on foot (the walk goes on, no shortcut). Every action of the chain is scored
        by that end, so the enabling ones are remembered too."""
        if self.busy or not self.eligible():
            return False
        key = (self.sup.map, side.name, tuple(round(c) for c in point))
        if key in self.walk_asks:
            return False
        self.walk_asks[key] = 1
        self.busy = True
        chain, ok = [], False
        before = self.shortcuts()
        try:
            self.resolve_outcome(force=False)
            for n in range(CHAIN):
                plan, source, ctx = self.consult(f"walk {status} before a shortcut" + (f" (decision {n + 1})" if n else ""),
                                                 side)
                if not plan:
                    break
                req = self.last_req
                if plan["action"] in ("skip_task", "needs_person"):
                    self.finish(req, plan, source, None, False, self.close_task(plan, ctx))
                    break
                chain.append((req, plan, source))
                self.execute(plan, ctx)
                if self.sup.left_map() or sup_near(self.sup, side, point, radius):
                    ok = True
                    break
                if self.sup.go([side], point, radius, 45 if plan["action"] == "do_task_first" else 25,
                               allow_shortcut=False):
                    ok = True
                    break
                self.attempts.setdefault(ctx["task_id"], []).append(f"{plan['sig']} -> done, still cannot walk on")
            return ok           # the bot is there: the walk goes on (worked or not, below)
        finally:
            worked = ok and self.shortcuts() == before
            for req, plan, source in chain:
                self.finish(req, plan, source, None, worked, note=False)
            if chain:
                self.attempts.setdefault(chain[-1][0]["ctx"]["task_id"], []).append(
                    f"{' then '.join(p['sig'] for _, p, _ in chain)} -> {'worked' if worked else 'failed'}")
            self.busy = False

    def after_step(self, step, ok, index):
        """After a route step. A failed one: the planner acts, then the step runs once more. Returns the step's ok."""
        self.resolve_outcome(force=True, step_ok=ok)
        if ok or self.busy or step.get("optional") or not self.eligible():
            return ok
        self.busy = True
        try:
            side = self.stalled_side()
            plan, source, ctx = self.consult("the route step failed", side, step)
            if not plan:
                return ok
            req = self.last_req
            if plan["action"] == "skip_task":
                self.finish(req, plan, source, self.current_info(), True, self.close_task(plan, ctx))
                return True
            if plan["action"] == "needs_person":
                self.finish(req, plan, source, self.current_info(), False, self.close_task(plan, ctx))
                return ok
            before = self.shortcuts()
            self.execute(plan, ctx, step)
            if self.sup.left_map():
                self.finish(req, plan, source, self.current_info(), True)
                return True
            again = self.sup.run_step(step)
            worked = bool(again) and self.shortcuts() == before
            self.finish(req, plan, source, self.current_info(), worked)
            return again
        finally:
            self.busy = False

    def current_info(self):
        return {"seconds": (self.current or {}).get("seconds"), "thinking": (self.current or {}).get("thinking")}

    def close_task(self, plan, ctx):
        if plan["action"] == "skip_task":
            self.skipped.add(ctx["task_id"])
            return "skipped"
        journal("planner", f"needs a person on {self.sup.map}, task {ctx['task_id']}: {plan.get('note') or plan['reason']}")
        return "needs a person"

    def progress_sig(self):
        items = self.task_items()
        return (self.sup.map, self.sup.step_index, tuple(sorted((k, v) for k, v in items.items() if v == "done")))

    def resolve_outcome(self, force=False, step_ok=None):
        """A stall decision worked when the task list or the route moved on within OUTCOME_WAIT."""
        out = self.outcome
        if not out:
            return
        moved = self.progress_sig() != out["sig"] or (step_ok is True)
        if moved or force or self.clock() - out["since"] > OUTCOME_WAIT:
            self.outcome = None
            ok = moved and self.shortcuts() == out["shortcuts"]
            self.finish(out["req"], out["plan"], out["source"], out["info"], ok)

    def tick(self):
        """Every supervisor tick: the stall watch, a stall request's answer, a stall decision's outcome."""
        if self.busy:
            return
        self.busy = True
        try:
            self._tick()
        finally:
            self.busy = False

    def _tick(self):
        sup = self.sup
        if self.outcome:
            self.resolve_outcome()
        if getattr(self, "stall_map", None) != sup.map:
            self.stall_map, self.stall_sig, self.stall_since, self.pending = sup.map, None, self.clock(), None
        if self.pending:
            req = self.pending
            if not req["done"].is_set():
                return
            self.pending = None
            plan, source, ctx = self.settle(req, *req["result"])
            if not plan or req["step_index"] != sup.step_index or sup.left_map():
                return
            if plan["action"] in ("skip_task", "needs_person"):
                self.finish(req, plan, source, self.current_info(), plan["action"] == "skip_task",
                            self.close_task(plan, ctx))
                return
            if plan.get("deferred"):
                self.deferred = {"req": req, "plan": plan, "source": source, "where": (sup.map, sup.step_index)}
                req["info"] = dict(req.get("info") or {}, **self.current_info())
                sup.event(f"planner: {plan['sig']} ({plan['reason'] or source}) kept for when this walk gives up")
                self.publish(result="kept for when the walk gives up")
                return
            self.outcome = {"req": req, "plan": plan, "source": source, "info": self.current_info(),
                            "sig": self.progress_sig(), "since": self.clock(), "shortcuts": self.shortcuts()}
            self.execute(plan, ctx)
            self.outcome["since"] = self.clock()
            if plan["action"] == "do_task_first":     # the detour's own tasks are not the stalled one moving on
                self.outcome["sig"] = self.progress_sig()
            return
        kept = self.deferred
        if kept and kept["where"] != (sup.map, sup.step_index):
            self.deferred = None        # the step went on without it
            self.train_log(kept["req"], kept["plan"], kept["source"], "not needed")
            sup.event(f"planner: {kept['plan']['sig']} not needed (the step went on)")
        sig = self.progress_sig()
        live = all((s.state or {}).get("health", 0) > 0 and not (s.state or {}).get("inCamera") for s in sup.sides)
        if sig != self.stall_sig or not live or sup.in_case or not self.eligible() or self.outcome:
            if sig != self.stall_sig or not live:
                self.stall_since = self.clock()
            self.stall_sig = sig
            return
        if self.clock() - self.stall_since < STALL or not self.rate.ready():
            return
        here = (sup.map, sup.step_index)
        if self.stall_asks.get(here, 0) >= 2:
            return
        self.stall_asks[here] = self.stall_asks.get(here, 0) + 1
        self.stall_since = self.clock()
        self.pending = self.start(f"no task progress for {STALL} s", self.stalled_side())


def sup_near(sup, side, point, radius):
    try:
        return sup.near(side, point, radius)
    except Exception:
        return False
