#!/usr/bin/env python3
"""A level's facts: its objects (doors, panels, triggers, keys, lifts, scripts...) and how they are wired, from the
map's entity lump, every level script it can reach, and optionally a live dump from the game (bot_dump).

  facts.py kejim_base [--live dump.jsonl]      writes bot-state/facts/<map>.json and prints a short summary

Edges are [from, how, to] or [from, how, to, when]: entity indices (the entity lump's order) or "script:<name>"; how
is fires, fires_on_death (an NPC's NPC_target), runs, uses, unlocks, kills, removes or moves. when, on a script's edge, is the list of the script's if
conditions around that command ({"var", "op", "value"}, outermost first); an edge without it is unconditional.

Also: "variables" (each script variable: where it is declared, every set of it with its conditions, "+1" being an
increment, and every if that reads it); per object "mover" (a script-moved object's stops, turns and scripts),
"barrier" (a wall or force field: solid at the start, and what toggles or removes it) and "counter" (how many uses
fire a target_counter). The route planner (plan 3 of the level-facts design) reads this file.
"""
import argparse
import json
import math
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bspents  # noqa: E402
import ibi  # noqa: E402
from common import STATE_DIR, write_json  # noqa: E402

TARGET_KEYS = ("target", "target2", "target3", "target4", "opentarget", "closetarget")
NAME_KEYS = ("targetname", "script_targetname", "NPC_targetname")
LIFTS = {"func_plat", "func_train", "func_bobbing"}       # move by themselves; a func_static moves only by script
CHANGES = {"uses", "fires", "removes", "kills"}            # edges that toggle or take away a barrier


def kind_of(ent):
    cls = ent.get("classname", "").lower()
    if cls == "func_door":
        return "door"
    if cls in ("func_button", "func_usable"):
        return "button"
    if cls.startswith("misc_") and "panel" in cls:
        return "panel"
    if cls.startswith("trigger_"):
        return "trigger"
    if cls in ("target_relay", "target_delay"):
        return "relay"
    if cls == "target_counter":
        return "counter"
    if cls == "target_scriptrunner":
        return "scriptrunner"
    if cls == "target_level_change":
        return "exit"
    if cls.startswith("npc_") or (cls.startswith(("item_", "weapon_", "ammo_")) and ent.get("message")):
        return "key_carrier" if ent.get("message") else "npc"
    if cls.startswith(("item_", "weapon_", "ammo_")):
        return "item"
    if cls in ("func_breakable", "misc_model_breakable"):
        return "breakable"
    if cls in LIFTS and ent.get("targetname"):
        return "lift"
    if cls == "func_wall" and ent.get("targetname"):
        return "barrier"         # toggled when used (START_OFF: not there at first)
    return "other"


def door_facts(ent):
    """The door rule (code/coop/coop_door.cpp) as the map file states it, in words."""
    flags = int(ent.get("spawnflags", "0") or 0)
    health = int(float(ent.get("health", "0") or 0))
    locked = bool(flags & 16)
    if locked:
        opens = "locked: something else unlocks it"
    elif flags & 128:
        opens = "switched off: a script turns it on"
    elif flags & 32:
        opens = "when a player with a key walks up"
    elif not (ent.get("targetname") or health or flags & (64 | 2)):
        opens = "when a player walks up"
    elif flags & 64:
        opens = "with the use key"
    elif health:
        opens = "when shot"
    elif flags & 2:
        opens = "with Force push or pull"
    else:
        opens = "only when something fires it"
    return {"locked": locked, "startOpen": bool(flags & 1), "needsKey": bool(flags & 32), "health": health,
            "opens": opens}


def script_name(value):
    name = value.strip().replace("\\", "/").lower()
    if name.startswith("scripts/"):
        name = name[len("scripts/"):]
    return name[:-4] if name.endswith(".ibi") else name


def load_scripts(entities):
    """Every script an entity names, then every script those run, transitively."""
    todo = [script_name(v) for e in entities for k, v in e.items() if k.lower().endswith("script") and v]
    found = {}
    while todo:
        name = todo.pop()
        if name in found:
            continue
        try:
            found[name] = ibi.summary(ibi.decode(bspents.read_file(f"scripts/{name}.ibi")))
        except (SystemExit, ValueError):
            found[name] = None          # named but missing or unreadable: kept, so it is never taken as harmless
            continue
        todo.extend(script_name(r) for r in found[name]["runs"] + found[name]["attaches"])
    return found


def counter_facts(ent):
    """target_counter: fires its targets after count uses (the game's default 2), then again bounce more times."""
    return {"count": int(float(ent.get("count", "0") or 0)) or 2, "bounce": int(float(ent.get("bounceCount", "0") or 0))}


def variables(scripts):
    """Script variables: declared where, written by which script with what (\"+1\" adds one) under which ifs, read by
    which ifs."""
    out = {}

    def var(name):
        return out.setdefault(name, {"declared_in": [], "writes": [], "reads": []})

    for name, summary in sorted(scripts.items()):
        if not summary:
            continue
        for v in summary.get("declares", []):
            if name not in var(v)["declared_in"]:
                var(v)["declared_in"].append(name)
        for act in summary.get("acts", []):
            if act[1] == "set" and not act[2].upper().startswith("SET_"):
                write = {"script": name, "value": act[3], "when": act[4]}
                if write not in var(act[2])["writes"]:
                    var(act[2])["writes"].append(write)
        for cond in summary.get("reads", []):
            if "var" in cond and not cond["var"].upper().startswith("SET_"):     # SET_*: game state, not a variable
                read = {"script": name, "op": cond["op"], "value": cond["value"]}
                if read not in var(cond["var"])["reads"]:
                    var(cond["var"])["reads"].append(read)
    return out


def _origin(ent):
    try:
        return [float(x) for x in ent.get("origin", "").split()][:3] or None
    except ValueError:
        return None


def _match_live(index, ent, live, taken):
    if not live:
        return None
    model = ent.get("model", "")
    if model.startswith("*"):
        hits = [d for d in live if d.get("model") == model]
    else:
        names = {ent.get(k) for k in NAME_KEYS if ent.get(k)}
        hits = [d for d in live if d.get("classname", "").lower() == ent.get("classname", "").lower()
                and d.get("targetname") in names] if names else []
        if len(hits) != 1:
            origin = _origin(ent)
            hits = []
            if origin:
                near = [(math.dist(origin, d["origin"]), d) for d in live
                        if d.get("classname", "").lower() == ent.get("classname", "").lower() and d.get("origin")]
                near = [x for x in near if x[0] <= 64]
                hits = [min(near, key=lambda x: x[0])[1]] if near else []
    hits = [d for d in hits if d["num"] not in taken]
    if len(hits) >= 1:
        taken.add(hits[0]["num"])
        return hits[0]
    return None


def build_from(map_name, entities, scripts, live):
    by_name = {}
    for index, ent in enumerate(entities):
        for key in NAME_KEYS:
            if ent.get(key):
                by_name.setdefault(ent[key], []).append(index)
    objects, edges, taken = [], [], set()
    for index, ent in enumerate(entities):
        if ent.get("classname") == "worldspawn":
            continue
        kind = kind_of(ent)
        live_ent = _match_live(index, ent, live, taken)
        objects.append({
            "index": index, "num": live_ent["num"] if live_ent else None, "class": ent.get("classname"), "kind": kind,
            "targetname": next((ent[k] for k in NAME_KEYS if ent.get(k)), None),
            "targets": [ent[k] for k in TARGET_KEYS if ent.get(k)],
            "spawnflags": int(ent.get("spawnflags", "0") or 0), "message": ent.get("message"),
            "scripts": {k: script_name(v) for k, v in ent.items() if k.lower().endswith("script") and v},
            "model": ent.get("model"), "origin": (live_ent or {}).get("origin") or _origin(ent),
            "size": (live_ent or {}).get("size"), "door": door_facts(ent) if kind == "door" else None,
            "team": ent.get("team"), "counter": counter_facts(ent) if kind == "counter" else None,
        })
        for key in TARGET_KEYS:
            for to in by_name.get(ent.get(key), []) if ent.get(key) else []:
                edges.append([index, "fires", to])
        for to in by_name.get(ent.get("NPC_target"), []) if ent.get("NPC_target") else []:
            edges.append([index, "fires_on_death", to])      # NPC_spawn.cpp: NPC_target is fired when it is killed
        for key, value in ent.items():
            if key.lower().endswith("script") and value:
                edges.append([index, "runs", f"script:{script_name(value)}"])
    teams = {}
    for o in objects:
        if o["kind"] == "door" and o["team"]:
            teams.setdefault(o["team"], []).append(o["index"])
    for o in objects:
        if o["door"] is not None:
            o["door"]["halves"] = teams.get(o["team"], [o["index"]]) if o["team"] else [o["index"]]   # one door
    carriers = [o for o in objects if o["kind"] == "key_carrier"]
    for panel in (o for o in objects if o["kind"] in ("panel", "door") and o["message"]):
        for carrier in carriers:
            if carrier["message"] == panel["message"]:
                edges.append([carrier["index"], "unlocks", panel["index"]])
    for door in (o for o in objects if o["kind"] == "door" and o["door"]["needsKey"]):
        for carrier in carriers:
            if carrier["message"].lower() == "goodie":   # a goodie key opens any goodie door (the game: Q_stricmp)
                edges.append([carrier["index"], "unlocks", door["index"]])
    by_index = {o["index"]: o for o in objects}
    for name, summary in scripts.items():
        if not summary:
            continue
        if "acts" in summary:
            for act in summary["acts"]:
                if act[1] in ("use", "kill", "remove"):
                    for to in by_name.get(act[2], []):
                        edges.append([f"script:{name}", act[1] + "s", to] + ([act[4]] if act[4] else []))
        else:
            for how in ("uses", "kills", "removes"):
                for target in summary[how]:
                    for to in by_name.get(target, []):
                        edges.append([f"script:{name}", how, to])
        _movers(name, summary, entities, by_name, by_index, edges)
        for run in summary["runs"]:
            edges.append([f"script:{name}", "runs", f"script:{script_name(run)}"])
        for attached in summary.get("attaches", []):
            edges.append([f"script:{name}", "runs", f"script:{script_name(attached)}"])
    aimed = {e.get("target") for e in entities if e.get("classname", "").lower() == "misc_camera" and e.get("target")}
    for o in objects:
        if o["kind"] == "lift" and o["class"].lower() == "func_train" and o["targetname"] in aimed:
            o["kind"] = "other"           # what a security camera follows, not something to ride
        if o["kind"] == "barrier":
            changed = []
            for e in edges:
                if e[2] == o["index"] and e[1] in CHANGES and [e[0], e[1]] not in changed:
                    changed.append([e[0], e[1]])
            o["barrier"] = {"solid": not o["spawnflags"] & 1, "changed_by": changed}
        else:
            o.setdefault("barrier", None)
        o.setdefault("mover", None)
    return {"map": map_name, "built": time.strftime("%Y-%m-%d %H:%M:%S"), "objects": objects, "scripts": scripts,
            "variables": variables(scripts), "edges": edges}


def _movers(name, summary, entities, by_name, by_index, edges):
    """A script's move and rotate commands: what they move becomes a mover, with its stops (a tag's position, or the
    position given) and turns."""
    for act in summary.get("acts", []):
        if act[1] not in ("move", "rotate") or not act[0]:
            continue
        for index in by_name.get(act[0], []):
            o = by_index.get(index)
            if not o:
                continue
            if o["kind"] in ("other", "lift", "barrier"):
                o["kind"] = "mover"       # a button, breakable or door a script moves keeps its kind
            m = o.get("mover") or {"stops": [], "turns": [], "moved_by": []}
            o["mover"] = m
            where = act[2]
            if act[1] == "rotate":
                entry, into = where, m["turns"]
            elif isinstance(where, str) and where.startswith("tag:"):
                tag = where[4:]
                spot = next((_origin(entities[i]) for i in by_name.get(tag, [])
                             if entities[i].get("classname", "").lower() == "ref_tag"), None)
                entry, into = {"tag": tag, "origin": spot}, m["stops"]
            else:
                entry, into = {"origin": where}, m["stops"]
            if entry not in into:
                into.append(entry)
            if name not in m["moved_by"]:
                m["moved_by"].append(name)
            if [f"script:{name}", "moves", index] not in edges:
                edges.append([f"script:{name}", "moves", index])


def build(map_name, live_dump=None):
    entities = bspents.entities(map_name)
    return build_from(map_name, entities, load_scripts(entities), live_dump)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("map")
    parser.add_argument("--live", help="a bot_dump file (JSON lines) to add live entity numbers and positions")
    args = parser.parse_args()
    live = None
    if args.live:
        with open(args.live) as f:
            live = [d for d in (json.loads(line) for line in f if line.strip()) if "num" in d]
    result = build(args.map, live)
    os.makedirs(f"{STATE_DIR}/facts", exist_ok=True)
    write_json(f"{STATE_DIR}/facts/{args.map}.json", result)
    count = {}
    for o in result["objects"]:
        count[o["kind"]] = count.get(o["kind"], 0) + 1
    missing = [n for n, s in result["scripts"].items() if s is None]
    print(f"{args.map}: {len(result['objects'])} objects {count}, {len(result['scripts'])} scripts"
          f"{f' ({len(missing)} missing)' if missing else ''}, {len(result['edges'])} edges")


if __name__ == "__main__":
    main()
