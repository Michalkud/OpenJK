# Bot Jump Learning Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Bots know, for any two navmesh pieces within reach, where to take off, how to run and how long to hold
jump. A small network trained in an engine-free 3D test world proposes the jumps, an exact simulator checks them, and a
browser page shows the levels and the learning.

**Architecture:**
- **`coop_jump`:** an engine-free copy of the game's jump physics, plus a box sweep against the convex brushes of a
  `coopNavGeometry_t`. Test-world boxes and real BSP brushes are the same thing to it.
- **`CoopJumpLab`:** a tool that generates test levels, builds their navmesh through the existing builder, and labels
  jumps by brute-force search (the teacher).
- **PyTorch:** trains a small MLP on those labels. Its weights are compiled into the game as a generated header.
- **`coop_jumplinks`:** runs model, then simulator check, then Detour off-mesh links on the navmesh worker thread.
  The links are cached with the tiles.
- **Viewer:** a standalone three.js page that reads the tool's and the trainer's JSON.

**Tech Stack:**
- C++ (C++11, as `code/coop`), Recast/Detour 1.6.0 (`recastnav`), the `CoopTests` harness.
- Python 3.11 with torch 2.6 (MPS) for training.
- Python `http.server` and three.js for the viewer.
- Headless game runs through `tools/bot/supervisor.py`'s `Side`.

**Spec:** `docs/superpowers/specs/2026-12-12-jump-learning-design.md` (read it, including "Calls made after the
builder check").

## Global Constraints

- Branch `jumplab`, worktree `~/jedi-coop/wt/jumplab`. Configure as `wt/bot` does (`BuildCoopTests ON`), with build
  dirs `build` (Mac) and `build-win64` (mingw). Run every build under `nice`.
- No game windows. Game runs are headless (`--sim 1`, a scratch `BOT_STATE_DIR`), with the app installed from this
  worktree's build to `~/jedi-coop/jumplab/app`. Never touch `xhn11-OpenJK/install`, `xhn11-home`, `bot-app` or
  `tools/bot` (read and import only). Kill only your own PIDs.
- `code/coop/*` modules stay engine-free: no `q_shared.h`, no `gi.*`. The game DLL gets no new library.
- Physics constants, copied from `codeJK2/game`:

  | Constant | Value |
  |---|---|
  | JUMP_VELOCITY | 225 |
  | gravity | 800 |
  | pm_accelerate | 12 |
  | pm_airaccelerate | 4 |
  | pm_friction | 6 |
  | pm_stopspeed | 100 |
  | g_speed (run) | 250 |
  | forceJumpHeight | {32, 96, 192, 384} |
  | forceJumpStrength | {225, 420, 590, 840} |
  | STEPSIZE | 18 |

  Player box: mins (-16, -16, -24), maxs (16, 16, 40); crouch maxs z 16.
- Units are the game's (Quake: x, y, z up). Points are at feet level unless a name says `origin` (feet + 24).
- Tests: memory `tests-at-the-end` overrides the TDD loop here. During Tasks 1–8, write each task's tests and build
  them (`CoopTests` and the Python files must compile and import), but do not run test suites, ctest or headless
  game tests. All of them run once, in Task 9.
  - These are development measurements, not tests, so they run in their own task: the calibration (Task 4), data
    generation and training (Tasks 5 and 6), and the recall and timing evals (Task 7), which tune the simulator and
    the model.
  - A test step that says "run" below means "build"; Task 9 runs them.
- Commit messages start with `coop:` or `jumplab:` and end with the `Co-Authored-By: Claude Opus 5.5
  <noreply@anthropic.com>` line.
- Success targets, verbatim from the spec:
  - calibration: 95% of plans land within 8 units, apex within 4 units, host and guest;
  - model + check finds ≥ 95% of the teacher's jumps, and 0 checked links fail on re-simulation;
  - hold within one client frame on ≥ 90%;
  - real maps: ≥ 9 of 10 land, per map and side;
  - level start: no added time on a cache hit, ≤ 1 s on a fresh build.

## Review Focus

1. **Landing on a curve (patch) or a slope.** The simulator collides with brushes only. A link whose arc comes within
   32 units of a patch triangle must be dropped, not trusted. (Task 7 test `jumplinks_drop_near_patch`.)
2. **Landing on crouch-only floor (`COOPNAV_AREA_CROUCH`) or under a low ceiling.** A standing jump cannot end there.
   The teacher must say not feasible. (Task 5 test `teach_crouch_target_infeasible`.)
3. **An arc that lands in a hazard box (lava, slime, death fog) or overshoots onto a lower piece.** This is a failure,
   not a landing. (Task 5 test `teach_hazard_and_wrong_piece_fail`.)
4. **Big maps.** Candidate pairs explode in count. Candidates are capped and the build stops at the time budget,
   keeping the best links found so far, never blocking the level. (Task 7 test `jumplinks_budget_stops`, plus the
   timing check on the largest campaign `.bsp` in Task 7 Step 6.)
5. **A different frame rate on the guest** (Windows at another fps than the headless Mac). Links use the height-based
   hold, so a plan must still land at frame steps of 8, 16 and 33 ms. (Task 2 test `plan_lands_at_other_frame_rates`.)

---

### Task 1: Jump simulator and collision world

**Files:**
- Create: `code/coop/coop_jump.h`, `code/coop/coop_jump.cpp`
- Create: `tests/coop/test_jump.cpp`
- Modify: `tests/coop/CMakeLists.txt` (add `test_jump.cpp` and `${CoopDir}/coop_jump.cpp` to `CoopTests`)
- Modify: `CMakeLists.txt` (or the game's source list, wherever `coop_navmesh.cpp` is listed for the JK2 game DLL):
  add `coop_jump.cpp`

**Interfaces:**
- Consumes: `coopNavGeometry_t` (`coop_navgeom.h`: `solidPlanes`, `solidFirst`, `solidBounds`, `tris`), `CoopNav_AddBox`.
- Produces:
```cpp
typedef struct coopJumpWorld_s coopJumpWorld_t;
coopJumpWorld_t *CoopJump_WorldFromGeometry( const coopNavGeometry_t *geo );	// copies brushes + patch tris, grid over brush bounds
void  CoopJump_FreeWorld( coopJumpWorld_t *w );
typedef struct { float fraction; float endpos[3]; float normal[3]; int startSolid; } coopJumpTrace_t;
void  CoopJump_Trace( const coopJumpWorld_t *w, const float start[3], const float end[3],
		const float mins[3], const float maxs[3], coopJumpTrace_t *tr );		// origin space, player box
float CoopJump_PatchDistance( const coopJumpWorld_t *w, const float p[3] );	// nearest patch triangle (1e9: none)
typedef struct { float origin[3], vel[3]; int onGround; int jumpHeld; float jumpZStart; int forceLevel;
		int forceJumping; float fallSpeed; int crashed; } coopJumpState_t;
typedef struct { float yaw; int forward; int up; } coopJumpInput_t;	// forward 0..127 (127 = run), up 0 or 127
void  CoopJump_Step( const coopJumpWorld_t *w, coopJumpState_t *s, const coopJumpInput_t *in, int msec );
int   CoopJump_FallDamage( float fallSpeed );		// the game's damage for a landing at this downward speed (0: none)
```

- [ ] **Step 1: Write the failing tests** in `tests/coop/test_jump.cpp`. The world for each is a floor
      `CoopNav_AddBox(geo, {-2048,-2048,-64}, {2048,2048,0})` plus the boxes named.
  - `jump_flat_standing`: standing on the floor (origin z 24), one frame with up=127, then up=0 at 16 ms frames until
    on the ground. Apex rise = 225²/(2·800) ≈ 31.6: `CHECK(fabs(apex - 31.64f) < 1.5f)`. Back on the floor at origin
    z 24 ± 0.5, horizontal move < 0.5.
  - `jump_force_hold_heights`: for Force levels 1, 2 and 3, hold up=127 until vz < 0. The highest rise over takeoff
    is within 6 units of forceJumpHeight {96, 192, 384}. For Force 0, derive the expected rise from the source:
    check whether `PM_ForceJumpingUp` lets the hold branch run at level 0 (`forceJumpHeightMax[0]` is 66). Write the
    reason in a comment; Task 4's calibration has the final say.
  - `jump_hold_longer_goes_higher`: Force 2, holds of 100, 300 and 600 ms give strictly rising apexes.
  - `run_reaches_speed`: from a stand, forward=127 on the ground reaches horizontal speed 250 ± 2 within 1 s.
  - `trace_box_hits_wall`: a sweep at x from 0 to 200 against the box {100,-50,0}–{150,50,200} stops with endpos x =
    100 − 16 (± 0.2) and normal (−1, 0, 0).
  - `step_up_18_not_19`: running into a 18-high box goes up onto it; a 19-high box stops the run.
  - `ceiling_cuts_jump`: a box over the floor whose underside is at z 80 makes the Force-2 hold rise stop with the
    head at 80 (origin z ≤ 80 − 40 + 0.5).
  - `fall_damage_matches_game`: first read the thresholds in `PM_CrashLand` (`bg_pmove.cpp`) and where `EV_FALL_*`
    becomes health loss in the game. Then test that the fall height just below the first damaging one gives 0 and
    just above it gives > 0, with the heights computed from those thresholds, not guessed.
  - `trace_angled_brush`: a wedge brush (a 45° ramp from planes, not a box) is walked up by a run. A sweep straight
    down onto its slope stops on the slope's surface ± 0.5. Before writing it, check whether `CoopNav_Geometry` keeps
    the BSP's bevel brushsides (a box sweep needs them on angled brushes). If it drops them, keep them for the jump
    world.
- [ ] **Step 2: Build** `nice cmake --build build --target CoopTests -j8`. Expected: a compile error (no
      `coop_jump.h`).
- [ ] **Step 3: Implement `coop_jump.{h,cpp}`.**
  - **Port, do not rewrite.** Port these from `codeJK2/game/bg_pmove.cpp`, keeping the order of operations:
    - `PM_Friction` (ground only), `PM_Accelerate`, `PM_WalkMove`, `PM_AirMove`;
    - the `PM_CheckJump` normal jump and its `METROID_JUMP` hold branch (lines ~600–800, using `forceJumpZStart`);
    - `PM_StepSlideMove`/`PM_SlideMove` and the ground check (`PM_GroundTrace`, MIN_WALK_NORMAL 0.7).

    Leave out water, ladders, knockdowns, flips, animations and sounds. Collide only against player-solid brushes.
  - **Trace:** a box-vs-convex-brush sweep, as in `CM_TraceThroughBrush`: plane distances expanded by the box support,
    with SURFACE_CLIP_EPSILON 0.125. Brushes are bucketed in a 256-unit grid over `solidBounds`.
- [ ] **Step 4: Build `CoopTests`. Expected: it compiles** (Task 9 runs it).
- [ ] **Step 5: Commit.** `coop: jump simulator (coop_jump): the game's ground, air and Force-jump moves, box sweep
      against brushes`.

### Task 2: Jump plan, executor, and the bot's jump timing moved into it

**Files:**
- Modify: `code/coop/coop_jump.{h,cpp}`, `tests/coop/test_jump.cpp`
- Modify: `codeJK2/game/g_coop_bot.cpp`:
  - `Bot_PerformHop`, `case COOP_LINK_JUMP` (~2210);
  - the straight jump at ~2744–2752;
  - new command `bot_jumpplan`, next to `bot_straight` (~3873).

**Interfaces:**
- Consumes: Task 1's `CoopJump_Step`, `coopJumpState_t`.
- Produces:
```cpp
typedef struct { int maxMs; int hasUntilZ; float untilZ; int releaseFallingAfterMs; } coopJumpHold_t;
int  CoopJump_HoldKey( const coopJumpHold_t *h, int elapsedMs, float z, float vz );	// 1: keep holding jump
typedef struct { float runFrom[3], takeoff[3]; float yaw, runSpeed; int forceLevel;
		coopJumpHold_t hold; float landing[3]; float apexZ; } coopJumpPlan_t;		// feet points
typedef struct { int landed; float landing[3]; float apexZ; int frames; int hitCeiling; int damage; } coopJumpResult_t;
int  CoopJump_Simulate( const coopJumpWorld_t *w, const coopJumpPlan_t *p, int frameMs,
		coopJumpResult_t *r, std::vector<float> *arc );	// from runFrom: run, jump at takeoff, hold, land; arc: origins
enum { COOPJUMP_EXEC_RUNUP, COOPJUMP_EXEC_AIR, COOPJUMP_EXEC_LANDED, COOPJUMP_EXEC_FAILED };
typedef struct { int phase; int jumpAt; float jumpZ; } coopJumpExec_t;
int  CoopJump_ExecStep( coopJumpExec_t *e, const coopJumpPlan_t *p, int now, const float feet[3],
		const float vel[3], int onGround, coopJumpInput_t *out );	// returns the phase
```

- [ ] **Step 1: Write the failing tests.**
  - `hold_key_link_hop_unchanged`: the hold the link hop uses today is `{maxMs: needForce ? 1500 : 200, hasUntilZ:
    needForce, untilZ: far + 8, releaseFallingAfterMs: 200}`. Check a table of (elapsed, z, vz) cases against the old
    rule copied from `g_coop_bot.cpp:2210-2219`:
    - keep holding while elapsed < maxMs;
    - unless z ≥ untilZ;
    - or vz < 0 and elapsed > 200.
  - `simulate_matches_step_loop`: `CoopJump_Simulate` of a Force-1 plan lands at the same point (± 0.01) as stepping
    `CoopJump_ExecStep` + `CoopJump_Step` by hand at 16 ms.
  - `plan_lands_at_other_frame_rates`: a plan that lands on a 96-high, 128-deep box at 16 ms (height-based hold) also
    lands on it at 8 ms and 33 ms (Review Focus 5).
  - `exec_fails_when_not_airborne`: stuck against a wall in the run-up for 3 s gives `COOPJUMP_EXEC_FAILED`.
- [ ] **Step 2: Build CoopTests. Expected: compile errors for the new names.**
- [ ] **Step 3: Implement the new functions in `coop_jump.cpp`.**
- [ ] **Step 4: Build CoopTests. Expected: it compiles.**
- [ ] **Step 5: Move the bot's timing into the executor.**
  - In `Bot_PerformHop`, `COOP_LINK_JUMP` builds a `coopJumpHold_t` as above and keeps `bot.jumpUntil` from
    `CoopJump_HoldKey`.
  - The straight jump's fixed holds (400 ms jump, 200 ms gap) become `coopJumpHold_t{400 or 200, 0, 0, 0}` through
    the same call. Behaviour must stay identical.
  - Add `bot_jumpplan <rx> <ry> <rz> <tx> <ty> <tz> <speed> <maxMs> <force> [untilZ]`:
    - It runs from the run-up point to the takeoff through `CoopJump_ExecStep`. The bot walks to the run-up point
      first with its normal `bot_goto`.
    - Force is set with the same code `setForceJump` uses (`g_svcmds.cpp:245`).
    - At the end it logs `Bot_Event("jumpplan done: takeoff %g %g %g vel %g %g %g landed %g %g %g apex %g frames %d
      msec %d phase %s")`. The takeoff numbers are the real origin and velocity in the frame jump was pressed.
- [ ] **Step 6: Build and install the game.** Run `nice cmake --build build -j8`, then install it to
      `~/jedi-coop/jumplab/app` (`ditto`, `PlistBuddy NSHighResolutionCapable`, `codesign --force --deep -s -`).
      Expected: exit 0 and `codesign -v` OK. Task 9 checks that the playbooks behave as before.
- [ ] **Step 7: Commit.** `coop: jump plans and their executor; the bot's link-hop and straight jumps hold through it;
      bot_jumpplan`.

### Task 3: Navmesh from geometry, piece queries, off-mesh jump links in build and cache

**Files:**
- Modify: `code/coop/coop_navmesh.{h,cpp}`, `tests/coop/test_navmesh.cpp`

**Interfaces:**
- Consumes: the existing `CoopNav_Build` internals (`buildJob_t`, `BuildTile`, `CullBuried`).
- Produces:
```cpp
int   CoopNav_BuildGeometry( const coopNavGeometry_t *geo, const coopNavConfig_t *cfg, const std::atomic<int> *abort,
		coopNavBuilt_t *out, char *err, int errSize );	// no BSP: CullBuried tests the geometry's solid brushes
typedef struct { float a[3], b[3]; int component; int area; } coopNavEdge_t;		// a wall edge (no neighbour)
void  CoopNav_BoundaryEdges( coopNavMesh_t *mesh, std::vector<coopNavEdge_t> &out );
int   CoopNav_PieceAt( coopNavMesh_t *mesh, const float p[3], float up, int *component, int *area, float onMesh[3] );
float CoopNav_WallDistance( coopNavMesh_t *mesh, const float p[3], float maxDist );
float CoopNav_RayClear( coopNavMesh_t *mesh, const float from[3], const float dir[2], float maxDist );
float CoopNav_PathLength( coopNavMesh_t *mesh, const float from[3], const float to[3] );		// < 0: no full path
#define COOPNAV_AREA_JUMP 3
typedef struct { float from[3], to[3]; int forceLevel; } coopNavLink_t;
// a fresh build with cfg->keepPolyMesh set keeps each tile's poly meshes (built->keep) until this or FreeBuilt:
// rebuilds the tiles the links start in with Detour off-mesh connections (area COOPNAV_AREA_JUMP, flag 4, one-way)
int   CoopNav_AddLinks( coopNavBuilt_t *built, const coopNavLink_t *links, int n, const std::vector<unsigned char> &blob );
```
  - `coopNavConfig_t` gets `int keepPolyMesh`.
  - `coopNavBuilt_t` gets `std::vector<coopNavLink_t> links`, `std::vector<unsigned char> linkBlob` (opaque plans
    from Task 7) and `void *keep`.
  - `COOPNAV_VERSION` becomes 4. Serialize and Deserialize carry the links and the blob.
  - `CoopNav_FindPath`'s filter excludes flag 4, so the guide line behaves as before.
  - `CoopNav_CollectView` adds `std::vector<float> links` (6 floats each) to `coopNavView_t`.

- [ ] **Step 1: Write the failing tests.**
  - `navmesh_from_boxes`: a floor box, plus a 128×128 platform 96 up and 300 away, give 2 components through
    `CoopNav_BuildGeometry`.
  - `boundary_edges_ring`: the platform's edges form a closed ring of total length ≈ 4 × (128 − 2·radius) ± 16.
  - `piece_at_and_wall_distance`: on top of the platform, `CoopNav_PieceAt` finds its component. Wall distance at its
    centre is ≈ 64 − radius ± 4.
  - `path_length_none_between_pieces`: the result is < 0 before links are added.
  - `links_join_pieces`: after `CoopNav_AddLinks` with one link floor → platform and `CoopNav_CreateMesh`, a
    `CoopNav_FindPath` with a filter that includes jumps finds a full path, but the default filter does not.
  - `links_survive_cache`: after Serialize, Deserialize and CreateMesh, the same holds, and `links`/`linkBlob` are
    equal.
- [ ] **Step 2: Build CoopTests. Expected: compile errors.**
- [ ] **Step 3: Implement.**
  - `BuildTile` keeps `pmesh`/`dmesh` in a per-tile record when `keepPolyMesh` is set. `CoopNav_AddLinks` calls
    `dtCreateNavMeshData` again for the tiles that hold link start points (Detour stores an off-mesh connection in its
    start tile). `CoopNav_FreeBuilt` frees what was kept.
  - `CoopNav_FindPath` gains an optional `int includeJumps` (default 0) on a new overload, so the call sites stay as
    they are.
- [ ] **Step 4: Build CoopTests. Expected: it compiles.**
- [ ] **Step 5: Commit.** `coop: navmesh from geometry, piece queries, jump links as off-mesh connections (cache v4)`.

### Task 4: Calibration against the real engine (host and guest)

**Files:**
- Create: `tests/coop/jumplab.cpp` (target `CoopJumpLab`, linking
  `coop_navgeom`, `coop_navmesh`, `coop_jump`, `recastnav`; add it in `tests/coop/CMakeLists.txt` next to
  `CoopNavTool`)
- Create: `tools/coop/jumplab/gamejump.py`, `tools/coop/jumplab/tests/test_gamejump.py`

**Interfaces:**
- Consumes: Task 3's `CoopNav_WallDistance`; Task 2's `bot_jumpplan` and its `jumpplan done` event; `tools/bot/supervisor.py` `Side` (import only).
- Produces:
  - `CoopJumpLab sim --bsp <file> --takeoff x y z --vel x y z --force n --max-ms n [--until-z z] --frame-ms n`, which
    prints one JSON line `{"landed":…,"landing":[…],"apex":…,"frames":…}`. The simulation starts in the air at the
    takeoff with that velocity and the jump key held.
  - `gamejump.py calibrate --map M --side host|guest --plans N`, which writes `~/jedi-coop/jumplab/calib/<map>-<side>.json`
    and prints the pass rate.

- [ ] **Step 1: Write the failing test** `test_parse_jumpplan_event` in `test_gamejump.py`. It parses a sample
      `jumpplan done …` line into a dict with `takeoff`, `vel`, `landed`, `apex`, `frames`, `msec`, and `compare()`
      gives `ok=True` only when the landing is within 8 units horizontally and the apex within 4.
- [ ] **Step 2: Check it imports**: `python3.11 -c "import ast,sys;ast.parse(open(sys.argv[1]).read())"
      tools/coop/jumplab/tests/test_gamejump.py`.
- [ ] **Step 3: Implement `CoopJumpLab sim`** (BSP from `~/jedi-coop/jumplab/maps/<map>.bsp`, extracted from the
      game's pk3s by `gamejump.py` on first use).
- [ ] **Step 4: Implement `gamejump.py`.**
  - `calibrate` starts a headless pair at `--sim 1` on the map, on its own port (29960 + lane) with a scratch
    `BOT_STATE_DIR`.
  - It picks N plans over open floor: random navmesh points with ≥ 300 units of wall distance, from `CoopJumpLab
    spots --bsp <file> --n N` (`CoopNav_RandomPoint` + `CoopNav_WallDistance` from Task 3).
  - The plans cover Force 0–3, holds of 100–1000 ms, and run speeds 0–250.
  - On the chosen side it runs `setviewpos` to the run-up and then `bot_jumpplan`, reads the event, runs `CoopJumpLab
    sim` from the reported takeoff state, and compares.
  - It also records the real `msec` per frame. Use the median as `frameMs` from now on, and write it to
    `calib/frame.json`.
- [ ] **Step 5: Run the test, then calibrate.**
  - Run `gamejump.py calibrate --map kejim_post --side host --plans 40` and the same with `--side guest`.
  - **Expected:** ≥ 95% pass on each side. Below that, find which part of the port differs (compare the frame-by-frame
    origin the game logs with the simulation's) and fix `coop_jump.cpp`, with a unit test for the case. Rerun until
    it passes.
- [ ] **Step 6: Commit.** `jumplab: calibration of the jump simulator against the headless game, host and guest`.

### Task 5: Test world generator and the teacher

**Files:**
- Create: `code/coop/coop_jumplinks.{h,cpp}` (candidates and teacher; Task 7 adds the model path)
- Modify: `tests/coop/jumplab.cpp` (subcommands `gen`, `teach`, `export`, `tries`), `tests/coop/test_jump.cpp`,
  `tests/coop/CMakeLists.txt` (`coop_jumplinks.cpp` in CoopTests and the game DLL)

**Interfaces:**
- Consumes: Tasks 1–4.
- Produces:
```cpp
typedef struct { float takeoff[3], target[3], dir[2]; float runup, landDepth; int fromComp, toComp, shortcut; } coopJumpCandidate_t;
void CoopJumpLinks_Candidates( coopNavMesh_t *mesh, const coopJumpWorld_t *w, int maxCount, std::vector<coopJumpCandidate_t> &out );
#define COOPJUMP_FEATURES 24
void CoopJumpLinks_Features( const coopJumpWorld_t *w, const coopJumpCandidate_t *c, int forceLevel, float out[COOPJUMP_FEATURES] );
typedef struct { coopJumpPlan_t plan; coopJumpResult_t result; int ok; } coopJumpTry_t;
int  CoopJumpLinks_Teach( const coopJumpWorld_t *w, coopNavMesh_t *mesh, const coopJumpCandidate_t *c, int forceLevel,
		int frameMs, coopJumpPlan_t *best, float *margin, std::vector<coopJumpTry_t> *tries );	// 1: feasible
int  CoopJumpLinks_Landed( coopNavMesh_t *mesh, const coopJumpWorld_t *w, const coopJumpCandidate_t *c,
		const coopJumpResult_t *r, float *margin );		// on c's target piece, standing, no damage, not in a hazard
```
  - **Candidates:**
    - Takeoff points every 16 units along `CoopNav_BoundaryEdges`.
    - Each gets a target: the nearest point on another component's edge within reach (horizontal ≤ 460, dz from −384
      to +418), or a same-component shortcut by the spec's rule (path ≥ 3× and ≥ 256 longer).
    - `dir` points from takeoff to target. `runup` = `CoopNav_RayClear` backwards. `landDepth` = `CoopNav_RayClear`
      on the target piece along `dir`.
  - **Features (24):**

    | Index | Feature |
    |---|---|
    | 0 | Horizontal distance |
    | 1 | dz |
    | 2 | landDepth |
    | 3 | runup |
    | 4–11 | Highest solid top relative to the takeoff, at 8 evenly spaced points along the line, from `CoopJump_Trace` downward probes |
    | 12–19 | Ceiling clearance at the same points, capped at 512 |
    | 20–23 | One-hot Force level |

  - **Teacher search:**
    - Offsets of ±20° and ±10° on `dir`, and 0.
    - Run speeds {0, 100, 160, 210, 250}, limited by `runup`: the speed reached over that run-up, from Task 1's
      acceleration.
    - Holds from 0 to 1000 ms in `frameMs` steps (Task 4's `calib/frame.json`), simulated with the height-based hold
      `untilZ = target z + 8`.
    - Label order: margin ≥ 8, then shortest hold, then slowest run, then largest margin.
    - **Search order, for speed:**
      - Loop over holds from shortest, then speeds from slowest. For each pair, simulate the 5 directions and keep the
        largest margin. Stop at the first hold and speed pair that lands with margin ≥ 8: that is the label, so
        nothing is lost.
      - **Prefilter, before simulating:** skip a pair when the highest rise at that Force level (from Task 1's tests)
        is below dz, or when the airtime at that rise times the top speed reachable over `runup` is shorter than the
        gap.
      - With the height-based hold, any `maxMs` past the time to reach `untilZ` gives the same arc. Stop the hold
        loop there.
  - **Teacher threads:** a fixed pool of `hw threads − 2`.

- [ ] **Step 1: Write the failing tests** in `test_jump.cpp`:
  - `teach_gap_feasible_at_force0`: a 96-wide gap between two floors at the same height is feasible at Force 0, with
    a run of ≥ 200.
  - `teach_tower_needs_force2`: a 160-high platform is infeasible at Force 0 and 1, and feasible at Force 2 with a
    hold > 0.
  - `teach_crouch_target_infeasible`: the target is floor under a 48-high roof, so `COOPNAV_AREA_CROUCH` (Review
    Focus 2).
  - `teach_hazard_and_wrong_piece_fail`: a landing inside a hazard box, or past the target on a lower floor, is not
    `Landed` (Review Focus 3).
  - `teach_label_order`: two holds that both land with margin ≥ 8 give the shorter one.
  - `candidates_cover_both_ways`: the floor + platform level has candidates floor → platform and platform → floor.
- [ ] **Step 2: Build CoopTests. Expected: compile errors.**
- [ ] **Step 3: Implement `coop_jumplinks.cpp`'s candidates, features, teacher and landing check.**
- [ ] **Step 4: Build CoopTests. Expected: it compiles.**
- [ ] **Step 5: Implement the `CoopJumpLab` subcommands.**
  - `CoopJumpLab gen --seed S --out level.json` writes a seeded level built from boxes:
    - a 2048² floor, 6–14 platforms at heights 16–400 and 48–384 wide;
    - gaps from 32 to 400, towers, 1–4 walls or pillars on likely arcs, and 0–3 low roofs;
    - 0–3 ramps or wedges (angled brushes, as in Task 1's `trace_angled_brush`) and platforms turned 0–45° about z,
      so the model sees real maps' angles;
    - sometimes a hazard box in a pit.
  - `CoopJumpLab teach --seeds A..B --out data/train.jld` writes records. The format is a 16-byte header (`JLD1`,
    nFeat 24, nOut 5, count), then per record 24 features, the label [feasible, holdMs, runSpeed, landing offset along
    dir, margin] and the seed as float32.
  - `CoopJumpLab export --seed S [--bsp file] --out level.json` writes boxes (or nothing for a BSP), navmesh polygons,
    the teacher's links with arcs, and every candidate with its geometry and teacher label, for the viewer and the
    trainer.
  - `CoopJumpLab tries --seed S --cand i` writes every try's arc and ok for one candidate.
- [ ] **Step 6a: Time the teacher.** Teach seeds 1..100, print records per second, and extrapolate to 4,000 seeds.
      Over 2 hours: profile (`sample` on the process) and speed up the trace grid or the prefilter before the full
      run.
- [ ] **Step 6: Produce data.** Run `nice build/tests/coop/CoopJumpLab teach --seeds 1..4000 --out
      ~/jedi-coop/jumplab/data/train.jld` and seeds 9001..9400 into `val.jld`. **Expected:** both files exist, with
      count > 500k and val > 50k. Print the time taken and records per second.
- [ ] **Step 7: Commit.** `coop: jump candidates, features and the teacher; jumplab: test-level generator and
      dataset`.

### Task 6: Training, export to a header, and the C++ forward pass

**Files:**
- Create: `tools/coop/jumplab/train.py`, `tools/coop/jumplab/tests/test_train.py`
- Create (generated, committed): `code/coop/coop_jumpmodel.h`
- Modify: `code/coop/coop_jump.{h,cpp}`, `tests/coop/test_jump.cpp`

**Interfaces:**
- Consumes: the `.jld` files, and `CoopJumpLab export` for the showcase seeds 9001–9005.
- Produces:
```cpp
#define COOPJUMP_OUTPUTS 4		// p(feasible), holdMs/1000, runSpeed/250, landing offset/256
int      CoopJump_ModelTrained( void );			// 0 with the placeholder header
void     CoopJump_ModelEval( const float in[COOPJUMP_FEATURES], float out[COOPJUMP_OUTPUTS] );
uint64_t CoopJump_ModelHash( void );
```
  - `coop_jumpmodel.h` defines:
    - `COOPJUMP_MODEL_TRAINED`, `COOPJUMP_MODEL_HASH`;
    - the feature means and stds, and weights and biases per layer (`static const float`);
    - `kJumpGoldenIn[16][24]` / `kJumpGoldenOut[16][4]`.

    Commit a placeholder first, with `TRAINED 0`, one-layer zero weights and golden values that match it.
  - `train.py --data DIR --out RUNDIR` trains:
    - an MLP 24 → 64 → 64 → 4 with ReLU and a sigmoid on output 0;
    - loss: BCE on feasible, plus L1 on the hold, speed and offset of feasible rows (weights 1, 2, 1, 0.5);
    - AdamW, lr 3e-3 with cosine decay, batch 4096, up to 60 epochs or 10 minutes, on MPS.

    Each epoch writes `RUNDIR/progress.json`: epoch, losses, val accuracy, recall at p > 0.5 against the teacher,
    median hold error in ms, and the share within one frame. It also writes `RUNDIR/epoch-NNN.json`: for each
    showcase candidate, p, hold and speed, and, after a `CoopJumpLab check` batch call, its verdict and arc.
    `--export` writes `code/coop/coop_jumpmodel.h` from the best epoch.
  - `CoopJumpLab check < plans.jsonl > results.jsonl` simulates the given plans against an exported level.

- [ ] **Step 1: Write the failing tests.**
  - C++ `model_golden_matches`: for all 16 golden rows, `|CoopJump_ModelEval − kJumpGoldenOut| < 1e-4`.
  - Python `test_export_roundtrip`: a 2-epoch run on 2,000 synthetic rows exports a header. Parsing it back and
    running the forward pass in numpy gives the torch outputs within 1e-5.
- [ ] **Step 2: Build CoopTests. Expected: a compile error** (no `CoopJump_ModelEval`).
- [ ] **Step 3: Implement** `CoopJump_ModelEval` (plain loops), `train.py` and `CoopJumpLab check`.
- [ ] **Step 4: Build CoopTests (compiles), and parse `test_train.py`.**
- [ ] **Step 5: Train for real.** Run `nice python3.11 tools/coop/jumplab/train.py --data ~/jedi-coop/jumplab/data
      --out ~/jedi-coop/jumplab/runs/<date> --export`.
  - **Expected:** on val, recall ≥ 0.97 at p > 0.5 (headroom for the ≥ 95% end-to-end target), and hold within one
    frame on ≥ 90%.
  - Otherwise widen the network (128) or add teacher data, in that order, and record what was tried in the run dir.
  - Then rebuild CoopTests (Task 9 runs `model_golden_matches`).
- [ ] **Step 6: Commit.** `jumplab: training on teacher labels, the model compiled into coop_jumpmodel.h`.

### Task 7: Jump links on the navmesh (model, then check) in the tool and the game

**Files:**
- Modify: `code/coop/coop_jumplinks.{h,cpp}`, `tests/coop/test_jump.cpp`, `tests/coop/jumplab.cpp` (`links`
  subcommand and an `--eval` report)
- Modify: `codeJK2/game/g_coop_nav.cpp`:
  - build with `keepPolyMesh` and a `coopJumpWorld_t` from the same geometry;
  - find the links;
  - `CoopNav_AddLinks`;
  - `CoopJump_ModelHash()` in `nav.key`;
  - new command `coop_jumplinks_dump <file>`.
- Modify: `codeJK2/cgame/cg_view.cpp` (the N view draws `view.links` as arcs: a parabola through from, a peak of
  max(from z, to z) + 24, and to, in cyan)

**Interfaces:**
- Consumes: Tasks 1–6.
- Produces:
```cpp
typedef struct { int maxCandidates; int topK; int budgetMs; int frameMs; } coopJumpLinkConfig_t;	// defaults 20000, 3, 900, calibrated
typedef struct { coopJumpPlan_t plan; int fromComp, toComp; float margin; } coopJumpLink_t;
typedef struct { int candidates, proposed, checked, kept, droppedPatch, ms, stoppedAtBudget, usedModel; } coopJumpLinkStats_t;
int  CoopJumpLinks_Find( coopNavMesh_t *mesh, const coopJumpWorld_t *w, const coopJumpLinkConfig_t *cfg,
		const std::atomic<int> *abort, std::vector<coopJumpLink_t> &out, coopJumpLinkStats_t *st );
void CoopJumpLinks_ToNav( const std::vector<coopJumpLink_t> &links, std::vector<coopNavLink_t> &nav, std::vector<unsigned char> &blob );
int  CoopJumpLinks_FromBlob( const std::vector<unsigned char> &blob, std::vector<coopJumpLink_t> &out );
```
  - **Model path:** for each candidate and each Force level 0–3, lowest first, run `CoopJumpLinks_Features` and then
    `CoopJump_ModelEval`. The first level with p > 0.5 gives the proposal.
  - **Check:** the top `topK` proposals per (fromComp, toComp, 64-unit cell of the takeoff) are each simulated with
    the proposed plan and with neighbours (hold ± 1 frame, speed ± 10%). The best passing one is kept.
  - **Patches:** drop any link with an arc point within 32 of a patch triangle.
  - **Fallback:** `!CoopJump_ModelTrained()` uses `CoopJumpLinks_Teach`, with no budget.
  - **Budget:** stop at `budgetMs` and keep what has been found.

- [ ] **Step 1: Write the failing tests.**
  - `jumplinks_find_joins_test_level`: on generator seed 9001, `Find` with the trained model keeps ≥ 95% of the
    teacher's feasible (fromComp, toComp) pairs.
  - `jumplinks_all_resimulate`: each kept link re-simulated at `frameMs` lands (`Landed` with margin ≥ 8).
  - `jumplinks_drop_near_patch`: one patch triangle next to a link's arc drops it (Review Focus 1).
  - `jumplinks_budget_stops`: with `budgetMs` 1 it returns quickly with `stoppedAtBudget` 1 and only valid links
    (Review Focus 4).
  - `jumplinks_blob_roundtrip`.
- [ ] **Step 2: Build CoopTests. Expected: compile errors.**
- [ ] **Step 3: Implement `coop_jumplinks.cpp`'s find, blob, and the `CoopJumpLab links --eval --seeds 9001..9400`
      report.** The report gives recall against the teacher, re-simulation failures, and hold error in frames.
- [ ] **Step 4: Build CoopTests, then run the eval** (a measurement, see Global Constraints).
  - The eval: recall ≥ 95%, 0 re-simulation failures, and hold within one frame on ≥ 90%.
- [ ] **Step 5: Game integration.**
  - Build the links on the navmesh worker thread after the tiles, in `g_coop_nav.cpp`. Log `COOP: jumplinks %s:
    candidates %d kept %d in %d ms (model %d)`.
  - The N view shows the arcs.
  - `coop_jumplinks_dump` writes JSON lines with from, to, force, run-up, speed, hold and untilZ.
- [ ] **Step 6: Check the time budget.**
  - Run `CoopJumpLab links --bsp` on the largest campaign `.bsp` by file size, plus kejim_post, artus_mine and
    yavin_trial. Each prints `ms`.
  - **Expected:** ≤ 1000 ms on top of the navmesh build.
  - On kejim_post and artus_mine, also run `CoopJumpLab links --bsp … --eval`, with the teacher fallback as the
    reference. Report the model's recall on real maps next to the synthetic one. Below 90%: add the missed shapes to
    the generator and retrain (Task 6 Step 5) before going on.
  - Leave this to Task 9: a headless loopback start of kejim_post (`loopback-test.sh`, port 29690, with this build), the second
    start says it loaded from cache, and its navmesh ready time is no slower than the first start's cache-hit time on
    the `bot` build.
- [ ] **Step 7: Commit.** `coop: jump links on the navmesh: the model proposes, the simulator checks, cached with the
      tiles; N view arcs`.

### Task 8: Browser view of the levels and the learning

**Files:**
- Create: `tools/coop/jumplab/serve.py`, `tools/coop/jumplab/viewer/index.html`, `viewer/app.js`, `viewer/style.css`
- Create: `tools/coop/jumplab/tests/test_serve.py`

**Interfaces:**
- Consumes: `CoopJumpLab export` / `tries` JSON, and `RUNDIR/progress.json` / `epoch-NNN.json`.
- Produces: `python3.11 tools/coop/jumplab/serve.py --run RUNDIR [--port 8791]`, serving:

  | Route | Serves |
  |---|---|
  | `/` | the viewer |
  | `/api/levels` | showcase seeds plus exported real maps |
  | `/api/level?seed=S` or `?map=M` | the level JSON, cached on disk |
  | `/api/progress` | `progress.json` |
  | `/api/epoch?n=N` | `epoch-NNN.json` |
  | `/api/tries?seed=S&cand=i` | the teacher's tries, which runs `CoopJumpLab tries` |

  Pin three.js r160 and OrbitControls, vendored into `viewer/vendor/` so it works offline.

- [ ] **Step 1: Write the failing test** `test_routes`. With a temporary run dir holding a progress file and two
      epoch files, and a stub level JSON, each route returns 200 with JSON of the right shape. An unknown epoch gives
      404. A `seed` that is not a number gives 400.
- [ ] **Step 2: Parse the test file** (Task 9 runs it).
- [ ] **Step 3: Implement the server and the viewer.**
  - **3D panel:**
    - boxes as lit grey blocks; navmesh polygons filled by height (blue low, orange high);
    - links as arcs: green checked, red refused, grey missed by the model;
    - orbit and zoom.
    - Clicking an arc shows a side card: takeoff, run speed, hold ms, Force level, margin.
    - A ▶ button flies a capsule along the arc in real time.
  - **Learning panel:**
    - loss, val recall and hold-error curves (inline SVG, no chart library);
    - live: it polls `/api/progress` every 2 s while training runs;
    - an epoch slider redraws the arcs from `epoch-NNN.json`, with a ▶ that plays through the epochs.
  - **Teacher tries:** a button on the side card draws all tries for that candidate faint red, with the chosen one
    green.
  - **Level picker:** showcase seeds and real maps (navmesh plus checked links, no brushes).
- [ ] **Step 4: Look at the page.** Start the server against the Task 6 run and open
      `http://127.0.0.1:8791` with Claude in Chrome in a new tab: page reads only, no game window. Check each of
      these, and screenshot the 3D panel and the learning panel:
  - the level draws;
  - an arc click shows its card;
  - ▶ flies the capsule;
  - the slider changes the arcs;
  - the curves show.
- [ ] **Step 5: Commit.** `jumplab: browser view of test levels, jump links and the learning`.

### Task 9: Real maps (host and guest), full suite, Windows build, review

**Files:**
- Modify: `tools/coop/jumplab/gamejump.py` (`maptest`), `tools/coop/jumplab/tests/test_gamejump.py`

**Interfaces:**
- Consumes: `coop_jumplinks_dump` (Task 7) and `bot_jumpplan` (Task 2).
- Produces: `gamejump.py maptest --map M --side host|guest --n 10`. It dumps the links, picks 10 at random (seeded,
  printed), runs each from its run-up point, and counts a pass when the bot ends standing within 24 units of the
  link's landing.

- [ ] **Step 1: Write the failing test** `test_maptest_pick_is_seeded`: the same seed gives the same 10 links, and a
      map with fewer links gives all of them.
- [ ] **Step 2: Implement `maptest`.**
- [ ] **Step 3: Run the real-map tests.**
  - Run `maptest` on kejim_post, artus_mine and yavin_trial, `--side host` and `--side guest`, at 1x, with the pairs
    in parallel on separate ports.
  - **Expected:** ≥ 9 of 10 land for each map and side.
  - Look into any failure with the game's frame log, and fix it with a unit test, as in Task 4.
- [ ] **Step 4: Run the full suite, once.**
  - Run `ctest --test-dir build` (every CoopTests test, old and new) and `python3.11 -m pytest tools/coop/jumplab/tests
    -q`. **Expected:** all pass.
  - Then the headless tests:
    - the loopback start of kejim_post twice (from Task 7 Step 6: the second is a cache hit, with no added time);
    - `playbook.py --sim 8` with `BOT_APP=~/jedi-coop/jumplab/app` and a scratch `BOT_STATE_DIR` on kejim_post and
      kejim_base (the playbooks with jump and gap legs), in parallel pairs. The same segments must pass as with the
      `bot` build. Rerun sim failures at 1x.
  - Fix what fails, then rerun what it can affect.
- [ ] **Step 5: Windows build.**
  - Run `nice cmake --build build-win64 -j8`.
  - **Expected:** exit 0. `objdump -p` on the game DLL shows only KERNEL32, winpthread and the api-ms CRT imports,
    as before.
- [ ] **Step 6: Review.** A Fable-model agent reviews the branch diff `bot..jumplab` against the spec. Fix what it
      confirms, then rerun the affected tests.
- [ ] **Step 7: Commit, then report to the user** with the numbers (calibration, recall, hold error, real-map passes,
      build time) and the viewer URL. Play Glass. Do not merge into `bot` or install without the user's OK.
