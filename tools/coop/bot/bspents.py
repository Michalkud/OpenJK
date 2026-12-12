#!/usr/bin/env python3
"""Prints a map's entity lump (every entity's keys as the mapper wrote them) as JSON lines.

  bspents.py kejim_post [classname-or-text-filter]
"""
import glob
import json
import re
import struct
import sys
import zipfile

import os as _os
_ROOT = _os.environ.get("JEDI_COOP_ROOT", _os.path.expanduser("~/jedi-coop"))
BASE = _ROOT + "/xhn11-run/base"


def read_file(name):
    for pk3 in sorted(glob.glob(f"{BASE}/assets*.pk3"), reverse=True):
        with zipfile.ZipFile(pk3) as z:
            lower = {n.lower(): n for n in z.namelist()}
            if name.lower() in lower:
                return z.read(lower[name.lower()])
    raise SystemExit(f"{name} is in no assets pk3")


def entities(map_name):
    data = read_file(f"maps/{map_name}.bsp")
    offset, length = struct.unpack_from("<ii", data, 8)     # lump 0 right after ident + version
    text = data[offset:offset + length].split(b"\0")[0].decode("latin-1")
    out = []
    for block in re.findall(r"\{([^{}]*)\}", text):
        out.append(dict(re.findall(r'"([^"]*)"\s+"([^"]*)"', block)))
    return out


if __name__ == "__main__":
    needle = sys.argv[2].lower() if len(sys.argv) > 2 else ""
    for index, ent in enumerate(entities(sys.argv[1])):
        line = json.dumps({"i": index, **ent})
        if needle in line.lower():
            print(line)
