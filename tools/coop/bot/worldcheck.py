"""Is a mover in the same place on host and guest? (supervisor.compare_world)

The two machines handle bot_dump in different frames, so their dumps are taken up to a frame (~50 ms) apart in game
time; a scripted flying car or ship crosses 40-300 units in that time. A game build that dumps "time" (level.time)
and "pos" (the entity's move, s.pos) lets the guest's copy be carried along its own move to the host's dump time
before the two are compared. It is the guest's dumped centre that is carried, not its move alone: a copy that holds
the host's move but stands somewhere else (the old artus_detention tram) still counts as apart.
Dumps without these fields (older game builds) are compared as before: centre against centre.
"""
import math

LIMIT = 40              # units: further apart than this is a mismatch
GRAVITY = 800           # g_gravity's default, for TR_GRAVITY

TR_STATIONARY, TR_INTERPOLATE, TR_LINEAR, TR_LINEAR_STOP, TR_NONLINEAR_STOP, TR_SINE, TR_GRAVITY = range(7)


def dist(a, b):
    return math.dist(a, b)


def evaluate(tr, at):
    """EvaluateTrajectory (codeJK2/game/bg_misc.cpp) for a dumped move: where it is at game time `at` (ms)."""
    kind, start, duration = tr["type"], tr["time"], tr["duration"]
    base, delta = tr["base"], tr["delta"]
    if kind == TR_LINEAR:
        scale = (at - start) * 0.001
    elif kind == TR_SINE:
        scale = math.sin((at - start) / duration * math.pi * 2) if duration else 0.0
    elif kind == TR_LINEAR_STOP:
        at = min(at, start + duration)
        scale = max(0.0, (at - start) * 0.001)
    elif kind == TR_NONLINEAR_STOP:
        at = min(at, start + duration)
        if at - start > duration or at - start <= 0:
            scale = 0.0
        else:
            scale = duration * 0.001 * math.cos(math.radians(90.0 - 90.0 * (at - start) / duration))
    elif kind == TR_GRAVITY:
        scale = (at - start) * 0.001
    else:                   # TR_STATIONARY, TR_INTERPOLATE (and anything unknown): where it was put
        return list(base)
    result = [base[i] + scale * delta[i] for i in range(3)]
    if kind == TR_GRAVITY:
        result[2] -= 0.5 * GRAVITY * scale * scale
    return result


def has_move(ent):
    return isinstance(ent.get("time"), (int, float)) and isinstance(ent.get("pos"), dict)


def moved_to(guest_ent, host_time):
    """The guest's dumped centre carried along its own move from its dump time to `host_time`;
    its plain centre when the dump has no time or move."""
    center = list(guest_ent["center"])
    if not has_move(guest_ent):
        return center
    there, here = evaluate(guest_ent["pos"], host_time), evaluate(guest_ent["pos"], guest_ent["time"])
    return [center[i] + there[i] - here[i] for i in range(3)]


def where_guest(host_ent, guest_ent):
    """The guest's position to compare with the host's centre (at the host's dump time when both dumps allow)."""
    if has_move(host_ent) and has_move(guest_ent):
        return moved_to(guest_ent, host_ent["time"])
    return list(guest_ent["center"])


def mover_mismatch(host_ent, guest_ent):
    """How far apart the two copies are when that is over LIMIT, else None."""
    gap = dist(host_ent["center"], where_guest(host_ent, guest_ent))
    return gap if gap > LIMIT else None


def record_name(host_ent, last_host_center):
    """(record name, name for the title). A dump with the new fields names the mover by its script name or
    targetname plus its entity number; an unnamed one, or any from an older build, by the host's position
    (last_host_center) as before."""
    classname, targetname = host_ent["classname"], host_ent.get("targetname") or ""
    position = f"{int(last_host_center[0])}_{int(last_host_center[1])}"
    if "scriptName" not in host_ent:
        return f"{classname}{'-' + targetname if targetname else ''}-{position}", targetname
    name = host_ent.get("scriptName") or targetname
    if name:
        return f"{classname}-{name}-{host_ent['num']}", name
    return f"{classname}-{position}", ""
