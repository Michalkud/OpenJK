# Bot jumps between navmesh pieces: a jump module, a test world, a learned model and a browser view

## Why

Since 357 the co-op has a navigation mesh per map (Recast/Detour, `code/coop/coop_navmesh.*`). It is made of
separate pieces where only a jump joins them: a ledge, a gap, a crate, a higher floor. The bots today jump by
hand-written rules: the link hop and the straight `jump`/`gap` modes in `codeJK2/game/g_coop_bot.cpp`, and in
`tools/bot/walkmap.py` fixed limits such as a rise of up to 48 and a gap of 48 to 96. Those rules miss jumps (above all
Force jumps, where holding the jump key longer goes higher) and are mixed into the walking code.

The user wants the bots to be able to jump through levels. For any two navmesh pieces, the system must know three
things:

- where on the first piece to take off;
- which way and how fast to run;
- how long to hold the jump key (space).

A model learns this in a 3D test world outside the game, and the game uses it. At the end, a browser page shows the
3D test levels and the learning, so the user can see how the bots learned.

## Decisions the user made

- The approach: an exact jump simulator outside the engine, brute-force labels from it, a small neural network
  trained on those labels, and every jump the model proposes checked by the simulator before it is used. (The short
  spec of 2026-12-12, approved with "Yes".)
- The jump code is taken out of the bot code into its own module.
- The test level is our own 3D world, built outside the engine, with navmeshes at several heights.
- The builder chooses the learning algorithm, picking the one that trains fast. (Our pick: below.)
- At the end, a browser view of the 3D level and of the learning.

## Goals

1. **Jump module.** `code/coop/coop_jump.{h,cpp}` is a pure module with no engine headers, like `coop_navmesh`. It holds:
   - the game's ground and air movement and its jump rules, copied from `bg_pmove.cpp`:
     - jump velocity 225;
     - gravity 800;
     - ground acceleration 12, air acceleration 4;
     - friction 6, stop speed 100;
     - Force jump while the key is held: `forceJumpHeight` {32, 96, 192, 384} and `forceJumpStrength` {225, 420, 590, 840}, from the `PM_CheckJump` hold branch;
   - a player box sweep against a collision world, through an interface with two back-ends: the test world's boxes,
     and a level's solid brushes (`coopNavGeometry_t` planes, which the navmesh worker thread can use);
   - a **jump plan** `{takeoff, run-up start, yaw, run speed, hold ms, landing, Force level}` and an **executor** that
     turns a plan into the bot's per-frame inputs (forward, yaw, upmove). The bot's existing link-hop and straight-jump
     code calls the executor instead of its own jump timing.
2. **Calibration against the real engine.** A new bot command `bot_jumpplan <plan>` makes a headless bot do one
   plan. A script runs a set of plans on real maps and compares where the bot lands with where the module says.
   - The plans cover a normal jump, each Force level, and short and long holds.
   - **Done when:** the landing is within 8 units horizontally and the highest point within 4 units, for at least
     95% of the plans.
   - The runs use both sides, host and guest. Memory `test-on-client` says every co-op test runs as the guest too.
3. **Test world.** A seeded generator makes small random 3D levels out of boxes:
   - floors, platforms at several heights, gaps, ledges, steps and towers within Force-jump reach;
   - low ceilings, walls and pillars that block a jump arc;
   - narrow landings.

   Each level goes through the existing navmesh builder. A new `CoopNav_BuildGeometry` entry takes a
   `coopNavGeometry_t` built from `CoopNav_AddBox`, so the BSP parser is not needed. The navmesh pieces and their
   boundary edges are then extracted.
4. **Teacher (exact labels).** For each pair of pieces within reach:
   - **Search:** try takeoff points every 8 units along the source's boundary edges, and run directions around the
     line to the target. Try run speeds from a stand up to full run, limited by the run-up length the source piece
     really has. Try hold times from 0 up to the Force cap, one client frame apart. Simulate each try.
   - **Success:** the box lands standing on the target piece's surface and does not hit a ceiling in a way that ends
     the jump short. It must not take fall damage, and it must keep at least 8 units of landing margin from the
     target's edge.
   - **Label:** feasible or not, plus the best plan: the shortest hold, the slowest run, and the most landing margin.
5. **Model.**
   - **Input:** the jump's shape in a frame aligned to the jump:
     - horizontal distance, height difference, and landing depth (how much floor is past the near edge);
     - run-up length available;
     - a profile of what stands between the two pieces: obstacle and ceiling heights at about 8 points along the line;
     - the Force level.
   - **Output:** probability the jump can be made, run speed, hold ms, and the landing offset.
   - **Network:** a small MLP (two or three layers of 64), trained with PyTorch on this Mac (`python3.11`, torch 2.6
     with Apple GPU).
   - **Export:** a few kB of weights in a file the game loads. A hand-written C++ forward pass lives in `coop_jump`,
     so the game DLL gets no new library, on Mac or Windows.
6. **In the game.**
   - After the navmesh is built, on the same worker thread, the model proposes jumps between nearby pieces. The
     module's simulator checks the best few of each against the level's own brushes.
   - Checked jumps become Detour off-mesh connections, with their plans in a side table.
   - They are kept in the navmesh cache (`COOPNAV_VERSION` goes up).
   - The N view draws them as arcs.
   - Without a model file, the teacher's search runs instead (slower, same result).
7. **Browser view** (served by `tools/bot/dashboard.py` as a new page, or standalone; the builder's call):
   - **3D level:** the test level's boxes, its navmesh pieces coloured by height, and the jump links as arcs:
     - green: checked;
     - red: proposed by the model but refused by the simulator;
     - grey: found by the teacher but missed by the model.

     Orbit, zoom, and click a link to see its plan (takeoff, run speed, hold ms) and a figure flying the arc.
   - **Learning:** live while training, from per-epoch files the trainer writes:
     - loss and accuracy curves;
     - recall against the teacher, and hold-time error in ms;
     - an epoch slider that redraws the level's arcs as the model saw them at that epoch, showing how the bots
       learned;
     - the teacher's tries for one jump, many arcs with the good one picked out.
   - **Real maps:** the same 3D view loads a game map's navmesh and its checked jump links, exported by
     `CoopNavTool`.

## Non-goals

- Bots walking the navmesh (`bot_goto` on Detour) stays parked in issue #20. This work makes the jump links that #20
  will use. It proves them by doing single planned jumps (goal 2), not by whole routes.
- Moving platforms, lifts and elevators (issue #13), swimming, ladders, wall runs and flips.
- Any change to the player's own movement or to the network protocol.
- Reinforcement learning. A network that presses keys frame by frame is slow to train, unstable, and unneeded when the
  physics is exact and can be labelled by search.

## Anti-goals (failure even if it works on paper)

- A jump link in the game that the bot cannot do. Every link must pass the simulator check against the real level,
  and the simulator must pass calibration (goal 2).
- A slower level start. Jump links are built on the navmesh worker thread and cached. A cache hit adds no time; a
  fresh build adds at most 1 s on the biggest campaign map.
- New run-time dependencies in the game DLL (no ONNX, no torch), or anything the Windows mingw build cannot compile.
- Game windows during tests. Everything runs headless.

## Constraints

- Builds run with `nice`. Only our own processes get killed. Headless tests only. Nothing in the user's install, home,
  or `bot-app` is touched while they play.
- The module stays engine-free and unit tested in `CoopTests`. Only the affected tests run during development; the
  full suite runs once at the end (CLAUDE.md).
- Fable reviews the work before it is merged (memory `model-roles`).
- The game's client frame length decides how finely the hold time can be set. Calibration measures the real frame
  step the bots run at, and the simulator uses it.

## Approaches considered

1. **Exact simulator → brute-force labels → small MLP, every proposal checked by the simulator** (picked). Labels are
   exact and cheap, millions a minute in C++. The network trains in minutes. The check means a model mistake costs a
   missed jump, never a broken one. The network's job is speed: picking which edges and holds to check, out of a
   search too big to run in full at every level load.
2. **Reinforcement learning on frame-by-frame key presses.** It needs hours of training and is hard to make reliable.
   It learns physics we already have exactly. Ruled out.
3. **No model: the teacher's search at every level load.** Exact, but it searches every edge pair, every hold and
   every speed: too slow for a level start on big maps. It stays as the fallback and the source of labels.

Gradient-boosted trees were also weighed against the MLP. They are as fast to train, but harder to run inside the game
without a library, and they give stepped, not smooth, hold times. The MLP wins on embedding.

## Where things go (our call)

| Path | Contents |
|---|---|
| `code/coop/coop_jump.{h,cpp}` | Simulator, plan, executor, model forward pass |
| `code/coop/coop_jumplinks.{h,cpp}` | Candidate pairs, features, model + check, Detour off-mesh links |
| `code/coop/coop_navmesh.*` | `CoopNav_BuildGeometry`, off-mesh links in build and cache |
| `tests/coop/test_jump.cpp` | Unit tests: simulator against hand-worked jumps, executor, forward pass equals torch within 1e-4 |
| `tests/coop/jumplab.cpp` → `CoopJumpLab` | Level generator from seed, navmesh, teacher, dataset files, export of a level and its links for the viewer |
| `tools/coop/jumplab/` | `train.py` (torch, per-epoch snapshot files, weights export), `viewer/` (three.js page), the calibration script |
| `codeJK2/game/g_coop_bot.cpp` | Jump timing moved into `coop_jump`'s executor; new `bot_jumpplan` |
| `codeJK2/game/g_coop_nav.cpp`, `cg` | Load the model file, N view arcs |

Branch: `jumplab` (worktree `wt/jumplab`, from `bot` at a90b55d0).

## Success

| Check | Target |
|---|---|
| Calibration | 95% of plans land within 8 units, apex within 4 units, host and guest |
| Test world, held-out levels | Model + check finds ≥ 95% of the teacher's jumps; 0 checked links fail on re-simulation |
| Hold time | Within one client frame of the teacher's on ≥ 90% |
| Real maps | Jump links appear between pieces on kejim_post, artus_mine and yavin_trial. A headless bot (host and guest) does a sample of 10 per map with `bot_jumpplan`, and ≥ 9 land. Level start: no added time on a cache hit, ≤ 1 s on a fresh build |
| Browser | The 3D level, links, plan details, learning curves and epoch slider work, live during a training run |

## Calls made after the builder check (ours; the user can override)

1. **The bots' current jumps keep their behaviour.** The link hop and the straight jump move into `coop_jump`'s
   executor without changing what they do. The executor has two ways to end the hold:
   - a fixed number of ms (the plan's hold);
   - holding until a height is reached, capped at the plan's ms. This is how the link hop works today.

   A plan carries both. Links on the navmesh use the height-based way, which also copes with frame jitter. The
   playbooks the guest campaign uses must pass as before. `walkmap.py` and `offgraph` stay as they are; switching them
   over belongs with #20.
2. **Which pairs count.**
   - Any two surfaces in different connected pieces, if they are within reach.
   - Two places in the same piece, only when walking between them is at least 3× longer than the jump, and at least
     256 units longer. These are real shortcuts, like jumping up a ledge instead of going round by the stairs.

   The 95% recall target is measured over these pairs.
3. **Which plan the teacher keeps.** The landing margin must be at least 8 units. Among the plans that meet it, the
   teacher keeps the shortest hold, then the slowest run, then the largest margin.
4. **Game speed.** Plans and links are made for normal speed (1x), which is how the game is played. Calibration and
   the real-map jump tests run at 1x. 8x test runs use the height-based hold. A jump that fails at 8x is rerun at 1x,
   as memory `fast-headless-tests` already says.
5. **Force level.**
   - Each link records the lowest Force level that makes it, and is used by players at that level or above. The hold
     ends by height, so a higher level does not overshoot.
   - Links are built once for all levels, not once per level. Each pair is checked from its lowest workable level up.
   - `bot_jumpplan` can set the bot's Force level for the test, because kejim_post and artus_mine may start with no
     Force.
6. **The model is compiled in.** The weights are a generated C++ header in `code/coop/`, so host and guest always
   have the same model and the Ally updater needs no new file. The model's hash goes into the navmesh cache key, so a
   new model rebuilds the cached links. Host and guest each build their own links, from the same code. The no-model
   fallback is only for development and is outside the 1 s budget.

## Left to the builder

- The exact feature set, network size and loss weights, provided the targets above are met.
- The level generator's mix of shapes, and how many levels to train on.
- The fall-damage threshold, read from the game's landing code.
- How far apart two pieces may be and still be tried, from the highest Force jump and the longest run.
- Three.js through a pinned CDN or vendored; the viewer's layout.
