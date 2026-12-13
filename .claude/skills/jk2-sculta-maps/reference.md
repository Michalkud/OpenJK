# Reference

## Machine settings: `~/.config/jk2-sculta-maps.json`

| Key | Meaning |
|---|---|
| `base` | The game's `GameData/base` (holds `assets0.pk3`…). Read only. Also given to q3map2 (its parent folder) |
| `q3map2` | NetRadiant-custom's q3map2 binary |
| `sculta` | Command list, default `["npx", "sculta"]` (run in the project folder) |
| `game.exe` | Executable for `check.py game` (a windowless build if you have one) |
| `game.play_exe` | Optional other executable for `check.py play` |
| `game.basepath` | Folder holding the game's `base/` for that executable |
| `game.test_args`, `game.play_args` | Extra `+set` arguments (renderer, window size, fullscreen) |
| `game.env` | Extra environment variables |
| `game.extra_base` | Folders linked into the test's `base/` (e.g. a renderer's normal maps) |

The tests use their own home path (`build/gametest`, `build/play`) and copy the pk3 there; nothing is written
into the game's folders.

## Project settings: `<project>/jk2map.json`

| Key | Meaning |
|---|---|
| `name` | Map name: `maps/<name>.bsp`, `devmap <name>`, shaders under `textures/<name>/` |
| `title` | Shown on loading |
| `units_per_metre` | Map units per Sculta metre (default 35.56, true scale) |
| `parts` | `[{"plan": "plan.json", "generate": cmd, "sculta": file, "glb": file, "textures": "tex/x.json", "at": [x,y,z], "yaw": deg, "clip": true}]`. `generate` and `sculta` are optional (a ready GLB works). `clip: false` for parts the player may walk through |
| `props` | `[{"model": "kejim/crate_01", "at": [x,y,z], "yaw": deg, "scale": 1, "tint": "#hex"}]`, from `models/map_objects/` |
| `start` | `{"at": [x,y,floor_z], "yaw": deg}` |
| `spots` | `{"name": [x, y, yaw, floor_z]}` for the checks; floor_z defaults to 0. Or a file (`"build/plan.spots.json"`), or a list of files and objects |
| `refs` | `{"spot name": "refs/....jpg"}`: the picture taken at that spot, for `build/gametest/compare.png` |
| `use` | `[{"at": [x,y,z], "to": [x,y,z], "yaw": deg, "size": 0.9}]`: press use inside the `size`-metre square at `at`, get taken to `to`. Works for every player, also co-op guests |
| `entities` | Extra entities as key/value objects; `"origin_m": [x,y,z]` in metres becomes `origin` |
| `lights.lamps` | `[[x, y, z, "#hex", intensity, reach_m]]`; an item may be a file of such rows (`"build/plan.lamps.json"`) |
| `lights.ambient` | `{"sky": "#hex", "ground": "#hex", "intensity": n}`: hemisphere light from above/below |
| `lights.exposure`, `decay`, `nearest` | Tone mapping exposure (1.0), lamp falloff power (1.5), lamps per texel (12) |
| `plain` | Game textures for slots without a manifest entry: `wall`, `floor`, `metal` (small parts) |
| `sky` | Shader of the sealing box (`skies/space`) |
| `floor_slab` | A clip slab under everything (true), so nothing falls out through gaps |

All positions are Sculta metres, Z up, before `units_per_metre`.

## Room plan: `<project>/plan.json` (plan.py)

| Key | Meaning |
|---|---|
| `scale` | Metres per plan unit: 1 for metres, metres per pixel for a traced floor plan |
| `flip_y` | true for pixel coordinates (image y runs down) |
| `wall` | `{"thickness": 0.2, "slot": "wall", "trim": "trim", "trim_height": 0.2}`; `"trim": null` for none |
| `rooms` | `[{"name", "outline": [[x, y], ...], "floor": z, "height": h, "floor_slot", "ceiling_slot", "wall_slot", "ceiling": true, "walls": true}]`. Outline in order around the room. Every edge becomes a wall; an edge two rooms share exactly is made once. `"ceiling": false` for a room open to the sky |
| `doors` | `[{"a": [x, y], "b": [x, y], "floor": z, "height": 2.2, "frame": "trim"}]`: an opening between a and b in every wall lying along that line (both rooms' walls). `"frame": null` for none |
| `stairs` | `[{"from": [x, y, z], "to": [x, y, z], "width": 1.2, "step": 0.18, "slot": "floor"}]`: solid steps, bottom to top |
| `boxes` | `[{"slot", "size": [w, d, h], "at": [x, y, z_bottom], "yaw": deg, "glow": strength}]`: furniture, counters, platforms, columns, balconies |
| `lamps` | `[{"at": [x, y, z_ceiling], "size": [l, w], "yaw", "colour": "#hex", "intensity": 25, "reach": 6, "drop": 0.3, "slot": "lamp"}]`: a glowing fitting there, and a bake light `drop` below it |
| `colours` | `{"slot": "#hex"}`: the colour a slot shows without a texture (plain panels are tinted with it) |

Writes `build/plan.sculta`, `build/plan.lamps.json` and `build/plan.spots.json` (a spot in every room, at its
middle or 1 m inside its longest wall). Plan positions are the same metres as everything in jk2map.json.

## References (refs.py)

`refs/` holds the user's photos and videos; `refs/frames/` the frames taken from videos (at scene changes, near
repeats dropped, at most 60 a video; `--every 2` for one every 2 s on slow pans). `build/refs.csv` numbers every
picture as on the sheets. `match` compares hue, brightness and contrast of a picture region with every game
texture (the first run fills `build/texture_stats.json`) and favours measured textures; it ranks, it doesn't choose.

## Texture manifest: `tex/<part>.json`

`{"slot": {"texture": "textures/kejim/kej_wall.jpg", "size": [w_m, h_m], "glow": opt, "tint": "#hex"}}`, written by
`textures.py set`. `size` is in game metres (pixels ÷ measured texels per metre). Each triangle gets a planar
projection centred on the slot's mesh: on walls the texture's width runs across and its height up; on floors and
ceilings its width along x, its height along y.

Fitting: size panel textures (consoles, doors) so whole copies fit the brush; tiling textures may be cut at
edges, but at least one whole tile must show. If a tile is taller than the wall, pick a smaller texture or change
the wall, don't rescale. Very dense textures (over 300 texels/m) are small decals: avoid them on big areas.

## How the map is made (build.py)

- **Visible geometry:** each part becomes an OBJ `misc_model` with `spawnflags 4` (lightmapped). GLB (x, up, −fwd)
  → Sculta (x, fwd, up) → placed → map units. OBJ is written Y-up for q3map2's loader.
- **Shaders** (`shaders/<name>.shader`): `$lightmap`, then the texture with `blendFunc GL_DST_COLOR GL_SRC_COLOR`
  (2 × texture × lightmap, so the bake can light past a texture's own brightness), plus a `glow` stage for glow
  maps. Lamps: `$whiteimage`, `rgbGen const`, `glow`, `q3map_nolightmap`.
- **Collision:** models don't collide, so invisible `system/clip` brushes are made from the same triangles:
  convex pieces become a brush each (over 30 planes: the 24 biggest plus the bounding box), pieces under 24 units
  their box, non-convex pieces voxels at 4 units merged into boxes. Plates on the floor (under 0.22 m) and tiny
  trim are skipped so the player doesn't snag. Props get a box if taller than 16 units.
- **Seal:** a 32-unit sky box around everything, or q3map2 reports a leak.
- **Entities:** `info_player_start`; per use spot a `trigger_multiple` (spawnflags 4 = use key, wait 1) →
  `target_teleporter` → `target_position`. Start and use spots go through `free_spot()`, which searches outward
  for a 36 × 36 × 70 box clear of all clip brushes (things under the 18-unit step don't count).
- **q3map2:** `-meta -metaadequatescore 0 -metagoodscore 0 -patchmeta -maxmapdrawsurfs 400000` (without the
  scores, many times too many draw surfaces), `-vis -fast`, `-light -fast -approx 0 -nocollapse -threads 1`
  (more threads crashed with a Bus error). q3map2's light is replaced by the bake.
- Writes `build/spots.json` (where start and use spots ended up) for check.py.

## The bake (bake.py)

1. **Re-chart:** q3map2 squashes lightmap coordinates of merged `misc_model` surfaces onto lines (black floors).
   Every flat piece gets its own rectangle at 16 units per texel; all pieces of a surface go on one 128 × 128
   page (coarser if needed); no surface goes over 1000 vertices.
2. **Light every texel:** hemisphere ambient + nearest lamps (no shadows; falloff 1/d^decay with a smooth cut-off
   at reach), Lambert ÷ π, ACES tone mapping at `exposure`, sRGB.
3. **Fit:** the game shows 2 × texture × lightmap; per texel the stored value best matches the wanted colour
   across 8 brightness samples of the texture (dark to bright).
4. Drawn side of a triangle: normal = (p2 − p0) × (p1 − p0).

Its JSON report: `texels`, `pages`, `clipped` (share of texels brighter than the game can store: lower
intensities or exposure if over ~0.05), `screen_median` (0–255 brightness; shipped interiors sit around 60–110),
`max_verts` (must be under 1000).

## Checks (check.py)

- `walk`: 2D flood fill over clip brushes between 18 and 64 units high, grown by the player's radius (15).
  Only 2D: stairs and ceilings aren't checked; `game` is the real check.
- `game`: console script with `com_maxfps 60` (without it `wait` frames are far too short). Per spot:
  `setviewpos`, `viewpos`, walk forward 60 frames, jump, land. Expect eye ≈ 62 above the floor, a walk over 20
  units, a jump rise, landing back near the walk height. Per use spot: no movement without use, at the target
  after use. Before blaming the map for a stuck spot, check the spot isn't inside a brush.
- Look at the screenshots: wrong textures, black or blown-out rooms only show there.

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| Player can't get through a doorway | Under 1.0 × 2.1 m at true scale, or a frame inside it: widen it in plan.json |
| A wall missing between rooms | A doorway's a and b lie on that wall's line: move them |
| `the map leaked` | Something reaches outside the sky box: a part placed far away (`at` in metres, not units) |
| Black floors or walls | Bake didn't run, or the surface has no lightmap (q3map2 `-nocollapse` missing) |
| Whole map too dark/bright | `lights.exposure`, ambient intensity, lamp intensities; look at `screen_median` |
| Light through walls | Lamp reach larger than its room |
| Texture missing (grey/white) | `textures.py set` path wrong; bsp.log lists shaders without image |
| Player stuck at a spot | Spot inside a brush, a doorway under 0.9 m at true scale, or trim at knee height; see walk.png |
| Use spot does nothing | `check.py game` row; the trigger is 0.9 m square at the spot as built (`build/spots.json`) |
| `Sculta did not report WT=ok NM=0` | A brush isn't closed or has degenerate size; fix the generator, don't turn off strict |
| Sculta merges two slots | Materials with equal parameters merge: give each slot a tiny roughness step (plan.py does) |
| `MAX_` errors in the game | Too many draw surfaces or shaders: fewer slots, fewer separate parts |
