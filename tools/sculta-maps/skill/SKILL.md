---
name: jk2-sculta-maps
description: Use when modelling a Jedi Knight II (Jedi Outcast) or Jedi Knight 1 room, ship, map or level piece with Sculta, when turning such a model into a playable JK2 level (.map, q3map2, .bsp, pk3), when reusing textures from the user's JK/JK2 game files on a model, when matching game scale or texture density, or when showing such a model in a browser, also with the Vulkan renderer's effects.
---

# JK2 levels with Sculta

## Overview

Build the geometry in Sculta, generated from Python. Texture it with the game's own textures at the density the shipped levels use, and view it in a local three.js page. The worked example is `~/jedi-coop/cockpit-demo/`. Copy its scripts instead of rewriting them.

**Core principle:** take scale, texture size and effects from the game's own data. Never guess them: every guess so far turned out wrong on screen.

**What it produces:** GLB models and a browser viewer at game scale, and in the end a playable Jedi Outcast level: a `.bsp` in a pk3 that the game and its co-op load, lit like the viewer. For that last step, read [game-map.md](game-map.md) and copy the worked example `~/jedi-coop/falcon-demo/jk2map/`; it has been built and tested in the game.

## Ground rules

- Game files are read-only: `~/jedi-coop/jk2-data/…/GameData/base/*.pk3`, `~/jedi-coop/Star Wars Jedi Knight/**/*.gob`, `vk-run/`, `wt/*`.
- Anything holding extracted textures stays local. Never publish it as an artifact or push it.
- Never open a game window for a check. To check a game map, use the headless build with no window (`jk2map/hidden-game.sh`, the co-op `tools/xhn11/loopback-test.sh`) and read its logs and screenshots. Start the game in a window only when the user asks to play.
- Keep earlier models and looks when adding new ones. The user wants comparisons (split view, toggles), not replacements. Back up `index.html` to `build/` before big changes.

## Workflow

1. **Tools.** `cd` into the project, then `npm i sculta-3d three` (no CDN; the page uses an importmap into `node_modules`). Read the language with `node_modules/.bin/sculta spec` and `sculta spec --topic scene|uv|curves`.
2. **Texture inventory.** If `build/textures.csv` and `build/density.json` already exist, reuse them; scanning takes minutes. Otherwise run `python3 scan.py`. It decodes every JK1 MAT and JK2 pk3 texture into `build/textures.csv` (`id,texture,width,height`) and numbered contact sheets `build/jk1_*.png` and `build/jk2_*.png`.
   - **Keys:** the `texture` string, e.g. `jk2:textures/kejim/kej_control.jpg`, is the key everywhere: `load()`, `density.json`, shader lookups. The numeric `id` is only the CSV row and the number printed on the sheets. Convert it with `by_index = {int(r[0]): r[1] for r in rows}`.
   - **Which sheet holds an id:** sheets hold 120 thumbnails each and skip textures under 32 px, so compute it, don't guess: `ok = [int(r[0]) for r in rows if r[1].startswith("jk2") and min(int(r[2]), int(r[3])) >= 32]`, then the sheet is `build/jk2_{ok.index(id) // 120:02d}.png`.
   - **Picking:** *look* at the sheets (Read the PNG). Names lie. Thumbnails are small, so before settling on a texture, save it full size into the scratchpad with `load(key).save(...)` and Read that. Prefer textures from interior levels (`kejim`, `doomgiver`, `imp_mine`, `cairn`) and ones that have a measured density. Pick textures whose size in metres fits the surface (see "Fitting textures to surfaces").
   - `scan.py`'s `load(key)` is reusable from anywhere (`sys.path.insert(0, "~/jedi-coop/cockpit-demo")`, expanded), but `scan.py` and `extract.py` as scripts write into `cockpit-demo/`. In a new project, import `load` and write your own copies.
3. **Density.** Run `python3 measure.py` to get `build/density.json`, which has the form `{outcast|jediknight: {texels_per_metre: median, tris_per_m2, per_texture: {key: texels/m}}}`. It must scan **all** levels: a texture measured in only a few levels came out at the wrong scale (the floor grate was drawn 2.7× too large).
   - Size in metres is `[width / d, height / d]`, using that texture's own `d`. Fall back to the median (JK1: 32) only when it isn't in `per_texture`, and report which slots fell back.
   - Outliers such as 686 texels/m on a small decal-like floor are real, but they come from small special surfaces. Avoid such textures for big tiled areas.
4. **Geometry.** Write a Python generator that writes a `.sculta` file, the same way `level.py` (game-level detail) and `gen.py` (detailed model) do. One brush per line. **The `mat("slot")` name is the manifest slot key.** Give its `color` the texture's mean colour (`load(key).convert("RGB").resize((1, 1)).getpixel((0, 0))`), shown when textures are off. Build with:
   `node_modules/.bin/sculta eval --scene --out x.glb --render x.png build/x.sculta`
   The log must say `WT=ok NM=0`. `--render` gives an untextured four-view shape check; texture checks happen in the browser. Separate brushes touching or overlapping are fine, just as in a BSP: don't union them.
5. **Textures and manifest.** Copy the chosen textures into the project's `tex/` folder as PNG with `load(key).save(...)`, the way `texture()` in `level.py` does. Name each file `"tex/" + re.sub(r"[^a-z0-9]+", "_", key.lower()) + "_full.png"`, so `normals.py` finds it. Write `tex/<name>.json` keyed by slot:
   `{"floor": {"map": "tex/….png", "glow": null | "tex/…glow.png", "size": [w_m, h_m], "density": 142.2, "measured": true, "pixel": false}}`
   `pixel: true` (nearest filtering) suits the JK1 textures. A slot with no manifest entry (a plain light strip, say) keeps its Sculta colour and emission. The viewer UVs each triangle with a planar projection from `size` (`levelUV` in `index.html`), centred on each brush: on walls the texture's width runs horizontally and its height vertically; on floors and ceilings its width runs along Sculta x and its height along Sculta y.
6. **Viewer.** Copy `index.html` and `run.command` (`python3 -m http.server 8417 --bind 127.0.0.1`). Load GLBs with `?t=Date.now()` so the browser doesn't serve a cached copy.
7. **Verify in Chrome.** Check every view and toggle, check the console for errors (the page has none when it is working), and look for 404s.
8. **Playable level.** Follow [game-map.md](game-map.md): build at 1.5× the viewer's size, convert with `make.py`, compile and bake with `build.sh`, then check it in the game with no window (walk check, guest load test, physics, side-by-side with the browser) before you hand it over.

## Scale and level of detail

| Fact | Value |
|---|---|
| JK2 player | 64 units = 1.8 m (`bg_public.h` mins/maxs −24..40), 30 units wide, steps 18. Playable maps are built 1.5× larger than this (see game-map.md) |
| JK1 unit | ≈ 10 m (Kyle's `.3do` is 0.184 units tall) |
| JK2 median wall density | 142 texels/m (floor grate `floorgrate1`: 379) |
| JK1 density | 32 or 16 texels/m, per texture |
| Game-level detail | Flat brushes, 12-sided round parts, about 2.5k triangles for a cockpit; the detail is in the textures. Model only what changes the silhouette: trims, frames, recesses, steps. Lights are thin emissive brushes (`emissive=`, `emissive_strength=` about 3). Give a light a texture only if the sheets show one shaped like it; otherwise leave it plain and out of the manifest |
| Axes | Sculta is Z-up; GLB is Y-up: (x, y, z) → (x, z, −y) |

## Fitting textures to surfaces

Size in metres = pixels ÷ that texture's density, so a 512 px texture at 142 texels/m covers 3.6 m and a 256 px one 1.8 m.

- **Panel textures** (a framed console, a door, a picture-like panel): size the brush to whole copies (`panels()` in `level.py` lays them side by side). Never stretch or crop one.
- **Tiling textures** (plain walls, floor grids, ceilings): tiles may be cut at brush edges, as in the shipped levels, but at least one whole tile must show. If the tile is taller than the wall (a 4.95 m tile on a 3 m wall), pick a smaller texture or a smaller-tile one from the same set, or change the wall height to fit. Don't rescale the texture.
- Report each slot's size in metres next to the surface it covers, so mismatches are visible.

## Sculta gotchas

| Symptom | Cause / fix |
|---|---|
| Two slots share one material, names lost | Sculta merges materials with identical parameters. Give each a tiny roughness offset. |
| Parse error on `[... for ... for ...]` | No nested comprehensions. Generate from Python. |
| Error on a box | Box dimensions must be positive. Skip degenerate ones in the generator. |
| `tube` error | `segs` must be at least 6. |
| Only one part in the GLB | Pass `--scene`. |
| Strict manifold failure | Default `--strict`. Fix the geometry; don't turn it off. |

Primitives (dimensions are full sizes, `at=` is the centre): `box(w,d,h, at=…)`, `cyl(r,h, segs=, axis=)`, `tube([pts], r=, segs=)`, `torus(R,r)`, `sphere`, `extrude2d(pts, z0, z1, holes=[…])`. Combine with `| rot(…) | move(…) | cut(…) | bevel(sharp, r, segs=) | mat("name", color=, metallic=, roughness=, emissive=, emissive_strength=)`. A name starting with `_` is a local prototype; repeat it with `inst(_p, at=[…], rot=[…], name=)`.

## Game file formats (for scan.py / measure.py)

- **JK2:** pk3 = zip. RBSP v1 `.bsp` lumps: shaders 1 (72 B each), drawverts 10 (80 B), indexes 11, surfaces 13 (148 B). Shaders live in `shaders/*.shader`.
- **JK1:** GOB directory (offset at byte 8). MAT: 76-byte header, texinfo 24 B (+16 if type&8), texture header 24 B, 8-bit pixels. The palette comes from the level's `.cmp` (64-byte header + 768 bytes). `.jkl` files are CRLF text and their texture vertices are in texels.

## Vulkan renderer effects

The brother's renderer source is in `~/jedi-coop/wt/bot/code/rd-vulkan/`, and its settings are in `~/jedi-coop/play-vulkan.sh`. Port from the shader code, never from memory. The port already exists in `cockpit-demo/vkfx.js` and `normals.py`:

- **Normal maps:** the renderer loads `<texture>_n.png` from `vk-run/home/base/textures/`. `normals.py` copies the ones used into `tex/normals/`. Use strength 3 (`r_normalMaps 3`) and `normalScale.set(3, -3)`: the maps are DirectX style.
- **Dynamic glow:** glow comes only from glow stages (emissive maps, lamps), never a brightness threshold. Blur in 4 halving passes (offset 1.2 texel, weights 6/16 + 0.15 and 5/16 + 0.15, capped at 1), then add on top × 0.13.
- **Reflections** apply only to shaders with `tcGen environment` or `vk_reflect`. Check the pk3 shaders for the textures you use before adding any.
- **DDGI** needs lightmaps and ray tracing. Say it isn't ported rather than faking it.
- These effects exist for Jedi Outcast textures only. Turn them off for JK1 textures and say so.

## Common mistakes

- Choosing textures by file name without looking at the contact sheet.

- Choosing texture scale by eye or with a fallback guess. Measure it.
- Panels stretched over a brush, or cropped by it. Size the brush to the texture.
- A tiling texture larger than the surface it covers, so no whole tile shows.
- Too much modelled detail for "game level" requests. Flat brushes, detail in the textures.
- Declaring `let` variables after a GLTF loader callback that uses them (TDZ error: "Cannot access … before initialization"). Start loaders after the UI state is declared.
- A ShaderMaterial uniform named `main` (clashes with `void main`).
- For a playable map: telling the user it can't be done, building at true 1:1 scale, lighting with q3map2 light entities instead of baking the viewer's light, trusting q3map2's lightmap coordinates on `misc_model` surfaces, placing spawns and teleport targets without `free_spot()`, and calling it done without a hidden in-game test. Each of these went wrong once; game-map.md has the fixes.
