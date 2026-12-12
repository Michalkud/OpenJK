#!/usr/bin/env python3
"""Counts the bots' stuck events by what held them, in run folders' host.log and guest.log.

  stuckstats.py <run-folder> [...]      prints {"door": n, "wall": n, "ledge": n, "low ceiling": n, "gap": n, "client": n,
                                         "nothing seen": n, "other": n, "total": n}
"""
import json
import os
import re
import sys

STUCK = re.compile(r"stuck at .* in the way: (.*?)\)?\s*$")     # older builds cut long lines short
CLIENTS = ("player", "npc")


def kind(blocker):
    blocker = blocker.strip()
    if blocker.startswith("func_door") or "(door " in blocker:
        return "door"
    if blocker.startswith("a wall"):
        return "wall"
    for words, key in (("a ledge", "ledge"), ("a low ceiling", "low ceiling"), ("a gap", "gap")):
        if blocker.startswith(words):
            return key
    if blocker.startswith("nothing seen"):
        return "nothing seen"
    if blocker.split(" ")[0].lower() in CLIENTS:
        return "client"
    return "other"


KEYS = ("door", "wall", "ledge", "low ceiling", "gap", "client", "nothing seen", "other", "total")


def count_stucks(lines):
    out = dict.fromkeys(KEYS, 0)
    for line in lines:
        match = STUCK.search(line)
        if match:
            out[kind(match.group(1))] += 1
            out["total"] += 1
    return out


def main():
    total = dict.fromkeys(KEYS, 0)
    for folder in sys.argv[1:]:
        for name in ("host.log", "guest.log"):
            path = os.path.join(folder, name)
            if os.path.exists(path):
                with open(path, errors="replace") as f:
                    for key, value in count_stucks(f).items():
                        total[key] += value
    print(json.dumps(total))


if __name__ == "__main__":
    main()
