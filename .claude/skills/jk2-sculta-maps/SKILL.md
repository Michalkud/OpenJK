---
name: jk2-sculta-maps
description: Use when making a Jedi Knight II (Jedi Outcast) level, room, ship or map piece from a Sculta model, when turning a Sculta/GLB model into a playable JK2 map (.map, q3map2, .bsp, pk3), when choosing the game's own textures or map objects for a model, or when a built JK2 map is dark, leaks, blocks the player or misses textures.
---

# JK2 maps from Sculta

## Overview

A Python generator writes a Sculta model. The scripts here turn it into a playable Jedi Outcast map:
game textures at the shipped levels' density, collision, entities, q3map2 compile, lighting baked from the
project's lamps, and a pk3. Then they check, in the game itself, that the player can walk and use everything.

**Core principle:** take scale, texture size and light from data (the game's levels, the project file), never
from guesses. Every guess so far looked wrong in the game.

All scripts are in `scripts/` next to this file; run them as `python3 <this folder>/scripts/<script>.py`.
`example/` is a complete small project (a hall, a side room, a balcony reached with the use key, a crate).

## Setup (once per computer)

1. **Python 3.9+** with `numpy` and `pillow`. **Node.js 18+** for Sculta.
2. **Jedi Outcast game data:** the `GameData/base` folder holding `assets0.pk3` etc. Only read, never changed.
3. **q3map2** from NetRadiant-custom (it knows `-game jk2`): https://github.com/Garux/netradiant-custom/releases
4. **Sculta:** in the project folder `npm i sculta-3d` (then the default `["npx", "sculta"]` works), or set a binary.
5. **Optional, for `check.py game|play`:** an OpenJO/OpenJK single-player executable.
6. Write `~/.config/jk2-sculta-maps.json` (or set `$JK2MAP_SETTINGS`). `python3 scripts/doctor.py` prints the
   format and says what is missing; `doctor.py <project>` also checks the project.

Never commit a project's `build/` or anything taken out of the game's pk3s (textures, sheets, screenshots).

## Workflow

1. **Project:** copy `example/` to a new folder. `jk2map.json` describes the level (reference.md has every key).
2. **Textures, once per project:** `textures.py scan <project>` (catalogue and numbered contact sheets
   `build/sheet_NN.png`), then `textures.py measure <project>` (`build/density.json`: texels per metre of every
   texture over all shipped levels). Seconds each; `build/textures.csv` and `density.json` can be copied between projects.
3. **Geometry:** a Python generator writes `build/<part>.sculta`, one brush per line, like `example/room.py`.
   `mat("slot")` names the slot a texture goes on. Read the language with `npx sculta spec`.
4. **Choose textures by looking:** Read the contact sheets, then `textures.py show <project> <id>` for full size
   and size in metres. Names lie: look. Prefer interior sets (`kejim`, `doomgiver`, `imp_mine`, `cairn`).
   `textures.py set <project> <part> <slot> <id> [--glow <path>] [--tint #rrggbb]` writes `tex/<part>.json`,
   sized from the measured density. A slot without an entry gets a plain game panel in the model's colour;
   an emissive slot without one becomes a glowing lamp surface.
5. **Props (optional):** `props.py sheets <project>` shows the game's map objects with sizes; add them to `props`.
6. **Lights:** list lamps in `lights.lamps` where the model has light fittings. The bake casts no shadows, so
   each lamp's reach must stay inside its room. Ambient and exposure set the overall level.
7. **Build:** `build.py <project>` → `build/zz_<name>.pk3`. It stops on a Sculta model that isn't watertight
   (`WT=ok NM=0`) and on a leak.
8. **Check, always, before calling it done:**
   - `check.py walk <project>`: every spot and use spot reachable from the start; Read `build/walk.png`.
   - `check.py game <project>`: per spot eye height, walking, jumping, landing; each use spot teleports only
     after use. Read `build/gametest/shots.png` for light and textures.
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

- Skipping `check.py`: a map that compiles says nothing about doors too narrow, use spots in walls or dark rooms.
- Choosing textures by file name, or sizing them by eye. Look at the sheets; let `set` size them.
- Light entities or q3map2's own light for brightness. The bake replaces it; change `lights` in jk2map.json.
- One lamp lighting two rooms through a wall: lower its reach.
- `start` and `use` spots inside furniture: build.py moves them to the nearest free place within 200 units
  and stops if there is none. Check spots are taken as given; put them in open floor.
- Testing a different map build than the one the player runs: copy the new pk3 and restart the game.
- Editing the game's own pk3s or folders. Only `build/zz_<name>.pk3` goes into the game's `base/`.

Details (every jk2map.json key, the texture manifest, how collision and the bake work, troubleshooting): reference.md.
