"""Blender script: renders a level's Diablo-like views from bspmap.py's output.

  blender -b --factory-startup -P render.py -- <view_dir> [px_per_unit] [only_band]

<view_dir>/src holds mesh.npz, lightmap.png, materials.json, tex/ (from bspmap.py) and bands.json (the floor
bands: [{"name", "z0", "z1", "cut"}]). Writes <view_dir>/<band>.webp and <view_dir>/meta.json, which has the
world -> pixel affine map ("px": 2 rows of [ax, ay, az, b]) shared by every band picture.

The look: orthographic camera from the south-east, 50 degrees down; emission-only materials (texture x the
level's own baked light), so it shows the game's lighting; faces seen from behind are see-through (ceilings
and near walls vanish, as in a cutaway); everything above a band's cut height is cut off.
"""
import json
import math
import os
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector

argv = sys.argv[sys.argv.index("--") + 1:]
VIEW = argv[0]
PPU = float(argv[1]) if len(argv) > 1 else 0.33          # pixels per game unit
ONLY = argv[2] if len(argv) > 2 and argv[2] != "-" else None
TILE_PPU = float(argv[3]) if len(argv) > 3 else 0      # > 0: also sharp tiles at this many pixels per unit
TILE = 1024
SRC = f"{VIEW}/src"
AZIMUTH, ELEVATION = math.radians(45), math.radians(50)

mesh_np = np.load(f"{SRC}/mesh.npz")
mats = json.load(open(f"{SRC}/materials.json"))
bands = json.load(open(f"{SRC}/bands.json"))

scene = bpy.context.scene
for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)
scene.render.engine = "BLENDER_EEVEE"
scene.render.film_transparent = True
scene.view_settings.view_transform = "Standard"
scene.view_settings.look = "None"
scene.view_settings.exposure = float(os.environ.get("LV_EXPOSURE", "1.2"))   # the game's overbright gamma
scene.render.image_settings.file_format = "WEBP"
scene.render.image_settings.color_mode = "RGBA"
scene.render.image_settings.quality = 82
try:
    scene.eevee.taa_render_samples = 8
except AttributeError:
    pass


def image(path, linear=False):
    im = bpy.data.images.load(path, check_existing=True)
    if linear:
        im.colorspace_settings.name = "Non-Color"
    return im


lightmap = image(f"{SRC}/lightmap.png")


def make_material(mi):
    m = mats["materials"][mi]
    mat = bpy.data.materials.new(f"m{mi}")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    emit = nt.nodes.new("ShaderNodeEmission")
    clear = nt.nodes.new("ShaderNodeBsdfTransparent")
    mix_alpha = nt.nodes.new("ShaderNodeMixShader")
    mix_back = nt.nodes.new("ShaderNodeMixShader")
    geo = nt.nodes.new("ShaderNodeNewGeometry")
    luv = nt.nodes.new("ShaderNodeUVMap"); luv.uv_map = "luv"
    lm = nt.nodes.new("ShaderNodeTexImage"); lm.image = lightmap; lm.extension = "EXTEND"
    nt.links.new(luv.outputs["UV"], lm.inputs["Vector"])
    col = nt.nodes.new("ShaderNodeAttribute"); col.attribute_name = "col"
    light = nt.nodes.new("ShaderNodeMix"); light.data_type = "RGBA"; light.blend_type = "MULTIPLY"
    light.inputs["Factor"].default_value = 1
    nt.links.new(lm.outputs["Color"], light.inputs[6]); nt.links.new(col.outputs["Color"], light.inputs[7])
    lit = nt.nodes.new("ShaderNodeMix"); lit.data_type = "RGBA"; lit.blend_type = "MULTIPLY"
    lit.inputs["Factor"].default_value = 1
    nt.links.new(light.outputs[2], lit.inputs[7])
    alpha_src = tex = None
    flags = set(m.get("flags", []))
    if m.get("file"):
        uv = nt.nodes.new("ShaderNodeUVMap"); uv.uv_map = "uv"
        tex = nt.nodes.new("ShaderNodeTexImage"); tex.image = image(f"{SRC}/{m['file']}")
        nt.links.new(uv.outputs["UV"], tex.inputs["Vector"])
        nt.links.new(tex.outputs["Color"], lit.inputs[6])
        if "alpha" in flags:
            alpha_src = tex.outputs["Alpha"]
    else:
        lit.inputs[6].default_value = (0.45, 0.45, 0.47, 1)
    if "add" in flags and tex is not None:      # glows: shown as light, not lit by the lightmap
        nt.links.new(tex.outputs["Color"], emit.inputs["Color"])
    else:
        nt.links.new(lit.outputs[2], emit.inputs["Color"])
    emit.inputs["Strength"].default_value = 1.0
    # alpha cut-outs (grates), glass half see-through
    if alpha_src is not None:
        nt.links.new(alpha_src, mix_alpha.inputs["Fac"])
    else:
        mix_alpha.inputs["Fac"].default_value = 0.45 if "trans" in flags and "alpha" not in flags else 1.0
    nt.links.new(clear.outputs[0], mix_alpha.inputs[1]); nt.links.new(emit.outputs[0], mix_alpha.inputs[2])
    # seen from behind -> see-through (the cutaway)
    nt.links.new(geo.outputs["Backfacing"], mix_back.inputs["Fac"])
    nt.links.new(mix_alpha.outputs[0], mix_back.inputs[1]); nt.links.new(clear.outputs[0], mix_back.inputs[2])
    nt.links.new(mix_back.outputs[0], out.inputs["Surface"])
    try:
        mat.surface_render_method = "DITHERED"
    except AttributeError:
        pass
    mat.use_backface_culling = False
    return mat


def build_mesh():
    pos = mesh_np["pos"]; n = len(pos)
    me = bpy.data.meshes.new("level")
    me.vertices.add(n); me.vertices.foreach_set("co", pos.ravel())
    me.loops.add(n); me.loops.foreach_set("vertex_index", np.arange(n, dtype=np.int32))
    me.polygons.add(n // 3)
    me.polygons.foreach_set("loop_start", np.arange(0, n, 3, dtype=np.int32))
    me.polygons.foreach_set("loop_total", np.full(n // 3, 3, np.int32))
    uv = mesh_np["uv"].copy(); uv[:, 1] = 1 - uv[:, 1]
    me.uv_layers.new(name="uv").data.foreach_set("uv", uv.ravel())
    luv = mesh_np["luv"].copy(); luv[:, 1] = 1 - luv[:, 1]
    me.uv_layers.new(name="luv").data.foreach_set("uv", luv.ravel())
    col = np.concatenate([mesh_np["col"], np.ones((n, 1), np.float32)], 1)
    me.color_attributes.new("col", "FLOAT_COLOR", "CORNER").data.foreach_set("color", col.ravel())
    used = mats["used"]; slot = {mi: k for k, mi in enumerate(used)}
    for mi in used:
        me.materials.append(make_material(mi))
    me.polygons.foreach_set("material_index", np.array([slot[m] for m in mesh_np["mat"]], np.int32))
    me.update(); me.validate(clean_customdata=False)
    return me


base = build_mesh()
obj = bpy.data.objects.new("level", base)
scene.collection.objects.link(obj)

# camera: looks toward north-west from the south-east, so the picture's up is roughly world north-west
pos = mesh_np["pos"]; lo, hi = pos.min(0), pos.max(0); centre = (lo + hi) / 2
direction = Vector((-math.cos(ELEVATION) * math.sin(AZIMUTH), math.cos(ELEVATION) * math.cos(AZIMUTH), -math.sin(ELEVATION)))
cam_data = bpy.data.cameras.new("cam"); cam_data.type = "ORTHO"; cam_data.clip_start = 1; cam_data.clip_end = 100000
cam = bpy.data.objects.new("cam", cam_data); scene.collection.objects.link(cam); scene.camera = cam
rot = direction.to_track_quat("-Z", "Y").to_matrix()
right, up = rot.col[0], rot.col[1]
corners = [Vector((x, y, z)) for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])]
cv = Vector(centre)
xs = [(c - cv).dot(right) for c in corners]; ys = [(c - cv).dot(up) for c in corners]
width, height = max(xs) - min(xs), max(ys) - min(ys)
mid = cv + right * (max(xs) + min(xs)) / 2 + up * (max(ys) + min(ys)) / 2
cam.matrix_world = Matrix.Translation(mid - direction * 20000) @ rot.to_4x4()
cam_data.ortho_scale = max(width, height)
W, H = int(width * PPU), int(height * PPU)
scene.render.resolution_x, scene.render.resolution_y, scene.render.resolution_percentage = W, H, 100

# world -> pixel (affine for an orthographic camera)
px_per_unit = W / cam_data.ortho_scale if width >= height else H / cam_data.ortho_scale
ax = [right[i] * px_per_unit for i in range(3)]
ay = [-up[i] * px_per_unit for i in range(3)]
meta = {"w": W, "h": H, "ppu": PPU,
        "px": [ax + [W / 2 - sum(a * m for a, m in zip(ax, mid))], ay + [H / 2 - sum(a * m for a, m in zip(ay, mid))]],
        "bands": []}
if TILE_PPU:
    S = TILE_PPU / PPU                                  # tile pixels = picture pixels x S
    meta["tiles"] = {"ppu": TILE_PPU, "scale": S, "size": TILE}


def render_tiles(me, name):
    """Sharp TILE x TILE pictures of this band, only where it has geometry: <name>/<ix>_<iy>.webp."""
    co = np.empty(len(me.vertices) * 3, np.float32); me.vertices.foreach_get("co", co)
    co = co.reshape(-1, 3)
    if not len(co):
        return []
    A = np.array(meta["px"])
    u = (co @ A[0, :3] + A[0, 3]) * S; v = (co @ A[1, :3] + A[1, 3]) * S
    tiles = sorted(set(zip((u // TILE).astype(int).tolist(), (v // TILE).astype(int).tolist())))
    os.makedirs(f"{VIEW}/{name}", exist_ok=True)
    keep = (scene.render.resolution_x, scene.render.resolution_y, cam_data.ortho_scale, cam.matrix_world.copy())
    scene.render.resolution_x = scene.render.resolution_y = TILE
    cam_data.ortho_scale = TILE / (px_per_unit * S)
    for ix, iy in tiles:
        uc, vc = (ix + 0.5) * TILE, (iy + 0.5) * TILE
        centre = mid + right * (uc - S * W / 2) / (px_per_unit * S) - up * (vc - S * H / 2) / (px_per_unit * S)
        cam.matrix_world = Matrix.Translation(centre - direction * 20000) @ rot.to_4x4()
        scene.render.filepath = f"{VIEW}/{name}/{ix}_{iy}.webp"
        bpy.ops.render.render(write_still=True)
    scene.render.resolution_x, scene.render.resolution_y, cam_data.ortho_scale, cam.matrix_world = keep
    return [list(t) for t in tiles]


bm_base = bmesh.new(); bm_base.from_mesh(base)
for band in bands:
    if ONLY and band["name"] != ONLY:
        continue
    bm = bm_base.copy()
    if band.get("cut") is not None:
        bmesh.ops.bisect_plane(bm, geom=bm.verts[:] + bm.edges[:] + bm.faces[:], dist=0.01,
                               plane_co=(0, 0, band["cut"]), plane_no=(0, 0, 1), clear_outer=True)
    me = bpy.data.meshes.new(f"band-{band['name']}")
    bm.to_mesh(me); bm.free()
    for mt in base.materials:
        me.materials.append(mt)
    obj.data = me
    scene.render.filepath = f"{VIEW}/{band['name']}.webp"
    bpy.ops.render.render(write_still=True)
    entry = {**band, "file": f"{band['name']}.webp"}
    if TILE_PPU:
        entry["tiles"] = render_tiles(me, band["name"])
    meta["bands"].append(entry)
    print("rendered", band["name"], flush=True)

old = {}
if os.path.exists(f"{VIEW}/meta.json"):
    old = {b["name"]: b for b in json.load(open(f"{VIEW}/meta.json")).get("bands", [])}
for b in meta["bands"]:
    old[b["name"]] = b
meta["bands"] = sorted(old.values(), key=lambda b: (b.get("z0") is None, b.get("z0") or 0))
json.dump(meta, open(f"{VIEW}/meta.json", "w"), indent=1)
print("meta", json.dumps({k: meta[k] for k in ("w", "h")}))
