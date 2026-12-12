#!/usr/bin/env python3
"""The test loadout: what the campaign carries into each level (weapons, ammo, Force levels, a few inventory items),
for coop_testLoadout 1 (a fresh "devmap" start gets it, codeJK2/game/g_coop_life.cpp G_CoopTestLoadout).

  loadout.py            writes <game base>/base/coop/testloadout.txt (the game reads it; readable, with sources)
  loadout.py --print    prints the table only

It walks the campaign (common.CAMPAIGN) from a new game and, map by map, applies what the game does:
  - only what spawns on the chosen skill (--skill, default 0 as g_spskill): an entity whose spawnflags have
    256 / 512 / 1024 is left out on easy / medium / hard (g_spawn.cpp SpawnForCurrentDifficultySetting);
  - the player start's NOWEAPON flag (64) takes every weapon (ammo stays), as ClientSpawn does after the restore;
  - the level scripts' sets on the player ("affect kyle", or a runonactivator scriptrunner's own script):
    SET_FORCE_*_LEVEL / SET_SABER_* (per power the highest value the map sets), SET_WEAPON WP_x (gives it, full
    ammo, as Q3_SetWeapon), SET_ITEM;
  - weapon_*/ammo_* pickups in the entity lump (items.dat amounts; thermal, tripmine and detpack ammo is the weapon),
    Force holocrons (raise a power to their count, Pickup_Holocron), the light amplification goggles;
  - weapons that enemies drop when killed (assumed picked up): the enemy's weapon as NPC_WeaponsForTeam gives it,
    or the one its spawnscript sets, amounts as TossClientItems. Cinematic NPCs and non-enemies don't count.
Ammo is capped at the AMMOMAX of weapons.dat. A level's entry is the state after all the levels before it; the level's
own pickups and scripts happen when it is played.
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bspents  # noqa: E402
import facts  # noqa: E402
from common import CAMPAIGN, GAME_BASE  # noqa: E402

OUT = f"{GAME_BASE}/base/coop/testloadout.txt"
VERSION = 1

WEAPONS = ["WP_NONE", "WP_SABER", "WP_BRYAR_PISTOL", "WP_BLASTER", "WP_DISRUPTOR", "WP_BOWCASTER", "WP_REPEATER",
           "WP_DEMP2", "WP_FLECHETTE", "WP_ROCKET_LAUNCHER", "WP_THERMAL", "WP_TRIP_MINE", "WP_DET_PACK",
           "WP_STUN_BATON", "WP_MELEE", "WP_EMPLACED_GUN", "WP_BOT_LASER", "WP_TURRET", "WP_ATST_MAIN",
           "WP_ATST_SIDE", "WP_TIE_FIGHTER", "WP_RAPID_FIRE_CONC", "WP_BLASTER_PISTOL"]      # weapons.h order
W = {name: i for i, name in enumerate(WEAPONS)}
AMMO = ["AMMO_NONE", "AMMO_FORCE", "AMMO_BLASTER", "AMMO_POWERCELL", "AMMO_METAL_BOLTS", "AMMO_ROCKETS",
        "AMMO_EMPLACED", "AMMO_THERMAL", "AMMO_TRIPMINE", "AMMO_DETPACK"]
A = {name: i for i, name in enumerate(AMMO)}
EXPLOSIVE = {A["AMMO_THERMAL"]: W["WP_THERMAL"], A["AMMO_TRIPMINE"]: W["WP_TRIP_MINE"],
             A["AMMO_DETPACK"]: W["WP_DET_PACK"]}         # Add_Ammo2: this ammo is the weapon
FORCE = ["heal", "jump", "speed", "push", "pull", "mindtrick", "grip", "lightning", "saberthrow", "saberdefense",
         "saberoffense"]                                  # forcePowers_t (JK2) = the SET_FORCE_HEAL_LEVEL.. order
FP = ["FP_HEAL", "FP_LEVITATION", "FP_SPEED", "FP_PUSH", "FP_PULL", "FP_TELEPATHY", "FP_GRIP", "FP_LIGHTNING",
      "FP_SABERTHROW", "FP_SABER_DEFENSE", "FP_SABER_OFFENSE"]            # the same order, as items.dat names them
FORCE_SETS = ["SET_FORCE_HEAL_LEVEL", "SET_FORCE_JUMP_LEVEL", "SET_FORCE_SPEED_LEVEL", "SET_FORCE_PUSH_LEVEL",
              "SET_FORCE_PULL_LEVEL", "SET_FORCE_MINDTRICK_LEVEL", "SET_FORCE_GRIP_LEVEL",
              "SET_FORCE_LIGHTNING_LEVEL", "SET_SABER_THROW", "SET_SABER_DEFENSE", "SET_SABER_OFFENSE"]
INV = ["INV_ELECTROBINOCULARS", "INV_BACTA_CANISTER", "INV_SEEKER", "INV_LIGHTAMP_GOGGLES", "INV_SENTRY",
       "INV_GOODIE_KEY", "INV_SECURITY_KEY"]               # g_items.h order; only the binoculars and goggles are given
KEPT_INV = {"INV_ELECTROBINOCULARS", "INV_LIGHTAMP_GOGGLES"}
HELD = ["WP_SABER", "WP_BLASTER", "WP_BRYAR_PISTOL", "WP_REPEATER", "WP_DISRUPTOR", "WP_BOWCASTER", "WP_FLECHETTE",
        "WP_DEMP2", "WP_ROCKET_LAUNCHER", "WP_STUN_BATON", "WP_THERMAL"]                # the weapon put in hand
DROP_COUNT = {"WP_BRYAR_PISTOL": 20, "WP_BLASTER": 15, "WP_DISRUPTOR": 20, "WP_BOWCASTER": 5, "WP_REPEATER": 20,
              "WP_DEMP2": 10, "WP_FLECHETTE": 30, "WP_ROCKET_LAUNCHER": 3, "WP_THERMAL": 4, "WP_TRIP_MINE": 3,
              "WP_DET_PACK": 1, "WP_STUN_BATON": 20}     # TossClientItems; only WP_SABER < weapon <= WP_STUN_BATON drop
NOWEAPON, STUN_BATON = 64, 32                            # info_player_start spawnflags
SFB_CINEMATIC = 32                                       # NPC spawnflags
SKILL = 0                                                # g_spskill's default
PLAYER_WEAPONS = set(WEAPONS[W["WP_SABER"]:W["WP_STUN_BATON"] + 1])   # what a player can hold (STAT_WEAPONS)
PLAYER_NAMES = {"kyle", "player"}                        # the player's script_targetname is "kyle" (ClientSpawn)


# ---------------------------------------------------------------- game data (ext_data)

def _blocks(text):
    text = re.sub(r"//[^\n]*", "", text)
    return [dict((k.lower(), v) for k, v in re.findall(r"^\s*(\w+)\s+(\S+)", b, re.M))
            for b in re.findall(r"\{([^{}]*)\}", text)]


def game_tables(read=bspents.read_file):
    """weapon -> ammo index, ammo max, item classname -> (type, tag, count), NPC type -> team."""
    weapon_ammo, ammo_max = {}, [0] * len(AMMO)
    for b in _blocks(read("ext_data/weapons.dat").decode("latin-1")):
        if b.get("weapontype") in W:
            weapon_ammo[b["weapontype"]] = int(b.get("ammotype", 0))
        if b.get("ammo") in A:
            ammo_max[A[b["ammo"]]] = int(b.get("ammomax", 0))
    items = {}
    for b in _blocks(read("ext_data/items.dat").decode("latin-1")):
        if b.get("classname"):
            items[b["classname"].lower()] = (b.get("type"), b.get("tag"), int(b.get("count", 0) or 0))
    teams = {}
    npcs = re.sub(r"//[^\n]*", "", read("ext_data/npcs.cfg").decode("latin-1"))
    for name, body in re.findall(r"(\w+)\s*\{([^{}]*)\}", npcs):
        team = re.search(r"\bplayerTeam\s+(\w+)", body)
        teams[name.lower()] = team.group(1).upper().replace("TEAM_", "") if team else None     # ENEMY, PLAYER..
    return {"weapon_ammo": weapon_ammo, "ammo_max": ammo_max, "items": items, "teams": teams}


def npc_type(ent):
    """The NPC_type the SP_NPC_* spawn function picks (NPC_spawn.cpp; a random pick counts as its first choice)."""
    cls, sf, key = ent.get("classname", "").lower(), int(ent.get("spawnflags", "0") or 0), ent.get("NPC_type")
    if cls == "npc_stormtrooper":           # always overwritten, whatever NPC_type says
        return ("rockettrooper" if sf & 8 else "stofficeralt" if sf & 4 else "stcommander" if sf & 2
                else "stofficer" if sf & 1 else "stormtrooper")
    if cls == "npc_galak":
        return "galak_mech" if sf & 1 else "galak"
    if cls == "npc_tie_pilot":
        return "stormpilot"
    if key:
        return key.lower()
    variants = {"npc_imperial": "impofficer" if sf & 1 else "impcommander" if sf & 2 else "imperial",
                "npc_rodian": "rodian2" if sf & 1 else "rodian",
                "npc_gran": "granshooter" if sf & 1 else "granboxer" if sf & 2 else "gran",
                "npc_swamptrooper": "swamptrooper2" if sf & 1 else "swamptrooper",
                "npc_reborn": ("rebornforceuser" if sf & 1 else "rebornfencer" if sf & 2 else "rebornacrobat"
                               if sf & 4 else "rebornboss" if sf & 8 else "reborn")}
    return variants.get(cls, cls[4:] if cls.startswith("npc_") else None)


def enemy_weapon(t):
    """NPC_WeaponsForTeam, TEAM_ENEMY: the weapon the NPC holds (the first one when it has two)."""
    if t in ("tavion", "desann") or t.startswith(("reborn", "shadowtrooper")):
        return "WP_SABER"
    exact = {"stcommander": "WP_REPEATER", "swamptrooper": "WP_FLECHETTE", "swamptrooper2": "WP_REPEATER",
             "rockettrooper": "WP_ROCKET_LAUNCHER", "imperial": "WP_BLASTER_PISTOL", "stormpilot": "WP_BLASTER_PISTOL",
             "galak": "WP_BLASTER", "galak_mech": "WP_REPEATER", "granshooter": "WP_BLASTER", "granboxer": "WP_MELEE",
             "rodian": "WP_DISRUPTOR", "rodian2": "WP_BLASTER", "impofficer": "WP_BLASTER",
             "impcommander": "WP_BLASTER", "trandoshan": "WP_REPEATER", "minemonster": "WP_MELEE",
             "howler": "WP_MELEE", "atst": "WP_ATST_MAIN", "remote": "WP_BOT_LASER", "mark1": "WP_BOT_LASER",
             "mark2": "WP_BOT_LASER", "probe": "WP_BOT_LASER", "seeker": "WP_BOT_LASER", "interrogator": "WP_NONE",
             "sentry": "WP_NONE"}
    if t in exact:
        return exact[t]
    for prefix, weapon in (("stofficer", "WP_FLECHETTE"), ("impworker", "WP_BLASTER_PISTOL"), ("ugnaught", "WP_NONE"),
                           ("gran", "WP_THERMAL"), ("protocol", "WP_NONE"), ("weequay", "WP_BOWCASTER")):
        if t.startswith(prefix):
            return weapon
    return "WP_BLASTER"                     # stormtroopers etc.


# ---------------------------------------------------------------- one map's facts

def spawns_on(ent, skill):
    """SpawnForCurrentDifficultySetting: spawnflags 256 << skill keep the entity out on that skill."""
    return not int(ent.get("spawnflags", "0") or 0) & (1 << (8 + skill))


def map_facts(name, tables, entities=None, scripts=None, skill=SKILL):
    """What a map can give or take: player starts, sets on the player, pickups, enemies (with what they drop)."""
    entities = bspents.entities(name) if entities is None else entities
    entities = [e for e in entities if spawns_on(e, skill)]
    scripts = facts.load_scripts(entities) if scripts is None else scripts
    on_activator = {facts.script_name(v) for e in entities
                    if e.get("classname", "").lower() == "target_scriptrunner" and int(e.get("spawnflags", "0") or 0) & 1
                    for k, v in e.items() if k.lower().endswith("script") and v}
    player_sets = []
    for script, summary in sorted(scripts.items()):
        for act in (summary or {}).get("acts", []):
            if act[1] != "set" or len(act) < 4:
                continue
            who = (act[0] or "").lower()
            if who in PLAYER_NAMES or (act[0] is None and script in on_activator):
                player_sets.append((script, act[2].upper(), act[3]))
    items, enemies = [], []
    for ent in entities:
        cls = ent.get("classname", "").lower()
        if cls.startswith(("weapon_", "ammo_", "holocron_")) or cls == "item_la_goggles":
            items.append((cls, int(ent["count"]) if ent.get("count", "").lstrip("-").isdigit() else None))
        elif cls.startswith("npc_") and cls != "npc_kyle":
            t = npc_type(ent)
            sf = int(ent.get("spawnflags", "0") or 0)
            if not t or sf & SFB_CINEMATIC or tables["teams"].get(t) != "ENEMY":
                continue
            weapon = enemy_weapon(t)
            spawn = facts.script_name(ent.get("spawnscript", "")) if ent.get("spawnscript") else None
            for act in (scripts.get(spawn) or {}).get("acts", []) if spawn else []:
                if act[0] is None and act[1] == "set" and len(act) >= 4 and act[2].upper() == "SET_WEAPON":
                    weapon = act[3] if act[3] in W else "WP_NONE"      # "drop" leaves it with nothing
            enemies.append((t, weapon))
    starts = [int(e.get("spawnflags", "0") or 0) for e in entities
              if e.get("classname", "").lower() in ("info_player_start", "info_player_deathmatch")]
    return {"map": name, "starts": starts, "player_sets": player_sets, "items": items, "enemies": enemies,
            "missing": sorted(n for n, s in scripts.items() if s is None)}


# ---------------------------------------------------------------- the walk

class State:
    def __init__(self):
        self.weapons = {"WP_NONE"}
        self.ammo = [0] * len(AMMO)
        self.force = [0] * len(FORCE)
        self.inv = {"INV_ELECTROBINOCULARS"}
        self.source = {}                    # weapon / power / item -> where it first came from

    def copy(self):
        other = State()
        other.weapons, other.ammo, other.force = set(self.weapons), list(self.ammo), list(self.force)
        other.inv, other.source = set(self.inv), dict(self.source)
        return other

    def give(self, weapon, why):
        if weapon in PLAYER_WEAPONS and weapon not in self.weapons:
            self.weapons.add(weapon)
            self.source.setdefault(weapon, why)

    def held(self):
        return next((w for w in HELD if w in self.weapons), "WP_NONE")


def new_game(first, tables):
    """ClientSpawn on a new game: the pistol, the stun baton (STUN_BATON start) or else the saber, full non-explosive
    ammo, the binoculars. Force starts at 0 (every level up to yavin_temple sets every power to 0 at its start)."""
    s = State()
    s.give("WP_BRYAR_PISTOL", "new game")
    s.give("WP_STUN_BATON" if any(f & STUN_BATON for f in first["starts"]) else "WP_SABER", "new game")
    for i in range(A["AMMO_THERMAL"]):
        s.ammo[i] = tables["ammo_max"][i]
    return s


def _add_ammo(s, tables, index, count, why):
    s.ammo[index] = min(s.ammo[index] + count, tables["ammo_max"][index])
    if index in EXPLOSIVE and count > 0:
        s.give(WEAPONS[EXPLOSIVE[index]], why)


def play(s, mf, tables):
    """The state after playing map mf (from s, the state carried into it)."""
    s = s.copy()
    name, notes = mf["map"], []
    if any(f & NOWEAPON for f in mf["starts"]):
        for weapon in s.weapons:
            s.source.pop(weapon, None)
        s.weapons = {"WP_NONE"}
        notes.append("its player start has NOWEAPON: every weapon is taken at the start (ammo stays)")
    levels = {}
    for script, field, value in mf["player_sets"]:
        if field in FORCE_SETS:
            try:
                levels[FORCE_SETS.index(field)] = max(levels.get(FORCE_SETS.index(field), 0), int(float(value)))
            except ValueError:
                pass
        elif field == "SET_WEAPON" and value in W and value != "WP_NONE":
            s.give(value, f"{name} script {script}")
            index = tables["weapon_ammo"].get(value, 0)
            if index:
                s.ammo[index] = tables["ammo_max"][index]
        elif field == "SET_ITEM" and value in KEPT_INV:
            s.inv.add(value)
            s.source.setdefault(value, f"{name} script {script}")
    for power, level in levels.items():
        if level > s.force[power]:
            s.source[FORCE[power]] = f"{name} ({level})"
        s.force[power] = level
    for cls, count in mf["items"]:
        kind, tag, amount = tables["items"].get(cls, (None, None, 0))
        amount = amount if count is None else count
        if kind == "IT_WEAPON" and tag in W:
            s.give(tag, f"{name} pickup {cls}")
            index = tables["weapon_ammo"].get(tag, 0)
            if index:
                _add_ammo(s, tables, index, amount, f"{name} pickup {cls}")
        elif kind == "IT_AMMO" and tag in A:
            _add_ammo(s, tables, A[tag], amount, f"{name} pickup {cls}")
        elif kind == "IT_HOLOCRON" and tag in FP and amount > s.force[FP.index(tag)]:
            s.force[FP.index(tag)] = amount
            s.source[FORCE[FP.index(tag)]] = f"{name} {cls} ({amount})"
        elif kind == "IT_HOLDABLE" and tag in KEPT_INV:
            s.inv.add(tag)
            s.source.setdefault(tag, f"{name} pickup {cls}")
    dropped = {}
    for t, weapon in mf["enemies"]:
        if weapon in DROP_COUNT:
            dropped.setdefault(weapon, []).append(t)
    for weapon, who in sorted(dropped.items()):
        types = ", ".join(f"{t} x{who.count(t)}" for t in sorted(set(who)))
        s.give(weapon, f"{name} dropped by {types} (assumed picked up)")
        index = tables["weapon_ammo"].get(weapon, 0)
        if index:
            _add_ammo(s, tables, index, DROP_COUNT[weapon] * len(who), f"{name} drops")
    if mf["missing"]:
        notes.append("scripts it names that are not in the assets: " + ", ".join(mf["missing"]))
    return s, notes


def walk(map_facts_list, tables):
    """[(map, state carried into it, notes of the map before it)] in campaign order."""
    out, state, notes = [], None, []
    for mf in map_facts_list:
        if state is None:
            state = new_game(mf, tables)
            notes = ["new game: what ClientSpawn gives"]
        out.append((mf["map"], state, notes))
        state, notes = play(state, mf, tables)
    return out


# ---------------------------------------------------------------- the file the game reads

def bits(state):
    return sum(1 << W[w] for w in state.weapons)


def entry_line(name, state):
    ammo = [state.ammo[i] if i else 0 for i in range(len(AMMO))]
    inv = [1 if n in state.inv else 0 for n in INV]
    return " ".join(str(v) for v in [name, bits(state), W[state.held()]] + ammo + state.force + inv)


def describe(name, state, notes, before):
    lines = [f"// ---- {name}" + (f"  (carried out of {before})" if before else "")]
    guns = [w for w in WEAPONS if w in state.weapons and w != "WP_NONE"]
    lines.append("//   weapons: " + (", ".join(guns) or "none") + f"   in hand: {state.held()}")
    for w in guns:
        lines.append(f"//     {w}: {state.source.get(w, '?')}")
    lines.append("//   ammo: " + ", ".join(f"{AMMO[i][5:].lower()} {state.ammo[i]}" for i in range(2, len(AMMO))
                                        if state.ammo[i]))
    lines.append("//   force: " + (", ".join(f"{FORCE[i]} {lv}" for i, lv in enumerate(state.force) if lv) or "none"))
    lines.append("//   items: " + ", ".join(n[4:].lower() for n in INV if n in state.inv))
    lines += [f"//   note ({before}): {n}" for n in notes] if before else []
    lines.append(entry_line(name, state))
    return lines


def render(walked, skill=SKILL):
    head = [
        "// coop_testLoadout: what the campaign carries into each level. Written by tools/bot/loadout.py: do not edit,",
        "// run it again. A fresh map start (devmap) with coop_testLoadout 1 gives this to each player; the guest gets",
        "// the guns and ammo only (codeJK2/game/g_coop_life.cpp G_CoopTestLoadout).",
        "// Line: map, weapon bits (weapons.h), weapon in hand, ammo x10 (AMMO_NONE..AMMO_DETPACK),",
        "// force levels x11 (" + " ".join(FORCE) + "), inventory x7 (" +
        " ".join(n[4:].lower() for n in INV) + f"). Skill {skill} (g_spskill): entities it leaves out don't count.",
        f"testloadout {VERSION} {len(AMMO)} {len(FORCE)} {len(INV)}",
        "",
    ]
    body, before = [], None
    for name, state, notes in walked:
        body += describe(name, state, notes, before) + [""]
        before = name
    return "\n".join(head + body)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", default=OUT)
    parser.add_argument("--print", action="store_true", help="print the table, write nothing")
    parser.add_argument("--skill", type=int, default=SKILL, choices=(0, 1, 2), help="g_spskill: 0 easy (the default)")
    args = parser.parse_args()
    tables = game_tables()
    text = render(walk([map_facts(m, tables, skill=args.skill) for m in CAMPAIGN], tables), args.skill) + "\n"
    if args.print:
        print(text, end="")
        return
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    tmp = args.out + ".tmp"
    with open(tmp, "w") as f:
        f.write(text)
    os.replace(tmp, args.out)
    print("wrote", args.out)


if __name__ == "__main__":
    main()
