#!/usr/bin/env python3
"""Copies the Vulkan build's normal maps (<texture>_n beside each texture) for the textures the cockpit uses."""
import glob, json, os, re, shutil
ROOT = os.path.expanduser("~/jedi-coop")
BASE = ROOT + "/vk-run/home/base"
have = {os.path.relpath(p, BASE).rsplit("_n.", 1)[0].lower(): p for p in glob.glob(BASE + "/textures/**/*_n.*", recursive=True)}
tids = [l.split(",")[1] for l in open("build/textures.csv").read().splitlines()[1:]]
os.makedirs("tex/normals", exist_ok=True)
table = {}
for tid in tids:
    if not tid.startswith("jk2:"):
        continue
    stem = re.sub(r"[^a-z0-9]+", "_", tid.lower())
    for url in (f"tex/{stem}.png", f"tex/{stem}_full.png"):
        src = have.get(os.path.splitext(tid[4:])[0])
        if src and os.path.exists(url):
            dst = "tex/normals/" + stem + os.path.splitext(src)[1]
            shutil.copyfile(src, dst)
            table[url] = dst
json.dump(table, open("tex/normals.json", "w"))
print(len(table), "textures have a Vulkan normal map;", len(set(table.values())), "files copied")
