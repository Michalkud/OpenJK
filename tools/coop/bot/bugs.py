#!/usr/bin/env python3
"""Bug records: list them, or mark one fixed.

  bugs.py                          list
  bugs.py show <id>                everything recorded, with the evidence
  bugs.py fixed <id> <commit> <what was wrong and what changed>
  bugs.py status <id> <open|fixing|fixed|not a bug> [note]
"""
import glob
import json
import sys

from common import BUGS_DIR, journal, now, read_json, write_json


def main():
    args = sys.argv[1:]
    if not args:
        for path in sorted(glob.glob(f"{BUGS_DIR}/*.json")):
            bug = read_json(path)
            print(f"{bug['status']:10} {bug['id']:50} seen {bug['seen']}x  {bug['title']}")
        return
    path = f"{BUGS_DIR}/{args[1]}.json"
    bug = read_json(path)
    if not bug:
        raise SystemExit(f"no bug {args[1]}")
    if args[0] == "show":
        print(json.dumps(bug, indent=1))
        return
    if args[0] == "fixed":
        bug.update(status="fixed", fix=f"{args[2]}: {' '.join(args[3:])}", fixedAt=now())
        journal("fix", f"Fixed {bug['id']} in {args[2]}: {' '.join(args[3:])}", bug=bug["id"])
    elif args[0] == "status":
        bug.update(status=args[2], note=" ".join(args[3:]))
        journal("bug", f"{bug['id']} is now '{args[2]}'. {' '.join(args[3:])}", bug=bug["id"])
    write_json(path, bug)


if __name__ == "__main__":
    main()
