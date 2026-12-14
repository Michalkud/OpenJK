# Cutscene playback buffer Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** During a cutscene the guest shows the host's world, camera, voices and subtitles on one timeline, D ms behind the host, smoothing lag and packet loss.

**Architecture:** The host flags snapshot frames built in a cutscene and stamps its game/server commands with `sv.time`. The guest, while buffered, steers its clock to host time - D, decodes and acks frames on arrival but applies each when its clock reaches the frame's time (interpolating client positions over a missing frame), and runs a stamped command when its clock reaches the stamp. The timing decisions live in a pure, unit-tested module.

**Tech Stack:** C++ (OpenJK JK2 SP engine + game DLL), CMake/ninja, Mac clang + mingw; tests in `tests/coop` (CoopTests, ctest `-R coop`).

**Spec:** `docs/superpowers/specs/2026-12-13-cutscene-buffer-design.md`

## Global Constraints

- Only during cutscenes; outside them snapshots and commands apply on arrival exactly as now.
- `coop_cutsceneDelay` default `100` (real ms), `0` = today's behaviour.
- COOP_PROTOCOL stays 12. No game API (`GAME_API_VERSION`) change.
- Mac and Windows (mingw) must both build. Project rule: no test runs while implementing (build only); all tests once at the end.
- Game runs for tests are headless (`tools/xhn11/loopback-test.sh`), guest side checked.

## Review Focus

1. A stamped command arriving while the guest is not in the world (loading, waiting for the world) must not block the queue: it runs at once.
2. A held command or frame must never wait forever: after `D + 1000` real ms held it runs/applies anyway.
3. Leaving the cutscene (frame without the flag, cvar to 0) runs every held command and applies the newest frame in the same Coop_Frame.
4. The synthetic (interpolated) step must not restart animations or replay events: it re-applies the earlier frame's entity data with only positions/angles changed.
5. Slow-mo (host clock rate < 1): the hold in host ms is `D * rate`, so the ring (32 frames) never overflows.

---

### Task 1: Pure timing module `coop_cutbuf`

**Files:**
- Create: `code/coop/coop_cutbuf.h`, `code/coop/coop_cutbuf.cpp`
- Modify: `code/CMakeLists.txt` (next to `coop_netsim.cpp`, line ~182), `tests/coop/CMakeLists.txt:5`
- Test: `tests/coop/test_cutbuf.cpp`

**Interfaces (Produces):**
- `int CoopCutBuf_HoldHostMs( int delayRealMs, double hostRate )` - `delayRealMs * hostRate`, rounded, rate clamped to [0.05, 1].
- `int CoopCutBuf_Stamp( const char *cmd, int hostTime, char *out, int outSize )` - writes `"@<hostTime> <cmd>"`, returns its length or -1 if it does not fit.
- `const char *CoopCutBuf_Unstamp( const char *s, int *hostTime )` - past the stamp, `*hostTime` = the stamp; for an unstamped string returns `s`, `*hostTime = -1`.
- `bool CoopCutBuf_CommandDue( int stamp, int guestTime, bool buffered, int heldRealMs, int maxHoldRealMs )` - true when `stamp < 0 || !buffered || guestTime >= stamp || heldRealMs >= maxHoldRealMs`.
- `int CoopCutBuf_PickFrame( const int *times, int count, int guestTime )` - index of the latest time `<= guestTime` (times ascending), -1 if none.
- `float CoopCutBuf_GapFraction( int appliedTime, int nextTime, int guestTime, int frameMs )` - -1 when `guestTime - appliedTime < frameMs * 3 / 2` or `nextTime <= guestTime`; else `(guestTime - appliedTime) / (float)(nextTime - appliedTime)`.

- [ ] **Step 1: Write tests** `cutbuf_hold_scales_with_rate` (100,1.0 -> 100; 100,0.5 -> 50; 100,0.01 -> 5), `cutbuf_stamp_roundtrip` ("g cam move", 12345 -> "@12345 g cam move", Unstamp gives "g cam move" and 12345; "svcmd ct x" unstamped gives -1 and same pointer; too small buffer -> -1), `cutbuf_command_due` (stamp -1 due; not buffered due; buffered 1000 vs 999 not due, vs 1000 due; held 1100 >= 1100 due), `cutbuf_pick_frame` ({100,150,200}: 99 -> -1, 150 -> 1, 260 -> 2), `cutbuf_gap_fraction` (applied 100, next 200, frame 50: guest 140 -> -1; guest 175 -> 0.75; guest 200 -> -1).
- [ ] **Step 2: Implement** the six functions (no engine headers).
- [ ] **Step 3: Build** `cmake --build build` (compiles CoopTests). Expected: no errors.
- [ ] **Step 4: Commit** `coop: pure timing for the guest's cutscene buffer`.

### Task 2: Host side - cutscene flag on frames, stamped commands

**Files:**
- Modify: `codeJK2/game/g_coop_cam.cpp` (where the host's `in_camera` changes are already followed; set cvar `coop_inCutscene` "1"/"0" on the host whenever `in_camera` differs from the last value, checked once per frame from the existing host frame hook in that file, or `G_RunFrame` coop hook)
- Modify: `code/coop/coop_snap.h` (`#define COOP_SNAPF_CUTSCENE 2`), `code/coop/coop_snapshot.cpp` (`CoopSnap_Write` call: pass flags; find how `COOP_SNAPF_COMPLETE` is set and OR `COOP_SNAPF_CUTSCENE` when host and `coop_inCutscene`)
- Modify: `code/coop/coop_link.cpp` `Coop_AddReliable` - when role host, `coop_inCutscene` is 1, and the command starts with `"g "` or `"svcmd "`, store `CoopCutBuf_Stamp( cmd, sv.time, ... )` instead.

**Interfaces:** Consumes Task 1 `CoopCutBuf_Stamp`. Produces: frames with `COOP_SNAPF_CUTSCENE`; reliable strings beginning with `@<time> `.

- [ ] **Step 1:** cvar `coop_inCutscene` (engine registers it in `Coop_Init`, flag 0); game sets it with `gi.cvar_set`.
- [ ] **Step 2:** flag frames, stamp commands as above.
- [ ] **Step 3:** build Mac. Commit `coop: the host marks cutscene frames and stamps its commands with its time`.

### Task 3: Guest side - clock, buffered frames, interpolation, held commands

**Files:**
- Modify: `code/coop/coop_snapshot.cpp`
- Modify: `code/coop/coop_link.cpp` `Coop_RunInbound`, `Coop_ExecuteReliable` (strip the stamp before tokenizing)

**Interfaces:** Consumes Task 1 all; Task 2 flag and stamp. Produces: `qboolean CoopSnapshot_Buffered( void )` (guest in buffered mode) and `int CoopSnapshot_GuestTime( void )` (= `sv.time`) declared in `code/coop/coop_local.h` for coop_link.cpp.

- [ ] **Step 1: Decode on arrival.** Replace the single `rxPending` with a FIFO of up to 8 blobs (Parse appends; full: drop the oldest). `CoopSnapshot_Frame` decodes every queued blob into `rxRing` in order and sets `rxAckFrame` to each decoded frame; the guest clock code (`guestServerTime`... block) runs per decoded frame (newest received), unchanged.
- [ ] **Step 2: Buffered mode.** `buffered = guest && coop_cutsceneDelay > 0 && (newest decoded frame has COOP_SNAPF_CUTSCENE || a stamped command arrived in the last 500 real ms)`. Log `COOP: cutscene buffer on (D ms)` / `off` on changes.
- [ ] **Step 3: Clock.** In `Coop_GuestAdvanceTime`, when buffered, `target -= CoopCutBuf_HoldHostMs( coop_cutsceneDelay, guestHostRate * guestRate-ish rate in use )` (use `guestRate`); the existing `timeResidual` rule makes time stand until it catches up.
- [ ] **Step 4: Apply.** Not buffered: apply the newest decoded frame (today's path). Buffered: collect decoded frames newer than `rxAppliedFrame` (ascending), `CoopCutBuf_PickFrame` with `sv.time` -> apply that frame (existing apply code moved into `CoopSnapshot_ApplyFrame( int frameNum )`). If none due, take the first newer frame B and `CoopCutBuf_GapFraction( applied time, B time, sv.time, 1000 / sv_fps )`; if >= 0, for each entity with a playerState in both the applied frame A and B, call `ge->Coop_ApplyEntity` with A's es/ps/ex copies whose `ps.origin`, `ps.viewangles`, `s.pos.trBase`, `s.apos.trBase` are lerped toward B (angles with `LerpAngle`); `rxAppliedFrame` stays A. A frame held longer than `D + 1000` real ms, or one about to fall out of the ring: apply the newest at once.
- [ ] **Step 5: Leaving.** On buffered -> off: apply the newest decoded frame now.
- [ ] **Step 6: Commands.** `Coop_RunInbound`: peek the front; `CoopCutBuf_Unstamp`; if `!CoopCutBuf_CommandDue( stamp, sv.time, CoopSnapshot_Buffered() && Coop_GuestInWorld(), heldMs, D + 1000 )` stop (keep FIFO order); else pop and execute the unstamped text. Track `heldMs` from when the front item was first held. A stamp seen marks "stamped command arrived" for Step 2.
- [ ] **Step 7:** build Mac + mingw. Commit `coop: the guest plays cutscenes from a buffer on the host's clock`.

### Task 4: Verify (all tests once, at the end)

- [ ] `ctest --test-dir build -R coop` -> 100% passed.
- [ ] Headless pair, kejim_post, sound on (dummy driver), `+set coop_simLatency 150 +set coop_simLoss 5` both sides, 200 s, with `coop_cutsceneDelay 100` and with `0`. From the guest log: `cutscene buffer on/off` lines; per voice line, guest `sv.time` at play vs its stamp (temporary log in `G_CoopCmd_Voice`: `|play - stamp|` should be <= one frame with the buffer); count of interpolated steps; no `COOP: game command dropped`, no stall lines.
- [ ] Same without simulated lag: gameplay after the cutscene not delayed (`cutscene buffer off` logged at the camera's end; voice/command timing as before).
- [ ] Windows for the user with simulated lag.
