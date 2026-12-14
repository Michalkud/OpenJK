#!/usr/bin/env python3
"""Is this computer set up to build Jedi Outcast maps from Sculta? Checks each tool and says what is missing.

  doctor.py [project]

The machine settings file (~/.config/jk2-sculta-maps.json, or $JK2MAP_SETTINGS) looks like:
{
  "base": "<the game's GameData/base folder, holding assets0.pk3 ...>",
  "q3map2": "<q3map2 from NetRadiant-custom: github.com/Garux/netradiant-custom/releases>",
  "sculta": ["npx", "sculta"],
  "game": {
    "exe": "<an OpenJO / OpenJK single-player executable (openjo_sp...)>",
    "basepath": "<the folder holding base/>",
    "test_args": ["+set", "r_mode", "4", "+set", "r_fullscreen", "0"],
    "play_args": ["+set", "r_fullscreen", "1"]
  }
}
"game" is only for check.py game/play. Without a windowless build the test opens a small game window.
"""
import json, os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
SETTINGS = os.environ.get("JK2MAP_SETTINGS", os.path.expanduser("~/.config/jk2-sculta-maps.json"))
problems = []


def check(ok, what, fix):
    print(("ok      " if ok else "MISSING ") + what)
    if not ok:
        problems.append(fix)
    return ok


check(sys.version_info >= (3, 9), f"Python {sys.version.split()[0]} (3.9 or newer)", "use Python 3.9+")
for mod, pip in (("numpy", "numpy"), ("PIL", "pillow")):
    try:
        __import__(mod)
        check(True, f"Python module {mod}", "")
    except ImportError:
        check(False, f"Python module {mod}", f"{sys.executable} -m pip install {pip}")
check(shutil.which("node") is not None, "Node.js (for Sculta)", "install Node.js 18+")
print(("ok      " if shutil.which("ffmpeg") else "note    no ") + "ffmpeg (only for frames from videos)")
if check(os.path.exists(SETTINGS), f"machine settings {SETTINGS}", f"write {SETTINGS} (example in this file's help)"):
    m = json.load(open(SETTINGS))
    base = os.path.expanduser(m.get("base", ""))
    pk3s = [f for f in os.listdir(base) if f.lower().endswith(".pk3")] if os.path.isdir(base) else []
    check(any(f.lower().startswith("assets") for f in pk3s), f"game data: {base} ({len(pk3s)} pk3)",
          "'base' must be Jedi Outcast's GameData/base folder (assets0.pk3 ...)")
    q = os.path.expanduser(m.get("q3map2", ""))
    ok = os.path.isfile(q) and os.access(q, os.X_OK)
    if ok:
        out = subprocess.run([q, "-help"], capture_output=True, text=True).stdout + ""
        ok = "-game" in out or "q3map" in out.lower()
    check(ok, f"q3map2: {q}", "set 'q3map2' to a NetRadiant-custom q3map2 binary (it knows -game jk2)")
    g = m.get("game")
    if g:
        check(os.path.exists(os.path.expanduser(g.get("exe", ""))), f"game for tests: {g.get('exe')}",
              "fix game.exe, or remove 'game' to skip check.py game/play")
    else:
        print("note    no 'game' in the settings: check.py game/play are skipped")
if len(sys.argv) > 1:
    from common import project
    folder, p = project(sys.argv[1])
    tool = json.load(open(SETTINGS)).get("sculta", ["npx", "sculta"]) if os.path.exists(SETTINGS) else ["npx", "sculta"]
    if tool[0] == "npx":
        check(os.path.isdir(os.path.join(folder, "node_modules/sculta-3d")), f"Sculta in {folder}",
              f"cd {folder} && npm i sculta-3d")
    else:
        check(os.path.exists(os.path.expanduser(tool[0])), f"Sculta: {tool[0]}", "fix 'sculta' in the settings")
    check(os.path.exists(os.path.join(folder, "build/density.json")), "texture densities (build/density.json)",
          f"python3 {HERE}/textures.py scan {folder} && python3 {HERE}/textures.py measure {folder}")
print("\nall set" if not problems else "\nto do:\n  " + "\n  ".join(problems))
sys.exit(1 if problems else 0)
