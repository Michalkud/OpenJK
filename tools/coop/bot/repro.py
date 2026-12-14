#!/usr/bin/env python3
"""Regression scenarios for fixed co-op bugs (issue #16): a scenario is a JSON file in repro/, a pair of headless games
plays its steps and the two console logs are checked against its assertions.

  repro.py list                          the scenarios
  repro.py run [--all | name ...]        play them (Windows; one pair at a time: they share a port and a work folder)
  repro.py plan name                     print what would be played, without a game (the command, the checks)

A scenario file (the first four keys are the older repro format):
  {"map": "kejim_post", "setup": ["notarget"],            commands both machines run first
   "steps": [{"do": "wait", "seconds": 3},                 waits and console commands, in order, per machine
             {"do": "console", "who": "guest", "cmd": "coop_press 27"}],
   "bug": "#11", "text": "what it proves",                 free text for the table
   "seconds": 60,                                          the longest a run may take
   "host_args": [], "guest_args": [],                      more command line (+set ...) for each machine
   "expect": [{"who": "host", "log": "regex", "within": 30, "min": 1}],   the log has `min` (1) matches, the first
                                                           within `within` seconds of the machine's first line
   "reject": [{"who": "host", "log": "regex"}]}            no line matches
Every scenario also must not close the link ("link closed") on either side unless it says "allow_link_closed".

The game launcher is scripts/coop/run-pair.ps1 (the smoke tests' own); results go to build/coop-repro/results.json,
which the dashboard can read. Exit 0: every scenario passed.
"""
import argparse
import glob
import json
import os
import re
import subprocess
import sys
import time
from datetime import datetime

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
SCENARIOS = os.path.join(HERE, "repro")
RESULTS = os.path.join(ROOT, "build", "coop-repro", "results.json")
RUN_PAIR = os.path.join(ROOT, "scripts", "coop", "run-pair.ps1")
LOGS = os.path.join(ROOT, "build", "coop-smoke")
STAMP = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (.*)$")
SIDES = ("host", "guest")


def load(path):
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    data.setdefault("name", os.path.splitext(os.path.basename(path))[0])
    return data


def scenarios():
    return {s["name"]: s for s in (load(p) for p in sorted(glob.glob(os.path.join(SCENARIOS, "*.json"))))}


def check_scenario(s):
    """Problems with a scenario file, as a list of texts (empty: it is fine)."""
    bad = []
    if not s.get("map"):
        bad.append("no map")
    for i, step in enumerate(s.get("steps", [])):
        if step.get("do") == "wait":
            if not isinstance(step.get("seconds"), (int, float)) or step["seconds"] < 0:
                bad.append(f"step {i}: wait needs seconds")
        elif step.get("do") == "console":
            if step.get("who") not in SIDES:
                bad.append(f"step {i}: console needs who host or guest")
            if not step.get("cmd"):
                bad.append(f"step {i}: console needs cmd")
        else:
            bad.append(f"step {i}: do must be wait or console")
    for key in ("expect", "reject"):
        for i, rule in enumerate(s.get(key, [])):
            if rule.get("who") not in SIDES:
                bad.append(f"{key} {i}: who must be host or guest")
            try:
                re.compile(rule.get("log", ""))
            except re.error as e:
                bad.append(f"{key} {i}: bad regex ({e})")
            if not rule.get("log"):
                bad.append(f"{key} {i}: no log regex")
    if not s.get("expect"):
        bad.append("no expect: a scenario must prove something")
    return bad


def onworld(s, who):
    """The coop_onworld command string of one machine: its setup, then its steps, waits in milliseconds."""
    parts = [c for c in s.get("setup", [])]
    for step in s.get("steps", []):
        if step["do"] == "wait":
            parts.append(f"wait {int(step['seconds'] * 1000)}")
        elif step["who"] == who:
            parts.append(step["cmd"])
    return "; ".join(p for p in parts if p)


def ps_quote(text):
    return "'" + text.replace("'", "''") + "'"


def plan(s):
    """What run-pair.ps1 is given: a dict of its parameters."""
    host_args = list(s.get("host_args", [])) + [f"+set coop_onworld \"{onworld(s, 'host')}\"", "+coop_host"]
    guest_args = list(s.get("guest_args", [])) + [f"+set coop_onworld \"{onworld(s, 'guest')}\"",
                                                  "+coop_connect 127.0.0.1:29170"]
    expect = {side: [r["log"] for r in s.get("expect", []) if r["who"] == side and not r.get("within") and r.get("min", 1) <= 1]
              for side in SIDES}
    reject = {side: [r["log"] for r in s.get("reject", []) if r["who"] == side] for side in SIDES}
    if not s.get("allow_link_closed"):
        for side in SIDES:
            reject[side].append("link closed")
    return {"Map": s["map"], "Seconds": int(s.get("seconds", 60)), "HostArgs": host_args, "HostAfterMap": ["+wait 100"],
            "GuestArgs": guest_args, "ExpectHost": expect["host"], "ExpectGuest": expect["guest"],
            "RejectHost": reject["host"], "RejectGuest": reject["guest"]}


def powershell_script(p):
    """A script that calls run-pair.ps1 with the plan (a file: quoting arrays through -Command is a mess)."""
    lines = ["$ErrorActionPreference = 'Stop'", f"& {ps_quote(RUN_PAIR)} `"]
    for key in ("Map", "Seconds"):
        lines.append(f"  -{key} {ps_quote(str(p[key]))} `")
    for key in ("HostArgs", "HostAfterMap", "GuestArgs", "ExpectHost", "ExpectGuest", "RejectHost", "RejectGuest"):
        if p[key]:
            lines.append(f"  -{key} @({', '.join(ps_quote(x) for x in p[key])}) `")
    lines.append("  -Port 29190")
    lines.append("exit $LASTEXITCODE")
    return "\n".join(lines) + "\n"


def parse_log(text):
    """[(seconds since the machine's first line, line text)]; lines without a time stamp belong to the one before."""
    out, first, last = [], None, 0.0
    for raw in text.splitlines():
        m = STAMP.match(raw)
        if m:
            t = datetime.strptime(m.group(1), "%Y-%m-%d %H:%M:%S").timestamp()
            first = t if first is None else first
            last = t - first
            out.append((last, m.group(2)))
        elif raw.strip():
            out.append((last, raw))
    return out


def evaluate(s, logs):
    """The failed assertions of a scenario, as texts: logs = {"host": log text, "guest": log text}."""
    parsed = {side: parse_log(logs.get(side, "")) for side in SIDES}
    failed = []
    for rule in s.get("expect", []):
        rx = re.compile(rule["log"])
        hits = [t for t, line in parsed[rule["who"]] if rx.search(line)]
        need = rule.get("min", 1)
        if len(hits) < need:
            failed.append(f"{rule['who']}: expected /{rule['log']}/ x{need}, found {len(hits)}")
        elif rule.get("within") is not None and hits[0] > rule["within"]:
            failed.append(f"{rule['who']}: /{rule['log']}/ came after {hits[0]:.0f} s (within {rule['within']})")
    rejects = list(s.get("reject", []))
    if not s.get("allow_link_closed"):
        rejects += [{"who": side, "log": "link closed"} for side in SIDES]
    for rule in rejects:
        rx = re.compile(rule["log"])
        for t, line in parsed[rule["who"]]:
            if rx.search(line):
                failed.append(f"{rule['who']}: must not match /{rule['log']}/ but has \"{line[:100]}\" at {t:.0f} s")
                break
    return failed


def read_logs():
    logs = {}
    for side in SIDES:
        found = glob.glob(os.path.join(LOGS, side, "**", "qconsole.log"), recursive=True)
        logs[side] = open(found[0], encoding="utf-8", errors="replace").read() if found else ""
    return logs


def run_one(s):
    problems = check_scenario(s)
    if problems:
        return {"name": s["name"], "pass": False, "failed": ["scenario file: " + p for p in problems], "seconds": 0}
    script = os.path.join(os.path.dirname(RESULTS), f"{s['name']}.ps1")
    os.makedirs(os.path.dirname(RESULTS), exist_ok=True)
    with open(script, "w", encoding="utf-8") as f:
        f.write(powershell_script(plan(s)))
    started = time.time()
    proc = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script],
                          capture_output=True, text=True, timeout=int(s.get("seconds", 60)) + 180)
    failed = evaluate(s, read_logs())
    if proc.returncode != 0 and not failed:
        failed.append("run-pair.ps1 failed: " + (proc.stdout.strip().splitlines() or ["?"])[-1][:200])
    return {"name": s["name"], "bug": s.get("bug"), "pass": not failed, "failed": failed, "seconds": round(time.time() - started)}


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("list", "run", "plan"))
    ap.add_argument("names", nargs="*")
    ap.add_argument("--all", action="store_true")
    args = ap.parse_args(argv)
    every = scenarios()
    if args.cmd == "list":
        for name, s in every.items():
            print(f"{name:28} {s.get('bug', ''):6} {s.get('text', '')}")
        return 0
    chosen = list(every) if args.all or not args.names else args.names
    unknown = [n for n in chosen if n not in every]
    if unknown:
        print("no such scenario:", ", ".join(unknown), file=sys.stderr)
        return 2
    if args.cmd == "plan":
        for n in chosen:
            print(json.dumps(plan(every[n]), indent=1))
            print(powershell_script(plan(every[n])))
        return 0
    results = [run_one(every[n]) for n in chosen]
    os.makedirs(os.path.dirname(RESULTS), exist_ok=True)
    with open(RESULTS, "w", encoding="utf-8") as f:
        json.dump({"at": datetime.now().isoformat(timespec="seconds"), "results": results}, f, indent=1)
    for r in results:
        print(f"[{'PASS' if r['pass'] else 'FAIL'}] {r['name']:28} {r['seconds']:4} s")
        for line in r["failed"]:
            print("        ", line)
    print(f"{sum(r['pass'] for r in results)}/{len(results)} passed")
    return 0 if all(r["pass"] for r in results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
