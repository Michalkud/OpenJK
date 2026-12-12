"""The rules of getting a stuck bot moving (the unstick plan, Task 1): pure functions, no game and no files.

A stuck case is a bot that cannot walk on to a point. Its spot is the map, the bot's place and the goal, each
floored to a 64-unit grid. At a spot the supervisor first tries a move that worked there before, then a move the
local model (SemIf) picks, or every 5th case a fixed coded order (the control). At most 3 moves, then today's
shortcut. Cases are kept per map in bot-state/unstick/<map>.json:

  {key: {"moves": {move: {"ok", "fail"}}, "history": [...], "runs": [...], "status", "where10s", "goal", "radius",
         "kind", "statuses": {status: n}, "reopened", "noOpus"}}

A spot whose local moves keep failing becomes an Opus case (opus_case); jobs.py and jobrunner.py take it from there.
"""
import math

GRID = 64
MAX_MOVES = 3
MOVE_SECONDS = 8
PROGRESS = 48
CONTROL_EVERY = 5
HISTORY = 50
RUNS_KEPT = 50

MOVES = {
    "jump": "jump toward the goal, then walk on",
    "crouch": "crouch and walk on (under something low)",
    "drop": "walk straight off the ledge toward the goal and drop down",
    "ride": "ride the nearest lift or moving platform toward the goal",
    "use": "press use on what is in front (a button, a panel or a door), then walk on",
    "back_up": "back up 64 units and walk to the goal again",
    "avoid_link": "give up the link the bot is on and plan another way around",
    "wait": "wait 5 seconds (a door, a lift or the partner may be on the way), then walk on",
    "partner_first": "let the partner walk there first, then follow",
}

CODED_ORDER = {
    "ledge": ["jump", "back_up", "avoid_link"],
    "low ceiling": ["crouch", "back_up", "avoid_link"],
    "gap": ["avoid_link", "jump", "drop"],
    "wall": ["back_up", "jump", "avoid_link"],
    "door": ["use", "wait", "partner_first"],
    "client": ["wait", "back_up", "partner_first"],
}
DEFAULT_ORDER = ["jump", "back_up", "avoid_link"]

CASE_STATUSES = ("stuck", "unreachable", "late")
CLOSED = ("fixed", "job", "needs a person", "not reproducible", "not a real goal")
# coop_door.h: verdicts 0-5 let a player through (open .. Force); 6 and up have a reason (key, locked, script)
DOOR_REASON_VERDICT = 6
SWITCH_VERDICT = 10     # closed, but a use switch beside it opens it and the bot presses it (fix-doorswitch)


def coded_order(kind):
    return CODED_ORDER.get(kind or "", DEFAULT_ORDER)


def spot_key(mapname, origin, goal):
    cell = lambda p: ",".join(str(int(math.floor(c / GRID))) for c in p[:3])   # noqa: E731
    return f"{mapname}:{cell(origin)}>{cell(goal)}"


def door_reason(block_door):
    """True for a door blocked with a reason: no move of ours opens it (a key, something else unlocks it, a script)."""
    if not block_door:
        return False
    if isinstance(block_door.get("verdict"), int):
        return block_door["verdict"] >= DOOR_REASON_VERDICT and block_door["verdict"] != SWITCH_VERDICT
    words = (block_door.get("words") or "").lower()
    return words.startswith("locked") or words.startswith("switched off") or "elsewhere" in words \
        or "something else" in words or "needs a key" in words


def opens_case(status, block_door):
    if status in CASE_STATUSES:
        return True
    return status == "blocked" and not door_reason(block_door)


def opus_worthy(status, block_door):
    return opens_case(status, block_door) and not door_reason(block_door)


def _p(point):
    return " ".join(str(int(round(c))) for c in (point or [])[:3])


def state_text(state, goal, tried, nearby):
    """The stuck bot's situation in plain words for SemIf, at most 1200 characters."""
    state = state or {}
    nearby = nearby or {}
    origin = state.get("origin") or [0, 0, 0]
    parts = [f"The bot is at {_p(origin)} and wants to go to {_p(goal)}, "
             f"{int(math.dist(origin[:2], goal[:2]))} units away"]
    rise = goal[2] - origin[2]
    parts.append(f"the goal is {abs(int(rise))} units {'higher' if rise > 0 else 'lower'}" if abs(rise) >= 16
                 else "the goal is at about the same height")
    goal_state = state.get("goal") or {}
    if goal_state.get("status"):
        parts.append(f"the walk is '{goal_state['status']}'")
    blocked = state.get("blockedBy")
    if blocked:
        what = blocked.get("kind") or "something"
        name = blocked.get("classname") or ""
        parts.append(f"what is in the way: {what}" + (f" ({name} '{blocked.get('targetname') or 'unnamed'}')"
                                              if name and name != "worldspawn" else ""))
    else:
        parts.append("what is in the way: nothing the look-ahead can see")
    door = state.get("blockDoor")
    if door:
        parts.append(f"a door closes the way: {door.get('words') or 'closed'}")
    hop = state.get("hop")
    if hop:
        parts.append(f"the bot is on a {hop.get('kind')} link from waypoint {hop.get('from')} to {hop.get('to')}")
    movers = nearby.get("movers") or []
    if movers:
        parts.append("movers near: " + "; ".join(
            f"{m.get('classname')} {m.get('num')} {int(m.get('dist', 0))} units away" for m in movers[:4]))
    partner = nearby.get("partner")
    if partner:
        parts.append(f"the partner is {partner}")
    if (state.get("goal") or {}).get("falls"):
        parts.append(f"it fell into a pit {state['goal']['falls']} times on this walk")
    parts.append("moves tried here: " + (", ".join(tried) if tried else "none"))
    text = ". ".join(part[:1].upper() + part[1:] for part in parts) + "."
    return text if len(text) <= 1200 else text[:1197] + "..."


def next_move(memory, kind, tried, control, ask, offered=None):
    """(move, source) for the next try at a spot, or None after MAX_MOVES or when nothing is left.

    memory: the spot's {move: {"ok", "fail"}}. offered: the moves possible here (default all of MOVES; the
    supervisor leaves out ride with no mover near, avoid_link with no known link, partner_first with no partner).
    ask(options) -> (choice, source): the SemIf call, options {move: description}."""
    tried = list(tried or [])
    if len(tried) >= MAX_MOVES:
        return None
    offered = [m for m in (offered if offered is not None else MOVES) if m in MOVES]
    left = [m for m in offered if m not in tried]
    if not left:
        return None
    good = [(c.get("ok", 0) - c.get("fail", 0), m) for m, c in (memory or {}).items()
            if m in left and c.get("ok", 0) > c.get("fail", 0)]
    if good:
        return max(good)[1], "remembered"
    if control:
        order = [m for m in coded_order(kind) + DEFAULT_ORDER + list(MOVES) if m in left]
        return order[0], "control"
    choice, source = ask({m: MOVES[m] for m in left})
    if choice not in left:
        choice, source = ([m for m in coded_order(kind) + list(MOVES) if m in left][0], "default")
    return choice, source


def is_control(n):
    """n: the stuck cases' running count over all runs (bot-state/unstick/counters/control.json): every 5th case
    (4, 9, 14, ...) uses the coded order, not the model."""
    return n % CONTROL_EVERY == CONTROL_EVERY - 1


def moved_on(before_dist, after_dist, arrived, died):
    """A move worked when the bot arrived, or got at least PROGRESS units closer, and did not die doing it."""
    if died:
        return False
    return bool(arrived) or before_dist - after_dist >= PROGRESS


def new_case():
    return {"moves": {}, "history": [], "runs": [], "status": "open", "statuses": {}}


def record(cases, key, move, ok, source, run, at=None, died=False):
    """One try of `move` at spot `key`. A fixed spot met again is reopened (and never goes to Opus again). A move
    that killed the bot is kept in the case's "deadly" list: never offered at this spot again."""
    case = cases.setdefault(key, new_case())
    for field, value in new_case().items():
        case.setdefault(field, value)
    if case.get("status") == "fixed":
        case["reopened"] = True
        case["status"] = "open"
    if died and move not in case.setdefault("deadly", []):
        case["deadly"].append(move)
    count = case["moves"].setdefault(move, {"ok": 0, "fail": 0})
    count["ok" if ok else "fail"] += 1
    case["history"].append({"move": move, "ok": bool(ok), "source": source, "run": run, "at": at})
    case["history"] = case["history"][-HISTORY:]
    if run not in case["runs"]:
        case["runs"].append(run)
        case["runs"] = case["runs"][-RUNS_KEPT:]
    return cases


def _entry_id(entry):
    return (entry.get("move"), entry.get("ok"), entry.get("source"), entry.get("run"), entry.get("at"))


def merge_cases(disk, before, after):
    """Applies only what this run changed (before -> after) to the shared store on disk: counts move by this run's
    difference, new history entries and runs are added, and a field this run set replaces the one on disk."""
    out = {k: dict(v) for k, v in (disk or {}).items()}
    before = before or {}
    for key, new in (after or {}).items():
        old = before.get(key) or {}
        if new == old:
            continue
        case = out.setdefault(key, new_case())
        case = out[key] = {**new_case(), **case}
        moves = {m: dict(c) for m, c in case.get("moves", {}).items()}
        for move, count in new.get("moves", {}).items():
            was = old.get("moves", {}).get(move, {})
            mem = moves.setdefault(move, {"ok": 0, "fail": 0})
            for field in ("ok", "fail"):
                mem[field] = max(0, mem.get(field, 0) + count.get(field, 0) - was.get(field, 0))
        case["moves"] = moves
        statuses = dict(case.get("statuses", {}))
        for status, n in new.get("statuses", {}).items():
            statuses[status] = max(0, statuses.get(status, 0) + n - old.get("statuses", {}).get(status, 0))
        case["statuses"] = statuses
        seen = {_entry_id(e) for e in case.get("history", [])} | {_entry_id(e) for e in old.get("history", [])}
        case["history"] = (list(case.get("history", [])) + [e for e in new.get("history", [])
                                                             if _entry_id(e) not in seen])[-HISTORY:]
        runs = list(case.get("runs", []))
        runs += [r for r in new.get("runs", []) if r not in runs]
        case["runs"] = runs[-RUNS_KEPT:]
        deadly = list(case.get("deadly", []))
        deadly += [m for m in new.get("deadly", []) if m not in deadly]
        if deadly:
            case["deadly"] = deadly
        for field, value in new.items():
            if field in ("moves", "statuses", "history", "runs", "deadly"):
                continue
            if old.get(field) != value:
                case[field] = value
    return out


def opus_case(case):
    """A spot for an Opus job: the local moves failed there with no success in at least 3 different runs, or every
    move has failed there and none worked. Never a closed, reopened or door-with-a-reason spot."""
    if not case or case.get("status") in CLOSED or case.get("reopened") or case.get("noOpus"):
        return False
    moves = case.get("moves", {})
    if any(c.get("ok", 0) for c in moves.values()):
        return False
    if any(e.get("ok") for e in case.get("history", [])):
        return False
    failed_runs = {e.get("run") for e in case.get("history", []) if not e.get("ok")} | set(case.get("runs", []))
    if moves and len(failed_runs) >= 3:
        return True
    return all(moves.get(m, {}).get("fail", 0) > 0 for m in MOVES)


def rates(decisions):
    """The local model's unstuck rate against the coded order's. decisions: decisions.jsonl records with an
    "outcome"; source "control" is the coded order, "default" a fallback (SemIf away or slow) counted apart,
    "semif" the model; remembered moves and proof runs' records are left out. weak: None below 50 model decisions, else True unless the model's rate is
    at least the control's + 0.10."""
    out = {name: {"n": 0, "ok": 0} for name in ("model", "control", "fallback")}
    for d in decisions or []:
        if "outcome" not in d or d.get("proof"):
            continue        # a proof run's cases are never control: they would only add model failures
        # by the source of the move: a remembered move (control case or not) is neither the model nor the order
        name = {"semif": "model", "control": "control", "default": "fallback"}.get(d.get("source"))
        if not name:
            continue
        out[name]["n"] += 1
        out[name]["ok"] += 1 if d["outcome"] else 0
    model, control = out["model"], out["control"]
    if model["n"] < 50:
        out["weak"] = None
    else:
        control_rate = control["ok"] / control["n"] if control["n"] else 0.0
        out["weak"] = not (model["ok"] / model["n"] >= control_rate + 0.10 - 1e-9)
    return out
