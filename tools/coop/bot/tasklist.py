"""A level's task list during a run: which tasks are todo, doing, done, failed or skipped, for live.json and for the
progress file bot-state/tasks/<map>.json (the last run and the best status any run reached, per task).

The supervisor calls: load() when a map starts (with or without a route: a roam still shows what got done),
step_started()/step_ended() around each route step that carries "task", and checks()/settle() now and then for the
tasks' own "done" conditions. Everything here is plain data; the supervisor owns the game.
"""
import json
import os
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TASKS_DIR = os.path.join(HERE, "tasks")
RANK = {"todo": 0, "skipped": 1, "failed": 2, "doing": 3, "done": 4}
# done checks that can run in the background: state the supervisor already has, or one entity dump. camera_off and
# enemies_dead hold nearly all the time, so they say nothing about a task.
BACKGROUND = {"objective", "map", "door", "ent"}


def load_list(map_name, tasks_dir=TASKS_DIR):
    try:
        with open(os.path.join(tasks_dir, f"{map_name}.json")) as f:
            doc = json.load(f)
    except (OSError, ValueError):
        return None
    return doc if isinstance(doc, dict) and isinstance(doc.get("tasks"), list) else None


def clock():
    return time.strftime("%H:%M:%S")


BREAKS = ("misc_exploding_crate", "func_breakable", "misc_model_breakable")


def ent_gone(ent):
    """No such entity, or a broken thing the game keeps: a crate or breakable with no health left and no contents
    (kejim_base run 20261209-004806-62751: the exploding crate 820 blew up and stayed in the dump with health 0 and
    contents 0, and its task t30 counted as failed)."""
    if ent is None:
        return True
    return ent.get("classname") in BREAKS and (ent.get("health") or 0) <= 0 and ent.get("contents", 1) == 0


def ent_matches(until, ents):
    """An "ent" until against one entity dump ({num: entity}), as the supervisor's ent_check judges it."""
    ent = ents.get(until["num"])
    if ent and until.get("classname") and ent.get("classname") != until["classname"]:
        ent = None
    if "gone" in until:
        return ent_gone(ent) == bool(until["gone"])
    if ent is None:
        return False
    if "flag_clear" in until:
        return not ent.get("spawnflags", 0) & until["flag_clear"]
    if "contents" in until:
        return ent.get("contents") == until["contents"]
    if "from" in until:
        return _dist(ent["center"], until["from"]) >= until.get("by", 16)
    if "at" in until:
        return _dist(ent["center"], until["at"]) <= until.get("within", 16)
    return True


def _dist(a, b):
    return sum((x - y) ** 2 for x, y in zip(a, b)) ** 0.5


def read_dump(path):
    """{num: entity} of a finished bot_dump file (the waypoints come last), else None."""
    try:
        with open(path) as f:
            lines = f.read().split("\n")
    except OSError:
        return None
    if not any('"node"' in line for line in lines[-3:]):
        return None
    out = {}
    for line in lines:
        if line.startswith('{"num"'):
            ent = json.loads(line)
            out[ent["num"]] = ent
    return out


class Progress:
    def __init__(self, doc, run_id):
        self.map = doc["map"]
        self.run = run_id
        self.tasks = [t for t in doc["tasks"] if isinstance(t, dict) and t.get("id")]
        self.items = {t["id"]: {"id": t["id"], "status": "todo", "at": None, "by": None} for t in self.tasks}
        self.last_step = {}         # task id -> index of its last route step
        self.shortcut = set()       # tasks a shortcut (teleport, fired targetname, jump) helped in this run
        self.seq = 0                # counts marks: was a task marked done after its step started?
        self.marked = {}            # task id -> seq of its last mark
        self.since = {}             # task id -> seq when its current step started
        self.changed = True

    def set_route(self, steps):
        self.last_step = {}
        for i, step in enumerate(steps or []):
            if step.get("task") in self.items:
                self.last_step[step["task"]] = i

    def mark(self, tid, status, by=None):
        """A task's new status. done stays done; failed does not undo doing->done order."""
        item = self.items.get(tid)
        if not item or item["status"] == status or item["status"] == "done":
            return False
        item.update(status=status, at=clock(), by=by)
        self.seq += 1
        self.marked[tid] = self.seq
        self.changed = True
        return True

    def finished_as(self, tid):
        """What a task whose check holds counts as: done, or skipped when a shortcut helped it in this run."""
        return "skipped" if tid in self.shortcut else "done"

    def step_started(self, index, step):
        tid = step.get("task")
        if tid in self.items:
            self.since[tid] = self.seq
            self.mark(tid, "doing", step.get("who", "both"))

    def step_ended(self, index, step, ok, shortcut=False):
        """done when a step's until is met (or the exit), or when the task's last step without an until is walked;
        skipped instead when a shortcut (a teleport, a fired targetname, a planned jump) was taken in any of the
        task's steps in this run, even if the until then holds; failed when a required step fails, or the task's last
        step does. A done the background check gave while this step ran becomes skipped when the step took a
        shortcut."""
        tid = step.get("task")
        if tid not in self.items:
            return
        last = self.last_step.get(tid) == index
        by = step.get("who", "both")
        if shortcut:
            self.shortcut.add(tid)
            item = self.items[tid]
            if item["status"] == "done" and self.marked.get(tid, 0) > self.since.get(tid, self.seq):
                item.update(status="skipped", at=clock(), by=by)        # the check held only after the shortcut
                self.seq += 1
                self.marked[tid] = self.seq
                self.changed = True
        if ok and (step.get("until") or step.get("do") in ("exit", "skip") or last):
            self.mark(tid, self.finished_as(tid), by)
        elif not ok and (not step.get("optional") or last):
            self.mark(tid, "failed", by)

    def pending(self):
        """(task id, until) for the not-done tasks whose done check can run in the background."""
        out = []
        for t in self.tasks:
            check = t.get("done")
            if self.items[t["id"]]["status"] != "done" and isinstance(check, dict) and check.get("type") in BACKGROUND:
                out.append((t["id"], check))
        return out

    def settle(self, judge, ents=None):
        """Marks done every pending task whose check passes: judge(until) for state checks, the dump for ent ones."""
        hits = []
        for tid, check in self.pending():
            if check["type"] == "ent":
                ok = ents is not None and ent_matches(check, ents)
            else:
                ok = bool(judge(check))
            if ok and self.mark(tid, self.finished_as(tid), None) and tid not in self.shortcut:
                hits.append(tid)
        return hits

    def finish(self):
        """The map is over: a task still doing was left unfinished."""
        for item in self.items.values():
            if item["status"] == "doing":
                self.mark(item["id"], "failed", item["by"])

    def live(self):
        return {"map": self.map, "items": [dict(self.items[t["id"]]) for t in self.tasks]}

    def save(self, state_dir):
        """bot-state/tasks/<map>.json: this run as "last", and per task the best status any run reached."""
        path = os.path.join(state_dir, "tasks", f"{self.map}.json")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        try:
            with open(path) as f:
                old = json.load(f)
        except (OSError, ValueError):
            old = {}
        best = {b["id"]: b for b in old.get("best", []) if isinstance(b, dict) and "id" in b}
        stamp = time.strftime("%Y-%m-%d %H:%M:%S")
        for t in self.tasks:
            item = self.items[t["id"]]
            have = best.get(t["id"])
            # this run's own done taken back (a shortcut helped it): its best entry goes back down too
            undone = have and have.get("run") == self.run and have.get("status") == "done" and item["status"] != "done"
            if not have or undone or RANK.get(item["status"], 0) > RANK.get(have.get("status"), 0):
                best[t["id"]] = {"id": t["id"], "status": item["status"], "run": self.run, "at": stamp}
        runs = old.get("runs", 0) + (0 if (old.get("last") or {}).get("run") == self.run else 1)
        doc = {"map": self.map, "updated": stamp, "runs": runs,
               "last": {"run": self.run, "at": stamp, "items": [dict(self.items[t["id"]]) for t in self.tasks],
                        "done": sum(1 for i in self.items.values() if i["status"] == "done"), "of": len(self.tasks)},
               "best": [best[t["id"]] for t in self.tasks if t["id"] in best]}
        tmp = f"{path}.tmp{os.getpid()}"
        with open(tmp, "w") as f:
            json.dump(doc, f, indent=1)
        os.replace(tmp, path)
        self.changed = False
        return doc
