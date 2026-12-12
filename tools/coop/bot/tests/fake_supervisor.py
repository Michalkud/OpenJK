#!/usr/bin/env python3
"""A stand-in for supervisor.py in reciperunner.py's tests: no game. Writes what the real one leaves: live.json with
the run folder, events.jsonl with a "step i/N" line per step, host.log and guest.log, and tasks/<map>.json. A task is
done unless one of its steps' text says BROKEN; FAKE_SUP_SHORTCUT=1 adds a SHORTCUT in every task step;
FAKE_SUP_SHORTCUT_TASKS=t4,t5 adds one only in those tasks' steps; FAKE_SUP_FINAL sets the final line. A console bot_dump step writes a small finished dump."""
import argparse
import json
import os
import time

p = argparse.ArgumentParser()
for flag in ("--map", "--until-map", "--route", "--port", "--max-minutes", "--app"):
    p.add_argument(flag)
p.add_argument("--planner", action="store_true")
a = p.parse_args()
state = os.environ["BOT_STATE_DIR"]
run = time.strftime("%Y%m%d-%H%M%S") + f"-{os.getpid()}"
run_dir = f"{state}/runs/{run}"
os.makedirs(run_dir)
os.makedirs(f"{state}/tasks", exist_ok=True)
route = json.load(open(a.route))
steps = route["steps"]
stamp = time.strftime("%Y-%m-%d %H:%M:%S")
events, status = [], {}
for i, step in enumerate(steps):
    events.append(f"step {i + 1}/{len(steps)}: {step.get('text', step['do'])}")
    tid = step.get("task")
    if tid:
        broken = "BROKEN" in step.get("text", "")
        status[tid] = "failed" if broken or status.get(tid) == "failed" else "done"
        if os.environ.get("FAKE_SUP_SHORTCUT") or tid in os.environ.get("FAKE_SUP_SHORTCUT_TASKS", "").split(","):
            events.append(f"SHORTCUT host: jumps to [1, 2, 3] (walk stuck)")
    if step["do"] == "console" and step["cmd"].startswith("bot_dump "):
        with open(step["cmd"].split()[1], "w") as f:
            f.write('{"num": 368, "classname": "trigger_multiple"}\n{"num": 293, "classname": "func_door"}\n'
                    '{"node": 0, "origin": [0, 0, 0]}\n')
events.append(f"map {a.map}: failed the route ended without leaving the map")
with open(f"{run_dir}/events.jsonl", "w") as f:
    for text in events:
        f.write(json.dumps({"at": stamp, "kind": "info", "map": a.map, "text": text}) + "\n")
for side in ("host", "guest"):
    with open(f"{run_dir}/{side}.log", "w") as f:
        f.write(f"{stamp} BOT: blocked by door 293 sec1\n{stamp} Attempting write of chunk TIME\n")
items = [{"id": t, "status": s, "at": None, "by": None} for t, s in status.items()]
json.dump({"map": a.map, "runs": 1, "last": {"run": run, "items": items}, "best": []}, open(f"{state}/tasks/{a.map}.json", "w"))
final = os.environ.get("FAKE_SUP_FINAL", f"stopped on {a.map}")
json.dump({"run": run, "runDir": run_dir, "final": final, "pid": os.getpid()}, open(f"{state}/live.json", "w"))
print("fake supervisor:", run, final, "planner" if a.planner else "")
