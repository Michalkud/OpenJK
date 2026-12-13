# Sculta models → Jedi Outcast levels

A Claude Code skill and the scripts it points to: model a room or ship in Sculta from Python, texture it with
Jedi Outcast's own textures at the shipped levels' density, view it in three.js, then compile it into a playable,
co-op-loadable map lit like the viewer.

No game data is here: every script reads the textures and models from your own installed game files.

| Folder | What |
|---|---|
| `skill/` | The skill. Install: `cp -r skill ~/.claude/skills/jk2-sculta-maps` |
| `textures/` | Texture inventory and density (`scan.py`, `measure.py`), Vulkan normal maps (`normals.py`), the cockpit generators (`level.py` game detail, `gen.py` detailed model) |
| `viewer/` | The three.js viewer with the Vulkan renderer's glow ported (`vkfx.js`) |
| `example/` | The ship project's viewer (`index.html`, `look.js` film lighting), `md3.py` (game props), and `jk2map/`: the map build |

`example/jk2map/` expects to sit inside a project folder holding the viewer's GLBs, `tex/*.json` and `look.js`
(paths relative to `jk2map/..`), the q3map2 build at `tools/q3map2-src/netradiant-custom/install/q3map2` and the
game runs as laid out in `~/jedi-coop` (`xhn11-run`, `vk-run`). `skill/game-map.md` explains each step and the checks.
