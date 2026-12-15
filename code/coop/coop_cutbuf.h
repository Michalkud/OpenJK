#pragma once
#define COOP_CUTBUF_MAX_EXTRA_MS	1000		// a frame or a command is held at most the delay + this (real ms)
#define COOP_CUTBUF_MAX_DELAY_MS	500			// coop_cutsceneDelay above this would outrun the 32-frame ring
#define COOP_CUTBUF_MAX_BRIDGE		150.0f		// units: farther between two frames is a jump, not a walk
// coop: timing of the guest's cutscene buffer (docs/superpowers/specs/2026-12-13-cutscene-buffer-design.md).
// Pure module: no engine headers (unit tested), compiled into the engine.
//
// During a cutscene the guest shows the host's world D real milliseconds behind the host: its clock is steered
// to host time - hold, each snapshot frame is applied when the clock reaches the frame's host time, and every
// command the host stamped with its time ("@<time> <command>") runs when the clock reaches the stamp.

// D real ms as host-clock ms: a scripted slow-mo runs the host's clock at hostRate (clamped to 0.05..1)
int			CoopCutBuf_HoldHostMs( int delayRealMs, double hostRate );

// the server frame while the shared clock runs at rate (< 1: a slow-mo, Force Speed or scripted): frameMs * rate, so the
// frames, and with them the snapshots both machines send, keep coming at the normal real-time pace instead of one per
// frameMs of game time (200 ms apart at 0.25x). Never below COOP_CUTBUF_MIN_FRAME_MS, unchanged for rate >= 1 (a skip's fast-forward)
#define COOP_CUTBUF_MIN_FRAME_MS	10
int			CoopCutBuf_FrameMs( int frameMs, double rate );

// "@<hostTime> <cmd>" into out; its length, or -1 when it does not fit
int			CoopCutBuf_Stamp( const char *cmd, int hostTime, char *out, int outSize );

// the command past its stamp, *hostTime the stamp; an unstamped s comes back as it is, *hostTime -1
const char	*CoopCutBuf_Unstamp( const char *s, int *hostTime );

// may a command with this stamp (-1: none) run now? Outside the buffer always; a command held as long as
// maxHoldRealMs runs anyway, so the queue never waits for ever
bool		CoopCutBuf_CommandDue( int stamp, int guestTime, bool buffered, int heldRealMs, int maxHoldRealMs );

// coop_cutsceneDelay as used: 0..COOP_CUTBUF_MAX_DELAY_MS
int			CoopCutBuf_ClampDelay( int delayRealMs );

// may a lost frame be bridged for an actor going from -> to? Not when the script teleported it (its
// EF_TELEPORT_BIT flipped) or it jumped farther than COOP_CUTBUF_MAX_BRIDGE: it would slide across the room
bool		CoopCutBuf_CanBridge( const float *from, const float *to, bool teleported );

// times ascending: the index of the latest one <= guestTime, -1 when none is due yet
int			CoopCutBuf_PickFrame( const int *times, int count, int guestTime );

// a missing frame: guestTime is a frame or more past the applied frame (the next one is overdue) while the
// next frame we have is still ahead. The fraction of the way from the applied frame to the next, else -1
float		CoopCutBuf_GapFraction( int appliedTime, int nextTime, int guestTime, int frameMs );
