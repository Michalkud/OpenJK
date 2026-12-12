#!/usr/bin/env python3
"""Browser dashboard for the coop bot work: campaign progress, bugs, the development journal,
and a live picture of both bots while a run is on.

  dashboard.py [--port 8777]      then open http://127.0.0.1:8777

Listens on this Mac only (127.0.0.1). Reads bot-state/ and the running supervisor's files; changes
nothing but where a card sits on the bug board (/bugs, kanban.py), and that only for a browser on this Mac.
"""
import argparse
import base64
import collections
import glob
import json
import os

import oscompat
import queue
import re
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from common import BUGS_DIR, CAMPAIGN, EXT_STATES, FLEET, JOURNAL, LIVE, RUNS_DIR, STATE_DIR, load_status, read_json  # noqa: E402
import zlib  # noqa: E402
import kanban  # noqa: E402
import unstick  # noqa: E402

PAGE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "dashboard.html")
TASKS_DIR = os.environ.get("BOT_TASKS_DIR", os.path.join(os.path.dirname(os.path.abspath(__file__)), "tasks"))
PROGRESS_DIR = f"{STATE_DIR}/tasks"     # the supervisor's progress per level: the last run and the best so far
IDLE_JPEG = base64.b64decode("/9j/4AAQSkZJRgABAQAASABIAAD/4QBMRXhpZgAATU0AKgAAAAgAAYdpAAQAAAABAAAAGgAAAAAAA6ABAAMAAAABAAEAAKACAAQAAAABAAAACKADAAQAAAABAAAABgAAAAD/7QA4UGhvdG9zaG9wIDMuMAA4QklNBAQAAAAAAAA4QklNBCUAAAAAABDUHYzZjwCyBOmACZjs+EJ+/8AAEQgABgAIAwEiAAIRAQMRAf/EAB8AAAEFAQEBAQEBAAAAAAAAAAABAgMEBQYHCAkKC//EALUQAAIBAwMCBAMFBQQEAAABfQECAwAEEQUSITFBBhNRYQcicRQygZGhCCNCscEVUtHwJDNicoIJChYXGBkaJSYnKCkqNDU2Nzg5OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6g4SFhoeIiYqSk5SVlpeYmZqio6Slpqeoqaqys7S1tre4ubrCw8TFxsfIycrS09TV1tfY2drh4uPk5ebn6Onq8fLz9PX29/j5+v/EAB8BAAMBAQEBAQEBAQEAAAAAAAABAgMEBQYHCAkKC//EALURAAIBAgQEAwQHBQQEAAECdwABAgMRBAUhMQYSQVEHYXETIjKBCBRCkaGxwQkjM1LwFWJy0QoWJDThJfEXGBkaJicoKSo1Njc4OTpDREVGR0hJSlNUVVZXWFlaY2RlZmdoaWpzdHV2d3h5eoKDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLDxMXGx8jJytLT1NXW19jZ2uLj5OXm5+jp6vLz9PX29/j5+v/bAEMAAgICAgICAwICAwUDAwMFBgUFBQUGCAYGBgYGCAoICAgICAgKCgoKCgoKCgwMDAwMDA4ODg4ODw8PDw8PDw8PD//bAEMBAgICBAQEBwQEBxALCQsQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEP/dAAQAAf/aAAwDAQACEQMRAD8A/CuiiivYPPP/2Q==")   # 8x6 dark frame: the stream's heartbeat before any picture exists
STREAM_LIMIT = 24                       # open picture streams at once; more get 503 (each holds a thread)
streams = {"open": 0}
streams_lock = threading.Lock()


AUDIO_PORTS = {"host": 8781, "guest": 8782}     # the games send their mixed sound here (44100 Hz, 16 bit, stereo)
listeners = {"host": set(), "guest": set()}
listeners_lock = threading.Lock()


def audio_receiver(side, port):
    """Hands each sound packet from a game to every browser that asked for this bot's sound."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("127.0.0.1", port))
    while True:
        data = sock.recv(8192)
        with listeners_lock:
            for q in listeners[side]:
                if q.qsize() < 200:
                    q.put_nowait(data)


EXT_LANE_BASE = 100000      # lanes of test runs with their own BOT_STATE_DIR: 100000 + a number fixed by the file's path
ext_cache = {"at": 0, "lives": {}}
ext_lock = threading.Lock()


def ext_lives():
    """{lane: live file} of test runs that keep their state in a scratch BOT_STATE_DIR (common.EXT_STATES points to
    each). Only heartbeats written in the last hour count; looked up at most every 2 s."""
    with ext_lock:
        if time.time() - ext_cache["at"] < 2:
            return ext_cache["lives"]
    lives, now_s = {}, time.time()
    for ptr in glob.glob(f"{EXT_STATES}/*.txt"):
        try:
            folder = open(ptr).read().strip()
        except OSError:
            continue
        for path in [f"{folder}/live.json"] + glob.glob(f"{folder}/live-*.json"):
            try:
                if now_s - os.path.getmtime(path) > 3600:
                    continue
            except OSError:
                continue
            lives[EXT_LANE_BASE + zlib.crc32(path.encode()) % 900000] = path
    with ext_lock:
        ext_cache.update(at=now_s, lives=lives)
    return lives


def live_file(lane):
    if lane and int(lane) >= EXT_LANE_BASE:
        return ext_lives().get(int(lane), f"{STATE_DIR}/live-none.json")
    return LIVE if not lane else f"{STATE_DIR}/live-{int(lane)}.json"


def query_of(path):
    """The ?a=b&c=d of a request path as a dict (values unescaped are not needed: lanes and map names)."""
    out = {}
    for part in path.split("?", 1)[1].split("&") if "?" in path else []:
        key, _, value = part.partition("=")
        out[key] = value
    return out


def lane_of(path):
    """?lane=N in a request path, 0 (the lone run) when absent."""
    value = query_of(path).get("lane", "")
    return int(value) if value.isdigit() else 0


def live_run(lane=0):
    """A supervisor's heartbeat, with `playing` true while it is fresh."""
    live = read_json(live_file(lane)) or {}
    live["playing"] = bool(live) and not live.get("final") and time.time() - live.get("at", 0) < 6
    return live


live_cache = {}
live_cache_lock = threading.Lock()


def live_cached(lane=0, ttl=0.25):
    """live_run, shared by every picture stream of the lane for `ttl` seconds (a stream looks 80 times a second)."""
    with live_cache_lock:
        hit = live_cache.get(lane)
        if hit and time.time() - hit[0] < ttl:
            return hit[1]
    live = live_run(lane)
    with live_cache_lock:
        live_cache[lane] = (time.time(), live)
    return live


file_cache = {}


def cached_json(path):
    """read_json, read again only when the file changed (24 levels are looked at every refresh)."""
    try:
        stamp = os.stat(path).st_mtime_ns
    except OSError:
        return None
    hit = file_cache.get(path)
    if hit and hit[0] == stamp:
        return hit[1]
    value = read_json(path)
    file_cache[path] = (stamp, value)
    return value


TASK_RANK = {"todo": 0, "failed": 1, "doing": 2, "skipped": 3, "done": 4}


def task_items(block):
    """Task statuses in any of the shapes the files use: {"items": [...]}, [{"id", "status", ...}],
    {id: "done"} or {id: {"status": "done", "at", "by"}}. Returns {id: {"status", "at", "by", ...}}."""
    if isinstance(block, dict) and isinstance(block.get("items"), (list, dict)):
        block = block["items"]
    out = {}
    if isinstance(block, list):
        block = {str(item.get("id")): item for item in block if isinstance(item, dict) and item.get("id") is not None}
    if isinstance(block, dict):
        for key, value in block.items():
            item = {"status": value} if isinstance(value, str) else dict(value) if isinstance(value, dict) else None
            if item and item.get("status") in TASK_RANK:
                out[str(key)] = item
    return out


def task_progress(mapname):
    """(best, last) from bot-state/tasks/<map>.json. The best status of a task is the file's "best", or else the
    highest one in the last run; a last-run item may also carry its own "best"."""
    data = cached_json(f"{PROGRESS_DIR}/{mapname}.json")
    if not isinstance(data, dict):
        return {}, {}
    last = task_items(data.get("last") or data.get("lastRun") or data.get("items") or {})
    best = task_items(data.get("best") or {})
    for tid, item in last.items():
        own = item.get("best")
        own = {"status": own} if isinstance(own, str) else own if isinstance(own, dict) else None
        for candidate in (own, item):
            if candidate and candidate.get("status") in TASK_RANK and \
                    TASK_RANK[candidate["status"]] > TASK_RANK.get(best.get(tid, {}).get("status"), -1):
                best[tid] = {k: v for k, v in candidate.items() if k != "best"}
    return best, last


def task_list(mapname, now_items=None):
    """A level's task list for the page: the tasks in order, each with its status in the running pair (`now`, the
    level being played only), the best any run reached and the last run's. None when no list was generated."""
    spec = cached_json(os.path.join(TASKS_DIR, f"{mapname}.json"))
    if not isinstance(spec, dict) or not isinstance(spec.get("tasks"), list):
        return None
    best, last = task_progress(mapname)
    rows, done = [], 0
    for task in spec["tasks"]:
        if not isinstance(task, dict):
            continue
        tid = str(task.get("id"))
        row = {k: task.get(k) for k in ("id", "title", "kind", "objective", "needs", "confidence", "note")}
        row.update(now=(now_items or {}).get(tid), best=best.get(tid), last=last.get(tid))
        if "done" in {(row["now"] or {}).get("status"), (row["best"] or {}).get("status")}:
            done += 1
        rows.append(row)
    return {"map": mapname, "generated": spec.get("generated"), "sources": spec.get("sources"),
            "tasks": rows, "done": done, "total": len(rows), "live": now_items is not None}


def tasks_block(live, level=None):
    """Done out of total for every level that has a list, the full list of the level being played (with this run's
    statuses from the heartbeat) and of the level the page picked."""
    live_items = None
    block = live.get("tasks")
    if live.get("map") and isinstance(block, dict) and block.get("map") in (None, live.get("map")):
        live_items = task_items(block)
    counts, lists = {}, {}
    for mapname in CAMPAIGN:
        here = live_items if mapname == live.get("map") and live.get("playing") else None
        found = task_list(mapname, here)
        if found:
            counts[mapname] = {"done": found["done"], "total": found["total"]}
            if mapname in (live.get("map"), level):
                lists[mapname] = found
    return {"counts": counts, "lists": lists}


planner_seen = {}       # lane -> {"run": run id, "items": the last decisions, newest last}


def planner_history(lane, live):
    """The planner's latest decisions in this lane's run: the heartbeat names only the newest, so the page's
    refreshes collect them (a result filled in later, or more thinking, updates the same decision: same "seq", or
    when there is none the same time, task and action)."""
    decision = live.get("planner")
    seen = planner_seen.get(lane)
    if not seen or seen["run"] != live.get("run"):
        seen = planner_seen[lane] = {"run": live.get("run"), "items": collections.deque(maxlen=5)}
    if isinstance(decision, dict):
        ident = lambda d: ("seq", d.get("seq")) if d.get("seq") is not None else (d.get("at"), d.get("task"), d.get("action"))
        key = ident(decision)
        for i, old in enumerate(seen["items"]):
            if ident(old) == key:
                seen["items"][i] = dict(decision)
                break
        else:
            seen["items"].append(dict(decision))
    return list(seen["items"])


PLANNER_LOG = f"{STATE_DIR}/planner/decisions.jsonl"     # one row per planner decision, appended
PLANNER_LIST_FIELDS = ("at", "run", "map", "model", "trigger", "task", "key", "source", "action", "outcome",
                       "progressed", "outcomeWindow", "seconds", "promptTokens", "cachedTokens", "tokens", "error")
PLANNER_SCAN_LIMIT = 64 << 20       # a filtered list reads at most this much of the file, from the end


def lines_from_end(path, limit=PLANNER_SCAN_LIMIT):
    """(byte offset, line) of a file, the last line first, reading backwards in blocks (the file only grows)."""
    try:
        f = open(path, "rb")
    except OSError:
        return
    with f:
        end = f.seek(0, os.SEEK_END)
        pos, rest, read = end, b"", 0
        while pos > 0 and read < limit:
            size = min(1 << 16, pos)
            pos -= size
            f.seek(pos)
            block = f.read(size) + rest
            read += size
            parts = block.split(b"\n")
            rest = parts[0]                 # may continue in the block before
            offset = pos + len(parts[0]) + 1
            found = []
            for part in parts[1:]:
                found.append((offset, part))
                offset += len(part) + 1
            for offset, part in reversed(found):
                if part.strip():
                    yield offset, part
        if pos == 0 and rest.strip():
            yield 0, rest


def planner_list(query):
    """The planner's decisions, newest first, without the long texts: ?map=&run=&limit=&offset= (offset counts
    matching rows to skip). Each row carries "off", its byte offset, for /api/planner/row."""
    want_map, want_run = query.get("map", [""])[0], query.get("run", [""])[0]
    number = lambda key, default: int(query[key][0]) if query.get(key, [""])[0].isdigit() else default
    limit = max(1, min(200, number("limit", 50)))
    skip = number("offset", 0)
    rows, matched, more = [], 0, False
    for off, line in lines_from_end(PLANNER_LOG):
        try:
            row = json.loads(line)
        except ValueError:
            continue
        if not isinstance(row, dict) or (want_map and row.get("map") != want_map) or \
                (want_run and row.get("run") != want_run):
            continue
        matched += 1
        if matched <= skip:
            continue
        if len(rows) == limit:
            more = True
            break
        item = {k: row.get(k) for k in PLANNER_LIST_FIELDS}
        item["off"] = off
        rows.append(item)
    try:
        size = os.path.getsize(PLANNER_LOG)
    except OSError:
        size = None
    return {"rows": rows, "more": more, "offset": skip, "limit": limit, "fileSize": size}


def planner_row(query):
    """One whole decision (what was sent, what came back, what the bots did): ?off= from the list, with run and
    at to check it is still the same row. None when it is not."""
    raw = query.get("off", [""])[0]
    if not raw.isdigit():
        return None
    try:
        with open(PLANNER_LOG, "rb") as f:
            f.seek(int(raw))
            row = json.loads(f.readline())
    except (OSError, ValueError):
        return None
    if not isinstance(row, dict):
        return None
    for key in ("run", "at"):
        if key in query and query[key][0] != str(row.get(key)):
            return None
    return row


def lanes():
    """Every pair that has a heartbeat: the lone run (0) and fleet lanes 1..N."""
    found = []
    for path in [LIVE] + sorted(glob.glob(f"{STATE_DIR}/live-*.json")):
        lane = 0 if path == LIVE else int(path.rsplit("-", 1)[1].split(".")[0])
        live = live_run(lane)
        if live:
            found.append({"lane": lane, "playing": live["playing"], "map": live.get("map"), "final": live.get("final"),
                          "step": live.get("step"), "steps": live.get("steps"), "stepText": live.get("stepText")})
    for lane, path in sorted(ext_lives().items()):
        live = live_run(lane)
        if live:
            lead = live.get("lead") or "host"
            found.append({"lane": lane, "playing": live["playing"], "map": live.get("map"), "final": live.get("final"),
                          "step": live.get("step"), "steps": live.get("steps"), "stepText": live.get("stepText"),
                          "label": f"Test, {'guest' if lead == 'guest' else 'host'} leads" +
                                   (f" :{live['port']}" if live.get("port") else ""),
                          "test": True})
    return found


def snapshot(lane=0, level=None):
    bugs = []
    for path in sorted(glob.glob(f"{BUGS_DIR}/*.json")):
        bug = read_json(path)
        if bug:
            bug.pop("evidence", None)
            bugs.append(bug)
    entries = []
    try:
        with open(JOURNAL) as f:
            for line in f.readlines()[-80:]:
                try:
                    entries.append(json.loads(line))
                except ValueError:
                    pass
    except OSError:
        pass
    live = live_run(lane)
    for side in live.get("sides", {}).values():
        side.pop("frame", None)
    status = load_status()
    for name, entry in status.get("maps", {}).items():
        # a level's film is shown whenever one exists (a run cut off by a crash leaves no result to name it)
        if os.path.exists(f"{STATE_DIR}/videos/{name}.mp4"):
            entry["video"] = f"videos/{name}.mp4"
    try:
        tasks = tasks_block(live, level if level in CAMPAIGN else None)
    except Exception as e:      # a half-written or odd task file must not take the page down
        tasks = {"counts": {}, "lists": {}, "error": str(e)}
    try:
        page_version = os.stat(PAGE).st_mtime_ns
    except OSError:
        page_version = None
    return {"campaign": CAMPAIGN, "status": status, "live": live, "lane": lane, "lanes": lanes(),
            "fleet": read_json(FLEET), "bugs": bugs, "journal": entries[::-1], "now": time.time(),
            "tasks": tasks, "planner": planner_history(lane, live), "pageVersion": page_version}


RATES_CACHE = {"at": 0, "value": None}


def decision_rates(days=7):
    """unstick.rates over the decisions.jsonl of the run folders started in the last `days` days (cached a minute)."""
    if time.time() - RATES_CACHE["at"] < 60 and RATES_CACHE["value"] is not None:
        return RATES_CACHE["value"]
    since = time.strftime("%Y%m%d-%H%M%S", time.localtime(time.time() - days * 86400))
    records = []
    for path in glob.glob(f"{RUNS_DIR}/*/decisions.jsonl"):
        if os.path.basename(os.path.dirname(path)) < since:
            continue
        try:    # a job's proof run (older ones have no "proof" mark on their records): its stucks are not the fleet's
            with open(os.path.join(os.path.dirname(path), "events.jsonl")) as f:
                if "proof: " in f.read(4000):
                    continue
        except OSError:
            pass
        try:
            with open(path) as f:
                for line in f:
                    if '"outcome"' in line:
                        try:
                            records.append(json.loads(line))
                        except ValueError:
                            pass
        except OSError:
            pass
    RATES_CACHE.update(at=time.time(), value=unstick.rates(records))
    return RATES_CACHE["value"]


def solved_by(case):
    if case.get("status") == "fixed" and case.get("fix"):
        return f"Opus {case['fix'][:8]}"
    oks = [e for e in case.get("history", []) if e.get("ok")]
    if not oks:
        return None
    last = oks[-1]
    return "model" if last.get("source") == "semif" else f"remembered move {last.get('move')}"


def unstick_state():
    """The stuck spots, the Opus jobs, today's job count and the local model's rate against the coded order."""
    jobs = []
    for path in glob.glob(f"{STATE_DIR}/unstick/jobs/*.json"):
        job = read_json(path) or {}
        if isinstance(job, dict) and job.get("id") and job.get("key"):
            usage = job.get("usage") or {}
            jobs.append({"id": job["id"], "key": job["key"], "map": job.get("map"), "state": job.get("state"),
                         "why": job.get("why"), "started": job.get("started"), "ended": job.get("ended"),
                         "cost": usage.get("total_cost_usd"), "turns": usage.get("num_turns")})
    jobs.sort(key=lambda j: j.get("started") or "", reverse=True)
    spots = []
    for path in glob.glob(f"{STATE_DIR}/unstick/*.json"):
        mapname = os.path.basename(path)[:-5]
        if mapname.startswith("semif"):
            continue
        for key, case in (read_json(path, {}) or {}).items():
            if not isinstance(case, dict):
                continue
            where = " ".join(str(round(c)) for c in case.get("where10s") or []) or key.split(":", 1)[-1]
            goal = " ".join(str(round(c)) for c in case.get("goal") or [])
            status = case.get("status", "open")
            if case.get("reopened") and status == "open":
                status = "reopened"
            elif status == "open" and unstick.opus_case(case):
                status = "Opus case"
            elif status == "open" and solved_by(case):
                status = "solved"
            spots.append({"map": mapname, "key": key, "where": f"{where} to {goal}" if goal else where,
                          "hits": sum((case.get("statuses") or {}).values()) or len(case.get("runs", [])),
                          "status": status, "solvedBy": solved_by(case), "kind": case.get("kind"),
                          "side": case.get("side"), "lastSeen": case.get("lastSeen"),
                          "jobs": [{"id": j["id"], "state": j["state"]} for j in jobs if j["key"] == key]})
    order = {"Opus case": 0, "job": 1, "needs a person": 2, "reopened": 3, "open": 4}
    spots.sort(key=lambda s: (order.get(s["status"], 5), -s["hits"]))
    day = read_json(f"{STATE_DIR}/unstick/jobs/day.json", {}) or {}
    today = day.get(time.strftime("%Y-%m-%d"), {"jobs": 0, "reviews": 0})
    memory = read_json(f"{STATE_DIR}/unstick/semif-memory.json", []) or []
    return {"spots": spots[:300], "spotCount": len(spots), "today": today, "rates": decision_rates(),
            "jobList": jobs[:50], "pausedUntil": day.get("pause_until"), "pauseWhy": day.get("pause_why"),
            "hold": day.get("hold"), "alerts": (load_status().get("alerts") or [])[-10:], "semifMemory": memory[-1] if memory else None}


# ------------------------------------------------------------------ segment workers (segwriter.py, playbook.py)

SEGJOBS = f"{STATE_DIR}/segjobs"
PLAYBOOK_FILES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "playbooks")


def pid_alive(pid):
    return oscompat.pid_alive(pid)


def fresh_live(path, seconds=20):
    """A runner's heartbeat file when it was written in the last `seconds` (a trial's or a worker lane's)."""
    try:
        if time.time() - os.path.getmtime(path) > seconds:
            return None
    except OSError:
        return None
    live = read_json(path)
    if not isinstance(live, dict):
        return None
    sides, enemies = {}, {}
    for name, side in (live.get("sides") or {}).items():
        st = side.get("state") or {}
        goal = st.get("goal") or {}
        for e in st.get("enemies") or []:            # what each bot's game sees nearby; the host's copy wins
            if isinstance(e, dict) and e.get("origin") and (name == "host" or e.get("num") not in enemies):
                enemies[e.get("num")] = {"num": e.get("num"), "type": e.get("type"), "origin": e.get("origin"),
                                         "health": e.get("health")}
        sides[name] = {"origin": st.get("origin"), "angles": st.get("angles"), "health": st.get("health"),
                       "inCamera": st.get("inCamera"), "deaths": side.get("deaths"), "alive": side.get("alive"),
                       "goal": goal.get("point"), "goalStatus": goal.get("status"), "time": st.get("time")}
    return {"run": live.get("run"), "runDir": os.path.basename(live.get("runDir") or ""), "map": live.get("map"),
            "stepText": live.get("stepText"), "final": live.get("final"), "started": live.get("started"),
            "playbook": live.get("playbook"), "sides": sides, "enemies": list(enemies.values()),
            "events": [{"at": e.get("at"), "kind": e.get("kind"), "text": e.get("text")}
                       for e in (live.get("events") or [])[-8:]]}


def map_segments(mapname, draft=None):
    """The level's segments in order with their latest result; a job's draft adds the ones not live yet."""
    live_pb = read_json(f"{PLAYBOOK_FILES}/{mapname}.json") or {}
    results = read_json(f"{STATE_DIR}/playbooks/{mapname}.json", {}) or {}
    out, seen = [], set()
    for seg in live_pb.get("segments", []):
        r = results.get(seg.get("id")) or {}
        out.append({"id": seg.get("id"), "text": seg.get("text") or seg.get("why") or "", "status": r.get("status") or "untested",
                    "why": r.get("why"), "passes": r.get("passes"), "fails": r.get("fails"), "at": r.get("at")})
        seen.add(seg.get("id"))
    for seg in (draft or {}).get("segments", []):
        if seg.get("id") not in seen:
            out.append({"id": seg.get("id"), "text": seg.get("text") or "", "status": "draft"})
    end = bool(live_pb.get("segments")) and (live_pb["segments"][-1].get("done") or {}).get("type") in ("map_changed", "game_end")
    return out, end


def segwork():
    """Everything the segment worker cards show: each worker's heartbeat, its job, the game it runs now (a replay
    or proof on lane 9+k, or Claude's trial in the job folder), and every level's segments."""
    settings = read_json(f"{STATE_DIR}/settings.json", {}) or {}
    count = int(settings.get("segwriter_workers", 1) or 0) if settings.get("segwriter") else 0
    workers = []
    for k in range(max(count, len(glob.glob(f"{SEGJOBS}/worker-*.json")))):
        hb = read_json(f"{SEGJOBS}/worker-{k}.json", {}) or {}
        alive = pid_alive(hb.get("pid"))
        job = None
        if hb.get("job"):
            meta = read_json(f"{SEGJOBS}/{hb['job']}/job.json", {}) or {}
            job = {"id": hb["job"], "state": meta.get("state"), "started": meta.get("started"), "usd": meta.get("usd"),
                   "why": meta.get("why"), "mode": meta.get("mode"), "target": meta.get("target")}
        game = fresh_live(f"{STATE_DIR}/live-{9 + k}.json") if ((hb.get("run") and alive) or not hb) else None
        where = "run" if game else None
        if not game and alive and hb.get("job"):
            game = fresh_live(f"{SEGJOBS}/{hb['job']}/try-state/live.json")
            where = "trial" if game else None
        if not hb and game:     # a worker started before the heartbeat existed: what its lane plays
            hb = {"map": game.get("map"), "phase": "playing (worker started before the dashboard knew workers)"}
            alive = True
        draft = read_json(f"{SEGJOBS}/{hb['job']}/draft.json") if hb.get("job") else None
        segs, end = map_segments(hb["map"], draft if alive else None) if hb.get("map") else ([], False)
        workers.append({"worker": k, "alive": alive, "phase": hb.get("phase"), "since": hb.get("since"),
                        "at": hb.get("at"), "map": hb.get("map"), "mode": hb.get("mode"), "target": hb.get("target"),
                        "run": hb.get("run"), "lastRun": hb.get("lastRun"), "job": job, "game": game, "where": where,
                        "segments": segs, "toExit": end})
    levels = []
    for mapname in settings.get("segwriter_maps") or CAMPAIGN:
        segs, end = map_segments(mapname)
        if segs:
            levels.append({"map": mapname, "segments": segs, "toExit": end})
    jobs = []
    for path in sorted(glob.glob(f"{SEGJOBS}/*/job.json"), key=os.path.getmtime, reverse=True)[:12]:
        meta = read_json(path, {}) or {}
        jobs.append({"id": os.path.basename(os.path.dirname(path)), "map": meta.get("map"), "mode": meta.get("mode"),
                     "target": meta.get("target"), "state": meta.get("state"), "usd": meta.get("usd"),
                     "seconds": meta.get("seconds"), "why": (meta.get("why") or "")[:300], "worker": meta.get("worker"),
                     "started": meta.get("started")})
    day = read_json(f"{SEGJOBS}/day.json", {}) or {}
    bugs = {"open": [], "fixed": [], "closed": 0}
    # game bug = the co-op build misbehaves (crash, desync, mover, respawn...); bot bug = the test bots or their
    # route fail (could not finish a step, stuck). A bug record's "category" field overrides the kind.
    bot_kinds = {"progress", "stuck", "route", "runner", "playbook", "nav"}
    for path in glob.glob(f"{BUGS_DIR}/*.json"):
        bug = read_json(path)
        if not isinstance(bug, dict) or not bug.get("id"):
            continue
        status = bug.get("status") or "open"
        row = {"id": bug["id"], "map": bug.get("map"), "kind": bug.get("kind"), "title": bug.get("title"),
               "status": status, "seen": bug.get("seen"), "firstSeen": bug.get("firstSeen"),
               "lastSeen": bug.get("lastSeen"), "fixedAt": bug.get("fixedAt"), "fix": (bug.get("fix") or "")[:400],
               "detail": (bug.get("detail") or "")[:300],
               "cat": bug.get("category") or ("bot" if bug.get("kind") in bot_kinds else "game")}
        if status == "open":
            bugs["open"].append(row)
        elif status == "fixed":
            bugs["fixed"].append(row)
        else:
            bugs["closed"] += 1      # not a bug, duplicate, not reproducible
    bugs["open"].sort(key=lambda b: b.get("lastSeen") or "", reverse=True)
    bugs["fixed"].sort(key=lambda b: b.get("fixedAt") or b.get("lastSeen") or "", reverse=True)
    return {"on": bool(settings.get("segwriter")), "workers": workers, "levels": levels, "jobs": jobs, "bugs": bugs,
            "spentToday": day.get("usd") if day.get("date") == time.strftime("%Y-%m-%d") else 0,
            "blocked": read_json(f"{SEGJOBS}/blocked.json", {}) or {}, "saves": settings.get("playbook_saves", True),
            "sim": 8, "now": time.time()}


LEVELVIEW_DIR = f"{STATE_DIR}/levelviews"   # Diablo-like level pictures from levelview/levelview.py
NAVMAP_DIR = f"{STATE_DIR}/navmaps"     # one waypoint graph per level, kept from the first run that dumped one


def read_graph(path):
    """The waypoint lines of an entity dump ({"node":..,"origin":..,"edges":..}) as {nodes, edges}; None without."""
    nodes, edges = {}, []
    try:
        with open(path) as f:
            for line in f:
                if not line.startswith('{"node"'):
                    continue
                try:
                    n = json.loads(line)
                except ValueError:
                    continue
                nodes[n["node"]] = [round(c) for c in n["origin"]]
                edges += [(n["node"], e) for e in n.get("edges", []) if e > n["node"]]
    except OSError:
        return None
    if not nodes:
        return None
    ids = sorted(nodes)
    index = {n: i for i, n in enumerate(ids)}
    return {"nodes": [nodes[n] for n in ids], "edges": [[index[a], index[b]] for a, b in edges if a in index and b in index]}


def run_map(run_dir):
    try:
        with open(f"{run_dir}/host.log", errors="replace") as f:
            for line in f:
                if "CM_LoadMap( maps/" in line:
                    return line.split("maps/", 1)[1].split(".bsp", 1)[0]
    except OSError:
        pass
    return None


def navmap(run, mapname=None):
    """A level's waypoint graph, what the cards draw in place of a picture: from any entity dump of the run (world
    check, segment start/end, off-graph), else the one kept for the level, else found in older runs of the level."""
    run = os.path.basename(run or "")
    mapname = "".join(c for c in (mapname or "") if c.isalnum() or c == "_") or None
    kept = f"{NAVMAP_DIR}/{mapname}.json" if mapname else None
    if kept and os.path.exists(kept):
        return read_json(kept)
    candidates = [f"{RUNS_DIR}/{run}"] if run else []
    if mapname:     # the level's older runs, newest first (a few hundred folders at most)
        candidates += sorted(glob.glob(f"{RUNS_DIR}/2*"), reverse=True)[:400]
    for run_dir in candidates:
        dumps = glob.glob(f"{run_dir}/*host*.jsonl")
        if not dumps or (mapname and run_map(run_dir) != mapname):
            continue
        for path in sorted(dumps, key=os.path.getsize, reverse=True):
            doc = read_graph(path)
            if doc:
                if mapname:
                    os.makedirs(NAVMAP_DIR, exist_ok=True)
                    tmp = f"{kept}.{os.getpid()}.tmp"
                    with open(tmp, "w") as f:
                        json.dump(doc, f)
                    os.replace(tmp, kept)
                return doc
    return None


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def send_body(self, body, kind):
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        try:
            if self.path.split("?")[0] == "/":
                with open(os.path.join(os.path.dirname(PAGE), "home.html"), "rb") as f:
                    self.send_body(f.read(), "text/html; charset=utf-8")
            elif self.path.startswith("/api/rounds"):
                self.send_body(json.dumps(kanban.cached("rounds")).encode(), "application/json")
            elif self.path.split("?")[0] == "/details":
                with open(PAGE, "rb") as f:
                    self.send_body(f.read(), "text/html; charset=utf-8")
            elif self.path.split("?")[0] == "/bugs":
                with open(os.path.join(os.path.dirname(PAGE), "kanban.html"), "rb") as f:
                    self.send_body(f.read(), "text/html; charset=utf-8")
            elif self.path.startswith("/api/kanban"):
                self.send_body(json.dumps(kanban.cached("board")).encode(), "application/json")
            elif self.path.startswith("/kanban/"):
                path = kanban.photo_path(urlsplit(self.path).path)
                if path:
                    self.send_body(open(path, "rb").read(), "image/jpeg")
                else:
                    self.send_error(404, "no such picture")
            elif self.path.startswith("/api/segments"):
                self.send_body(json.dumps(segwork()).encode(), "application/json")
            elif self.path.startswith("/api/sprites"):
                index = read_json(f"{STATE_DIR}/sprites/index.json") or {}
                types = {}
                for name, rel in (index.items() if isinstance(index, dict) else []):
                    if name != "aliases" and isinstance(rel, str):
                        meta = read_json(f"{STATE_DIR}/sprites/{rel}")
                        if isinstance(meta, dict):
                            types[name] = meta
                self.send_body(json.dumps({"types": types, "aliases": index.get("aliases", {}) if isinstance(index, dict) else {}}).encode(),
                               "application/json")
            elif self.path.startswith("/sprites/"):
                m = re.fullmatch(r"/sprites/([A-Za-z0-9_]+)/(sheet\.webp)(\?.*)?", self.path)
                path = m and f"{STATE_DIR}/sprites/{m.group(1)}/{m.group(2)}"
                if not path or not os.path.exists(path):
                    self.send_error(404, "no such sprite sheet")
                else:
                    body = open(path, "rb").read()
                    self.send_response(200)
                    self.send_header("Content-Type", "image/webp")
                    self.send_header("Content-Length", str(len(body)))
                    self.send_header("Cache-Control", "max-age=600")
                    self.end_headers()
                    self.wfile.write(body)
            elif self.path.startswith("/api/levelview"):
                name = query_of(self.path).get("map") or ""
                meta = f"{LEVELVIEW_DIR}/{name}/meta.json"
                if not re.fullmatch(r"[A-Za-z0-9_]+", name) or not os.path.exists(meta):
                    self.send_error(404, "no level picture for that map")
                else:
                    doc = json.load(open(meta)); doc["v"] = int(os.path.getmtime(meta))
                    self.send_body(json.dumps(doc).encode(), "application/json")
            elif self.path.startswith("/levelview/"):
                m = re.fullmatch(r"/levelview/([A-Za-z0-9_]+)/((?:[A-Za-z0-9_]+/)?[A-Za-z0-9_-]+\.webp)(\?.*)?", self.path)
                path = m and f"{LEVELVIEW_DIR}/{m.group(1)}/{m.group(2)}"
                if not path or not os.path.exists(path):
                    self.send_error(404, "no such level picture")
                else:
                    body = open(path, "rb").read()
                    self.send_response(200)
                    self.send_header("Content-Type", "image/webp")
                    self.send_header("Content-Length", str(len(body)))
                    self.send_header("Cache-Control", "max-age=86400")     # the URL carries the version
                    self.end_headers()
                    self.wfile.write(body)
            elif self.path.startswith("/api/navmap"):
                doc = navmap(query_of(self.path).get("run"), query_of(self.path).get("map"))
                if doc is None:
                    self.send_error(404, "no world dump for that run")
                else:
                    self.send_body(json.dumps(doc).encode(), "application/json")
            elif self.path.startswith("/api/unstick"):
                self.send_body(json.dumps(unstick_state()).encode(), "application/json")
            elif self.path.startswith("/api/planner/row"):
                row = planner_row(parse_qs(urlsplit(self.path).query))
                if row is None:
                    self.send_error(404, "no such planner decision")
                else:
                    self.send_body(json.dumps(row).encode(), "application/json")
            elif self.path.startswith("/api/planner"):
                self.send_body(json.dumps(planner_list(parse_qs(urlsplit(self.path).query))).encode(), "application/json")
            elif self.path.startswith("/api/state"):
                self.send_body(json.dumps(snapshot(lane_of(self.path), query_of(self.path).get("level"))).encode(),
                               "application/json")
            elif self.path.startswith("/audio/"):
                self.audio(self.path.split("/")[2].split("?")[0])
            elif self.path.startswith("/video/"):
                self.video(self.path.split("/")[2].split("?")[0])
            elif self.path.startswith("/stream/"):
                self.stream(self.path.split("/")[2].split("?")[0], lane_of(self.path))
            else:
                self.send_error(404)
        except (BrokenPipeError, ConnectionResetError, TimeoutError):
            pass

    def do_POST(self):
        """Moves a card on the bug board; only from a page of this dashboard, opened on this Mac."""
        origin = self.headers.get("Origin")
        size = int(self.headers.get("Content-Length") or 0)
        if (self.path != "/api/kanban/move" or self.client_address[0] != "127.0.0.1" or size > 4000
                or self.headers.get("Host", "").split(":")[0] not in ("127.0.0.1", "localhost")
                or not (self.headers.get("Content-Type") or "").startswith("application/json")
                or (origin and urlsplit(origin).netloc != self.headers.get("Host"))):
            self.send_error(403)
            return
        try:
            doc = json.loads(self.rfile.read(size))
            ok = kanban.move(str(doc.get("id")), doc.get("state"))
        except (ValueError, AttributeError):
            ok = False
        if ok:
            self.send_body(b"{}", "application/json")
        else:
            self.send_error(400)

    def do_HEAD(self):
        if self.path.startswith("/video/"):
            self.video(self.path.split("/")[2].split("?")[0], body=False)
        else:
            self.send_error(404)

    def video(self, name, body=True):
        """The latest film of a level (bot-state/videos/<map>.mp4), with byte ranges so the browser can seek."""
        path = f"{STATE_DIR}/videos/{os.path.basename(name)}"
        if not name.endswith(".mp4") or not os.path.isfile(path):
            self.send_error(404)
            return
        size = os.path.getsize(path)
        first, last = 0, size - 1
        wanted = self.headers.get("Range", "")
        if wanted.startswith("bytes="):
            a, _, b = wanted[6:].partition("-")
            first = int(a) if a.isdigit() else max(0, size - int(b or 0))
            last = min(int(b), size - 1) if a.isdigit() and b.isdigit() else size - 1
        self.send_response(206 if wanted else 200)
        self.send_header("Content-Type", "video/mp4")
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(last - first + 1))
        if wanted:
            self.send_header("Content-Range", f"bytes {first}-{last}/{size}")
        self.end_headers()
        if not body:
            return
        with open(path, "rb") as f:
            f.seek(first)
            self.wfile.write(f.read(last - first + 1))

    def audio(self, side):
        """Raw PCM for as long as the browser listens."""
        if side not in listeners:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        q = queue.Queue()
        with listeners_lock:
            listeners[side].add(q)
        try:
            while True:
                try:
                    self.wfile.write(q.get(timeout=30))
                except queue.Empty:
                    break
        finally:
            with listeners_lock:
                listeners[side].discard(q)

    def stream(self, side, lane=0):
        """Motion JPEG: each new frame the game writes goes out as the next part. It stays open while the browser
        listens, through level loads, stopped runs and new runs (whose frames sit in a new folder): when no new
        frame comes for a second, the last one (or a dark one) goes out again with "X-Repeat: 1", which keeps old
        pages showing a picture and lets the server notice a browser that went away. X-State on every part says
        playing, waiting (the run is on but the game sends nothing, a level is loading) or stopped. It ends only
        after 20 s with no run, which frees the connections of pictures that older pages took off the screen."""
        if side not in ("host", "guest"):
            self.send_error(404)
            return
        with streams_lock:
            if streams["open"] >= STREAM_LIMIT:
                busy = True
            else:
                busy = False
                streams["open"] += 1
        if busy:
            self.send_error(503, "too many picture streams open")
            return
        try:
            self.connection.settimeout(20)      # a browser gone without closing (a phone asleep) frees the thread
            self.send_response(200)
            self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Accel-Buffering", "no")
            self.end_headers()
            last, frame, sent_at, stopped_since = None, None, 0.0, None
            while True:
                live = live_cached(lane)
                stopped_since = None if live.get("playing") else stopped_since or time.time()
                if stopped_since and time.time() - stopped_since > 20:
                    break       # no run for 20 s: the page opens the stream again (older pages: when a run starts)
                path = live.get("sides", {}).get(side, {}).get("frame") if live.get("playing") else None
                try:
                    stamp = (path, os.stat(path).st_mtime_ns) if path else None
                except OSError:
                    stamp = None
                fresh = False
                if stamp and stamp != last:
                    try:
                        with open(path, "rb") as f:
                            data = f.read()
                    except OSError:
                        data = b""
                    if data.startswith(b"\xff\xd8"):
                        last, frame, fresh = stamp, data, True
                if fresh or time.time() - sent_at >= 1.0:
                    state = "playing" if fresh or (stamp and time.time() - stamp[1] / 1e9 < 2) else \
                        "waiting" if live.get("playing") else "stopped"
                    body = frame or IDLE_JPEG
                    self.wfile.write(b"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: " + str(len(body)).encode()
                                     + b"\r\nX-State: " + state.encode() + (b"" if fresh else b"\r\nX-Repeat: 1")
                                     + b"\r\n\r\n" + body + b"\r\n")
                    self.wfile.flush()
                    sent_at = time.time()
                time.sleep(0.012)
        finally:
            with streams_lock:
                streams["open"] -= 1


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=8777)
    parser.add_argument("--host", default="127.0.0.1", help="0.0.0.0 lets other devices on the network open it (read-only page)")
    args = parser.parse_args()
    server = ThreadingHTTPServer((args.host, args.port), Handler)
    server.daemon_threads = True
    for side, port in AUDIO_PORTS.items():
        threading.Thread(target=audio_receiver, args=(side, port), daemon=True).start()
    print(f"dashboard on http://{args.host}:{args.port}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
