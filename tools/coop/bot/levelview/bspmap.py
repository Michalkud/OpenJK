#!/usr/bin/env python3
"""Reads a Jedi Outcast level (RBSP v1) into one mesh file for the level-view renderer.

  bspmap.py kejim_post [out.npz]

Writes per-triangle-corner arrays: pos (N,3), uv (N,2) texture coords, luv (N,2) lightmap atlas coords,
col (N,3) vertex light 0..1, mat (N/3,) material index; plus the lightmap atlas (H,W,3 uint8) and the
material list (shader name, image path in the pk3s or "", flags). Layouts follow code/qcommon/qfiles.h.
"""
import json
import os
import re
import struct
import sys
import zipfile
import glob

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))   # bspents

import os as _os
_ROOT = _os.environ.get("JEDI_COOP_ROOT", _os.path.expanduser("~/jedi-coop"))
BASE = _ROOT + "/xhn11-run/base"
SURF_SKY, SURF_NODRAW = 0x2000, 0x200000
MST_PLANAR, MST_PATCH, MST_TRIANGLE_SOUP = 1, 2, 3
LM = 128                     # lightmap page size
VERT = np.dtype([("xyz", "<f4", 3), ("st", "<f4", 2), ("lm", "<f4", (4, 2)), ("n", "<f4", 3), ("c", "u1", (4, 4))])
SURF = np.dtype([("shader", "<i4"), ("fog", "<i4"), ("type", "<i4"), ("fv", "<i4"), ("nv", "<i4"),
                 ("fi", "<i4"), ("ni", "<i4"), ("lmstyles", "u1", 4), ("vstyles", "u1", 4), ("lmnum", "<i4", 4),
                 ("lmx", "<i4", 4), ("lmy", "<i4", 4), ("lmw", "<i4"), ("lmh", "<i4"), ("lmorg", "<f4", 3),
                 ("lmvecs", "<f4", (3, 3)), ("pw", "<i4"), ("ph", "<i4")])
assert VERT.itemsize == 80 and SURF.itemsize == 148


class Pk3:
    """Every file in the assets pk3s, later paks winning (the game's order)."""

    def __init__(self):
        self.where = {}
        for pk3 in sorted(glob.glob(f"{BASE}/assets*.pk3")):
            z = zipfile.ZipFile(pk3)
            for n in z.namelist():
                self.where[n.lower()] = (z, n)

    def read(self, name):
        z, n = self.where[name.lower()]
        return z.read(n)

    def has(self, name):
        return name.lower() in self.where


def shader_images(pk3):
    """shader name -> (image path or "", 'sky'/'nodraw'/'alpha'/'add' flags) from scripts/*.shader."""
    out = {}
    for name in [n for n in pk3.where if n.startswith("scripts/") and n.endswith(".shader")]:
        text = re.sub(r"//[^\n]*", "", pk3.read(name).decode("latin-1"))
        pos, toks = 0, re.findall(r"\{|\}|[^\s{}]+", text)
        while pos < len(toks):
            sname = toks[pos].lower(); pos += 1
            if pos >= len(toks) or toks[pos] != "{":
                continue
            depth, stage, image, flags, editor = 0, [], None, set(), None
            while pos < len(toks):
                t = toks[pos]; pos += 1
                if t == "{":
                    depth += 1; stage = []
                elif t == "}":
                    depth -= 1
                    if depth == 1:
                        st = " ".join(stage).lower()
                        m = re.search(r"\b(?:map|clampmap|animmap\s+\S+)\s+(\S+)", st)
                        if m and image is None and not m.group(1).startswith("$"):
                            image = m.group(1)
                            if "alphafunc" in st:
                                flags.add("alpha")
                            if re.search(r"blendfunc\s+(add|gl_one\s+gl_one)", st):
                                flags.add("add")
                    if depth == 0:
                        break
                elif depth == 2:
                    stage.append(t)
                else:
                    lt = t.lower()
                    if lt == "surfaceparm" and pos < len(toks):
                        p = toks[pos].lower()
                        if p in ("sky", "nodraw"):
                            flags.add(p)
                        if p == "trans":
                            flags.add("trans")
                    if lt == "qer_editorimage" and pos < len(toks):
                        editor = toks[pos]
            out.setdefault(sname, (image or editor or "", flags))
    return out


def find_image(pk3, path):
    """The file the game would load for an image path (it tries .tga then .jpg whatever the extension)."""
    if not path:
        return ""
    stem = re.sub(r"\.(tga|jpg|png)$", "", path.lower())
    for ext in (".tga", ".jpg", ".png"):
        if pk3.has(stem + ext):
            return stem + ext
    return ""


def tessellate(ctrl, pw, ph, steps=6):
    """Biquadratic Bezier patch grid (pw x ph control points, odd) -> vertex grid and triangle indices."""
    rows = []
    t = np.linspace(0, 1, steps + 1)
    b = np.stack([(1 - t) ** 2, 2 * t * (1 - t), t ** 2], 1)        # (steps+1, 3)
    grid = ctrl.reshape(ph, pw, -1)
    out_v, out_i, base = [], [], 0
    for py in range(0, ph - 1, 2):
        for px in range(0, pw - 1, 2):
            c = grid[py:py + 3, px:px + 3]                            # (3,3,F)
            v = np.einsum("ia,jb,abf->ijf", b, b, c).reshape(-1, c.shape[-1])
            n = steps + 1
            for i in range(steps):
                for j in range(steps):
                    a = base + i * n + j
                    out_i += [a, a + n, a + 1, a + 1, a + n, a + n + 1]
            out_v.append(v); base += n * n
    return np.concatenate(out_v), np.array(out_i, np.int64)



def md3_frame0(data):
    """MD3 (IDP3 v15) frame 0: [(shader, xyz (n,3), st (n,2), normals (n,3), tris (m,3))] per surface."""
    assert data[:4] == b"IDP3", data[:4]
    n_surf, = struct.unpack_from("<i", data, 84); ofs, = struct.unpack_from("<i", data, 100)
    out = []
    for _ in range(n_surf):
        nf, nsh, nv, nt, o_tri, o_sh, o_st, o_xyz, o_end = struct.unpack_from("<9i", data, ofs + 72)
        shader = data[ofs + o_sh:ofs + o_sh + 64].split(b"\0")[0].decode("latin-1").lower()
        tris = np.frombuffer(data, "<i4", nt * 3, ofs + o_tri).reshape(-1, 3)
        st = np.frombuffer(data, "<f4", nv * 2, ofs + o_st).reshape(-1, 2)
        xn = np.frombuffer(data, "<i2", nv * 4, ofs + o_xyz).reshape(-1, 4)
        xyz = xn[:, :3].astype(np.float32) / 64
        lat = ((xn[:, 3] >> 8) & 255) * 2 * np.pi / 255; lng = (xn[:, 3] & 255) * 2 * np.pi / 255
        nrm = np.stack([np.cos(lat) * np.sin(lng), np.sin(lat) * np.sin(lng), np.cos(lng)], 1)
        out.append((shader, xyz, st, nrm, tris))
        ofs += o_end
    return out


def angles_axis(pitch, yaw, roll):
    """Q3 AnglesToAxis as a matrix whose columns are forward, left, up (model x, y, z in the world)."""
    p, y, r = np.radians([pitch, yaw, roll])
    sp, cp, sy, cy, sr, cr = np.sin(p), np.cos(p), np.sin(y), np.cos(y), np.sin(r), np.cos(r)
    fwd = [cp * cy, cp * sy, -sp]
    right = [-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp]
    up = [cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp]
    return np.array([fwd, [-v for v in right], up]).T


class LightGrid:
    """The level's light grid (what lights models in game): colour at a point, 0..1, overbright-shifted."""

    def __init__(self, data, lump, ents):
        mins = np.frombuffer(lump(7), "<f4", 6).reshape(2, 3)          # model 0 = the world's bounds
        size = np.array([64.0, 64.0, 128.0])
        ws = next((e for e in ents if e.get("classname") == "worldspawn"), {})
        if ws.get("gridsize"):
            size = np.array([float(v) for v in ws["gridsize"].split()])
        self.size, self.origin = size, size * np.ceil(mins[0] / size)
        self.bounds = ((size * np.floor(mins[1] / size) - self.origin) / size + 1).astype(int)
        self.grid = np.frombuffer(lump(15), "u1").reshape(-1, 30)
        self.array = np.frombuffer(lump(17), "<u2")

    def light(self, at):
        if not len(self.grid) or len(self.array) != np.prod(self.bounds):
            return np.array([0.8, 0.8, 0.8])
        c = np.clip(np.round((np.asarray(at) - self.origin) / self.size).astype(int), 0, self.bounds - 1)
        g = self.grid[self.array[c[0] + c[1] * self.bounds[0] + c[2] * self.bounds[0] * self.bounds[1]]]
        col = (g[0:3].astype(float) + 0.6 * g[12:15]) * 2 / 255
        return np.clip(col / max(1.0, col.max()), 0.12, 1)


def entity_props(pk3, ents):
    """The md3 models the game spawns from misc_model_* entities (plain misc_model is baked into the level)."""
    cache = {}
    for e in ents:
        model = e.get("model", "")
        if not e.get("classname", "").startswith("misc_model_") or not model.lower().endswith(".md3"):
            continue
        if model not in cache:
            try:
                cache[model] = md3_frame0(pk3.read(model))
            except Exception:                                          # noqa: BLE001 - a missing model is skipped
                cache[model] = None
        if not cache[model]:
            continue
        ang = [float(v) for v in e["angles"].split()] if e.get("angles") else [0, float(e.get("angle", 0) or 0), 0]
        scale = float(e.get("modelscale", 1) or 1)
        origin = np.array([float(v) for v in e.get("origin", "0 0 0").split()])
        yield origin, angles_axis(*ang) * scale, cache[model]

def load(mapname):
    pk3 = Pk3()
    data = pk3.read(f"maps/{mapname}.bsp")
    assert data[:4] == b"RBSP", data[:4]
    lump = lambda i: data[struct.unpack_from("<i", data, 8 + 8 * i)[0]:][:struct.unpack_from("<i", data, 12 + 8 * i)[0]]
    shaders = [(lump(1)[o:o + 64].split(b"\0")[0].decode("latin-1").lower(), *struct.unpack_from("<ii", lump(1), o + 64))
               for o in range(0, len(lump(1)), 72)]
    verts = np.frombuffer(lump(10), VERT)
    idx = np.frombuffer(lump(11), "<i4")
    surfs = np.frombuffer(lump(13), SURF)
    pages = np.frombuffer(lump(14), "u1").reshape(-1, LM, LM, 3)

    scripts = shader_images(pk3)
    mats, mat_of = [], {}
    name_mat = {}
    for si, (name, sflags, _) in enumerate(shaders):
        img, flags = scripts.get(name, ("", set()))
        flags = set(flags)
        if sflags & SURF_SKY:
            flags.add("sky")
        if sflags & SURF_NODRAW:
            flags.add("nodraw")
        if name.startswith("textures/system/") or name in ("noshader", "flareshader"):
            flags.add("nodraw")
        image = find_image(pk3, name) or find_image(pk3, img)
        mat_of[si] = len(mats)
        name_mat.setdefault(name, len(mats))
        mats.append({"shader": name, "image": image, "flags": sorted(flags)})

    # lightmap atlas: pages in a square grid; light shifted like r_mapOverBrightBits 2 / overbrightBits 1
    white = len(pages)                                   # an extra all-white page for vertex-lit surfaces
    cols = int(np.ceil(np.sqrt(white + 1)))
    rows = int(np.ceil((white + 1) / cols))
    atlas = np.zeros((rows * LM, cols * LM, 3), np.uint8)
    for k, p in enumerate(pages):
        r, c = divmod(k, cols)
        sh = p.astype(np.int32) << 1
        mx = sh.max(-1, keepdims=True)
        sh = np.where(mx > 255, sh * 255 // np.maximum(mx, 1), sh)
        atlas[r * LM:(r + 1) * LM, c * LM:(c + 1) * LM] = sh.astype(np.uint8)
    r, c = divmod(white, cols)
    atlas[r * LM:(r + 1) * LM, c * LM:(c + 1) * LM] = 255

    P, UV, LUV, COL, MAT = [], [], [], [], []
    for s in surfs:
        m = mats[mat_of[s["shader"]]]
        if {"sky", "nodraw"} & set(m["flags"]) or s["type"] not in (MST_PLANAR, MST_PATCH, MST_TRIANGLE_SOUP):
            continue
        v = verts[s["fv"]:s["fv"] + s["nv"]]
        feat = np.concatenate([v["xyz"], v["st"], v["lm"][:, 0], v["c"][:, 0, :3].astype(np.float32) / 255, v["n"]], 1)
        if s["type"] == MST_PATCH:
            feat, tri = tessellate(feat, s["pw"], s["ph"])
        else:
            tri = idx[s["fi"]:s["fi"] + s["ni"]]
        f = feat[tri].reshape(-1, 3, feat.shape[1])
        # face each triangle the way the level's vertex normals point (counter-clockwise from the front)
        geo = np.cross(f[:, 1, :3] - f[:, 0, :3], f[:, 2, :3] - f[:, 0, :3])
        flip = (geo * f[:, :, 10:13].sum(1)).sum(1) < 0
        f[flip] = f[flip][:, [0, 2, 1]]
        f = f.reshape(-1, feat.shape[1])
        # light = lightmap(luv) * col: lightmapped surfaces get col 1, vertex-lit ones the white page
        lmn = s["lmnum"][0]
        r, c = divmod(lmn if lmn >= 0 else white, cols)
        lu, lv = (f[:, 5], f[:, 6]) if lmn >= 0 else (np.full(len(f), 0.5), np.full(len(f), 0.5))
        luv = np.stack([(c + lu) / cols, (r + lv) / rows], 1)      # from the atlas's top-left
        P.append(f[:, 0:3]); UV.append(f[:, 3:5]); LUV.append(luv)
        col = np.ones((len(f), 3), np.float32)
        if lmn < 0:
            sh = f[:, 7:10] * 2
            col = sh / np.maximum(1, sh.max(1, keepdims=True))
        COL.append(col); MAT.append(np.full(len(f) // 3, mat_of[s["shader"]], np.int32))
    # props: misc_model_* md3s, lit from the light grid (vertex light on the white lightmap page)
    import bspents
    ents = bspents.entities(mapname)
    grid = LightGrid(data, lump, ents)
    r, c = divmod(white, cols)
    for origin, axis, surfaces in entity_props(pk3, ents):
        col = grid.light(origin + [0, 0, 24])
        for shader, xyz, st, nrm, tris in surfaces:
            if shader not in name_mat:
                img, flags = scripts.get(shader, ("", set()))
                name_mat[shader] = len(mats)
                mats.append({"shader": shader, "image": find_image(pk3, shader) or find_image(pk3, img),
                             "flags": sorted(set(flags) - {"nodraw"})})
            if "sky" in mats[name_mat[shader]]["flags"]:
                continue
            w = xyz @ axis.T + origin; wn = nrm @ axis.T
            tri = tris.copy()
            geo = np.cross(w[tri[:, 1]] - w[tri[:, 0]], w[tri[:, 2]] - w[tri[:, 0]])
            flip = (geo * wn[tri].sum(1)).sum(1) < 0
            tri[flip] = tri[flip][:, [0, 2, 1]]
            k = tri.ravel()
            P.append(w[k]); UV.append(st[k])
            LUV.append(np.tile([(c + 0.5) / cols, (r + 0.5) / rows], (len(k), 1)))
            COL.append(np.tile(col, (len(k), 1))); MAT.append(np.full(len(tri), name_mat[shader], np.int32))
    return {"pos": np.concatenate(P).astype(np.float32), "uv": np.concatenate(UV).astype(np.float32),
            "luv": np.concatenate(LUV).astype(np.float32), "col": np.concatenate(COL).astype(np.float32),
            "mat": np.concatenate(MAT), "atlas": atlas}, mats, pk3


def export(mapname, out_dir):
    """Mesh npz, lightmap atlas png, material json and the material images (as png) into out_dir."""
    from PIL import Image
    import io
    mesh, mats, pk3 = load(mapname)
    os.makedirs(f"{out_dir}/tex", exist_ok=True)
    used = sorted(set(mesh["mat"].tolist()))
    for mi in used:
        m = mats[mi]
        m["file"] = ""
        if m["image"]:
            try:
                im = Image.open(io.BytesIO(pk3.read(m["image"])))
                m["file"] = f"tex/{mi}.png"
                m["hasAlpha"] = im.mode in ("RGBA", "LA", "P")
                im.convert("RGBA").save(f"{out_dir}/{m['file']}")
            except Exception as e:                                     # noqa: BLE001 - a bad image is a flat colour
                m["error"] = str(e)
    Image.fromarray(mesh.pop("atlas")).save(f"{out_dir}/lightmap.png")
    np.savez_compressed(f"{out_dir}/mesh.npz", **mesh)
    with open(f"{out_dir}/materials.json", "w") as f:
        json.dump({"materials": mats, "used": used}, f)
    p = mesh["pos"]
    return {"triangles": len(p) // 3, "materials": len(used), "min": p.min(0).tolist(), "max": p.max(0).tolist()}


if __name__ == "__main__":
    name = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else f"{_ROOT}/bot-state/levelviews/{name}/src"
    print(json.dumps(export(name, out)))
