# In-game Jumps (navmesh routes + off-mesh jumps) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Co-op bots plan routes on the Recast/Detour navmesh. Every jump between navmesh pieces is a Detour off-mesh
connection. A small network, checked by an exact C++ port of the game's jump rules, says how to cross each one, and a
per-usercmd executor performs it.

**Architecture:**
- **`coop_jump`:** an engine-free port of `bg_pmove.cpp`'s jump path, taken from `jump-physics.md`. It has a brush
  sweep back-end, and an executor state machine that is the only source of jump inputs, both in the simulator and in
  the game. The simulator calls the executor, so the two cannot drift apart.
- **`coop_jumplinks`:** runs on the navmesh worker thread. It finds candidates between pieces, asks a proposer (the
  network, or a dev-only search) for a plan, verifies the plan with the simulator, and turns verified plans into
  off-mesh connections. These go in through a second `dtCreateNavMeshData` pass over the tiles that hold their start
  vertex, and are cached with the tiles.
- **Bot:** walks Detour straight paths behind `bot_navmesh`, and hands off-mesh corners to the executor. The waypoint
  planner stays as the fallback.

**Tech Stack:**
- C++11, engine-free in `code/coop`.
- Recast/Detour (`recastnav`, `DT_POLYREF64`).
- `CoopTests`.
- Python 3.11 with numpy, torch 2.6 and pytest. Used for the export round-trip, the feature fixture and `gamejump.py`.
- Headless loopback runs.

**Spec:** `docs/coop/jumping-model.md` (sections 3, 4 and 6; 3e is the user's decided design) and
`docs/coop/jump-physics.md` (the per-usercmd rules the C++ port follows, with `file:line`). Background:
`docs/superpowers/specs/2026-12-12-jump-learning-design.md`. This plan replaces
`docs/superpowers/plans/2026-12-12-jump-learning.md`. Do NOT port from `tools/coop/jumplab/proto/sim.py`: it has the
seven known errors D1–D7.

## Controller rulings (2026-12-12)

- **Tile size** 176 cells (704 units); see Task 9.
- **`bot_navmesh` defaults to 0.** Task 18 sets the default to 1 once the Task 17 real-map runs pass on host and guest.
- **`coop_jumplinksSearch`** (the simulator-checked search proposer) is for tests and development only: default 0,
  never on in a release. The game uses the trained network.
- **Tests run once at the end** (Global Constraints). Step lists that say "run the affected tests" mean: build it
  and move on.

## Global Constraints

- Never touch `~/jedi-coop/xhn11-OpenJK/install`, `~/jedi-coop/xhn11-home` or `~/jedi-coop/bot-app` (the user plays from them).
- Never open game windows; tests are headless only (`tools/xhn11/loopback-test.sh` style). Every headless co-op test also runs as the guest (client), not only the host.
- Builds run under `nice`. Kill only processes you started.
- **Tests at the end (project rule, overrides the step lists below).** Implementers write every test the task names, build to check that it compiles, and commit. They do not run CoopTests, pytest or headless runs while implementing. All tests run once, in Task 18. The only exceptions are Task 6's calibration runs, which measure the game and are needed to fix the port.
- No game-derived data in git (the `fork` remote is public): no level geometry, no per-map jump lists, no walkthrough notes. Test fixtures must be synthetic or tiny hand-made geometry.
- Commit with explicit `git add <paths>`, never `-A`/`-a`. Commit messages start with `coop:` or `jumplab:` and end with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.
- Do not touch `tools/coop/jumplab/proto/` (another agent owns it).
- Push only to remote `fork`, never `origin`. A Fable-model review happens before merging.

Project rules this plan adds:

- **Worktree.** Work only in `/Users/michalkudrnac/jedi-coop/wt/jumpgame` (branch `jumpgame`).
- **Builds.**
  - Never run `~/jedi-coop/tools/xhn11/build-mac.sh` or `build-win.sh`. They build `xhn11-OpenJK`, install into the
    forbidden `install/`, and overwrite the brother's `dist/` zip.
  - The worktree has its own `build/`, `install/` and `build-win64/` (Task 1, Task 18). They are untracked; never
    `git add` them.
- **Headless runs.**
  - Use `install/JediOutcast/openjo_sp.arm64.app` from this worktree.
  - Work dirs go under `~/jedi-coop/jumplab/runs/<task>/`.
  - Ports: 29400 + 10 × task number (+1, +2 … for parallel pairs).
  - Calibration runs at 1x, never `--sim 8`.
  - A headless run that sets coordinates reads them at run time from the game (`bot_jumpcal_spot`,
    `coop_navmeshPoint`, `coop_jumplinks_dump`), or from an untracked file under `~/jedi-coop/jumplab/calib/`. Never
    from a file in git.
- **Engine-free modules.** Every `code/coop/*` module stays engine-free: no `q_shared.h`, no `gi.*`. The game DLL
  gets no new library. Add new `.cpp` files to `codeJK2/game/CMakeLists.txt` (next to
  `"${SPDir}/coop/coop_navmesh.cpp"`) and to `tests/coop/CMakeLists.txt` `CoopTestFiles`.
- **Units and conventions.**
  - Units are the game's (x, y, z up).
  - The simulator state holds the player **origin**: feet = origin − 24. Box mins are (−16, −16, −24), maxs
    (16, 16, 40).
  - Plan points (`runFrom`, `takeoff`, `aim`, `landing`) are **feet**.
  - Test floors never put an origin at exactly z = 0.0. That turns off the apex cap and the drop rule
    (`jump-physics.md` 2.9). Use floor tops at z = 8 (origin 32).
- **Physics constants** (`jump-physics.md` 1):

  | Constant | Value |
  |---|---|
  | `JUMP_VELOCITY` | 225 |
  | gravity | 800, or the worldspawn `gravity` key |
  | `g_speed` | 250 |
  | `pm_accelerate` | 12 |
  | `pm_airaccelerate` | 4 |
  | `pm_friction` | 6 |
  | `pm_stopspeed` | 100 |
  | `pm_airDecelRate` | 1.35 |
  | `STEPSIZE` | 18 |
  | `MIN_WALK_NORMAL` | 0.7 |
  | `OVERCLIP` | 1.001 |
  | `SURFACE_CLIP_EPSILON` | 0.125 |
  | `H` | {32, 96, 192, 384} |
  | `S` | {225, 420, 590, 840} |
  | Ground trace depth | 0.25 |
  | Server frame | 50 ms |
  | Simulator frame (`COOPJUMP_FRAME_MS`) | 8 ms until calibration C6 says otherwise |

- **Detour facts (settled):**
  - `passFilter` = `(flags & include) != 0 && (flags & exclude) == 0`. Per-bot Force limits use EXCLUDE bits.
  - Flag bits: walk 1, crouch 2, `JUMP` 4, `JUMP_UNKNOWN` 8, `FORCE1` 16, `FORCE2` 32, `FORCE3` 64.
  - Areas: `COOPNAV_AREA_JUMP0`..`JUMP3` = 3..6. Area costs are {1.5, 3, 4.5, 6}: Detour multiplies cost by length,
    so this approximates `CoopMove_Cost`'s flat + 100 + 300·L for a ~200-unit jump.
  - The default filter (guide line) excludes `JUMP|JUMP_UNKNOWN`.
  - A connection is stored only in the tile containing its start vertex, and only if the start lies within that tile's
    xz bounds and its height range ±climb (`classifyOffMeshPoint`).
  - Its end links only if it lies in the same tile or one of the **8 neighbouring tiles** (`connectExtOffMeshLinks`).
    It must also be within the connection radius horizontally and 18 (climb) vertically of a polygon. Otherwise Detour
    drops it silently.
  - Detour joins an off-mesh end only in the start's tile or its 8 neighbours. Ruling: raise `cfg->tileSize` from 64
    to 176 cells (704 units), so every jump end (gap ≤ 650) lands in a neighbour tile. Check that Detour's tile and
    polygon bits still fit the largest campaign map. Candidates whose end still falls outside are dropped and counted.
  - Per tile, `vertCount + 2 × connections` must stay < 0xffff.
- **Cache key.** It includes `COOPNAV_VERSION` 4, `COOPJUMP_SIM_VERSION` (bumped by every simulator fix) and the
  proposer's hash (`COOPJUMP_MODEL_HASH`, or the search tag).
- **Python dependency.** Task 8 (features) starts only after the parent agent or user confirms that the Python feature
  definitions (`tools/coop/jumplab/proto/`, `gamesim.py`) are final. Nothing else waits for the Python track.

**Build and test commands** (used by every task):

```sh
cd /Users/michalkudrnac/jedi-coop/wt/jumpgame
# once (Task 1):
nice cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release -DBuildCoopTests=ON -DBuildJK2SPEngine=ON \
  -DBuildJK2SPGame=ON -DBuildJK2SPRdVanilla=ON -DCMAKE_INSTALL_PREFIX=$PWD/install
# unit tests (a name prefix runs only those, Task 1):
nice cmake --build build --target CoopTests -j8 && build/tests/coop/CoopTests <prefix> [<prefix> ...]
# game for headless runs:
nice cmake --build build -j8 && cmake --install build >/dev/null && \
  /usr/libexec/PlistBuddy -c 'Add :NSHighResolutionCapable bool true' install/JediOutcast/openjo_sp.arm64.app/Contents/Info.plist 2>/dev/null; \
  codesign --force --deep -s - install/JediOutcast/openjo_sp.arm64.app
APP=/Users/michalkudrnac/jedi-coop/wt/jumpgame/install/JediOutcast/openjo_sp.arm64.app
# headless: GUEST=0 for host only; bot commands go through bot_cmdFile (read every 50 ms, then deleted)
/Users/michalkudrnac/jedi-coop/tools/xhn11/loopback-test.sh $APP <port> <map> <secs> <work> \
  "+set bot_enable 1 +set bot_cmdFile <work>/host/cmd.cfg" "+set bot_enable 1 +set bot_cmdFile <work>/guest/cmd.cfg"
```

## Review Focus

1. **The guest's clock.**
   - On the guest, `ps.commandTime` follows the host's snapshots (`Coop_GuestAdvanceTime`). It can jump forward by
     100+ ms or step back.
   - A hold timed from `commandTime` must still release, never see a negative elapsed time, and never press twice.
   - Test `exec_commandtime_jumps` (Task 3).
2. **An overshoot onto the wrong floor.**
   - The simulator lands, without damage, on a piece under or beyond the target.
   - The link must be refused by the piece check, not kept because "it landed".
   - Test `jumplinks_overshoot_refused` (Task 11).
3. **Detour drops connections silently.**
   - This happens when the end is off the mesh, more than one tile away, or the tile's vertex budget is full.
   - Each case must be counted in the log line, and the plan table must not keep a plan whose connection is gone.
   - Test `navOffMeshDropsCounted` (Task 9).
4. **The Force level changes mid-level.**
   - Cases: the guest is Jan (Force 0), a script or Luke's bonus changes Levitation, or Force points are low.
   - A route planned earlier must not run a jump the player can no longer make. It waits for points, or replans,
     uncounted.
   - Test `plan_usable_force_rules` (Task 3).
5. **Origin z exactly 0.0 on real maps.**
   - The game tests `forceJumpZStart` and `jumpZStart` for truth. A takeoff with origin z 0.0 turns off the apex cap
     and the drop rule.
   - The port must do the same, or links verified there are wrong.
   - Test `jump_zstart_zero_quirk` (Task 2).

---

### Task 1: Build setup, test harness, jump world (brush sweep)

**Files:**
- Modify: `tests/coop/main.cpp` (name-prefix filter), `tests/coop/coop_test.h` (`CHECK_NEAR`), `tests/coop/CMakeLists.txt`, `codeJK2/game/CMakeLists.txt`
- Create: `tests/coop/test_levels.h` (move `BoxPlanes` and `TestLevel` out of `tests/coop/test_navmesh.cpp`, add brushes from planes and patches)
- Modify: `tests/coop/test_navmesh.cpp` (include `test_levels.h`)
- Modify: `code/coop/coop_navgeom.{h,cpp}` (`patchTris`), `code/coop/coop_navmesh.{h,cpp}` (`CoopNav_LevelGeometry`, used by `CoopNav_Build`)
- Create: `code/coop/coop_jump.h`, `code/coop/coop_jumpworld.cpp`
- Test: `tests/coop/test_jump.cpp`

**Interfaces:**
- Consumes: `coopNavGeometry_t`, `CoopNav_Geometry`, `CoopNav_AddModel`, `CoopNav_AddBox`, `coopNavConfig_t` (all existing).
- Produces:

```cpp
// coop_test.h
#define CHECK_NEAR( a, b, tol )   // fails when |a - b| > tol; prints both as %.4f
// CoopTests [prefix ...]: runs only tests whose name starts with one of the prefixes (no args: all)

// coop_navgeom.h: coopNavGeometry_t gains
std::vector<float> patchTris;      // the patches' triangles again, 9 floats each (also still in tris)
// coop_navmesh.h
void CoopNav_LevelGeometry( const coopNavBsp_t *bsp, const coopNavConfig_t *cfg, coopNavGeometry_t *out );
	// exactly what CoopNav_Build collides with: CoopNav_Geometry + cfg->models + cfg->boxes

// coop_jump.h
#define COOPJUMP_SIM_VERSION 1         // bump with every change to what the simulator predicts (cache key)
typedef struct { float fraction; float endpos[3]; float normal[3]; int startSolid, allSolid; } coopJumpTrace_t;
typedef void ( *coopJumpTraceFn )( void *ctx, const float start[3], const float mins[3], const float maxs[3],
	const float end[3], coopJumpTrace_t *out );
typedef struct { coopJumpTraceFn trace; void *ctx; float gravity; } coopJumpWorld_t;
struct coopJumpBrushes_t {             // the engine-free back-end (worker thread)
	std::vector<coopNavPlane_t> planes;   std::vector<int> first;   std::vector<float> bounds;
	float gridOrig[2]; int gridW, gridH;  std::vector<std::vector<int> > cells;   // 256-unit buckets
	std::vector<float> patchTris;  std::vector<float> hazards;
};
void  CoopJump_BrushesFromGeometry( const coopNavGeometry_t *geo, coopJumpBrushes_t *out );
void  CoopJump_BrushTrace( void *ctx, const float start[3], const float mins[3], const float maxs[3], const float end[3], coopJumpTrace_t *out );
void  CoopJump_BrushWorld( coopJumpBrushes_t *b, float gravity, coopJumpWorld_t *out );
int   CoopJump_NearPatch( const coopJumpBrushes_t *b, const float *originPts, int numPts, float within );  // 1: a point within `within` of a patch triangle
int   CoopJump_InHazard( const coopJumpBrushes_t *b, const float feet[3] );
float CoopJump_MapGravity( const char *entities );     // worldspawn "gravity", else 800
```

- [ ] **Step 1: Configure the build**

  Run the configure line from Global Constraints. Expected: `build/Makefile` exists. `nice cmake --build build
  --target CoopTests -j8` succeeds before any change.

- [ ] **Step 2: Write the failing tests** in `tests/coop/test_jump.cpp`.

  Wall: `TestLevel::Box(100,-64,0, 132,64,128)`. Wedge planes: bottom z ≥ 0; x ≤ 200;
  `n = (-0.7071, 0, 0.7071), d = -70.71` (the slope z = x − 100); |y| ≤ 64.

  ```cpp
  COOP_TEST( trace_box_hits_wall ) {   // a player box swept along +x at origin z 64 into a box wall at x = 100
  	// fraction < 1, endpos x == 100 - 16 - 0.125 (CHECK_NEAR 0.01), normal (-1, 0, 0), startSolid 0
  }
  COOP_TEST( trace_angled_brush ) {    // the 45° wedge
  	// sweep origin (0, 0, 50) -> (300, 0, 50): endpos x 109.82 (tol 0.02), normal (-0.7071, 0, 0.7071) (tol 1e-3)
  }
  COOP_TEST( trace_start_solid ) {     // start inside a box: startSolid 1, allSolid 1 (end inside too), fraction 0
  }
  COOP_TEST( trace_grid_long_and_far ) {
  	// a box 3000 away is never hit
  	// a trace 0 -> 1000 along x hits a box at x 700 (endpos x 683.875)
  }
  COOP_TEST( trace_zero_length_position_test ) {   // start == end: inside a box gives startSolid 1; in the open, fraction 1
  }
  COOP_TEST( jump_world_patch_and_hazard ) {
  	// TestLevel with one flat 3x3 patch at z 100 and a lava brush (COOPNAV_CONTENTS_LAVA)
  	// NearPatch: a point 20 above the patch -> 1 at 32; a point 40 above -> 0
  	// InHazard: feet inside the lava box -> 1
  	// MapGravity("{ \"classname\" \"worldspawn\" \"gravity\" \"400\" }") == 400; no key -> 800
  }
  ```

- [ ] **Step 3: Run them and watch them fail**

  Run: `build/tests/coop/CoopTests trace_ jump_world`. Expected: link or compile failure, because the symbols are
  missing.

- [ ] **Step 4: Implement**
  - **The filter.** `main.cpp` takes argv prefixes.
  - **`test_levels.h`:**
    - `TestLevel::Brush(planes, contents)` adds a brush from arbitrary planes.
    - `TestLevel::Patch(points9, z)` adds a 3×3 patch with a model surface range covering it.
    - `test_navmesh.cpp` keeps its tests unchanged.
  - **`CoopNav_LevelGeometry`.** Factor it out of `CoopNav_Build`, which then calls it. `CoopNav_Geometry` also fills
    `patchTris`.
  - **`CoopJump_BrushTrace`.** Port `CM_TraceThroughBrush` (`code/qcommon/cm_trace.cpp:384`): plane distances
    expanded by the box's support point, `SURFACE_CLIP_EPSILON` 0.125. Zero length is `CM_TestBoxInBrush`.
  - **Bevels.** `CoopJump_BrushesFromGeometry` appends each brush's 6 axial bounding planes to its own (the BSP
    brushes keep their bevel sides, but `TestLevel` wedges have none; axial bounding planes are valid for any convex
    brush).
  - **Grid.** Brushes are bucketed by `bounds` into 256-unit cells. A trace visits the cells of its swept AABB, and a
    per-trace stamp skips duplicates.

- [ ] **Step 5: Run the tests** `build/tests/coop/CoopTests trace_ jump_world nav`. Expected: PASS, and the existing
  `nav*` tests are unchanged.

- [ ] **Step 6: Commit**

```bash
git add tests/coop/main.cpp tests/coop/coop_test.h tests/coop/CMakeLists.txt tests/coop/test_levels.h tests/coop/test_navmesh.cpp \
  tests/coop/test_jump.cpp code/coop/coop_navgeom.h code/coop/coop_navgeom.cpp code/coop/coop_navmesh.h code/coop/coop_navmesh.cpp \
  code/coop/coop_jump.h code/coop/coop_jumpworld.cpp codeJK2/game/CMakeLists.txt
git commit -m "coop: jump world: box sweep against the level's brushes (CM_TraceThroughBrush port), test filter

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>"
```

---

### Task 2: The per-usercmd pmove port (`CoopJump_Step`)

**Files:**
- Create: `code/coop/coop_jump.cpp`
- Modify: `code/coop/coop_jump.h`, `tests/coop/CMakeLists.txt`, `codeJK2/game/CMakeLists.txt`
- Test: `tests/coop/test_jump.cpp`

**Interfaces:**
- Consumes: Task 1 (`coopJumpWorld_t`, `CoopJump_BrushWorld`, `TestLevel`).
- Produces:

```cpp
#define COOPJUMP_FRAME_MS 8
#define COOPJUMP_PMF_JUMP_HELD 1
#define COOPJUMP_PMF_JUMPING   2
#define COOPJUMP_PMF_TIME_LAND 4
extern const float coopJumpHeight[4], coopJumpStrength[4];
typedef struct {
	float origin[3], velocity[3];          // origin = feet + 24
	int   groundEntity, walking, groundPlane;  float groundNormal[3];
	int   pmFlags, pmTime;
	float forceJumpZStart, jumpZStart;     // 0 = none (tested for truth, as the game does)
	int   forceLevel, forcePower, levActive, forceJumpCharge, levDebounce, regenDebounce;
	int   commandTime;                     // ms; level time = (commandTime / 50) * 50
	int   damage, hitCeiling, stepUps, fpMin;  // what happened so far (fall damage summed, a trace up cut the rise, air step-ups, lowest forcePower)
} coopJumpState_t;
typedef struct { int msec; float yaw; int forwardmove, rightmove, upmove; } coopJumpCmd_t;
void CoopJump_InitState( coopJumpState_t *s, const float feet[3], int forceLevel, int forcePower );  // on the ground, at rest, commandTime 0
void CoopJump_Step( const coopJumpWorld_t *w, coopJumpState_t *s, const coopJumpCmd_t *cmd );        // A2-A3 then B1-B10 of jump-physics.md 2
int  CoopJump_FallDamage( float dropBelowTakeoff, int forceLevel );   // 2.9: delta = (drop - max(128, H)) / 2; >= 50 -> int(int(delta) / 2 / 2)
float CoopJump_MaxRise( int forceLevel );   // full-hold apex + STEPSIZE: 49.6, 113.2, 208.5, 401.4
```

Expected values come from `tools/coop/jumplab/jk2v.py` (`python3.11 -c "import jk2v; …"`, run from
`tools/coop/jumplab`) at 8 ms, plus hand derivations for the horizontal cases. All tests run on a `TestLevel` floor
box with its top at z = 8 and the bot standing (origin z 32). A "hold of h ms" means `upmove 127` on every Pmove
whose start time since the press is less than h; the press itself has t = 0. Tolerance is ±0.1 unless stated.

- [ ] **Step 1: Write the failing tests**

| Test | Setup | Assertions |
|---|---|---|
| `jump_flat_standing` | Force 0 tap (1 Pmove up 127) | apex 31.64; back on the floor at origin z 32 ± 0.25; `damage` 0 |
| `jump_frame_push` | taps at Force 0–3, the velocity after the press Pmove | vz 218.6 / 260.6 / 277.6 / 302.6 (±0.01) (D2: 225 + S/10 − 800·0.008); tap apex 31.64 / 44.55 / 50.41 / 59.67 |
| `jump_force_hold_heights` | full hold (3000 ms) | apex 31.64 / 95.18 / 190.53 / 383.37 |
| `jump_hold_curve` | holds 50 / 200 / 300 / 400 / 800 | Force 1: 55.29 / 86.39 / 95.79 / 95.18 / 95.18 (D3: never > 96); Force 2: 62.35 / 97.27 / 121.64 / 143.54 / 190.53; Force 3: 73.06 / 112.46 / 140.21 / 165.33 / 264.9 |
| `force_points_rules` | Force 1–3 full hold, fp 100 | `fpMin` 90 / 75 / 50 (drains 2 / 5 / 10) |
| | `regenDebounce = 1 << 30` | fp 0 → apex 64.09 / 64.76 / 65.50; fp 10 → 65.77 / 100.85 / 107.84 (D5) |
| `force_regen_rate` | fp 50, standing still with empty cmds for 1000 ms (125 Pmoves) | fp 57 (strict `regenDeb < level_time` with 50 ms level time gives +1 per 150 ms) |
| `run_reaches_speed` | forwardmove 127 for 1 s | horizontal speed 250.0 (±0.01) |
| | forwardmove 64 | 125.98 (±0.01) |
| | forwardmove 45 | 88.58 (±0.01) |
| `run_jump_reach` | speed 250 reached, then press with full hold, landing back on the same floor | horizontal distance from the press origin to the landing origin 142 / 220 / 364 / 612 (±3) for Force 0–3 |
| `air_control_game_units` | one 8 ms Pmove in the air at vel (250, 0, 100) | wish +y (yaw 90, f 127): vy 4.064, vx 250 (D1) |
| | wish −x (yaw 180, f 127) | vx 244.5136 (the 1.35 decel) |
| | wish +x | vx 250 |
| `step_up_18_not_19` | walk (f 127, 1 s) at a step box whose top is 18 above the floor | on top, origin z 50 ± 0.25 |
| | the same with 19 | origin x ≤ step face − 16 + 0.2 |
| `air_step_up` | in the air at vel (250, 0, −100), a box face 4 ahead whose top (the lip) is 10 above the feet | lands on top, feet z == lip ± 0.25, `stepUps` ≥ 1 |
| | lip 20 above the feet | never on top |
| `fall_damage_rule` | `CoopJump_FallDamage(drop, L)` | 227.9 / 228 at L0 → 0 / 12; 291.9 / 292 at L2 → 0 / 12; 483.9 / 484 at L3 → 0 / 12; 278 at L1 → 18; −50 → 0 |
| | state at origin z 332 over the floor (origin 32 when standing), first Step misses the ground → `jumpZStart` = 332 | after landing, `damage` == 21 (delta (300 − 128) / 2 = 86) |
| `jump_ceiling_cuts_rise` | Force 3 full hold under a ceiling box whose bottom is 150 above the feet | apex ≤ 150 − 64 + 0.25; `hitCeiling` 1 |
| `jump_zstart_zero_quirk` | floor top at z −24, so the origin is exactly 0.0; Force 1, hold 400 | apex 126.92 (jk2v `d3=False`; the normal floor gives 95.18); `forceJumpZStart` 0 at the press |

- [ ] **Step 2: Run and watch them fail.** `build/tests/coop/CoopTests jump_ force_ run_ air_ step_ fall_`. Expected:
  FAIL / undefined.

- [ ] **Step 3: Implement `CoopJump_Step`** as `jump-physics.md` 2.2–2.10, in that order:
  - **A3 Force update:** drain 5 at most once per `levDeb < level_time`; regen +1 when no power is active.
  - **B1–B10:** GroundTrace (0.25 down, kickoff rule, normal z < 0.7 too steep), WalkMove (`CheckJump` first, then
    Friction, CmdScale, Accelerate 12, Clip), AirMove (`CheckJump` METROID branch on the press frame too, raw command
    wish, ×1.35 against the velocity, Accelerate 4, the D3 cap), StepSlideMove / SlideMove (4 bumps, 5 planes,
    OVERCLIP, trapezoid gravity, step-up 18 with the rising rule), and CrashLand (`CoopJump_FallDamage`, `TIME_LAND`
    with `pmTime` 250).
  - **Truth tests:** `forceJumpZStart` and `jumpZStart` are tested for truth exactly as in 2.9.
  - **Left out:** water, ducking, special jumps (2.5.1), knockback and slow-mo.

- [ ] **Step 4: Run the tests.** Same command. Expected: PASS. If a jk2v number is off by more than its tolerance,
  find the rule the port broke; do not change the number.

- [ ] **Step 5: Commit** with `git add code/coop/coop_jump.h code/coop/coop_jump.cpp tests/coop/test_jump.cpp tests/coop/CMakeLists.txt codeJK2/game/CMakeLists.txt` and message `coop: jump simulator: per-usercmd port of the game's jump rules (jump-physics.md)`.

---

### Task 3: Plan, executor state machine, `CoopJump_Simulate`

**Files:**
- Modify: `code/coop/coop_jump.{h,cpp}`
- Test: `tests/coop/test_jumpexec.cpp` (add to `CoopTestFiles`)

**Interfaces:**
- Consumes: Task 2 (`CoopJump_Step`, `coopJumpState_t`, `coopJumpCmd_t`).
- Produces:

```cpp
typedef struct {
	float runFrom[3], takeoff[3], aim[3];  // feet
	float yaw;          // takeoff direction, degrees (absolute)
	float speed;        // 0..250
	int   forceLevel;   // the lowest FP_LEVITATION level the player needs (the fall rule uses it too)
	int   holdMs;       // time hold
	float releaseZ;     // feet z where the verified run let go (1e9: none)
	int   turnMs;       // 0: straight
	float landing[3], apexZ, margin;
	int   fpUsed;       // Force points the verified run used (100 - fpMin)
} coopJumpPlan_t;
typedef struct {                             // a jump candidate (plain data; Tasks 8, 10, 11, 15 fill and read it)
	float takeoff[3], aim[3], dir[2];        // feet; dir unit, flat
	float dist, dz, landDepth, runup;        // units, before /256
	int   drop, fromPiece, toPiece;          // pieces: mesh components (-1 in the feature fixture)
} coopJumpCand_t;
enum { COOPJUMP_EXEC_RUNUP, COOPJUMP_EXEC_HOLD, COOPJUMP_EXEC_AIR, COOPJUMP_EXEC_LANDED, COOPJUMP_EXEC_FAILED };
typedef struct { float origin[3], velocity[3]; int onGround, commandTime; } coopJumpSense_t;
typedef struct {
	int phase, startTime, pressTime, lastTime, left;   // left: seen off the ground after the press
	float releaseFeetZ, apexFeetZ, takeoffPos[3], takeoffVel[3];
	int heldMs; const char *why;
} coopJumpExec_t;
typedef struct {
	int verdict, landed, ms, frames, hitCeiling, damage, stepUps, fpMin, heldMs;
	float landing[3], apexZ, takeoff[3], takeoffVel[3], releaseZ;  // feet; releaseZ 1e9 when held to the end
	const char *why;
} coopJumpResult_t;
float CoopJump_RunupLength( float speed, int frameMs );   // from a stand until CoopJump_SpeedOk
int   CoopJump_SpeedOk( float speed, float target );      // |speed - target| <= max(0.1 * target, 15)
void  CoopJump_ExecBegin( coopJumpExec_t *e, const coopJumpPlan_t *p, int commandTime );
int   CoopJump_ExecStep( coopJumpExec_t *e, const coopJumpPlan_t *p, const coopJumpSense_t *s, coopJumpCmd_t *cmd ); // fills yaw/f/r/u; returns phase
int   CoopJump_Simulate( const coopJumpWorld_t *w, const coopJumpPlan_t *p, int frameMs, coopJumpResult_t *r, std::vector<float> *arc ); // from runFrom at rest, fp 100; arc: origins per frame
int   CoopJump_SimulateFrom( const coopJumpWorld_t *w, const coopJumpPlan_t *p, coopJumpState_t *s, coopJumpExec_t *e, int frameMs,
          coopJumpResult_t *r, std::vector<float> *arc );   // continue a plan from a given state (calibration prediction, replays)
const char *CoopJump_PlanParse( int count, const char *const *words, const float hereFeet[3], coopJumpPlan_t *out, int *fp ); // NULL ok, else why
int   CoopJump_PlanUsable( const coopJumpPlan_t *p, int forceLevel, int forcePower );   // 1 go, 0 wait (points), -1 never (level too low)
```

The executor is the only source of jump commands. `CoopJump_Simulate` is a loop:

```
InitState at runFrom (feet, level p->forceLevel, fp 100)
ExecBegin(commandTime 0)
repeat:
    sense from the state
    ExecStep -> cmd
    cmd.msec = frameMs
    Step
until LANDED or FAILED
```

Phases (`jumping-model.md` 3f, as settled here):

| Phase | Commands | Ends |
|---|---|---|
| RUNUP | yaw = plan yaw; f = round(127·speed/250); r = lateral correction clamp(round(−4·offset), −32, 32), with `offset` the signed distance from the runFrom→takeoff line | Moving plan: press when `along ≥ −8` (feet within 8 of the takeoff along the line) and `SpeedOk`. FAILED "past the takeoff" when `along > 16` without a press. Standing plan (speed 0): f = r = 0 until horizontal speed < 10, then press |
| Press usercmd | u 127, r **0**, f ≥ 0, yaw exactly the plan yaw | — |
| HOLD | u 127; f = round(127·speed/250), the run-up stick kept in the air, as the model was trained (0 when standing); yaw kept | Release (u 0, never pressed again) when `elapsed ≥ holdMs` or feet z ≥ `releaseZ`, with `elapsed = max(0, commandTime − pressTime)`. Force 0: release after the press Pmove |
| AIR | from `turnMs` after the press: yaw toward `aim` each usercmd; f = round(127·speed/250) (unchanged) | LANDED when on the ground after having left it. FAILED on timeout: `holdMs + 2000` in the air, or 5000 overall |

- [ ] **Step 1: Write the failing tests.** Floors are `TestLevel` boxes with tops at z = 8.

| Test | Assertions |
|---|---|
| `runup_length_and_speed_ok` | `CoopJump_RunupLength(250, 8)` 13.9 ± 0.3; `(0, 8)` 0; `SpeedOk(226, 250)` 1, `(224, 250)` 0, `(74, 88.6)` 1, `(73, 88.6)` 0 |
| `exec_hold_by_time` | standing plan, Force 2, holdMs 200, releaseZ 1e9 → `r.apexZ − 8` 97.27 ± 0.1 (matches jk2v: the press is t = 0) |
| `exec_release_by_height` | standing, Force 3, holdMs 3000, releaseZ = 8 + 100 → `r.releaseZ` in [108, 111.5] and apex − 8 in [140, 160] |
| `exec_press_cmd_safe` | Simulate of a yawed plan (yaw +25 from the aim line, turnMs 150, speed 250). Record every cmd: exactly one 0→127 upmove edge; on it r == 0, f ≥ 0, yaw == plan yaw; no 127 after the first release |
| `exec_standing_waits` | ExecStep with a sense at the takeoff moving at 100 u/s returns RUNUP with u 0 and f 0; at 9 u/s it presses |
| `exec_fail_past_takeoff` | plan speed 250 with runFrom == takeoff (no run-up) → FAILED, why "past the takeoff" |
| `exec_commandtime_jumps` | hand-fed senses: commandTime 0, 8, 16, then 166 (+150) in the air with holdMs 100 → u 0 from the 166 step; then 120 (backwards) → still u 0, no second press, phase AIR |
| `simulate_gap_jump` | floors x < 0 and x ≥ 100 (top 8); Force 0, speed 250, runFrom (−120, 0, 8), takeoff (−20, 0, 8) → landed, landing x in [110, 130], landing z 8 ± 0.25 |
| `plan_lands_at_other_frame_rates` | the gap plan and a Force 2 plan onto a ledge 150 up (releaseZ = top + 40) land on the target at frameMs 8, 16 and 20 |
| `plan_parse` | 16 numbers `runFrom(3) takeoff(3) aim(3) speed holdMs releaseZ yaw turnMs force` parse; trailing `fp 10` sets *fp 10 |
| | `here 250 400 90 2` → runFrom = here, takeoff = here + yawDir·RunupLength(250)·2, aim = takeoff + yawDir·128 |
| | refused: force 4, speed 300, takeoff 300 from runFrom, holdMs −1 |
| `plan_usable_force_rules` | needed force 2 at level 1 → −1; level 2 with fp 20 and fpUsed 25 → 0; fp 30 → 1; force 0 at any fp → 1 |

- [ ] **Step 2: Run and watch them fail.** `build/tests/coop/CoopTests runup_ exec_ simulate_ plan_`. Expected: FAIL.
- [ ] **Step 3: Implement** the executor table above, plus `CoopJump_Simulate` / `SimulateFrom` as the loop shown.
  `arc` gets the origin after each Step. `apexZ`, `releaseZ`, `landing` and `heldMs` come from the executor state.
- [ ] **Step 4: Run the tests.** Same prefixes plus `jump_`. Expected: PASS.
- [ ] **Step 5: Commit** with `git add code/coop/coop_jump.h code/coop/coop_jump.cpp tests/coop/test_jumpexec.cpp tests/coop/CMakeLists.txt` and message `coop: jump executor (per usercmd) and plan simulation through it`.

---

### Task 4: Executor in the game: per usercmd, `bot_jumpplan`, `bot_jumpTrace`, event line

**Files:**
- Modify: `codeJK2/game/g_coop_bot.cpp`, `codeJK2/game/g_svcmds.cpp`, `codeJK2/game/g_coop.h`, `codeJK2/game/g_coop_nav.cpp` (the gi.trace back-end)

**Interfaces:**
- Consumes: Task 3 (`CoopJump_ExecBegin`, `ExecStep`, `SimulateFrom`, `PlanParse`, `PlanUsable`).
- Produces (game side):
  - `void G_CoopJumpGameWorld( coopJumpWorld_t *w )` (`g_coop_nav.cpp`):
    - `gi.trace( &tr, start, mins, maxs, end, 0, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 )`;
    - gravity `g_gravity`;
    - main thread only.
  - `void G_CoopJumpStateFromPs( const playerState_t *ps, coopJumpState_t *s )`: origin, velocity, ground, `pm_flags`
    JUMP_HELD / JUMPING, `forceJumpZStart`, `jumpZStart`, Levitation level, `forcePower`, the active bit, charge,
    debounces, `commandTime`.
  - A static `botJump` struct in `g_coop_bot.cpp`:
    - `active`, `running` (executor on), `plan`, `exec`;
    - `source` (CMD / OFFMESH / LIVE), `id`, `startedAt`, `outcome`;
    - `pred` (a `coopJumpResult_t`), health and fp before.
  - `static void Bot_JumpStart( const coopJumpPlan_t *p, int source, int id )`.
  - `static void Bot_JumpThink( gentity_t *self )`, per game frame: it walks to `runFrom` with normal steering, starts
    the executor within 8 units, and consumes the outcome.
  - `static qboolean Bot_JumpUserCmd( usercmd_t *cmd, float *viewangles )`, per usercmd, called from
    `G_Coop_BotUserCmd`.
- Console:
  - `bot_jumpplan <runFrom xyz> <takeoff xyz> <aim xyz> <speed> <holdMs> <releaseZ> <yaw> <turnMs> <force> [fp <n>]`;
  - `bot_jumpplan here <speed> <holdMs> <yaw> <force> [turnMs] [fp <n>]`;
  - with no args: usage.
  - It sets `ps.forcePowerLevel[FP_LEVITATION]` (and the known bit) and `ps.forcePower` (100, or `fp`) directly; it is
    not `setForceJump`, which is `CMD_CHEAT`.
- Cvar `bot_jumpTrace 1`: one line per usercmd while the executor runs.

  ```
  JTRACE ct %d msec %d org %.2f %.2f %.2f vel %.2f %.2f %.2f ground %d up %d fwd %d right %d yaw %.2f fp %d force %d phase %d
  ```

  `msec` is `commandTime` minus the previous one seen.
- Event line (doc 3f plus the calibration fields):

  ```
  BOT: jump %s: link %d force %d speed %.0f hold %d/%d ms yaw %+.0f turn %d: takeoff %.1f %.1f %.1f vel %.1f %.1f %.1f
       landed %.1f %.1f %.1f apex %.1f msec %d pred %.1f %.1f %.1f apex %.1f fp %d->%d health %d->%d
  ```

  It is one line.
  - `%s`: `landed` (bot_jumpplan), `crossed` / `failed (<why>)` (links).
  - `link`: −1 for `bot_jumpplan`.
  - `force`: the Levitation level at the press, as read back from ps.
  - `msec`: the most common msec.
  - `pred`: `CoopJump_SimulateFrom`, at the press, from `G_CoopJumpStateFromPs`, with the game world at
    `COOPJUMP_FRAME_MS`.

- [ ] **Step 1: Implement the glue**
  - `G_Coop_BotUserCmd` first calls `Bot_JumpUserCmd`. When the executor is running, it overrides forwardmove,
    rightmove, upmove and the yaw (`viewangles[YAW] = AngleNormalize180(yaw − SHORT2ANGLE(delta_angles[YAW]))`). It
    sets buttons to 0 and keeps the weapon.
  - `Bot_Leaping()` returns true while `botJump.active`. `bot.faceMoveUntil` covers the whole jump.
  - The pit guard's in-air pull-back and the `bot.jumpUntil` path are skipped while it runs.
  - `bot_straight`, rides and goals clear `botJump`; `bot_jumpplan` clears them. Waypoint `COOP_LINK_JUMP` hops keep
    today's rule (no plans exist for them).

- [ ] **Step 2: Build the game.** Use the build-and-install command from Global Constraints. Expected: no warnings in
  the new code.

- [ ] **Step 3: Headless check, host and guest**

```sh
W=~/jedi-coop/jumplab/runs/t4; rm -rf $W; mkdir -p $W/host/base $W/guest/base
( sleep 50; for s in host guest; do printf 'bot_jumpplan\nbot_jumpplan here 0 0 0 0\n' > $W/$s/cmd.cfg; done
  sleep 8;  for s in host guest; do printf 'bot_jumpplan here 0 3000 0 2\n' > $W/$s/cmd.cfg; done ) &
/Users/michalkudrnac/jedi-coop/tools/xhn11/loopback-test.sh $APP 29410 kejim_post 75 $W \
  "+set bot_enable 1 +set bot_cmdFile $W/host/cmd.cfg +set bot_jumpTrace 1" \
  "+set bot_enable 1 +set bot_cmdFile $W/guest/cmd.cfg +set bot_jumpTrace 1"
grep -a 'usage: bot_jumpplan\|BOT: jump\|JTRACE' $W/host.log $W/guest.log | head -40
```

  Expected:
  - Both logs print the `bot_jumpplan` usage. This proves the worktree's own game library is loaded.
  - Each side has 2 `BOT: jump landed` lines.
  - Each line has `|apex − pred apex| ≤ 4`. A guest line with `force 0` on the second jump (co-op override) is
    reported, not fixed here.

- [ ] **Step 4: Run the affected unit tests.** `build/tests/coop/CoopTests exec_ plan_ jump_`. Expected: PASS.
- [ ] **Step 5: Commit** with `git add codeJK2/game/g_coop_bot.cpp codeJK2/game/g_svcmds.cpp codeJK2/game/g_coop.h codeJK2/game/g_coop_nav.cpp` and message `coop: bot runs jump plans per usercmd (bot_jumpplan, bot_jumpTrace, jump event line)`.

---

### Task 5: Calibration tools (`bot_jumpcal`, `gamejump.py`, `CoopJumpLab sim`)

**Files:**
- Modify: `codeJK2/game/g_coop_bot.cpp`, `g_svcmds.cpp`, `g_coop.h`
- Create: `tools/coop/jumplab/gamejump.py`, `tools/coop/jumplab/tests/test_gamejump.py`, `tests/coop/jumplab.cpp`
- Modify: `tests/coop/CMakeLists.txt` (target `CoopJumpLab`, as `CoopNavTool`)

**Interfaces:**
- Consumes: Task 4 (the event and JTRACE lines, `G_CoopJumpGameWorld`); `CoopNav_RandomPoint`.
- Produces:
  - **`bot_jumpcal_spot <seed> <force>`.**
    - Tries ≤ 64 random mesh points × 8 yaws.
    - A spot counts when `CoopJump_Simulate` with the game world, for a Force-`force` full hold at speed 250 starting
      96 back, lands at the same floor z ± 1 with `hitCeiling` 0. A standing full hold there must also land at the
      same z.
    - Prints `COOP: jumpcal spot %.1f %.1f %.1f yaw %.0f force %d`, or `COOP: jumpcal spot none`.
  - **`bot_jumpcal_drop <height>`.**
    - Teleports the bot `height` straight up from where it stands (`TeleportPlayer`).
    - On landing prints `COOP: jumpcal drop %d force %d health %d -> %d pred %d`, with `pred` =
      `CoopJump_FallDamage(height, level)`.
  - **`gamejump.py`:**

    ```
    gamejump.py calibrate --map M --side host|guest --port P --work DIR [--app APP] [--rows C1,C2,...] [--maxfps N]
    gamejump.py report DIR
    ```

    - It starts `loopback-test.sh` (`GUEST=0` for host-side runs; for guest runs both start and only the guest's bot
      acts).
    - It waits for `COOP: navmesh <map>: ready` or `from the cache` in that side's log.
    - It caches spots in `~/jedi-coop/jumplab/calib/<map>.json` (untracked).
    - It writes rows to the side's `cmd.cfg` one at a time, waiting for each event.
    - It writes `DIR/report.json` and prints one line per row plus the pass rate.
    - Parsers, unit-tested: `parse_event(line) -> dict`, `parse_jtrace(line) -> dict`,
      `msec_histogram(lines) -> dict`, `row_pass(ev, tol_xy=8, tol_apex=4) -> bool`.
  - **`CoopJumpLab sim <file.bsp> <jtrace.txt>`.**
    - Builds `coopJumpBrushes_t` via `CoopNav_LevelGeometry` from a BSP on disk (extract it to scratch; never commit it).
    - Replays the press-time state and the per-usercmd msec and commands from a JTRACE excerpt.
    - Prints `frame ms dz_pred dz_game dx_pred dx_game` per frame, then the landing and apex differences.

The calibration rows (`jumping-model.md` 4.2, numbers from `jump-physics.md` 4):

| Row | Command | Expected (game, 8 ms) |
|---|---|---|
| C1 | `here 0 0 0 L`, L 0–3 | JTRACE vz after the press = 225 + S/10 − 800·msec/1000 (218.6 / 260.6 / 277.6 / 302.6 at 8 ms) |
| C2 | `here 0 3000 0 L` | apex 31.6 / 95.2 / 190.5 / 383.4 |
| C3 | Force 2 `here 0 h 0 2`, h = 16 … 800 step 16 | apex vs pred |
| C4 | Force 0 `here s 0 0 0`, s 88.6 / 169.3 / 250 | landing vs pred |
| C5 | speed 250, yaw ±25 / ±50 off the lane, turnMs 150 / 350, Force 0 and 2, with aim on the lane line | landing vs pred |
| C6 | every JTRACE | msec histogram at 1x; also `--maxfps 60` and `50` |
| C7 | `bot_jumpcal_drop` 220 / 236 / 284 / 300 / 476 / 492 at Force 0–3 | health change == pred |
| C8 | Force 2 full hold with `fp 0` and `fp 10` | apex vs pred |

C9 (air step-up) runs in Task 17, on links whose verified simulation had `stepUps > 0`.

- [ ] **Step 1: Write the failing Python tests** in `tools/coop/jumplab/tests/test_gamejump.py`:
  - `test_parse_event` (a synthetic event line → `apex`, `pred_apex`, `landed`, `force`, `msec`);
  - `test_parse_jtrace`;
  - `test_msec_histogram` (`[8, 8, 9, 8, 6]` → `{8: 3, 9: 1, 6: 1}`);
  - `test_row_pass` (dxy 7.9 and dapex 3.9 → True; 8.1 → False);
  - `test_never_reads_calib_from_repo` (the calibration path is under `~/jedi-coop/jumplab/calib`).

  Run: `cd tools/coop/jumplab && python3.11 -m pytest tests/test_gamejump.py -q`. Expected: FAIL (no module).
- [ ] **Step 2: Implement** `gamejump.py`, the two console commands and `CoopJumpLab`.
- [ ] **Step 3: Run** the same pytest command (expected PASS) and `nice cmake --build build --target CoopJumpLab`
  (expected: builds).
- [ ] **Step 4: Smoke test, host and guest.** Build and install the game. Run
  `python3.11 tools/coop/jumplab/gamejump.py calibrate --map kejim_post --side host --port 29450 --work ~/jedi-coop/jumplab/runs/t5h --rows C2`,
  then the same with `--side guest --port 29451 --work …/t5g`. Expected: `report.json` holds 4 C2 rows per side, each
  with a parsed `pred`.
- [ ] **Step 5: Commit** with `git add tools/coop/jumplab/gamejump.py tools/coop/jumplab/tests/test_gamejump.py tests/coop/jumplab.cpp tests/coop/CMakeLists.txt codeJK2/game/g_coop_bot.cpp codeJK2/game/g_svcmds.cpp codeJK2/game/g_coop.h` and message `jumplab: calibration tools: bot_jumpcal_spot/drop, gamejump.py calibrate/report, CoopJumpLab sim`.

---

### Task 6: Calibration C1–C8, host and guest; fix the port

**Files:**
- Modify: `code/coop/coop_jump.{h,cpp}` (fixes, `COOPJUMP_FRAME_MS` from C6, `COOPJUMP_SIM_VERSION`++ per fix),
  `tests/coop/test_jump.cpp` (one `calib_*` test per fixed difference), `docs/coop/jump-physics.md` (a new section
  "7. Calibration results": measured numbers and per-row pass rates; no coordinates)

**Interfaces:**
- Consumes: Task 5 tools.
- Produces: a calibrated `coop_jump` and the measured `COOPJUMP_FRAME_MS`. Later tasks rely only on the Task 1–3
  signatures, which do not change.

- [ ] **Step 1: Host.** Run `gamejump.py calibrate --map kejim_post --side host --port 29460 --work ~/jedi-coop/jumplab/runs/t6h`
  (all rows). If kejim_post has no spot for Force 3, add `--map yavin_trial` for C2 and C3 at Force 3. Expected: a
  report with the per-row pass rate.
- [ ] **Step 2: Guest.** The same with `--side guest --port 29461 --work …/t6g`. Rows where the event's `force`
  differs from the asked level (co-op override: Jan has none) are listed as "force overridden" and are not counted.
- [ ] **Step 3: For each failing row**, do the following.
  1. Replay its JTRACE with `CoopJumpLab sim` and find the first frame that differs.
  2. Fix the rule in `coop_jump.cpp`.
  3. Add `calib_<topic>` (for example `calib_frame_push`, `calib_regen`) asserting the measured game number, and run
     `build/tests/coop/CoopTests jump_ calib_ exec_ plan_`.
  4. Bump `COOPJUMP_SIM_VERSION`.
  5. Rerun only the failing rows on both sides.

  If C6 shows a typical msec other than 8, set `COOPJUMP_FRAME_MS` to it and rerun C2–C5.
- [ ] **Step 4: Pass criterion.** On each side, ≥ 95% of counted rows land within 8 horizontally and have an apex
  within 4 of `pred`, and every C7 row has health change == pred. Record the numbers in `jump-physics.md` section 7,
  with what `sim.py` must change. That section is the Python track's input; do not edit `proto/`.
- [ ] **Step 5: Commit** with `git add code/coop/coop_jump.h code/coop/coop_jump.cpp tests/coop/test_jump.cpp docs/coop/jump-physics.md` and message `coop: jump simulator calibrated against the game, host and guest (C1-C8)`.

---

### Task 7: Placeholder model header, forward pass and decode in the game, parity tests

**Files:**
- Keep: `code/coop/coop_jumpmodel.h` already holds a TRAINED model (from `jumplab`). Do not replace it with a placeholder;
  the placeholder path (`COOPJUMP_MODEL_TRAINED 0`) is tested with the synthetic `tests/coop/data/coop_jumpmodel_test.h` instead.
- Create: `code/coop/coop_jumpnet.{h,cpp}`,
  `tests/coop/test_jumpmodel.cpp`, `tests/coop/data/coop_jumpmodel_test.h` (generated, a random-init 16-wide net:
  synthetic, so it may go in git), `tools/coop/jumplab/tests/test_export.py`
- Modify: `tools/coop/jumplab/export_model.py` (`--random-init SEED --hidden N`: no checkpoint and no `--val`; golden
  inputs are 32 seeded normal rows with one-hot Force columns), `tools/coop/jumplab/parity_test.cpp` (comment only, if
  needed), `tests/coop/CMakeLists.txt`, `codeJK2/game/CMakeLists.txt`

**Interfaces:**
- Consumes: `code/coop/coop_jumpmodel_eval.h` (existing: `CoopJump_ModelEval`, static inline under
  `#if COOPJUMP_MODEL_TRAINED`).
- Produces:

```cpp
// coop_jumpmodel.h (placeholder; export_model.py writes the trained one)
#define COOPJUMP_MODEL_TRAINED 0
#define COOPJUMP_MODEL_FRAME_MS 16
#define COOPJUMP_MODEL_FEATURES 24
#define COOPJUMP_MODEL_FEATURE_VERSION 1      // export_model.py writes it too
#define COOPJUMP_MODEL_HIDDEN 128
#define COOPJUMP_MODEL_OUTPUTS 10
#define COOPJUMP_MODEL_HASH 0x0000000000000000ULL
static const float kJumpYaws[5] = { 0.0f, -50.0f, -25.0f, 25.0f, 50.0f };
static const float kJumpTurns[2] = { 150.0f, 350.0f };

// coop_jumpnet.h
#define COOPJUMP_FEATURE_VERSION 1     // the features this C++ computes (Task 8); must equal the header's
typedef struct { float p; int forceLevel, holdMs, turnMs; float speed, yawOff, yawOff2; } coopJumpProposal_t; // yaw offsets from the aim line, degrees
int      CoopJump_NetReady( void );                                     // COOPJUMP_MODEL_TRAINED
uint64_t CoopJump_NetHash( void );                                      // COOPJUMP_MODEL_HASH
int      CoopJump_NetEval( const float raw[24], float out[10] );        // 0 with the placeholder
void     CoopJump_ModelDecode( const float out[10], coopJumpProposal_t *p );  // p = sigmoid(out0); hold = max(0, out1*1000) rounded; speed = clamp(out2*250, 0, 250); yawOff / yawOff2 = kJumpYaws of the best / second logit of 3..7; turnMs = kJumpTurns[argmax 8..9]
float    CoopJump_NetGoldenWorst( void );                               // -1 with the placeholder, else max |eval - golden|
```

- [ ] **Step 1: Generate the test model.** Run
  `cd tools/coop/jumplab && python3.11 export_model.py --random-init 7 --hidden 16 --out ../../../tests/coop/data/coop_jumpmodel_test.h`.
  Expected: about 15 KB, `COOPJUMP_MODEL_TRAINED 1`, `HIDDEN 16`, 32 golden rows.
- [ ] **Step 2: Write the failing tests**
  - `test_jumpmodel.cpp` includes `data/coop_jumpmodel_test.h` and `coop_jumpmodel_eval.h` in its own translation
    unit. Tests:
    - `jump_model_golden`: every `|CoopJump_ModelEval(kJumpGoldenIn[r]) − kJumpGoldenOut[r]| < 1e-4`;
    - `jump_model_placeholder`: `CoopJump_NetReady() == 0`, `CoopJump_NetEval(...) == 0`,
      `CoopJump_NetGoldenWorst() == -1`;
    - `jump_model_decode`: out = {0, 0.2, 0.8, logits 0, 0, 3, 0, 2, turn 0, 1} → p 0.5, hold 200, speed 200,
      yawOff −25, yawOff2 50, turnMs 350.
  - `tools/coop/jumplab/tests/test_export.py::test_export_roundtrip`:
    1. Random-init export to `tmp_path`.
    2. Parse the header's arrays back with a regex.
    3. A numpy forward pass on the golden inputs matches the header's golden outputs and torch within 1e-5.
    4. The FNV-1a hash recomputed from the parsed arrays equals `COOPJUMP_MODEL_HASH`.
- [ ] **Step 3: Run and watch them fail.** `build/tests/coop/CoopTests jump_model` and
  `python3.11 -m pytest tools/coop/jumplab/tests/test_export.py -q`.
- [ ] **Step 4: Implement**
  - The `export_model.py` options. Also write `COOPJUMP_MODEL_FEATURE_VERSION 1` in every export.
  - `coop_jumpnet.cpp`, which includes `coop_jumpmodel.h` and `coop_jumpmodel_eval.h`. When the trained header has
    `FEATURE_VERSION` ≠ `COOPJUMP_FEATURE_VERSION` (defined as 1 in `coop_jumpnet.h`; Task 8 bumps it if the final Python features differ from `jumping-model.md` 2.5), it fails at compile time with `static_assert`.
- [ ] **Step 5: Run the tests** (the same two commands, plus `CoopTests jump_model` with
  `tools/coop/jumplab/parity_test.cpp` unchanged). Expected: PASS.
- [ ] **Step 6: Commit** with `git add code/coop/coop_jumpmodel.h code/coop/coop_jumpnet.h code/coop/coop_jumpnet.cpp tests/coop/test_jumpmodel.cpp tests/coop/data/coop_jumpmodel_test.h tools/coop/jumplab/export_model.py tools/coop/jumplab/tests/test_export.py tests/coop/CMakeLists.txt codeJK2/game/CMakeLists.txt` and message `coop: jump model in the game: placeholder header, forward pass, decode; golden and export round-trip tests`.

---

### Task 8: Features in C++ against the Python fixture (waits for final Python features)

> **Training match (added 2026-12-12).** The shipped model was trained on candidates and features from
> `tools/coop/jumplab/proto/gamesim.py` (`build_pieces`, `game_candidates`: spot rules, at most 4 per piece pair, rise
> ≤ 420, drop ≤ 484) and `sim.features`. Port those rules as they are. Where this task's text differs from them, the
> Python code wins, or the model has to be retrained on the new rules.

**Gate:** start only after the parent or user confirms that the feature code in `tools/coop/jumplab/proto/` (`sim.py`
or `gamesim.py`) is final. If the definitions changed from `jumping-model.md` 2.5 (brush columns, surface z, the
600 quirk fixed), port the final ones and bump `COOPJUMP_FEATURE_VERSION`.

**Files:**
- Create: `code/coop/coop_jumpfeat.{h,cpp}`, `tests/coop/test_jumpfeat.cpp`, `tools/coop/jumplab/dump_features.py`
  (outside `proto/`; it imports `proto` modules read-only, as `export_model.py` does), `tests/coop/data/jump_features.json`
- Modify: `tests/coop/CMakeLists.txt` (`target_compile_definitions(CoopTests PRIVATE COOP_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")`), `codeJK2/game/CMakeLists.txt`

**Interfaces:**
- Consumes: Task 1 (`coopJumpBrushes_t`); `CoopNav_BrushTris` (existing).
- Produces:

```cpp
// COOPJUMP_FEATURE_VERSION: coop_jumpnet.h (Task 7); coopJumpCand_t: coop_jump.h (Task 3)
void CoopJump_RectMetrics( const float fromRect[4], const float toRect[4], coopJumpCand_t *c );  // dist/landDepth/runup exactly as sim.candidates, from c->takeoff/aim/dir/drop
void CoopJump_Profile( const coopJumpBrushes_t *b, const float takeoff[3], const float aim[3], float obst[8], float ceil[8] );
void CoopJump_Features( const coopJumpBrushes_t *b, const coopJumpCand_t *c, int forceLevel, float out[24] );  // RAW (/256, runup capped 400, one-hot): mu/sd are applied inside CoopJump_ModelEval
// the network as a proposer (the coopJumpProposeFn of Task 11; ctx unused). Returns 0 at once when !CoopJump_NetReady().
// Otherwise it asks levels 0..maxForce, lowest first, skipping a level when c->dz > CoopJump_MaxRise(L),
// and proposes the first with p > 0.5 (ModelDecode).
int  CoopJump_NetPropose( void *ctx, const coopJumpBrushes_t *b, const coopJumpCand_t *c, int maxForce, coopJumpProposal_t *out );
```

**Order.** If this task's gate is still closed when Task 10 is due, the executor goes on with Tasks 9–17 using only
the search proposer, and does this task when the gate opens. Its last step then wires `CoopJump_NetPropose` into
`G_CoopNavWorker` (Task 12): the network when `CoopJump_NetReady()`, otherwise search when `coop_jumplinksSearch`,
otherwise none.

**Profile rule.** At t = (k + 0.5)/8 along takeoff→aim, the column is the 32×32 prism around the point.
1. For each brush whose bounds meet the column, call `CoopNav_BrushTris(brush planes + the 4 column side planes)`.
2. The z range of the triangles it returns is the brush's bottom and top inside the column. No triangles means no
   overlap.
3. Apply 2.5 unchanged:
   - obstacle = max(top − z0) over brushes with bottom − z0 < 72 and top − z0 < 600, else −256, clamped to [−256, 600];
   - ceiling = min(bottom − z0) over brushes with bottom − z0 > 8, capped at 512.

**Fixture.**
- `dump_features.py --seeds 9001 9003 --per-level 64 --out tests/coop/data/jump_features.json` writes:

  ```
  {"version":1,"levels":[{"seed":S,"boxes":[x0,y0,z0,x1,y1,z1, ...],"cands":[[46 numbers], ...]}]}
  ```

- Each candidate's 46 numbers are: drop, force, takeoff(3), aim(3), dir(2), fromRect(4), toRect(4), dist, dz,
  landDepth, runup, features(24).
- It picks a seeded mix of jumps and drops at every Force level. The levels are generated, not game data.
- The test reads it with a ~40-line number scanner. No JSON library.

- [ ] **Step 1: Write the dump script and the fixture.** Run
  `cd tools/coop/jumplab && python3.11 dump_features.py --seeds 9001 9003 --per-level 64 --out ../../../tests/coop/data/jump_features.json`.
  Expected: about 192 candidates, under 150 KB.
- [ ] **Step 2: Write the failing tests**
  - `features_match_python`: for every fixture candidate, build a level of `CoopNav_AddBox` boxes and run
    `CoopJump_RectMetrics` and `CoopJump_Features`. `dist`, `landDepth` and `runup` must be within 1e-3, and all 24
    features within 1e-4.
  - `profile_angled_brush`: the 45° wedge from Task 1, a column centred at x = 150, gives obstacle top − z0 = 66
    (the slope at x = 166) ± 0.01.
  - `jumplinks_placeholder_none`: `CoopJump_NetPropose` with the placeholder header returns 0 for a candidate.
- [ ] **Step 3: Run and watch them fail.** `build/tests/coop/CoopTests features_ profile_`.
- [ ] **Step 4: Implement.** Port `sim.ray_in_rect`, `rect_nearest` and the `candidates` metric lines literally in
  `CoopJump_RectMetrics`.
- [ ] **Step 5: Run the tests.** Same command. Expected: PASS.
- [ ] **Step 6: Commit** with `git add code/coop/coop_jumpfeat.h code/coop/coop_jumpfeat.cpp tests/coop/test_jumpfeat.cpp tools/coop/jumplab/dump_features.py tests/coop/data/jump_features.json tests/coop/CMakeLists.txt codeJK2/game/CMakeLists.txt` and message `coop: jump features in C++, equal to the Python ones on generated box levels` (add `codeJK2/game/g_coop_nav.cpp` when this task runs after Task 12).

---

### Task 9: Detour plumbing: off-mesh connections (two-pass), flags, route query, cache v4

Independent of Tasks 7–8: the walking tasks depend on this, not on the Python track. The route query belongs here
because this task's tests need it.

**Files:**
- Modify: `code/coop/coop_navmesh.{h,cpp}`
- Test: `tests/coop/test_navoffmesh.cpp`

**Interfaces:**
- Consumes: the existing `CoopNav_Build`, `CoopNav_CreateMesh`, `CoopNav_Serialize` and `CoopNav_Deserialize`; `CoopMove_LinkDropped`.
- Produces:

```cpp
#define COOPNAV_VERSION 4
#define COOPNAV_FLAG_WALK 1
#define COOPNAV_FLAG_CROUCH 2
#define COOPNAV_FLAG_JUMP 4
#define COOPNAV_FLAG_JUMP_UNKNOWN 8
#define COOPNAV_FLAG_FORCE1 16
#define COOPNAV_FLAG_FORCE2 32
#define COOPNAV_FLAG_FORCE3 64
#define COOPNAV_AREA_JUMP0 3      // ..JUMP3 6
// coopNavConfig_t gains:   int keepSources;   // keep each tile's pass-1 poly + detail mesh for CoopNav_AddOffMesh
// coopNavBuilt_t gains:    std::vector<struct coopNavTileSrc_s *> sources;  std::vector<unsigned char> extra;  // extra: opaque, cached with the tiles
typedef struct { float start[3], end[3]; float rad; unsigned char area; unsigned short flags; unsigned int userId; } coopNavOffMesh_t; // Quake feet
typedef struct { int stored, farTile, vertCap, outside; } coopNavOffMeshDrops_t;
int   CoopNav_AddOffMesh( coopNavBuilt_t *built, const coopNavOffMesh_t *cons, int n, coopNavOffMeshDrops_t *drops );  // pass 2: dtCreateNavMeshData again for the tiles holding a start; frees sources
int   CoopNav_OffMeshTileOk( const coopNavBuilt_t *built, const float start[3], const float end[3] );  // end tile == start tile or one of its 8 neighbours
void  CoopNav_FreeSources( coopNavBuilt_t *built );
coopNavMesh_t *CoopNav_CreateMeshCopy( const coopNavBuilt_t *built );   // copies the tile data (the worker's pass-1 mesh)
typedef struct { unsigned short include, exclude; } coopNavFilter_t;
void  CoopNav_FilterForForce( int forceLevel, coopNavFilter_t *f );   // include WALK|CROUCH|JUMP; exclude JUMP_UNKNOWN | FORCEk for k > level
#define COOPNAV_CORNER_OFFMESH 1      // this corner is where an off-mesh connection starts
typedef struct { float pos[3]; unsigned char area, flags; int offMesh; } coopNavCorner_t;   // offMesh: userId, -1
int   CoopNav_FindRoute( coopNavMesh_t *m, const float from[3], const float to[3], const coopNavFilter_t *f,
          coopNavCorner_t *out, int maxOut, coopNavPathInfo_t *info );   // own path buffer: never touches lastPath (the guide line's view)
int   CoopNav_OffMeshCount( const coopNavMesh_t *m );
int   CoopNav_OffMeshLinked( const coopNavMesh_t *m, unsigned int userId );  // both ends linked by Detour
int   CoopNav_OffMeshSetFlags( coopNavMesh_t *m, unsigned int userId, unsigned short flags );
int   CoopNav_OffMeshNote( coopNavMesh_t *m, unsigned int userId, int ok );   // counts; flags 0 once CoopMove_LinkDropped; returns 1 when dropped now
void  CoopNav_OffMeshCounts( const coopNavMesh_t *m, unsigned int userId, int *ok, int *fail );
typedef struct coopNavQuery_s coopNavQuery_t;   // one per thread (dtNavMeshQuery); the mesh's own query is the main thread's
coopNavQuery_t *CoopNav_QueryNew( coopNavMesh_t *m );
void  CoopNav_QueryFree( coopNavQuery_t *q );
int   CoopNav_PieceAt( coopNavQuery_t *q, const float p[3], float across, float up );   // component (ground polys only) or -1
int   CoopNav_SurfaceZ( coopNavQuery_t *q, const float p[3], float *z );
float CoopNav_RayOnPiece( coopNavQuery_t *q, const float from[3], const float dir[2], float maxLen );  // how far along dir stays on the mesh (Detour raycast)
int   CoopNav_PieceOfPoly( const coopNavMesh_t *m, uint64_t ref );
```

- **`LabelComponents`** skips `DT_POLYTYPE_OFFMESH_CONNECTION` polys and links to them, so pieces stay walking pieces.
- **The default filter** excludes `JUMP|JUMP_UNKNOWN`, and the area costs JUMP0..3 are {1.5, 3, 4.5, 6} in every
  filter.
- **`coopNavTileSrc_s`** holds copies of `rcPolyMesh` (verts, polys, areas, flags, nvp, npolys, nverts, bmin, bmax,
  cs, ch) and `rcPolyMeshDetail` (meshes, verts, tris), plus tx, ty. `BuildTile` copies these before freeing them,
  when `keepSources` is set.
- **`CoopNav_AddOffMesh`** groups the connections by the tile containing the start. In Recast coordinates that is
  `(start.x − orig.x) / tileWidth` and `(−start.y − orig.z) / tileWidth`.
- **Drops** are counted in four classes:
  - `farTile`: fails `OffMeshTileOk`;
  - `vertCap`: the tile's `vertCount + 2·n ≥ 0xffff`;
  - `outside`: the start lies outside the tile's height range ±climb;
  - the rest are stored.
- **Cache.** `CoopNav_Serialize` appends `PutInt(extra.size())` and the bytes. Deserialize reads them back and fails on
  a short file. `CacheVersion` uses `COOPNAV_VERSION` 4.

- [ ] **Step 1: Write the failing tests.** `TestLevel` floors A (0..256, 0..256, top 8) and B (400..656, 0..256,
  top 8), with a 144 gap. Build with `keepSources = 1`.

| Test | Assertions |
|---|---|
| `navOffMeshJoinsGap` | before: `FindRoute(force 0)` A→B is PARTIAL |
| | after `AddOffMesh({ (230,128,8) → (430,128,8), rad 32, JUMP0, JUMP, userId 7 })` and `CreateMesh`: `FindRoute(force 0)` FULL, one corner with `COOPNAV_CORNER_OFFMESH` and `offMesh == 7` |
| | `CoopNav_FindPath` (guide line) still PARTIAL |
| | `CoopNav_MeshComponents` still 2 (`navComponentsIgnoreOffMesh`) |
| `navOffMeshForceExcluded` | flags JUMP\|FORCE2: force 1 → PARTIAL; force 2 → FULL |
| `navOffMeshUnknownExcluded` | flags JUMP\|JUMP_UNKNOWN: force 3 → PARTIAL; after `OffMeshSetFlags(7, JUMP)` → FULL |
| `navOffMeshDropsCounted` | B moved to x 1200 (far tile) → `drops.farTile` 1, stored 0 |
| | an end 100 above any mesh → stored 1, `CoopNav_OffMeshLinked(7) == 0` |
| `navOffMeshNoteDrops` | `OffMeshNote(7, 0)` three times → returns 1 on the third; route PARTIAL; counts ok 0, fail 3 |
| `navRouteKeepsGuideLine` | `FindPath` A→A', then `FindRoute` A→B, then `CollectView`: the PATH polys are those of the `FindPath` |
| `navCacheV4ExtraRoundTrip` | Serialize with a 37-byte extra, then Deserialize: equal extra, the connection still routes, version field 4xxx |
| | a file cut inside extra → 0 |
| `navPieceAtAndRay` | `PieceAt` on A → A's component; in the gap → −1; `RayOnPiece` from (128,128,8) along +x → 128 − radius ± 4 |

- [ ] **Step 2: Run and watch them fail.** `build/tests/coop/CoopTests navOffMesh navRoute navCache navPiece`.
- [ ] **Step 3: Implement** as above.
- [ ] **Step 4: Run the tests.** `build/tests/coop/CoopTests nav`. Expected: PASS, including every old `nav*` test.
- [ ] **Step 5: Commit** with `git add code/coop/coop_navmesh.h code/coop/coop_navmesh.cpp tests/coop/test_navoffmesh.cpp tests/coop/CMakeLists.txt` and message `coop: navmesh off-mesh connections (two-pass tiles), jump flags and areas, per-bot route query, cache v4`.

---

### Task 10: Jump candidates from the navmesh (geometry only)

> **Training match (added 2026-12-12).** The shipped model was trained on candidates and features from
> `tools/coop/jumplab/proto/gamesim.py` (`build_pieces`, `game_candidates`: spot rules, at most 4 per piece pair, rise
> ≤ 420, drop ≤ 484) and `sim.features`. Port those rules as they are. Where this task's text differs from them, the
> Python code wins, or the model has to be retrained on the new rules.

**Files:**
- Create: `code/coop/coop_jumplinks.{h,cpp}`, `tests/coop/test_jumplinks.cpp`
- Modify: `tests/coop/CMakeLists.txt`, `codeJK2/game/CMakeLists.txt`

**Interfaces:**
- Consumes: Task 9 (queries, pieces, `OffMeshTileOk`); `coopJumpCand_t` (Task 3).
- Produces:

```cpp
typedef struct { int maxPerPair; float maxGap, minDz, maxDz, meshRadius, spotEvery; int maxTotal; unsigned seed; } coopJumpCandCfg_t;
void CoopJumpLinks_DefaultCandCfg( coopJumpCandCfg_t *c );   // 4, 650, -480, 400, cfg radius (20), 24, 8192, 1
int  CoopJumpLinks_Candidates( coopNavMesh_t *m, coopNavQuery_t *q, const coopNavBuilt_t *built, const coopJumpCandCfg_t *cfg,
         std::vector<coopJumpCand_t> &out );    // sorted by dist ascending (a budget stop keeps the short jumps)
```

The algorithm (the doc leaves the mesh version open):
1. Boundary edges are ground-poly edges with no neighbour and no external link, each tagged with its piece.
2. For a pair of pieces (A, B), with A ≠ B or A = B under the shortcut rule: some boundary point of B is within
   `maxGap` horizontally of A's boundary (256-unit buckets), and dz is in [`minDz`, `maxDz`].
3. Takeoff spots are on A's boundary (sampled every `spotEvery`), moved **out** by `meshRadius − 16` along the edge's
   outward normal, so they sit 16 inside the real edge, as in the prototype. The spot rules of 2.3:
   - the point nearest B;
   - the points facing the middles of B's boundary runs, pushed out 48;
   - one seeded random spot within 260;
   - drops when B lies under A: A's edge middles, aiming 48 past the edge.

   Near-duplicates within 24 are merged, and at most `maxPerPair` are kept.
4. The aim is B's nearest mesh point, pushed 20 further into B along the direction to B's nearest poly centre (40 from
   the real edge, as in the prototype).
5. Metrics, with the real edge = mesh edge + `meshRadius`:
   - `dist` = horizontal distance from the takeoff to B's mesh − `meshRadius` (≥ 0; a drop: 16);
   - `landDepth` = `RayOnPiece` from B's nearest point along dir, + `meshRadius` (cap 400);
   - `runup` = (meshRadius − 16) + `RayOnPiece` back along −dir from the takeoff pulled onto A, + `meshRadius`
     (cap 400);
   - `dz` = `SurfaceZ(aim)` − `SurfaceZ(takeoff)`.
6. Inside one piece, a candidate is kept only as a shortcut: `FindRoute` length ≥ 3 × dist and ≥ dist + 256.
7. Candidates whose takeoff and aim fail `OffMeshTileOk` are skipped and counted (the return value is the number
   skipped this way).

- [ ] **Step 1: Write the failing tests** (`TestLevel` boxes, mesh built as in `test_navmesh.cpp`)

| Test | Level | Assertions |
|---|---|---|
| `cands_gap_pair` | Task 9 A, B | ≥ 1 candidate A→B and B→A; best A→B: dist 144 ± 8, dz 0 ± 1, landDepth 255.5 ± 8, runup 240 ± 8 |
| `cands_drop_from_platform` | a floor (top 8) with a 128×128 platform (top 120) | from the platform: ≥ 1 candidate with drop 1, dist 16, dz −112 ± 2; none from the floor onto the platform beyond 400 up |
| `cands_cap_per_pair` | A, B | ≤ 4 per ordered pair |
| `cands_shortcut_rule` | a U-shaped floor whose arms are 96 apart with a 1000-unit walk round | the jump across is kept |
| | the same with a 200-unit walk round | none |
| `cands_far_tile_skipped` | B at x 1200 | 0 candidates A→B; return value ≥ 1 |
| `cand_metrics_match_rects` | Task 9 A, B | the mesh metrics of the nearest-point candidate equal `CoopJump_RectMetrics` on the true box tops within 8 (cell size 4 × 2) |

- [ ] **Step 2: Run and watch them fail.** `build/tests/coop/CoopTests cands_ cand_`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run the tests.** Same command. Expected: PASS.
- [ ] **Step 5: Commit** with `git add code/coop/coop_jumplinks.h code/coop/coop_jumplinks.cpp tests/coop/test_jumplinks.cpp tests/coop/CMakeLists.txt codeJK2/game/CMakeLists.txt` and message `coop: jump candidates between navmesh pieces (real-edge metrics, spot rules, shortcut rule)`.

---

### Task 11: Propose, verify, budget: verified plans and connections

**Files:**
- Modify: `code/coop/coop_jumplinks.{h,cpp}`, `tests/coop/test_jumplinks.cpp`

**Interfaces:**
- Consumes:
  - Task 3: `CoopJump_Simulate`, `RunupLength`.
  - Task 7: `coopJumpProposal_t`, `CoopJump_NetEval`, `ModelDecode`.
  - Task 8 is **not** needed here; the network proposer arrives with it.
  - Task 9: `coopNavOffMesh_t`, queries.
  - Task 10: candidates.
- Produces:

```cpp
typedef int ( *coopJumpProposeFn )( void *ctx, const coopJumpBrushes_t *b, const coopJumpCand_t *c, int maxForce, coopJumpProposal_t *out );
// CoopJump_NetPropose (the network as a proposer): Task 8
int CoopJump_SearchPropose( void *ctx, const coopJumpBrushes_t *b, const coopJumpCand_t *c, int maxForce, coopJumpProposal_t *out );
	// dev/test only: levels lowest first; speeds {0, 88.6, 169.3, 250} that fit the runup; Force 0 tap, Force >= 1 releaseZ = target z + {12, 40, 90}
	// (holdMs 3000); straight; the first that verifies is proposed (ctx: coopJumpSearchCtx_t with the world, query, frameMs)
typedef struct {
	coopJumpProposeFn propose; void *proposeCtx;
	int maxForce, budgetMs, threads, frameMs;  const std::atomic<int> *abort;
} coopJumpLinksCfg_t;
typedef struct { int candidates, proposed, verified, nearPatch, hazard, damage, wrongPiece, farTile, vertCap, outside, ms, budgetHit; } coopJumpLinksStats_t;
int  CoopJump_Verify( const coopJumpWorld_t *w, const coopJumpBrushes_t *b, coopNavQuery_t *q, const coopJumpCand_t *c,
         const coopJumpProposal_t *p, int frameMs, coopJumpPlan_t *out, std::vector<float> *arc, coopJumpLinksStats_t *st );
int  CoopJumpLinks_Build( coopNavMesh_t *pass1, const coopJumpBrushes_t *b, const std::vector<coopJumpCand_t> &cands,
         const coopJumpLinksCfg_t *cfg, std::vector<coopNavOffMesh_t> &cons, std::vector<coopJumpPlan_t> &plans,
         std::vector<float> &arcs /* 16 origins per plan */, coopJumpLinksStats_t *st );
void CoopJumpLinks_PackExtra( const std::vector<coopJumpPlan_t> &plans, const std::vector<float> &arcs, const coopJumpLinksStats_t *st, std::vector<unsigned char> &extra );
int  CoopJumpLinks_UnpackExtra( const std::vector<unsigned char> &extra, std::vector<coopJumpPlan_t> &plans, std::vector<float> &arcs, coopJumpLinksStats_t *st );
void CoopJump_SampleArc( const std::vector<float> &arc, int n, float *out );   // n origins evenly by frame, first and last kept
```

**`CoopJump_Verify`.**
- Build the plan from the proposal:
  - yaw = the aim-line yaw + `yawOff`;
  - `runFrom` = takeoff − yawDir · L, where L = max(`RunupLength(speed)`, 32) for moving jumps (0 standing), capped
    at `runup − 16`, then pulled onto A with `PieceAt`/nearest;
  - `releaseZ` from the proposal (search) or 1e9 (net: time hold).
- Try the six variants of 2.7 in order:
  1. the plan;
  2. hold − 1 frame;
  3. hold + 1 frame;
  4. speed × 0.9;
  5. speed × 1.1 (max 250);
  6. `yawOff2`.
- Accept a variant only if all of these hold: landed; `damage == 0`; `CoopNav_PieceAt(landing, meshRadius + 8, 18) == c->toPiece`;
  `!CoopJump_InHazard(landing)`; `!CoopJump_NearPatch(arc, 32)`.
- Then re-run it at 8 and 20 ms; both must pass the same checks.
- Store `releaseZ` (the verified run's release height), `landing`, `apexZ`, `fpUsed`, and `margin` =
  meshRadius + 8 − (the landing's horizontal distance to B's mesh, 0 inside).
- Count each refusal in its `st` field.

**`CoopJumpLinks_Build`.**
- `cfg->threads` workers, each with its own `coopNavQuery_t`, take candidates in order from an atomic index. A worker
  stops when `abort` is set or `ms ≥ budgetMs`; finished results are kept.
- Each verified plan becomes a connection:
  - start = `runFrom`, end = `landing`, rad 32, one-way;
  - area `JUMP0 + forceLevel`;
  - flags `JUMP | FORCEk (L ≥ 1) | JUMP_UNKNOWN` (the main-thread recheck clears UNKNOWN);
  - `userId` = plan index.

- [ ] **Step 1: Write the failing tests** (`maxForce` 3, frame 8, `CoopJump_SearchPropose` unless stated)

| Test | Level | Assertions |
|---|---|---|
| `jumplinks_all_resimulate` | A, B (144 gap) plus a ledge C 100 up beside B | ≥ 3 plans; every plan re-simulated at 8, 16 and 20 ms lands with `PieceAt == toPiece`; B→C has forceLevel ≥ 1 |
| `jumplinks_budget_stops` | 6 platforms (≥ 50 candidates), budgetMs 1 | returns in < 100 ms wall time, `budgetHit` 1; every plan kept still re-simulates onto its piece |
| `jumplinks_drop_near_patch` | the A–B gap with a flat patch strip 20 under the arc's middle | no A→B plan; `nearPatch` ≥ 1 |
| `jumplinks_overshoot_refused` | a narrow target (48 wide) with a lower floor beyond it; proposal fixed to speed 250 by a test proposer | refused, `wrongPiece` ≥ 1 |
| `jumplinks_damage_needs_force` | a 300 drop (platform top 308 over a floor at 8) | plan forceLevel 3 (D4: 300 > 228 and > 292) |
| `jumplinks_extra_roundtrip` | Pack, then Unpack | equal plans, arcs and stats |
| `jumplinks_offmesh_routes` | `CoopNav_AddOffMesh(cons)` on a `keepSources` build, then CreateMesh, then clear UNKNOWN | `FindRoute(force 3)` A→C is FULL through ≥ 1 off-mesh corner |

- [ ] **Step 2: Run and watch them fail.** `build/tests/coop/CoopTests jumplinks_`.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run the tests.** `build/tests/coop/CoopTests jumplinks_ cands_ nav`. Expected: PASS.
- [ ] **Step 5: Commit** with `git add code/coop/coop_jumplinks.h code/coop/coop_jumplinks.cpp tests/coop/test_jumplinks.cpp` and message `coop: jump links: propose (network or dev search), verify with the simulator, budget, off-mesh connections`.

---

### Task 12: Jump links in the game: worker pass 2, cache key, main-thread recheck, dump

**Files:**
- Modify: `codeJK2/game/g_coop_nav.cpp`, `codeJK2/game/g_coop.h`, `codeJK2/game/g_svcmds.cpp`, `tests/coop/navtool.cpp` (`--jumplinks [search]`)

**Interfaces:**
- Consumes: Tasks 9–11; `G_CoopJumpGameWorld` (Task 4).
- Produces:
  - `const coopJumpPlan_t *G_CoopNavJumpPlan( int userId )`;
  - `int G_CoopNavJumpCount( void )`;
  - `void G_CoopNavJumpNote( int userId, qboolean ok )` (wraps `CoopNav_OffMeshNote`, logs a drop);
  - `const coopJumpBrushes_t *G_CoopNavBrushes( void )` (kept after the worker; on a cache hit a light worker job parses
    the BSP and builds only the brushes);
  - `const float *G_CoopNavJumpArc( int userId )` (16 origins).
- Cvars:
  - `coop_jumplinks 1`;
  - `coop_jumplinksSearch 0` (dev: `CoopJump_SearchPropose` when no trained model; never on in a release);
  - `coop_jumplinksBudget 900` (ms).
- Console: `coop_jumplinks_dump`, one line per connection:

  ```
  COOP: jumplink %d force %d flags %d pieces %d->%d runFrom %.0f %.0f %.0f takeoff %.0f %.0f %.0f landing %.0f %.0f %.0f
        speed %.0f hold %d release %.0f yaw %.0f turn %d stepups %d ok %d fail %d
  ```

  It is one line.

**The worker** (`G_CoopNavWorker`):
1. Build with `keepSources = 1` when links are wanted: `coop_jumplinks && (CoopJump_NetReady() || coop_jumplinksSearch)`. The proposer is `CoopJump_NetPropose` when the network is ready (Task 8; if Task 8 is still gated, Task 8 adds this branch later), otherwise `CoopJump_SearchPropose`.
2. `CoopNav_LevelGeometry` → `CoopJump_BrushesFromGeometry`, with gravity from `CoopJump_MapGravity`.
3. `CoopNav_CreateMeshCopy`, then `CoopJumpLinks_Candidates`, then `CoopJumpLinks_Build` (abort = `nav.abort`,
   threads = `nav.threads`).
4. `CoopNav_AddOffMesh`, then `PackExtra` into `built.extra`. With links off, call `CoopNav_FreeSources` instead.

**Key.** `nav.key ^= CoopNav_Hash({COOPJUMP_SIM_VERSION, COOPJUMP_FEATURE_VERSION, NetHash or 0x5345415243480000 ("SEARCH"), coop_jumplinks, budget}) * 1031`.

**Recheck** (`G_CoopNavFrame`, main thread):
- Up to 2 ms per frame (`G_CoopNavNowUs`): `CoopJump_Simulate(game world, plan, COOPJUMP_FRAME_MS)`.
- The checks are those of `CoopJump_Verify` with the mesh's own query.
- Pass → `OffMeshSetFlags(JUMP | FORCEk)`; fail → 0.
- When all are done, one line:

  ```
  COOP: jumplinks %s: candidates %d proposed %d verified %d kept %d dropped %d (patch %d hazard %d damage %d piece %d tile %d cap %d unlinked %d) in %d ms (model %s)
  ```

  Model is `net <hash>`, `search` or `none`.

- [ ] **Step 1: Implement and build** (`nice cmake --build build --target CoopNavTool` and the game).
- [ ] **Step 2: Timing on the biggest map.**
  1. Extract the largest `maps/*.bsp` in the base pk3s (by size) to `~/jedi-coop/jumplab/bsp/`, outside git.
  2. Run `build/tests/coop/CoopNavTool <bsp> 4 --jumplinks search`.
  3. Record the jumplinks ms with budget 900. Expected: it stops at ≤ 900 + 50 ms. Note the candidate count and the
     drop classes for the report.
- [ ] **Step 3: Headless, host and guest.**
  - **Run A:** `coop_jumplinksSearch 1` on kejim_post, port 29520, about 150 s:

    ```
    host and guest args: "+set bot_enable 1 +set coop_jumplinksSearch 1 +set bot_cmdFile <W>/<side>/cmd.cfg"
    write "coop_jumplinks_dump" to each side's cmd.cfg after its "COOP: jumplinks" line
    ```

    Expected: both logs have `COOP: jumplinks kejim_post:` with kept > 0 and `COOP: jumplink` dump lines.
  - **Run B:** the same work dirs, so the cache is reused. Expected: `navmesh … from the cache`, the jumplinks line
    with the same kept, and no build time added.
  - **Run C:** default cvars. Expected: `model none`, kept 0, and the navmesh line unchanged from before this branch.
- [ ] **Step 4: Run the affected unit tests.** `build/tests/coop/CoopTests nav jumplinks_ cands_`. Expected: PASS.
- [ ] **Step 5: Commit** with `git add codeJK2/game/g_coop_nav.cpp codeJK2/game/g_coop.h codeJK2/game/g_svcmds.cpp tests/coop/navtool.cpp` and message `coop: jump links built with the navmesh (pass 2), cached, rechecked with gi.trace; coop_jumplinks_dump`.

---

### Task 13: Bots walk navmesh routes (`bot_navmesh`), waypoints as fallback

**Default `bot_navmesh 0`.**
- The guest-campaign playbooks and the autopilot fleet depend on the waypoint planner and BotLinks.
- The mesh has no rides, ladders or drops, and with the placeholder model no jumps either.
- Switching the default is the user's call after Task 17.

**Files:**
- Create: `code/coop/coop_route.{h,cpp}`, `tests/coop/test_route.cpp`
- Modify: `codeJK2/game/g_coop_bot.cpp`, `codeJK2/game/g_coop_nav.cpp` (`coop_navmeshPoint`), `g_svcmds.cpp`, `g_coop.h`, `tests/coop/CMakeLists.txt`, `codeJK2/game/CMakeLists.txt`, `tools/coop/jumplab/gamejump.py` (`meshwalk`)

**Interfaces:**
- Consumes: Task 9 (`CoopNav_FindRoute`, `CoopNav_FilterForForce`, `coopNavCorner_t`).
- Produces:

```cpp
#define COOP_ROUTE_MAX 128
typedef struct { coopNavCorner_t c[COOP_ROUTE_MAX]; int n, at; } coopRoute_t;
enum { COOP_ROUTE_WALK, COOP_ROUTE_JUMP, COOP_ROUTE_DONE };
int  CoopRoute_Steer( coopRoute_t *r, const float feet[3], int onGround, float out[3], int *offMesh ); // passes reached corners (flat < 16, or past the corner toward the next and flat < 48, |dz| < 48); at an off-mesh corner: JUMP, *offMesh = userId, never passes it
void CoopRoute_Crossed( coopRoute_t *r );   // the jump at r->at landed: on to the corner after its end
```

- Game:
  - cvar `bot_navmesh` (0), and a static `botRoute` (`coopRoute_t`) in `g_coop_bot.cpp`. `bot.path` holds waypoint
    ids and is not reused.
  - `bot.how` is `"mesh"` while it runs.
  - Console: `coop_navmeshPoint <seed>` prints `COOP: navmesh point %.0f %.0f %.0f piece %d` (a random point in the
    bot's piece).
  - `gamejump.py meshwalk --map M --side host|guest --port P --work DIR --n 5 [--navmesh 0|1]`.
- **`Bot_Plan`**, after the existing "direct" check, when `bot_navmesh` is on and `G_CoopNavMesh` is ready:
  - Call `CoopNav_FindRoute` with `CoopNav_FilterForForce(Bot_ForceLevel(self))`.
  - Accept only FULL, and only with no `Bot_DoorOnLink(corner k, corner k+1)` door that fails `CoopDoor_Passable` on
    walking segments. Event: `mesh route: %d corners %d jumps`.
  - Otherwise fall through to the waypoint planner. Event: `mesh route refused (%s): waypoints`, with %s one of
    building / nostart / nogoal / partial / door.
  - `Bot_SteerPoint` and `Bot_PointAfter` use `CoopRoute_Steer` when `how` is `mesh`.
  - A `JUMP` from it is handled in Task 14. Until then it counts as "partial" and triggers a waypoint replan.

- [ ] **Step 1: Write the failing tests** (`test_route.cpp`, hand-made corners):
  - `route_advances_corners`: 4 corners on a line; feet at corner 1 → steer to corner 2; `at` == 2;
  - `route_waits_at_offmesh`: corner 2 is off-mesh (userId 5); at corner 2 → JUMP, *offMesh 5, `at` stays 2;
  - `route_crossed_skips_end`: `CoopRoute_Crossed` → `at` == 4 (past the end corner 3);
  - `route_done`: at the last corner → DONE.

  Run: `build/tests/coop/CoopTests route_`. Expected: FAIL.
- [ ] **Step 2: Implement** `coop_route.cpp`, then the bot glue.
- [ ] **Step 3: Run the tests.** `build/tests/coop/CoopTests route_`. Expected: PASS.
- [ ] **Step 4: Headless, host and guest.** Run
  `gamejump.py meshwalk --map kejim_post --side host --port 29530 --navmesh 1`, then `--side guest --port 29531`,
  then both again with `--navmesh 0` (ports 29532 and 29533). Expected:
  - `--navmesh 1`: 5 of 5 points reached (`arrived`) on each side, with state `how` `mesh`;
  - `--navmesh 0`: the same points reached with `how` `nav` or `direct`.
- [ ] **Step 5: Commit** with `git add code/coop/coop_route.h code/coop/coop_route.cpp tests/coop/test_route.cpp tests/coop/CMakeLists.txt codeJK2/game/CMakeLists.txt codeJK2/game/g_coop_bot.cpp codeJK2/game/g_coop_nav.cpp codeJK2/game/g_svcmds.cpp codeJK2/game/g_coop.h tools/coop/jumplab/gamejump.py` and message `coop: bots walk navmesh routes behind bot_navmesh (waypoints stay the fallback)`.

---

### Task 14: The executor at off-mesh corners; failure counts

**Files:**
- Modify: `codeJK2/game/g_coop_bot.cpp`, `tools/coop/jumplab/gamejump.py` (`meshjump`)

**Interfaces:**
- Consumes:
  - Task 4: `Bot_JumpStart`, `Bot_JumpThink`.
  - Task 12: `G_CoopNavJumpPlan`, `G_CoopNavJumpNote`.
  - Task 13: `CoopRoute_Steer` and `Crossed`.
  - Task 3: `CoopJump_PlanUsable`.
- Produces:
  - `bot_jumpplan link <userId>`: walk to that connection's `runFrom` and run its plan (`source` OFFMESH, counted).
  - `gamejump.py meshjump --map M --side host|guest --port P --work DIR [--live]`.

When `CoopRoute_Steer` returns JUMP for `userId`:
1. Steer to `plan->runFrom`.
2. Within 8: `CoopJump_PlanUsable(plan, level, ps.forcePower)`:
   - 0: stand and wait for points, at most 6 s, then an uncounted fail and replan;
   - −1: uncounted, replan (Review Focus 4).
3. If the partner is in the way (`CoopMove_StraightInWay(runFrom, landing, partner)`), wait, at most 3 s.
4. `Bot_JumpStart(plan, OFFMESH, userId)`.
5. Outcome:
   - LANDED with `CoopNav_PieceAt(feet, 28, 18)` == the plan's landing piece → `G_CoopNavJumpNote(id, 1)`,
     `CoopRoute_Crossed`, event `jump crossed`;
   - a landing elsewhere, or executor FAILED → `Note(id, 0)`, event `jump failed (<why>)`, `Bot_Plan`;
   - death, or an enemy during the jump (`bot.hopEnemy`) → uncounted.

**How `meshjump` picks a connection** (no coordinates in git):
1. It runs with `coop_jumplinksSearch 1` and reads `coop_jumplinks_dump`.
2. It picks the seeded first connection with `pieces a->b`, a ≠ b, flags without `JUMP_UNKNOWN`, and force ≤ the side's
   level.
3. It writes `bot_navmesh 1`, a `setviewpos` to a `coop_navmeshPoint` on piece a about 150 from `runFrom`, then
   `bot_goto` to `landing + 48` along the jump.
4. Pass: `jump crossed: link <id>` and `arrived`.

`--live` is used by Task 15.

- [ ] **Step 1: Implement.**
- [ ] **Step 2: Build and run the affected tests.** `build/tests/coop/CoopTests route_ exec_ plan_`. Expected: PASS.
- [ ] **Step 3: Headless.**
  - Host: `meshjump --map kejim_post --side host --port 29540`.
  - Guest: `meshjump --map kejim_post --side guest --port 29541`. Jan has Force 0, so it picks a Force-0 connection.
  - A negative check on the guest: `--force-link <a Force ≥ 1 id from the host's dump>` must log
    `mesh route refused (partial)` and no `jump` event for that id.

  Expected: pass on both sides.
- [ ] **Step 4: Commit** with `git add codeJK2/game/g_coop_bot.cpp tools/coop/jumplab/gamejump.py` and message `coop: bots cross off-mesh jump connections with the executor; failures drop the connection`.

---

### Task 15: Live jump queries when stuck (doc 3g)

**Files:**
- Modify: `code/coop/coop_jumplinks.{h,cpp}`, `tests/coop/test_jumplinks.cpp`, `codeJK2/game/g_coop_bot.cpp`

**Interfaces:**
- Consumes:
  - Tasks 10 and 11: `CoopJump_Verify` and the proposers.
  - Task 12: `G_CoopNavBrushes`.
  - Task 14: the outcome handling.
- Produces:

```cpp
int CoopJumpLinks_FromPoint( coopNavMesh_t *m, coopNavQuery_t *q, const float feet[3], const float goal[3], const coopJumpCandCfg_t *cfg,
        std::vector<coopJumpCand_t> &out, int max /*64*/ );  // takeoffs: the point, and its piece's boundary toward each reachable piece; sorted by the target piece's mesh distance to goal
```

**In the game.** When `bot_navmesh` is on and the goal becomes `BOT_GOAL_STUCK` or `BOT_GOAL_NOPATH`:
1. Build ≤ 64 candidates.
2. Each frame, spend at most 3 ms (`G_CoopNavNowUs`) on proposer + `CoopJump_Verify` with the **game** world and the
   mesh query.
3. The first verified plan: `Bot_JumpStart(plan, LIVE, -1)`, event `live jump: %d candidates, %d tried`.
4. After it lands: `Bot_Plan`. Nothing is stored.

- [ ] **Step 1: Write the failing test.** `jumplinks_from_point`, on a level with an island platform (top 120) next to
  a floor and a second platform; the goal is beyond the second platform. From the middle of the island:
  - ≤ 64 candidates;
  - the first targets the second platform's piece;
  - every candidate has `fromPiece` = the island.

  Run: `build/tests/coop/CoopTests jumplinks_from`. Expected: FAIL.
- [ ] **Step 2: Implement.**
- [ ] **Step 3: Run the tests.** `build/tests/coop/CoopTests jumplinks_`. Expected: PASS.
- [ ] **Step 4: Headless, host and guest.** Run `meshjump --live` with `coop_jumplinks 0`, so there are no off-mesh
  links and the route is NOPATH or PARTIAL. It picks the same pair as Task 14 from a dump taken in a first run with
  links on. Ports 29550 and 29551. Expected: on both sides, `live jump` then `arrived`.
- [ ] **Step 5: Commit** with `git add code/coop/coop_jumplinks.h code/coop/coop_jumplinks.cpp tests/coop/test_jumplinks.cpp codeJK2/game/g_coop_bot.cpp` and message `coop: live jump queries when the bot is stuck (model or search, verified with gi.trace)`.

---

### Task 16: Jump arcs in the N view

**Files:**
- Modify: `code/coop/coop_navmesh.h` (`coopNavView_t` gains `std::vector<float> arcs; std::vector<unsigned char> arcForce, arcState;`, 16 points per arc), `codeJK2/game/g_coop_nav.cpp` (`G_CoopNavViewData` adds arcs), `codeJK2/cgame/cg_view.cpp` (`CG_CoopNavDraw`)

**Interfaces:**
- Consumes: Task 12 (`G_CoopNavJumpArc`, the flags).
- Produces: in the view, arcs of connections whose `runFrom` is within `VIEW_RADIUS`, at most 48, nearest first.
  - `arcState`: 0 kept, 1 unknown (still rechecking), 2 disabled.
  - Drawn with `CG_CoopPathLine`. Colours: kept green-to-blue by Force level, unknown grey, disabled red.
  - `coop_navviewDebug` adds `arcs %d` to its log line.

- [ ] **Step 1: Implement.**
- [ ] **Step 2: Build.**
- [ ] **Step 3: Headless, host and guest.**
  - Args: `coop_jumplinksSearch 1`, `cg_coopNavMeshView 1`, `coop_navviewDebug 1`, with `coop_navview` written to
    `cmd.cfg` after the jumplinks line. Port 29560.
  - Expected: both logs have `COOP: navview draw: … arcs N` with N > 0 near a dumped connection.
  - Check from logs only. No screenshots, no window.
- [ ] **Step 4: Commit** with `git add code/coop/coop_navmesh.h codeJK2/game/g_coop_nav.cpp codeJK2/cgame/cg_view.cpp` and message `coop: N view draws the jump links' arcs`.

---

### Task 17: Real maps, host and guest (doc 4.4), C9, level-start timing

**Files:**
- Modify: `tools/coop/jumplab/gamejump.py` (`maptest`), `tools/coop/jumplab/tests/test_gamejump.py`
  (`test_maptest_pick_seeded`), `docs/coop/jump-physics.md` (section 7: C9 and the real-map figures, no coordinates)

**Interfaces:**
- Consumes: Tasks 12 and 14 (`coop_jumplinks_dump`, `bot_jumpplan link <id>`).
- Produces: `gamejump.py maptest --map M --side host|guest --port P --work DIR --n 10 [--seed S]`.
  - It picks 10 connections with a seed, and prints the ids.
  - It always includes up to 2 with `stepups > 0` (C9).
  - It keeps only those with force ≤ the side's level.
  - It runs each with `bot_jumpplan link <id>`.
  - Pass: standing within 24 of the landing.

- [ ] **Step 1: Write and run the pytest.** `test_maptest_pick_seeded`: the same seed picks the same ids;
  `stepups > 0` rows come first. Expected: PASS.
- [ ] **Step 2: Run the maps.**
  - Maps: kejim_post, artus_mine, yavin_trial.
  - Sides: host and guest, with `coop_jumplinksSearch 1` until a trained header exists (with one, also run with search
    0).
  - All 6 pairs in parallel, ports 29570–29575.
  - Expected: ≥ 9 of 10 per map and side. Guest rows only use Force-0 links (Jan).
- [ ] **Step 3: Level start.** From the same logs, compare the navmesh/jumplinks ms on a fresh build and on a cache
  hit. Expected: a cache hit adds 0 ms; a fresh build adds ≤ 1000 ms (the jumplinks ms).
- [ ] **Step 4: On a miss**, compare its JTRACE with `CoopJumpLab sim`. If the simulator is wrong, go back to the Task
  6 loop: a fix, a `calib_` test, and `COOPJUMP_SIM_VERSION`++.
- [ ] **Step 5: Commit** with `git add tools/coop/jumplab/gamejump.py tools/coop/jumplab/tests/test_gamejump.py docs/coop/jump-physics.md` and message `jumplab: real-map jump tests host and guest (maptest), C9 and level-start figures`.

---

### Task 18: Full suite, Windows build, review, push

**Files:** none new (fixes only).

- [ ] **Step 1: The full unit suite, once.**
  - `nice cmake --build build -j8 && build/tests/coop/CoopTests` (all). Expected: `N tests, 0 failed`.
  - `cd tools/coop/jumplab && python3.11 -m pytest tests -q`. Expected: all pass.
- [ ] **Step 2: Headless regression, host and guest.** Run the bot playbooks as the guest-campaign round does today
  (`playbook.py --sim 8`, parallel pairs, scratch `BOT_STATE_DIR`, the app from this worktree). Rerun any failure at
  1x before it counts. Expected: the same pass set as `bot`'s last round with `bot_navmesh 0`.
- [ ] **Step 3: Windows.**
  1. `nice cmake -S . -B build-win64 -DCMAKE_TOOLCHAIN_FILE=/Users/michalkudrnac/jedi-coop/tools/mingw-w64-macos.cmake -DCMAKE_BUILD_TYPE=Release -DBuildJK2SPEngine=ON -DBuildJK2SPGame=ON -DBuildJK2SPRdVanilla=ON`
  2. `nice cmake --build build-win64 -j8`.
  3. Compare the game DLL's imports (`x86_64-w64-mingw32-objdump -p <jospgamex86_64.dll> | grep 'DLL Name'`) with the
     same command on `wt/jumplab/build-win64` (the branch base). Expected: no new DLL names.

  Do not run `build-win.sh`.
- [ ] **Step 4: Review.** Start an Agent with model `fable`. Give it the branch diff (`git diff bot...jumpgame`), the
  two spec docs and this plan. Do not give it our conclusions. Fix what it finds (`superpowers:receiving-code-review`),
  and rerun the affected tests.
- [ ] **Step 5: Push.** `git push fork jumpgame`, never `origin`. Report the push and the review outcome; merging is
  the user's call.
