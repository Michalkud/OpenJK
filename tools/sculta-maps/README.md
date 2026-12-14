# Sculta models → Jedi Outcast maps

The Claude Code skill `jk2-sculta-maps` lives in `.claude/skills/jk2-sculta-maps/`. Claude Code finds it by itself
when you work in this repository: ask it to make a Jedi Outcast level with Sculta.

It turns photos, videos or a floor plan of a place into a room plan, the plan into a Sculta model, and that into
a playable map: the game's own textures at the shipped
levels' density, collision, use-key teleports, q3map2 compile, baked lighting from the project's lamps, a pk3, and
checks in the game that the player can walk, jump and use everything.

Setup on a new computer (Python with numpy and pillow, Node.js, ffmpeg for videos, your Jedi Outcast game data, q3map2 from
NetRadiant-custom, a settings file): see `SKILL.md` there, or run

    python3 .claude/skills/jk2-sculta-maps/scripts/doctor.py

`example/` there is a complete small project. No game data is in this repository: the scripts read textures and
models from your own game files; keep anything built from them (a project's `build/`) and the reference pictures (`refs/`) out of git.
