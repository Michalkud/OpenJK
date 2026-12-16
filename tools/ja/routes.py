#!/usr/bin/env python3
"""Route data for the Jedi Academy coop smoke test (smoke.py): for each map, what a player has to do so that the
level's exit (target_level_change) fires, read from the map's entities and its ICARUS scripts.

  routes.py [map ...]          writes tools/ja/routes/<map>.json (default: every campaign map)
  routes.py --show <map>       prints the route

The search goes backwards from each exit: who fires an entity (entity target keys, script `use`), who runs a script
(the entity keys *script, script `run`, scripts handing a script to an entity), who switches an inactive trigger on
(target_activate, script `set SET_INACTIVE false`). It stops at what a player does: touch a trigger, use something,
kill an NPC or break a breakable. The actions are listed deepest first (the order a player meets them); the runner
does each one that the live game shows as there and active, and goes round again while the game moves on.
This is a heuristic over the map data, not a proof that the route is the designers' one: see docs/coop/ja-testing.md.
"""
import glob
import json
import os
import re
import struct
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
GAMEDATA = os.environ.get("JA_GAMEDATA", "/Users/michalkudrnac/jedi-coop/ja-data/GameData")
OUT = os.path.join(HERE, "routes")

CAMPAIGN = ("yavin1 yavin1b academy1 yavin2 academy2 t1_danger t1_fatal t1_inter t1_rail t1_sour t1_surprise "
            "hoth2 hoth3 academy3 t2_dpred t2_rancor t2_rogue t2_trip t2_wedge vjun1 vjun2 vjun3 academy4 "
            "t3_bounty t3_byss t3_hevil t3_rift t3_stamp academy5 taspir1 taspir2 kor1 kor2 academy6").split()

FIRE_KEYS = ("target", "npc_target", "target2", "target3", "target4", "opentarget", "closetarget", "paintarget", "deathtarget")
TOUCH = {"trigger_multiple", "trigger_once", "trigger_bidirectional", "trigger_location"}
RELAY = {"target_relay", "target_delay", "target_counter", "target_scriptrunner", "target_random", "target_activate",
         "target_deactivate", "target_level_change", "target_kill", "target_give", "target_print", "target_speaker",
         "target_play_music", "target_secret", "target_autosave", "target_change_parm", "target_interest"}

# What the map data does not tell, per map (found by playing it headless): (op, selector, class, depth, why).
# depth places the action among the found ones (deepest first); a selector already in the route is replaced.
EXTRA = {
    "t1_fatal": [("move", "*158", "func_usable", 11, "leaving the security camera fires its target4, the objective")],
    "t1_surprise": [("use", "*71", "func_door", 7, "a Force door: shut, it cuts the droid's path"),
                    ("kill", "%tusken", "NPC_Tusken", 5, "final_tuskins spawn as plain tuskens")],
    "t2_dpred": [("goto", "npc_rax", "NPC_Rax", 4, "off the trigger: the cutscene's NPC_Player spawns where it is")],
}
DROP = {"t1_surprise": ["%tuskensniper"]}


def _npc_types():
    """classname -> the NPC_type its spawn function gives by default (code/game/NPC_spawn.cpp of this tree)."""
    path = os.path.join(HERE, "..", "..", "code", "game", "NPC_spawn.cpp")
    try:
        src = open(path, encoding="latin-1").read()
    except OSError:
        return {}
    out = {}
    for m in re.finditer(r"void SP_(NPC_\w+)\s*\(\s*gentity_t\s*\*self\s*\)\s*\{(.*?)\n\}", src, re.S):
        hit = re.search(r'self->NPC_type\s*=\s*"([^"]+)"', m.group(2))
        if hit:
            out[m.group(1).lower()] = hit.group(1)
    return out


NPC_TYPES = _npc_types()
BREAK = {"func_breakable", "misc_model_breakable", "misc_ion_cannon", "misc_turret", "misc_ns_turret"}


# ---------------------------------------------------------------- game data

class Data:
    def __init__(self, base=os.path.join(GAMEDATA, "base")):
        self.files = {}
        for pk3 in sorted(glob.glob(os.path.join(base, "assets*.pk3"))):     # later pk3s win, as in the game
            z = zipfile.ZipFile(pk3)
            for n in z.namelist():
                self.files[n.lower()] = (z, n)

    def read(self, name):
        hit = self.files.get(name.lower())
        return hit[0].read(hit[1]) if hit else None

    def entities(self, m):
        data = self.read(f"maps/{m}.bsp")
        offset, length = struct.unpack_from("<ii", data, 8)        # lump 0, after ident and version
        text = data[offset:offset + length].split(b"\0")[0].decode("latin-1")
        return [{k.lower(): v for k, v in re.findall(r'"([^"]*)"\s+"([^"]*)"', b)} for b in re.findall(r"\{([^{}]*)\}", text)]   # keys: any case

    def script(self, name):
        data = self.read(f"scripts/{norm(name)}.ibi")
        return decode_ibi(data) if data else None


def norm(name):
    return name.replace("\\", "/").lower().strip()


# ICARUS compiled scripts: "IBI\0", a version float, then blocks (id, member count, flags byte, members as type +
# size + data). Block ids are 19 + the index below (the engine's interpreter.h).
BLOCKS = ("affect sound move rotate wait block_start block_end set loop loopend print use flush run kill remove "
          "camera get random if else rem task do declare free dowait signal waitsignal play tag eof").split()
OPENS, CLOSES = {"affect", "loop", "if", "else", "task"}, {"block_end", "loopend"}


def decode_ibi(data):
    """[(command, [string args], affect target or None)] in file order."""
    if data[:4] != b"IBI\0":
        return []
    pos, depth, out, who = 8, 0, [], []
    try:
        while pos + 9 <= len(data):
            bid, count, _ = struct.unpack_from("<iiB", data, pos)
            pos += 9
            args = []
            for _ in range(count):
                _mid, size = struct.unpack_from("<ii", data, pos)
                pos += 8
                raw = data[pos:pos + size]
                pos += size
                # member id 4 is a string (also a 3-letter one, size 4: "t25"), 7 an identifier; numbers are skipped
                if _mid in (4, 7) or (size != 4 and not (size == 12 and not raw.endswith(b"\0"))):
                    args.append(raw.split(b"\0")[0].decode("latin-1"))
            i = bid - 19
            cmd = BLOCKS[i] if 0 <= i < len(BLOCKS) else str(bid)
            if cmd in CLOSES:
                depth = max(depth - 1, 0)
                while who and who[-1][0] >= depth:
                    who.pop()
            out.append((cmd, args, who[-1][1] if who else None))
            if cmd == "affect" and args:
                who.append((depth, args[0]))
            if cmd in OPENS:
                depth += 1
    except struct.error:
        pass
    return out


# ---------------------------------------------------------------- the search

class Route:
    def __init__(self, data, m):
        self.m = m
        self.ents = data.entities(m)
        self.data = data
        self.by_name = {}
        for i, e in enumerate(self.ents):
            for k in ("targetname", "script_targetname", "npc_targetname"):
                if e.get(k):
                    self.by_name.setdefault(e[k].lower(), []).append(i)
        self.firers = {}            # targetname -> [(entity index, key)]
        for i, e in enumerate(self.ents):
            for k in FIRE_KEYS:
                if e.get(k):
                    self.firers.setdefault(e[k].lower(), []).append((i, k))
        self.script_keys = {}       # script -> [(entity index, key)]
        for i, e in enumerate(self.ents):
            for k, v in e.items():
                if k.lower().endswith("script") and v and v.lower() != "null":
                    self.script_keys.setdefault(norm(v), []).append((i, k.lower()))
        # every script the map can reach, and what each one does
        self.scripts = {}
        todo = list(self.script_keys)
        while todo:
            s = todo.pop()
            if s in self.scripts:
                continue
            body = data.script(s)
            self.scripts[s] = body or []
            for cmd, args, _who in self.scripts[s]:
                if cmd == "run" and args:
                    todo.append(norm(args[0]))
                elif cmd == "set" and len(args) >= 2 and args[0].upper().endswith("SCRIPT") and args[1].lower() != "null":
                    todo.append(norm(args[1]))
        self.missing = sorted(s for s, b in self.scripts.items() if not b)
        self.declares = {}          # script variable -> scripts that declare it
        for s, body in self.scripts.items():
            for cmd, args, _w in body:
                if cmd == "declare" and args:
                    self.declares.setdefault(args[-1].lower(), []).append(s)
        # common scripts (common/switch_once ...) use the running entity's parms: `use $get(SET_PARM3)` fires parm3
        for s, keys in self.script_keys.items():
            for cmd, args, _w in self.scripts.get(s, []):
                if cmd == "use" and args and args[0].upper().startswith("SET_PARM"):
                    for j, key in keys:
                        value = self.ents[j].get("parm" + args[0][8:])
                        if value:
                            self.firers.setdefault(value.lower(), []).append((j, key))
        self.actions, self.notes, self.seen = [], [], set()

    def label(self, i):
        e = self.ents[i]
        name = e.get("targetname") or e.get("npc_targetname") or e.get("model") or f"#{i}"
        return f"{e.get('classname')} {name}"

    def selector(self, i):
        """How the game finds this entity: a brush model is unique, else a name."""
        e = self.ents[i]
        cls = e.get("classname", "")
        if cls.startswith("NPC_"):
            if e.get("npc_targetname"):
                return e["npc_targetname"]
            npc_type = e.get("npc_type") or NPC_TYPES.get(cls.lower())
            if npc_type:
                return "%" + npc_type       # an unnamed NPC: every live NPC of its type
        if e.get("model", "").startswith("*"):
            return e["model"]
        if cls == "misc_model_bomb_planted" and e.get("origin"):    # one at a time: their counter misses a volley
            return f"@{cls}@{','.join(str(round(float(v))) for v in e['origin'].split())}"
        name = e.get("targetname") or e.get("script_targetname") or e.get("npc_targetname")
        if not name and e.get("origin") and cls:
            return f"@{cls}@{','.join(str(round(float(v))) for v in e['origin'].split())}"   # unnamed: class and place
        return name

    def add(self, op, i, depth, why, extra=()):
        sel = self.selector(i)
        if not sel:
            self.notes.append(f"no way to name {self.label(i)} ({op}), needed for {why}")
            return
        key = (op, sel.lower())
        if key in self.seen:
            for a in self.actions:          # needed earlier on another path: do it at the deeper place
                if (a["op"], a["sel"].lower()) == key and a["depth"] < depth:
                    a["depth"] = depth
            return
        self.seen.add(key)
        e = self.ents[i]
        spf = int(e.get("spawnflags", "0") or 0)
        flags = list(extra)
        cls = e.get("classname", "")
        if cls in TOUCH:
            if spf & 1:
                flags.append("playeronly")
            if spf & 4:
                flags.append("usebutton")
            if spf & 8:
                flags.append("firebutton")
            if e.get("npc_targetname"):
                flags.append("npc:" + e["npc_targetname"])
        self.actions.append({"op": op, "sel": sel, "cls": cls, "depth": depth, "flags": flags, "why": why})

    # what makes entity i fire its targets / run its scripts
    def trigger_entity(self, i, depth, why):
        e = self.ents[i]
        cls = e.get("classname", "")
        spf = int(e.get("spawnflags", "0") or 0)
        node = ("ent", i)
        if node in self.seen:
            sel = (self.selector(i) or "").lower()
            for a in self.actions:          # met again deeper: its action moves deeper (earlier) too
                if a["sel"].lower() == sel and a["depth"] < depth:
                    a["depth"] = depth
            return
        self.seen.add(node)
        if os.environ.get("ROUTES_TRACE"):
            print(f"{'  ' * depth}ent {self.label(i)} spf {spf}")
        why = f"{self.label(i)} > {why}"
        if cls in TOUCH:
            if spf & 16 and cls != "trigger_bidirectional":
                self.notes.append(f"NPC-only trigger on the route: {self.label(i)}")
            else:
                self.add("touch", i, depth, why)
            if spf & 128 or (cls == "trigger_bidirectional" and spf & 128):
                self.activators(i, depth + 1, why)
        elif cls.startswith("NPC_"):
            self.kill(i, depth, why)
        elif cls == "misc_model_bomb_planted":
            self.add("use", i, depth, why)          # the player disarms it: its targets fire then
        elif cls == "misc_security_panel" and e.get("message"):
            self.add("use", i, depth, why)          # needs the key an NPC carries: kill it, walk into the body
            for j, other in enumerate(self.ents):
                if other.get("classname", "").startswith("NPC_") and other.get("message") == e["message"]:
                    self.kill(j, depth + 1, f"carries key {e['message']} > {why}")
                    self.add("key", j, depth + 1, f"key {e['message']} > {why}")   # at once: the body may go
        elif cls in BREAK:
            if e.get("usescript") or (cls == "misc_model_breakable" and spf & (64 | 128)):
                self.add("use", i, depth, why)      # a switch or a panel made of a model: USE_NOT_BREAK, PLAYER_USE
            else:
                self.add("kill", i, depth, why)
        elif cls == "func_static" and spf & (1 | 2 | 64):
            self.add("use", i, depth, why, ["force"] if spf & 3 else [])   # Force push/pull uses it: so does `use`
            if spf & 128:
                self.activators(i, depth + 1, why)
        elif cls == "func_usable" or (cls.startswith(("func_", "misc_")) and not e.get("targetname")):
            self.add("use", i, depth, why)          # nothing else fires it: the player uses it (a switch, a panel)
        if e.get("targetname"):
            self.caused_by(i, depth + 1, why)

    def activators(self, i, depth, why):
        """Who switches the inactive trigger i on."""
        names = {n.lower() for n in (self.ents[i].get("targetname"), self.ents[i].get("script_targetname")) if n}
        for n in names:
            for j, _k in self.firers.get(n, []):
                if self.ents[j].get("classname") == "target_activate":
                    self.trigger_entity(j, depth, f"activates {why}")
            for s, body in self.scripts.items():
                for cmd, args, who in body:
                    if cmd == "set" and len(args) >= 2 and args[0].upper() == "SET_INACTIVE" and \
                            args[1].lower() == "false" and who and who.lower() in names:
                        self.run_script(s, depth, f"script {s} activates {why}")

    def kill(self, j, depth, why, extra=()):
        """Kill or break j; an NPC with a targetname has to be spawned first (someone uses it). A boss whose pain
        script ends the fight is made undying by another script first: that script's causes come before."""
        e = self.ents[j]
        if e.get("classname") == "NPC_Prisoner":
            return                                      # killing a prisoner fails the mission (and reloads the level)
        self.add("kill", j, depth, why, extra)
        if e.get("classname", "").startswith("NPC_") and e.get("targetname"):
            self.caused_by(j, depth + 1, f"spawn {self.label(j)} > {why}")
        if e.get("classname", "").startswith("NPC_"):    # spawned invincible: a script makes it mortal first
            names = {n.lower() for n in (e.get("npc_targetname"), e.get("targetname"), e.get("script_targetname")) if n}
            for s, body in self.scripts.items():
                if any(cmd == "set" and len(args) >= 2 and args[0].upper() == "SET_INVINCIBLE" and args[1].lower() == "false"
                       and (who or "").lower() in names for cmd, args, who in body):
                    self.run_script(s, depth, f"script {s} makes {self.label(j)} mortal > {why}")
        if "pain" in extra:
            names = {n.lower() for n in (e.get("npc_targetname"), e.get("targetname"), e.get("script_targetname")) if n}
            for s, body in self.scripts.items():
                if any(cmd == "set" and len(args) >= 2 and args[0].upper() == "SET_UNDYING" and args[1].lower() == "true"
                       and (who or "").lower() in names for cmd, args, who in body):
                    self.run_script(s, depth + 1, f"script {s} makes {self.label(j)} undying > {why}")

    def caused_by(self, i, depth, why):
        """Who fires entity i (by its targetname)."""
        name = (self.ents[i].get("targetname") or "").lower()
        if not name:
            return
        users = [s for s, body in self.scripts.items()
                 if any(cmd == "use" and args and args[0].lower() == name for cmd, args, _w in body)]
        if not users and not self.firers.get(name):
            self.notes.append(f"dead end: nothing in the data fires {name} ({self.label(i)}) > {why}")
        for j, key in self.firers.get(name, []):
            if self.ents[j].get("classname") in ("target_activate", "target_deactivate"):
                continue                                # they switch it on or off, they do not fire it
            if key in ("deathtarget", "npc_target") or (key == "target" and self.ents[j].get("classname", "").startswith("NPC_")):
                self.kill(j, depth, f"{self.label(j)} dies > {why}")
            else:
                self.trigger_entity(j, depth, why)
        for s in users:
            self.run_script(s, depth, f"script {s} uses {name} > {why}")

    def run_script(self, s, depth, why):
        node = ("script", s)
        if node in self.seen:
            return
        self.seen.add(node)
        if os.environ.get("ROUTES_TRACE"):
            print(f"{'  ' * depth}script {s}")
        # an NPC the script directs (affect) has to be in the world first: whoever spawns it comes before
        for who in sorted({(w or "").lower() for _c, _a, w in self.scripts.get(s, []) if w}):
            for j in self.by_name.get(who, []):
                e = self.ents[j]
                if e.get("classname", "").startswith("NPC_") and e.get("targetname"):
                    self.caused_by(j, depth + 2, f"spawn {self.label(j)} before script {s} > {why}")
        runners = len(self.script_keys.get(s, []))
        for s2, body in self.scripts.items():
            runners += sum(1 for cmd, args, _w in body if cmd in ("run", "set") and len(args) >= 1
                           and norm(args[-1] if cmd == "set" else args[0]) == s)
        if not runners:
            self.notes.append(f"dead end: nothing runs script {s} > {why}")
        for j, key in self.script_keys.get(s, []):
            e = self.ents[j]
            if key == "spawnscript":
                if e.get("classname", "").startswith("NPC_") and e.get("targetname"):
                    self.caused_by(j, depth + 1, f"spawn {self.label(j)} > {why}")
                continue                                        # runs when the map starts
            if key in ("deathscript", "painscript", "ffdeathscript"):
                # a boss's pain script waits for low health while a script keeps it undying: hit it then
                self.kill(j, depth, f"{self.label(j)} {key} > {why}", ["pain"] if key == "painscript" else [])
            elif key == "usescript":
                if e.get("classname", "").startswith("NPC_"):
                    self.add("use", j, depth, f"{self.label(j)} usescript > {why}")
                else:
                    self.trigger_entity(j, depth, f"{key} > {why}")
            elif key in ("awakescript", "angerscript", "attackscript"):
                self.add("touch", j, depth, f"{self.label(j)} {key} (stand near it) > {why}")
            else:
                self.caused_by(j, depth + 1, f"{key} > {why}")
        # a variable this script reads or counts is declared by another script, which has to run first
        for var in sorted({a.lower() for cmd, args, _w in self.scripts.get(s, []) if cmd in ("if", "set") for a in args
                           if a.lower() in self.declares and s not in self.declares[a.lower()]}):
            for s2 in self.declares[var]:
                self.run_script(s2, depth + 1, f"script {s2} declares {var} > {why}")
        for s2, body in self.scripts.items():
            for cmd, args, who in body:
                if cmd == "run" and args and norm(args[0]) == s:
                    self.run_script(s2, depth + 1, f"script {s2} runs {s} > {why}")
                elif cmd == "set" and len(args) >= 2 and args[0].upper().endswith("SCRIPT") and norm(args[1]) == s:
                    self.run_script(s2, depth + 1, f"script {s2} hands {s} to {who} > {why}")
                    for j in self.by_name.get((who or "").lower(), []):
                        if args[0].upper() == "SET_USESCRIPT":
                            self.add("use", j, depth, f"{self.label(j)} given usescript {s} > {why}")
                        elif args[0].upper() in ("SET_DEATHSCRIPT", "SET_PAINSCRIPT"):
                            self.kill(j, depth, f"{self.label(j)} given {args[0].lower()} {s} > {why}",
                                      ["pain"] if args[0].upper() == "SET_PAINSCRIPT" else [])

    def build(self):
        exits = []
        for i, e in enumerate(self.ents):
            if e.get("classname") != "target_level_change":
                continue
            nxt = e.get("mapname", "")
            exits.append({"next": nxt, "targetname": e.get("targetname", "")})
            self.trigger_entity(i, 0, f"exit to {nxt}")
        for s, body in self.scripts.items():         # the game's end (kor2): the closing credits
            if any(cmd == "set" and len(args) >= 2 and args[0].upper() == "SET_CLOSINGCREDITS" for cmd, args, _w in body):
                exits.append({"next": "credits", "script": s})
                self.run_script(s, 0, "the closing credits")
        # deepest first: what a player meets first; touches before uses before kills at one depth
        order = {"touch": 0, "key": 1, "use": 2, "kill": 3}
        self.actions.sort(key=lambda a: (-a["depth"], order[a["op"]]))
        return {"map": self.m, "exits": exits, "actions": self.actions, "notes": self.notes,
                "missing_scripts": self.missing, "entities": len(self.ents), "scripts": len(self.scripts)}


def main(argv):
    show = "--show" in argv
    maps = [a for a in argv if not a.startswith("--")] or CAMPAIGN
    data = Data()
    os.makedirs(OUT, exist_ok=True)
    for m in maps:
        r = Route(data, m).build()
        extra = EXTRA.get(m, [])
        gone = DROP.get(m, []) + [e[1] for e in extra if e[0] != "move" and e[0] != "goto"]
        r["actions"] = [a for a in r["actions"] if a["sel"] not in gone] + \
            [{"op": op, "sel": sel, "cls": cls, "depth": d, "flags": [], "why": why} for op, sel, cls, d, why in extra]
        r["actions"].sort(key=lambda a: -a["depth"])      # stable: the found order stays among equals
        if show:
            print(f"== {m}: exits {[x['next'] for x in r['exits']]}, {len(r['actions'])} actions")
            for a in r["actions"]:
                print(f"  {a['depth']:2d} {a['op']:5s} {a['sel']:24s} {','.join(a['flags']):12s} {a['why'][:150]}")
            for n in r["notes"]:
                print("  note:", n)
            continue
        with open(os.path.join(OUT, f"{m}.json"), "w") as f:
            json.dump(r, f, indent=1)
        print(f"{m}: {len(r['actions'])} actions, exits {[x['next'] for x in r['exits']]}"
              + (f", {len(r['notes'])} notes" if r["notes"] else ""))


if __name__ == "__main__":
    main(sys.argv[1:])
