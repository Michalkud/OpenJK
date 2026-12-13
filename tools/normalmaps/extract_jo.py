"""Extract Jedi Outcast textures from the pk3 archives to RGB PNG for CHORD.

usage: python extract_jo.py <base dir with assets*.pk3> <out dir> <prefix> [<prefix> ...]
e.g.   python extract_jo.py C:/jk/install/JediOutcast/base in textures/kejim/

Later pk3 files override earlier ones, like the game. The output name keeps the
folder path ('/' -> '__') so that equal stems in different folders do not
collide in CHORD's output (it names each result folder by the file stem).
"""
import glob, io, os, sys, zipfile
from PIL import Image

base, out, prefixes = sys.argv[1], sys.argv[2], [p.lower() for p in sys.argv[3:]]
found = {}
for pk3 in sorted(glob.glob(os.path.join(base, "*.pk3"))):
    z = zipfile.ZipFile(pk3)
    for n in z.namelist():
        nl = n.lower()
        if nl.endswith((".jpg", ".tga", ".png")) and any(nl.startswith(p) for p in prefixes):
            found[os.path.splitext(nl)[0]] = (z, n)  # last pk3 wins

os.makedirs(out, exist_ok=True)
for key, (z, n) in sorted(found.items()):
    if "__" in key:
        sys.exit(f"'__' in {n}: export_normals.py could not map the name back")
    img = Image.open(io.BytesIO(z.read(n))).convert("RGB")
    img.save(os.path.join(out, key.replace("/", "__") + ".png"))
print(f"{len(found)} textures -> {out}")
