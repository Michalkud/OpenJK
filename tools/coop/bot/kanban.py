"""The bug board's data (dashboard.py serves it: page /bugs, data /api/kanban).

Cards come from three places, and none is changed here:
- bot-state/bugs/*.json: the real bug list;
- bot-state/quickcheck/*/<map>-<n>.json: what the teleport checks (quickcheck.py) found;
- <a game's home>/base/bugreports/<id>/: what a player reported from inside the game (code/coop/coop_report.cpp).
Where a person put a card is kept in bot-state/kanban.json: {card id: {"state", "note", "at"}}. Without that a card's
column follows its record's status.
"""
import glob
import os
import re
import sys
import time

import quickcheck
from common import BUGS_DIR, CAMPAIGN, ROOT, RUNS_DIR, STATE_DIR, locked, now, read_json, write_json

QC_DIR = f"{STATE_DIR}/quickcheck"
BOARD = f"{STATE_DIR}/kanban.json"
STATES = ("new", "confirmed", "fixing", "retest", "fixed", "no bug")
FROM_STATUS = {"open": "new", "reopened": "new", "fixing": "fixing", "fixed": "fixed", "not a bug": "no bug",
               "duplicate": "no bug", "not reproducible": "no bug"}
REPORTS = f"{ROOT}/xhn11-home*/base/bugreports"
REPORT_ID = r"\d{8}-\d{6}-(?:host|guest)"
REPORTED = {"stuck": "Stuck, can't continue", "mover": "Door or lift wrong", "npc": "Enemy or character wrong",
            "player": "The player is wrong", "differ": "The players see different things", "other": "Something went wrong"}
SEVERE = {"report-stuck", "crash", "hang", "disconnect", "error", "coop", "join", "transition", "respawn", "load"}
# what a kind of bug means for the two players, in plain words
MEANS = {
    "crash": "One player's game closes by itself. You would have to start it again and reconnect.",
    "hang": "One player's game freezes and does not recover.",
    "disconnect": "The connection between the two players breaks.",
    "error": "The game engine hits an error, which usually throws a player out to the menu.",
    "coop": "The co-op connection reports a problem.",
    "join": "The two players never end up in the level together.",
    "transition": "The two players do not get to the next level together.",
    "respawn": "Your brother's player dies and does not come back.",
    "load": "After loading a saved game, the two players are not back together.",
    "mismatch": "The two games disagree for many seconds, so each player sees something different.",
    "mover": "A door, lift or other moving part is in a different place in each game. One player may see a wall or a "
             "gap the other does not.",
    "progress": "The bots could not get past this point. It can be the bots' own clumsiness and not a fault in the game.",
    "atst": "An AT-ST walker behaves wrongly.",
    "exit": "The bots stood in the level's exit and the level did not end, so the test had to skip to the next one. It "
            "can be the test's fault: the teleport may have missed something that switches the exit on.",
    "check": "The test could not finish this level, so nothing is known about it yet.",
}


NAMES = {
    "kejim_post": "Kejim Outpost", "kejim_base": "Kejim Base", "artus_mine": "Artus Mine",
    "artus_detention": "Artus Detention", "artus_topside": "Artus Topside", "valley": "Valley of the Jedi",
    "yavin_temple": "Yavin Temple", "yavin_trial": "Yavin Trials", "ns_streets": "Nar Shaddaa Streets",
    "ns_hideout": "Nar Shaddaa Hideout", "ns_starpad": "Nar Shaddaa Starpad",
    "bespin_undercity": "Bespin Undercity", "bespin_streets": "Bespin Streets",
    "bespin_platform": "Bespin Platform", "cairn_bay": "Cairn Bay", "cairn_assembly": "Cairn Assembly",
    "cairn_reactor": "Cairn Reactor", "cairn_dock1": "Cairn Docks", "doom_comm": "Doomgiver Comm Center",
    "doom_detention": "Doomgiver Detention", "doom_shields": "Doomgiver Shields", "yavin_swamp": "Yavin Swamp",
    "yavin_canyon": "Yavin Canyon", "yavin_courtyard": "Yavin Courtyard", "yavin_final": "Yavin Final Battle",
}
# a card's headline in plain words (its record's own title stays in the technical details)
PLAIN = {
    "hang": "The game freezes", "disconnect": "The connection between the players breaks",
    "error": "A game error throws a player out", "coop": "Connection trouble", "join": "The players never meet",
    "transition": "The players do not reach the next level", "respawn": "Jan does not come back after dying",
    "load": "Loading a saved game splits the players", "mover": "A door or lift is out of step between the two games",
    "exit": "The level's exit did not work", "check": "The test could not finish",
}
DISAGREE = {"objectives": "the objectives", "npc-count": "how many characters are alive",
            "enemy-count": "how many enemies are alive", "cutscene": "whether a cutscene is playing",
            "guest-position": "where Jan is", "host-position": "where Kyle is"}
STAGE = f"{STATE_DIR}/rounds.json"


def plain(card):
    kind, title = card["kind"], card.get("title") or ""
    if kind.startswith("report-"):
        return card["text"] or title
    if kind == "crash":
        return f"{'Jan' if 'guest' in title else 'Kyle'}'s game crashes"
    if kind == "mismatch":
        what = DISAGREE.get(title.rsplit(": ", 1)[-1])
        return f"The two games disagree about {what}" if what else title
    if kind == "progress":
        return "The bots got stuck: " + re.sub(r"^the bots could not finish step \d+: ", "", title)
    return PLAIN.get(kind) or title


def photo_list(folder_url, folder, photo_id):
    """[{"url", "label"}] of the pictures taken when this was seen."""
    out = []
    for side, who in (("host", "Kyle (host)"), ("guest", "Jan (your brother)")):
        path = f"{folder}/{photo_id}-{side}.jpg"
        if os.path.exists(path):
            out.append({"url": f"{folder_url}/{photo_id}-{side}.jpg?v={int(os.path.getmtime(path))}", "label": who})
    return out


def real_cards():
    cards = {}
    for path in glob.glob(f"{BUGS_DIR}/*.json"):
        b = read_json(path)
        if not isinstance(b, dict) or not b.get("id"):
            continue
        ev, run, photos = b.get("evidence") or {}, b.get("lastRun") or "", []
        for side, who in (("host", "Kyle (host)"), ("guest", "Jan (your brother)")):
            if run and os.path.exists(f"{RUNS_DIR}/{run}/{side}.jpg"):
                photos.append({"url": f"/kanban/run/{run}/{side}.jpg", "label": f"{who}, the end of that run"})
        cards[b["id"]] = {
            "id": b["id"], "map": b.get("map"), "kind": b.get("kind"), "title": b.get("title"),
            "detail": str(b.get("detail") or "")[:1200], "step": b.get("step"), "status": b.get("status"),
            "first": b.get("firstSeen"), "last": b.get("lastSeen"), "seen": b.get("seen", 1),
            "fix": b.get("fix"), "note": b.get("note"), "photos": photos, "source": "walking bots",
            "where": (ev.get("hostState") or {}).get("origin"),
            "log": [line for line in (ev.get("hostLogTail") or []) if line.strip()][-8:],
            "run": f"{RUNS_DIR}/{run}" if run else ""}
    return cards


def last_lines(path, n):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return [line.rstrip() for line in f if line.strip()][-n:]
    except OSError:
        return []


def report_cards():
    """What the players reported. A folder without a whole report.json (its last file) is not a report yet."""
    cards = {}
    for path in glob.glob(f"{REPORTS}/*/report.json"):
        folder = os.path.dirname(path)
        rid = os.path.basename(folder)
        r = read_json(path)
        if not isinstance(r, dict) or not re.fullmatch(REPORT_ID, rid):
            continue
        guest, at = r.get("role") == "guest", str(r.get("at") or now_of(path))
        kind = r.get("kind")        # the partner's game wrote it: anything may be in it
        kind = kind if isinstance(kind, str) and kind in REPORTED else "other"
        who = str(r.get("who") or ("Jan" if guest else "Kyle"))
        photos = [{"url": f"/kanban/report/{rid}.jpg", "label": who, "wide": True}] \
            if os.path.exists(f"{folder}/shot.jpg") else []
        track = last_lines(f"{folder}/track.jsonl", 12)
        cards[f"report-{rid}"] = {
            "id": f"report-{rid}", "map": str(r.get("map") or ""), "kind": f"report-{kind}", "title": REPORTED[kind],
            "text": str(r.get("text") or ""), "detail": "\n".join(track), "step": None, "status": "open", "first": at,
            "last": at, "seen": 1, "fix": None, "note": None, "photos": photos, "source": "report", "who": who,
            "where": None, "log": last_lines(f"{folder}/log.txt", 40), "run": folder}
    return cards


def check_results():
    """[(when, map, folder, doc)] of every level a quick check has finished, oldest first."""
    out = []
    for path in glob.glob(f"{QC_DIR}/2*/*-[0-9].json"):
        m = re.fullmatch(r"(.+)-(\d)\.json", os.path.basename(path))
        doc = read_json(path)
        if m and isinstance(doc, dict):
            at = doc.get("at") or now_of(path)
            out.append((at, m.group(1), os.path.dirname(path), f"state-{m.group(1)}-{m.group(2)}", doc))
    return sorted(out, key=lambda r: r[0])


def now_of(path):
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(os.path.getmtime(path)))


def found_in(doc):
    """What one level's check found: [(card id, kind, title, detail, step)]."""
    found = [(b["id"], b.get("kind"), b.get("title"), b.get("detail"), b.get("step")) for b in doc.get("bugs", [])]
    level = doc.get("map")
    if (doc.get("stages") or {}).get("exit") == "skip":
        found.append((f"{level}-exit", "exit", "The level's exit did not work for the bots", "", "leaving the level"))
    if doc.get("error") or (not doc.get("finished") and not found):
        found.append((f"{level}-check", "check", "The test could not finish this level",
                      doc.get("error") or doc.get("final"), ""))
    return found


def cards_now():
    cards, plays = {**real_cards(), **report_cards()}, {}
    for at, level, folder, state, doc in check_results():
        hits = {f[0]: f for f in found_in(doc)}
        plays.setdefault(level, []).append((at, set(hits)))
        for card_id, kind, title, detail, step in hits.values():
            card = cards.get(card_id)
            if card is None:
                card = cards[card_id] = {"id": card_id, "map": level, "kind": kind, "title": title, "status": "open",
                                         "first": at, "seen": 0, "fix": None, "note": None, "photos": [], "log": [],
                                         "where": None, "source": "teleport check"}
            own = card["source"] == "teleport check"
            if own:
                card["seen"] += 1
                card.update(detail=str(detail or "")[:1200], step=step, run=doc.get("run"), last=at)
            elif at > (card.get("last") or ""):
                card["last"] = at
            photos = photo_list(f"/kanban/check/{os.path.basename(folder)}/{state}", f"{folder}/{state}/photos", card_id)
            if photos:
                card["photos"] = photos
    for card in cards.values():
        played = plays.get(card["map"]) or []
        if played and card["source"] != "report":
            hit = sum(card["id"] in ids for _, ids in played)
            card["checks"] = {"seen": hit, "of": len(played), "lastClean": card["id"] not in played[-1][1],
                              "lastAt": played[-1][0]}
    return cards


def board():
    placed = read_json(BOARD, {}) or {}
    out = []
    for card in cards_now().values():
        put = placed.get(card["id"]) or {}
        card["state"] = put.get("state") if put.get("state") in STATES else FROM_STATUS.get(card["status"], "new")
        card["moved"] = put.get("at")
        card["severe"] = card["kind"] in SEVERE
        card["plain"], card["name"] = plain(card), NAMES.get(card["map"], card["map"])
        card["means"] = MEANS.get(card["kind"], "")
        card["level"] = CAMPAIGN.index(card["map"]) + 1 if card["map"] in CAMPAIGN else None
        out.append(card)
    out.sort(key=lambda c: (not c["severe"], c["level"] or 99, c["id"]))
    return {"cards": out, "names": NAMES}


def doing(log):
    """What a level's test is at, from its log: {step, done, of, seconds}. Nothing yet while the game starts."""
    try:
        with open(log, encoding="utf-8", errors="replace") as f:
            lines = [m for m in (re.match(r"\[(\S+ \S+)\] (info|shortcut): (.*)", line) for line in f)
                     if m and not m.group(3).startswith(("TELEPORT", "ATST"))]
        st = os.stat(log)
    except OSError:
        return {}
    out = {"seconds": round(time.time() - getattr(st, "st_birthtime", st.st_mtime)), "step": "starting the two games"}
    for m in lines:
        t = re.match(r"tour (\d+)/(\d+): (.*)", m.group(3))
        if t:
            out.update(done=int(t.group(1)), of=int(t.group(2)), step=t.group(3))
        else:
            out["step"] = m.group(3).removeprefix("SHORTCUT host: ").removeprefix("SHORTCUT: ")
    out["step"] = out["step"][:140]
    return out


def round_levels(folder, running):
    """{map: {verdict, why, stages, seconds}} of one round. "testing": its game is on now."""
    out = {}
    for m in CAMPAIGN:
        docs, n = [], 1
        while os.path.exists(f"{folder}/{m}-{n}.log"):
            docs.append(read_json(f"{folder}/{m}-{n}.json"))
            n += 1
        done = [d for d in docs if d]
        if docs and docs[-1] is None and running:
            out[m] = {"verdict": "testing", "again": len(docs) > 1, "now": doing(f"{folder}/{m}-{len(docs)}.log")}
            continue
        if not docs:
            out[m] = {"verdict": "waiting" if running else "not tested"}
            continue
        v, why = quickcheck.overall(docs)
        last = done[-1] if done else {}
        out[m] = {"verdict": v, "why": why, "stages": last.get("stages") or {}, "seconds": last.get("seconds"),
                  "effects": last.get("effects"), "missed": last.get("missed") or []}
    return out


def rounds():
    """The overview page: every full check (a round) level by level, and which stage of the work this is."""
    out = []
    for folder in sorted(glob.glob(f"{QC_DIR}/2*")):
        meta = read_json(f"{folder}/meta.json", {}) or {}
        report = read_json(f"{folder}/report.json")
        logs = glob.glob(f"{folder}/*-1.log")
        maps = meta.get("maps") or [r["map"] for r in (report or {}).get("levels", [])]
        full = len(maps) >= len(CAMPAIGN) if maps else len(logs) > 2
        if not full:
            continue
        fresh = max([os.path.getmtime(p) for p in glob.glob(f"{folder}/*.log")] or [0])
        running = report is None and time.time() - fresh < 900
        levels = round_levels(folder, running)
        out.append({"id": os.path.basename(folder), "number": len(out) + 1, "running": running,
                    "stopped": report is None and not running, "minutes": (report or {}).get("minutes"),
                    "build": meta.get("build"), "levels": levels})
    stage = read_json(STAGE, {}) or {}
    bugs = {}
    for c in board()["cards"]:
        bugs.setdefault(c["map"], []).append({"id": c["id"], "state": c["state"], "plain": c["plain"]})
    return {"rounds": out, "names": NAMES, "campaign": CAMPAIGN, "stage": stage.get("stage"), "note": stage.get("note"),
            "bugs": bugs}


_cache = {}


def cached(name, seconds=3):
    """board() or rounds(), read from disk at most once in `seconds` however many pages are open."""
    at, doc = _cache.get(name, (0, None))
    if time.time() - at > seconds:
        doc = {"board": board, "rounds": rounds}[name]()
        _cache[name] = (time.time(), doc)
    return doc


def move(card_id, state):
    """Puts a card in a column. False when there is no such card or column."""
    if state not in STATES or card_id not in cards_now():
        return False
    with locked(BOARD):
        doc = read_json(BOARD, {}) or {}
        doc[card_id] = {"state": state, "at": now()}
        write_json(BOARD, doc)
    _cache.clear()
    return True


def photo_path(url_path):
    """The file behind a /kanban/... picture address, or None."""
    m = re.fullmatch(r"/kanban/run/(\d{8}-\d{6}-\d+)/(host|guest)\.jpg", url_path)
    if m:
        path = f"{RUNS_DIR}/{m.group(1)}/{m.group(2)}.jpg"
    else:
        m = re.fullmatch(r"/kanban/check/(\d{8}-\d{6})/(state-[a-z0-9_]+-\d)/([A-Za-z0-9_-]+)\.jpg", url_path)
        path = m and f"{QC_DIR}/{m.group(1)}/{m.group(2)}/photos/{m.group(3)}.jpg"
    m = re.fullmatch(rf"/kanban/report/({REPORT_ID})\.jpg", url_path)
    if m:
        path = next(iter(glob.glob(f"{REPORTS}/{m.group(1)}/shot.jpg")), None)
    return path if path and os.path.isfile(path) else None


if __name__ == "__main__":
    # kanban.py stage fixing|ready|"" "what is being done now"     kanban.py move <card> <column>     kanban.py list
    if sys.argv[1:2] == ["stage"]:
        write_json(STAGE, {"stage": sys.argv[2], "note": " ".join(sys.argv[3:]), "at": now()})
    elif sys.argv[1:2] == ["move"]:
        print("moved" if move(sys.argv[2], sys.argv[3]) else f"no such card or column (columns: {STATES})")
    else:
        for c in board()["cards"]:
            if c["state"] not in ("fixed", "no bug"):
                print(f"{c['state']:10} {c['id']:55} {c['plain'][:80]}")
