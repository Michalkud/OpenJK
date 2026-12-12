#!/usr/bin/env python3
"""A stand-in for `claude` in reciperunner.py's tests: spends nothing. The review (--model claude-fable-*) prints
FAKE_VERDICT (default: VERDICT: merge); the Opus call writes FAKE_ANSWER (JSON) as answer.json in its directory."""
import json
import os
import sys

args = " ".join(sys.argv[1:])
if "claude-fable" in args:
    text = "No findings.\n" + os.environ.get("FAKE_VERDICT", "VERDICT: merge")
else:
    with open("answer.json", "w") as f:
        f.write(os.environ.get("FAKE_ANSWER", "{}"))
    text = "Wrote answer.json (fake)."
print(json.dumps({"type": "result", "subtype": "success", "is_error": False, "result": text, "total_cost_usd": 0,
                  "num_turns": 1, "duration_ms": 5, "usage": {"input_tokens": 0, "output_tokens": 0}}))
