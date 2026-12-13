---
name: jk2-sculta-maps
description: Use when making a Jedi Knight II (Jedi Outcast) level, room, ship or map piece from photos, videos, a floor plan or a Sculta model, when turning a Sculta/GLB model into a playable JK2 map (.map, q3map2, .bsp, pk3), when choosing the game's own textures or map objects for a model, or when a built JK2 map is dark, leaks, blocks the player or misses textures.
---

# JK2 maps from Sculta

## Overview

Photos, videos or a floor plan of a place become a room plan (`plan.json`); the plan, or a Python generator for
more detail, becomes a Sculta model. The scripts here turn that into a playable Jedi Outcast map:
game textures at the shipped levels' density, collision, entities, q3map2 compile, lighting baked from the
project's lamps, and a pk3. Then they check, in the game itself, that the player can walk and use everything.

**Core principle:** take scale, texture size and light from data (the game's levels, the project file), never
from guesses. Every guess so far looked wrong in the game.

All scripts are in `scripts/` next to this file; run them as `python3 <this folder>/scripts/<script>.py`.
`example/` is a complete small project from a plan (a hall, a side room, a balcony reached with the use key, a crate).

## Setup (once per computer)

1. **Python 3.9+** with `numpy` and `pillow`. **Node.js 18+** for Sculta.
2. **Jedi Outcast game data:** the `GameData/base` folder holding `assets0.pk3` etc. Only read, never changed.
3. **q3map2** from NetRadiant-custom (it knows `-game jk2`): https://github.com/Garux/netradiant-custom/releases
4. **ffmpeg** for videos. **Sculta:** in the project folder `npm i sculta-3d` (then the default `["npx", "sculta"]` works), or set a binary.
5. **Optional, for `check.py game|play`:** an OpenJO/OpenJK single-player executable.
6. Write `~/.config/jk2-sculta-maps.json` (or set `$JK2MAP_SETTINGS`). `python3 scripts/doctor.py` prints the
   format and says what is missing; `doctor.py <project>` also checks the project.

Never commit a project's `build/` or anything taken out of the game's pk3s (textures, sheets, screenshots).

## From photos and videos to a plan

The output must be a map the player can walk through, so the plan is about rooms, sizes and openings first,
looks second. Put the user's photos and videos in `<project>/refs/` (local only: never commit or publish them).

1. `refs.py frames <project>` (videos → frames at scene changes), then `refs.py sheets <project>`. Read every
   sheet: which rooms there are, how they connect, what is in each one. Write `refs/notes.md`: per room the
   pictures that show it (ids), its shape, size, height, openings, furniture, lights, surfaces and colours.
2. **Measure from things of known size** in the pictures, never by feel: doors 2.0–2.1 m high and 0.8–0.9 m
   wide, people 1.7–1.8 m, stair steps 0.17–0.2 m, chair seats 0.45 m, tables 0.75 m, floor and ceiling
   tiles 0.6 m, bricks 0.065 m a course, counting tiles or panels along a wall. Write which object gave each size.
   Cross-check a room from two pictures. A floor plan picture: trace the outlines in pixels, set `scale` from
   one known length (metres per pixel) and `flip_y: true`.
3. Write `plan.json` (reference.md): rooms as outlines with floor height and ceiling height, doorways as
   two points on a wall, stairs, boxes for furniture and platforms, lamps where the pictures show light
   fittings. Doorways at least 1.0 m wide and 2.1 m high at true scale, or the player can't pass.
4. Things a box can't make (arches, curved hulls, machinery): add a part with a Python generator
   (`"generate"`), placed in the same metres.
5. Map each spot to the picture taken there (`"refs": {"Hall": "refs/frames/x_0012.jpg"}`): `check.py game`
   then puts picture and game side by side.

## Workflow

1. **Project:** copy `example/` to a new folder. `jk2map.json` describes the level, `plan.json` the rooms
   (reference.md has every key). Start with "From photos and videos" above when there are pictures.
2. **Textures, once per project:** `textures.py scan <project>` (catalogue and numbered contact sheets
   `build/sheet_NN.png`), then `textures.py measure <project>` (`build/density.json`: texels per metre of every
   texture over all shipped levels). Seconds each; `build/textures.csv` and `density.json` can be copied between projects.
3. **Geometry:** a `"plan"` part is turned into `build/plan.sculta` by `plan.py` (also writing the plan's
   lamps and a spot per room). Extra detail: a Python generator writing `build/<part>.sculta`, one brush per
   line, `mat("slot")` naming the slot a texture goes on. Read the language with `npx sculta spec`.
   `npx sculta render --scene --out build/x.png build/x.sculta` gives a quick picture to compare with the refs.
4. **Choose textures by looking:** Read the contact sheets, then `textures.py show <project> <id>` for full size
   and size in metres. Names lie: look. With photos, `refs.py match <project> <ref id> x0 y0 x1 y1` lists game
   textures close to a surface's colour and contrast: a list to look at, not a choice. Prefer interior sets
   (`kejim`, `doomgiver`, `imp_mine`, `cairn`).
   `textures.py set <project> <part> <slot> <id> [--glow <path>] [--tint #rrggbb]` writes `tex/<part>.json`,
   sized from the measured density. A slot without an entry gets a plain game panel in the model's colour;
   an emissive slot without one becomes a glowing lamp surface.
5. **Props (optional):** `props.py sheets <project>` shows the game's map objects with sizes; add them to `props`.
6. **Lights:** plan lamps go in by themselves (`"lamps": ["build/plan.lamps.json"]`); add others in `lights.lamps`. The bake casts no shadows, so
   each lamp's reach must stay inside its room. Ambient and exposure set the overall level.
7. **Build:** `build.py <project>` → `build/zz_<name>.pk3`. It stops on a Sculta model that isn't watertight
   (`WT=ok NM=0`) and on a leak.
8. **Check, always, before calling it done:**
   - `check.py walk <project>`: every spot and use spot reachable from the start; Read `build/walk.png`.
   - `check.py game <project>`: per spot eye height, walking, jumping, landing; each use spot teleports only
     after use. Read `build/gametest/shots.png` for light and textures, and `compare.png` against the refs.
   - Fix and rebuild until every row says ok. Then `check.py play <project>` for a person to play.

## Scale and limits

| Fact | Value |
|---|---|
| Player | 64 units tall = 1.8 m (35.56 units/m), 30 wide, steps 18 units, eye 60–64 above the floor |
| `units_per_metre` | 35.56 is true scale. Rooms modelled tight (ships, film sets) are too narrow for the player: the Falcon needed 53.3 (×1.5) |
| Sculta axes | Z up, metres. The scripts convert; never pre-rotate the model |
| Shader names | under 64 characters (build.py shortens its own) |
| Draw surfaces | about 65 000; one surface at most 1000 vertices (the bake keeps under) |
| Detail | flat brushes, 8–12-sided round parts; detail is in the textures. Light fittings: thin emissive brushes |

## Common mistakes

- Sizes from the pictures by feel. Every size comes from a known object in a picture, written in the notes.
- Modelling only what the camera saw: close the rooms the pictures half show, so the map is sealed and walkable.
- Doorways and corridors at photo size that the player can't pass: widen them, or raise `units_per_metre`.
- Skipping `check.py`: a map that compiles says nothing about doors too narrow, use spots in walls or dark rooms.
- Choosing textures by file name, or sizing them by eye. Look at the sheets; let `set` size them.
- Light entities or q3map2's own light for brightness. The bake replaces it; change `lights` in jk2map.json.
- One lamp lighting two rooms through a wall: lower its reach.
- `start` and `use` spots inside furniture: build.py moves them to the nearest free place within 200 units
  and stops if there is none. Check spots are taken as given; put them in open floor.
- Testing a different map build than the one the player runs: copy the new pk3 and restart the game.
- Editing the game's own pk3s or folders. Only `build/zz_<name>.pk3` goes into the game's `base/`.

Details (every jk2map.json key, the texture manifest, how collision and the bake work, troubleshooting): reference.md.
