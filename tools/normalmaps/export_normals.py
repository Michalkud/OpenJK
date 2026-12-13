"""Copy CHORD's normal maps next to the game's textures as <texture>_n.png.

usage: python export_normals.py <CHORD out dir> <game base dir>
e.g.   python export_normals.py out/kejim C:/jk/install/JediOutcast/base

<CHORD out dir>/textures__kejim__barrel/normal.png -> <base>/textures/kejim/barrel_n.png
(extract_jo.py turned the texture path into the stem with '/' -> '__').
The maps are as CHORD writes them: tangent space, DirectX convention
(R = +X right, G = +Y down, B = +Z out of the surface).
"""
import os, shutil, sys

src, base = sys.argv[1], sys.argv[2]
n = 0
for stem in sorted(os.listdir(src)):
    normal = os.path.join(src, stem, "normal.png")
    if not os.path.isfile(normal):
        continue
    dst = os.path.join(base, *stem.split("__")) + "_n.png"
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copyfile(normal, dst)
    n += 1
print(f"{n} normal maps -> {base}")
