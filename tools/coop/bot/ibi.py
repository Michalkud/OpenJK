#!/usr/bin/env python3
"""Decodes ICARUS compiled level scripts (.ibi): the commands that matter for planning a level, everything else
counted, so a script is never mistaken for harmless.

  ibi.py kejim_post/end_conv [more scripts]      prints the commands, indented by block

Format: "IBI\\0", a version float, then blocks: id, member count (int32 each), a flags byte, then members as
type id + size (int32 each) + data. Block ids are 19 + the index in BLOCK_NAMES (the engine's interpreter.h order).
"""
import struct
import sys

BLOCK_NAMES = ("affect sound move rotate wait block_start block_end set loop loopend print use flush run kill remove "
               "camera get random if else rem task do declare free dowait signal waitsignal play tag eof").split()
MEMBER_FLOAT = 6
# member ids that are markers, not values (interpreter.h): TK_VECTOR is followed by 3 floats, ID_GET by a type and a
# variable name, ID_RANDOM by min and max, ID_TAG by a name and a type
VECTOR, GET, RANDOM, TAG = 14, 36, 37, 49
OPERATORS = {15: ">", 16: "<", 17: "==", 18: "!="}      # TK_GREATER_THAN, TK_LESS_THAN, TK_EQUALS, TK_NOT ("not equal")
FLIP = {">": "<", "<": ">", "==": "==", "!=": "!=", ">=": "<=", "<=": ">="}
NEGATE = {">": "<=", "<": ">=", "==": "!=", "!=": "==", ">=": "<", "<=": ">"}
OPENS = {"affect", "loop", "if", "else", "task"}      # each runs until its block_end
CLOSES = {"block_end", "loopend"}


def _member(mid, raw):
    if mid == MEMBER_FLOAT and len(raw) == 4:
        return struct.unpack("<f", raw)[0]
    if len(raw) == 12 and not raw.endswith(b"\0"):
        return list(struct.unpack("<fff", raw))
    return raw.split(b"\0")[0].decode("latin-1")


def decode(data):
    """[{"cmd", "args", "ids", "depth"}] in file order; ids are the members' type ids (markers such as a get or a
    vector start show only there)."""
    if data[:4] != b"IBI\0":
        raise ValueError("not an ICARUS script (no IBI header)")
    try:
        return _decode(data)
    except struct.error as error:
        raise ValueError(f"truncated ICARUS script: {error}") from None


def _decode(data):
    pos, depth, out = 8, 0, []
    while pos + 9 <= len(data):
        bid, count, _flags = struct.unpack_from("<iiB", data, pos)
        pos += 9
        args, ids = [], []
        for _ in range(count):
            mid, size = struct.unpack_from("<ii", data, pos)
            pos += 8
            if size < 0 or pos + size > len(data):
                raise ValueError(f"truncated ICARUS script: a value runs past the end at byte {pos}")
            args.append(_member(mid, data[pos:pos + size]))
            ids.append(mid)
            pos += size
        index = bid - 19
        cmd = BLOCK_NAMES[index] if 0 <= index < len(BLOCK_NAMES) else str(bid)
        if cmd in CLOSES:
            depth = max(depth - 1, 0)
        out.append({"cmd": cmd, "args": args, "ids": ids, "depth": depth})
        if cmd in OPENS:
            depth += 1
    return out


def _strings(args):
    return [a for a in args if isinstance(a, str)]


def _operand(ids, args, i):
    """One value starting at member i: ({"var": name} for a get, else a constant or a description), next index."""
    mid = ids[i]
    if mid == GET and i + 2 < len(args):
        return {"var": args[i + 2]}, i + 3
    if mid == RANDOM and i + 2 < len(args):
        return f"random({_text(args[i + 1])}, {_text(args[i + 2])})", i + 3
    if mid == TAG and i + 2 < len(args):
        return f"tag:{args[i + 1]}", i + 3
    if mid == VECTOR and i + 3 < len(args):
        return [float(a) for a in args[i + 1:i + 4]], i + 4
    return args[i], i + 1


def _text(value):
    if isinstance(value, dict):
        return f"$get({value['var']})"
    if isinstance(value, float):
        return f"{value:g}"
    return str(value)


def condition(block):
    """An if block as {"var", "op", "value"} when it compares a script variable with a constant (the variable put on
    the left), else {"expr": [left, op, right]} in words."""
    ids, args = block.get("ids") or [], block["args"]
    at = next((i for i, mid in enumerate(ids) if mid in OPERATORS), None)
    if at is None or at == 0 or at + 1 >= len(args):
        return {"expr": [_text(a) for a in args]}
    left, _ = _operand(ids, args, 0)
    right, _ = _operand(ids, args, at + 1)
    op = OPERATORS[ids[at]]
    if isinstance(right, dict) and not isinstance(left, dict):
        left, right, op = right, left, FLIP[op]
    if isinstance(left, dict) and not isinstance(right, dict):
        return {"var": left["var"], "op": op, "value": right}
    return {"expr": [_text(left), op, _text(right)]}


def negate(cond):
    if "var" in cond:
        return dict(cond, op=NEGATE[cond["op"]])
    return {"not": cond}


def summary(blocks):
    s = {"uses": [], "kills": [], "removes": [], "sets": [], "runs": [], "affects": [], "signals": [],
         "waitsignals": [], "camera": False, "other": 0,
         "acts": [],            # [who, command, name, value, when]: who is the affect target around it (None at the
                                # top); value is a set's value or a move's time (else None); when is the list of if
                                # conditions around it, outermost first
         "attaches": [],        # scripts a `set SET_*SCRIPT` hands to an entity: they run later, so they are followed
         "reads": [],           # every if condition, in order
         "declares": []}        # script variables declared here
    plain = {"use": "uses", "kill": "kills", "remove": "removes", "run": "runs", "affect": "affects",
             "signal": "signals", "waitsignal": "waitsignals"}
    structure = {"block_start", "block_end", "loop", "loopend", "if", "else", "wait", "task", "do", "dowait",
                 "declare", "free", "rem", "eof", "flush", "print"}
    who = []                    # (depth the affect opened at, its target)
    when = []                   # (depth the if or else opened at, its condition)
    last_if = {}                # depth: the condition of the last if there, which an else there turns around
    for b in blocks:
        cmd, names = b["cmd"], _strings(b["args"])
        while who and b["depth"] <= who[-1][0]:
            who.pop()
        while when and b["depth"] <= when[-1][0]:
            when.pop()
        target = who[-1][1] if who else None
        conds = [c for _, c in when]
        if cmd in ("use", "kill", "remove") and names:
            s["acts"].append([target, cmd, names[0], None, conds])
        elif cmd == "set" and len(names) >= 2:
            s["acts"].append([target, "set", names[0], names[1], conds])
            if names[0].upper().endswith("SCRIPT") and names[1] and names[1].lower() != "null":   # NULL clears it
                s["attaches"].append(names[1])
        elif cmd in ("move", "rotate") and b["args"]:
            ids = b.get("ids") or []
            where, after = _operand(ids, b["args"], 0) if ids else (b["args"][0], 1)
            time_ = next((a for a in reversed(b["args"][after:]) if isinstance(a, float)), None)
            s["acts"].append([target, cmd, where, time_, conds])
        if cmd == "affect" and names:
            who.append((b["depth"], names[0]))
        elif cmd == "if":
            cond = condition(b)
            s["reads"].append(cond)
            last_if[b["depth"]] = cond
            when.append((b["depth"], cond))
        elif cmd == "else" and b["depth"] in last_if:
            when.append((b["depth"], negate(last_if[b["depth"]])))
        elif cmd == "declare" and names:
            s["declares"].append(names[-1])
        if cmd in plain and names:
            s[plain[cmd]].append(names[0])
        elif cmd == "set" and len(names) >= 2:
            s["sets"].append(names[:2])
        elif cmd == "camera":
            s["camera"] = True
        elif cmd not in structure:
            s["other"] += 1
    return s


if __name__ == "__main__":
    sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
    import bspents
    for name in sys.argv[1:]:
        print("=====", name)
        for b in decode(bspents.read_file(f"scripts/{name}.ibi")):
            print("  " * b["depth"] + b["cmd"], " ".join(repr(a) for a in b["args"]))
