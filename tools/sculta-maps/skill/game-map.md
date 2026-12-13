# From the Sculta model to a playable JK2 map

Worked example: `~/jedi-coop/falcon-demo/jk2map/`. Copy its files into the new project's `jk2map/` and change only what is
project-specific (the parts list, lamps, start point, interactive spots). Don't rewrite them: each line in it fixes
something that went wrong.

| File | Does |
|---|---|
| `make.py` | Viewer GLBs + props → `build/fs/base/{maps/<name>.map, models/<name>/*.obj, shaders/<name>.shader}` and `build/shaders.json` |
| `build.sh` | make.py → q3map2 bsp/vis/light → `bake.py` → `build/zz_<name>.pk3` (about 4–8 min) |
| `bake.py` | Rewrites every lightmap with the browser viewer's own lighting, after laying out new lightmap coordinates |
| `walkcheck.py` | 2D flood fill over the clip brushes with the game's player size: which viewpoints the start can reach |
| `hidden-game.sh` | Runs the game with no window on the map with a console script: logs, positions, screenshots |
| `play-<name>.sh` | Starts it for the user (`vulkan` argument, `FULL=1` for fullscreen), own home path `jk2map/home` |

## How the map is made

- **Visible geometry:** each GLB part becomes one OBJ `misc_model` with `spawnflags 4`, which turns on lightmaps. UVs come
  from the viewer's `levelUV`, ported. Make the conversion from GLB (Y-up) to map (Z-up) in Python: `(x, y, z)` → `(x, −z, y)`.
  The OBJ is written as `(x, z, −y)` because q3map2's assimp loader turns it back.
- **Place parts the way the viewer does.** If `index.html` gives a part `at:`, offset it. If the GLB is already in
  place, add no offset. A wrong offset put a cockpit 15 m outside the ship, and only a screenshot showed it.
- **Shaders:** keep them in the project's own `textures/<name>/` folder. Use `$lightmap` with `rgbGen identity`, then the
  game texture with `blendFunc GL_DST_COLOR GL_SRC_COLOR` (2 × texture × lightmap, so the bake can light past the
  texture's own brightness). Glow maps are an added stage with `glow`. Plain lamps use `$whiteimage` with `rgbGen const`,
  `glow` and `q3map_nolightmap`. Names must stay under 64 characters, so shorten long ones with an md5 tail.
- **Collision:** the models don't collide. Add invisible `system/clip` brushes made from the same triangles:
  - Convex pieces become one brush each. If a piece has more than 30 planes, use its 24 biggest planes plus the bounding box.
  - Pieces under 24 units become their bounding box.
  - Non-convex pieces are voxelised at 4 units and merged into boxes.
  - Skip plates lying on the floor (under 8 × BIG) and fittings under the ceiling, so the player doesn't snag on them.
  - Put a slab under the whole deck. Around 17k brushes is fine.
- **Seal:** put a 32-unit `skies/space` box around everything, or q3map2 reports a leak.
- **Entities:**
  - `info_player_start` and every teleport target go through `free_spot()`, which finds the nearest spot clear of all
    clip brushes. A target position placed straight from the plan put the player inside a wall, stuck for good.
  - Things you press go on the use key: a `trigger_multiple` with `spawnflags 4` (USE_BUTTON) and `wait 1`, targeting a
    `target_teleporter`. The teleporter moves whoever pressed, so it works for the co-op guest too. Don't use
    walk-in `trigger_teleport` unless the user wants walk-in.

## Scale

Build at **`BIG = 1.5`**: map units per viewer metre = 64 / 1.8 × 1.5. At the true 1:1 scale (35.6 units/m), most
doorways and aisles made for the viewer's 0.22 m walker are narrower than the game's player. That player is 30 units
wide, 64 tall, steps up 18 and has a wide third-person camera. At 1:1, 14 of 17 rooms couldn't be reached. Keep textures
at 142 texels per built metre (`flat_size` divides by BIG).

## q3map2 settings that work (`build.sh`)

| Setting | Why |
|---|---|
| `tools/q3map2-src/netradiant-custom/install/q3map2 -game jk2`, `-fs_basepath build/fs -fs_basepath "~/Library/Application Support/OpenJO"` | The second base path is the installed game's data, read only |
| `-meta -metaadequatescore 0 -metagoodscore 0 -patchmeta -maxmapdrawsurfs 400000` | Without the scores, 149k draw surfaces; the game's limit per frame is about 65k. With them, about 20k |
| `-vis -fast` | Fine for a ship interior |
| `-light -fast -approx 0 -nocollapse -threads 1` | More threads crashed (Bus error). The light itself is thrown away and replaced by `bake.py` |
| Python 3.11 at `/opt/homebrew/opt/python@3.11/bin/python3.11` | `sh`'s `python3` has no PIL or numpy |

## Lighting: copy the viewer, don't relight

The user wants the game to look like the browser. Light entities with q3map2 came out at half the brightness of shipped
levels and nothing like the viewer, and turning up gamma or `_minlight` only made it flat. `bake.py` instead does the
viewer's sums for every lightmap texel:

- The nearest 12 lamps out of `FILM_LAMPS` (× `tune.lamps`), with decay 1.5 and a cut-off at reach × `tune.reach`
- The hemisphere fill (× `tune.fill`)
- Lambert shading divided by π, and the `weather()` grime
- ACES at exposure 1.05, sRGB and the `createGrade` colour grade

It then stores the value per texel that best fits 2 × texture × value, across the texture's 8 brightness samples.

- **Re-chart first.** On merged `misc_model` surfaces, q3map2 squashes the lightmap coordinates of many triangles onto a
  line, which shows as black floors and walls. `bake.py`'s `rechart()` gives every flat piece its own rectangle at
  16 units per texel. All pieces of one surface go on one 128 × 128 page, at a coarser resolution if needed, and no
  surface may go over the game's 1000 vertices. Expect around 175 pages and a 25 MB pk3.
- The triangle side the game draws is the clockwise one: normal = `(p2 − p0) × (p1 − p0)`.
- `make.py` writes `build/shaders.json`: what the viewer lights for each shader (film tint × texture samples, linear) and
  what the game multiplies there. Read the tints from `look.js` (`FILM_TINT`, `PROP_TINT`, defaults `#9c98a0` and
  `#b8b4bc`) the same way the lamps are read, so a change to the viewer carries over.
- It can't carry the viewer's contact shading, vignette or grain. Tell the user that.
- In `play-<name>.sh`, keep the Vulkan renderer's `r_ssr 0` and `r_ddgi 0`: both relight the scene away from the viewer.

## Checking it: in the game, with no window

Opening a game window for a check is still not allowed. `hidden-game.sh` runs the headless build (`vid_hidden 1`) and
needs no window. Check in this order and report each result:

1. **Build log:** no `MAP LEAKED`, no "Couldn't find image" for your own shaders, and bake's `max_verts` under 1000.
2. **`walkcheck.py`:** every viewpoint must be reachable at radius 15. It is only 2D, so it isn't the physics check.
3. **Load test with the guest:** `tools/xhn11/loopback-test.sh <xhn11 openjo_sp app> <free port> <map> 60 <workdir>`
   with the pk3 in `<workdir>/host/base` and `<workdir>/guest/base`. Look for `Server: <map>`, the guest's
   `COOP: game mode guest`, and no `ERR_DROP` or `Sys_Error`.
4. **Physics:** write a script that sets `com_maxfps 60` (without it `wait` frames are far too short), then for each
   room: `setviewpos x y z yaw`, `viewpos`, `+forward`/`wait 60`/`-forward`, then `viewpos`, a jump (`+moveup`/`wait 20`),
   and `viewpos` after landing. Read the positions from the log.
   - Standing eye height is 60–64 above the floor. A walk of 0 means stuck in a brush.
   - Before blaming the map, check that the test position isn't inside a brush: viewer viewpoints can sit closer to a
     wall than the game's player fits.
   - For each use-key spot, stand in it without pressing (nothing may happen), then `+use` (the position must jump to
     the target), then do the way back.
5. **Looks:** in the browser, `__visit(n)` then draw the canvas into a grid. In the game, use `setviewpos` at the same
   spot with `cg_fov 88`, `cg_drawGun 0`, `cg_draw2D 0`, `noclip` and `screenshot`. Put the two side by side, compare the
   centre crops' brightness and look at them. Eye heights differ by BIG, so match the framing, not the pixels.

The user's own game: `play-<name>.sh` copies the pk3 only when it starts. After a rebuild, tell the user to restart the
game, or ask before restarting it. Never kill their running game.
