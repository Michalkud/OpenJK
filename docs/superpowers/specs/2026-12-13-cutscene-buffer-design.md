# Cutscene playback buffer on the guest (issue #12 follow-up)

## Intent

Over a bad link (lag, jitter, packet loss) a cutscene on the guest should still look smooth, and each
voice line should start together with the animation it belongs to, even if the guest's whole cutscene
runs a little behind the host's. The user asked for this after watching host and guest side by side with
`coop_simLatency 150` / `coop_simLoss 5`, and chose: **only during cutscenes**. Gameplay latency outside
cutscenes must not change.

## How it works today (JK2 SP, xhn11 co-op, branch fix-lipsync)

- Host -> guest snapshots: `code/coop/coop_snapshot.cpp`. A packet goes about every 33 ms
  (`COOP_PACKET_INTERVAL_MS`). Each blob is a delta against the last frame the guest acked, and carries the
  host's `serverTime` and `flags` (`code/coop/coop_snap.h`). The guest keeps only the newest undecoded blob
  (`rxPending`). `CoopSnapshot_Frame` (run from `Coop_SessionFrame` in `Coop_Frame`) decodes it into
  `rxRing` (32 frames), applies the difference from the last applied frame (`CoopSnap_Diff` ->
  `ge->Coop_ApplyEntity`), acks it, and steers the guest's clock to the host's time
  (`guestOffset` / `guestRate`, smoothed).
- A lost snapshot is not resent. The next one is decoded against the acked base, so state is never
  corrupted, but replicas stand still for one interval and then jump.
- Reliable commands (`code/coop/coop_reliable.*`): resent in every packet until acked, executed in order
  by `Coop_RunInbound` (before `Coop_SessionFrame`) as soon as they arrive. They include the game's
  commands (`"g ..."`: `cam ...` camera calls, the new `voice` lines, `kset`...) and forwarded server
  commands (subtitles `ct`/`cts`, `cp`). One lost packet delays every later reliable command.
- The camera runs on the guest from the forwarded `cam` calls (timings relative to the guest's
  `cg.time`); cutscene actors come from snapshots; the host's `in_camera` decides that a cutscene runs.

So under loss: actors freeze and jump; a voice line, a subtitle or a camera call can start before or after
the snapshot that shows the matching moment.

## Goals

1. During a cutscene the guest shows the host's world at a fixed delay D behind the host's clock
   (default 100 ms, cvar `coop_cutsceneDelay`, 0 = today's behaviour).
2. Snapshots that arrive within D are applied at their own host time, in order. A missing frame is filled
   by interpolating moving entities between its neighbours, so actors move evenly instead of freeze+jump.
3. Every host reliable command (camera, voice, subtitles, everything) is executed when the guest's shown
   world reaches the host time at which it was sent. Voice, subtitles, camera and animation therefore
   stay in step with each other.
4. Outside cutscenes nothing changes: snapshots and commands are applied on arrival as now.

## Non-goals / anti-goals

- Not running the cutscene script on the guest (decided earlier: duplicate side effects, drift).
- No buffering in gameplay; no change to the guest -> host direction.
- Anti-goal: a cutscene that stalls or desyncs permanently on the guest because something waits for a
  frame or command that never comes. The buffer must always drain (fall back to "apply on arrival" when
  a frame is older than the ring or the link stalls).
- Anti-goal: anything that changes plain single player.

## Approaches considered

1. **Run the cutscene script on the guest** - rejected by the user's earlier decision (side effects twice,
   waits finish at different times, snap at the end).
2. **Stamp only the voice lines** - cheap, but camera and subtitles still run on arrival and actors still
   freeze and jump; does not meet goals 2 and 3.
3. **Delay the shown world and all host commands by D during cutscenes (chosen)** - one host clock for
   everything the guest shows; the ring already keeps 32 decoded frames, so frames can be held and
   neighbours are there to interpolate.

## Design (decided)

- **Cutscene flag in the frame:** the host marks frames built while `in_camera` with a new frame flag
  (`COOP_SNAPF_CUTSCENE`, in `flags`). The engine learns `in_camera` from the game without a game API
  change (my call: the game sets a cvar, e.g. `coop_inCutscene`, when it changes; the builder may choose a
  cleaner existing channel if there is one).
- **Host time on reliable commands:** each reliable command the host queues carries the host's `sv.time`
  (my call: a prefix the receiver strips before tokenizing, e.g. `@<time> `; only host -> guest, only while
  the host is in a cutscene, so other traffic is unchanged). COOP_PROTOCOL stays 12 (same branch, not yet
  released; the voice + look changes already bumped it).
- **Guest, buffered mode:** on while the newest received frame has the cutscene flag, or a stamped
  command has arrived (a stamp means the host is in a cutscene, so a camera call that outruns the first
  flagged frame still starts the buffer), and `coop_cutsceneDelay > 0`.
  - **The guest's whole clock runs D behind (my call, after the builder check).** In buffered mode the
    guest clock is steered to host time - D (`guestOffset` in `coop_snapshot.cpp`), instead of following
    the newest frame. Frames carry absolute host times that the guest reads against its own clock
    (mover and prop trajectories `trTime`, ROFFs, the mover-follow shift, animation restarts by
    `commandTime`); only a clock that is itself D behind keeps movers, props, camera, voice and actors
    on one timeline. "Shown time" below is simply the guest clock.
  - **D is real milliseconds (my call).** In a scripted slow-mo the host clock runs slower; the target
    is host time - D x (host clock rate), so the buffer always holds about D of real time (3 packets at
    100 ms) and never outgrows the 32-frame ring.
  - Received blobs are decoded into the ring and acked on arrival (acking does not wait for the delay).
  - Frames are applied in order when the guest clock reaches their `serverTime`. If the frame for the
    current time is missing but a later one is in the ring, client entities' positions/angles are
    interpolated between the last applied frame and that later frame (no events, no animation restarts
    from the synthetic step).
  - **Commands stay strictly in order (my call).** The inbound queue remains FIFO: a held stamped command
    holds everything behind it, stamped or not, so nothing overtakes. Only the game's commands (`g ...`)
    and forwarded server commands (`svcmd ...`) are stamped; session commands (`coop_map`, `loading`...)
    carry no stamp and run as soon as they reach the front.
  - A stamped command runs when the guest clock >= its stamp. Outside buffered mode the guest clock is
    at the newest frame, so stamps are already due and commands run on arrival as today.
  - Entering: the clock steps back D at the camera cut (the guest's world holds still for D once).
    Leaving (newest frame without the flag and no stamp for a while, the cvar set to 0, link trouble,
    or a held frame falling out of the ring): the clock returns to following the newest frame, the
    newest frame is applied and every held command runs at once.
- The voice command from the previous commit needs no stamp of its own.

## Constraints

- Mac (clang) and Windows (mingw) builds; both players run the same build (protocol 12).
- Pure logic (when to apply which frame, the interpolation fraction, whether a stamped command is due)
  goes in a pure module with unit tests in `tests/coop` like the other `code/coop` modules.
- Game tests are headless (`tools/xhn11/loopback-test.sh`), guest side checked too, tests at the end.

## Verification

- Unit tests for the pure scheduling module.
- Headless pair on kejim_post with `coop_simLatency 150` and `coop_simLoss 5`, with and without
  `coop_cutsceneDelay`: log per voice line the guest's shown time when it starts versus the host time of
  the line; log applied-frame intervals for the cutscene actors (gaps/jumps). Expect, with the buffer:
  lines start within one frame of their host time; no freeze+jump for single lost frames.
- Same pair without simulated lag: cutscene identical to now apart from the delay; gameplay after the
  cutscene not delayed.
- The user watches the two windows with simulated lag.

## Left to the builder

- Exact names, the cvar used to pass `in_camera`, the stamp format, where the pure module lives.
- Which entity fields are interpolated (at least origin and angles of entities with a client and of
  movers in the frame); everything else comes from the earlier frame.
