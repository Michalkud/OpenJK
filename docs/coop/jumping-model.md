# Jumping model for the co-op bots: what the prototype found, and how to put it in the game

Status 2026-12-12. Branch `jumplab` (worktree `wt/jumplab`, from `bot` at a90b55d0). The prototype is in
`tools/coop/jumplab/proto/`. Nothing in the game uses it yet.

This document replaces neither the design (`docs/superpowers/specs/2026-12-12-jump-learning-design.md`) nor the old
plan (`docs/superpowers/plans/2026-12-12-jump-learning.md`). Both were written before the prototype. Section 2.12
says what still holds from them; section 6 is the updated task order. A developer should be able to build the in-game
part from this file alone.

---

## 1. Goal and summary

The co-op bot (`codeJK2/game/g_coop_bot.cpp`) moves through a level over the NPC waypoint graph plus measured extra
links (`g_coop_botlinks.cpp`). It jumps by hand-written rules. These rules miss many jumps, above all Force jumps,
where holding the jump key longer goes higher.

The jump model answers one question. Given a takeoff spot on one piece of floor and a target piece, can the bot jump
there, and if so, how? "How" means:

| Output | Meaning |
|---|---|
| feasible | probability that some jump from this spot lands on the target |
| run speed | horizontal speed at takeoff, 0–250 units/s |
| facing (yaw) | take off along the line to the aim point, or turned −50, −25, +25 or +50 degrees from it |
| hold time | how long to hold jump, in ms (this decides the height of a Force jump) |
| turn time | for a turned takeoff: 150 or 350 ms after takeoff, start steering toward the aim point |

The model is a small network (MLP). It is fast but not always right. So every answer is checked by an exact jump
simulator before the bot uses it. The network proposes; the simulator verifies. A model mistake costs a missed jump,
never a jump that fails in the game. This rule must stay in the game version.

---

## 2. What was built and learned

### 2.1 The prototype files

| File | What it is |
|---|---|
| `tools/coop/jumplab/proto/sim.py` | Random box levels (`gen_level`), standable pieces (`pieces`), candidate jumps (`candidates`), the 24 features (`features`), a torch-batched jump simulator (`simulate`), the teacher (`teach_level`, `teach_levels`), the plan check (`plan_check`) |
| `tools/coop/jumplab/proto/gen.py` | Teacher data for a seed range, written as `.npz` (X features, Y labels, seed) |
| `tools/coop/jumplab/proto/train.py` | The network, the loss, training on CUDA, MPS or CPU, per-epoch files for the viewer, `model.pt` at the end |
| `tools/coop/jumplab/proto/farm.py` | Spreads data generation over several computers; can also train on a remote GPU |
| `tools/coop/jumplab/proto/serve.py`, `viewer/index.html` | The 3D view of the showcase levels and of the model's jumps per epoch |
| `viewer/farm.html` | The farm dashboard (per computer: workers, GPU/CPU use, levels per second) |
| `tools/coop/jumplab/proto/gamelevel.py`, `viewer/gamelevel.html` | Reads a real level's BSP brushes and standable surfaces, and shows them in 3D (commit d921873c). Work on farm jobs that label real levels (`gamesim.py`) was in progress when this was written |

### 2.2 Physics in the simulator

The constants were copied from `codeJK2/game/bg_pmove.cpp`, `bg_public.h` and `wp_saber.cpp`:

| Constant | Value | Source |
|---|---|---|
| `JUMP_VELOCITY` | 225 | `bg_public.h` |
| gravity | 800 | `g_gravity` |
| `pm_accelerate` (ground) | 12 | `bg_pmove.cpp` |
| `pm_airaccelerate` | 4 | `bg_pmove.cpp` |
| friction | 6 | `ps.friction` (`g_client.cpp`, `g_active.cpp`) |
| `pm_stopspeed` | 100 | `bg_pmove.cpp` |
| run speed | 250 | `g_speed` |
| `forceJumpHeight` | {32, 96, 192, 384} | `wp_saber.cpp` |
| `forceJumpStrength` | {225, 420, 590, 840} | `wp_saber.cpp` |
| player box | x, y ±16; z −24..40 around the origin | feet space 0..64 in the sim |
| frame | 16 ms | assumed, not measured (see 2.11) |

The Force-jump hold follows the `METROID_JUMP` branch of `PM_CheckJump`. In the air, while rising, with jump held and
Force level H/S > 0:

    vz = 225 + (H - cur) / H * S / 10      while cur < H      (cur = feet z - takeoff z)
    vz = 0                                 once cur >= H

The sim gives no Force push on the jump frame itself. An early version did, and that was treated as a bug and fixed.
Section 2.11 questions this fix.

Checked: a standing full-hold jump peaks at 31.6, 99.4, 193.8 and 384.9 units for Force levels 0–3. The game's limits
are 32, 96, 192 and 384.

The order inside one sim frame (`simulate`) is:

1. Decide whether jump is held.
2. Jump if on the ground and jump is newly pressed.
3. Pick the steering direction.
4. Apply the Force hold.
5. Apply ground friction and acceleration, or air acceleration.
6. Apply gravity with a half step, as in `PM_StepSlideMove`.
7. Move axis by axis against the boxes.
8. Check for floor under the feet.

There is no step-up, no slide along slopes, and no ground trace.

### 2.3 Test levels, pieces and candidates

- **Levels (`gen_level(seed)`)** have a 2048² floor at z 0, plus:
  - 6–13 platforms 48–320 wide at heights 16–400, some stacked into towers;
  - 0–3 walls or pillars;
  - 0–2 low roofs.

  Everything is an axis-aligned box.
- **Pieces (`pieces`)** are box tops at least 32×32 with 64 units of headroom somewhere on them.
- **Pairs.** For each pair (takeoff piece A, target piece B) with B's top between −300 and +420 relative to A, and a
  horizontal gap of at most 600 (`REACH`, raised from 420 so that Force 3 jumps with a full run are tried):
  - **Jump spots** (`takeoff_spots`): the point of A nearest B; a random point of B clamped back onto A; the middles of
    B's sides pushed out 48; and one random spot of A within 260 of B. All spots are inset 16 from A's edges, and
    near-duplicates within 24 are dropped.
  - **Aim:** the nearest point of B, pushed 40 into B, or B's middle if B is small.
  - **Drops:** when B lies under A, step off the middle of each of A's sides (16 in from the edge), aiming 48 past
    the edge (`DROP_OUT`).
  - At most 4 spots per pair.

### 2.4 The teacher (exact labels)

`teach_level` brute-forces every candidate at every Force level 0–3. It tries every combination of:

| Variable | Values |
|---|---|
| run speed | {0, 90, 170, 250}, but only speeds reachable over the run-up (`speed_after(runup)`) |
| hold | Force 0: one frame. Force 1–3: none, or hold until the feet are 12, 40 or 90 above the target top (`CLEARS`; height-based hold, capped at 1500 ms) |
| steering (`STEERS`) | straight; or take off yawed ±25° or ±50° from the line to the aim, then steer toward the aim from 150 or 350 ms after takeoff (moving jumps only) |

A try counts as a success when all three hold:

- it landed on the target piece, `|z − top| ≤ 1`;
- the landing margin is at least 8 (`on_piece`). The margin is how far the 32-wide player box overlaps the piece at
  its nearest edge, so the feet centre may be up to 8 units outside the piece;
- the impact speed is at most 700 (`MAX_IMPACT`, roughly a 300-unit fall).

**Best plan** (sort key in `teacher_label`):

1. shortest hold (Force 0 counts as 0);
2. straight before steered;
3. slowest run;
4. largest margin.

The label stores the hold the height rule actually produced, in ms, so the network learns hold time, not a height.

### 2.5 The 24 features (`sim.features`)

All values are divided by 256. The takeoff spot's feet z is z0. A "column" is a 32×32 footprint (±16) at a point on
the line from the takeoff to the aim.

| Index | Feature | Exact definition in the prototype |
|---|---|---|
| 0 | dist | Jump: horizontal distance from the takeoff to the nearest point of the target rectangle. Drop: the constant 16 |
| 1 | dz | target top − takeoff top |
| 2 | landDepth | Jump: from the target's point nearest the takeoff (+0.5 along dir), how far along dir stays inside the target, max 400. Drop: the same from takeoff + 16.5·dir |
| 3 | runup | how far back along −dir from the takeoff stays inside the takeoff piece, capped at 400 |
| 4–11 | obstacle heights | at t = (k + 0.5)/8, k = 0..7, along takeoff→aim: the highest top − z0 of boxes overlapping the column whose bottom is below z0 + 72 and whose top − z0 is below 600. −256 if none; clamped to [−256, 600] |
| 12–19 | ceiling heights | at the same points: the lowest bottom − z0 of boxes overlapping the column whose bottom is above z0 + 8. Capped at 512 |
| 20–23 | Force level | one-hot, levels 0–3 |

A quirk to keep for parity, and fix at the next retrain: a box whose top is 600 or more above z0 is ignored by the
obstacle profile, so it is not counted as 600 (`if b[5] - z0 < 600`).

### 2.6 The network

| Item | Value |
|---|---|
| Layers | Linear 24→128, ReLU, 128→128, ReLU, 128→128, ReLU, 128→10 (`train.Net`) |
| Size | 37,120 multiply-adds per query, ~37.5k parameters, ~150 KB as float32 |
| Input normalisation | `x' = (x − mu) / sd`, where mu and sd are the training set's mean and std (+1e-3). For the 4 one-hot columns, mu = 0 and sd = 1 |
| Optimiser | AdamW (lr 3e-3, weight decay 1e-4); OneCycle schedule, or warm-up plus cosine with `--grow`; batch 4096 (8192 on the farm GPU) |
| Loss | BCE(feasible) + 2·L1(hold/1000) + L1(speed/250) + 0.5·CE(yaw class) + 0.3·CE(turn class). The terms after BCE use only feasible rows; the turn term uses only steered rows |

Outputs (10 floats):

| Index | Output | Use |
|---|---|---|
| 0 | feasibility logit | p = sigmoid; p > 0.5 means "can do" |
| 1 | hold / 1000 | hold ms = max(0, out·1000) |
| 2 | speed / 250 | speed = clamp(out·250, 0, 250) |
| 3–7 | yaw class logits | over `YAWS` = {0, −50, −25, +25, +50} degrees |
| 8–9 | turn class logits | over `TURNS` = {150, 350} ms |

**Proposal rule (`train.propose`).** Take the lowest Force level with p > 0.5. Use its hold, speed, top yaw (keeping
the second-best yaw as a fallback) and turn class.

**Saved model.** `train.py` saves a checkpoint after every epoch, so a crash loses at most one epoch:

- `RUN/ckpt-NNN.pt`, one per epoch;
- `RUN/model.pt`, the latest epoch;
- `RUN/best.pt`, the epoch with the lowest validation loss so far. Export this one (3c).

Each is a dict `{state, mu, sd, epoch, valLoss, acc, trainRows, time}`, written to a `.tmp` file and then renamed
(with retries, because Windows can lock the target for a moment).

- **Keys:** `f.0.weight` [128, 24], `f.0.bias` [128], `f.2.weight` [128, 128], `f.2.bias`, `f.4.weight` [128, 128],
  `f.4.bias`, `f.6.weight` [10, 128], `f.6.bias` [10]. Weights are [out, in].
- **mu and sd** are numpy float32 arrays of 24. Torch 2.6 refuses them with its default `weights_only=True`, so load
  with `torch.load(path, map_location="cpu", weights_only=False)`. This was checked.

### 2.7 The check (network proposes, simulator verifies)

`train.check` simulates each proposal with time-based holds and tries six variants in order:

1. the plan;
2. hold − 1 frame;
3. hold + 1 frame;
4. speed × 0.9;
5. speed × 1.1 (max 250);
6. the second-best yaw.

The first variant that lands is kept. If none lands, the jump is "refused".

### 2.8 Results

**The big run.** About 5.4 million training questions from about 20,000 random levels. The validation set is 200
levels, about 66,000 questions. Figures at epoch 17 of 30:

| Measure | Value |
|---|---|
| Feasibility accuracy | 97.2% |
| Recall (teacher can, model says can) | 96.9% |
| Precision | ≈ 97.6% |
| Hold time error, median | ≈ 1–2 ms |
| Hold within one 16 ms frame | 91% |
| Takeoff direction (yaw class) right | 90% |
| Showcase level 9001, checked jumps | 89 work, 1 refused, 0 missed, of 90 the teacher can do |

- **Plateau.** Accuracy stopped improving from about epoch 14. Epoch 22 gives the same figures (accuracy 97.2%,
  recall 96.8%, 91.9% within a frame). More epochs do not help; more or new data, or a wider network, might.
- **Speed.** About 37k multiply-adds per query, so plain C++ inference takes about 10–20 µs. No library is needed.

**Infrastructure:**

- **Farm.** `farm.py serve` coordinates on the Mac (port 8793, with a dashboard). Workers on other PCs download
  `sim.py`, simulate on CUDA or the CPU, and send `.npz` shards back. One worker is a PC with an RTX 3070.
- **Remote training.** `farm.py work … --train` trains on that GPU. It runs `train.py --grow`, which takes in new data
  files every epoch, and uploads its progress to the Mac's run folder.
- **3D view** (port 8792). It shows the level and the model's jumps per epoch:
  - green: works;
  - red: refused;
  - grey: missed;
  - dashed: no jump.

**Real level.** `gamelevel.py kejim_post` reads:

- 6020 solid brushes, of which only 2741 (46%) are plain axis-aligned boxes;
- 3183 standable surfaces (normal z ≥ 0.7, with room for the 64-high box over at least one sample point).

### 2.9 What failed and was fixed in the prototype

- **Jump-frame push.** The Force push on the jump frame was removed (but see 2.11).
- **Reach.** Gaps over 420 were never tried. `REACH` is now 600 and drops from a platform onto what lies under it are
  candidates.
- **Missed direction changes.** Straight-only labels missed jumps around corners. Yawed takeoffs with a later turn
  were added.
- **Slow teacher.** The teacher was too slow per level on the CPU. Several levels now go into one simulator batch
  (`teach_levels`, padded with `PAD_BOX`), and the work is spread over GPU and CPU workers and the farm.
- **Stale showcase.** A remote trainer could show a showcase made by an older `sim.py`. It now remakes the showcase
  when the candidate count differs.

### 2.10 Limits of the prototype

- **Boxes only.** The sim collides with axis-aligned boxes only. Real levels are 54% other brushes, plus patches
  (curves) and movers.
- **Random levels.** All training data comes from random box levels. No real level has been labelled.
- **Missing movement.** There are no slopes, steps (STEPSIZE 18), patches or movers in the sim.
- **Unchecked against the game.** Nothing has been compared with the real game. No landing has been compared and no
  frame time has been measured.
- **Rectangle features.** The features assume rectangular pieces (box tops). The game has navmesh polygons.

### 2.11 Differences from the game found while writing this document

These come from reading `bg_pmove.cpp`. `docs/coop/jump-physics.md` confirms all seven from the code, with
`file:line` references, the per-usercmd algorithm and the exact change to `sim.py` for each; read it before changing
the simulator. They stay open until calibration (section 4) measures them. Each one changes
labels, so fix the C++ port first, then `sim.py`, then retrain.

| # | Topic | Game code | Prototype | Effect |
|---|---|---|---|---|
| D1 | Air control | `PM_AirMove` calls `PM_CmdScale` but ignores its result: wishspeed is the length of `forward·fmove + right·smove`, in command units (127 at full forward). Moving against the velocity multiplies it by `pm_airDecelRate` 1.35 | Air wish speed = run speed s (up to 250) | With air forwardmove = min(127, s), straight jumps match: below 127 the wishes are equal, and above it neither adds speed along the line. Steered jumps faster than 127 still get up to about twice the game's air control in the sim |
| D2 | Force push on the jump frame | `PM_WalkMove` → `PM_CheckJump` (normal jump: sets vz 225, `PMF_JUMPING`, `PMF_JUMP_HELD`, `groundEntityNum = NONE`) → `PM_AirMove` → `PM_CheckJump` again. `PM_ForceJumpingUp` already returns true there, so the hold branch looks like it runs on the jump frame too: vz = 225 + S/10 | No push on frame 0 | A one-frame tap at Force 1 would peak at ≈ 44.6, not 31.6. Full holds are capped by H either way |
| D3 | Apex cap after release | For the player (client 0) at level > 0, `PM_AirMove` sets vz = 0 once z − `forceJumpZStart` + vz·dt ≥ H, even with jump released | No cap after release | Early releases at high vz could overshoot H in the sim |
| D4 | Fall damage | `PM_CrashLand` for the player: delta = (`jumpZStart` − z − max(128, forceJumpHeight[L])) / 2; damage at delta ≥ 50 (`EV_FALL_MEDIUM`), more at ≥ 75. `jumpZStart` is set on every takeoff (`PM_CheckJump`, `PM_GroundTraceMissed`) | Impact speed ≤ 700 at any level | Damage starts at a drop of 228 below the takeoff for Force 0–1, 292 for Force 2 and 484 for Force 3. The sim accepts drops up to about 300 at every level |
| D5 | Force points | Above 32 units the hold needs `ps.forcePower > 0`. Without it, vz is capped at 225 | Unlimited | A bot low on Force points jumps short |
| D6 | Frame length | `Pmove` uses `pml.msec = cmd.serverTime − commandTime` (1..200). `com_maxfps` defaults to 125 (8 ms); `com_maxfpsMinimized` is 50 (20 ms); `--sim 8` multiplies it | 16 ms | Hold granularity and arcs depend on it. Measure it |
| D7 | Step-up and ground trace | `PM_StepSlideMove` steps up 18; `PM_GroundTrace` with `MIN_WALK_NORMAL` 0.7 | None | The game lands some jumps the sim calls short (a lip under 18) |

### 2.12 The old design and plan, reconciled

| Old assumption | Now |
|---|---|
| Exact simulator → brute-force labels → small MLP → every proposal checked | Holds. This is the core result |
| 24 features (dist, dz, landDepth, runup, 8 obstacle, 8 ceiling, one-hot Force) | Holds, with the exact definitions in 2.5 |
| MLP 24→64→64→4, outputs p, hold, speed, landing offset | Changed: 24→128→128→128→10; outputs p, hold, speed, yaw class, turn class. No landing offset |
| Teacher search ±10/±20° and holds every frame | Changed: yaw ±25/±50 with a later turn; height-based holds at 4 clearances. Hold time is learnt from the height rule |
| Teacher and data in C++ (`CoopJumpLab`) through the Recast navmesh of box levels | Changed: Python/torch, boxes only, pieces are box tops. A C++ teacher is no longer needed for data. The C++ simulator is still needed in the game, for checking |
| `coop_jump` engine-free module, brush sweep over `coopNavGeometry_t` | Holds (section 3a) |
| Weights compiled into a generated header; model hash in the cache key | Holds (section 3c) |
| Links as Detour off-mesh connections in `coop_navmesh` | Holds, and it is now the plan (decided 2026-12-12). The bot walks navmesh paths; every jump between navmesh pieces is an off-mesh connection, and the network finds how to cross it (section 3e). This needs bots walking on Detour (issue #20) |
| Calibration: landing within 8 horizontally and apex within 4, on ≥ 95% of plans, host and guest | Holds, and it is now the first job: D1–D7 |
| Link building ≤ 1 s on a fresh build, nothing added on a cache hit | Holds |
| Patches: drop links whose arc passes within 32 of a patch triangle | Holds for the worker-thread check. The main-thread recheck with `gi.trace` (3d) covers patches exactly |
| Hold through the executor, height-based release | Holds, and the executor must run per usercmd (3f) |

---

## 3. In-game architecture

The flow at a glance:

```
level load (navmesh worker thread, no gi.*)
  navmesh built or loaded (g_coop_nav.cpp)
  -> jump world from the same BSP geometry (brushes)
  -> off-mesh candidates: every pair of navmesh pieces within jump reach (geometry only, 3e)
  -> per candidate: features (3b) -> MLP (3c) -> proposal
  -> simulator check against brushes (3a) -> verified plan, or none
  -> verified candidates become Detour off-mesh connections (3e)
  -> cached with the navmesh
main thread, a few per frame
  -> recheck each plan with gi.trace (patches, entities) -> disable failures
bot
  -> Detour path (walking + off-mesh jumps) -> walk the straight path
  -> at an off-mesh connection: executor (3f) runs its plan per usercmd
  -> success / failure -> count it, disable after repeated failures, replan
  -> stuck: live query from where it stands (3g)
```

### 3a. The jump simulator in C++

- **Use a faithful copy of pmove, not `Pmove` itself.** Running `Pmove` on a copy of the player state has side
  effects:
  - sounds (`G_SoundOnEnt`) and animations (`PM_SetAnim`);
  - `AddSoundEvent`;
  - `G_Damage` in `PM_CrashLandDamage`;
  - trigger touches.

  So copy the logic into an engine-free module.
- **Files:** create `code/coop/coop_jump.h` and `code/coop/coop_jump.cpp`. Add them to `codeJK2/game/CMakeLists.txt`,
  next to `"${SPDir}/coop/coop_navmesh.cpp"`, and to `tests/coop/CMakeLists.txt` (`CoopTestFiles`).
- **What to port**, keeping the order of operations:
  - `PM_Friction` (only when walking; uses `ps.friction` 6);
  - `PM_Accelerate`;
  - `PM_CmdScale`;
  - `PM_WalkMove` (ground wish = cmd · `ps.speed`·max/(127·total));
  - `PM_AirMove` (wish in raw cmd units, `pm_airDecelRate` 1.35, the client-0 apex cap D3);
  - `PM_CheckJump` (normal jump, plus the `METROID_JUMP` hold branch with the `forcePower` condition, D5);
  - `PM_StepSlideMove` and `PM_SlideMove` (STEPSIZE 18);
  - `PM_GroundTrace` (`MIN_WALK_NORMAL` 0.7);
  - `PM_CrashLand`'s damage rule (D4).

  Leave out water, ladders, flips, wall runs, knockdowns and saber moves.
- **Input:** the same as a usercmd: `{ msec, yaw, forwardmove, rightmove, upmove }`. The sim then has the game's
  units. The Python sim's "speed" maps to `forwardmove = round(127·s/250)` on the ground.
- **State:** origin, velocity, groundEntity flag, `pm_flags` (`PMF_JUMP_HELD`, `PMF_JUMPING`), `forceJumpZStart`,
  `jumpZStart`, Force level, `forcePower`.
- **Collision** goes through one interface with two back-ends:

  ```cpp
  typedef struct { float fraction; float endpos[3]; float normal[3]; int startSolid, allSolid; } coopJumpTrace_t;
  typedef void ( *coopJumpTraceFn )( void *ctx, const float start[3], const float mins[3], const float maxs[3],
          const float end[3], coopJumpTrace_t *out );
  ```

  - **Brushes (engine-free; the worker thread may use it).** A box-against-convex-brush sweep over `coopNavGeometry_t`
    (`solidPlanes`, `solidFirst`, `solidBounds`, `code/coop/coop_navgeom.h`), as in `CM_TraceThroughBrush`: plane
    distances expanded by the box's support, `SURFACE_CLIP_EPSILON` 0.125, brushes bucketed in a 256-unit grid.
    - **Bevels.** Check whether `CoopNav_Geometry` keeps the BSP's bevel sides. Box sweeps need them on angled brushes.
    - **Patches** (`tris` from `CoopNav_PatchTris`) are not swept. A plan whose arc comes within 32 of a patch
      triangle is dropped here, and the gi.trace recheck decides.
    - **Entities.** `CoopNav_AddBox` boxes (crates, consoles) and `CoopNav_AddModel` brush models (func_wall) are
      brushes too, so they are in.
  - **Game (main thread only).** `gi.trace( &tr, start, mins, maxs, end, 0, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 )`. It
    sees patches, movers and entities exactly as the player does.
- **Entry points** (plan Task 1, kept):

  ```cpp
  void CoopJump_Step( const coopJumpWorld_t *w, coopJumpState_t *s, const coopJumpCmd_t *cmd );
  int  CoopJump_Simulate( const coopJumpWorld_t *w, const coopJumpPlan_t *p, int frameMs,
          coopJumpResult_t *r, std::vector<float> *arc );   // run-up start -> takeoff -> hold -> land
  ```

- **The plan:**

  ```cpp
  typedef struct {
      float runFrom[3], takeoff[3], aim[3];   // feet points
      float yaw;          // takeoff direction, degrees
      float speed;        // 0..250
      int   forceLevel;
      int   holdMs;       // time hold
      float releaseZ;     // the feet z where the verified sim let go (height hold; 1e9: none)
      int   turnMs;       // 0: straight
      float landing[3], apexZ, margin;
  } coopJumpPlan_t;
  ```

- **The result** reports: landed, landing point, apex, frames, hit a ceiling, damage, and which piece it landed on.

### 3b. Features in C++ that match `sim.features`

The network only works on inputs made the way the training data was made.

- **Function:** `void CoopJump_Features( const coopJumpWorld_t *w, const coopJumpCand_t *c, int forceLevel,
  float out[24] )`.
- **Steps:**
  1. Compute the raw values exactly as in 2.5, in units.
  2. Divide by 256. Clamp runup to 400 first.
  3. Set one-hot slot `forceLevel` to 1.0.
  4. Pass the raw features to `CoopJump_ModelEval`. It normalises them itself, `(x − mu[i]) / sd[i]` with mu and sd
     from the exported header (the last four use 0 and 1). Do not normalise them before the call.
- **Columns from brushes, the exact analogue of the box rule.** For each brush overlapping the 32×32 column, clip the
  brush with the column's four side planes and take the z range of what is left. Clipping the brush's face polygons,
  as `gamelevel.py` `brush_faces` does, gives the vertices. Bottom and top of that range play the role of the box's
  `b[2]` and `b[5]`. Then apply the 2.5 rules unchanged (bottom < z0+72, top − z0 < 600, ceiling bottom > z0+8).
  This is exact on boxes and well-defined on angled brushes.
- **Distances must use the real edge, not the mesh edge.** The navmesh is eroded by its radius (`coopNavConfig_t.radius`,
  default 20). The sim's rectangles are the real box tops, with takeoff spots 16 in. Do one of these:
  - find the real edges by short downward traces stepping outward from the mesh edge;
  - add the mesh radius to dist, landDepth and runup where they end at a mesh edge.

  The feature parity test (section 4) catches a mistake here.
- **Pieces in the game.**
  - A "piece" is a connected set of navmesh polygons (`CoopNav_MeshComponents`), split where the floor height jumps.
    For a target, use its polygons near the takeoff.
  - runup is a ray back along −dir that stays on the takeoff piece (a Detour raycast restricted to that piece; the old
    plan's `CoopNav_RayClear`). landDepth is the same on the target piece.
  - dz uses the surface z under the aim point and under the takeoff.
  - Sloped floors break the "top z" idea. Use the surface z at the point; training on real levels (section 5) is what
    makes this sound.

### 3c. The network in C++

- **Export script:** `tools/coop/jumplab/export_model.py --model RUN/model.pt --out code/coop/coop_jumpmodel.h`.
  1. Load with `torch.load(..., weights_only=False)`.
  2. Write `static const float` arrays: `kJumpMu[24]`, `kJumpSd[24]`; `kJumpW0[128][24]`, `kJumpB0[128]`, `kJumpW1`,
     `kJumpB1`, `kJumpW2`, `kJumpB2`, `kJumpW3[10][128]`, `kJumpB3[10]`. Print floats with `%.9g` so they round-trip
     exactly.
  3. Write the class tables `kJumpYaws[5] = {0, -50, -25, 25, 50}` and `kJumpTurns[2] = {150, 350}`. Write the frame
     the model was trained at (`COOPJUMP_MODEL_FRAME_MS 16`) and the feature version.
  4. Write `COOPJUMP_MODEL_HASH`, a 64-bit FNV-1a (`CoopNav_Hash`) of all the arrays.
  5. Write 32 golden rows: `kJumpGoldenIn[32][24]` (raw features, before normalisation) and `kJumpGoldenOut[32][10]`.
     Take them from the validation set, mixing feasible and infeasible rows and all Force levels, and compute the
     outputs with torch in float32 on the CPU.
- **Placeholder.** Commit a placeholder header first (`COOPJUMP_MODEL_TRAINED 0`). With it, the game skips the model
  and builds no links.
- **Forward pass** (`coop_jump.cpp`): `void CoopJump_ModelEval( const float raw[24], float out[10] )`.
  - It normalises, then runs plain loops: `h = max(0, W·x + b)` three times, then the last layer without ReLU.
  - Use the same float32 order as torch. Summation order still differs, so allow a small tolerance.
  - `CoopJump_ModelDecode` turns the outputs into p, hold ms, speed, the two best yaws and the turn time, as in
    2.6.
- **Parity tests:**
  - C++ `jump_model_golden`: `|CoopJump_ModelEval(golden in) − golden out| < 1e-4` for every output.
  - Python `test_export_roundtrip`: parse the header back and run the forward pass in numpy; it must match torch
    within 1e-5.
- **Cost.** 37k multiply-adds, about 10–20 µs per query. Ask Force levels from lowest to highest and stop at the
  first p > 0.5. Skip a level when dz is above that level's highest rise.

### 3d. At level load: building the jump links

Where: `codeJK2/game/g_coop_nav.cpp`, on the navmesh worker thread (`G_CoopNavWorker`), after `CoopNav_Build`.
New engine-free code goes in `code/coop/coop_jumplinks.{h,cpp}`.

1. Build a `coopJumpWorld_t` from the same geometry the navmesh used (`CoopNav_Geometry` plus the same boxes and
   models: `nav.boxes`, `nav.models`). The worker must not call `gi.*`; the file comment in `g_coop_nav.cpp` says so.
2. **Candidates.** Takeoff points along the mesh's boundary edges (every 16–32 units), and targets on other pieces
   within dz −300..+420 and a gap of at most 600.
   - Use the prototype's spot rules (2.3): nearest point, edge middles pushed out 48, one random spot, and drops off
     each side.
   - Keep at most 4 spots per (from piece, to piece).
   - Inside one piece, keep a candidate only as a real shortcut: walking must be ≥ 3× and ≥ 256 units longer than
     the jump (spec rule).
3. **Ask the model** (3b, 3c). The first Force level with p > 0.5 gives the proposal.
4. **Verify** each proposal with the C++ sim against the brushes. Use the six variants of 2.7, run at the measured
   frame time (section 4).
   - **Accept** a variant when it lands on the target piece, with margin ≥ 8, no damage (D4), and not in a hazard
     (`coopNavGeometry_t.hazards`).
   - **Re-run the accepted plan** at 8 ms and 20 ms frames; it must land at both. Store `releaseZ` from the verified
     run.
5. **Budget.** Stop at 900 ms and keep what was found (`std::atomic<int> abort` as for the tiles). Use the same
   thread count as the navmesh build.
6. **Cache.** Store the links and plans in the navmesh cache file.
   - Raise `COOPNAV_VERSION` from 3 to 4, so old cache files are rebuilt.
   - XOR `COOPJUMP_MODEL_HASH` into `nav.key`, so a new model rebuilds the links.
7. **Recheck on the main thread.** In `G_CoopNavFrame`, at most a few plans per frame (about 2 ms), re-run each
   verified plan with the gi.trace back-end. Drop it if it fails, for example because of a patch, a mover in the way
   or a crate that moved. Log one line:

   ```
   COOP: jumplinks <map>: candidates %d proposed %d verified %d kept %d in %d ms (model %d)
   ```

8. **Fallback.** Without a trained model (placeholder header), build no links. The bot keeps its current rules.

### 3e. Path planning: navmesh paths plus off-mesh jump connections

Decided 2026-12-12. The bot's route is computed on the navmesh, by Detour's A* (`findPath`, then
`findStraightPath`). The walking parts are plain geometry and need no learning. Where the route has to leave one
navmesh piece for another (a gap, a ledge, a drop, a platform), it uses an **off-mesh connection**, and the network
says how to cross it. So:

- **The navmesh finds the route.** Walking is exact and cheap, as today.
- **Off-mesh connections join the pieces.** Each one says "a jump can go from here to there". All of them are known
  to the planner.
- **The network finds the jump** for each connection: whether it can be crossed at all, at which Force level, and
  how (speed, facing, hold, turn). The simulator checks every answer (2.7).

**1. Candidates (geometry only, no network).** At level load, after `CoopNav_Build`:

- the pieces are the mesh's connected components (`CoopNav_MeshComponents`), split where the floor height jumps (3b);
- for every pair of pieces (A, B) with some point of B within jump reach of A's boundary edges (gap ≤ 650, dz
  −480..+400, the Force 3 limits from `jump-physics.md`; tighten them after calibration), take up to 4 takeoff spots
  (the spot rules of 3d step 2);
- inside one piece, keep a candidate only as a real shortcut (walking ≥ 3× and ≥ 256 longer than the jump).

This is a few thousand candidates on a large map. It costs geometry queries only.

**2. The network and the check.** For each candidate, ask the model from the lowest Force level up and stop at the
first p > 0.5 (3c), then verify the proposal with the C++ sim (3d step 4). About 15 µs for the network and a few
hundred µs for the simulator per candidate; spread over the worker threads.

There are two ways to schedule this. Both give the same connections; they differ only in when the work happens.

| | All at load (recommended first) | On demand |
|---|---|---|
| When | On the navmesh worker thread, right after the build, within the 900 ms budget (3d step 5) | The first time the A* search reaches a connection, inside the query filter's `passFilter` |
| Result | Every connection is verified or disabled before the bot moves | Connections start as "unknown" and are settled during play; the answers are remembered |
| Cache | Stored with the navmesh; nothing to do on a cache hit | The settled flags are written back to the cache when the level ends |
| Risk | Load time on the biggest maps | A search can stall for a few ms the first time it meets many unknown connections |

Start with "all at load". Switch the overflow to on demand if the budget stops it on real maps.

**3. Putting the connections into Detour.** Off-mesh connections live in the tile data
(`dtNavMeshCreateParams.offMeshCon*` at `dtCreateNavMeshData`). The candidates come from the built mesh, so this
takes two passes:

1. **Pass 1** is today's build (`CoopNav_Build`). Keep each tile's `rcPolyMesh` and `rcPolyMeshDetail` (or the
   `dtNavMeshCreateParams` arrays) in `coopNavBuilt_t` until pass 2 is done.
2. Make a mesh from the pass-1 tiles, find the pieces and the candidates (step 1).
3. **Pass 2** calls `dtCreateNavMeshData` again, only for the tiles that hold a connection's start vertex, with the
   kept poly and detail meshes plus that tile's connections. No re-rasterising. Detour keeps a connection only in the
   tile whose bounds contain its start vertex (`dtCreateNavMeshData` drops the others); the end may lie in another
   tile and is linked when the tiles are added.
4. Run the network and the check (step 2). Switch each connection on or off with polygon flags
   (`dtNavMesh::setPolyFlags` on the connection's polygon), which needs no rebuild.

Each candidate becomes a connection:

| Field | Value |
|---|---|
| start vertex | the run-up start of the plan (on the mesh; the takeoff itself is on the real edge, which the eroded mesh may not reach). For an unsettled candidate: the takeoff spot pulled back onto the mesh |
| end vertex | the landing point on B (on the mesh) |
| radius | 32 |
| direction | one-way (`offMeshConDir` 0): a jump up is not a jump down |
| area | `COOPNAV_AREA_JUMP0`..`COOPNAV_AREA_JUMP3`, one per Force level, so each level has its own cost |
| flags | before the check `COOPNAV_FLAG_JUMP` + `COOPNAV_FLAG_JUMP_UNKNOWN`; after it `COOPNAV_FLAG_JUMP` + `COOPNAV_FLAG_FORCE1..3` for the plan's level (none for Force 0), or 0 (disabled) when no jump works. Bits: walk 1, crouch 2 (as today), JUMP 4, JUMP_UNKNOWN 8, FORCE1 16, FORCE2 32, FORCE3 64 |
| userId | index into a side table of `coopJumpPlan_t` (the verified plan) |

- **Cost.** Set the area costs so a jump costs about what `CoopMove_Cost` charges today: flat + 100 + 300·needForce.
- **Force level.** Detour's `passFilter` is `(flags & include) != 0 && (flags & exclude) == 0`, so a Force level
  cannot be limited with include bits (JUMP|FORCE2 would pass a filter that includes JUMP). Each bot's filter
  includes walk | crouch | JUMP and **excludes** `COOPNAV_FLAG_FORCEk` for every k above its `FP_LEVITATION` level.
  It also excludes JUMP_UNKNOWN when the work is done at load. A bot never plans a jump it cannot make.
- **The default filter** (`CoopNav_FindPath`, used by the guide line) includes `0xffff` today
  (`coop_navmesh.cpp`, `CoopNav_CreateMesh`). Add JUMP | JUMP_UNKNOWN to its exclude flags, so the guide line is
  unchanged.
- **No trained model.** With the placeholder header (`COOPJUMP_MODEL_TRAINED 0`) the code must compile and pass 2
  is skipped: no connections, the bot walks as before.
- **Cache.** Off-mesh connections are part of the tile data, so they serialise with the tiles. Add the plan table
  and the flags. Raise `COOPNAV_VERSION` from 3 to 4 and XOR `COOPJUMP_MODEL_HASH` into `nav.key` (3d step 6).

**4. Following the path.** `findStraightPath` marks the corner where an off-mesh connection starts with
`DT_STRAIGHTPATH_OFFMESH_CONNECTION` and gives the connection's polygon ref.

- The bot walks the corners as usual until that corner, which is the run-up start.
- `dtNavMesh::getOffMeshConnectionByRef(ref)->userId` gives the plan. The executor (3f) runs it.
- On a landing on B, the bot continues with the next corner.
- On a failure, count it on the connection. After 3 failures, and more than twice as many failures as successes
  (the rule `CoopMove_LinkUsable` uses today), clear its flags and replan.
- The main-thread gi.trace recheck (3d step 7) clears the flags of plans that fail there.

**What this needs first.** Today the bot plans over the NPC waypoints plus `BotLinks` (`Bot_PlanPath`,
`g_coop_bot.cpp`); the navmesh only feeds the guide line (`g_coop_path.cpp`). Bots walking on Detour paths is issue #20.
It is now a prerequisite, not a later step. Keep the waypoint planner as the fallback for maps where the navmesh
fails to build, and for links the navmesh cannot express (doors, lifts, ladders), until the Detour walker covers them.

**Caps.** Detour's tile and polygon limits count off-mesh connections as polygons. Keep at most 4 per (A, B) pair and
check the largest campaign map stays within the tile's polygon bits.

### 3f. The bot doing a jump (`g_coop_bot.cpp`)

**Timing.** The executor must run per usercmd, not per game frame.

- `G_CoopBotFrame` → `Bot_Think` runs in `G_RunFrame` at the server frame rate (`sv_fps` 20, so 50 ms steps).
- `G_Coop_BotUserCmd` is called by the client for every usercmd (`CL_CreateCmd`, `code/client/cl_input.cpp`), and
  each usercmd is one `Pmove`.
- A hold timed against `level.time` in `Bot_Think`, as `bot.jumpUntil` is today, is therefore rounded to 50 ms. That
  is useless for holds the model knows to within a few ms.
- On the guest, server time also follows the host's snapshots (`Coop_GuestAdvanceTime`). That is a second reason not
  to time holds from `level.time`.

**Split the work:**

- **`Bot_Think`** (per game frame) chooses the link and walks to the run-up start with the normal steering
  (`Bot_SteerPoint`'s hop phase 0).
- **`G_Coop_BotUserCmd`** (per usercmd) runs a small state machine, `CoopJump_ExecStep`.
  - It reads `g_entities[0].client->ps`: origin, velocity, `groundEntityNum`, `commandTime`.
  - It writes forwardmove, rightmove, upmove and the view yaw into the command.
  - The clock is `ps.commandTime`, the server time of the last executed command. `cmd->serverTime` is set only
    after the hook, in `CL_FinishMove`.

The phases:

| Phase | What the executor does | Ends when |
|---|---|---|
| RUNUP | View yaw = plan yaw (`dir` turned by the yaw class). forwardmove = round(127·speed/250), rightmove 0. The run-up start is `takeoff − yawDir · L`, with L the distance needed to reach the speed (from the C++ sim; ≤ 64 at 250). A standing jump stops first (speed < 10) | Feet within 8 of the takeoff along the line, and speed within ±10% (or ±15 units/s), then press jump. Past the takeoff by 16 without that: FAIL (go back to the run-up start once, then give up) |
| AIR_HOLD | upmove 127. Keep the yaw. forwardmove = the run-up stick unchanged, round(127·speed/250) (0 for a standing jump), rightmove 0. The game's air wish speed is the command's length (D1); the sim models exactly this stick (`sim.stick`) | Release (upmove 0) when time since takeoff ≥ holdMs, or feet z ≥ releaseZ, whichever comes first. Force 0: one frame |
| AIR_TURN | From turnMs after takeoff (steered plans): view yaw toward the aim point, same forwardmove round(127·speed/250) | Landing |
| LANDED | `groundEntityNum != ENTITYNUM_NONE` after having left the ground | Check: on the target piece (`CoopNav_Nearest` on the landing, the same piece, z within 18 of the target z) → CROSSED, else FAILED |
| FAILED | Timeout: holdMs + 2 s in the air, or 5 s overall (`BOT_HOP_MS`). Death. A landing elsewhere | — |

**Fitting into the existing hop code:**

- `Bot_PerformHop`'s `case COOP_LINK_JUMP` hands over to the executor when the link has a plan. Links without a plan
  keep today's rule (`bot.jumpUntil` 200 ms, or 1500 ms with release at the far node's z + 8).
- The straight runs (`bot_straight`) keep their own timing.
- Outcomes go through `Bot_HopDone`: `COOP_HOP_CROSSED` → `BotLinks_Note(link, qtrue)`; failure →
  `BotLinks_Note(link, qfalse)` and `Bot_Plan`. A link that fails often drops out through `CoopMove_LinkUsable`.
- The pit guard: `Bot_Leaping()` already exempts JUMP and DROP hops. Keep the in-air "lands in a pit" pull-back off
  during a planned jump. It would fight the plan.
- `bot.faceMoveUntil` must cover the whole jump, so an enemy does not turn the view mid-air.
- **Force points.** Before a link with needForce ≥ 1, check `ps.forcePower`. If it is too low, wait or replan; see
  D5.
- **The partner in the way** at the takeoff or the landing: wait, as `bot_straight` does.

**Event line**, for tests and the supervisor:

```
Bot_Event( "jump %s: link %d force %d speed %.0f hold %d/%d ms yaw %+.0f turn %d: takeoff %.0f %.0f %.0f vel %.0f %.0f %.0f landed %.0f %.0f %.0f apex %.0f msec %d" )
```

### 3g. Live queries when stuck

When the bot is stuck (`BOT_GOAL_STUCK` or `BOT_GOAL_NOPATH`), or off the graph:

- build candidates from where it stands to pieces within reach toward the goal, at most 64;
- ask the model and verify with the gi.trace back-end on the main thread, at most about 3 ms per frame, spread over
  frames;
- run the best verified plan at once with the executor (3f), then replan on the navmesh from where it lands.

The result is a jump plan valid for this spot only. Do not store it, unless it works and the supervisor saves it as a
learnt link.

---

## 4. Calibration and testing against the real game

Calibration comes first. The prototype was never compared with the game, and 2.11 lists seven likely differences.

### 4.1 Tools

- **`bot_jumpplan <runFrom xyz> <takeoff xyz> <aim xyz> <speed> <holdMs> <releaseZ> <yaw> <turnMs> <force>`**, a new
  console command next to `bot_straight` in `g_svcmds.cpp`.
  - It runs the executor once and logs the event line of 3f.
  - The Force level is set with the `setForceJump` machinery (`SetForceTable` in `g_svcmds.cpp`). Log the level the
    player really has. The co-op may override the guest's Force: Jan has none, and Luke copies Kyle's.
  - It refills `forcePower` before the jump.
- **`bot_jumpTrace 1`**, a cvar. While a plan runs, print one line per usercmd: `JTRACE commandTime msec origin
  velocity onGround upmove forwardmove yaw` (like `bot_straightTrace`'s STRACE).
- **`tools/coop/jumplab/gamejump.py`**, the old plan's Task 4 script, kept:
  - `calibrate --map M --side host|guest --plans N`;
  - `maptest --map M --side host|guest --n 10`.

  It runs headless:
  - with `tools/xhn11/loopback-test.sh <app> <port> <map> <seconds> <workdir> "<host args>" "<guest args>"`
    (`GUEST=0` for host only); `+exec` a cfg with the plans;
  - or through the bot tools' `Side` (`tools/coop/bot/supervisor.py` on branch `bot`) with a scratch
    `BOT_STATE_DIR`.

  Each run gets its own `coop_port`. Never open a game window: `vid_hidden 1`, as both tools already set.
- **`CoopJumpLab sim`**, a small tool target next to `CoopNavTool` in `tests/coop/CMakeLists.txt`. It replays a
  logged takeoff state against the map's brushes and prints the predicted landing and apex, so each game jump can be
  compared with the sim.

### 4.2 Calibration runs (host first, then the same as the guest)

| # | Test | Settles |
|---|---|---|
| C1 | Force 0–3, a one-frame tap, standing: vz after the jump frame | D2 (225 or 225 + S/10) |
| C2 | Force 0–3, standing full hold: apex | Expect ≈ 32 / 96 / 192 / 384 |
| C3 | Force 2, holds 16–800 ms in 16 ms steps: apex against hold | The hold curve, D3 |
| C4 | Force 0, run speeds 90 / 170 / 250 on a flat floor: jump length | Ground speed control (forwardmove = 127·s/250), the run-up length |
| C5 | Speed 250, yaw ±25 / ±50, turn 150 / 350: landing point | D1 (air control) |
| C6 | The `msec` distribution of the bots' usercmds at 1x, and with `com_maxfps` 125, 60 and 50 | D6; the sim's frame from now on |
| C7 | Drops of 200–500 at Force 0–3: health before and after | D4 |
| C8 | Force 2 hold with `forcePower` near 0 | D5 |
| C9 | A jump onto a ledge whose lip is up to 18 above the arc | D7 |

**Pass criterion** (from the spec): the landing is within 8 units horizontally and the apex within 4, on ≥ 95% of
plans, on each side.

- When a test fails, compare the `JTRACE` lines with the sim frame by frame. Fix `coop_jump.cpp`, add a unit test for
  the case, then fix `sim.py` the same way.
- Run every calibration at 1x. At `--sim 8` frames get eight times longer. Jump legs at 8x use the height release,
  and a failure at 8x is rerun at 1x (memory: fast headless tests).

### 4.3 CoopTests unit tests (`tests/coop/test_jump.cpp`)

| Test | Checks |
|---|---|
| `jump_flat_standing` | Force 0 tap on a floor: apex 31.6 ± 1.5, back on the floor at the same z |
| `jump_force_hold_heights` | Full hold at Force 1–3: apex within 6 of 96 / 192 / 384 |
| `jump_hold_longer_goes_higher` | Force 2, holds 100 / 300 / 600 ms: rising apex |
| `jump_frame_push` | Whatever C1 measured, as a fixed number |
| `run_reaches_speed` | forwardmove 127 reaches 250 ± 2 within 1 s; forwardmove 64 reaches ≈ 126 |
| `air_control_game_units` | D1: the air wish speed is the command's length, not the run speed |
| `trace_box_hits_wall`, `trace_angled_brush` | The brush sweep against a box and a 45° wedge |
| `step_up_18_not_19` | The step-up |
| `fall_damage_rule` | D4 thresholds per Force level |
| `plan_lands_at_other_frame_rates` | A verified plan lands at 8, 16 and 20 ms frames |
| `features_match_python` | Box levels exported by `sim.py` as JSON (boxes, candidates, features): C++ features from `CoopNav_AddBox` geometry equal the Python ones within 1e-4 |
| `jump_model_golden` | 3c inference parity |
| `jumplinks_all_resimulate` | Every kept link lands when re-simulated |
| `jumplinks_budget_stops` | With a 1 ms budget the build returns at once with valid links only |
| `jumplinks_drop_near_patch` | A patch triangle beside an arc drops the link |

The feature parity data comes from a small script, `tools/coop/jumplab/proto/dump_features.py`. It writes
`tests/coop/data/jump_features.json` for seeds 9001–9003 (generated levels, not game data, so this may go in git).

### 4.4 Real maps, host and guest

- `maptest` on kejim_post, artus_mine and yavin_trial picks 10 links per map, seeded and printed. The bot runs each
  from its run-up start. A pass is standing within 24 of the link's landing.
- **Target:** ≥ 9 of 10 per map and side. Run the same set as the guest: Jan has Force 0, so the guest also tests
  that links above its level are not offered.
- Run the pairs in parallel on separate ports.
- **Level start:** no added time on a cache hit; ≤ 1 s added on a fresh build.

---

## 5. Next steps on the learning side

1. **Match the game** (from calibration): air control in command units (D1), the jump-frame push (D2), the apex cap
   (D3), the fall-damage rule per Force level (D4), the measured frame time (D6), step-up (D7). Each changes labels.
2. **Brush collision in `sim.py`.** Sweep the player box against convex brushes given as planes, batched in torch:
   - expand each plane by the box's support;
   - compute the enter and leave fractions per brush;
   - keep a fast path for the 46% that are axis-aligned boxes.

   Add slopes: standable when the normal's z ≥ 0.7, as in `PM_GroundTrace`.
3. **Data from real levels.** `gamelevel.py` gives the solids and the standable surfaces (3183 on kejim_post).
   - Build pieces and candidates from those surfaces, the same way the game will (3b), so the training features are
     the game's features.
   - Label with the brush sim, and mix with the random box levels.
   - Game-derived data (level JSON, `.npz` made from it, runs) stays in `~/jedi-coop/jumplab/` and never goes into
     git.
4. **Fix the obstacle-profile quirk** (2.5) and anything else the C++ feature port shows to be awkward. Bump the
   feature version in the header.
5. **Retrain.** Accuracy plateaued at epoch ~14 on box data. Try new data first, then a wider net (256 wide). Keep
   recall ≥ 97% and hold within one frame ≥ 90% on validation.
6. **Export the best epoch.** Done: `train.py` saves `ckpt-NNN.pt`, `model.pt` and `best.pt` every epoch (2.6).
   Export `best.pt` with `export_model.py` and check it with `parity_test.cpp` (3c).

---

## 6. Implementation order

Each task names the files it touches and its test. Tests are written with each task. During development run only
the tests the change can affect; run the full suite once at the end (AGENTS.md). Builds run under `nice`. Commit
messages start with `coop:` or `jumplab:`.

| # | Task | Files | Test |
|---|---|---|---|
| 1 | Engine-free jump simulator: pmove copy, brush sweep, plan, `CoopJump_Simulate` | `code/coop/coop_jump.{h,cpp}`; `tests/coop/test_jump.cpp`; `tests/coop/CMakeLists.txt`; `codeJK2/game/CMakeLists.txt` | 4.3: `jump_flat_standing` through `plan_lands_at_other_frame_rates` |
| 2 | Executor per usercmd, `bot_jumpplan`, `bot_jumpTrace` | `code/coop/coop_jump.cpp` (`CoopJump_ExecStep`); `codeJK2/game/g_coop_bot.cpp` (`G_Coop_BotUserCmd`, `Bot_PerformHop`); `codeJK2/game/g_svcmds.cpp` | Unit: the executor driven by the sim lands as `CoopJump_Simulate` does. Headless: one plan runs and logs its event |
| 3 | Calibration C1–C9, host and guest; fix the port | `tools/coop/jumplab/gamejump.py` (+ `tests/test_gamejump.py`); `tests/coop/jumplab.cpp` (`CoopJumpLab sim`) | ≥ 95% within 8 / 4 on each side; a unit test per fixed difference |
| 4 | `sim.py` matched to the calibrated physics, brush collision, real-level data, retrain, best checkpoint (section 5) | `tools/coop/jumplab/proto/*.py` | Python unit tests for sim parity with the C++ sim on the 4.3 cases; validation figures as in 2.8 |
| 5 | Features in C++ | `code/coop/coop_jumplinks.{h,cpp}` (`CoopJump_Features`); `tools/coop/jumplab/proto/dump_features.py`; `tests/coop/data/jump_features.json` | `features_match_python` |
| 6 | Export and forward pass | `tools/coop/jumplab/export_model.py` (+ `tests/test_export.py`); `code/coop/coop_jumpmodel.h` (generated; a placeholder first); `code/coop/coop_jump.cpp` | `jump_model_golden`, `test_export_roundtrip` |
| 7 | Off-mesh candidates, model, verification, budget; connections in the tiles with flags; cache; main-thread gi.trace recheck | `code/coop/coop_jumplinks.cpp`; `code/coop/coop_navmesh.{h,cpp}` (`offMeshCon*`, jump areas and flags, cache v4: plans + flags); `codeJK2/game/g_coop_nav.cpp` | `jumplinks_all_resimulate`, `jumplinks_budget_stops`, `jumplinks_drop_near_patch`; timing on the largest campaign `.bsp` |
| 8 | Bots walk Detour paths (issue #20), with off-mesh connections run by the executor | `code/coop/coop_navmesh.{h,cpp}` (a path query with a per-bot filter that returns straight-path flags and refs); `codeJK2/game/g_coop_bot.cpp` (navmesh route, waypoint fallback, executor at off-mesh corners, failure counts) | Headless: `bot_goto` across a gap that only an off-mesh jump joins, host and guest; a bot with Force 1 does not plan a Force 2 jump |
| 9 | Live queries when stuck | `codeJK2/game/g_coop_bot.cpp`, `g_coop_botlinks.cpp` (`BotLinks_FromPoint`) | Headless: a bot placed on a platform with no waypoint link off it gets down or across |
| 10 | N view arcs, `coop_jumplinks_dump`, real-map tests, full suite, Windows build, review | `codeJK2/cgame/cg_view.cpp`; `g_coop_nav.cpp`; `gamejump.py maptest` | 4.4 targets; `ctest`; pytest; playbooks at `--sim 8` as before; the mingw build adds no new DLL imports; review by a Fable agent before merging |

Tasks 1–3 come first and in this order. Until the simulator matches the game, nothing built on it can be trusted.
Task 4 can run alongside tasks 5–7 once task 3 has settled D1–D7.

---

## 7. How to run the prototype

Everything runs from `tools/coop/jumplab/proto/` with `python3.11` (torch 2.6; CUDA, MPS or CPU). Outputs go to
`~/jedi-coop/jumplab/`. Nothing there goes into git, and game-derived files (`gamelevels/`, data made from real
levels) must never go into git.

| Path | Contents |
|---|---|
| `~/jedi-coop/jumplab/data-max/` | `train-NN.npz`, `train-farm-NNN.npz`, `val.npz`, `gen-progress.json`, `farm-progress.json` |
| `~/jedi-coop/jumplab/proto-run-max/` | The big run: `progress.json`, `epoch-NNN.json`, `showcase-<seed>.json`, `tries-<seed>.json`, `model.pt` at the end |
| `~/jedi-coop/jumplab/proto-run/` | The first, smaller run |
| `~/jedi-coop/jumplab/gamelevels/<map>.json` | `gamelevel.py` output (game geometry: local only) |

**Data:**

```sh
nice python3.11 gen.py --seeds 10001 14000 --out ~/jedi-coop/jumplab/data-max/train-01.npz \
    --procs 13 --gpus 4 --chunk 6
```

- `--procs` is the number of worker processes, `--gpus` how many of them simulate on MPS, `--chunk` the number of
  levels per simulator batch.
- `.npz` layout:
  - `X` [n, 24]: raw features, not normalised;
  - `Y` [n, 6]: feasible, holdMs, speed, margin, yaw, turnMs;
  - `seed` [n].
- `val.npz` must come from a seed range that is not used for training. The current one has 200 levels.

**Training:**

```sh
nice python3.11 train.py --run ~/jedi-coop/jumplab/proto-run-max --data ~/jedi-coop/jumplab/data-max \
    --epochs 30 --batch 8192 --grow
```

`--grow` takes in new `train*.npz` files before each epoch and uses a warm-up plus cosine schedule. Without it, the
data is fixed and the schedule is OneCycle.

**Farm:**

```sh
# coordinator, on the Mac
python3.11 farm.py serve --data ~/jedi-coop/jumplab/data-max --port 8793 --first-seed 100001 \
    --run ~/jedi-coop/jumplab/proto-run-max
# on another PC (Python 3.10+, numpy, torch); --train also trains there on its GPU
curl -o farm.py http://<mac>:8793/farm.py
python farm.py work http://<mac>:8793 [--cpu 50] [--gpu 100] [--priority below_normal] [--train --epochs 30]
python farm.py train http://<mac>:8793 --epochs 30          # train only
```

- Workers download `sim.py` from the coordinator, so all computers simulate with the same code. They update
  themselves when it changes.
- Settings are in `farm_settings.json` beside the worker's `farm.py` (cpu_percent, gpu_percent, priority). They are
  read again after every batch.
- The coordinator writes `train-farm-NNN.npz` shards (400 levels each) into `--data`.
- Changing `sim.py` changes the labels. Do not mix shards from different `sim.py` versions in one training run.

**Viewer:**

```sh
python3.11 serve.py --run ~/jedi-coop/jumplab/proto-run-max --port 8792    # http://127.0.0.1:8792
```

The farm dashboard is served by the coordinator on port 8793. It embeds the 3D view from port 8792.

**A real level:**

```sh
python3.11 gamelevel.py kejim_post            # -> ~/jedi-coop/jumplab/gamelevels/kejim_post.json
cp ~/jedi-coop/jumplab/gamelevels/kejim_post.json ~/jedi-coop/jumplab/proto-run-max/gamelevel-kejim_post.json
# http://127.0.0.1:8792/gamelevel.html?map=kejim_post
```

`gamelevel.py` reads `maps/<map>.bsp` from the game's pk3s in `JK2_BASE` (default `~/jedi-coop/xhn11-run/base`).
