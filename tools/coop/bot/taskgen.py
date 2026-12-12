#!/usr/bin/env python3
"""Writes, for a level, the list of tasks a player must do to finish it, and a draft route that does them.

  taskgen.py kejim_base            tools/bot/tasks/kejim_base.json and tools/bot/tasks/kejim_base.route.json
  taskgen.py --all                 every campaign level; prints tasks and guesses per level
  taskgen.py kejim_base --dump d   use this bot_dump (else the newest bot-runs/*/<map>-host-ents.jsonl)

How (the file format is the task contract, tools/bot/tasks/README in the dashboard's words):
1. The level's wiring from facts.py: entities, the scripts they reach, and the edges between them.
2. Goals: the target_level_change to the next campaign level, and every objective this level shows (the scripts'
   SET_OBJECTIVE_SHOW); for each, the scripts that set it SUCCEEDED.
3. Each goal is followed backwards (who fires, uses or runs it) until something a player does: touch a trigger, press a
   button or panel (and take the key it needs), kill an NPC (NPC_target, deathscript), break a breakable. A spawnscript
   of something there from the start is the level's own doing (no task). A script `if` on a variable written by +1
   presses (the kejim_post code wheels) becomes that many presses.
4. Gates: locked doors, doors only something fires, solid func_walls. The waypoint graph of a live dump is flooded from
   the spawn with the gates' links cut; the reachable task nearest along the graph comes next, its gates open, and so on.
   A gate standing between the flood and a pending task brings in the tasks that open it.
5. A walkthrough (tasks/walkthrough/<map>.md) adds the tasks it names that the wiring did not give (confidence
   walkthrough) and orders tasks it names in its own order where the wiring leaves the order free.
Anything it cannot place goes in with confidence "guess" and a note. Nothing is dropped silently.
"""
import argparse
import glob
import heapq
import json
import math
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bspents  # noqa: E402
import facts  # noqa: E402
import offgraph  # noqa: E402
from common import CAMPAIGN, RUNS_DIR  # noqa: E402

TASKS_DIR = os.path.join(HERE, "tasks")
START_INACTIVE = 128        # a trigger's spawnflags: off until a target_activate (g_trigger.cpp)
INACTIVE_WAIT = 8           # seconds before pressing one: what switches it on usually runs a script first
WALK_DIR = os.path.join(TASKS_DIR, "walkthrough")

# objectives.h objectiveNumber_t, in enum order (the number is the index; the state file's "objectives" ids)
OBJECTIVES = (
    "KEJIM_POST_OBJ1 KEJIM_POST_OBJ2 KEJIM_BASE_OBJ1 KEJIM_BASE_OBJ2 KEJIM_BASE_OBJ3 ARTUS_MINE_OBJ1 ARTUS_MINE_OBJ2 "
    "ARTUS_MINE_OBJ3 ARTUS_DETENTION_OBJ1 ARTUS_DETENTION_OBJ2 ARTUS_TOPSIDE_OBJ1 ARTUS_TOPSIDE_OBJ2 YAVIN_TEMPLE_OBJ1 "
    "YAVIN_TRIAL_OBJ1 YAVIN_TRIAL_OBJ2 NS_STREETS_OBJ1 NS_STREETS_OBJ2 NS_STREETS_OBJ3 NS_HIDEOUT_OBJ1 NS_HIDEOUT_OBJ2 "
    "NS_STARPAD_OBJ1 NS_STARPAD_OBJ2 NS_STARPAD_OBJ3 NS_STARPAD_OBJ4 NS_STARPAD_OBJ5 BESPIN_UNDERCITY_OBJ1 "
    "BESPIN_UNDERCITY_OBJ2 BESPIN_STREETS_OBJ1 BESPIN_STREETS_OBJ2 BESPIN_PLATFORM_OBJ1 BESPIN_PLATFORM_OBJ2 "
    "CAIRN_BAY_OBJ1 CAIRN_BAY_OBJ2 CAIRN_ASSEMBLY_OBJ1 CAIRN_REACTOR_OBJ1 CAIRN_REACTOR_OBJ2 CAIRN_DOCK1_OBJ1 "
    "CAIRN_DOCK1_OBJ2 DOOM_COMM_OBJ1 DOOM_COMM_OBJ2 DOOM_COMM_OBJ3 DOOM_DETENTION_OBJ1 DOOM_DETENTION_OBJ2 "
    "DOOM_SHIELDS_OBJ1 DOOM_SHIELDS_OBJ2 YAVIN_SWAMP_OBJ1 YAVIN_SWAMP_OBJ2 YAVIN_CANYON_OBJ1 YAVIN_CANYON_OBJ2 "
    "YAVIN_COURTYARD_OBJ1 YAVIN_COURTYARD_OBJ2 YAVIN_FINAL_OBJ1 KEJIM_POST_OBJ3 KEJIM_POST_OBJ4 KEJIM_POST_OBJ5 "
    "ARTUS_DETENTION_OBJ3 DOOM_COMM_OBJ4 DOOM_SHIELDS_OBJ3 DEMO_OBJ1 DEMO_OBJ2 DEMO_OBJ3 DEMO_OBJ4").split()
OBJECTIVE_ID = {name: i for i, name in enumerate(OBJECTIVES)}

# script keys (BSET_*) that run when an NPC meets the player, rather than when something fires it
MEET_KEYS = {"awakescript", "angerscript", "attackscript", "victoryscript", "lostenemyscript", "painscript",
             "fleescript", "delayedscript", "blockedscript", "ffirescript", "ffdeathscript", "mindtrickscript"}
TRIGGERS = {"trigger_multiple", "trigger_once", "trigger_bidirectional", "trigger_entdist", "trigger_location"}
NPC_ONLY, USE_BUTTON, INACTIVE = 16, 4, 128
PLAYER_USE = 64
NEAR_TRIGGER = 384          # a door opened by a touch trigger this close opens as players walk up: no task


# ------------------------------------------------------------------ inputs

def newest_dump(map_name):
    dumps = glob.glob(f"{RUNS_DIR}/*/{map_name}-host-ents.jsonl")
    return max(dumps, key=os.path.getmtime) if dumps else None


def read_dump(path):
    """(entities by num, waypoint graph) of a bot_dump file; ([], []) without one."""
    ents, graph = [], []
    if not path or not os.path.exists(path):
        return ents, graph
    with open(path) as f:
        for line in f:
            if line.startswith('{"num"'):
                ents.append(json.loads(line))
            elif line.startswith('{"node"'):
                graph.append(json.loads(line))
    return ents, graph


def objective_names(scripts, map_name):
    """{name: {"show": [scripts], "succeed": [(script, conditions)], "fail": [...]}} for the objectives this level's
    scripts show or complete (hiding the last level's objectives does not count)."""
    out = {}
    prefix = map_name.upper() + "_OBJ"
    for name, summary in scripts.items():
        for act in (summary or {}).get("acts", []):
            if act[1] != "set" or not str(act[2]).upper().startswith("SET_OBJECTIVE_"):
                continue
            what, obj = act[2].upper(), str(act[3]).upper()
            if what == "SET_OBJECTIVE_HIDE":
                continue
            entry = out.setdefault(obj, {"show": [], "succeed": [], "fail": []})
            if what == "SET_OBJECTIVE_SHOW":
                entry["show"].append(name)
            elif what == "SET_OBJECTIVE_SUCCEEDED":
                entry["succeed"].append((name, act[4]))
            elif what == "SET_OBJECTIVE_FAILED":
                entry["fail"].append(name)
    # keep this level's objectives, and any other one it both shows and completes
    return {k: v for k, v in out.items() if k.startswith(prefix) or (v["show"] and v["succeed"])}


# ------------------------------------------------------------------ the wiring, backwards

class Wiring:
    """facts.py's objects and edges with the reverse lookups the backward search needs."""

    def __init__(self, map_name, entities, scripts, live):
        self.map = map_name
        self.entities = entities
        self.facts = facts.build_from(map_name, entities, scripts, live)
        self.scripts = self.facts["scripts"]
        self.objects = {o["index"]: o for o in self.facts["objects"]}
        self.live = {e["num"]: e for e in (live or [])}
        self.into = {}
        for edge in self.facts["edges"]:
            self.into.setdefault(edge[2], []).append(edge)
        self.by_name = {}
        for o in self.facts["objects"]:
            for key in facts.NAME_KEYS:
                if entities[o["index"]].get(key):
                    self.by_name.setdefault(entities[o["index"]][key], []).append(o["index"])
        # scripts a `set SET_xSCRIPT` hands to an entity: script -> [(setter script, key, target name)]
        self.attached = {}
        for name, summary in self.scripts.items():
            for act in (summary or {}).get("acts", []):
                if act[1] == "set" and str(act[2]).upper().endswith("SCRIPT") and act[3] and \
                        str(act[3]).lower() != "null":
                    self.attached.setdefault(facts.script_name(act[3]), []).append(
                        (name, str(act[2]).lower().replace("set_", ""), act[0]))

    def ent(self, index):
        return self.entities[index] if isinstance(index, int) else {}

    def cls(self, index):
        return self.ent(index).get("classname", "").lower()

    def flags(self, index):
        try:
            return int(self.ent(index).get("spawnflags", "0") or 0)
        except ValueError:
            return 0

    def num(self, index):
        o = self.objects.get(index)
        return o and o.get("num")

    def position(self, index):
        """Where the thing is: the live centre of a brush (the map file has no origin for one), else its origin."""
        o = self.objects.get(index)
        if not o:
            return None
        live = self.live.get(o.get("num")) if o.get("num") is not None else None
        if live and any(live.get("size", [0])):
            return [round(c) for c in live["center"]]
        origin = facts._origin(self.ent(index))
        if origin:
            return [round(c) for c in origin]
        if live and any(live.get("origin", [0])):
            return [round(c) for c in live["origin"]]
        return None

    def size(self, index):
        o = self.objects.get(index)
        live = self.live.get(o.get("num")) if o and o.get("num") is not None else None
        return live.get("size") if live and any(live.get("size", [0])) else None

    def keys_of(self, index, script):
        return [k.lower() for k, v in self.ent(index).items() if k.lower().endswith("script") and v
                and facts.script_name(v) == script]

    def spawns_at_start(self, index):
        """An NPC spawner with a name waits to be used; everything else is there from the start."""
        ent = self.ent(index)
        if self.cls(index).startswith("npc_"):
            return not (ent.get("targetname") or ent.get("NPC_targetname")) or bool(self.flags(index) & 0)
        return True

    def label(self, index):
        if isinstance(index, str):
            return index
        ent = self.ent(index)
        name = next((ent[k] for k in facts.NAME_KEYS if ent.get(k)), "")
        return f"{ent.get('classname')}#{index}" + (f"({name})" if name else "")


class Planner:
    """Turns goals into player tasks by following the wiring backwards."""

    def __init__(self, wiring):
        self.w = wiring
        self.tasks = {}          # key -> task (dict); key is (kind, entity index[, extra])
        self.order = []          # keys in creation order
        self.memo = {}
        self.writers = set()     # scripts that count a variable some `if` reads (a combo counted by its own script)

    # one task per (kind, thing)
    def task(self, kind, index, title, confidence, needs=(), note=None, extra=None, **more):
        key = (kind, index, extra)
        t = self.tasks.get(key)
        if t is None:
            t = {"key": key, "kind": kind, "index": index, "title": title, "confidence": confidence,
                 "needs": [], "notes": []}
            t.update(more)
            self.tasks[key] = t
            self.order.append(key)
        for n in needs:
            if n != key and n not in t["needs"]:
                t["needs"].append(n)
        if note and note not in t["notes"]:
            t["notes"].append(note)
        return key

    def how(self, node, stack=()):
        """The tasks that make `node` (an entity index or "script:<name>") happen: (task keys, confidence, notes).
        An empty list with confidence "auto" means the level does it by itself."""
        if node in self.memo:
            return self.memo[node]
        if node in stack or len(stack) > 40:
            return None
        result = self._how(node, stack + (node,))
        if result is not None:
            self.memo[node] = result
        return result

    def _how(self, node, stack):
        w = self.w
        if isinstance(node, str):
            return self._how_script(node, stack)
        cls, flags = w.cls(node), w.flags(node)
        label = w.label(node)
        if cls in TRIGGERS and not flags & NPC_ONLY:
            needs = []
            notes = []
            if flags & INACTIVE:
                act = self._best_incoming(node, stack, only=("target_activate",))
                if act:
                    needs += act[0]
                else:
                    notes.append(f"{label} starts inactive and nothing found that activates it")
            if flags & USE_BUTTON:
                key = self.task("use", node, f"Press use at the switch for {self.effect(node)}",
                                "entity", needs, notes[0] if notes else None)
            else:
                key = self.task("touch", node, f"Walk into the trigger for {self.effect(node)}",
                                "entity", needs, notes[0] if notes else None)
            return [key], "entity", notes
        if cls in TRIGGERS and flags & NPC_ONLY:
            return self._follow(node, stack, f"{label} is for NPCs only: an NPC walks into it")
        if cls == "misc_security_panel":
            needs = []
            notes = []
            carriers = [e[0] for e in w.into.get(node, []) if e[1] == "unlocks"]
            for c in carriers:
                needs.append(self.take_key(c, stack))
            if not carriers:
                notes.append(f"no NPC or item carries the key '{w.ent(node).get('message')}'")
            if flags & INACTIVE:
                act = self._best_incoming(node, stack, only=("target_activate",))
                if act:
                    needs += act[0]
            key = self.task("use", node, f"Use the {w.ent(node).get('message') or 'keyless'} security panel to "
                            f"open {self.effect(node)}",
                            "entity", needs, notes[0] if notes else None)
            return [key], "entity", notes
        if cls in ("func_usable", "func_button") and (flags & PLAYER_USE or cls == "func_button"):
            needs = []
            if flags & INACTIVE:
                act = self._best_incoming(node, stack, only=("target_activate",))
                if act:
                    needs += act[0]
            key = self.task("use", node, f"Press the {'button' if cls == 'func_button' else 'switch'} "
                            f"for {self.effect(node)}", "entity", needs)
            return [key], "entity", []
        if cls in BREAKABLES and not w.ent(node).get("targetname"):
            key = self.task("shoot", node, self.break_title(node), "entity")
            return [key], "entity", []
        if cls == "target_counter":
            return self.counter(node, stack)
        if cls.startswith(("item_", "weapon_", "holocron_", "ammo_")):
            # picking it up fires its targets
            key = self.task("take", node, f"Pick up the {human(cls.split('_', 1)[1])}{self.called(node)}", "entity")
            return [key], "entity", []
        if cls in ("info_player_start", "worldspawn"):
            return [], "auto", [f"{w.label(node)} fires it when the level starts"]
        # everything else is made to happen by what fires, uses or runs it
        return self._follow(node, stack, None)

    def counter(self, node, stack):
        """A target_counter fires after `count` uses: every way into it is needed (up to the count). Deaths alone
        make one task, "kill the N"."""
        w = self.w
        count = int(float(w.ent(node).get("count", "0") or 0)) or 2
        ways = [e for e in w.into.get(node, []) if e[1] in ("fires", "fires_on_death", "uses")]
        if not ways:
            return self._follow(node, stack, None)
        if all(e[1] == "fires_on_death" for e in ways):
            spots = [w.position(e[0]) for e in ways if w.position(e[0])]
            needs = []
            for e in ways:
                if not w.spawns_at_start(e[0]):
                    got = self._best_incoming(e[0], stack)
                    if got:
                        needs += [k for k in got[0] if k not in needs]
            names = sorted({human(w.ent(e[0]).get("NPC_targetname") or w.ent(e[0]).get("targetname") or
                                  w.cls(e[0])[4:]) for e in ways})
            key = self.task("kill", node, f"Kill {count} of the {len(ways)} enemies counted by "
                            f"{human(w.ent(node).get('targetname') or 'a counter')} ({', '.join(names[:4])})",
                            "entity", needs, note=f"a target_counter: {count} deaths fire {self.effect(node)}",
                            place=[round(sum(c[i] for c in spots) / len(spots)) for i in range(3)] if spots else None)
            return [key], "entity", []
        tasks, conf, notes = [], "entity", []
        for e in ways[:count]:
            got = self._via(e, stack)
            if got:
                tasks += [k for k in got[0] if k not in tasks]
                conf = "guess" if got[1] == "guess" else conf
                notes += got[2]
        if len(ways) < count:
            notes.append(f"{w.label(node)} needs {count} uses, {len(ways)} ways in: some are used more than once")
        return tasks, conf, notes

    def _follow(self, node, stack, note):
        best = self._best_incoming(node, stack)
        if best:
            tasks, conf, notes = best
            return tasks, conf, ([note] if note else []) + notes
        w = self.w
        cls = w.cls(node)
        if cls == "func_door" and not w.ent(node).get("targetname"):
            d = (w.objects.get(node) or {}).get("door") or {}
            if d.get("opens") == "when a player walks up" and any(w.ent(node).get(k) for k in facts.TARGET_KEYS):
                key = self.task("touch", node, f"Walk up to the door at {self.near_words(node)}: it opens and sets "
                                f"off {self.effect(node)}", "entity")
                return [key], "entity", []
            return [], "auto", []
        if cls in BREAKABLES:
            key = self.task("shoot", node, self.break_title(node), "entity")
            return [key], "entity", []
        why = note or f"nothing found that fires {w.label(node)}"
        key = self.task("wait", node, f"Get {self.thing_words(node)} to happen (unknown how)", "guess", note=why)
        return [key], "guess", [why]

    def _best_incoming(self, node, stack, only=None):
        """The best way among the edges into `node`: player tasks first, then the level by itself, then guesses."""
        w = self.w
        options = []
        for edge in w.into.get(node, []):
            src, how = edge[0], edge[1]
            if how in ("kills", "removes", "moves", "unlocks"):
                continue
            if only and w.cls(src) not in only:
                continue
            got = self._via(edge, stack)
            if got is None:
                continue
            options.append(got)
        if isinstance(node, str):
            for setter, key, target in w.attached.get(node[len("script:"):], []):
                got = self._attached(setter, key, target, stack)
                if got:
                    options.append(got)
        if not options:
            return None
        rank = {"script": 0, "entity": 0, "walkthrough": 1, "auto": 2, "guess": 3}
        # a cutscene's skip script also fires what the cutscene does: prefer the way that does not skip
        options.sort(key=lambda o: (rank[o[1]], any("skip" in n for n in o[2]), len(o[0])))
        return options[0]

    def _via(self, edge, stack):
        w = self.w
        src, how = edge[0], edge[1]
        cond = edge[3] if len(edge) > 3 else None
        extra = []
        if isinstance(src, str) and "_skip" in src:
            extra.append(f"via {src[len('script:'):]} (a cutscene's skip)")
        if how == "fires_on_death":
            return self.kill(src, stack, f"its death fires {w.label(edge[2])}")
        if how == "runs" and isinstance(src, int):
            keys = w.keys_of(src, edge[2][len("script:"):]) or ["usescript"]
            if "deathscript" in keys:
                return self.kill(src, stack, f"its deathscript runs {edge[2][len('script:'):]}")
            if "spawnscript" in keys:
                if w.spawns_at_start(src):
                    return [], "auto", [f"{w.label(src)} runs it when the level starts"]
                return self.how(src, stack)
            if set(keys) & MEET_KEYS:
                key = self.task("walk", src, f"Meet {self.thing_words(src)}", "guess",
                                note=f"{'/'.join(sorted(set(keys) & MEET_KEYS))} of {w.label(src)}")
                return [key], "guess", []
        got = self.how(src, stack)
        if got is None:
            return None
        tasks, conf, notes = got
        if cond:
            more = self.conditions(cond, stack)
            if not (isinstance(src, str) and src[len("script:"):] in self.writers):
                self.after(tasks, more[0])
            tasks = tasks + more[0]
            if more[1] == "guess":
                conf = "guess"
            notes = notes + more[2]
        return tasks, conf, notes + extra

    def _attached(self, setter, key, target, stack):
        w = self.w
        targets = w.by_name.get(target, []) if target else []
        before = self.how(f"script:{setter}", stack)
        if before is None:
            return None
        if key == "deathscript" and targets:
            killed = self.kill(targets[0], stack, f"{setter} gives it a deathscript")
            if killed:
                return before[0] + killed[0], killed[1], before[2] + killed[2]
        if key == "usescript" and targets:
            used = self.how(targets[0], stack)
            if used:
                return before[0] + used[0], used[1], before[2] + used[2]
        return before[0], "guess" if before[1] != "auto" else "guess", before[2] + [
            f"{setter} hands it to {target or 'itself'} as its {key}"]

    def _how_script(self, node, stack):
        best = self._best_incoming(node, stack)
        if best:
            return best
        why = f"nothing found that runs {node[len('script:'):]}"
        key = self.task("wait", node, f"Get the script {node[len('script:'):]} to run (unknown how)", "guess", note=why)
        return [key], "guess", [why]

    def conditions(self, conds, stack):
        """A script's `if var == N` around a goal: what sets var to N. One script adding 1 (a code wheel) is pressed N
        times; N different scripts adding 1 (three combos counted) each run once; a script setting N runs; else a
        guess."""
        w = self.w
        tasks, conf, notes = [], "script", []
        for c in conds:
            var = c.get("var") if isinstance(c, dict) else None
            if not var:
                notes.append(f"under the condition {c}")
                conf = "guess"
                continue
            writes = w.facts["variables"].get(var, {}).get("writes", [])
            incs = []
            for x in writes:
                if str(x["value"]).startswith("+") and x["script"] not in incs:
                    incs.append(x["script"])
            want = c.get("value")
            self.writers |= set(incs)
            if c.get("op") == "==" and isinstance(want, float) and incs:
                count = int(want)
                if count == 0:
                    notes.append(f"{var} stays 0: not pressed")
                    continue
                if len(incs) == 1:
                    got = self.how(f"script:{incs[0]}", stack)
                    if got is None:
                        continue
                    for k in got[0]:
                        t = self.tasks[k]
                        if t["kind"] == "use":
                            t["presses"] = count
                            t["title"] = re.sub(r"^Press (use at )?the (switch|button)",
                                                f"Press use {count} time{'s' if count > 1 else ''} at the \\2",
                                                t["title"])
                        n = f"{var} must be {count}: {count} press{'es' if count > 1 else ''}"
                        if n not in t["notes"]:
                            t["notes"].append(n)
                    tasks += got[0]
                    continue
                if len(incs) >= count:
                    for script in incs[:count] if len(incs) == count else incs:
                        got = self.how(f"script:{script}", stack)
                        if got:
                            tasks += got[0]
                    if len(incs) > count:
                        notes.append(f"{var} must reach {count}: {len(incs)} scripts add to it, all taken")
                    continue
            setters = [x for x in writes if str(x["value"]) == str(want) or _num(x["value"]) == _num(want)]
            if c.get("op") == "==" and setters:
                got = self.how(f"script:{setters[0]['script']}", stack)
                if got:
                    tasks += got[0]
                    notes += got[2]
                    continue
            notes.append(f"needs {var} {c.get('op')} {want}; no writer found")
            conf = "guess"
        return tasks, conf, notes

    def after(self, actions, first):
        """The tasks in `actions` wait for the tasks in `first` (a combo entered after its wheels are set)."""
        for k in actions:
            for f in first:
                if f != k and f not in self.tasks[k]["needs"] and k not in self.tasks[f]["needs"]:
                    self.tasks[k]["needs"].append(f)

    def kill(self, index, stack, why):
        w = self.w
        needs, notes = [], []
        if not w.spawns_at_start(index):
            spawned = self._best_incoming(index, stack)
            if spawned:
                needs += spawned[0]
            else:
                notes.append(f"nothing found that spawns {w.label(index)}")
        name = w.ent(index).get("NPC_type") or w.cls(index)[4:] or "enemy"
        key = self.task("kill", index, f"Kill the {name.lower()}{self.called(index)}", "entity", needs,
                        note=why)
        return [key], "entity", notes

    def take_key(self, carrier, stack):
        w = self.w
        ent = w.ent(carrier)
        needs = []
        if w.cls(carrier).startswith("npc_"):
            if not w.spawns_at_start(carrier):
                spawned = self._best_incoming(carrier, stack)
                if spawned:
                    needs += spawned[0]
            who = (ent.get("NPC_type") or w.cls(carrier)[4:]).lower()
            dead = "dead" in (ent.get("spawnscript") or "").lower()
            title = f"Take the {ent.get('message')} key from the {who}{self.called(carrier)}" + \
                ("" if dead else " (kill it first)") + (" (a body; it appears with " + human(
                    ent.get("targetname") or "") + ")" if dead and ent.get("targetname") else "")
        else:
            title = f"Take the {ent.get('message')} key{self.called(carrier)}"
        return self.task("take", carrier, title, "entity", needs,
                         note="the key drops where the carrier dies: the panel's door check confirms it")

    # words for titles
    def break_title(self, index):
        what = BREAKABLES.get(self.w.cls(index), "breakable")
        if any(self.w.ent(index).get(k) for k in facts.TARGET_KEYS):
            return f"Break the {what} for {self.effect(index)}"
        return f"Break the {what} at {self.near_words(index)}"

    def near_words(self, index):
        w = self.w
        name = next((w.ent(index)[k] for k in facts.NAME_KEYS if w.ent(index).get(k)), None)
        p = w.position(index)
        where = f"({p[0]} {p[1]} {p[2]})" if p else "(no position)"
        return f"{name} {where}" if name else where

    def called(self, index):
        name = next((self.w.ent(index)[k] for k in facts.NAME_KEYS if self.w.ent(index).get(k)), None)
        return f" ({human(name)})" if name else ""

    def effect(self, index, depth=0):
        """What a switch or trigger sets off, in words: the door, script or thing it fires first."""
        w = self.w
        ent = w.ent(index) if isinstance(index, int) else {}
        for key in facts.TARGET_KEYS:
            name = ent.get(key)
            if not name:
                continue
            for to in w.by_name.get(name, []):
                cls = w.cls(to)
                if cls == "func_door":
                    return f"the door {human(name)}"
                if cls == "target_level_change":
                    return f"the level exit to {w.ent(to).get('mapname')}"
                runs = next((v for k, v in w.ent(to).items() if k.lower() == "usescript" and v), None)
                if cls == "target_scriptrunner" and runs:
                    return f"{human(runs.split('/')[-1])} ({human(name)})"
                if cls in ("target_relay", "target_delay") and depth < 3:
                    deeper = self.effect(to, depth + 1)
                    if not deeper.startswith("something"):
                        return deeper
                if cls.startswith("npc_"):
                    return f"the {human(name)} NPCs"
            return human(name)
        script = next((v for k, v in ent.items() if k.lower() == "usescript" and v), None)
        if script:
            return human(script.split("/")[-1])
        p = w.position(index) if isinstance(index, int) else None
        return f"something at ({p[0]} {p[1]} {p[2]})" if p else "something"

    def thing_words(self, index):
        return self.w.label(index)


BREAKABLES = {"func_breakable": "breakable wall", "func_glass": "window", "misc_model_breakable": "breakable object",
              "misc_exploding_crate": "exploding crate"}


def human(name):
    return re.sub(r"[_]+", " ", str(name)).strip()


def _num(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


# ------------------------------------------------------------------ space: the waypoint graph and gates

def segment_hits_box(a, b, mins, maxs):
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


class Graph:
    def __init__(self, nodes):
        # copies: joins and bridges added while planning stay in this graph, not in the caller's nodes
        self.nodes = {n["node"]: dict(n, edges=list(n.get("edges", []))) for n in nodes}
        self.pos = {n["node"]: n["origin"] for n in nodes}
        self.walk_cut = {}      # walk map link (a, b) -> entity numbers of the gates on it
        self.walk_legs = {}     # walk map link (a, b) -> [[x, y, z, how], ...]
        self.walk_fallback = set()  # walk map links over a landing the settle check refused (its fallback pass)
        self.since = {}         # a link joined across an opened gate -> the ordering's step from which it is there

    def attach(self, doc):
        """The walk map (walkmap.py): its dead waypoint links out, its links between pieces in. Returns
        (dead links dropped, links added)."""
        dead = added = 0
        for a, b, _ in (doc or {}).get("dead", []):
            for x, y in ((a, b), (b, a)):
                if x in self.nodes and y in self.nodes[x]["edges"]:
                    self.nodes[x]["edges"].remove(y)
                    dead += 1
        for link in (doc or {}).get("links", []):
            a, b = link["a"], link["b"]
            if a not in self.nodes or b not in self.nodes:
                continue
            ways = [(a, b, link["legs"], link["cut_by"])]
            if link.get("both"):
                from walkmap import reverse_legs
                ways.append((b, a, link.get("back") or reverse_legs(link["legs"]),
                             link.get("back_cut_by", link["cut_by"])))
            for x, y, legs, cuts in ways:
                if y not in self.nodes[x]["edges"]:
                    self.nodes[x]["edges"].append(y)
                    added += 1
                self.walk_cut[(x, y)] = set(cuts)
                self.walk_legs[(x, y)] = legs
                if link.get("fallback"):
                    self.walk_fallback.add((x, y))
        return dead, added

    def walk_through(self, num):
        """The walk map links a gate (entity number) cuts."""
        return {k for k, nums in self.walk_cut.items() if num in nums}

    def links_through(self, center, size, margin=2):
        mins = [c - s / 2 - margin for c, s in zip(center, size)]
        maxs = [c + s / 2 + margin for c, s in zip(center, size)]
        out = set()
        for a, n in self.nodes.items():
            for b in n.get("edges", []):
                if b != a and b in self.nodes and segment_hits_box(self.pos[a], self.pos[b], mins, maxs):
                    out.add((a, b))
        return out

    def reach(self, starts, cut=frozenset()):
        seen = {s for s in starts if s in self.nodes}
        queue = list(seen)
        while queue:
            a = queue.pop()
            for b in self.nodes[a].get("edges", []):
                if b in self.nodes and b not in seen and (a, b) not in cut:
                    seen.add(b)
                    queue.append(b)
        return seen

    def nearest(self, p, among=None, box=None):
        """The waypoint for a place: one inside the box (a trigger) if any, else the nearest, height counted double."""
        if p is None or not self.nodes:
            return None
        pool = among if among is not None else self.nodes.keys()
        if box:
            mins, maxs = box
            inside = [n for n in pool if all(mins[i] - 16 <= self.pos[n][i] <= maxs[i] + 16 for i in range(3))]
            if inside:
                return min(inside, key=lambda n: math.dist(self.pos[n], p))
        best, best_d = None, 1e18
        for n in pool:
            q = self.pos[n]
            d = math.hypot(q[0] - p[0], q[1] - p[1]) + 2 * abs(q[2] - p[2])
            if d < best_d:
                best, best_d = n, d
        return best

    def path(self, a, b, cut=frozenset(), wet=frozenset(), wet_cost=0.0):
        """Shortest waypoint path a -> b (node list), or None. A waypoint in `wet` (in a hurt volume) costs
        `wet_cost` more to step onto."""
        if a is None or b is None:
            return None
        dist, prev, heap = {a: 0.0}, {}, [(0.0, a)]
        while heap:
            d, n = heapq.heappop(heap)
            if n == b:
                out = [b]
                while out[-1] != a:
                    out.append(prev[out[-1]])
                return out[::-1]
            if d > dist.get(n, 1e18):
                continue
            for m in self.nodes[n].get("edges", []):
                if m not in self.nodes or (n, m) in cut or m == n:
                    continue
                nd = d + math.dist(self.pos[n], self.pos[m]) + (wet_cost if m in wet else 0.0)
                if nd < dist.get(m, 1e18):
                    dist[m], prev[m] = nd, n
                    heapq.heappush(heap, (nd, m))
        return None


def place_ok(graph, node, p, limit=200):
    """A waypoint stands for a place only when it is close to it."""
    if node is None or p is None:
        return False
    q = graph.pos[node]
    return math.hypot(q[0] - p[0], q[1] - p[1]) <= limit and abs(q[2] - p[2]) <= 160


def solid_wall(w, index):
    """A brush entity solid to players in the live dump and big enough to stand in a doorway."""
    num, size = w.num(index), w.size(index)
    live = w.live.get(num) if num is not None else None
    return bool(live and live.get("contents", 0) & 1 and size and max(size[0], size[1]) >= 64 and size[2] >= 64)


def gates(wiring, planner):
    """The things that stop a player until something opens them: {index: {"links", "how", "what"}}. A door that a
    touch trigger close to it opens (players open it by walking up) is no gate."""
    w = wiring
    out = {}
    for index, o in w.objects.items():
        how = None
        if o["kind"] == "door" and o["door"]:
            d = o["door"]
            if d["startOpen"]:
                continue
            if d["locked"] or d["opens"].startswith(("only when", "switched off", "when a player with a key")):
                how = "door"
            elif d["opens"] == "when shot":
                how = "shoot"
        elif o["kind"] == "barrier" and o.get("barrier") and o["barrier"]["solid"] and o["barrier"]["changed_by"]:
            how = "barrier"
        elif o["class"] in ("func_breakable", "func_glass") and not o["targetname"]:
            how = "break"
        elif o["class"] == "func_usable" and o["targetname"] and not w.flags(index) & (PLAYER_USE | 1) and \
                w.into.get(index) and solid_wall(w, index):
            how = "barrier"     # a force field: a solid func_usable a script or switch turns off
        if not how:
            continue
        center, size = w.position(index), w.size(index)
        if not center or not size:
            continue
        out[index] = {"how": how, "center": center, "size": size}
    return out


def walk_gates(w, p, graph, walk):
    """The walk map's own gates: a mover a script moves (its walks need it where the script leaves it: a claw to
    climb) and a hurt box something takes away (a cold floor): {index: {"how", "center", "size", "opened_by"}}, only
    those a walk map link is cut by. opened_by: (tasks, confidence, notes) of what moves or removes it."""
    out = {}
    if not walk or not graph.nodes:
        return out
    by_num = {o.get("num"): i for i, o in w.objects.items() if o.get("num") is not None}
    for num, m in (walk.get("moved") or {}).items():
        index = by_num.get(int(num))
        if index is None or not graph.walk_through(int(num)):
            continue
        tasks, conf, why = [], "auto", []
        for script in m.get("scripts") or []:
            got = p.how(f"script:{script}")
            if not got or not got[0]:
                continue
            tasks += [k for k in got[0] if k not in tasks]
            conf = got[1] if conf == "auto" or got[1] == "guess" else conf
            why += got[2]
        if not tasks:
            continue        # it moves by itself: the walk over it is open from the start
        name = human(w.objects[index].get("targetname") or w.label(index))
        for k in tasks:
            note = f"moves the {name} into place: a way on the walk map has ({', '.join(m.get('scripts') or [])})"
            if note not in p.tasks[k]["notes"]:
                p.tasks[k]["notes"].append(note)
        end = m.get("end") or w.position(index)
        out[index] = {"how": "mover", "center": end, "size": w.size(index) or [64, 64, 64],
                      "opened_by": (tasks, conf, why)}
    for num in walk.get("hurt_gates") or []:
        index = by_num.get(num)
        if index is None or not graph.walk_through(num):
            continue
        got = None
        for edge in w.into.get(index, []):
            # taken away for good (a script's remove or kill); a target_deactivate may be a cycle (kejim_base's
            # steam goes on and off), so it does not count
            if edge[1] in ("removes", "kills"):
                got = p.how(edge[0])
                if got and got[0] and got[1] in ("entity", "script"):
                    break
                got = None
        if not got:
            continue
        for k in got[0]:
            note = "takes away a hurt zone (trigger_hurt) the walk map's way runs through"
            if note not in p.tasks[k]["notes"]:
                p.tasks[k]["notes"].append(note)
        out[index] = {"how": "hurt", "center": w.position(index), "size": w.size(index) or [64, 64, 64],
                      "opened_by": got}
    return out


# ------------------------------------------------------------------ the level

def plan_level(map_name, entities, scripts, live, graph_nodes, walkthrough=None):
    w = Wiring(map_name, entities, scripts, live)
    p = Planner(w)
    notes = []
    next_map = CAMPAIGN[CAMPAIGN.index(map_name) + 1] if map_name in CAMPAIGN[:-1] else None

    # goals
    exits = [i for i, o in w.objects.items() if o["class"] == "target_level_change"]
    exit_to = {i: (w.ent(i).get("mapname") or w.ent(i).get("message") or "").lower() for i in exits}
    main_exit = next((i for i in exits if exit_to[i] == next_map), exits[0] if exits else None)
    goals = []          # (goal key, tasks, conf, notes)
    objectives = objective_names(w.scripts, map_name)
    for name in sorted(objectives, key=lambda n: OBJECTIVE_ID.get(n, 99)):
        entry = objectives[name]
        oid = OBJECTIVE_ID.get(name)
        chains, conf, why = [], "guess", []
        for script, cond in entry["succeed"]:
            got = p.how(f"script:{script}")
            if got is None:
                continue
            tasks, c, n = got
            if cond:
                more = p.conditions(cond, ())
                p.after(tasks, more[0])
                tasks, n = tasks + more[0], n + more[2]
                c = "guess" if more[1] == "guess" else c
            chains += tasks
            why += n
            conf = c if c != "auto" else "script"
            break       # one script that completes it is enough
        if not entry["succeed"]:
            later = succeeded_later(next_map, name)
            why.append(f"no script this level reaches sets {name} succeeded" +
                       (f"; {later} sets it at the next level" if later else
                        "; no level script of the stock game does (the same without coop)"))
        key = p.task("objective", f"obj:{name}", f"Complete the objective {name}", conf if entry["succeed"] else "guess",
                     needs=chains, note="; ".join(why[:3]) if why else None,
                     objective=name, objective_id=oid)
        goals.append(key)
    exit_key = None
    if main_exit is not None:
        got = p.how(main_exit) or ([], "guess", ["nothing found that fires the level change"])
        tasks, conf, why = got
        touch = [k for k in tasks if p.tasks[k]["kind"] in ("touch", "use")]
        if conf in ("entity", "script") and touch:
            # the last player action before the level change is the exit itself
            exit_key = touch[-1]
            t = p.tasks[exit_key]
            t["kind"] = "exit"
            t["title"] = f"Leave the level for {exit_to[main_exit]}: {t['title'][0].lower()}{t['title'][1:]}"
            t["exit_to"] = exit_to[main_exit]
            for k in tasks:
                if k != exit_key and k not in t["needs"]:
                    t["needs"].append(k)
        elif conf == "auto":
            exit_key = p.task("exit", main_exit, f"Wait: the level goes on to {exit_to[main_exit]} by itself", "script",
                              note="; ".join(why[:2]), exit_to=exit_to[main_exit], by_itself=True)
        else:
            exit_key = p.task("exit", main_exit, f"Leave the level for {exit_to[main_exit]} (unknown how)", "guess",
                              needs=tasks, note="; ".join(why[:3]) or "no trigger found for the level change",
                              exit_to=exit_to[main_exit])
    else:
        notes.append("no target_level_change in the map")

    # the opening cutscene: a camera in a script the level runs by itself at the start
    intro = opening_cutscene(w)
    p.task("cutscene", "intro", "Wait for the opening cutscene to end", "script" if intro else "guess",
           note=f"camera in {intro}" if intro else "no camera found in the scripts the level runs at its start: "
                                                   "the wait passes at once without a cutscene")
    # space: order by the waypoint graph, with the walk map's corrections (walkmap.py)
    graph = Graph(graph_nodes)
    walk = load_walkmap(map_name) if graph.nodes else None
    if walk:
        dead, added = graph.attach(walk)
        notes.append(f"walk map: {dead // 2 if dead else 0} waypoint links no player can walk dropped, {added} walks "
                     f"between waypoint pieces added (bot-state/nav/{map_name}.walk.json)")
    close_trap_links(w, graph, notes)
    w.graph = graph
    gate_info = gates(w, p)
    gate_info.update(walk_gates(w, p, graph, walk))
    order = order_tasks(w, p, graph, gate_info, goals + ([exit_key] if exit_key else []), live, notes)
    order = [("cutscene", "intro", None)] + order
    return w, p, order, notes, main_exit


TRAP_RELAYS = ("target_relay", "target_delay")


def trap_fields(w):
    """[(live entity, trigger classname+number)] of the force fields a touch trigger turns on: a func_usable that
    starts off (spawnflags 1), big enough to stand in a corridor, named by a trigger_once/multiple's target (through
    relays). kejim_base: walking into trig_field2 at waypoint 69 turns field2 on across the corridor to waypoint 68,
    and the game's walk goes round the long way, to the locked scenario2_door and its turrets."""
    ents = w.entities
    by_target = {}
    for e in ents:
        if e.get("target"):
            by_target.setdefault(e["target"], []).append(e)
    live_by_model = {e.get("model"): e for e in w.live.values() if e.get("model")}
    out = []
    for e in ents:
        if e.get("classname") != "func_usable" or not e.get("targetname"):
            continue
        try:
            if not int(e.get("spawnflags", "0") or 0) & 1:
                continue
        except ValueError:
            continue
        names, seen, trigger = [e["targetname"]], set(), None
        while names and trigger is None:
            name = names.pop()
            if name in seen:
                continue
            seen.add(name)
            for src in by_target.get(name, []):
                if src.get("classname", "").startswith("trigger_"):
                    trigger = src
                    break
                if src.get("classname") in TRAP_RELAYS and src.get("targetname"):
                    names.append(src["targetname"])
        live = live_by_model.get(e.get("model"))
        if trigger is None or not live or not live.get("size") or not live.get("center"):
            continue
        size = live["size"]
        if max(size[0], size[1]) >= 64 and size[2] >= 64:
            out.append((live, f"{trigger.get('classname')} {trigger.get('targetname') or trigger.get('model')}"))
    return out


def close_trap_links(w, graph, notes):
    """The waypoint links through a trap field (trap_fields) out of the graph both ways: the bots touch its trigger on
    the way there, and it is on when they come to it."""
    for live, trigger in trap_fields(w):
        c, size = live["center"], live["size"]
        mins = [c[i] - size[i] / 2 - 2 for i in range(3)]
        maxs = [c[i] + size[i] / 2 + 2 for i in range(3)]
        cut = sorted((a, b) for a, n in graph.nodes.items() for b in n.get("edges", [])
                     if b in graph.nodes and a < b and segment_hits_box(graph.pos[a], graph.pos[b], mins, maxs))
        for a, b in cut:
            for x, y in ((a, b), (b, a)):
                if y in graph.nodes[x]["edges"]:
                    graph.nodes[x]["edges"].remove(y)
        graph.__dict__.setdefault("trap_cut", []).extend(cut)    # the route lists them (the supervisor's dry way)
        if cut:
            notes.append(f"waypoint links {', '.join(f'{a}-{b}' for a, b in cut)} closed: force field "
                         f"{live.get('targetname')} ({live['num']}) comes on when {trigger} fires")


def succeeded_later(next_map, name):
    """The next level's script that sets this objective succeeded (yavin_canyon's is set in yavin_courtyard)."""
    if not next_map:
        return None
    try:
        for script, summary in facts.load_scripts(bspents.entities(next_map)).items():
            for act in (summary or {}).get("acts", []):
                if act[1] == "set" and str(act[2]).upper() == "SET_OBJECTIVE_SUCCEEDED" and str(act[3]).upper() == name:
                    return script
    except (SystemExit, Exception):
        return None
    return None


def opening_cutscene(w):
    """The first script with a camera that the level runs by itself at the start: spawnscripts of what is there from
    the start, and the scripts info_player_start's target runs (and the scripts those run)."""
    todo = []
    for index, o in w.objects.items():
        for key, script in o["scripts"].items():
            if key.lower() == "spawnscript" and w.spawns_at_start(index):
                todo.append(script)
    for e in w.entities:
        if e.get("classname") == "info_player_start" and e.get("target"):
            for to in w.by_name.get(e["target"], []):
                todo += [s for k, s in w.objects.get(to, {}).get("scripts", {}).items()]
    seen = set()
    while todo:
        name = todo.pop(0)
        if name in seen or len(seen) > 200:
            continue
        seen.add(name)
        summary = w.scripts.get(name)
        if not summary:
            continue
        if summary.get("camera"):
            return name
        todo += [facts.script_name(r) for r in summary.get("runs", [])]
    return None


def task_place(w, p, key):
    t = p.tasks[key]
    if t.get("place"):
        return t["place"]
    if isinstance(t["index"], int):
        return w.position(t["index"])
    if t["kind"] == "objective":
        for k in reversed(t["needs"]):
            pos = task_place(w, p, k) if k in p.tasks and k != key else None
            if pos:
                return pos
    return None


_WORLDS = {}


def load_world(map_name):
    """The map's brushes (route-tools/bsp.py), read once; None when they cannot be read."""
    if map_name not in _WORLDS:
        try:
            tools = os.path.join(HERE, "route-tools")
            if tools not in sys.path:
                sys.path.append(tools)
            import bsp
            _WORLDS[map_name] = bsp.BSP(map_name)
        except Exception:
            _WORLDS[map_name] = None
    return _WORLDS[map_name]


class Walker:
    """Walk checks over the map's brushes (offgraph.py): can a player get on foot from a waypoint to where a task is
    done, with the gates that are still closed standing where the live dump has them. A waypoint near a switch can
    be below its booth or behind its wall: the waypoint graph alone does not say the switch is reachable."""

    def __init__(self, world, w, live):
        self.world, self.w = world, w
        self.live = {e["num"]: e for e in live or [] if "num" in e}
        self.grids, self.memo = {}, {}

    def movers(self, gate_indexes):
        """(model, offset) of the closed gates, as supervisor.solid_movers gives them."""
        out = []
        for g in gate_indexes:
            num = self.w.num(g)
            ent = self.live.get(num) if num is not None else None
            model = str((ent or {}).get("model") or "")
            if not model.startswith("*") or not model[1:].isdigit() or not ent.get("center"):
                continue
            n = int(model[1:])
            if 0 < n < len(self.world.models):
                mins, maxs = self.world.models[n][0:3], self.world.models[n][3:6]
                out.append((n, tuple(round(ent["center"][i] - (mins[i] + maxs[i]) / 2, 1) for i in range(3))))
        return tuple(sorted(out))

    def free(self, p, movers):
        """p, or the nearest spot within 32 units (and up to 32 higher) where the player box is clear and has a floor
        under it: a stand point worked out from the trigger's box can sit in the panel's own brush or in the floor
        (kejim_base's danger door2 trigger stands in the closed door, 16 thick: 24 off is flush with it)."""
        for dz in (0, 8, 16, 24, 32):
            for r in (0, 8, 16, 24, 32):
                for k in range(1 if r == 0 else 8):
                    a = 2 * math.pi * k / 8
                    q = (p[0] + r * math.cos(a), p[1] + r * math.sin(a), p[2] + dz)
                    if not offgraph.trace(self.world, q, q, movers=movers)[1] and \
                            offgraph.floor_under(self.world, q, movers) is not None:
                        return q
        return tuple(p)

    def walk(self, a, b, movers):
        b = self.free(b, movers)
        key = (tuple(round(x) for x in a), tuple(round(x) for x in b), movers)
        if key not in self.memo:
            ok = offgraph.clear_walk(self.world, tuple(a), tuple(b), movers)
            if not ok:
                grid = self.grids.setdefault(movers, offgraph.Grid(self.world, movers=movers))
                path, _ = grid.path(tuple(a), tuple(b), seconds=1.5, limit=12000, margin=300)
                ok = path is not None
            self.memo[key] = bool(ok)
        return self.memo[key]


    def refused(self):
        """The cells the game would not walk over (walkmap's refused legs, kept by the supervisor's leg steps)."""
        if not hasattr(self, "_refused"):
            self._refused = set()
            try:
                import walkmap
                for leg in walkmap.read_refused(self.w.map):
                    if not (leg.get("from") and leg.get("to")):
                        continue        # a whole link refused ({"link": [a, b]}): the walk map leaves it out
                    s = walkmap.Search.__new__(walkmap.Search)
                    s.cell, s.blocked = walkmap.CELL, set()
                    walkmap.Search.block(s, leg["from"], leg["to"])
                    self._refused |= s.blocked
            except Exception:
                pass
        return self._refused

    def legs(self, a, b, movers):
        """[[x, y, z, how], ...] from a to b that a bot walks leg by leg (how "walk" or "jump"; the first is a), or
        None when no walk joins them. Never straight over a cell the game refused (walkmap.read_refused)."""
        a, b = tuple(a), self.free(b, movers)
        refused = self.refused()

        def crosses(p, q):
            if not refused:
                return False
            import walkmap
            return walkmap.crosses(p, q, refused, walkmap.CELL)
        if offgraph.clear_walk(self.world, a, tuple(b), movers, room=True) and not crosses(a, b):
            return [[round(c) for c in a] + ["walk"], [round(c) for c in b] + ["walk"]]
        grid = self.grids.setdefault(movers, offgraph.Grid(self.world, movers=movers))
        for cell in refused:
            grid.avoid_cells[cell[:2]] = 10 ** 6       # (ix, iy, z band): the grid's cost is by (ix, iy)
        path, _ = grid.path(a, tuple(b), seconds=1.5, limit=12000, margin=300)
        if path is None:
            return None
        out, at = [[round(c) for c in a] + ["walk"]], {tuple(round(c) for c in q[:3]): i for i, q in enumerate(path)}
        for p, h in offgraph.cut_legs(self.world, path, movers):
            prev = out[-1][:3]
            if crosses(prev, p) and tuple(prev) in at and tuple(round(c) for c in p[:3]) in at:
                # over a refused cell: the grid's cells there, as long straight legs as stay off refused cells
                cells = path[at[tuple(prev)]:at[tuple(round(c) for c in p[:3])] + 1]
                i = 0
                while i < len(cells) - 1:
                    j = i + 1
                    while j + 1 < len(cells) and not crosses(cells[i], cells[j + 1]) and \
                            offgraph.clear_walk(self.world, tuple(cells[i][:3]), tuple(cells[j + 1][:3]), movers,
                                                room=True):
                        j += 1
                    if j < len(cells) - 1:
                        out.append([round(c) for c in cells[j][:3]] + ["walk"])
                    i = j
            out.append([round(c) for c in p[:3]] + ["jump" if h else "walk"])
        return out

    def sight(self, eye, target, movers, size=None):
        """A shot from `eye` reaches `target`: a line (no box) clear of the brushes and of `movers`, or stopped only
        within the target's own box (`size` around it: a brush in the same place, such as a func_usable that
        stands for the breakable)."""
        fraction, start = offgraph.trace(self.world, tuple(eye), tuple(target), mins=(0, 0, 0), maxs=(0, 0, 0),
                                         movers=movers)
        if start:
            return False
        if fraction >= 0.99:
            return True
        hit = [eye[i] + (target[i] - eye[i]) * fraction for i in range(3)]
        return bool(size) and all(abs(hit[i] - target[i]) <= size[i] / 2 + 8 for i in range(3))


EYE = 26                # a player's eyes above the origin (DEFAULT_VIEWHEIGHT)
SHOT_RANGE = 600        # how far a window is shot from


def shoot_spot(w, graph, walker, index, nodes, walk_movers, sight_movers):
    """(waypoint, stand) to shoot a window or a breakable wall from: on the side the player is on (`nodes`, the
    reached waypoints), walked to from that waypoint with the closed gates standing (`walk_movers`), with a clear shot
    at the thing's middle (`sight_movers`: the closed gates but the thing itself), within SHOT_RANGE of it, as near
    as that allows. None when no reached waypoint gives one."""
    at = w.position(index)
    if not at:
        return None
    pool = sorted((n for n in nodes if abs(graph.pos[n][2] - at[2]) <= 200 and
                   math.hypot(graph.pos[n][0] - at[0], graph.pos[n][1] - at[1]) <= SHOT_RANGE + 200),
                  key=lambda n: math.dist(graph.pos[n], at))
    for n in pool[:8]:
        q = graph.pos[n]
        dx, dy = q[0] - at[0], q[1] - at[1]
        d = math.hypot(dx, dy)
        for want in (160, 240, 320, 400, 480, SHOT_RANGE):
            if d < 1:
                break
            s = (at[0] + dx / d * min(want, d), at[1] + dy / d * min(want, d), q[2])
            s = walker.free(s, walk_movers)
            if walker.sight((s[0], s[1], s[2] + EYE), at, sight_movers, w.size(index)) and \
                    walker.walk(q, s, walk_movers):
                return n, [round(c) for c in s]
            if want >= d:
                break
    return None


CRAWL_NEAR = 1200       # reached waypoints this near (across) an unjoined task are tried for a crawl way to it
CRAWL_TRIES = 4         # ... the nearest this many
CRAWL_CLEAR = {"misc_exploding_crate": 176}    # shot from this far at least (its splashRadius 128 and the box)
BREAK_CLEAR = 96        # anything else in the way
BREAKABLE_MODELS = ("misc_exploding_crate", "misc_model_breakable")


def crawl_way(w, graph, walker, stand, nodes, shut):
    """A way on foot the waypoints do not have, to `stand` (an origin) from one of the reached waypoints `nodes`: over
    the brushes with the walk map's search (crouching under low ceilings, dropping off ledges), the closed gates in
    `shut` (indexes) standing, the breakable things in the way passed (they are shot first). kejim_base's sec door2
    switch sits in the security booth behind the door it opens; the walkthrough's way in (step 14) is the shaft behind
    the exploding crate, crawled to the breakable wall at its end. Returns (waypoint, path, [(breakable entity number,
    path index where the path first runs into it, its classname, its centre)]) or None."""
    try:
        import walkmap
        import offgraph
    except ImportError:
        return None
    if walker is None or not nodes:
        return None
    world = walker.world
    ents = list(w.live.values())
    fixed, gates = walkmap.solid_ents(world, ents)
    breaks = {num: (lo, hi, cls) for num, (lo, hi, cls) in gates.items() if cls in ("func_breakable", "func_glass")}
    for e in ents:
        if e.get("classname") in BREAKABLE_MODELS and (e.get("health") or 0) > 0 and e.get("center") and \
                e.get("size") and int(e.get("contents") or 0) & offgraph.SOLID:
            c, sz = e["center"], e["size"]
            breaks[e["num"]] = ([c[i] - sz[i] / 2 for i in range(3)], [c[i] + sz[i] / 2 for i in range(3)],
                                e["classname"])
    standing = walker.movers([g for g in shut if w.num(g) not in breaks])
    movers = tuple(sorted(set(fixed) | set(standing)))
    search = walkmap.Search(world, movers, hurt=walkmap.hurt_boxes(ents, walkmap.map_keys(w.map)))
    search.objects = walkmap.object_boxes([e for e in ents if e.get("num") not in breaks])
    pool = sorted((n for n in nodes if abs(graph.pos[n][2] - stand[2]) <= 200 and
                   math.hypot(graph.pos[n][0] - stand[0], graph.pos[n][1] - stand[1]) <= CRAWL_NEAR),
                  key=lambda n: math.dist(graph.pos[n], stand))
    for n in pool[:CRAWL_TRIES]:
        path = search.route(tuple(graph.pos[n]), tuple(stand), seconds=10.0, limit=150000)
        if not path:
            continue
        crossed = []
        for i in range(len(path) - 1):
            for num, (lo, hi, cls) in breaks.items():
                if num not in [c[0] for c in crossed] and walkmap.segment_hits_box(path[i][:3], path[i + 1][:3],
                                                                                 lo, hi, pad=8):
                    crossed.append((num, i, cls, [(lo[k] + hi[k]) / 2 for k in range(3)]))
        return n, path, crossed, movers, search.blocked
    return None


def crawl_shot(world, path, i, center, clear, movers):
    """The path index at or before i to shoot a thing at `center` from: `clear` or more from it, within SHOT_RANGE,
    a clear line from the eye to it (the thing itself not in the traces). None when there is none."""
    import offgraph
    for j in range(i, -1, -1):
        q = path[j]
        d = math.dist(q[:3], center)
        if d < clear:
            continue
        if d > SHOT_RANGE:
            return None
        fraction, start = offgraph.trace(world, (q[0], q[1], q[2] + 12), tuple(center), (0, 0, 0), (0, 0, 0), 1,
                                         movers)
        if not start and fraction >= 0.98:
            return j
    return None


def make_walker(w, live):
    world = load_world(w.map)
    return Walker(world, w, live) if world is not None else None


def approach_point(w, graph, t, toward=None):
    """Where a player has to stand for a task, as the route sends it there: a switch's stand point (on the side of
    the waypoint `toward` when given), a small touch trigger's floor. None when the task has no such spot (a kill, a
    pick-up where the carrier dies, a ride)."""
    index = t["index"]
    if not isinstance(index, int) or t.get("ride") or t.get("place"):
        return None
    at, size = w.position(index), w.size(index)
    if not at:
        return None
    if t["kind"] == "use":
        if w.cls(index) in TRIGGERS and w.flags(index) & USE_BUTTON:
            return inside_trigger(w, graph, index, at, size, toward)[0]
        return stand_point(graph, [toward] if toward is not None else None, at, size)
    if t["kind"] == "touch" and size and max(size[0], size[1]) <= 160:
        return [round(at[0]), round(at[1]), round(at[2] - size[2] / 2 + 24)]
    return None


def order_tasks(w, p, graph, gate_info, goal_keys, live, notes):
    """The tasks in the order a player meets them. The pool: what the goals need, plus what opens every gate the
    waypoint links run through. A walk from the spawn takes the task nearest along the waypoints that the closed gates
    leave reachable; its gates open. When nothing is reachable (the waypoint graph falls apart at lifts, jumps and
    movers) it goes on at the task nearest in a straight line, noted. Returns the task keys in order."""
    closed, passages, walls = {}, {}, {}
    for g, info in gate_info.items():
        o = w.objects.get(g, {})
        if info["how"] == "door" and (o.get("door") or {}).get("locked") and not o.get("targetname"):
            # locked and nothing names it: nothing can unlock it (kejim_base's door 19): a wall, never a gate
            info["links"] = graph.links_through(info["center"], info["size"]) if graph.nodes else set()
            if w.num(g) is not None:
                info["links"] |= graph.walk_through(w.num(g))
            walls[g] = info
            continue
        got = info.get("opened_by") or p.how(g)
        tasks, conf, why = got if got else ([], "guess", [f"nothing found that opens {w.label(g)}"])
        if info["how"] == "break":
            k = p.task("shoot", g, f"Break the {BREAKABLES.get(w.cls(g), 'breakable')} in the way at "
                       f"{p.near_words(g)}", "entity")
            tasks, conf = [k], "entity"
        if info["how"] == "shoot" and not tasks:
            k = p.task("shoot", g, f"Shoot open the door by {p.near_words(g)}", "entity")
            tasks, conf = [k], "entity"
        if conf == "auto":
            continue
        # opened by walking into a trigger beside it: players open it on their way
        if tasks and all(p.tasks[k]["kind"] == "touch" and not p.tasks[k]["needs"] and task_place(w, p, k) and
                         math.dist(task_place(w, p, k), info["center"]) <= NEAR_TRIGGER for k in tasks):
            continue
        info["links"] = graph.links_through(info["center"], info["size"]) if graph.nodes and \
            info["how"] not in ("mover", "hurt") else set()     # a mover or hurt box: the walk map's links only
        if w.num(g) is not None:
            info["links"] |= graph.walk_through(w.num(g))      # walk map links through it
        if info["links"] and info["how"] == "break" and all(
                l in graph.walk_cut and l[0] not in graph.nodes[l[1]].get("edges", []) for l in info["links"]) and \
                not straddles(graph, info["center"], info["size"], info["how"]):
            # a window or wall only one-way walk map links run through (a drop through a window): not on the way,
            # its links stay shut, unless the walk gets stuck and the way on lies beyond it (open_passage below). A
            # door keeps its switch on the way (cairn_assembly's t852)
            if tasks:
                info["openers"], info["conf"], info["why"] = tasks, conf, why
                passages[g] = info
            else:
                walls[g] = info
            continue
        if not info["links"] and not straddles(graph, info["center"], info["size"], info["how"]):
            # no waypoint link runs through it, no waypoints close on both sides: not on the way, unless the walk
            # gets stuck and the way on lies beyond it (a window, a shutter: open_passage below)
            if tasks and graph.nodes:
                info["openers"], info["conf"], info["why"] = tasks, conf, why
                passages[g] = info
            continue
        info["openers"], info["conf"], info["why"] = tasks, conf, why
        if info["how"] == "break":
            for k in tasks:
                p.tasks[k]["notes"].append("the waypoints run through it")
        if not tasks:
            k = p.task("walk", g, f"Get through {p.thing_words(g)} (unknown what opens it)", "guess",
                       note="; ".join(why[:2]) or "nothing found that opens it")
            info["openers"] = [k]
        for k in info["openers"]:
            p.tasks[k].setdefault("gate_of", []).append(g)
        closed[g] = info
    # a window or wall to shoot right behind another closed gate (a shutter): it is shot once that one is open
    for g, info in closed.items():
        if info["how"] != "break":
            continue
        for h, other in closed.items():
            if h != g and other["how"] != "break" and boxes_touch(info, other, 16):
                for k in info["openers"]:
                    for o in other["openers"]:
                        if o not in p.tasks[k]["needs"] and o != k:
                            p.tasks[k]["needs"].append(o)
                    p.tasks[k]["notes"].append(f"behind {p.thing_words(h)}: shot once that is open")
    rides = lifts(w, p)
    for k in rides:
        b = p.tasks[k].get("bridge")
        if b and graph.nodes:
            # the waypoint links over it: of those through where it slides, the ones passing nearest its middle
            near = {l: seg_dist2d(graph.pos[l[0]], graph.pos[l[1]], b["center"])
                    for l in graph.links_through(b["center"], b["size"])}
            links = {l for l, d in near.items() if d <= min(near.values()) + 32} if near else set()
            if links:
                g = p.tasks[k]["index"]
                closed[g] = {"how": "bridge", "center": b["center"], "size": b["size"], "links": links,
                             "openers": [k], "conf": "entity", "why": []}
                p.tasks[k].setdefault("gate_of", []).append(g)
                b["links"] = sorted(links)
    want, todo = [], list(goal_keys) + [k for info in closed.values() for k in info["openers"]] + rides
    while todo:
        k = todo.pop()
        if k in want or k not in p.tasks:
            continue
        want.append(k)
        todo.extend(p.tasks[k]["needs"])
    if not graph.nodes:
        notes.append("no waypoint graph (no live dump): tasks are in wiring order, not checked for reachability")
        order = topo(p, want)
        return [k for k in order if p.tasks[k]["kind"] != "exit"] + [k for k in order if p.tasks[k]["kind"] == "exit"]
    me = live and next((e for e in live if e["num"] == 0), None)
    start_pos = me["origin"] if me else None
    if start_pos is None:
        spot = next((e for e in w.entities if e.get("classname") == "info_player_start"), None)
        start_pos = facts._origin(spot) if spot else None
    starts = [graph.nearest(start_pos)] if start_pos else []
    here_pos = start_pos
    order, done, opened = [], set(), []
    walker = make_walker(w, live)
    w.walker = walker
    blocked_at = {}         # task -> len(order) when a walk check last found it walled off
    if walker is None:
        notes.append("no brushes read: switches are not checked for a walk from the waypoints")

    def walkable(k, reach):
        """A reached waypoint a player walks from to the task's spot (closed gates in the way), True when there is
        nothing to check, False when every reached waypoint near it is walled off."""
        t = p.tasks[k]
        at = task_place(w, p, k)
        shot = t["kind"] == "shoot" and isinstance(t["index"], int) and w.cls(t["index"]) in BREAKABLES
        if walker is None or at is None or (approach_point(w, graph, t) is None and not shot):
            return True
        near = [n for n in reach if abs(graph.pos[n][2] - at[2]) <= 160 and
                math.hypot(graph.pos[n][0] - at[0], graph.pos[n][1] - at[1]) <= 600]
        if not near:
            return True         # the waypoints do not come near: the jump below handles it
        movers = walker.movers(solid_now())
        if t["kind"] == "shoot" and isinstance(t["index"], int) and w.cls(t["index"]) in BREAKABLES:
            # shot from the near side: a reached spot with a clear line to it (the thing itself out of the way)
            got = shoot_spot(w, graph, walker, t["index"], near, movers,
                             walker.movers([g for g in solid_now() if g != t["index"]]))
            if got:
                t["_stand"] = got[1]
                return got[0]
            return False
        for n in sorted(near, key=lambda n: math.dist(graph.pos[n], at))[:4]:
            stand = approach_point(w, graph, t, n)          # a panel is pressed from the side the player comes from
            if stand is not None and walker.walk(graph.pos[n], stand, movers):
                t["_stand"] = stand
                return n
        return False

    used = set()

    def solid_now():
        """The gates a walk cannot pass yet: the closed ones and the windows, shutters and fields not opened."""
        out = dict(closed)
        out.update({h: o for h, o in passages.items() if h not in used})
        out.update(walls)
        return out

    def reach_of(k):
        """How near a waypoint has to be: a shot carries farther than an arm."""
        return 400 if p.tasks[k]["kind"] == "shoot" else 200

    def open_passage(reach, cut):
        """Stuck: a gate the waypoints stop at (a window, a shutter, a door only something fires) with a task still to
        do on its far side and its opener within reach. Its opener (and those of a gate right beside it) join the
        tasks; once they are done, bridge() joins the two sides. True when one was found."""
        targets = {}
        for k in want:
            pos = task_place(w, p, k) if k not in done else None
            if pos is None:
                continue
            n = graph.nearest(pos, box=box_of(w, p.tasks[k]))
            if place_ok(graph, n, pos) and n not in reach:
                targets.setdefault(n, k)
        if not targets:
            return False
        best = None
        for g, info in passages.items():
            if g in used:
                continue
            spots = [(task_place(w, p, o), reach_of(o)) for o in info["openers"] if o not in done]
            if any(s is None or not place_ok(graph, graph.nearest(s, reach), s, r) for s, r in spots):
                continue        # its switch is out of reach as well
            before, after = side_nodes(graph, info["center"], info["size"], wide=True)
            near_side = [n for n in before + after if n in reach]
            far = [n for n in before + after if n not in reach]
            if not near_side or not far:
                continue
            hit = [targets[n] for n in graph.reach(far, cut) if n in targets]
            if not hit:
                continue
            d = min(math.dist(graph.pos[n], here_pos) if here_pos else 0 for n in near_side)
            if best is None or d < best[0]:
                best = (d, g, hit)
        if best is None:
            return False
        _, g, hit = best
        take_passage(g, hit[0])
        return True

    def take_passage(g, goal):
        """Gate g (and a gate right beside it) joins the closed gates; its openers join the tasks."""
        group = [g] + [h for h, o in passages.items() if h != g and h not in used and
                       boxes_touch(passages[g], o, 16)]
        for h in group:
            used.add(h)
            info = passages[h]
            info["links"] = info.get("links") or set()     # one-way walk map links through it stay shut till open
            closed[h] = info
            for k in info["openers"]:
                p.tasks[k].setdefault("gate_of", []).append(h)
                p.tasks[k]["notes"].append(f"opens the way on to: {p.tasks[goal]['title']} (the waypoints stop at "
                                           f"{p.thing_words(h)})")
                todo = [k]
                while todo:
                    x = todo.pop()
                    if x in want or x not in p.tasks:
                        continue
                    want.append(x)
                    todo.extend(p.tasks[x]["needs"])
        for h in group:
            if passages[h]["how"] == "break":
                for o in group:
                    if o != h and passages[o]["how"] != "break":
                        for k in passages[h]["openers"]:
                            for x in passages[o]["openers"]:
                                if x not in p.tasks[k]["needs"] and x != k:
                                    p.tasks[k]["needs"].append(x)

    def join_pieces(reach, cut):
        """Stuck: the waypoint graph falls apart. A walk over the brushes from a reached waypoint to one that leads to
        a task still to do, with every closed gate, window, shutter and force field solid, joins them; when only one
        of those stands in the way, it is the way on and its opener joins the tasks. True when either happened."""
        if walker is None:
            return False
        targets = {}
        for k in want:
            pos = task_place(w, p, k) if k not in done else None
            if pos is None:
                continue
            n = graph.nearest(pos, box=box_of(w, p.tasks[k]))
            if place_ok(graph, n, pos) and n not in reach:
                targets.setdefault(n, k)
        if not targets:
            return False
        lead = {}
        for n, k in targets.items():
            for m in graph.reach([n], cut):
                if m not in reach:
                    lead.setdefault(m, k)
        best = {}
        for a in reach:
            pa = graph.pos[a]
            for b, k in lead.items():
                pb = graph.pos[b]
                d = math.hypot(pa[0] - pb[0], pa[1] - pb[1])
                if (a, b) in cut or b in graph.nodes[a].get("edges", []):
                    continue        # a link there already: the closed gate across it is the matter
                if d <= 500 and abs(pa[2] - pb[2]) <= 64 and (b not in best or d < best[b][0]):
                    best[b] = (d, a, k)
        pairs = sorted((d, a, b, k) for b, (d, a, k) in best.items())[:12]
        if not pairs:
            return False
        blockers = solid_now()
        every = walker.movers(blockers)
        for d, a, b, k in pairs:
            if walker.walk(graph.pos[a], graph.pos[b], every):
                link(a, b)
                notes.append(f"waypoints {a} and {b} joined: a walk over the brushes gets across (toward: "
                             f"{p.tasks[k]['title']})")
                return True
        for d, a, b, k in pairs[:6]:
            lo = [min(graph.pos[a][i], graph.pos[b][i]) - 200 for i in range(3)]
            hi = [max(graph.pos[a][i], graph.pos[b][i]) + 200 for i in range(3)]
            for h, o in passages.items():
                if h in used or not all(lo[i] <= o["center"][i] <= hi[i] for i in range(3)):
                    continue
                spots = [(task_place(w, p, x), reach_of(x)) for x in o["openers"] if x not in done]
                if any(s is None or not place_ok(graph, graph.nearest(s, reach), s, r) for s, r in spots):
                    continue    # its switch is out of reach as well
                group = {h} | {x for x, y in passages.items() if x not in used and boxes_touch(o, y, 16)}
                rest = walker.movers({x: y for x, y in blockers.items() if x not in group})
                if walker.walk(graph.pos[a], graph.pos[b], rest):
                    take_passage(h, k)
                    return True
        return False

    def link(a, b):
        for x, y in ((a, b), (b, a)):
            edges = graph.nodes[x].setdefault("edges", [])
            if y not in edges:
                edges.append(y)

    def cut_of(gs):
        out = set()
        for info in list(gs.values()) + list(walls.values()) + [o for h, o in passages.items() if h not in used]:
            out |= info.get("links") or set()
        return frozenset(out)

    def strands(cut):
        """The one-way walk map links (a drop deeper than a jump gets back up, a mover's way on) that leave a task
        still to do out of reach: a walk from the link's top gets to its spot, a walk from its foot does not. The
        ordering keeps off them while another way to a task is left."""
        spots = set()
        for k in want:
            pos = task_place(w, p, k) if k not in done else None
            if pos is None:
                continue
            n = graph.nearest(pos, box=box_of(w, p.tasks[k]))
            if place_ok(graph, n, pos, reach_of(k)):
                spots.add(n)
        out = set()
        for a, b in graph.walk_cut:
            if (a, b) in cut or a not in graph.nodes or b not in graph.nodes or a in graph.nodes[b].get("edges", []):
                continue        # closed for now, or walked back as well
            after = graph.reach([b], cut)
            if any(n not in after for n in graph.reach([a], cut) & spots):
                out.add((a, b))
        return frozenset(out)

    by_num = {o.get("num"): i for i, o in w.objects.items() if o.get("num") is not None}

    def take_crawl(k, reach):
        """A task the waypoints leave unjoined, reached by a crawl way (crawl_way) instead of a jump: the breakable
        things in the way become shoot tasks just before it (an existing one taken then), each shot from the way
        before it, and the route walks the way leg by leg (_crawl). Then a use switch by the way's end that turns
        a turret (kejim_base's turret2 off, in the security booth). True when taken."""
        t = p.tasks[k]
        stand = approach_point(w, graph, t) or task_place(w, p, k)
        if walker is None or stand is None or not reach:
            return False
        got = crawl_way(w, graph, walker, stand, [n for n in reach if n in graph.pos], list(solid_now()))
        if got is None:
            return False
        n, path, crossed, movers, blocked = got
        moves = {q[3] for q in path}
        if "gap" in moves or "crouch" not in moves:
            return False        # no shaft: a walk the game's own goto finds, or a running jump it has no move for
        import walkmap
        import offgraph
        plan, start = [], 0         # (task, where it is done from, (first, last) path index or None: by waypoints)
        for num, i, cls, center in crossed:
            clear = CRAWL_CLEAR.get(cls, BREAK_CLEAR)
            j = crawl_shot(walker.world, path, i, center, clear, movers)
            index = by_num.get(num)
            if index is None:
                return False
            key = next((x for x, u in p.tasks.items() if u["index"] == index and u["kind"] == "shoot"), None)
            if key is None:
                gas = " (a gas container)" if w.cls(index) == "misc_exploding_crate" else ""
                key = p.task("shoot", index, f"Shoot the {BREAKABLES.get(w.cls(index), 'breakable')}{gas} in the way "
                                             f"at {p.near_words(index)}: a shaft (a crawl way) behind it", "entity")
            if key in done:
                continue            # shot already
            if j is not None and j >= start:
                plan.append((key, path[j][:3], (start, j)))
                start = j
                continue
            if start > 0:
                return False        # a thing further in that no spot on the way shoots
            # at the way's mouth: shot from a reached waypoint out of its blast, with a clear line to it
            spots = sorted((m for m in reach if m in graph.pos and
                            clear <= math.dist(graph.pos[m], center) <= SHOT_RANGE),
                           key=lambda m: math.dist(graph.pos[m], center))
            m = None
            for c in spots:
                q = graph.pos[c]
                fraction, inside = offgraph.trace(walker.world, (q[0], q[1], q[2] + EYE), tuple(center), (0, 0, 0),
                                                  (0, 0, 0), 1, movers)
                if not inside and fraction >= 0.98:
                    m = c
                    break
            if m is None:
                return False        # no spot shoots it: no crawl
            plan.append((key, graph.pos[m], None))
        plan.append((k, stand, (start, len(path) - 1)))
        for key, at, seg in plan:
            u = p.tasks[key]
            if seg is not None:
                part = path[seg[0]:seg[1] + 1]
                u["_crawl"] = walkmap.legs_of([tuple(q) for q in part], walker.world, movers, blocked) \
                    if len(part) > 1 else []
                if seg[0] == 0:
                    u["_crawl_from"] = n
            if key != k:
                u["_stand"] = [round(c) for c in at]
                u["_seq"] = len(order)
                u["_cut"] = cut_of(closed)
                u["notes"].append(f"in the way of the crawl way to: {t['title']}")
                if key not in want:
                    want.append(key)
                order.append(key)
                done.add(key)
        t["_stand"] = [round(c) for c in stand]
        t["notes"].append(f"no waypoints lead there: reached by a crawl way from waypoint {n} "
                          f"({len(path)} cells, {len(crossed)} thing(s) shot on the way)")
        t["_then"] = []
        # a use switch beside the way's end whose script turns a turret: pressed on the way (turret2 off)
        for i, e in enumerate(w.entities):
            if w.cls(i) not in TRIGGERS or not w.flags(i) & USE_BUTTON or not e.get("target"):
                continue
            at = w.position(i)
            if not at or math.dist(at[:2], stand[:2]) > 200 or abs(at[2] - stand[2]) > 96:
                continue
            if any(u["index"] == i for u in p.tasks.values()):
                continue
            turrets = {x.get("targetname") for x in w.entities if x.get("classname") == "misc_turret"}
            hits = []
            for r in w.by_name.get(e["target"], []):
                script = facts.script_name(w.ent(r).get("usescript") or "")
                summary = w.scripts.get(script) or {}
                hits += [u for u in summary.get("uses", []) if u in turrets]
            if not hits:
                continue
            key = p.task("use", i, f"Press use at the switch for {human(e['target'])} (turns the {human(hits[0])} "
                                   f"turrets)", "entity")
            u = p.tasks[key]
            u["_stand"], _ = inside_trigger(w, graph, i, at, w.size(i))
            u["_crawl"] = walkmap.legs_of([tuple(stand[:3]) + ("walk",), tuple(u["_stand"][:3]) + ("walk",)],
                                         walker.world, movers, blocked)
            u["notes"].append(f"beside the crawl way's end, on the way: {t['title']}")
            t["_then"].append(key)
        return graph.nearest(stand), list(stand)

    def ride_end(k, node):
        """The waypoint a ride task leaves the players at, or None: boarded at the stop on the level of `node` (the
        waypoint the task matched, at the platform), off at the stop farthest from it. kejim_base's cell elevator
        took the players up, and the ordering, still placing them at its foot, sent them to the tasks below and
        then to the cell field switch up top with no waypoint walk back up (route step: one goto across the map)."""
        ride = p.tasks[k].get("ride")
        if not ride or ride.get("mover") is None or not ride.get("stops") or node not in graph.pos:
            return None
        got, _ = landing(graph, ride_stops(ride["stops"], graph.pos[node][2])[1])
        return got

    def sets_off(k):
        """The ride task waiting only for task k (the trigger that starts its lift), or None."""
        for r in want:
            t = p.tasks[r]
            if r not in done and r != k and t.get("ride") and k in t["needs"] and \
                    all(n == k or n in done or n not in want for n in t["needs"]):
                return r
        return None

    def end_of(k, node, cut, reach):
        """Where taking task k leaves the players for the trap check: a ride's far stop; for the trigger that sets
        off a lift, the far stop of the ride that comes right after it."""
        end = ride_end(k, node)
        if end is None and (r := sets_off(k)) is not None:
            pos = task_place(w, p, r)
            if pos is not None:
                end = ride_end(r, graph.nearest(pos, reach, box=box_of(w, p.tasks[r])))
        return end

    def choose(pool, cut):
        """(the task to take next, the waypoints reached, its waypoint route from here) with the links in cut closed;
        the task is None when none of the pool is reached."""
        reach = graph.reach(starts, cut)
        here = graph.nearest(here_pos, reach) if here_pos else None
        best = None
        back_from = {}      # node -> the nodes a walk from it reaches (one-way links: a drop is not walked back up)
        from_here = graph.reach([here], cut) if here is not None else None
        for k in pool:
            pos = task_place(w, p, k)
            if pos is None:
                continue
            node = graph.nearest(pos, reach, box=box_of(w, p.tasks[k]))
            if not place_ok(graph, node, pos, reach_of(k)):
                continue
            via = walkable(k, reach)
            if via is False:
                blocked_at[k] = len(order)      # walled off for now: after a door, a lift, the other side
                continue
            if via is not True:
                node = via
            route = graph.path(here, node, cut) if here is not None else None
            length = sum(math.dist(graph.pos[a], graph.pos[b]) for a, b in zip(route, route[1:])) if route \
                else 1e7 + math.dist(pos, here_pos or pos)
            # a trap: from its spot a walk no longer gets to another task still to do that one gets to from here
            trapped = 0
            end = end_of(k, node, cut, reach)
            if end is not None and node is not None:
                # a lift (or the trigger that sets it off, its ride taken right after): a trap when a task still to
                # do is walked to from its foot but not from where it gets off
                for n in (node, end):
                    if n not in back_from:
                        back_from[n] = graph.reach([n], cut)
                for o in pool:
                    if o == k or o == sets_off(k) or task_place(w, p, o) is None:
                        continue
                    on = graph.nearest(task_place(w, p, o), reach, box=box_of(w, p.tasks[o]))
                    if on in back_from[node] and on not in back_from[end]:
                        trapped = 1
                        break
            elif from_here is not None and node is not None and route:
                if node not in back_from:
                    back_from[node] = graph.reach([node], cut)
                for o in pool:
                    if o == k or task_place(w, p, o) is None:
                        continue
                    on = graph.nearest(task_place(w, p, o), reach, box=box_of(w, p.tasks[o]))
                    if on in from_here and on not in back_from[node]:
                        trapped = 1
                        break
            if best is None or (trapped, length, p.order.index(k)) < best[0]:
                best = ((trapped, length, p.order.index(k)), k, node, pos, route)
        return (best[:4] if best else None), reach, (best[4] if best else None)

    follow = None           # a ride whose trigger was just taken
    while len(done) < len(want):
        cut = cut_of(closed)
        ready = [k for k in want if k not in done and all(n in done or n not in p.tasks or n not in want
                                                          for n in p.tasks[k]["needs"])]
        if not ready:
            # a needs loop: take them in wiring order
            ready = [k for k in want if k not in done]
        others = [k for k in ready if p.tasks[k]["kind"] not in ("exit", "objective")]
        objs = [k for k in ready if p.tasks[k]["kind"] == "objective"]
        pool = others or objs or ready
        # a one-way link that strands a task still to do is taken only when nothing else gets to a task
        held = strands(cut)
        best, reach, route = choose(pool, cut | held) if held else (None, None, None)
        if follow in pool:
            # the lift its trigger set off: ridden right away (the trigger's spot is where it is boarded)
            got = choose([follow], cut)
            if got[0] is not None:
                best, reach, route = got
                held = frozenset()
        follow = None
        if best is not None:
            cut = cut | held
        else:
            best, reach, route = choose(pool, cut)
            if best is not None and route and held & set(zip(route, route[1:])):
                p.tasks[best[1]]["notes"].append(
                    "reached by a one-way way down (a drop, a mover) that leaves a task still to do behind: nothing "
                    "else gets there")
        jumped = False
        if best is None and (join_pieces(reach, cut) or open_passage(reach, cut)):
            continue
        if best is None:
            placed = [(blocked_at.get(k) == len(order), math.dist(task_place(w, p, k), here_pos) if here_pos else 0,
                       p.order.index(k), k) for k in pool if task_place(w, p, k)]
            if placed:
                walled, _, _, k = min(placed)
                crawl = take_crawl(k, reach)
                if crawl:
                    best = (None, k) + crawl    # walked to by a crawl way: no jump
                else:
                    if walled:
                        p.tasks[k]["notes"].append("no walk from the waypoints reaches its spot (the map's brushes, "
                                                   "the closed doors): it may need a jump or another way round")
                    pos = task_place(w, p, k)
                    node = graph.nearest(pos, box=box_of(w, p.tasks[k]))
                    best = (None, k, node, pos)
                    jumped = True
            else:
                k = min(pool, key=p.order.index)
                best = (None, k, None, None)
        _, k, node, pos = best
        t = p.tasks[k]
        t["_seq"] = len(order)
        t["_cut"] = cut          # the gates still closed when it comes: the route's walk to it goes around them
        if jumped:
            t["notes"].append("the waypoints do not join it to the task before (a lift, a jump, a mover or a door "
                              "the generator does not know)")
            t["jumped"] = True
            if node is not None and node not in starts:
                starts.append(node)
        elif node is not None:
            # the gates it lay behind: their openers are its needs
            for g, info in opened:
                if k in info["openers"]:
                    continue
                if node not in graph.reach(starts, cut | info["links"]):
                    for o in info["openers"]:
                        if o not in t["needs"] and o != k:
                            t["needs"].append(o)
        if k in blocked_at and blocked_at[k] < len(order) and not jumped:
            # walled off until this task was done: the way there opened with it (a door, a lift, the other side)
            by = order[blocked_at[k]]
            if by not in t["needs"] and by != k:
                t["needs"].append(by)
            t["notes"].append(f"reached on foot only after: {p.tasks[by]['title']}")
        end = ride_end(k, node) if node is not None else None   # where the ride gets off
        follow = sets_off(k)
        order.append(k)
        done.add(k)
        for key in t.pop("_then", []):     # a turret switch beside a crawl way's end: pressed on the way
            p.tasks[key]["_seq"], p.tasks[key]["_cut"] = len(order), cut
            if key not in want:
                want.append(key)
            order.append(key)
            done.add(key)
        if t.get("ride") and t["ride"].get("stops"):
            # a lift joins the waypoints by each of its stops
            for stop in t["ride"]["stops"]:
                n = graph.nearest([stop[0], stop[1], stop[2] + 24])
                if n is not None and place_ok(graph, n, stop, 300) and n not in starts:
                    starts.append(n)
        if pos:
            here_pos = graph.pos[node] if node is not None and place_ok(graph, node, pos) else pos
        if end is not None:
            here_pos = graph.pos[end]   # off the ride at its far stop, not at its foot
        for g in [g for g, info in closed.items() if all(o in done for o in info["openers"])]:
            info = closed.pop(g)
            opened.append((g, info))
            t.setdefault("opens", []).append(g)
            if not info["links"]:
                # the waypoints stop at it (a window, a shutter): join the two sides where a walk now gets across
                for pair in bridge(graph, info, walker, walker.movers(solid_now()) if walker else ()):
                    graph.since[pair] = graph.since[pair[::-1]] = len(order)     # walked only from here on
    # the exit last of all
    exits = [k for k in order if p.tasks[k]["kind"] == "exit"]
    return [k for k in order if k not in exits] + exits


def boxes_touch(a, b, gap):
    return all(abs(a["center"][i] - b["center"][i]) <= (a["size"][i] + b["size"][i]) / 2 + gap for i in range(3))


def side_nodes(graph, center, size, wide=False):
    """The waypoints near a wall-like gate on each side of its thin side: ([nodes before], [nodes after]). wide: up to
    256 units to the side of it too (a window in a hall the waypoints run along)."""
    axis = 0 if size[0] <= size[1] else 1
    other = 1 - axis
    sides = ([], [])
    for n, q in graph.pos.items():
        if abs(q[2] - center[2]) > size[2] / 2 + 96 or \
                abs(q[other] - center[other]) > size[other] / 2 + (256 if wide else 64):
            continue
        d = q[axis] - center[axis]
        if size[axis] / 2 < abs(d) <= size[axis] / 2 + 350:
            sides[d > 0].append(n)
    return sides


def bridge(graph, info, walker, movers, most=2):
    """Links across an opened gate the waypoint graph has none through: the nearest pairs either side that a walk over
    the brushes joins (without brushes: the nearest pair). Returns the pairs linked."""
    before, after = side_nodes(graph, info["center"], info["size"], wide=True)
    if not before or not after:
        return []
    c = info["center"]
    before = sorted(before, key=lambda n: math.dist(graph.pos[n], c))[:3]
    after = sorted(after, key=lambda n: math.dist(graph.pos[n], c))[:3]
    pairs = sorted(((a, b) for a in before for b in after),
                   key=lambda ab: math.dist(graph.pos[ab[0]], graph.pos[ab[1]]))
    out = []
    for a, b in pairs:
        if len(out) >= most:
            break
        if walker is not None and not (walker.walk(graph.pos[a], graph.pos[b], movers) or
                                       walker.walk(graph.pos[b], graph.pos[a], movers)):
            continue
        for x, y in ((a, b), (b, a)):
            edges = graph.nodes[x].setdefault("edges", [])
            if y not in edges:
                edges.append(y)
            if walker is not None:
                # the game's waypoints have no link here: the route walks these legs over the brushes
                legs = walker.legs(graph.pos[x], graph.pos[y], movers)
                if legs:
                    graph.walk_legs[(x, y)] = legs
        out.append((a, b))
        if walker is None:
            break
    return out


def straddles(graph, center, size, how):
    """A wall-like gate with waypoints close on both sides of its thin side: the waypoint graph often stops at a
    closed door instead of linking through it. A breakable counts only when it is as big as a doorway."""
    if not graph.nodes:
        return False
    axis = 0 if size[0] <= size[1] else 1
    other = 1 - axis
    if how == "break" and (size[2] < 96 or size[other] < 96):
        return False
    sides = [0, 0]
    for q in graph.pos.values():
        if abs(q[2] - center[2]) > size[2] / 2 + 64 or abs(q[other] - center[other]) > size[other] / 2 + 16:
            continue
        d = q[axis] - center[axis]
        if size[axis] / 2 < abs(d) <= size[axis] / 2 + 350:
            sides[d > 0] += 1
    return sides[0] > 0 and sides[1] > 0


def lifts(w, p):
    """A platform a script moves between two stops or more, called by something a player does: a "ride" task that
    needs the call. Returns the ride task keys."""
    out = []
    for index, o in w.objects.items():
        m, size = o.get("mover"), w.size(index)
        if not m or len(m["stops"]) < 2 or not size or size[2] > 24 or min(size[0], size[1]) < 48:
            continue
        for script in m["moved_by"]:
            got = p.how(f"script:{script}")
            if not got or got[1] not in ("entity", "script") or not got[0]:
                continue
            stops = [s["origin"] for s in m["stops"] if s.get("origin")]
            name = human(o['targetname'] or w.label(index))
            if len(stops) >= 2 and max(s[2] for s in stops) - min(s[2] for s in stops) < 32:
                # it moves sideways, not up and down: a bridge that slides into place, walked across once moved
                # where it is and where it slides to: its box stretched by the stops' span both ways along the
                # slide, and 48 up for the players on it
                span = [max(s[i] for s in stops) - min(s[i] for s in stops) for i in range(2)]
                c = w.position(index)
                key = p.task("walk", index, f"Walk across the {name} once it has moved into place", "entity",
                             needs=got[0], note=f"a bridge {script} slides into place (not a lift: no ride)",
                             bridge={"center": [c[0], c[1], c[2] + 24],
                                     "size": [size[0] + 2 * span[0], size[1] + 2 * span[1], size[2] + 48]})
                out.append(key)
                break
            key = p.task("walk", index, f"Ride the lift {name}", "entity",
                         needs=got[0], note=f"a platform {script} moves between {len(m['stops'])} stops",
                         ride={"mover": w.num(index) if w.num(index) is not None else o["targetname"],
                               "stops": stops})
            out.append(key)
            break
    return out


def box_of(w, t):
    if not isinstance(t["index"], int):
        return None
    c, s = w.position(t["index"]), w.size(t["index"])
    if not c or not s:
        return None
    return [ci - si / 2 for ci, si in zip(c, s)], [ci + si / 2 for ci, si in zip(c, s)]


def topo(p, keys):
    out, seen = [], set()

    def visit(k, depth=0):
        if k in seen or k not in p.tasks or depth > 60:
            return
        seen.add(k)
        for n in p.tasks[k]["needs"]:
            if n in keys:
                visit(n, depth + 1)
        out.append(k)
    for k in sorted(keys, key=p.order.index):
        visit(k)
    return out


# ------------------------------------------------------------------ walkthrough

def read_walkthrough(map_name):
    path = os.path.join(WALK_DIR, f"{map_name}.md")
    try:
        with open(path) as f:
            return f.read()
    except OSError:
        return None


def walkthrough_steps(text):
    """The numbered steps of a walkthrough's "## Steps" section (any numbered list when it has no such heading)."""
    steps, section, has_steps = [], None, bool(re.search(r"(?im)^#+\s*steps\b", text or ""))
    for line in (text or "").split("\n"):
        head = re.match(r"\s*#+\s*(.*)", line)
        if head:
            section = head.group(1).strip().lower()
            continue
        if has_steps and not (section or "").startswith("steps"):
            continue
        m = re.match(r"\s*(\d+)[.)]\s+(.*\S)", line)
        if m:
            steps.append((int(m.group(1)), re.sub(r"\s+", " ", m.group(2))))
    return steps


WORDS = re.compile(r"[a-z]+[0-9]*")
STOP = set("the a an to of and or in on at by for with from into its it is be then your you his her their this that "
           "there here up down left right next first second ahead back off over all each one two three use press walk "
           "switch trigger something door".split())
VERBS = (("take", ("take", "grab", "pick", "collect", "get the", "keycard", "key ")),
         ("kill", ("kill", "destroy", "defeat", "shoot", "break", "blow")),
         ("use", ("press", "use", "pull", "push", "activate", "turn", "flip", "hit the", "console", "panel")),
         ("walk", ("ride", "climb", "jump", "enter", "go through", "cross", "drop", "crawl", "follow")))
SYNONYMS = {"take": {"key", "keycard", "card", "take"}, "kill": {"kill"}, "exit": {"exit", "end", "ends", "level"},
            "use": {"switch", "button", "console", "panel"}}


def words_of(text):
    return {w for w in WORDS.findall((text or "").lower()) if w not in STOP and len(w) > 2}


def step_kind(text):
    low = text.lower()
    for kind, verbs in VERBS:
        if any(v in low for v in verbs):
            return kind
    return None


def walk_match(steps, bag):
    """The walkthrough step number sharing most words with a task's word bag (2 at least), or None."""
    best, best_n = None, 1
    for number, text in steps:
        n = len(bag & words_of(text))
        if n > best_n:
            best, best_n = number, n
    return best


# ------------------------------------------------------------------ output

def done_check(w, p, key, next_map):
    t = p.tasks[key]
    i = t["index"]
    if t["kind"] == "objective" and t.get("objective_id") is not None:
        return {"type": "objective", "id": t["objective_id"], "status": 1}
    if t["kind"] == "exit":
        return {"type": "map", "map": t.get("exit_to") or next_map} if (t.get("exit_to") or next_map) else None
    if not isinstance(i, int):
        return None
    num, cls = w.num(i), w.cls(i)
    live = w.live.get(num) if num is not None else None
    # a use or touch that unlocks a door: the door's lock is off
    for g in t.get("opens", []):
        gnum = w.num(g)
        if gnum is not None and w.cls(g) == "func_door" and w.flags(g) & 16:
            return {"type": "ent", "num": gnum, "flag_clear": 16, "classname": "func_door"}
    if live is None:
        return None
    if cls == "trigger_once" and t["kind"] in ("touch", "use"):
        return {"type": "ent", "num": num, "contents": 0, "classname": live["classname"]}
    if t["kind"] in ("kill", "shoot") and (live["classname"] in ("NPC", "func_breakable", "misc_model_breakable",
                                                                 "func_glass") or cls in BREAKABLES):
        return {"type": "ent", "num": num, "gone": True, "classname": live["classname"]}
    if t["kind"] == "use":
        for g in t.get("opens", []):
            gnum = w.num(g)
            if gnum is not None and w.cls(g) == "func_door":
                return {"type": "door", "num": gnum, "passable": True}
    return None


def build(map_name, dump=None, walkthrough=None):
    entities = bspents.entities(map_name)
    scripts = facts.load_scripts(entities)
    dump = dump or newest_dump(map_name)
    live, graph_nodes = read_dump(dump)
    text = walkthrough if walkthrough is not None else read_walkthrough(map_name)
    w, p, order, notes, main_exit = plan_level(map_name, entities, scripts, live, graph_nodes)
    if not live:
        notes.append("no live dump: brush positions and entity numbers are missing")
    next_map = CAMPAIGN[CAMPAIGN.index(map_name) + 1] if map_name in CAMPAIGN[:-1] else None
    order = apply_walkthrough(w, p, order, text, notes)
    ids = {k: f"t{i + 1}" for i, k in enumerate(order)}
    tasks = []
    for k in order:
        t = p.tasks[k]
        i = t["index"]
        ent = None
        if isinstance(i, int):
            e = w.ent(i)
            ent = {"num": w.num(i), "index": i, "classname": e.get("classname"),
                   "targetname": next((e[n] for n in facts.NAME_KEYS if e.get(n)), None)}
        item = {"id": ids[k], "title": t["title"], "kind": t["kind"], "ent": ent,
                "at": task_place(w, p, k), "needs": [ids[n] for n in t["needs"] if n in ids],
                "confidence": t["confidence"]}
        if t.get("objective"):
            # the game's number (the state files' objectives ids, objectives.h order); the name beside it
            item["objective"] = t.get("objective_id")
            item["objectiveName"] = t["objective"]
        check = done_check(w, p, k, next_map)
        if check:
            item["done"] = check
        if t.get("presses"):
            item["presses"] = t["presses"]
        if t.get("walk_step"):
            item["walkthrough"] = t["walk_step"]
        if t["notes"]:
            item["note"] = "; ".join(t["notes"][:3])[:300]
        tasks.append(item)
    sources = ["scripts", "entities"] + (["walkthrough"] if text else [])
    doc = {"map": map_name, "generated": time.strftime("%Y-%m-%d %H:%M:%S"), "sources": sources,
           "next": next_map, "dump": dump, "notes": notes, "tasks": tasks}
    return doc, (w, p, order, ids)


KIND_WORDS = {"take": ("key", "card", "grab", "take", "pick"), "use": ("press", "switch", "console", "panel", "use",
                                                                         "button", "lever"),
              "kill": ("kill", "shoot", "break", "destroy", "blow"), "shoot": ("shoot", "break", "window", "glass"),
              "touch": ("enter", "through", "go ", "reach"),
              "exit": ("exit", "end", "leave", "tunnel", "elevator")}


def match_score(bag, kind, text):
    low = text.lower()
    words = words_of(text)
    score = len(bag & words)
    if any(k in low for k in KIND_WORDS.get(kind, ())):
        score += 1
    return score


def align(tasks, steps):
    """Each task's walkthrough step by a monotone alignment (both lists run from the start to the exit): a task goes
    with a step when they share words and the step asks for that kind of thing; several tasks may share one step.
    tasks: [(word bag, kind)]; steps: [(number, text)]. Returns {task index: step number}."""
    n, m = len(tasks), len(steps)
    neg = float("-inf")
    dp = [[0.0] * (m + 1) for _ in range(n + 1)]
    back = [[None] * (m + 1) for _ in range(n + 1)]
    for i in range(1, n + 1):
        for j in range(1, m + 1):
            best, how = dp[i - 1][j], "skip_task"
            if dp[i][j - 1] > best:
                best, how = dp[i][j - 1], "skip_step"
            s = match_score(tasks[i - 1][0], tasks[i - 1][1], steps[j - 1][1])
            if s >= 2:
                for prev_j, h in ((j - 1, "match"), (j, "share")):
                    v = dp[i - 1][prev_j] + s if dp[i - 1][prev_j] != neg else neg
                    if v > best:
                        best, how = v, h
            dp[i][j], back[i][j] = best, how
    out, i, j = {}, n, m
    while i > 0 and j > 0:
        how = back[i][j]
        if how == "skip_step":
            j -= 1
        elif how == "skip_task":
            i -= 1
        else:
            out[i - 1] = steps[j - 1][0]
            i, j = i - 1, (j - 1 if how == "match" else j)
    return out


def apply_walkthrough(w, p, order, text, notes):
    """Marks each task with the walkthrough step that names it (a monotone alignment), and adds every walkthrough
    step that asks for an action no task covers as a task of its own (confidence walkthrough, no position), where
    the alignment puts it."""
    steps = walkthrough_steps(text)
    if not steps:
        return order
    exits = [k for k in order if p.tasks[k]["kind"] == "exit"]
    body = [k for k in order if k not in exits and p.tasks[k]["kind"] != "objective"]
    objs = [k for k in order if p.tasks[k]["kind"] == "objective"]
    bags = []
    for k in body + exits:
        t = p.tasks[k]
        bag = words_of(t["title"])
        if isinstance(t["index"], int):
            e = w.ent(t["index"])
            bag |= words_of(human(e.get("targetname") or "")) | words_of(re.sub(r"\d+", "", e.get("message") or ""))
            if w.cls(t["index"]) == "misc_security_panel":
                bag |= {"security", "key", "panel", "locked"}
        bags.append((bag, t["kind"]))
    if exits and steps:
        bags[-1][0].add("__last__")
    marks = align(bags, steps[:-1] + [(steps[-1][0], steps[-1][1] + " __last__")])
    seq = body + exits
    matched = set()
    for i, number in marks.items():
        p.tasks[seq[i]]["walk_step"] = number
        matched.add(number)
    added = 0
    for number, line in steps:
        kind = step_kind(line)
        if number in matched or not kind:
            continue
        title = line if len(line) <= 140 else line[:137].rsplit(" ", 1)[0] + "..."
        key = p.task(kind, f"walk:{number}", title, "walkthrough",
                     note=f"walkthrough step {number}; nothing in the map's wiring matched it, it may be one of the "
                          f"tasks around it in other words")
        p.tasks[key]["walk_step"] = number
        at = 1 if body and p.tasks[body[0]]["index"] == "intro" else 0
        for i, k in enumerate(body):
            n = p.tasks[k].get("walk_step")
            if n is not None and n <= number:
                at = i + 1
        body.insert(at, key)
        added += 1
    notes.append(f"walkthrough: {len(matched)} of {len(steps)} steps matched a task, {added} added as tasks")
    return body + objs + exits


# ------------------------------------------------------------------ the draft route

def stand_point(graph, reach_nodes, target, size=None):
    """Where a player stands to press something at `target`: the nearest waypoint, then moved up to 40 units from
    the thing's face toward it."""
    pool = [n for n in (reach_nodes if reach_nodes is not None else graph.nodes)
            if abs(graph.pos[n][2] - target[2]) <= 100 and math.hypot(graph.pos[n][0] - target[0],
                                                                      graph.pos[n][1] - target[1]) <= 400]
    node = graph.nearest(target, pool) if pool else None
    if node is None:
        return [round(target[0]), round(target[1]), round(target[2] - 16)]
    q = graph.pos[node]
    dx, dy = q[0] - target[0], q[1] - target[1]
    d = math.hypot(dx, dy)
    half = max(size[0], size[1]) / 2 if size else 8
    if d < 1:
        return [round(q[0]), round(q[1]), round(q[2])]
    want = min(d, half + 32)
    return [round(target[0] + dx / d * want), round(target[1] + dy / d * want), round(q[2])]


def exit_cast(w, index):
    """The triggers that spawn the cast of the cutscene an exit trigger starts, when nothing on the exit's own chain
    spawns them: artus_topside's end cinematic9 waits on cinematic9_desann, _jan and _tavion, spawners named
    tom_spawn that only trigger_once *19 on the way to the extraction pad fires; the run teleported past it and the
    cutscene stood still for 3 minutes. [(trigger index, [cast names])], triggers on from the start only."""
    if not isinstance(index, int):
        return []
    forward = {}
    for edge in w.facts["edges"]:
        forward.setdefault(edge[0], []).append(edge[2])
    seen, todo, names = {index}, [(index, 0)], []
    while todo:
        node, depth = todo.pop(0)
        nxt = list(forward.get(node, []))
        if isinstance(node, int) and w.cls(node).startswith("npc_") and w.ent(node).get("spawnscript"):
            nxt.append("script:" + facts.script_name(w.ent(node)["spawnscript"]))
        if isinstance(node, str) and node.startswith("script:"):
            names += (w.scripts.get(node[len("script:"):]) or {}).get("affects", [])
        for n in nxt:
            if n not in seen and depth < 8:
                seen.add(n)
                todo.append((n, depth + 1))
    out = {}
    for name in dict.fromkeys(names):
        for i, ent in enumerate(w.entities):
            if ent.get("NPC_targetname") != name or not w.cls(i).startswith("npc_") or i in seen:
                continue
            spawner = ent.get("targetname")
            if not spawner:
                continue
            for j, trig in enumerate(w.entities):
                if trig.get("target") == spawner and w.cls(j) in TRIGGERS and not w.flags(j) & START_INACTIVE \
                        and w.position(j):
                    out.setdefault(j, []).append(name)
    return sorted(out.items())


def exit_starter(w, index):
    """The targetname that switches on an exit trigger that starts inactive: the scriptrunner of the script whose
    target_activate turns it on (artus_topside: run_extraction_point -> extraction_point -> act_extraction_trig ->
    extraction_trig), else the target_activate's own name. None for a trigger on from the start or with no such
    chain."""
    if not isinstance(index, int) or w.cls(index) not in TRIGGERS or not w.flags(index) & START_INACTIVE:
        return None
    for edge in w.into.get(index, []):
        act = edge[0]
        if not isinstance(act, int) or w.cls(act) != "target_activate":
            continue
        for e2 in w.into.get(act, []):
            if isinstance(e2[0], str) and e2[0].startswith("script:"):
                summary = w.scripts.get(e2[0][len("script:"):]) or {}
                # not a script that also switches the trigger off (cairn_bay's elevators1: off while the lift
                # moves, on at the end; fired again mid-ride it would start the lift over), nor one that plays
                # NPCs something else spawns (doom_detention's cinematic30: fired alone, its cast is not there)
                if any(w.cls(i) == "target_deactivate" and w.ent(i).get("targetname") in summary.get("uses", [])
                       and w.ent(i).get("target") == w.ent(index).get("targetname") for i in range(len(w.entities))):
                    return None
                if any(w.cls(i).startswith("npc_") and w.ent(i).get("targetname")
                       and w.ent(i).get("NPC_targetname") in summary.get("affects", [])
                       for i in range(len(w.entities))):
                    return None
                for e3 in w.into.get(e2[0], []):
                    if isinstance(e3[0], int) and w.cls(e3[0]) == "target_scriptrunner" and \
                            w.ent(e3[0]).get("targetname"):
                        return w.ent(e3[0])["targetname"]
        if w.ent(act).get("targetname"):
            return w.ent(act)["targetname"]
    return None


def exit_cage(w, index, at, size):
    """A lift cage an exit trigger is switched on in: a trigger that starts inactive, whose script switches it on
    only while the cage it moves stands at a stop inside the box and off again while it moves (cairn_bay's
    elevators1: brokel3 loops between brokel3up and brokel3down, 16 s each way, end_trig_act at the bottom,
    end_trig_deact before going up; the single-player way down is hopping the three shaft lifts, which the bots do
    not do). None when there is no such cage; else {"num", "name", "stop", "center", "floor", "script"}: the cage's
    entity number, its script name, the stop's ref_tag origin, the cage's dump centre there and its floor height."""
    if not size or not isinstance(index, int) or w.cls(index) not in TRIGGERS or not w.flags(index) & START_INACTIVE:
        return None
    for edge in w.into.get(index, []):
        act = edge[0]
        if not isinstance(act, int) or w.cls(act) != "target_activate":
            continue
        for e2 in w.into.get(act, []):
            if not (isinstance(e2[0], str) and e2[0].startswith("script:")):
                continue
            name = e2[0][len("script:"):]
            summary = w.scripts.get(name) or {}
            for a in summary.get("acts", []):
                who, verb, where = a[0], a[1], a[2]
                if verb != "move" or not isinstance(where, str) or not where.startswith("tag:"):
                    continue
                tag = next((i for i in range(len(w.entities)) if w.cls(i) == "ref_tag"
                            and w.ent(i).get("targetname") == where[4:]), None)
                stop = facts._origin(w.ent(tag)) if tag is not None else None
                if not stop or any(abs(stop[i] - at[i]) > size[i] / 2 for i in (0, 1)) or \
                        not at[2] - size[2] / 2 - 64 <= stop[2] <= at[2] + size[2] / 2:
                    continue
                j = next((i for i in range(len(w.entities)) if w.ent(i).get("script_targetname") == who), None)
                num = w.num(j) if j is not None else None
                live = w.live.get(num) if num is not None else None
                if not live or not live.get("center") or not live.get("origin"):
                    continue
                center = [round(stop[k] + live["center"][k] - live["origin"][k]) for k in range(3)]
                floor = stop[2]
                walker = getattr(w, "walker", None)
                model = str(live.get("model") or "")
                if getattr(walker, "world", None) is not None and model[1:].isdigit() and \
                        0 < int(model[1:]) < len(walker.world.models):
                    import offgraph
                    m = walker.world.models[int(model[1:])]
                    mover = (int(model[1:]), tuple(center[k] - (m[k] + m[k + 3]) / 2 for k in range(3)))
                    a_, b_ = (stop[0], stop[1], stop[2] + 64), (stop[0], stop[1], stop[2] - 64)
                    fraction, start = offgraph.trace(walker.world, a_, b_, offgraph.FOOT_MINS, offgraph.FOOT_MAXS,
                                                     offgraph.SOLID, [mover])
                    if not start and fraction < 1:
                        floor = round(a_[2] - 128 * fraction)
                return {"num": num, "name": who, "stop": [round(c) for c in stop], "center": center,
                        "floor": floor, "script": name}
    return None


def exit_lift(w, index, at, size):
    """The lift an exit trigger is reached on: a level change box up in the air with no floor in it and a door moving
    up through it. ns_hideout's spplat1: its switch runs end_plat, which raises it only while Lando stands on it (the
    run walked under the box and waited for a level change that never came). None when the box has a floor or no
    mover reaches it; else {"index", "num", "name", "board", "center", "rise", "speed", "callers": [(trigger, conds)]}."""
    if not size or not isinstance(index, int):
        return None
    lo, hi = at[2] - size[2] / 2, at[2] + size[2] / 2
    walker = getattr(w, "walker", None)
    if walker is not None:
        import offgraph
        if offgraph.stand(walker.world, at[0], at[1], hi, size[2] + 96) is not None:
            return None         # a floor in or under the box: walked into
    for j, ent in enumerate(w.entities):
        if str(ent.get("classname", "")).lower() != "func_door" or str(ent.get("angle", "")).strip() != "-1":
            continue
        o = w.objects.get(j)
        live = w.live.get(o.get("num")) if o and o.get("num") is not None else None
        if not live or not any(live.get("size", [0])) or not ent.get("targetname"):
            continue
        c, sz = live["center"], live["size"]
        if abs(at[0] - c[0]) > sz[0] / 2 or abs(at[1] - c[1]) > sz[1] / 2:
            continue
        top = c[2] + sz[2] / 2
        try:
            rise = sz[2] - float(ent.get("lip", 8) or 0)
            speed = float(ent.get("speed", 100) or 100)
        except ValueError:
            continue
        if top >= lo or top + rise < lo:
            continue        # above the box already, or it stops below it
        # what moves it: triggers that fire it, straight or through a scriptrunner and its script (3 hops back)
        callers, seen, todo = [], {j}, [(j, [], 0)]
        while todo:
            node, conds, depth = todo.pop(0)
            for edge in w.into.get(node, []):
                src = edge[0]
                more = conds + list(edge[3] if len(edge) > 3 and edge[3] else [])
                if src in seen:
                    continue
                seen.add(src)
                if isinstance(src, int) and w.cls(src) in TRIGGERS:
                    callers.append((src, more))
                elif depth < 3:
                    todo.append((src, more, depth + 1))
        return {"index": j, "num": o.get("num"), "name": ent["targetname"], "center": [round(v) for v in c],
                "board": [round(c[0]), round(c[1]), round(top + 24)], "rise": rise, "speed": speed,
                "callers": callers}
    return None


TURRET_REACH, TURRET_SWITCH_REACH = 700, 800


def turret_switches(w):
    """[{"index", "at", "name", "turrets"}]: use-button triggers whose targets are misc_turrets (and the switch's
    own func_usable models), with the turrets' positions: a use toggles a misc_turret, so pressed once they are
    off."""
    out = []
    for i, ent in enumerate(w.entities):
        if w.cls(i) not in TRIGGERS or not w.flags(i) & USE_BUTTON or not ent.get("target"):
            continue
        named = [j for j, e in enumerate(w.entities) if e.get("targetname") == ent["target"]]
        turrets = [w.position(j) for j in named if w.cls(j) == "misc_turret" and w.position(j)]
        if turrets and all(w.cls(j) in ("misc_turret", "func_usable") for j in named) and w.position(i) and \
                not any(w.flags(j) & 1 for j in named if w.cls(j) == "misc_turret"):     # START_OFF: a use turns
                                                                                         # it on
            out.append({"index": i, "at": w.position(i), "name": ent["target"], "turrets": turrets})
    return out


def into_trigger(w, index, p):
    """p, a walk-in trigger's goal (its nearest waypoint), moved into the trigger's box when the player standing
    there would not touch it (by 8 or more): from p's side as deep as the brushes leave room (inside_spot), at p's
    height when that is within the box, else on the box's floor (trigger_floor). doom_shields' exit (trigger_once
    76, x -146..-110): its waypoint 112 at x -264 was the goal, radius 40, and both bots stood there 5 minutes."""
    if not isinstance(index, int) or w.cls(index) not in TRIGGERS or not p:
        return p
    at, size = w.position(index), w.size(index)
    if not at or not size:
        return p
    half = [c / 2 for c in size]
    top, bottom = at[2] + half[2], at[2] - half[2]
    level = p[2] - 24 <= top - 8 and p[2] + 40 >= bottom + 8
    if level and all(abs(p[i] - at[i]) <= half[i] + 15 - 8 for i in (0, 1)):
        return p
    z = p[2] if level else (trigger_floor(w, index) or [0, 0, p[2]])[2]
    return inside_spot(w, lambda d: tuple(min(max(p[i], at[i] - half[i] + min(d, half[i])), at[i] + half[i] -
                                                 min(d, half[i])) for i in (0, 1)), z, at, size)


def trigger_floor(w, index):
    """Where a player stands on the floor inside a tall trigger box with no waypoint near its middle: the middle's
    x, y and the player's origin height on the floor under it, when that height puts the player's box in the
    trigger (cairn_reactor's navsuc, trigger_once 86: 460 x 44 x 540, its middle 244 over the floor; the goto to the
    middle stopped the run although both bots stood in it). None when there is no such floor or no brushes."""
    if not isinstance(index, int) or w.cls(index) not in TRIGGERS:
        return None
    at, size = w.position(index), w.size(index)
    world = getattr(getattr(w, "walker", None), "world", None)
    if not at or not size or world is None:
        return None
    top, bottom = at[2] + size[2] / 2, at[2] - size[2] / 2
    for start in (at[2], top - 48, bottom + 64):
        z = offgraph.stand(world, at[0], at[1], start, start - bottom + 64)
        if z is not None and z - 24 <= top and z + 40 >= bottom:
            return [round(at[0]), round(at[1]), round(z)]
    return None


def floorless(w, index):
    """A trigger with no floor a player could stand on while touching it (none under its middle or its corners from
    its top to 64 below its bottom, in the map's brushes): reached only from a mover or in mid-air (ns_streets' obj3,
    over the dumpster's track at 1024). Its step is done when it fires, not when the bots stand there. False when the
    brushes cannot be read."""
    at, size = w.position(index), w.size(index)
    walker = getattr(w, "walker", None)
    world = walker.world if walker is not None else None
    if not at or not size or world is None:
        return False
    top, bottom = at[2] + size[2] / 2, at[2] - size[2] / 2
    dx, dy = max(size[0] / 2 - 12, 0), max(size[1] / 2 - 12, 0)
    for sx, sy in ((0, 0), (-dx, -dy), (dx, -dy), (-dx, dy), (dx, dy)):
        a = (at[0] + sx, at[1] + sy, top)
        fraction, start = offgraph.trace(world, a, (a[0], a[1], bottom - 64), offgraph.FOOT_MINS, offgraph.FOOT_MAXS,
                                         offgraph.SOLID | offgraph.WATER)
        if start or fraction < 1:
            return False
    return True


def inside_trigger(w, graph, index, at, size, toward=None):
    """(stand, look) for a USE_BUTTON trigger, which fires only for a player whose box touches it. Such triggers sit
    on a wall panel, so the middle is often in a brush: the stand point goes into the box from its edge as deep as
    the map's brushes leave the player room (inside_spot); 12 units outside it (the player's box, 15 wide each way,
    reached only 3 in) was too thin: ns_starpad's count2 switch (trigger 275), the host stopped 2 short and the
    press never fired it. FACING (spawnflag 2): on the side the trigger's angle looks away from, looking along the
    angle; else on the side of the nearest waypoint (or of the waypoint `toward`), looking at the middle."""
    half = [s / 2 for s in size] if size else [0, 0, 0]
    floor = at[2] - half[2] + 24
    if toward is not None and abs(graph.pos[toward][2] - floor) <= 48:
        best = toward
    else:
        near = [n for n in graph.nodes if abs(graph.pos[n][2] - floor) <= 48 and
                math.hypot(graph.pos[n][0] - at[0], graph.pos[n][1] - at[1]) <= 400] if graph.nodes else []
        best = min(near, key=lambda n: math.dist(graph.pos[n], at)) if near else None
    z = graph.pos[best][2] if best is not None else floor
    look = list(at)
    if w.flags(index) & 2:
        try:
            yaw = math.radians(float(w.ent(index).get("angle", "0")))
        except ValueError:
            yaw = 0.0
        dx, dy = math.cos(yaw), math.sin(yaw)
        edge = abs(dx) * half[0] + abs(dy) * half[1]
        look = [round(at[0] + 64 * dx), round(at[1] + 64 * dy), round(at[2])]
        return inside_spot(w, lambda d: (at[0] - dx * max(0, edge - d), at[1] - dy * max(0, edge - d)), z, at,
                           size), look
    if best is None:
        return [round(at[0]), round(at[1]), round(z)], look
    p = graph.pos[best]
    # into the box only along the axes the waypoint is out of it on (the side it comes from)
    return inside_spot(w, lambda d: tuple(at[i] - half[i] + min(d, half[i]) if p[i] < at[i] - half[i] else
                                          at[i] + half[i] - min(d, half[i]) if p[i] > at[i] + half[i] else p[i]
                                          for i in (0, 1)), z, at, size), look


INSIDE_DEPTHS = (15, 8, 0)      # how far the player's middle goes in past the trigger box's edge, deepest first


def solid_by(walker, at, size, reach=64):
    """(model, offset) of the live dump's solid brush entities within `reach` of the box at/size: the switch's own
    model (ns_starpad's func_usable relay6 beside trigger 275) and the doors and statics round it."""
    out = []
    for ent in getattr(walker, "live", {}).values():
        model, c, z = str(ent.get("model") or ""), ent.get("center"), ent.get("size")
        if not model.startswith("*") or not model[1:].isdigit() or not c or not z or \
                not int(ent.get("contents") or 0) & offgraph.SOLID:
            continue
        n = int(model[1:])
        if not 0 < n < len(walker.world.models) or \
                any(abs(c[i] - at[i]) > (z[i] + size[i]) / 2 + reach for i in range(3)):
            continue
        mins, maxs = walker.world.models[n][0:3], walker.world.models[n][3:6]
        out.append((n, tuple(round(c[i] - (mins[i] + maxs[i]) / 2, 1) for i in range(3))))
    return tuple(sorted(out))


def inside_spot(w, place, z, at, size):
    """The first of place(depth) for INSIDE_DEPTHS where the player's box is clear of the map's brushes and the solid
    entities by the trigger (solid_by) and has a floor under it; the box's edge (depth 0: the player's box 15 into
    it) when none is or the brushes cannot be read."""
    walker = getattr(w, "walker", None)
    world = getattr(walker, "world", None)
    movers = solid_by(walker, at, size) if world is not None and size else ()
    for d in INSIDE_DEPTHS:
        x, y = place(d)
        q = (x, y, z + 2)       # 2 up: a waypoint's height is often 24 over a floor at -63.875, the box in it
        if world is not None and not offgraph.trace(world, q, q, movers=movers)[1] and \
                offgraph.floor_under(world, q, movers) is not None:
            return [round(x), round(y), round(z)]
    x, y = place(0)
    return [round(x), round(y), round(z)]


def load_walkmap(map_name):
    try:
        import walkmap
    except ImportError:
        return None
    return walkmap.load(map_name)


def seg_dist2d(a, b, c):
    """Distance across the floor from point c to the segment a-b."""
    ax, ay, bx, by = a[0], a[1], b[0], b[1]
    dx, dy = bx - ax, by - ay
    t = 0.0 if dx == dy == 0 else max(0.0, min(1.0, ((c[0] - ax) * dx + (c[1] - ay) * dy) / (dx * dx + dy * dy)))
    return math.hypot(ax + t * dx - c[0], ay + t * dy - c[1])


RIDE_Z = 28     # a player's origin above a platform's stop (the brush's middle; 6 to its top, 24 to the origin)


def ride_stops(stops, here_z):
    """(the stop a player boards at, the stop the ride takes them to): boarded on the player's level, off at the
    stop farthest from it."""
    board = min(stops, key=lambda s: abs(s[2] + RIDE_Z - here_z))
    return board, max(stops, key=lambda s: abs(s[2] - board[2]))


def landing(graph, stop):
    """(waypoint, point) where a ride gets off: the nearest waypoint on the stop's level (within 48 up or down and
    300 across), else the platform itself at that level."""
    level = stop[2] + RIDE_Z
    pool = [n for n in graph.nodes if abs(graph.pos[n][2] - level) <= 48 and
            math.hypot(graph.pos[n][0] - stop[0], graph.pos[n][1] - stop[1]) <= 300] if graph.nodes else []
    if pool:
        node = min(pool, key=lambda n: math.hypot(graph.pos[n][0] - stop[0], graph.pos[n][1] - stop[1]))
        return node, graph.pos[node]
    return None, [round(stop[0]), round(stop[1]), round(level)]


def boarding_spot(w, graph, t, stop):
    """(spot, waypoint) to wait for a lift at: beside the platform at the boarding stop, 24 past its edge toward the
    nearest waypoint on that level, walked to from that waypoint over the map's brushes (the walk map's check);
    the waypoint itself when that walk fails; (None, None) when no waypoint is on that level."""
    level = stop[2] + RIDE_Z
    node, _ = landing(graph, stop)
    if node is None:
        return None, None
    q = graph.pos[node]
    size = w.size(t["index"]) or [64, 64, 12]
    dx, dy = q[0] - stop[0], q[1] - stop[1]
    d = math.hypot(dx, dy)
    if d < 1:
        return list(q), node
    edge = max(size[0], size[1]) / 2 + 24
    if d <= edge:
        return list(q), node
    spot = [round(stop[0] + dx / d * edge), round(stop[1] + dy / d * edge), round(level)]
    walker = getattr(w, "walker", None)
    if walker is not None:
        spot = [round(c) for c in walker.free(spot, ())]
        if not walker.walk(q, spot, ()):
            return list(q), node
    return spot, node


WET_COST = 5000     # a waypoint in a hurt volume: the walk goes round it wherever a dry way exists


def hurt_of(w):
    """The map's trigger_hurt volumes on from the start (walkmap.hurt_boxes of the live dump), [] without one."""
    try:
        import walkmap
        return walkmap.hurt_boxes(list(w.live.values()), walkmap.map_keys(w.map) if getattr(w, "map", None) else None)
    except Exception:
        return []


HURT_EDGE = 64      # a waypoint link this near a hurt volume (across) is walked waypoint by waypoint


def over_hurt(route, pos, boxes, ahead=3):
    """The index in the waypoint route up to which the walk goes waypoint by waypoint, or None: one past the last
    waypoint from which a shortcut the game's walk may take (straight to one up to `ahead` further on) passes over a
    hurt volume below it: kejim_base's walk from
    the coolant lift to the cell elevator, waypoints 74-73-72-69 round the cell pit, which the game's walk cut across
    and fell into (trigger_hurt 135, both players dead). Waypoint by waypoint that far; the game's own walk after."""
    if not boxes or not route or len(route) < 2:
        return None
    import walkmap
    last = None
    for i in range(len(route) - 1):
        # a link that runs within HURT_EDGE of a hurt volume counts as wet: kejim_base's 73-72 along the cell pit,
        # where the game's walk drifted 90 off the line and fell in (kb12, twice)
        p, q = pos[route[i]], pos[route[i + 1]]
        for h in boxes:
            mins, maxs = h["box"]
            if min(p[2], q[2]) >= mins[2] - 24 and walkmap.segment_hits_box(
                    (p[0], p[1], 0), (q[0], q[1], 0), (mins[0], mins[1], -1), (maxs[0], maxs[1], 1), pad=HURT_EDGE):
                last = max(last or 0, i + 1)
    for i in range(len(route) - 2):
        for j in range(i + 2, min(len(route), i + ahead + 1)):
            p, q = pos[route[i]], pos[route[j]]
            for h in boxes:
                mins, maxs = h["box"]
                if min(p[2], q[2]) >= mins[2] - 24 and walkmap.segment_hits_box(
                        (p[0], p[1], 0), (q[0], q[1], 0), (mins[0], mins[1], -1), (maxs[0], maxs[1], 1), pad=16):
                    last = max(last or 0, i + 1)     # a goto to the waypoint after i: no shortcut from i
    return last


def wet_nodes(w, graph, boxes=None):
    """{waypoint: [trigger_hurt numbers]} of the waypoints a player standing there touches a hurt volume (on from the
    start) at: kejim_base's cell pit (trigger_hurt 135) under the walk to the cell elevator."""
    import walkmap
    boxes = hurt_of(w) if boxes is None else boxes
    if not boxes:
        return {}
    out = {}
    for n, q in graph.pos.items():
        nums = [h["num"] for h in boxes if walkmap.in_hurt(q, [h["box"]])]
        if nums:
            out[n] = nums
    return out


MINE_SHOT = (288, 1024)     # a trip mine is shot from this far: out of its blast (LT_SPLASH_RAD 256), in reach
MINE_BEAM = 2048            # laserTrapThink: the beam runs this far from the mine, up to the next wall
MINE_TOUCH = 20             # a player box (16) and the beam's (4): this near the beam on the flat sets it off


def trip_beams(w):
    """The map's laser trip mines as the game sets them up (SP_misc_trip_mine, touchLaserTrap): stuck on the wall
    128 ahead of their origin along their angle, the beam from 32 off the wall straight out to the next wall.
    [{index, num, at, start, end}]: num the live dump's (None when unmatched), at where the mine sits. Once per map."""
    if getattr(w, "_trip_beams", None) is not None:
        return w._trip_beams
    world = load_world(w.map)
    out = []
    live = list(w.live.values()) if isinstance(getattr(w, "live", None), dict) else list(getattr(w, "live", None) or [])
    mines = [e for e in live if e.get("classname") == "misc_trip_mine" and e.get("origin")]
    for i, e in enumerate(w.entities if world is not None else []):
        if e.get("classname") != "misc_trip_mine" or not e.get("origin"):
            continue
        o = [float(c) for c in e["origin"].split()]
        yaw = math.radians(float(e.get("angle") or (e.get("angles") or "0 0 0").split()[1]))
        f = (math.cos(yaw), math.sin(yaw), 0.0)
        fraction, start = offgraph.trace(world, tuple(o), tuple(o[k] + 128 * f[k] for k in range(3)), (0, 0, 0),
                                         (0, 0, 0), 1)
        if start or fraction >= 1:
            continue        # in a brush, or no wall ahead: the game drops it
        at = [o[k] + 128 * fraction * f[k] for k in range(3)]
        s = [at[k] - 32 * f[k] for k in range(3)]
        fraction, _ = offgraph.trace(world, tuple(s), tuple(s[k] - MINE_BEAM * f[k] for k in range(3)), (-4, -4, -4),
                                     (4, 4, 4), 1)
        end = [s[k] - MINE_BEAM * fraction * f[k] for k in range(3)]
        num = w.num(i)
        if num is None:
            num = next((m["num"] for m in mines if math.dist(m["origin"], at) <= 12), None)
        out.append({"index": i, "num": num, "at": [round(c, 1) for c in at], "start": s, "end": end})
    w._trip_beams = out
    return out


def seg_seg_dist2d(a, b, c, d):
    """Distance across the floor between the segments a-b and c-d (0 when they cross)."""
    def side(p, q, r):
        return (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0])
    d1, d2, d3, d4 = side(c, d, a), side(c, d, b), side(a, b, c), side(a, b, d)
    if ((d1 > 0) != (d2 > 0)) and ((d3 > 0) != (d4 > 0)) and 0 not in (d1, d2, d3, d4):
        return 0.0
    return min(seg_dist2d(a, b, c), seg_dist2d(a, b, d), seg_dist2d(c, d, a), seg_dist2d(c, d, b))


def beam_cross(beam, a, b):
    """True when a player walking from origin a to origin b touches the beam (its height within the box's)."""
    z = beam["start"][2]
    if not min(a[2], b[2]) - 24 - 4 <= z <= max(a[2], b[2]) + 40 + 4:
        return False
    return seg_seg_dist2d(a, b, beam["start"], beam["end"]) <= MINE_TOUCH


def mine_spot(w, graph, before, beam, beams, toward):
    """Where a player shoots the mine from on the way to its beam: back from the last waypoint before the beam
    (16 to 320 along the way it came), then the waypoints before it and theirs: MINE_SHOT away, in sight of the
    mine (solid brushes only; a door in the way is waited for), off every beam. None when there is none."""
    world = load_world(w.map)
    if world is None or not before:
        return None
    last = graph.pos[before[-1]]
    cands = []
    back = (last[0] - toward[0], last[1] - toward[1])     # away from the beam, against the way on
    n = math.hypot(*back) or 1.0
    for k in range(16, 321, 16):
        x, y = round(last[0] + back[0] / n * k), round(last[1] + back[1] / n * k)
        z = offgraph.stand(world, x, y, last[2] + 40, 120)
        if z is not None:
            cands.append([x, y, round(z, 1)])
    for node in reversed(before):
        cands.append(list(graph.pos[node]))
        cands.extend(list(graph.pos[m]) for m in graph.nodes[node]["edges"] if m in graph.pos)
    for c in cands:
        eye = (c[0], c[1], c[2] + 26)
        if not MINE_SHOT[0] <= math.dist(eye, beam["at"]) <= MINE_SHOT[1]:
            continue
        fraction, start = offgraph.trace(world, eye, tuple(beam["at"]), (0, 0, 0), (0, 0, 0), 1)
        end = [eye[k] + (beam["at"][k] - eye[k]) * fraction for k in range(3)]
        if start or math.dist(end, beam["at"]) > 12:
            continue
        if any(beam_cross(b, c, c) for b in beams):
            continue
        return c
    return None


def mine_shots(w, graph, route, text, tid, shot, item):
    """Steps that shoot the laser trip mines whose beam the waypoint walk along `route` crosses, before that walk
    (kejim_base run 46049: both bots walked into the lab's trip1 beams after the place-mines trigger, killed, the
    level reloaded). Each from mine_spot, a door between it and the mine waited for; no spot: a note, left alone."""
    beams = trip_beams(w)
    steps, last_spot = [], None
    if not beams or not route:
        return steps
    live = w.live if isinstance(getattr(w, "live", None), dict) else {}
    for i in range(len(route) - 1):
        a, b = graph.pos[route[i]], graph.pos[route[i + 1]]
        for beam in beams:
            if beam["index"] in shot or not beam_cross(beam, a, b):
                continue
            shot.add(beam["index"])
            name = f"the trip mine {beam['num'] if beam['num'] is not None else 'at ' + str(beam['at'])}"
            spot = mine_spot(w, graph, route[:i + 1], beam, beams, b)
            if spot is None:
                item["note"] = "; ".join(x for x in (item.get("note"), (
                    f"{name}'s beam crosses the way there (waypoints {route[i]} to {route[i + 1]}): no spot to shoot "
                    f"it from ({MINE_SHOT[0]} to {MINE_SHOT[1]} away, in sight), left alone")) if x)
                continue
            eye = (spot[0], spot[1], spot[2] + 26)
            for num, e in live.items():
                if e.get("classname") == "func_door" and e.get("center") and e.get("size") and \
                        segment_hits_box(eye, beam["at"], [e["center"][k] - e["size"][k] / 2 for k in range(3)],
                                         [e["center"][k] + e["size"][k] / 2 for k in range(3)]):
                    steps.append({"do": "wait", "text": f"the door {num} before {name} open: {text}",
                                  "until": {"type": "ent", "num": num, "from": e["center"], "by": 16,
                                            "classname": "func_door"}, "timeout": 12, "task": tid, "optional": True})
            if spot != last_spot:
                steps.append({"do": "goto", "who": "both", "at": spot, "radius": 24, "timeout": 30,
                              "text": f"to shoot {name}: {text}", "task": tid, "optional": True})
                last_spot = spot
            f = [beam["start"][k] - beam["at"][k] for k in range(3)]
            aim = " ".join(f"{round(beam['at'][k] + f[k] / 16, 1):g}" for k in range(3))     # 2 off the wall
            steps += [{"do": "console", "who": "host", "cmd": "bot_fight 0", "after": 0.3, "text": "hold fire",
                       "task": tid},
                      {"do": "console", "who": "host", "cmd": f"bot_look {aim}", "after": 0.5,
                       "text": f"aim at {name}", "task": tid},
                      {"do": "console", "who": "host", "cmd": "bot_tap attack 2000", "after": 2.5,
                       "text": f"shoot {name}", "task": tid},
                      {"do": "console", "who": "host", "cmd": "bot_look off", "after": 0.3, "text": "stop aiming",
                       "task": tid},
                      {"do": "console", "who": "host", "cmd": "bot_fight 1", "after": 0.3, "text": "fight again",
                       "task": tid}]
            if beam["num"] is not None:
                steps.append({"do": "wait", "text": f"{name} shot: gone", "task": tid, "optional": True,
                              "until": {"type": "ent", "num": beam["num"], "gone": True,
                                        "classname": "misc_trip_mine"}, "timeout": 6})
    return steps


UNLOCK_RADIUS = 16     # the goto into an unlocking trigger: the player's box well inside it


def walk_unlocks(w, graph):
    """Locked doors (func_door spawnflags 16) that a walk-in trigger_once or trigger_multiple fires: {waypoint link
    through the door: {"door", "triggers", "done"}}. In SP the player walks through the trigger on the way and the door
    unlocks; the bots stop at the waypoints, which can stay short of it. doom_shields' door 183 (controls_door):
    trigger_once 125 (y 62..98) lies before it, waypoint 31 (512 0 24) is 48 short of the box, and every walk and
    teleport ended outside it (run 20261209-113237-52148); a goto into the box unlocked it in 1.35 s (run
    20261209-122606-2613). Not a use, NPC-only, facing, fire-button or switched-off trigger: those need more than a
    walk."""
    out = {}
    if not graph.nodes:
        return out
    for g in w.objects:
        if w.cls(g) != "func_door" or not w.flags(g) & 16:
            continue
        center, size = w.position(g), w.size(g)
        if not center or not size:
            continue
        triggers = [e[0] for e in w.into.get(g, []) if e[1] == "fires" and w.cls(e[0]) in ("trigger_once", "trigger_multiple")
                    and not w.flags(e[0]) & (USE_BUTTON | NPC_ONLY | INACTIVE | 2 | 8)    # 2 FACING, 8 FIRE_BUTTON
                    and w.position(e[0]) and w.size(e[0])]
        if not triggers:
            continue
        links = graph.links_through(center, size)
        if w.num(g) is not None:
            links |= graph.walk_through(w.num(g))
        info = {"door": g, "triggers": triggers, "done": False}
        for link in links:
            out.setdefault(link, info)
    return out


def unlock_steps(w, graph, unlocks, a, b, text, tid):
    """The steps that unlock a locked door the waypoint link a -> b runs through (walk_unlocks): the host walks into
    the trigger on a's side of it (no shortcut: a teleport lands where the walk would), then a short wait for the
    lock to go. Once per door; none when the trigger is on the far side (the walk there is behind the door)."""
    u = unlocks.get((a, b))
    if not u or u["done"]:
        return []
    pa, pb = graph.pos[a], graph.pos[b]
    near = [i for i in u["triggers"] if math.dist(w.position(i), pa) < math.dist(w.position(i), pb)]
    if not near:
        return []
    u["done"] = True
    trig = min(near, key=lambda i: math.dist(w.position(i), pa))
    door = u["door"]
    steps = [{"do": "goto", "who": "host", "at": into_trigger(w, trig, pa), "radius": UNLOCK_RADIUS, "timeout": 30,
              "noshortcut": True, "optional": True, "task": tid,
              "text": f"walk into {w.label(trig)} by the locked {w.label(door)}: it unlocks it, on the way: {text}"}]
    if w.num(door) is not None:
        steps.append({"do": "wait", "until": {"type": "ent", "num": w.num(door), "flag_clear": 16,
                                              "classname": "func_door"},
                      "timeout": 5, "optional": True, "task": tid, "text": f"the {w.label(door)} is unlocked"})
    return steps


def spawn_node(w, graph):
    """The waypoint by where the players start: player 0 in the live dump, else the map's info_player_start."""
    live = getattr(w, "live", None) or {}
    me = live.get(0) if isinstance(live, dict) else next((e for e in live if e.get("num") == 0), None)
    pos = me.get("origin") if me else None
    if pos is None:
        spot = next((e for e in w.entities if e.get("classname") == "info_player_start"), None)
        pos = facts._origin(spot) if spot else None
    return graph.nearest(pos) if pos and graph.nodes else None


def route_for(doc, w, p, order, ids, graph_nodes):
    graph = getattr(w, "graph", None) or Graph(graph_nodes)
    unlocks = walk_unlocks(w, graph)        # locked doors a walk-in trigger by them unlocks: into it on the way
    shot_mines = set()      # trip mines a shot step is already in the route for
    turret_offs = turret_switches(w)        # switches that turn misc_turrets off: pressed once, before the first
                                            # task by their turrets
    hurt = hurt_of(w)
    wet = wet_nodes(w, graph, hurt)
    wet_tasks = {}      # task id -> the hurt volumes its walk there crosses (no dry way)
    goal_tasks, todo = set(), [k for k in order if p.tasks[k]["kind"] in ("objective", "exit")]
    while todo:
        k = todo.pop()
        if k in goal_tasks or k not in p.tasks:
            continue
        goal_tasks.add(k)
        todo.extend(n for n in p.tasks[k]["needs"] if not p.tasks.get(n, {}).get("gate_of"))
    intro = ids.get(("cutscene", "intro", None))
    steps = [{"do": "wait", "text": "intro cutscene over", "until": {"type": "camera_off"}, "timeout": 90}]
    if intro:
        steps[0]["task"] = intro
    here = None
    last_at = None      # where the last step sent the players
    for k, item in zip(order, doc["tasks"]):
        for s in reversed(steps):
            if s.get("at") or s.get("off"):
                last_at = s.get("off") or s.get("at")
                break
        t = p.tasks[k]
        tid = item["id"]
        at = item["at"]
        conf = item["confidence"]
        # a guess, or a task only there because the waypoints run through a door it opens: the run goes on without it
        optional = conf in ("guess", "walkthrough") or k not in goal_tasks
        text = item["title"]
        size = w.size(t["index"]) if isinstance(t["index"], int) else None
        for sw in [x for x in turret_offs if at and not x.get("done") and math.dist(x["at"], at) <= TURRET_SWITCH_REACH
                   and any(math.dist(q, at) <= TURRET_REACH for q in x["turrets"])]:
            # cairn_bay's turoff (trigger_multiple 162): the four misc_turrets over the shaft room killed both bots
            # twice by the brokedoor trigger (run 20261209-095029-64845); the single-player player switches them off
            sw["done"] = True
            stand, look = inside_trigger(w, graph, sw["index"], sw["at"], w.size(sw["index"]))
            steps.append({"do": "use", "who": "host", "at": stand, "look": look, "radius": 12, "timeout": 40,
                          "after": 0.5, "task": tid, "optional": True,
                          "text": f"switch off the {len(sw['turrets'])} turrets by it ({sw['name']}) before: {text}"})
            if graph.nodes:
                here = graph.nearest(stand)
        if at and graph.nodes:
            # waypoints along the way every ~900 units, so a stuck walk is seen early
            target = graph.nearest(t["_stand"]) if t.get("_stand") else graph.nearest(at, box=box_of(w, t))
            crawl = t.get("_crawl")
            if crawl is not None:
                # a crawl way (order_tasks' take_crawl): the waypoints to its mouth, then its legs; on along it
                target = t["_crawl_from"] if t.get("_crawl_from") is not None else here
            # not across a gate opened later on (a window not yet broken)
            cut = t.get("_cut", frozenset()) | {l for l, s in graph.since.items() if s > t.get("_seq", 10 ** 6)}
            route = graph.path(here, target, cut) if here is not None else None
            if here is None and unlocks:
                # the first walk is the game's own from the spawn (no waypoint steps), but a locked door on it that a
                # trigger by it unlocks still needs the walk into the trigger (doom_shields' door 183, step 2)
                start = spawn_node(w, graph)
                way = graph.path(start, target, cut) if start is not None and target is not None else None
                for a, b in zip(way or [], (way or [])[1:]):
                    steps.extend(unlock_steps(w, graph, unlocks, a, b, text, tid))
            dense, through = False, []
            if route and wet and any(n in wet for n in route[1:]):
                # the shortest way runs through a hurt volume: a dry way if there is one, every waypoint of it a
                # goto (the game's own walk would take the wet one); else the wet one, marked for the health check
                dry = graph.path(here, target, cut, set(wet), WET_COST)
                if dry and not any(n in wet for n in dry[1:]):
                    route, dense = dry, True
                else:
                    through = sorted({num for n in route[1:] if n in wet for num in wet[n]})
            dense_to = None     # dense up to this route index only (over_hurt); all of it when None
            if route and not dense and not through:
                dense_to = over_hurt(route, graph.pos, hurt)
                # dry, but a shortcut off it falls into a hurt volume: waypoint by waypoint past it, then the game's
                # own walk (a waypoint further on can be behind a door still locked: kejim_base's scenario2_door)
                dense = dense_to is not None
            if route:
                steps.extend(mine_shots(w, graph, route, text, tid, shot_mines, item))
                walked, last = 0.0, route[0]
                for n in route[1:-1] + [route[-1]]:
                    got = unlock_steps(w, graph, unlocks, last, n, text, tid)
                    if got:
                        steps.extend(got)
                        walked = 0.0
                    legs = graph.walk_legs.get((last, n))
                    if legs and (last, n) in graph.walk_fallback and "settle check refused" not in (item.get("note") or ""):
                        item["note"] = "; ".join(x for x in (item.get("note"), (
                            f"the way there (waypoints {last} to {n}) drops onto a landing the walk map's settle "
                            f"check refused (near an edge or a slope): the only way it found")) if x)
                    if legs:
                        # a walk the game's waypoints do not have (a walk map link, a way through an opened window):
                        # leg by leg, each straight and clear by the bot's own walk check, a jump or a drop its own
                        for prev, leg in zip(legs, legs[1:]):
                            step = {"do": "leg", "who": "both", "from": prev[:3], "to": leg[:3], "how": leg[3],
                                    "radius": 24, "timeout": 20, "text": f"on the way ({leg[3]}): {text}",
                                    "task": tid, "optional": True}
                            if leg[3] == "gap" and len(leg) > 4 and leg[4]:
                                step["runup"] = list(leg[4])    # where the run starts, behind the takeoff
                            elif leg[3] == "jump" and len(leg) > 4 and leg[4]:
                                step["raise"] = leg[4]          # the goal sent this much higher (walk map movers)
                            steps.append(step)
                        walked = 0.0
                    walked += math.dist(graph.pos[last], graph.pos[n])
                    last = n
                    if n == route[-1]:
                        break
                    if walked >= 900 or (dense and not legs and (dense_to is None or route.index(n) <= dense_to)):
                        steps.append({"do": "goto", "who": "both", "at": graph.pos[n], "radius": 64, "timeout": 40,
                                      "text": f"on the way{' (dry)' if dense else ''}: {text}", "task": tid,
                                      "optional": True})
                        walked = 0.0
                if through:
                    wet_tasks[tid] = through      # the walk crosses these hurt volumes: health first
            here = target
            if crawl:
                for prev, leg in zip(crawl, crawl[1:]):
                    steps.append({"do": "leg", "who": "both", "from": prev[:3], "to": leg[:3], "how": leg[3],
                                  "radius": 24, "timeout": 25, "text": f"crawl way ({leg[3]}): {text}", "task": tid,
                                  "optional": True})
                here = graph.nearest(crawl[-1][:3])
        check = item.get("done")
        if t["kind"] == "cutscene" and t["index"] == "intro":
            continue        # the first step
        if t.get("by_itself"):
            steps.append({"do": "wait", "text": text, "until": check, "timeout": 240, "task": tid})
            continue
        if t["kind"] == "objective" and conf == "guess" and not t["needs"]:
            continue        # nothing in this level completes it: no wait for it
        if t["kind"] == "objective":
            steps.append({"do": "wait", "text": text, "until": check or {"type": "camera_off"}, "timeout": 20,
                          "task": tid, "optional": True})
            continue
        if not at:
            continue        # no place in the map (a walkthrough step): shown in the list, no route step
        if t.get("ride") and t["ride"]["mover"] is not None and t["ride"]["stops"]:
            # the level the players are on: where the last step left them (the waypoint walk's node can be the
            # lift's other end)
            here_z = last_at[2] if last_at else graph.pos[here][2] if here is not None and here in graph.pos else at[2]
            board, stop = ride_stops(t["ride"]["stops"], here_z)
            spot, _ = boarding_spot(w, graph, t, board)
            if spot:
                steps.append({"do": "goto", "who": "both", "at": spot, "radius": 32, "timeout": 60,
                              "text": f"to board: {text}", "task": tid, "optional": True})
            node, off = landing(graph, stop)
            steps.append({"do": "ride", "who": "both", "mover": str(t["ride"]["mover"]), "off": off, "timeout": 60,
                          "text": text, "task": tid, "optional": True})
            here = node if node is not None else here
            continue
        if t.get("bridge") and t["bridge"].get("links") and graph.nodes:
            # walked across once it has moved: from the end of a link across it nearer the player to the far end
            a, b = min(t["bridge"]["links"], key=lambda l: math.dist(graph.pos[l[0]], graph.pos[here])
                       if here is not None else 0)
            for n, words in ((a, "to the bridge"), (b, "across the bridge")):
                steps.append({"do": "goto", "who": "both", "at": graph.pos[n], "radius": 48, "timeout": 60,
                              "text": f"{words}: {text}", "task": tid, "optional": optional})
            here = b
            continue
        if t["kind"] in ("touch", "walk"):
            node = graph.nearest(at, box=box_of(w, t)) if graph.nodes else None
            point = graph.pos[node] if node is not None and place_ok(graph, node, at) else at
            if point is at and t["kind"] == "touch":
                point = trigger_floor(w, t["index"]) or at
            radius, facing = 40, None
            if t["kind"] == "touch" and isinstance(t["index"], int) and w.cls(t["index"]) in TRIGGERS and size \
                    and max(size[0], size[1]) <= 160 and w.flags(t["index"]) & 2:
                if any(abs(point[i] - at[i]) > size[i] / 2 for i in range(2)):
                    # the nearest waypoint is out of the box (ns_streets' cinematic15 start, 76 x 108: the
                    # waypoint 76 east of it; the shortcut put the bots there, the trigger never fired): its middle,
                    # at the floor (the waypoint's height when it is about there)
                    z = round(at[2] - size[2] / 2 + 24)
                    if node is not None and abs(graph.pos[node][2] - z) <= 48:
                        z = round(graph.pos[node][2])
                    point, radius = [round(at[0]), round(at[1]), z], 16
                if w.flags(t["index"]) & 2:
                    # FACING (g_trigger.cpp): it fires only for a player looking along its angle
                    yaw = math.radians(float(w.ent(t["index"]).get("angle", 0) or 0))
                    facing = [round(point[0] + 256 * math.cos(yaw)), round(point[1] + 256 * math.sin(yaw)),
                              point[2] + 16]
            if not facing and t["kind"] == "touch":
                point = into_trigger(w, t["index"], point)
            if facing:
                steps.append({"do": "console", "who": "both", "cmd": f"bot_look {facing[0]} {facing[1]} {facing[2]}",
                              "after": 0.3, "text": f"{text}: facing its way", "task": tid})
            # a FACING trigger: the trigger firing is the step (the cutscene it starts moves Kyle, and two bots
            # do not both fit its middle), not both bots standing there
            # a trigger with no floor by it (floorless): the bots cannot stand there (the shortcut drops them through
            # it), so it firing is the step too
            judged = bool(check) and (bool(facing) or (t["kind"] == "touch" and isinstance(t["index"], int)
                                                       and w.cls(t["index"]) in TRIGGERS and floorless(w, t["index"])))
            steps.append({"do": "goto", "who": "both", "at": point, "radius": radius, "timeout": 60, "text": text,
                          "task": tid, "optional": optional or judged})
            if check:
                steps.append({"do": "wait", "text": f"{text}: done", "until": check, "timeout": 10 if judged else 6,
                              "task": tid, "optional": optional if judged else True})
            if facing:
                steps.append({"do": "console", "who": "both", "cmd": "bot_look off", "after": 0.3,
                              "text": f"{text}: looking about again", "task": tid})
        elif t["kind"] == "use":
            stand = stand_point(graph, None, at, size) if graph.nodes else at
            look = at
            if isinstance(t["index"], int) and w.cls(t["index"]) in TRIGGERS and w.flags(t["index"]) & USE_BUTTON:
                # a use-button trigger fires only with the player inside it (and, FACING, looking its way)
                stand, look = inside_trigger(w, graph, t["index"], at, size)
            if t.get("_stand"):
                stand = t["_stand"]         # the side the ordering walked to it from
            if isinstance(t["index"], int) and w.cls(t["index"]) in TRIGGERS and w.flags(t["index"]) & START_INACTIVE:
                # switched on by the script of a task before it (kejim_base's claw: the arm turns 4 s, Kyle speaks,
                # then the extend switch works): pressed after that
                steps.append({"do": "wait", "seconds": INACTIVE_WAIT, "task": tid, "optional": True,
                              "text": f"{text}: it starts switched off; waiting for what switches it on"})
            presses = item.get("presses") or 1
            for n in range(presses):
                step = {"do": "use", "who": "host", "at": stand, "look": look, "radius": 12, "timeout": 40,
                        "after": 0.5, "text": text + (f" (press {n + 1} of {presses})" if presses > 1 else ""),
                        "task": tid, "optional": optional}
                if check and n == presses - 1:
                    step["until"] = check
                    step["until_timeout"] = 6
                steps.append(step)
        elif t["kind"] == "take":
            steps.append({"do": "wait", "text": "the key carrier's guards are dead", "task": tid, "optional": True,
                          "until": {"type": "enemies_dead", "within": 700}, "timeout": 30})
            steps.append({"do": "goto", "who": "both", "at": at, "radius": 24, "timeout": 40, "text": text,
                          "task": tid, "optional": optional})
        elif t["kind"] in ("kill", "shoot") and isinstance(t["index"], int) and w.cls(t["index"]) in BREAKABLES:
            node = graph.nearest(at) if graph.nodes else None
            near = graph.pos[node] if node is not None and place_ok(graph, node, at, 400) else at
            near = t.get("_stand") or near      # the spot the ordering found a clear shot from, on the near side
            steps += [
                # the spot the shot was checked from: a tight radius when it is the checked one (an oblique shot)
                {"do": "goto", "who": "host", "at": near, "radius": 32 if t.get("_crawl") else 16 if t.get("_stand") else 48, "timeout": 60,
                 "text": f"to shoot: {text}",
                 "task": tid, "optional": True},
                {"do": "console", "who": "host", "cmd": "bot_fight 0", "after": 0.3, "text": "hold fire", "task": tid},
                {"do": "console", "who": "host", "cmd": f"bot_look {at[0]} {at[1]} {at[2]}", "after": 0.5,
                 "text": "aim at it", "task": tid},
                {"do": "console", "who": "host", "cmd": "bot_tap attack 2000", "after": 2.5, "text": "shoot it",
                 "task": tid},
                {"do": "console", "who": "host", "cmd": "bot_look off", "after": 0.3, "text": "stop aiming", "task": tid},
                {"do": "console", "who": "host", "cmd": "bot_fight 1", "after": 0.3, "text": "fight again", "task": tid}]
            if check:
                steps.append({"do": "wait", "text": f"{text}: broken", "until": check, "timeout": 8, "task": tid,
                              "optional": optional})
        elif t["kind"] == "kill":
            node = graph.nearest(at) if graph.nodes else None
            near = graph.pos[node] if node is not None and place_ok(graph, node, at) else at
            steps.append({"do": "goto", "who": "both", "at": near, "radius": 96, "timeout": 60, "text": text,
                          "task": tid, "optional": True})
            atst = isinstance(t["index"], int) and ("atst" in w.cls(t["index"]) or
                                                     str(w.ent(t["index"]).get("NPC_type", "")).lower() == "atst")
            # an AT-ST (1500 health) takes long from range (the supervisor keeps the bots 280 off it): artus_topside's
            # 40 s wait ran out with it alive
            until = check or {"type": "enemies_dead", "within": 900}
            if atst:
                # the single-player game kills it with the laser cannons; from range on foot the bots did not hurt it
                # (artus_topside run 20261209-011336-87729: prisoner_atst kept 2750 health through the 180 s wait).
                # The fight first, then the supervisor's kill_npc (a logged shortcut: that NPC alone, hurt past its
                # health; never the game's `npc kill`, which frees every spawner of the level) so the level goes on
                name = w.ent(t["index"]).get("NPC_targetname")
                steps.append({"do": "wait", "text": f"{text}: dead", "task": tid, "optional": True,
                              "until": until, "timeout": 150})
                steps.append({"do": "kill_npc", "name": name, "unless": until, "timeout": 2, "task": tid,
                              "text": f"{text}: still alive after the fight"})
                steps.append({"do": "wait", "text": f"{text}: dead", "task": tid, "optional": optional,
                              "until": until, "timeout": 30})
            else:
                # no check of its own (an NPC from a spawner: the spawned one has another number and often no name),
                # only no enemy within 900 of the bots: a stand-in that enemies elsewhere keep from holding (the
                # ns_starpad hangar's squads run to cover 500-1000 off, run 20261209-073904-65618 stopped there), so
                # the run fights there for its 40 s and goes on
                steps.append({"do": "wait", "text": f"{text}: dead", "task": tid, "optional": optional or not check,
                              "until": until, "timeout": 40})
        elif t["kind"] == "exit":
            node = graph.nearest(at, box=box_of(w, t)) if graph.nodes else None
            point = graph.pos[node] if node is not None and place_ok(graph, node, at) else at
            point = into_trigger(w, t["index"], point)
            if conf == "guess":
                steps.append({"do": "skip", "text": f"{text}: no trigger found, the game's own exit", "task": tid})
            elif isinstance(t["index"], int) and w.cls(t["index"]) in TRIGGERS and w.flags(t["index"]) & USE_BUTTON:
                # pressed, not walked into (artus_mine's tram2 switch, trigger t62: the run stood by it and waited
                # for a level change that never came): use inside it, then wait for the next level
                stand, look = inside_trigger(w, graph, t["index"], at, size)
                walker = getattr(w, "walker", None)
                if walker is not None and size:
                    # the trigger's middle when a player stands there with the box in it: artus_mine's t62 is a
                    # 36 x 40 box in the tram, and inside_trigger's spot by it was up on the panel beside, above it
                    import offgraph
                    z = offgraph.stand(walker.world, at[0], at[1], at[2] + size[2] / 2, size[2] + 64)
                    if z is not None and z - 24 <= at[2] + size[2] / 2 and z + 40 >= at[2] - size[2] / 2:
                        stand = [round(at[0]), round(at[1]), round(z)]
                if w.flags(t["index"]) & START_INACTIVE:
                    steps.append({"do": "wait", "seconds": INACTIVE_WAIT, "task": tid, "optional": True,
                                  "text": f"{text}: it starts switched off; waiting for what switches it on"})
                steps.append({"do": "use", "who": "host", "at": stand, "look": look, "radius": 12, "timeout": 40,
                              "after": 0.5, "text": text, "task": tid, "optional": True})
                steps.append({"do": "exit", "who": "both", "at": stand, "radius": 64, "timeout": 60, "load": 180,
                              "text": f"{text}: the level changes", "task": tid})
            else:
                for trig, cast in exit_cast(w, t["index"]):
                    tp, ts = w.position(trig), w.size(trig) or [0, 0, 48]
                    # into its middle, the player origin 24 over the box's floor (a thin box: walked through)
                    steps.append({"do": "goto", "who": "both", "at": [tp[0], tp[1], round(tp[2] - ts[2] / 2 + 24)],
                                  "radius": 16, "timeout": 60, "task": tid, "optional": True,
                                  "text": f"{text}: through the trigger that spawns the end cutscene's "
                                          f"{', '.join(cast[:3])}"})
                starter = exit_starter(w, t["index"])
                if starter:
                    # a walk-in exit that starts switched off (artus_topside's extraction_trig, spawnflags 129: the
                    # extraction_point script turns it on once the ion cannons are down, which the bots do not do;
                    # the run stood in it 180 s): a wait for it, then its script fired (a logged shortcut)
                    on = {"type": "ent", "num": w.num(t["index"]), "svflag_clear": 2}
                    steps.append({"do": "wait", "text": f"{text}: it starts switched off; waiting for {starter}",
                                  "until": on, "timeout": 20, "task": tid, "optional": True})
                    # 35 s after firing (only then): the script goes on after it switches the trigger on, and the
                    # cutscene the trigger starts needs it done (artus_topside: the Raven's Claw lands, about 26 s;
                    # walked into at once, cinematic9 stood still for 3 minutes, Jan's ramp not there yet)
                    steps.append({"do": "fire", "target": starter, "unless": on, "timeout": 2, "after": 35.0,
                                  "text": f"{text}: still switched off: {starter} fired directly", "task": tid})
                    steps.append({"do": "wait", "text": f"{text}: switched on", "until": on, "timeout": 40,
                                  "task": tid, "optional": True})
                lift = exit_lift(w, t["index"], at, size)
                if lift:
                    # up on a lift: onto it, its switch, a check it moved, then the targetname fired (a logged
                    # shortcut) when it did not (its script's condition, e.g. an NPC on it, is not met), the ride
                    board, moved = lift["board"], {"type": "ent", "num": lift["num"], "from": lift["center"], "by": 16}
                    steps.append({"do": "goto", "who": "both", "at": board, "radius": 48, "timeout": 60,
                                  "text": f"{text}: onto the lift {lift['name']}", "task": tid, "optional": True})
                    why = ""
                    for trig, conds in lift["callers"][:1]:
                        tp = w.position(trig) or board
                        stand = [tp[0], tp[1], board[2]]
                        why = "; ".join(f"{c.get('var')} {c.get('op')} {c.get('value')}" for c in conds
                                        if isinstance(c, dict))
                        if w.flags(trig) & USE_BUTTON:
                            yaw = math.radians(float(w.ent(trig).get("angle", 0) or 0))
                            look = [round(stand[0] + 64 * math.cos(yaw)), round(stand[1] + 64 * math.sin(yaw)),
                                    stand[2] + 16]
                            steps.append({"do": "use", "who": "host", "at": stand, "look": look, "radius": 12,
                                          "timeout": 30, "after": 0.5, "text": f"{text}: the lift's switch",
                                          "task": tid, "optional": True})
                        else:
                            steps.append({"do": "goto", "who": "host", "at": stand, "radius": 16, "timeout": 30,
                                          "text": f"{text}: into the lift's trigger", "task": tid, "optional": True})
                        steps.append({"do": "goto", "who": "guest", "at": board, "radius": 48, "timeout": 15,
                                      "text": f"{text}: on the lift", "task": tid, "optional": True})
                    steps.append({"do": "wait", "text": f"{text}: the lift goes up", "until": moved, "timeout": 6,
                                  "task": tid, "optional": True})
                    steps.append({"do": "fire", "target": lift["name"], "unless": moved, "timeout": 2, "after": 0.5,
                                  "text": f"{text}: the lift did not go"
                                          f"{' (its script wants ' + why + ')' if why else ''}: fired directly",
                                  "task": tid})
                    steps.append({"do": "wait", "text": f"{text}: riding the lift up", "task": tid, "optional": True,
                                  "until": check or {"type": "map", "map": t.get("exit_to") or ""},
                                  "timeout": round(lift["rise"] / max(lift["speed"], 1)) + 15})
                cage = None if starter or lift else exit_cage(w, t["index"], at, size)
                if cage:
                    # switched on only while a looping lift's cage stands in it (exit_cage): wait for the cage at
                    # that stop, then both bots into it (planned jumps: the shaft hopping down to it is not walked),
                    # then the trigger's target fired (a logged shortcut) if the level has not changed
                    there = {"type": "ent", "num": cage["num"], "at": cage["center"], "within": 48}
                    steps.append({"do": "wait", "until": there, "timeout": 60, "task": tid, "optional": True,
                                  "text": f"{text}: the lift {cage['name']} down at the exit ({cage['script']} "
                                          f"switches it on only there)"})
                    for who, dx, after in (("host", -24, 0.3), ("guest", 24, 1.0)):
                        steps.append({"do": "jump", "who": who, "after": after, "task": tid,
                                      "at": [cage["stop"][0] + dx, cage["stop"][1], cage["floor"] + 26],
                                      "text": f"{text}: into the lift {cage['name']} in the exit trigger (the "
                                              f"shafts down to it are hopped, not walked)"})
                    steps.append({"do": "wait", "until": check or {"type": "map", "map": t.get("exit_to") or ""},
                                  "timeout": 15, "task": tid, "optional": True, "text": f"{text}: the level changes"})
                    target = w.ent(t["index"]).get("target")
                    if target:
                        steps.append({"do": "fire", "target": target, "task": tid, "after": 1.0,
                                      "text": f"{text}: not changed: its target {target} fired directly"})
                    steps.append({"do": "wait", "until": check or {"type": "map", "map": t.get("exit_to") or ""},
                                  "timeout": 180, "task": tid, "text": f"{text}: the level changes"})
                else:
                    steps.append({"do": "exit", "who": "both", "at": point, "radius": 40, "timeout": 60,
                                  "load": 180, "text": text, "task": tid})
        else:
            steps.append({"do": "goto", "who": "both", "at": at, "radius": 64, "timeout": 60, "text": text,
                          "task": tid, "optional": True})
    for s_ in steps:
        if s_.get("task") in wet_tasks and s_.get("do") in ("goto", "leg"):
            s_["hurt"] = wet_tasks[s_["task"]]
    return {"map": doc["map"], "kind": "route", "generated": doc["generated"], "draft": True,
            "closed_links": [list(l) for l in getattr(graph, "trap_cut", [])],
            "note": "drafted by taskgen.py from tasks/" + doc["map"] + ".json; copied to routes/ only after a run "
                    "with it reaches the next map", "steps": steps}


def write(map_name, dump=None, out_dir=TASKS_DIR):
    doc, (w, p, order, ids) = build(map_name, dump)
    _, graph_nodes = read_dump(doc["dump"])
    route = route_for(doc, w, p, order, ids, graph_nodes)
    os.makedirs(out_dir, exist_ok=True)
    for path, data in ((f"{out_dir}/{map_name}.json", doc), (f"{out_dir}/{map_name}.route.json", route)):
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(data, f, indent=1)
        os.replace(tmp, path)
    return doc, route


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("map", nargs="?")
    parser.add_argument("--all", action="store_true")
    parser.add_argument("--dump", default=None)
    parser.add_argument("--out", default=TASKS_DIR)
    args = parser.parse_args()
    maps = CAMPAIGN if args.all else [args.map]
    if not maps or maps == [None]:
        parser.error("a map or --all")
    for m in maps:
        try:
            doc, route = write(m, args.dump if not args.all else None, args.out)
        except Exception as error:      # one level that cannot be read does not stop --all
            print(f"{m}: FAILED {type(error).__name__}: {error}")
            continue
        guesses = sum(1 for t in doc["tasks"] if t["confidence"] == "guess")
        print(f"{m}: {len(doc['tasks'])} tasks, {guesses} guess, {len(route['steps'])} route steps"
              + (f"  [{'; '.join(doc['notes'])}]" if doc["notes"] else ""))
        if not args.all:
            for t in doc["tasks"]:
                print(f"  {t['id']:>4} {t['kind']:<9} {t['confidence']:<8} {t['title']}"
                      + (f"  needs {','.join(t['needs'])}" if t["needs"] else "")
                      + (f"  done {json.dumps(t['done'])}" if t.get("done") else "")
                      + (f"\n         note: {t['note']}" if t.get("note") else ""))


if __name__ == "__main__":
    main()
