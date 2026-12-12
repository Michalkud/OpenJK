# Jedi Outcast jump physics, frame by frame (for `sim.py`)

This document describes how the game moves a jumping player, per usercmd, as it is in this co-op build
(`codeJK2/game`, engine `code/`). It is written so that `tools/coop/jumplab/proto/sim.py` can be ported to it.
It settles D1–D7 of `jumping-model.md` 2.11 from the code and adds the differences missing from that list.

- Scope: the local player, `clientNum` 0, not an NPC.
  - The bot drives `g_entities[0]` on the host and on the guest alike (`g_coop_bot.cpp:3599-3615`), so every "player
    only" rule below applies on both sides.
  - Assumed: no water, `gravity > 0`, standing box, no knockdown or roll, no special animation.
- Line references are `file:line` in `codeJK2/game/` unless another directory is given.
- Numbers marked "game" come from a direct port of the rules below
  (`/private/tmp/claude-501/s/702104797896/scratchpad/jk2v.py`, vertical only, flat floor).
- Numbers marked "sim" come from the real `sim.py` `simulate()`.
  - Snapshot taken 2026-12-12 (md5 54164a24…), run on one floor box.
  - Script: `/private/tmp/claude-501/s/702104797896/scratchpad/runsim.py`.

## 0. The differences that matter most

| # | What | Effect at run 250 |
|---|---|---|
| 1 | **Fall damage** depends only on the drop below the **takeoff** height (D4), not on landing speed. `MAX_IMPACT` 700 is the wrong rule | The sim rejects every Force 3 full-hold jump that does not land at least ~80 above its takeoff. The game allows drops up to 484. At Force 0 the sim allows ~275, but the game hurts from 228 |
| 2 | **Apex cap after release** (D3), for the player at Force ≥ 1: vz = 0 once `z − zstart + vz·dt ≥ H` | The sim's max reach is too long: Force 1 312 vs 256 in the game, Force 2 452 vs 400, Force 3 700 vs 646. A Force 1 hold of 300–400 ms peaks at 105–124 in the sim but at 96 in the game |
| 3 | **Air control** uses raw command units: wishspeed = hypot(forwardmove, rightmove), 127 at full stick, not the run speed (D1) | At speed 250 a wish within 59.5° of the velocity adds nothing, so the sim's yaw-and-turn steers land 6–230 units away from the game. The reverse holds for slow and standing jumps: the sim's air wish equals the run speed (0 or 90), while a bot holding full stick in the air keeps accelerating to 127. That adds +58 / +102 / +173 / +300 of reach for a standing jump at Force 0 / 1 / 2 / 3 (full hold), and +20 … +91 from a 90 run-up |
| 4 | **Bot input changes only every 50 ms** (server frame); Pmove runs every client frame, ~8 ms (D6) | The shortest hold is ~50 ms, so the sim's 16 ms "tap" (apex 31.6) cannot happen at Force ≥ 1. The game's minimum apex is 55 / 62 / 73 for Force 1 / 2 / 3. Release is up to 50 ms late |
| 5 | **Jump-frame push** (D2): vz = 225 + S/10 on the press frame at Force ≥ 1 | Visible only for a one-Pmove tap (apex 44.6 / 50.4 / 59.7 instead of 31.6). With holds of 50 ms or more it adds ≤ 0.6 |
| 6 | **Step-up in the air** (D7): any falling body steps up to 18 onto a ledge | The game lands some arcs whose feet are up to 18 below the lip when they reach it. The sim calls them short |
| 7 | **Special jumps on the press frame**: `forwardmove < 0` gives a backflip; strafing near a wall at Force ≥ 2 gives a wall-run or wall-flip | Half gravity, no air control, −150 velocity. The executor must press with `forwardmove ≥ 0` and `rightmove == 0` |

## 1. Constants

| Name | Value | Source |
|---|---|---|
| Gravity `ps.gravity` | `g_gravity`, default 800. Set per map by the worldspawn key `gravity` | `g_active.cpp:2391`, `g_main.cpp:570`, `g_spawn.cpp:1261-1265` |
| Run speed `ps.speed` | `g_speed` = 250 (`CVAR_CHEAT`). ×0.75 when `forwardmove < 0`, not walking, on the ground | `g_main.cpp:569`, `g_active.cpp:2586`, `2680-2683` |
| `pm_accelerate` (ground) | 12 | `bg_pmove.cpp:113` |
| `pm_airaccelerate` | 4 | `bg_pmove.cpp:114` |
| `pm_friction` | 6 (`ps.friction`) | `bg_pmove.cpp:118`, `g_active.cpp:2404` |
| `pm_stopspeed` | 100 | `bg_pmove.cpp:108` |
| `pm_airDecelRate` | 1.35 (air wish against the velocity) | `bg_pmove.cpp:123` |
| `pm_duckScale` | 0.5 | `bg_pmove.cpp:109` |
| `pm_frictionModifier` | 3 (friction ×3 while `BUTTON_USE`) | `bg_pmove.cpp:122`, `296-297` |
| `JUMP_VELOCITY` | 225 | `bg_public.h:70` |
| `STEPSIZE` | 18 | `bg_public.h:71`, `bg_slidemove.cpp:288` |
| `MIN_WALK_NORMAL` | 0.7 | `bg_public.h:69`, `bg_pmove.cpp:3220` |
| `OVERCLIP` | 1.001 | `bg_local.h:29` |
| `MAX_CLIP_PLANES`, bumps | 5, 4 | `bg_slidemove.cpp:45`, `64` |
| Ground trace depth | 0.25 | `bg_pmove.cpp:3169` |
| `forceJumpStrength` S[L] | 225, 420, 590, 840 | `wp_saber.cpp:143-149` |
| `forceJumpHeight` H[L] | 32, 96, 192, 384 | `wp_saber.cpp:151-157` |
| Player box | x, y ±16; z −24 … +40 around the origin (feet = origin − 24, height 64). Crouched top +16 | `g_client.cpp:41-44`, `bg_public.h:51-53` |
| Force points | max 100; regen +1 per 100 ms when no power is active | `wp_saber.h:51`, `wp_saber.cpp:8487-8494` |
| Levitation drain while held | 5 points per drain, at most once per 150 ms of level time (see 2.2) | `wp_saber.cpp:8099-8105` |
| Fall: free drop | `max(128, H[L])` | `bg_pmove.cpp:2544-2548` |
| Pmove msec clamp | 1 … 200 | `bg_pmove.cpp:8763-8768`, `g_active.cpp:2361-2369` |
| Server frame | `sv_fps` 20 → 50 ms | `code/server/sv_init.cpp:407`, `code/server/sv_main.cpp:468` |
| Client frame | `com_maxfps` 125 → `1000/125` = 8 ms | `shared/sys/sys_main.cpp:162`, `code/qcommon/common.cpp:1410-1436` |
| Co-op Force Speed | While Force Speed is active, `pml.frametime` is divided by 0.75 / 0.5 / 0.25 (Force Speed 1 / 2 / 3); msec is not. This is the only co-op change on the movement path; off by default | `bg_pmove.cpp:8532-8535`, `wp_saber.cpp:203-210` |

## 2. Per-usercmd algorithm

Each usercmd the client makes runs this once: `SV_UserMove` → `ClientThink` → `ClientThink_real` → `Pmove`
(`code/server/sv_client.cpp:392-399, 514-520`). There is **no** sub-stepping: one Pmove covers the whole msec
(`bg_pmove.cpp:8763-8778`). Positions and velocities are float32 and are **not** snapped (`bg_pmove.cpp:8996`
commented out; `g_active.cpp:2821-2824` links the precise origin).

### 2.1 State

```
org[3]      origin (feet = org.z - 24)          vel[3]
ground      groundEntityNum != NONE            walking, groundPlane, groundN  (pml, recomputed every Pmove)
flags       JUMP_HELD, JUMPING, SLOW_MO_FALL, TRIGGER_PUSHED, DUCKED, TIME_LAND
fjz         ps.forceJumpZStart  (0 = none)     jz   ps.jumpZStart (0 = none)
L           forcePowerLevel[FP_LEVITATION]     fp   ps.forcePower (int, 0..100)
levActive   forcePowersActive & (1<<FP_LEVITATION)
fjc         ps.forceJumpCharge (player: a 0/1 flag)
levDeb      forcePowerDebounce[FP_LEVITATION]  regenDeb  forcePowerRegenDebounceTime
pm_time     ms                                  commandTime
cmd         f = forwardmove, r = rightmove, u = upmove (signed char), yaw (viewangles), serverTime
level_time  time of the last server frame (a multiple of 50)
```

### 2.2 ClientThink_real, before Pmove (`g_active.cpp`)

```
A1  msec_ct = clamp(cmd.serverTime - commandTime, 1, 200)                      # 2361-2369 (used only by ClientThink)
A2  ps.gravity = g_gravity; ps.speed = 250 (x0.75 if f < 0 and on ground)       # 2391, 2586, 2680
A3  WP_ForcePowersUpdate (2694) -> WP_ForcePowerRun case FP_LEVITATION (wp_saber.cpp:8088-8124):
      if levActive:
          if ground and fjz == 0:                   levActive = False
          elif ForceJumpingUp() and u > 10:         # strict > 10 here, >= 10 in Pmove
              # WP_ForcePowerAvailable(FP_LEVITATION) is always true (wp_saber.cpp:7790-7795)
              if levDeb < level_time:  fp = max(0, fp - 5);  levDeb = level_time + 100   # Drain: 7708-7728
              fjc = 1
          else:                                     levActive = False                     # WP_ForcePowerStop: 7863
      if no power is active and regenDeb < level_time:
          fp = min(100, fp + 1); regenDeb = level_time + 100                              # 8487-8494
```

`level_time` moves in steps of 50. With `levDeb < level_time` strict, a drain at T allows the next one at T + 150,
not T + 100. A full hold uses about 2 drains (10 points) at Force 1, 5 (25) at Force 2 and 10 (50) at Force 3. One
jump never empties a full bar.

### 2.3 Pmove (`bg_pmove.cpp:8732-9010`)

```
B1  msec = clamp(cmd.serverTime - commandTime, 1, 200); commandTime = cmd.serverTime; dt = msec * 0.001   # 8763-8778
    prev_vel = vel
B2  viewangles from cmd (16-bit shorts); forward, right, up = AngleVectors(viewangles)                     # 8783-8785
B3  if u < 10: JUMP_HELD = False                                                                           # 8787-8790
B4  if SLOW_MO_FALL: gravity *= 0.5   (undone at the end, 9006-9009)                                       # 8830-8833
B5  CheckDuck: if u < 0 the box top becomes 16. In the air, the first crouched frame adds 24 to org.z,
    so the feet rise 24 and the head stays put. Standing up in the air lowers it again if there is room   # 3527-3573
B6  GroundTrace()                                                                                          # 8861
B7  DropTimers: pm_time -= msec (at 0, clear TIME_LAND etc.)                                               # 8867, 8471-8485
B8  if walking: WalkMove() else AirMove()                                                                  # 8892-8923
B9  if org != org at B1: GroundTrace()                                                                     # 8928-8931
B10 if ground: fjz = 0; jz = 0; JUMPING = TRIGGER_PUSHED = SLOW_MO_FALL = False                            # 8933-8940
```

### 2.4 GroundTrace (`bg_pmove.cpp:3131-3276`)

```
trace the box from org to org - (0, 0, 0.25)                                    # 3167-3172
if allsolid: CorrectAllSolid; return
if fraction == 1:                                                               # 3181-3187
    GroundTraceMissed(): if ground: jz = org.z      # walked off a ledge: fall damage counts from here (3116-3119)
    ground = walking = groundPlane = False; return
if (vel.z > 100 or (vel.z > 0 and TIME_KNOCKBACK)) and dot(vel, n) > 10:        # 3190-3217 "kickoff"
    ground = walking = groundPlane = False; return
if n.z < 0.7: ground = False; walking = False; groundPlane = True; return       # 3220-3230 too steep
walking = groundPlane = True; groundN = n
if not ground:                                   # just landed                  # 3243-3263
    CrashLand()                                  # 2.9
    if prev_vel.z < -200: TIME_LAND; pm_time = 250
    if f == 0 and r == 0: vel.z = 0
ground = True; lastOnGround = level_time; fjc = 0                               # 3265-3270
```

### 2.5 CheckJump (`bg_pmove.cpp:600-1388`)

`ForceJumpingUp()` (`489-541`) is true when all of these hold:

- not on the ground;
- `JUMPING` and `vel.z > 0`;
- `L >= 1`;
- not `TRIGGER_PUSHED`;
- not `(fjc and not levActive)`;
- not in a special-jump animation, knocked down, in a cutscene, or `FL_LOCK_PLAYER_WEAPONS`.

```
if RESPAWNED or knocked down or rolling: return False                          # 603-615
# --- METROID_JUMP branch (623-801); only waterlevel < 3, gravity > 0
if ForceJumpingUp() and JUMP_HELD:
    cur = org.z - fjz
    if (cur <= 32 or (fp > 0 and u >= 10)) and cur < H[L]:                     # 639-641
        if cur > 32 and not levActive: levActive = True    # sound and flip animation only (646-776)
        vel.z = (H[L] - cur) / H[L] * S[L] / 10 + 225                          # 779-781
        JUMP_HELD = True
    elif 32 < cur < H[L] - 32:  vel.z = min(vel.z, 225)                        # 784-790 (reached only when fp == 0)
    else:                       vel.z = 0                                      # 791-794 (cur >= H, or fp == 0 near the top)
    u = 0 (local copy); return False
# --- normal jump
if u < 10: return False                                                        # 804
if JUMP_HELD: u = 0; return False             # no re-jump until released      # 809-814
[special jumps, 2.5.1]                                                          # 863-1270
if not ground: return False                                                    # 1336-1339
if u > 0: vel.z = 225; fjz = org.z; JUMPING = True                             # 1340-1353 (vel.xy unchanged)
walking = groundPlane = False; JUMP_HELD = True; ground = False; jz = org.z    # 1363-1367
return True
```

Since `JUMP_HELD` is cleared whenever `u < 10` (B3), the `u >= 10` term in the hold test is always true there. The
hold therefore runs while `cur <= 32 or fp > 0`. Once released, the hold never comes back: `JUMP_HELD` is set only at
1365 and 782.

#### 2.5.1 Special jumps (player, press frame)

These are checked when `u > 0`, `waterlevel < 2`, `L >= 1`, not `JUMP_HELD`, and
`cg.renderingThirdPerson && !cg.zoomMode` (`863-868`).

**On the ground:**

- `r > 0` or `r < 0` with `L >= 2`, and a wall within 16 to that side:
  - with `f > 0`: wall-run, vz = 295;
  - with `f == 0`: wall-flip, vz = 262, side velocity 150 away from the wall (`878-903`, `947-1128`).
- `f < 0`, no attack button, `vel.z >= 0`: backflip (`912-919`, `1061-1068`). It needs no wall:
  - horizontal velocity = −150 along the facing; vz = 225;
  - `JUMPING | SLOW_MO_FALL` set, so gravity is halved and there is no air control (`1766-1769`);
  - 10 Force points drained.

**In the air, re-pressing after a release:** with `f > 0`, `L >= 2`, within 500 ms of leaving the ground, and a wall
within 32 ahead, the result is a wall-flip back (`1226-1264`).

So the executor must:

- press with `f >= 0`;
- press with `r == 0` (or Force ≤ 1);
- never press again in the air.

### 2.6 WalkMove (`bg_pmove.cpp:1854-2035`)

```
if CheckJump(): AirMove(); return             # the press frame runs AirMove, not friction  # 1886-1894
Friction():                                                                          # 262-340
    speed = |vel.xy|   (walking: z ignored)
    if speed < 1: vel.x = vel.y = 0; return
    drop = max(speed, 100) * 6 * dt   (x3 with BUTTON_USE; none with TIME_KNOCKBACK / NOFRICTION / SURF_SLICK)
    vel *= max(0, speed - drop) / speed           # all three components
scale = ps.speed * max(|f|,|r|,|u|) / (127 * sqrt(f²+r²+u²))                         # CmdScale 382-406
fwd = forward with z=0, right with z=0, each Clip(·, groundN, 1.001), normalized     # 1930-1938
wishvel = fwd*f + right*r; wishdir = normalize(wishvel); wishspeed = |wishvel| * scale   # 1949-1957
    # = 250 * max(|f|,|r|) / 127 for u == 0: forwardmove 127 -> 250, 45 -> 88.6, 86 -> 169.3
if DUCKED: wishspeed = min(wishspeed, 125)                                            # 1961-1967
Accelerate(wishdir, wishspeed, 12)                                                    # 1988
vlen = |vel|; vel = Clip(vel, groundN, 1.001); vel = normalize(vel) * vlen            # 2009-2017
if vel.x == 0 and vel.y == 0: return
StepSlideMove(gravMod = 0)        # no gravity on the ground                         # 2030

Accelerate(wishdir, wishspeed, accel):                                                # 351-371
    add = wishspeed - dot(vel, wishdir); if add <= 0: return
    vel += min(accel * dt * wishspeed, add) * wishdir
```

At a steady run with `f = 127` the speed stays exactly 250. Friction takes off `250·6·dt` and acceleration puts back
the same amount.

### 2.7 AirMove (`bg_pmove.cpp:1735-1845`)

```
CheckJump()                       # the METROID hold / cap (2.5); on the press frame too  # 1746
Friction()                        # a dry body in the air: nothing, except |vel| < 1 -> vel.xy = 0   # 1749
# PM_CmdScale is called but its result is discarded                                      # 1754-1755
fwd = normalize(forward with z=0); right = normalize(right with z=0)                     # 1761-1764
wishvel = 0 if SLOW_MO_FALL else fwd*f + right*r       # raw command units               # 1766-1776
wishdir = normalize(wishvel); wishspeed = |wishvel|    # = sqrt(f²+r²): 127 straight, up to 179.6 diagonal   # 1778-1779
if dot(vel, wishdir) < 0: wishspeed *= 1.35                                              # 1790-1793
Accelerate(wishdir, wishspeed, 4)                                                        # 1796
if groundPlane: vel = Clip(vel, groundN, 1.001)        # on a too-steep slope            # 1802-1809
if L >= 1 and fjz != 0 and vel.z > 0 and org.z - fjz + vel.z * dt >= H[L]:               # 1811-1830 (player only)
    vel.z = 0                     # apex cap, held or not
StepSlideMove(gravMod = 1)                                                               # 1844
```

Air control in numbers:

- At most `4·dt·wishspeed` per frame (508 u/s² at 127), and only until the speed along `wishdir` reaches `wishspeed`.
- Moving at 250, a wish within acos(127/250) = 59.5° of the velocity adds nothing.
- A wish at right angles adds up to 127 sideways and takes nothing off the forward speed.

### 2.8 SlideMove and StepSlideMove (`bg_slidemove.cpp`)

```
SlideMove(gravMod):                                                                       # 47-272
    primal = vel; endVel = vel
    if gravMod:                                                                           # 69-85
        endVel.z -= gravity * dt * gravMod
        vel.z = (vel.z + endVel.z) / 2           # trapezoid: exact for constant gravity
        primal.z = endVel.z
        if groundPlane: vel = Clip(vel, groundN)
    time_left = dt
    planes = ([groundN] if groundPlane else []) + [normalize(vel)]
    repeat 4 times:                                                                       # 109-260
        trace the box org -> org + time_left*vel
        if allsolid: vel.z = 0; return True
        if fraction > 0: org = endpos             # endpos stays 1/32 off the surface
        if fraction == 1: break
        time_left -= time_left * fraction
        if 5 planes: vel = 0; return True
        n = plane normal; if dot(n, some plane) > 0.99: vel += n; continue
        planes += n
        for each plane i with dot(vel, i) < 0.1:  clip vel and endVel by i (OVERCLIP);
            for each other plane j the clipped vel enters (< 0.1): clip by j too; if it re-enters i:
                vel, endVel = their parts along cross(i, j); a third plane -> vel = 0, return True
            break
    if gravMod: vel = endVel                                                              # 262-264
    if pm_time: vel = primal                      # 250 ms after a hard landing: no clipping   # 267-269
    return bumped

Clip(v, n, ob): b = dot(v, n); b = b*ob if b < 0 else b/ob; return v - n*b                # bg_pmove.cpp:234-252

StepSlideMove(gravMod):                                                                   # 280-422
    start_o, start_v = org, vel
    if not SlideMove(gravMod): return
    trace start_o -> start_o - (0,0,18)
    if vel.z > 0 and (fraction == 1 or n.z < 0.7): return    # rising with no floor just under the start   # 313-316
    if vel.x == 0 and vel.y == 0: return
    down_o, down_v = org, vel
    trace start_o -> start_o + (0,0,18); if allsolid or startsolid or fraction == 0: return
    up = endpos; org = up; vel = start_v; SlideMove(gravMod)                              # 340-343
    if |(up - org).x| < 0.1 and |(up - org).y| < 0.1 and |down_o - start_o|² > |up - org|²:
        org, vel = down_o, down_v                 # the plain slide went further           # 349-354
    else:
        trace org -> org - (0,0,18); if not allsolid: org = endpos
        if fraction < 1: vel = Clip(vel, n)                                               # 358-377
```

`vel.z` in the step test is the value after the slide, gravity included. So any body that is falling, or has just
peaked, tries to step. A falling box whose side meets a ledge face up to 18 below the lip is lifted 18, carried
on, and set down on top. A rising body steps only if walkable floor lies within 18 under its start point.

### 2.9 CrashLand and fall damage (player, `bg_pmove.cpp:2514-2757`)

```
if TRIGGER_PUSHED: delta = 21
elif jz != 0:                         # (L >= 1 or clientNum == 0): always true for the player   # 2531
    if org.z >= jz: delta = 0
    else: delta = (jz - org.z - max(128, H[L])) / 2                                         # 2543-2553
    delta = max(delta, 1)                                                                   # 2555-2558
if delta == 0: delta = |prev_vel.z| / 10  (x0.5 waterlevel 1, x0.25 waterlevel 2, 0 at 3)   # 2561-2564, 2270-2291
if DUCKED and in the air > 500 ms and a roll starts: delta /= 2                             # 2569-2578
delta >= 75: EV_FALL_FAR + damage;  >= 50: EV_FALL_MEDIUM + damage;                         # 2650-2707
>= 30: EV_FALL_SHORT, no damage for the player (2708-2735);  else a footstep
damage = int( int(delta) / 2 / 2 )     # PM_CrashLandDamage(int) -> PM_DamageForDelta, player branch (2175-2200)
```

- `jz` is the takeoff origin height: set by the jump (1367), or where the body left a ledge (3118). It is **not** the
  apex.
- **No damage** while the drop below takeoff is under `max(128, H[L]) + 100`:

  | Force | 0 | 1 | 2 | 3 |
  |---|---|---|---|---|
  | Damage from | 228 | 228 | 292 | 484 |
  | `EV_FALL_FAR` from | 278 | 278 | 342 | 534 |
  | Damage at the first threshold | 12 HP | 12 HP | 12 HP | 12 HP |

  No skill scaling applies: it is commented out at `g_combat.cpp:5098-5107`, and `g_spskill` at 4505 and 4513 only
  sets knockdown chances. The co-op hook `G_CoopNoteDanger` (`g_coop_life.cpp:225`) only records pits.

- Landing at or above the takeoff never hurts, at any apex.
- `G_Damage`'s skill scaling is commented out (`g_combat.cpp:5098-5107`). `EV_FALL_*` in `ClientEvents` deals no
  damage (`g_active.cpp:1269-1286`).
- Edge case: `jz` and `fjz` are tested for truth. A takeoff origin z of exactly 0.0 (floor at −24) turns off both the
  drop rule (it falls back to the speed rule, which hurts from |vz| ≥ 500) and the apex cap in 2.7.

### 2.10 Flag lifecycle

| Flag | Set | Cleared |
|---|---|---|
| `JUMP_HELD` | press frame (1365); each hold frame (782) | any Pmove with `u < 10` (8789) |
| `JUMPING` | press frame with `u > 0` (1352) | on ground after the move (8937) |
| `fjz` (`forceJumpZStart`) | press frame = `org.z` (1351) | on ground after the move (8935) |
| `jz` (`jumpZStart`) | press frame (1367); walking off a ledge (3118) | on ground after the move (8936) |
| `levActive` | hold frame with `cur > 32` (648-651) | `WP_ForcePowerStop`: released, vz ≤ 0, or landed (wp_saber.cpp:8089-8122) |
| `fjc` | each think while `levActive` and held (8107) | landing, `GroundTrace` (3267-3270) |
| `TIME_LAND`, `pm_time` 250 | landing with `prev_vel.z < -200` (3254-3258) | after 250 ms (8474-8484) |

### 2.11 The press frame, step by step (run at 250, Force L ≥ 1, `u = 127`)

1. `GroundTrace`: on the ground, walking.
2. `WalkMove` → `CheckJump`:
   - vz = 225;
   - `fjz = jz = org.z`;
   - `JUMPING`, `JUMP_HELD` set; ground = none.
   - It returns true before friction and before ground acceleration.
3. `AirMove`:
   - `CheckJump` runs the METROID branch at cur = 0: vz = 225 + S[L]/10, that is 267 / 284 / 309 for Force 1 / 2 / 3.
     **D2 confirmed.**
   - Air acceleration with wishspeed 127 adds nothing at 250.
   - Cap test.
   - `StepSlideMove(1)`: z += (vz + vz − g·dt)/2 · dt; vz −= g·dt.
4. `GroundTrace` after the move: it misses, so the body is in the air.

At Force 0, `ForceJumpingUp` is false and vz stays 225.

## 3. Frame length for a bot in this build

- **Pmove msec.**
  - One Pmove per usercmd, msec = `cmd.serverTime − ps.commandTime` (`bg_pmove.cpp:8763`).
  - The client makes one usercmd per client frame (`code/client/cl_input.cpp:740-765`), with
    `serverTime = cl.serverTime = cls.realtime + serverTimeDelta − cl_timeNudge` (`code/client/cl_cgame.cpp:1643-1649`).
- **Client frame.**
  - `com_maxfps` 125 → `minMsec = 1000/125 = 8` (integer). A bias term keeps the average at 8 (`common.cpp:1408-1436`).
  - `com_maxfpsMinimized` 50 (20 ms) applies only if SDL reports the window minimized; `com_maxfpsUnfocused` is 0, so
    it is ignored.
  - `timescale` multiplies msec (`common.cpp:1319-1323`): `--sim 8` gives 64 ms Pmoves.
  - `fixedtime N` forces every frame to N ms (`common.cpp:1315-1318`).
- **Jitter.**
  - On each new snapshot (20 per second), `serverTimeDelta` moves +1, or −2 after an extrapolated frame
    (`cl_cgame.cpp:1556-1564`). Bigger gaps get halved (>100) or reset (>300) (`1538-1551`).
  - So at 1x the Pmove msec is 8 most of the time, with about one 9 or 6 per 50 ms, averaging 8.
  - The guest's server clock follows the host's (`code/coop/coop_snapshot.cpp:599-628`), but its usercmds come from
    its own client frames in the same way.
- **Bot inputs.**
  - `Bot_Think` runs once per server frame, in `G_CoopBotFrame` from `G_RunFrame` (`g_main.cpp:1302`,
    `g_coop_bot.cpp:3839-3851`), with `sv_fps` 20, i.e. every 50 ms.
  - `G_Coop_BotUserCmd` (`g_coop_bot.cpp:3599-3615`) copies the stored `cmdForward/Right/Up` and angles into every
    usercmd until the next server frame.
  - So a press lasts at least one server frame (~6 Pmoves). Holds, releases, yaw and air steering change only on
    50 ms boundaries, measured from the press.
  - The press itself lands on the first usercmd after the server frame that set `up = 127`.
  - Moving the executor into `G_Coop_BotUserCmd` (`jumping-model.md` 3f) would make these per-usercmd.
- **Force drains and regen** run on `level_time`, the 50 ms server clock (2.2).

**For the simulator:**

- `FRAME_MS = 8` at 1x; `MAX_FRAMES = ceil(3040 / FRAME_MS)` = 380.
- Evaluate the hold and steer decisions only every 50 ms after the press, the press frame included, and keep them
  in between.
- For `--sim 8`, use 64 ms frames with the same 50 ms decision boundaries. One server frame per Pmove is close
  enough.

## 4. Reference numbers (flat floor, run 250, land at takeoff height)

Apex is the feet's rise above takeoff. Reach is the distance flown at 250.

| Force | Game 8 ms: 1-Pmove tap apex | Game: shortest bot hold (50 ms) apex | sim.py 16 ms: tap apex | Game 8 ms: full hold apex / reach | sim.py 16 ms: full hold apex / reach / impact | Game 8 ms: max reach (hold) | sim.py: max reach (hold) |
|---|---|---|---|---|---|---|---|
| 0 | 31.6 | 31.6 | 31.6 | 31.6 / 142 | 31.6 / 144 / 223 | 142 | 144 |
| 1 | 44.6 | 55.3 | 31.6 | 95.2 / 220 | 98.9 / 232 / 397 | 256 (240 ms) | **312** (416 ms) |
| 2 | 50.4 | 62.4 | 31.6 | 190.5 / 364 | 193.1 / 372 / 550 | 400 (616 ms) | **452** (784 ms) |
| 3 | 59.7 | 73.1 | 31.6 | 383.4 / 612 | 387.4 / 624 / **781** | 646 (1320 ms) | **700** (1504 ms) |

- With 50 ms-quantized holds, the game's maximum reach is 242 / 394 / 642.
- At 16 ms the game model gives full-hold apexes of 92.4 / 190.3 / 381.4. At 64 ms (`--sim 8`) it gives
  86.4 / 178.3 / 371.9.
- The full-hold apex is just under H, never over. The last push frame is cut by the cap when `cur + vz·dt ≥ H`,
  so the apex sits between `H − vz·dt` and `H`.

Apex against hold time (game at 8 ms / sim.py at 16 ms) shows where D3 bites:

| Hold ms | 50 | 100 | 200 | 300 | 400 | 600 | 800 | 1200 |
|---|---|---|---|---|---|---|---|---|
| Force 1 | 55.3 / 54.6 | 65.8 / 65.1 | 86.4 / 85.4 | **95.8 / 105.0** | **95.2 / 124.0** | 95.2 / 98.9 | 95.2 / 98.9 | 95.2 / 98.9 |
| Force 2 | 62.4 / 61.4 | 74.1 / 73.1 | 97.3 / 96.0 | 121.6 / 118.3 | 143.5 / 140.0 | 187.3 / 185.2 | 190.5 / 193.1 | 190.5 / 193.1 |
| Force 3 | 73.1 / 71.7 | 86.3 / 84.8 | 112.5 / 110.8 | 140.2 / 136.2 | 165.3 / 161.1 | 216.1 / 213.5 | 264.9 / 259.9 | 356.7 / 351.1 |

The 1–4 unit gap below the D3 zone comes from frame length: 16 ms against 8 ms.

**Fall limits** (drop below takeoff before damage):

| Force | Game | sim.py at a full hold | sim.py at a tap |
|---|---|---|---|
| 0 | 228 | ~275 | ~275 |
| 1 | 228 | ~207 | ~275 |
| 2 | 292 | ~113 | ~275 |
| 3 | 484 | must land ≥ ~80 **above** takeoff | ~275 |

The sim's limit is `v = 700` at landing, ≈ 306 below the apex.

**Force points.**

- With `fp = 0` at the press, the hold still pushes up to 32. Above that the arc is a plain jump, and vz is cut to
  0 at `cur ≥ H − 32`. Apexes are 64.1 / 64.8 / 65.5 for Force 1 / 2 / 3.
- With `fp = 10`, the apexes are 65.8 / 100.9 / 107.8.

## 5. sim.py against the game: every difference, with the change

Effects are at run 250 unless stated.

| # | sim.py now | Game | Change in sim.py | Effect |
|---|---|---|---|---|
| 1 (D4) | `ok` needs `impact < MAX_IMPACT` (700), with impact = −vz at the landing frame (`teacher_label`, `plan_check`) | Damage iff `zstart − z_land ≥ max(128, H[L]) + 100` (2.9). Speed does not count | Drop `MAX_IMPACT`. `hurt = (zstart − p_z) >= torch.maximum(128, H) + 100`, using the takeoff feet z (`zstart`) and the landing feet z. `ok = landed & ~hurt` | **Largest label change.** Force 3 full holds onto anything lower than takeoff + 80 are wrongly rejected; Force 2 drops of 113–292 too. Force 0 drops of 228–275 are wrongly accepted (12–15 HP) |
| 2 (D3) | No cap after release; `nv` is set only while `held` | For `L ≥ 1`, after the hold block and air accel: if `vz > 0` and `z − zstart + vz·dt ≥ H`, vz = 0, held or not (`bg_pmove.cpp:1811-1830`) | After the hold block: `cap3 = left & ~ground & (lvl > 0) & (v[:,2] > 0) & (p[:,2] - zstart + v[:,2]*dt >= H)`; `v[:,2] = where(cap3, 0, v[:,2])`. The game also does this on the press frame | Max reach −56 / −52 / −54 at Force 1 / 2 / 3. Force 1 holds of 300–400 ms overshoot H by 9–28. Full holds end 1–4 lower |
| 3 (D1) | Air `wish` = direction × run speed s (up to 250); accel 4·dt·250 until 250 along the aim | `wishspeed = sqrt(f² + r²)` in command units (127 at full stick), ×1.35 if `dot(vel, wishdir) < 0`; accel 4·dt·wishspeed (2.7) | Give `simulate` the air command the executor really sends after takeoff, not a velocity: `wl = hypot(f, r)` (127 for full stick, 0 for none). Per frame `wl_eff = wl * where((hv*wdir).sum(1) < 0, 1.35, 1)`, `accs = min(ACC_A*dt*wl_eff, clamp(wl_eff - cur_s, 0))`. Ground runs keep speed = 250·max(\|f\|,\|r\|)/127. Then either the executor keeps the run-up stick in the air (f = 45 for 88.6, f = r = 0 standing), or the sim uses 127 | Steered at 250 (yaw 25/50, turn 150/350): landings move 6–36 (Force 0), 16–73 (Force 1), 34–139 (Force 2), 61–230 (Force 3, 1 s hold); in the game these steers do nothing. Straight at 170–250: no change. Straight at 0 / 90 with full stick in the air: +58 / +20 (Force 0), +102 / +33 (Force 1), +173 / +54 (Force 2), +300 / +91 (Force 3 full hold) more reach than `sim.py` now. `Bot_Think` sends full stick (127) by default |
| 4 (D6) | `FRAME_MS = 16`; hold decided every frame; tap = 1 frame | Pmove ≈ 8 ms; bot inputs change every 50 ms after the press (3) | `FRAME_MS = 8`, `MAX_FRAMES = 380`. Hold mode: `up = t < ceil50(hold_ms)`, at least 50. Height mode: test `p_z < untz` only when `t % 50 < frame_ms`, otherwise keep the last decision. Same for the steer switch (`turn_ms`) | Taps at Force ≥ 1: the sim's apex 31.6 becomes ≥ 55 / 62 / 73; reach +44 / +56 / +72. Height releases up to 50 ms late (≤ ~12 extra rise). Full-hold apex +2.8 at Force 1 from frame length alone |
| 5 (D2) | No push on the press frame (`fh` has `~jump_now`) | Press frame at `L ≥ 1`: vz = 225 + S/10 (2.11) | Drop `~jump_now` from `fh` (`cur` = 0 gives the push), or set `v_z = JUMP_V + S/10` on `jump_now & (lvl > 0)` | ≤ 0.6 at holds ≥ 50 ms. 13–28 only for a one-Pmove tap, which the bot cannot make (row 4) |
| 6 (D7) | Axis-by-axis moves; a blocked horizontal axis stops; no step | `StepSlideMove` (2.8): when blocked and post-slide vz ≤ 0 (or floor within 18 under the start), retry from +18, then trace down 18 | In the horizontal axis loop, when `hit` and `vz_end <= 0`: test the box at `z + 18`. If free, move horizontally there, then drop to `max(top under the box, z + 18 - 18)`. Use the stepped result if it moved horizontally | Arcs whose feet are ≤ 18 below a ledge's lip when they reach it land on top. At descent 300 u/s and 250 horizontal that is up to ~15 units of reach |
| 7 (D5) | Unlimited Force | Hold above 32 needs `fp > 0`; 5 points per 150 ms of level time; regen 10/s when no power is active. At 0: push to 32, then `min(vz, 225)`, then 0 at `cur ≥ H − 32` (2.2, 2.5) | Add `fp0` per row (from the bot's state) and count drains: on frames where `levActive & up & (t_level crosses lastDrain + 150)`, `fp -= 5`. Hold condition `(cur <= 32) | (fp > 0)` | None at full Force (max use 50 at Force 3). Matters for chained jumps and after Speed (50) or Push (15) |
| 8 | Special jumps not modelled | Press with `f < 0`: backflip (half gravity, no air control, −150). `r ≠ 0` at Force ≥ 2 near a wall: wall-run or flip. Re-press in the air: wall-flip (2.5.1) | No sim change. Add an executor rule: the press usercmd has `f >= 0`, `r == 0`, and the facing equals the takeoff yaw; no re-press. Assert it in `CoopJumpLab` | A wrong press wrecks the jump |
| 9 | Hold ends at `t < 1500` in height mode | No time limit; a full bar of 100 lasts ~3 s of held Force jump (5 per 150 ms) | Keep it. A Force 3 full hold needs ~1.35 s | — |
| 10 | Ground probe 0.5 below; `landed` when the z-axis move hits a top | Ground trace 0.25; landing is detected after the move (B9); `vel.z` set to 0 only if `f = r = 0` | None needed (≤ 0.25) | < 0.5 |
| 11 | Collision: per-axis zeroing, epsilon 0.02 | One swept box trace per bump, 1/32 epsilon, velocity clipped (OVERCLIP 1.001), up to 4 bumps | Optional: sweep 3D against boxes (entry time per box), clip v, repeat. Needed anyway for brushes (`jumping-model.md` 5.2) | Corner cases at an edge: up to one frame of vertical motion (≤ vz·dt ≈ 3–6 at 8 ms) |
| 12 | `GRAV = 800` fixed | `g_gravity` from the worldspawn `gravity` key per map | Read it with the level data | 0 on stock maps unless a map sets it |
| 13 | Run speeds 90 / 170 used as is | Ground speed = 250·int(f)/127 for the bot's integer forwardmove | `SPEEDS` → `[0, 88.6, 169.3, 250]` (f = 45, 86, 127), or make f the input | ≤ 1.4 u/s |
| 14 | `cap` band (`32 < cur < H − 32` → min(vz, 225)) | Reached only with `fp == 0` | Keep it behind the `fp == 0` test from row 7 | — |
| 15 | — | Crouch in the air (`u < 0`) lifts the feet 24 at once (B5); not possible while holding jump | Optional new action: after release, crouch to clear a lip by 24 more | New reach, not a mismatch |
| 16 | `zstart` truthiness not modelled | `fjz == 0` or `jz == 0` (origin z exactly 0.0) turns off the cap and the drop rule (2.9) | None in sim (floor z 0 means origin 24). Note it for the C++ port on real maps | Rare |
| 17 | After a hard landing, nothing | `prev_vel.z < -200` sets `pm_time` 250; for 250 ms `SlideMove` keeps the unclipped velocity | None for labels; the run-out after landing can slide along a wall | Post-landing only |

The doc's seven suspected differences come out as follows:

| Doc item | Verdict |
|---|---|
| D1 | Confirmed, with the 1.35 decel term added (row 3) |
| D2 | Confirmed, but small with bot-length holds (row 5) |
| D3 | Confirmed: it applies to every jump of a Force ≥ 1 player and caps the apex at H (row 2) |
| D4 | Confirmed, and it matters more than the doc says: speed plays no part (row 1) |
| D5 | Confirmed, with the drain at 5 per **150** ms (row 7) |
| D6 | Confirmed: 8 ms Pmoves, but 50 ms input steps (row 4) |
| D7 | Confirmed: it applies to any falling body, not only "a lip under 18" on the ground (row 6) |

## 6. What the code cannot settle

The tests run headless, as in `jumping-model.md` 4.1, at 1x, host first and then the guest. Each one needs
`bot_pitGuard 0`: `Bot_LandsInPit` cancels jumps and pulls back in the air (`g_coop_bot.cpp:3523-3566`).

| # | Question | Smallest test that decides it |
|---|---|---|
| Q1 | The real Pmove msec pattern on host and guest. Is the hidden window ever "minimized", which would give 20 ms? | `cl_showTimeDelta 1` and a per-usercmd log (`bot_jumpTrace`, `jumping-model.md` 4.1: `commandTime msec`). Stand for 5 s, then histogram msec. Repeat with `fixedtime 8`, the calibration lever that makes every Pmove exactly 8. `fixedtime` is a cheat cvar and works **host-only** (`GUEST=0`): the guest's server clock follows the host's real-time snapshots (`coop_snapshot.cpp:599-628`), so a fixed guest client clock drifts and gets clamped (`g_active.cpp:2352-2359`) |
| Q2 | Is `cg.renderingThirdPerson` true for the bot headless, with saber and with guns? It decides whether special jumps (2.5.1) can fire | Force 2, standing, `bot_straight` with a press while `forwardmove = −127` (back away). Backflip if horizontal speed = 150 and the flight time is about √2 longer (half gravity). Or log `cg.renderingThirdPerson` once |
| Q3 | D2 measured directly | Host-only, `fixedtime 50` (one Pmove per server frame, so the bot can tap for one Pmove). Force 1 tap: apex 44.5 with the push, 31.5 without. The existing STRACE per server frame is enough |
| Q4 | D3 and the hold curve | Force 1, standing, holds 200 / 250 / 300 / 400 ms: the apex must stay ≤ 96 (sim says 105 / 124). Then Force 2 holds 50–800 ms in 50 ms steps against the 8 ms game column of section 4 |
| Q5 | The fall rule per Force level | Drops of 220 / 236 / 284 / 300 / 476 / 492 at Force 0–3, a standing jump off a ledge. Health before and after. The rule predicts damage exactly from 228 / 228 / 292 / 484. Also a Force 3 full hold landing at takeoff height: no damage |
| Q6 | D1 air control | Run 250, takeoff yaw +50°, steer toward the aim from 150 ms with the bot's full-stick command. The game predicts the same landing as with no steer; the current sim lands ~36 (Force 0) to 230 (Force 3) further along |
| Q7 | Step-up in the air | Force 0 run jump at a 40-high ledge placed so the feet meet the face 10 below the lip on the way down. It lands on top. A copy at 20 below falls back |
| Q8 | Where the press lands within the server frame, and whether the bot's yaw is exactly the takeoff yaw on the press usercmd | The per-usercmd trace from Q1, during a `bot_straight … jump`: the offset of the press `commandTime` from `level.time`, and `f`, `r`, `yaw` on that usercmd |
| Q9 | Force level and `forcePower` the bot really has at the press (co-op may change the guest's: Jan none, Luke copies Kyle, `coop_lukeForceBonus`) | Log `forcePowerLevel[FP_LEVITATION]` and `forcePower` in the same trace line |
| Q10 | `g_gravity` and `g_speed` per map | Print both cvars after each map load (`g_speed` is a cheat cvar, and maps set gravity) |
