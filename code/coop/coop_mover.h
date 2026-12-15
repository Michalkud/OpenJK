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

// Our player inside a host mover that is no longer to be got out of upwards (a lift that came down onto him, one that
// rose into him as he stepped on at its edge): the places beside it where his box stands clear of it, the nearest
// first. out[i] = x, y of the player's origin; the z stays. Returns the number of candidates (4: -x, +x, -y, +y).
int CoopMover_SideExits( const float *org, const float *pmins, const float *pmaxs,
						const float *absmin, const float *absmax, float out[4][2] );
