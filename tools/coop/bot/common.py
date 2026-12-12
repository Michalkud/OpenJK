"""Shared paths and small helpers for the coop bot tools."""
import contextlib
import json
import os
import time

from oscompat import WINDOWS, fcntl

# where the game copies, run folders and state live (JEDI_COOP_ROOT; default ~/jedi-coop)
ROOT = os.environ.get("JEDI_COOP_ROOT", os.path.expanduser("~/jedi-coop"))
HERE = os.path.dirname(os.path.abspath(__file__))   # these tools: routes/, tasks/, playbooks/
STATE_DIR = os.environ.get("BOT_STATE_DIR", f"{ROOT}/bot-state")   # durable: status.json, bugs/, journal.jsonl (BOT_STATE_DIR: a scratch copy for trial runs)
EXT_STATES = f"{ROOT}/bot-state/ext-states"   # one pointer file per scratch BOT_STATE_DIR: the dashboard shows those test runs too


def _register_state_dir():
    """A run with its own BOT_STATE_DIR leaves a pointer to it, so the dashboard finds its heartbeat (live*.json)."""
    real = os.path.realpath(STATE_DIR)
    if real == os.path.realpath(f"{ROOT}/bot-state"):
        return
    try:
        import hashlib
        os.makedirs(EXT_STATES, exist_ok=True)
        with open(f"{EXT_STATES}/{hashlib.sha1(real.encode()).hexdigest()[:12]}.txt", "w") as f:
            f.write(real)
    except OSError:
        pass        # never stops a run


_register_state_dir()
RUNS_DIR = f"{ROOT}/bot-runs"            # one folder per run: logs, state files, frames
ROUTES_DIR = f"{HERE}/routes"
if WINDOWS:     # the game folder (GameData: assets, zz_coop.pk3 and the coop build copied in, as package.ps1 says)
    GAME_BASE = os.environ.get("JK2_GAMEDATA", r"D:\GOG Galaxy\Games\Star Wars Jedi Knight II - Jedi Outcast\GameData")
    DEFAULT_APP = os.environ.get("BOT_APP", os.path.join(GAME_BASE, "openjo_sp.x86_64.exe"))
else:
    GAME_BASE = f"{ROOT}/xhn11-run"          # fs_basepath: assets + zz_coop.pk3
    DEFAULT_APP = os.environ.get("BOT_APP", f"{ROOT}/bot-app/JediOutcast/openjo_sp.arm64.app")   # every go-live refreshes bot-app; wt/bot/install is never rebuilt
STATUS = f"{STATE_DIR}/status.json"
JOURNAL = f"{STATE_DIR}/journal.jsonl"
LANE = int(os.environ.get("BOT_LANE", "0"))  # fleet.py runs pairs side by side, lane 1..N; 0 is a lone run
LIVE = f"{STATE_DIR}/live.json" if LANE == 0 else f"{STATE_DIR}/live-{LANE}.json"   # the supervisor's heartbeat
FLEET = f"{STATE_DIR}/fleet.json"        # fleet.py: the lanes and their jobs
BUGS_DIR = f"{STATE_DIR}/bugs"

# The single-player campaign in order.
CAMPAIGN = [
    "kejim_post", "kejim_base", "artus_mine", "artus_detention", "artus_topside", "valley",
    "yavin_temple", "yavin_trial", "ns_streets", "ns_hideout", "ns_starpad",
    "bespin_undercity", "bespin_streets", "bespin_platform", "cairn_bay", "cairn_assembly",
    "cairn_reactor", "cairn_dock1", "doom_comm", "doom_detention", "doom_shields",
    "yavin_swamp", "yavin_canyon", "yavin_courtyard", "yavin_final",
]


def now():
    return time.strftime("%Y-%m-%d %H:%M:%S")


def read_json(path, default=None):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def write_json(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = f"{path}.tmp{os.getpid()}"
    with open(tmp, "w") as f:
        json.dump(data, f, indent=1)
    os.replace(tmp, path)


@contextlib.contextmanager
def locked(path):
    """Several supervisors share bot-state/: a read-change-write of one file happens under this lock."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".lock", "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        try:
            yield
        finally:
            fcntl.flock(lock, fcntl.LOCK_UN)


def journal(kind, text, **extra):
    """One line in the development journal the dashboard shows."""
    os.makedirs(STATE_DIR, exist_ok=True)
    with open(JOURNAL, "a") as f:
        f.write(json.dumps({"at": now(), "kind": kind, "text": text, **extra}) + "\n")


def alert(text, **extra):
    """A warning a person must see: kept in status.json's "alerts" (the dashboard shows the last ones) and journaled."""
    with locked(STATUS):
        status = read_json(STATUS, {}) or {}
        status["alerts"] = (status.get("alerts") or [])[-49:] + [{"at": now(), "text": text, **extra}]
        write_json(STATUS, status)
    journal("alert", text, **extra)


def load_status():
    status = read_json(STATUS, {}) or {}
    status.setdefault("maps", {})
    for name in CAMPAIGN:
        status["maps"].setdefault(name, {"status": "not run", "runs": 0, "shortcuts": 0, "bugs": []})
    return status

