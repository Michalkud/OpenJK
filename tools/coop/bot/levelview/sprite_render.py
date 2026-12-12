"""Blender script: renders a character sprite sheet laid out by sprites.py.

  blender -b --factory-startup -P sprite_render.py -- <work_dir>

<work_dir> holds cells.npz (pos, uv, shade, tris, mat: every cell's posed mesh, already placed on the camera
plane), job.json ({"W", "H", "ppu", "materials": [{"file", "mode"}]}) and tex/. Writes <work_dir>/sheet.png.
Scene and camera as render.py: orthographic from the south-east, azimuth 45, elevation 50, Eevee,
emission-only materials, transparent film, Standard view transform, exposure 1.2. The materials are opaque and
two-sided (no cutaway); the per-vertex "shade" (a fixed soft light from sprites.py) multiplies the texture.
"""
import json
import math
import os
import sys

import bpy
import numpy as np
from mathutils import Matrix, Vector

argv = sys.argv[sys.argv.index("--") + 1:]
WORK = argv[0]
job = json.load(open(f"{WORK}/job.json"))
cells = np.load(f"{WORK}/cells.npz")
W, H, PPU = job["W"], job["H"], job["ppu"]
AZIMUTH, ELEVATION = math.radians(45), math.radians(50)

scene = bpy.context.scene
for o in list(bpy.data.objects):
    bpy.data.objects.remove(o)
scene.render.engine = "BLENDER_EEVEE"
scene.render.film_transparent = True
scene.view_settings.view_transform = "Standard"
scene.view_settings.look = "None"
scene.view_settings.exposure = float(os.environ.get("LV_EXPOSURE", "1.2"))   # the game's overbright gamma
scene.render.image_settings.file_format = "PNG"
scene.render.image_settings.color_mode = "RGBA"
scene.render.image_settings.color_depth = "8"
try:
    scene.eevee.taa_render_samples = 8
except AttributeError:
    pass


def make_material(i, m):
    mat = bpy.data.materials.new(f"m{i}")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    emit = nt.nodes.new("ShaderNodeEmission")
    clear = nt.nodes.new("ShaderNodeBsdfTransparent")
    mix = nt.nodes.new("ShaderNodeMixShader")
    shade = nt.nodes.new("ShaderNodeAttribute"); shade.attribute_name = "shade"
    lit = nt.nodes.new("ShaderNodeMix"); lit.data_type = "RGBA"; lit.blend_type = "MULTIPLY"
    lit.inputs["Factor"].default_value = 1
    nt.links.new(shade.outputs["Color"], lit.inputs[7])
    tex = None
    if m.get("file"):
        uv = nt.nodes.new("ShaderNodeUVMap"); uv.uv_map = "uv"
        tex = nt.nodes.new("ShaderNodeTexImage")
        tex.image = bpy.data.images.load(f"{WORK}/{m['file']}", check_existing=True)
        nt.links.new(uv.outputs["UV"], tex.inputs["Vector"])
        nt.links.new(tex.outputs["Color"], lit.inputs[6])
    else:
        lit.inputs[6].default_value = (0.5, 0.5, 0.52, 1)
    mode = m.get("mode", "opaque")
    if mode == "add" and tex is not None:          # glows: shown as light, not shaded
        nt.links.new(tex.outputs["Color"], emit.inputs["Color"])
    else:
        nt.links.new(lit.outputs[2], emit.inputs["Color"])
    emit.inputs["Strength"].default_value = 1.0
    if mode in ("alpha", "blend") and tex is not None:
        if mode == "alpha":                        # alpha test: hard cut-out
            gt = nt.nodes.new("ShaderNodeMath"); gt.operation = "GREATER_THAN"
            gt.inputs[1].default_value = 0.5
            nt.links.new(tex.outputs["Alpha"], gt.inputs[0]); nt.links.new(gt.outputs[0], mix.inputs["Fac"])
        else:
            nt.links.new(tex.outputs["Alpha"], mix.inputs["Fac"])
    elif mode == "add":
        mix.inputs["Fac"].default_value = 0.6
    else:
        mix.inputs["Fac"].default_value = 1.0
    nt.links.new(clear.outputs[0], mix.inputs[1]); nt.links.new(emit.outputs[0], mix.inputs[2])
    nt.links.new(mix.outputs[0], out.inputs["Surface"])
    try:
        mat.surface_render_method = "DITHERED"
    except AttributeError:
        pass
    mat.use_backface_culling = False
    return mat


pos, tris = cells["pos"], cells["tris"]
nv, nt_ = len(pos), len(tris)
me = bpy.data.meshes.new("cells")
me.vertices.add(nv); me.vertices.foreach_set("co", pos.ravel())
me.loops.add(nt_ * 3); me.loops.foreach_set("vertex_index", tris.ravel().astype(np.int32))
me.polygons.add(nt_)
me.polygons.foreach_set("loop_start", np.arange(0, nt_ * 3, 3, dtype=np.int32))
me.polygons.foreach_set("loop_total", np.full(nt_, 3, np.int32))
uv = cells["uv"][tris.ravel()].copy(); uv[:, 1] = 1 - uv[:, 1]
me.uv_layers.new(name="uv").data.foreach_set("uv", uv.ravel())
sh = cells["shade"]
col = np.stack([sh, sh, sh, np.ones_like(sh)], 1).astype(np.float32)
me.color_attributes.new("shade", "FLOAT_COLOR", "POINT").data.foreach_set("color", col.ravel())
for i, m in enumerate(job["materials"]):
    me.materials.append(make_material(i, m))
me.polygons.foreach_set("material_index", cells["mat"].astype(np.int32))
me.update(); me.validate(clean_customdata=False)
obj = bpy.data.objects.new("cells", me)
scene.collection.objects.link(obj)

# camera exactly as render.py builds it, centred on the world origin (sprites.py placed the cells around it)
direction = Vector((-math.cos(ELEVATION) * math.sin(AZIMUTH), math.cos(ELEVATION) * math.cos(AZIMUTH), -math.sin(ELEVATION)))
cam_data = bpy.data.cameras.new("cam"); cam_data.type = "ORTHO"; cam_data.clip_start = 1; cam_data.clip_end = 100000
cam = bpy.data.objects.new("cam", cam_data); scene.collection.objects.link(cam); scene.camera = cam
rot = direction.to_track_quat("-Z", "Y").to_matrix()
print("axes right", tuple(rot.col[0]), "up", tuple(rot.col[1]), flush=True)
cam.matrix_world = Matrix.Translation(-direction * 20000) @ rot.to_4x4()
cam_data.ortho_scale = max(W, H) / PPU
scene.render.resolution_x, scene.render.resolution_y, scene.render.resolution_percentage = W, H, 100
scene.render.filepath = f"{WORK}/sheet.png"
bpy.ops.render.render(write_still=True)
print("rendered", W, H, flush=True)
