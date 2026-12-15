#pragma once
// The guest's copy of a mover the host runs (design 4, 01a29004): it runs the host's moves by itself and takes the
// host's trajectory only when a new move starts, so a host mover blocked a moment (its start time pushed on a
// frame) does not jerk the guest's. A host mover held up for long (kejim_base's cell elevator stopped on Kyle's head
// for 40 s) must hold the guest's too: else the guest's ran on to its end, 65 units from the host's, until the next
// move. Pure module: no engine headers (unit tested), compiled into the JK2 game DLL.

#define COOP_MOVER_SHIFT_MS		250		// the host's start of the same move this much later or earlier than ours:
										// a block we missed (no blocked flag in the snapshots we applied), take it

typedef enum {
	COOP_MOVER_KEEP_LOCAL,		// ours runs on
	COOP_MOVER_TAKE_HOST		// the host's trajectory, with its start time
} coopMoverFollow_t;

typedef struct {
	int		sameMove;			// type, duration, base and delta equal: at most the start time differs
	int		shiftMs;			// the host's trTime minus ours (a blocked host mover pushes its start on)
	int		hostMoving;			// the host's trajectory is not TR_STATIONARY
	int		hostBlocked;		// EF_BLOCKED_MOVER in the host's state: its mover stood still in its last frame
	int		localBlocked;		// it was so in the state before too: ours is held already
	int		endsAtHostRest;		// the host's is at rest where ours (a LINEAR_STOP / NONLINEAR_STOP move) ends by itself
} coopMoverFollowIn_t;

coopMoverFollow_t CoopMover_Follow( const coopMoverFollowIn_t *in );

#define COOP_MOVER_HOLD_MAX_MS	100		// a held mover's start moves on with our clock, but not over a jump of it: the
										// start would lie in the future and the lift at the start of its move
int CoopMover_HoldPush( int frameMs );	// how far to push the start of a held move in a frame of ours

// A host door closing on the guest's player (issue #29). The host never sees the guest's body in a door's way (a
// mover pushes only what its machine runs), so it closed on through him. The guest, who knows, tells the host
// ("mblock <ent>", as SP's Blocked_Door would run) and holds its copy of the door meanwhile instead of running it
// into him. It holds for this long, and sends again no sooner (the push is tried again then, and hurts him again
// only then), unless the host's move changed in between (the door reversed).
#define COOP_MOVER_BLOCK_HOLD_MS	300
// The host acts on a report no sooner after the last one it acted on: the guest's resends and its delayed copy
// of the door would otherwise make the door flip back and forth.
#define COOP_MOVER_BLOCK_GAP_MS		1000
// 1: a copy held at heldAt (<= 0: never) is still held. A clock gone back (a new level) ends it.
int CoopMover_BlockHeld( int now, int heldAt, int sameMove );
// 1: the host may act on a report now (lastActed <= 0: none yet)
int CoopMover_BlockMayAct( int now, int lastActed );

// Our player inside a host mover that is no longer to be got out of upwards (a lift that came down onto him, one that
// rose into him as he stepped on at its edge): the places beside it where his box stands clear of it, the nearest
// first. out[i] = x, y of the player's origin; the z stays. Returns the number of candidates (4: -x, +x, -y, +y).
int CoopMover_SideExits( const float *org, const float *pmins, const float *pmaxs,
						const float *absmin, const float *absmax, float out[4][2] );

// A rotator's arm swinging into our player (issue #25: cairn_reactor's func_rotating, dmg 1000, crushed the host and
// left the guest inside it). The guest's copy withholds the crush when its push ran into the mover itself (our player
// inside it already, e.g. after a time jump), but an arm that sweeps a few degrees a frame into him is exactly that.
// Only a sudden jump of its angle (a snapshot, a clock jump) is not a sweep.
#define COOP_MOVER_SWEEP_MAX_DEG	30.0f
// 1: amove (degrees this frame, pitch yaw roll) is a rotation step of a moving rotator
int CoopMover_SweepIsStep( const float *amove );
