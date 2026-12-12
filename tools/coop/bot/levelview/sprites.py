#!/usr/bin/env python3.11
"""Prerendered isometric character sprites for the level views (same camera as render.py).

  python3.11 sprites.py kyle jan stormtrooper      # NPC type names (npcs.cfg), case-insensitive
  python3.11 sprites.py --levels                   # every NPC type the SP levels can spawn
  options: --out DIR (default bot-state/sprites)  --ppu 2.0  --keep (keep the temp dir)

Reads the Ghoul2 mesh (.glm), its skin and the skeleton/animations (.gla) straight from the game's pk3s,
poses the mesh on the CPU the way rd-vanilla/tr_ghoul2.cpp does (final bone = parent final x the frame's
uncompressed bone; vertex = sum of weight x final bone x vertex; no extra base-pose multiply), lays every
(animation, direction, frame) cell out on one camera-aligned grid and lets Blender (sprite_render.py)
render the whole sheet in one go with render.py's camera: orthographic, azimuth 45, elevation 50,
Eevee, emission-only, film_transparent, Standard view, exposure 1.2.

Writes, per rendered type, <out>/<type>/sheet.webp (RGBA) and meta.json:
  {"type", "model", "skin", "ppu", "cell": [w, h],
   "anchor": [x, y]          pixel in a cell (from the cell's top-left corner) where the floor under the model is,
   "anchor_origin": [x, y]   where the entity origin is (game origins sit 24 units above the floor),
   "dirs": 8, "anims": {"idle"|"run"|"attack"|"dead": {"row", "frames", "fps", "anim"}}, "scale", "sheet", "size"}
  An animation's direction k (facing game yaw k*45 degrees) is sheet row "row" + k; frame i is column i.
  fps is the playback rate for the sampled frames (dead is one frame, fps 0).
and <out>/index.json: {type: "<type>/meta.json", "aliases": {npc type: rendered type with the same look}}. NPC type names are lowercase, as the game stores them.
"""
import glob
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zipfile

import numpy as np

import os as _os
_ROOT = _os.environ.get("JEDI_COOP_ROOT", _os.path.expanduser("~/jedi-coop"))
BASE = _ROOT + "/xhn11-run/base"
OUT = _ROOT + "/bot-state/sprites"
HERE = os.path.dirname(os.path.abspath(__file__))
AZIMUTH, ELEVATION = math.radians(45), math.radians(50)
FLOOR_BELOW_ORIGIN = 24.0          # the entity origin sits 24 units above the floor (player mins z = -24)
G2SURFACEFLAG_OFF = 0x2

# ---------------------------------------------------------------- pk3 access


class Paks:
    """Case-insensitive file lookup over assets*.pk3 + the other pk3s; later paks (by name) win."""

    def __init__(self, base=BASE):
        self.index = {}
        for pk3 in sorted(glob.glob(f"{base}/*.pk3")):
            z = zipfile.ZipFile(pk3)
            for n in z.namelist():
                self.index[n.lower()] = (z, n)

    def has(self, name):
        return name.lower() in self.index

    def read(self, name):
        z, n = self.index[name.lower()]
        return z.read(n)

    def text(self, name):
        return self.read(name).decode("latin-1")

    def glob(self, pattern):
        rx = re.compile(pattern)
        return sorted(n for n in self.index if rx.fullmatch(n))

# ---------------------------------------------------------------- text formats (pure python, unit tested)


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def tokens(text):
    return re.findall(r'"[^"]*"|[{}]|[^\s{}"]+', strip_comments(text))


def parse_npcs(text):
    """npcs.cfg -> {lowercase npc name: {lowercase key: value}} (later definitions win)."""
    out, toks, i = {}, tokens(text), 0
    while i < len(toks):
        name = toks[i]
        if i + 1 < len(toks) and toks[i + 1] == "{":
            i += 2
            block, line = {}, []
            while i < len(toks) and toks[i] != "}":
                if toks[i] == "{":          # nested blocks don't occur in npcs.cfg; skip defensively
                    depth = 1; i += 1
                    while i < len(toks) and depth:
                        depth += {"{": 1, "}": -1}.get(toks[i], 0); i += 1
                    continue
                line.append(toks[i]); i += 1
            i += 1
            # key/value pairs: a key is followed by exactly one value (quoted values hold spaces)
            for k in range(0, len(line) - 1, 2):
                block[line[k].lower()] = line[k + 1].strip('"')
            out[name.lower()] = block
        else:
            i += 1
    return out


def parse_skin(text):
    """model_*.skin -> {surface name: shader path}."""
    out = {}
    for line in text.replace("\r", "").split("\n"):
        line = line.strip()
        if "," in line and not line.startswith("//"):
            surf, shader = line.split(",", 1)
            out[surf.strip()] = shader.strip().strip('"')
    return out


def parse_animcfg(text):
    """animation.cfg -> {ANIM_NAME: (first_frame, count, loop_frame, fps)}."""
    out = {}
    for line in strip_comments(text).split("\n"):
        parts = line.split()
        if len(parts) >= 5 and re.fullmatch(r"-?\d+", parts[1]):
            out[parts[0].upper()] = (int(parts[1]), int(parts[2]), int(parts[3]), float(parts[4]))
    return out


def parse_shaders(text):
    """*.shader -> {lowercase shader name: {"map": image path or None, "mode": opaque|alpha|blend|add}}.

    The image is the first stage's map that isn't $lightmap; mode comes from that stage's blend/alpha test."""
    out, toks, i = {}, tokens(text), 0
    while i < len(toks):
        name = toks[i]
        if i + 1 < len(toks) and toks[i + 1] == "{":
            i += 2
            stage, stages, depth = None, [], 1
            while i < len(toks) and depth:
                t = toks[i]
                if t == "{":
                    depth += 1
                    if depth == 2:
                        stage = []
                elif t == "}":
                    depth -= 1
                    if depth == 1 and stage is not None:
                        stages.append(stage); stage = None
                elif depth == 2:
                    stage.append(t)
                i += 1
            info = {"map": None, "mode": "opaque"}
            for st in stages:
                low = [s.lower() for s in st]
                img = None
                for key in ("map", "clampmap"):
                    if key in low and low.index(key) + 1 < len(st):
                        img = st[low.index(key) + 1]
                if img is None and "animmap" in low and low.index("animmap") + 2 < len(st):
                    img = st[low.index("animmap") + 2]
                if img is None or img.lower() == "$lightmap" or img.startswith("$"):
                    continue
                info["map"] = img
                if "alphafunc" in low:
                    info["mode"] = "alpha"
                elif "blendfunc" in low:
                    a = low[low.index("blendfunc") + 1:low.index("blendfunc") + 3]
                    if a[:1] == ["add"] or a == ["gl_one", "gl_one"]:
                        info["mode"] = "add"
                    elif a[:1] == ["blend"] or a == ["gl_src_alpha", "gl_one_minus_src_alpha"]:
                        info["mode"] = "blend"
                break
            out[name.lower()] = info
        else:
            i += 1
    return out

# ---------------------------------------------------------------- Ghoul2 binary formats


def cstr(b):
    return b.split(b"\0", 1)[0].decode("latin-1")


def decode_weights(packed, byte_weights):
    """mdxmVertex_t packed bone refs/weights (mdx_format.h G2_GetVert*) -> (bone_ref[n,4], weight[n,4])."""
    packed = packed.astype(np.uint64)
    count = (packed >> np.uint64(30)).astype(np.int64) + 1
    refs = np.stack([((packed >> np.uint64(5 * k)) & np.uint64(31)).astype(np.int64) for k in range(4)], 1)
    w = np.zeros((len(packed), 4), np.float64)
    total = np.zeros(len(packed))
    for k in range(4):
        raw = byte_weights[:, k].astype(np.uint64) | ((packed >> np.uint64(12 + 2 * k)) & np.uint64(0x300))
        val = raw.astype(np.float64) / 1023.0
        last = count - 1 == k
        is_mid = count - 1 > k
        w[:, k] = np.where(last, 1.0 - total, np.where(is_mid, val, 0.0))
        total += np.where(is_mid, val, 0.0)
    refs[w == 0] = 0
    return refs, w


def quat_bones(pool_u16):
    """MC_UnCompressQuat on an (n, 7) uint16 array -> (n, 3, 4) bone matrices."""
    q = pool_u16[:, :4].astype(np.float64) / 16383.0 - 2.0
    w, x, y, z = q.T
    m = np.empty((len(q), 3, 4))
    m[:, 0, 0] = 1 - 2 * (y * y + z * z); m[:, 0, 1] = 2 * (x * y - w * z); m[:, 0, 2] = 2 * (x * z + w * y)
    m[:, 1, 0] = 2 * (x * y + w * z); m[:, 1, 1] = 1 - 2 * (x * x + z * z); m[:, 1, 2] = 2 * (y * z - w * x)
    m[:, 2, 0] = 2 * (x * z - w * y); m[:, 2, 1] = 2 * (y * z + w * x); m[:, 2, 2] = 1 - 2 * (x * x + y * y)
    m[:, :, 3] = pool_u16[:, 4:7].astype(np.float64) / 64.0 - 512.0
    return m


class GLA:
    def __init__(self, data):
        ident, version = struct.unpack_from("<4si", data, 0)
        assert ident == b"2LGA" and version == 6, (ident, version)
        self.name = cstr(data[8:72])
        (self.scale, self.num_frames, ofs_frames, self.num_bones, ofs_pool, ofs_skel,
         ofs_end) = struct.unpack_from("<f6i", data, 72)
        hdr = 100
        offs = struct.unpack_from(f"<{self.num_bones}i", data, hdr)
        self.names, self.parent, self.base, self.base_inv = [], [], [], []
        for o in offs:
            p = hdr + o
            self.names.append(cstr(data[p:p + 64]))
            flags, parent = struct.unpack_from("<Ii", data, p + 64)
            self.parent.append(parent)
            mats = np.frombuffer(data, "<f4", 24, p + 72).reshape(2, 3, 4).astype(np.float64)
            self.base.append(mats[0]); self.base_inv.append(mats[1])
        self.base, self.base_inv = np.array(self.base), np.array(self.base_inv)
        idx = np.frombuffer(data, np.uint8, self.num_frames * self.num_bones * 3, ofs_frames)
        idx = idx.reshape(self.num_frames, self.num_bones, 3).astype(np.int64)
        self.index = idx[..., 0] | (idx[..., 1] << 8) | (idx[..., 2] << 16)
        n_pool = int(self.index.max()) + 1
        self.pool = quat_bones(np.frombuffer(data, "<u2", n_pool * 7, ofs_pool).reshape(n_pool, 7))
        # parents before children
        depth = [0] * self.num_bones
        for b in range(self.num_bones):
            p, d = self.parent[b], 0
            while p >= 0:
                p, d = self.parent[p], d + 1
            depth[b] = d
        self.order = sorted(range(self.num_bones), key=lambda b: depth[b])

    def frame_bones(self, frame):
        """tr_ghoul2.cpp G2_TransformBone: final[root] = rootMatrix x uncompressed(frame, root),
        final[child] = final[parent] x uncompressed(frame, child)."""
        local = self.pool[self.index[frame]]
        final = np.empty_like(local)
        for b in self.order:
            p = self.parent[b]
            final[b] = mul34(ROOT_MATRIX, local[b]) if p < 0 else mul34(final[p], local[b])
        return final


# tr_ghoul2.cpp's "identityMatrix", which RootMatrix() hands to every rendered skeleton: a 90 degree yaw that
# turns the GLA's forward (-y) into the entity's forward (+x)
ROOT_MATRIX = np.array([[0.0, -1.0, 0.0, 0.0], [1.0, 0.0, 0.0, 0.0], [0.0, 0.0, 1.0, 0.0]])


def mul34(a, b):
    out = np.empty((3, 4))
    out[:, :3] = a[:, :3] @ b[:, :3]
    out[:, 3] = a[:, :3] @ b[:, 3] + a[:, 3]
    return out


class GLM:
    def __init__(self, data):
        ident, version = struct.unpack_from("<4si", data, 0)
        assert ident == b"2LGM" and version == 6, (ident, version)
        self.anim_name = cstr(data[72:136])
        (_, num_bones, num_lods, ofs_lods, num_surf, ofs_hier, ofs_end) = struct.unpack_from("<7i", data, 136)
        hdr = 164                    # the hierarchy offset table follows the header; offsets are relative to it
        hoffs = struct.unpack_from(f"<{num_surf}i", data, hdr)
        self.surf = []
        for o in hoffs:
            p = hdr + o
            name = cstr(data[p:p + 64])
            flags, = struct.unpack_from("<I", data, p + 64)
            shader = cstr(data[p + 68:p + 132])
            _, parent, nchild = struct.unpack_from("<3i", data, p + 132)
            self.surf.append({"name": name, "flags": flags, "shader": shader, "parent": parent})
        # LOD 0 surfaces follow the LOD header and its offset table; walk them by ofsEnd
        p = ofs_lods + 4 + 4 * num_surf
        self.mesh = {}
        for _ in range(num_surf):
            (_, si, _, nv, ofs_v, nt, ofs_t, nref, ofs_ref, s_end) = struct.unpack_from("<10i", data, p)
            raw = np.frombuffer(data, np.uint8, nv * 32, p + ofs_v).reshape(nv, 32)
            f = raw[:, :24].copy().view("<f4").reshape(nv, 6).astype(np.float64)
            packed = raw[:, 24:28].copy().view("<u4").reshape(nv)
            refs, w = decode_weights(packed, raw[:, 28:32])
            uv = np.frombuffer(data, "<f4", nv * 2, p + ofs_v + nv * 32).reshape(nv, 2).astype(np.float64)
            tris = np.frombuffer(data, "<i4", nt * 3, p + ofs_t).reshape(nt, 3).astype(np.int64)
            bone_refs = np.frombuffer(data, "<i4", nref, p + ofs_ref).astype(np.int64)
            self.mesh[si] = {"normal": f[:, :3], "pos": f[:, 3:], "uv": uv, "tris": tris,
                             "bones": bone_refs[refs] if nref else np.zeros_like(refs), "w": w}
            p += s_end


def skin_vertices(mesh, bones):
    """Weighted bone transform of a surface's verts and normals with (numBones, 3, 4) final matrices."""
    m = bones[mesh["bones"]]                                  # (nv, 4, 3, 4)
    w = mesh["w"][:, :, None, None]
    m = (m * w).sum(1)                                        # blended matrix per vertex
    pos = np.einsum("nij,nj->ni", m[:, :, :3], mesh["pos"]) + m[:, :, 3]
    nrm = np.einsum("nij,nj->ni", m[:, :, :3], mesh["normal"])
    nrm /= np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-9)
    return pos, nrm

# ---------------------------------------------------------------- the game's data: NPC types, anims


# classname -> every NPC type its SP_NPC_* function can pick (codeJK2/game/NPC_spawn.cpp)
CLASS_TYPES = {
    "npc_kyle": ["kyle"], "npc_lando": ["lando"], "npc_jan": ["jan"], "npc_luke": ["luke"],
    "npc_monmothma": ["monmothma"], "npc_tavion": ["tavion"], "npc_reelo": ["reelo"],
    "npc_galak": ["galak", "galak_mech"], "npc_desann": ["desann"], "npc_bartender": ["bartender"],
    "npc_morgankatarn": ["morgankatarn"], "npc_jedi": ["jeditrainer", "jedi", "jedi2"],
    "npc_prisoner": ["prisoner", "prisoner2"], "npc_rebel": ["rebel", "rebel2"],
    "npc_stormtrooper": ["stormtrooper", "stormtrooper2", "stofficer", "stofficeralt", "stcommander",
                         "rockettrooper"],
    "npc_stormtrooperofficer": ["stofficer"], "npc_tie_pilot": ["stormpilot"],
    "npc_ugnaught": ["ugnaught", "ugnaught2"], "npc_gran": ["gran", "gran2", "granshooter", "granboxer"],
    "npc_rodian": ["rodian", "rodian2"], "npc_weequay": ["weequay", "weequay2", "weequay3", "weequay4"],
    "npc_trandoshan": ["trandoshan"], "npc_swamptrooper": ["swamptrooper", "swamptrooper2"],
    "npc_imperial": ["imperial", "impofficer", "impcommander"],
    "npc_impworker": ["impworker", "impworker2", "impworker3"], "npc_bespincop": ["bespincop", "bespincop2"],
    "npc_reborn": ["reborn", "rebornforceuser", "rebornfencer", "rebornacrobat", "rebornboss"],
    "npc_shadowtrooper": ["shadowtrooper", "shadowtrooper2"], "npc_minemonster": ["minemonster"],
    "npc_droid_interrogator": ["interrogator"], "npc_droid_probe": ["probe"], "npc_droid_mark1": ["mark1"],
    "npc_droid_mark2": ["mark2"], "npc_droid_atst": ["atst"], "npc_droid_remote": ["remote"],
    "npc_droid_sentry": ["sentry"], "npc_droid_gonk": ["gonk"], "npc_droid_mouse": ["mouse"],
    "npc_droid_r2d2": ["r2d2", "r2d2_imp"], "npc_droid_r5d2": ["r5d2", "r5d2_imp"],
    "npc_droid_protocol": ["protocol", "protocol_imp"],
}
SP_MAPS = ("artus_detention artus_mine artus_topside bespin_platform bespin_streets bespin_undercity "
           "cairn_assembly cairn_bay cairn_dock1 cairn_reactor doom_comm doom_detention doom_shields "
           "kejim_base kejim_post ns_hideout ns_starpad ns_streets valley yavin_canyon yavin_courtyard "
           "yavin_final yavin_swamp yavin_temple yavin_trial").split()

# animation choices, first one the model's animation.cfg has wins
ANIMS = {
    "idle": ["BOTH_STAND1", "BOTH_STAND2", "BOTH_STAND1IDLE1"],
    "idle_saber": ["BOTH_STAND2", "BOTH_STAND1"],
    "run": ["BOTH_RUN1", "BOTH_WALK1", "BOTH_RUN2", "BOTH_FLY_SHIELDED", "BOTH_STAND1"],
    "attack": ["BOTH_ATTACK3", "BOTH_ATTACK1", "BOTH_ATTACK2"],
    "attack_saber": ["BOTH_A2_T__B_", "BOTH_A1_T__B_"],
    "dead": ["BOTH_DEATH1", "BOTH_DEAD1"],
}
SAMPLES = 8
WEBP_MAX = 16383                      # WebP's largest width/height
MAX_PIXELS = 30e6                     # keeps a decoded sheet under ~120 MB in a browser


def level_npc_types():
    sys.path.insert(0, os.path.dirname(HERE))
    import bspents
    types, seen = [], set()
    for m in SP_MAPS:
        for e in bspents.entities(m):
            cl = e.get("classname", "").lower()
            if not cl.startswith("npc_"):
                continue
            given = e.get("NPC_type") or e.get("npc_type")
            for t in ([given.lower()] if given else CLASS_TYPES.get(cl, [])):
                if t not in seen:
                    seen.add(t); types.append(t)
    return types


def sample_frames(first, count, loop, n=SAMPLES, last_only=False):
    """Frame numbers sampled evenly across an animation (no duplicated wrap frame for loops)."""
    if last_only:
        return [first + count - 1]
    k = min(n, count)
    if loop >= 0:                                   # a cycle: k even steps, the wrap frame isn't repeated
        return [first + int(i * count // k) for i in range(k)]
    return [first + int(round(i * (count - 1) / max(k - 1, 1))) for i in range(k)]   # one-shot: first..last


class Character:
    """Everything needed to pose one NPC type: mesh, skeleton, which surfaces to draw with which image."""

    def __init__(self, paks, npcs, shaders, npc_type, gla_cache):
        self.type = npc_type.lower()
        cfg = npcs.get(self.type)
        if cfg is None:
            raise KeyError(f"no NPC type {npc_type} in npcs.cfg")
        self.cfg = cfg
        self.model = cfg.get("playermodel", self.type).lower()
        self.skin_name = cfg.get("customskin", "default").lower()
        self.scale = float(cfg.get("scale", 100)) / 100.0
        glm_path = f"models/players/{self.model}/model.glm"
        if not paks.has(glm_path):
            raise FileNotFoundError(f"{self.type}: {glm_path} not in the paks (MD3 model?)")
        self.glm = GLM(paks.read(glm_path))
        gla_path = self.glm.anim_name + ".gla"
        if gla_path not in gla_cache:
            gla_cache[gla_path] = GLA(paks.read(gla_path))
        self.gla = gla_cache[gla_path]
        self.anims = parse_animcfg(paks.text(os.path.dirname(gla_path) + "/animation.cfg"))
        skin_path = f"models/players/{self.model}/model_{self.skin_name}.skin"
        self.skin = parse_skin(paks.text(skin_path)) if paks.has(skin_path) else {}
        self.surf_off = set(cfg.get("surfoff", "").split())
        self.surf_on = set(cfg.get("surfon", "").split())
        self.saber = "sabercolor" in cfg
        self.visible = {}                     # surface index -> shader path
        for si, s in enumerate(self.glm.surf):
            off = (s["flags"] & G2SURFACEFLAG_OFF) or s["name"].startswith("*")
            if s["name"] in self.surf_on:
                off = False
            if s["name"] in self.surf_off:
                off = True
            shader = self.skin.get(s["name"], s["shader"])
            if off or si not in self.glm.mesh or not shader or shader.lower() in ("*off", "[nomaterial]"):
                continue
            if len(self.glm.mesh[si]["tris"]) == 0:
                continue
            self.visible[si] = shader
        self.shaders = shaders
        self.paks = paks

    def look_key(self):
        """Two NPC types with the same key look the same (alias one to the other)."""
        return (self.model, self.skin_name, tuple(sorted(self.surf_off)), tuple(sorted(self.surf_on)),
                round(self.scale, 3), self.saber)

    def pick(self, role):
        for name in ANIMS[role]:
            if name in self.anims and self.anims[name][1] > 0:
                return name
        return None

    def anim_plan(self):
        """[(role, anim name, [frame numbers], fps)] for the sheet rows."""
        plan = []
        roles = [("idle", "idle_saber" if self.saber else "idle"), ("run", "run"),
                 ("attack", "attack_saber" if self.saber else "attack"), ("dead", "dead")]
        for role, key in roles:
            name = self.pick(key)
            if name is None:
                continue
            first, count, loop, fps = self.anims[name]
            frames = sample_frames(first, count, loop, last_only=(role == "dead"))
            frames = [min(max(f, 0), self.gla.num_frames - 1) for f in frames]
            play_fps = abs(fps) * len(frames) / count if role != "dead" else 0
            plan.append({"role": role, "anim": name, "frames": frames, "fps": round(play_fps, 3)})
        return plan

    def pose(self, frame):
        """{surface index: (pos, normal)} in render space (model scaled about its origin)."""
        bones = self.gla.frame_bones(frame)
        out = {}
        for si in self.visible:
            pos, nrm = skin_vertices(self.glm.mesh[si], bones)
            out[si] = (pos * self.scale, nrm)
        return out

    def image_for(self, shader):
        """shader path -> (pk3 image path or None, mode). Tries the shader script, then .tga, then .jpg."""
        stem = re.sub(r"\.(tga|jpg|png)$", "", shader.replace("\\", "/"), flags=re.I)
        info = self.shaders.get(stem.lower())
        mode = "opaque"
        if info and info["map"]:
            stem = re.sub(r"\.(tga|jpg|png)$", "", info["map"], flags=re.I)
            mode = info["mode"]
        for ext in (".tga", ".jpg", ".png"):
            if self.paks.has(stem + ext):
                return stem + ext, mode
        return None, mode

# ---------------------------------------------------------------- camera / layout


def camera_axes():
    """render.py's camera basis: direction, right, up (direction.to_track_quat('-Z', 'Y'))."""
    d = np.array([-math.cos(ELEVATION) * math.sin(AZIMUTH), math.cos(ELEVATION) * math.cos(AZIMUTH),
                  -math.sin(ELEVATION)])
    up = np.array([0.0, 0.0, 1.0]) - d[2] * d
    up /= np.linalg.norm(up)
    right = np.cross(up, -d)
    return d, right, up


def yaw_matrix(deg):
    a = math.radians(deg)
    return np.array([[math.cos(a), -math.sin(a), 0], [math.sin(a), math.cos(a), 0], [0, 0, 1]])


LIGHT = np.array([0.35, -0.45, 0.82]); LIGHT /= np.linalg.norm(LIGHT)
AMBIENT, DIFFUSE = 0.55, 0.5          # a soft fixed light from above the camera, baked per vertex


def build_sheet(ch, ppu, margin=3):
    """Poses every cell, lays them out on the camera plane; returns (arrays for Blender, meta)."""
    d, right, up = camera_axes()
    plan = ch.anim_plan()
    floor = np.array([0.0, 0.0, -FLOOR_BELOW_ORIGIN * ch.scale])
    poses = {}
    for row in plan:
        for f in row["frames"]:
            if f not in poses:
                poses[f] = ch.pose(f)
    cells = []                                           # (row, col, frame, yaw)
    for ai, row in enumerate(plan):
        row["row"] = ai * 8
        for k in range(8):
            for c, f in enumerate(row["frames"]):
                cells.append((ai * 8 + k, c, f, k * 45.0))
    # extents of every cell around the floor point, in pixels (x right, y down)
    lo, hi = np.array([1e9, 1e9]), np.array([-1e9, -1e9])
    for f, pose in poses.items():
        allp = np.concatenate([p for p, _ in pose.values()]) - floor
        for k in range(8):
            q = allp @ yaw_matrix(k * 45.0).T
            xy = np.stack([q @ right, -(q @ up)], 1) * ppu
            lo, hi = np.minimum(lo, xy.min(0)), np.maximum(hi, xy.max(0))
    ax, ay = int(math.ceil(-lo[0])) + margin, int(math.ceil(-lo[1])) + margin
    cw, chh = ax + int(math.ceil(hi[0])) + margin, ay + int(math.ceil(hi[1])) + margin
    ncols = max(len(r["frames"]) for r in plan)
    nrows = len(plan) * 8
    W, H = ncols * cw, nrows * chh
    # materials
    mats, mat_index = [], {}
    for si, shader in sorted(ch.visible.items()):
        img, mode = ch.image_for(shader)
        key = (img, mode)
        if key not in mat_index:
            mat_index[key] = len(mats); mats.append({"image": img, "mode": mode})
    pos_l, uv_l, col_l, tri_l, mat_l, base = [], [], [], [], [], 0
    for (r, c, f, yaw) in cells:
        R = yaw_matrix(yaw)
        target = right * ((c * cw + ax - W / 2) / ppu) + up * ((H / 2 - r * chh - ay) / ppu)
        for si, (p, n) in sorted(poses[f].items()):
            mesh = ch.glm.mesh[si]
            q = (p - floor) @ R.T + target
            nn = n @ R.T
            shade = AMBIENT + DIFFUSE * np.clip(nn @ LIGHT, 0, 1)
            pos_l.append(q); col_l.append(shade); uv_l.append(mesh["uv"])
            tri_l.append(mesh["tris"] + base)
            img, mode = ch.image_for(ch.visible[si])
            mat_l.append(np.full(len(mesh["tris"]), mat_index[(img, mode)], np.int32))
            base += len(p)
    arrays = {"pos": np.concatenate(pos_l).astype(np.float32), "uv": np.concatenate(uv_l).astype(np.float32),
              "shade": np.concatenate(col_l).astype(np.float32), "tris": np.concatenate(tri_l).astype(np.int32),
              "mat": np.concatenate(mat_l)}
    origin_dy = FLOOR_BELOW_ORIGIN * up[2] * ppu               # entity origin is 24 units above the floor
    meta = {
        "type": ch.type, "model": ch.model, "skin": ch.skin_name, "ppu": ppu,
        "cell": [cw, chh], "anchor": [ax, ay],
        "anchor_origin": [ax, round(ay - origin_dy, 2)],
        "dirs": 8,
        "anims": {r["role"]: {"row": r["row"], "frames": len(r["frames"]), "fps": r["fps"], "anim": r["anim"]}
                  for r in plan},
        "scale": ch.scale,
        "sheet": "sheet.webp", "size": [W, H],
    }
    return arrays, mats, meta, (W, H)

# ---------------------------------------------------------------- rendering


def render_type(paks, ch, out_dir, ppu, keep=False):
    t0 = time.time()
    arrays, mats, meta, (W, H) = build_sheet(ch, ppu)
    shrink = min(WEBP_MAX / max(W, H), math.sqrt(MAX_PIXELS / (W * H)))
    if shrink < 1:                        # huge models (the AT-ST): fewer pixels per unit, meta says how many
        ppu = math.floor(ppu * shrink * 100) / 100 - 0.01
        arrays, mats, meta, (W, H) = build_sheet(ch, ppu)
    work = tempfile.mkdtemp(prefix=f"sprite-{ch.type}-")
    tex_dir = os.path.join(work, "tex"); os.makedirs(tex_dir)
    for i, m in enumerate(mats):
        if m["image"]:
            fn = f"t{i}{os.path.splitext(m['image'])[1].lower()}"
            open(os.path.join(tex_dir, fn), "wb").write(paks.read(m["image"]))
            m["file"] = f"tex/{fn}"
    np.savez(os.path.join(work, "cells.npz"), **arrays)
    json.dump({"W": W, "H": H, "ppu": ppu, "materials": mats}, open(os.path.join(work, "job.json"), "w"))
    cmd = ["nice", "-n", "10", "blender", "-b", "--factory-startup", "-P", os.path.join(HERE, "sprite_render.py"),
           "--", work]
    res = subprocess.run(cmd, capture_output=True, text=True)
    png = os.path.join(work, "sheet.png")
    if res.returncode != 0 or not os.path.exists(png):
        sys.stderr.write(res.stdout[-3000:] + res.stderr[-3000:])
        raise RuntimeError(f"blender failed for {ch.type}")
    from PIL import Image
    Image.MAX_IMAGE_PIXELS = None          # the AT-ST sheet is ~90 Mpx: our own file, not a decompression bomb
    dest = os.path.join(out_dir, ch.type)
    os.makedirs(dest, exist_ok=True)
    Image.open(png).convert("RGBA").save(os.path.join(dest, "sheet.webp"), "WEBP", quality=88, method=6)
    json.dump(meta, open(os.path.join(dest, "meta.json"), "w"), indent=1)
    if keep:
        print("kept", work)
    else:
        shutil.rmtree(work, ignore_errors=True)
    print(f"{ch.type}: {W}x{H} cells {meta['cell']} anchor {meta['anchor']} "
          f"anims {[(k, v['anim'], v['frames']) for k, v in meta['anims'].items()]} {time.time() - t0:.1f}s",
          flush=True)
    return meta


def load_game_data(paks):
    npcs = {}
    for name in ["ext_data/npcs.cfg"] + paks.glob(r"ext_data/npcs/.*\.npc"):
        if paks.has(name):
            npcs.update(parse_npcs(paks.text(name)))
    shaders = {}
    for name in paks.glob(r"(scripts|shaders)/.*\.shader"):
        shaders.update(parse_shaders(paks.text(name)))
    return npcs, shaders


def main(argv):
    out, ppu, keep, names = OUT, 2.0, False, []
    it = iter(argv)
    for a in it:
        if a == "--out":
            out = next(it)
        elif a == "--ppu":
            ppu = float(next(it))
        elif a == "--keep":
            keep = True
        elif a == "--levels":
            names += level_npc_types()
        else:
            names.append(a.lower())
    names = list(dict.fromkeys(names))     # each type once, first mention first
    paks = Paks()
    npcs, shaders = load_game_data(paks)
    os.makedirs(out, exist_ok=True)
    index_path = os.path.join(out, "index.json")
    index = json.load(open(index_path)) if os.path.exists(index_path) else {}
    aliases = index.pop("aliases", {})
    index.pop("skipped", None)
    gla_cache, by_look = {}, {}
    for t in list(index):                  # forget entries whose files are gone
        mp = os.path.join(out, t, "meta.json")
        if not os.path.exists(mp):
            index.pop(t)
    for name in names:
        try:
            ch = Character(paks, npcs, shaders, name, gla_cache)
        except (KeyError, FileNotFoundError) as e:
            print("skip", name, e, flush=True)     # mouse and remote are MD3 models
            continue
        key = ch.look_key()
        if key in by_look:
            aliases[name] = by_look[key]
            print(f"{name}: same look as {by_look[key]}", flush=True)
            continue
        by_look[key] = name
        render_type(paks, ch, out, ppu, keep)
        index[name] = f"{name}/meta.json"
        aliases.pop(name, None)
        json.dump({**index, "aliases": aliases}, open(index_path, "w"), indent=1)
    json.dump({**index, "aliases": aliases}, open(index_path, "w"), indent=1)


if __name__ == "__main__":
    main(sys.argv[1:])
