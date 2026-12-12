"""ibidump.py <script> [...]: prints a level script's commands. The decoding lives in tools/bot/ibi.py."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import bspents  # noqa: E402
import ibi  # noqa: E402


def dump(name):
    blocks = ibi.decode(bspents.read_file(f"scripts/{name}.ibi"))
    return "\n".join("  " * b["depth"] + b["cmd"] + " " + " ".join(repr(a) for a in b["args"]) for b in blocks)


if __name__ == "__main__":
    for n in sys.argv[1:]:
        print("=====", n)
        print(dump(n))
