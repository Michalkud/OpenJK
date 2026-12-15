#include "coop_mover.h"

coopMoverFollow_t CoopMover_Follow( const coopMoverFollowIn_t *in ) {
	if ( in->sameMove ) {
		if ( !in->hostMoving ) {
			return COOP_MOVER_KEEP_LOCAL;	// both at rest in the same place
		}
		const int shift = in->shiftMs < 0 ? -in->shiftMs : in->shiftMs;
		if ( in->hostBlocked && !in->localBlocked ) {
			return COOP_MOVER_TAKE_HOST;	// the host's waits where it is blocked: ours waits with it
		}
		return shift > COOP_MOVER_SHIFT_MS ? COOP_MOVER_TAKE_HOST : COOP_MOVER_KEEP_LOCAL;
	}
	if ( !in->hostMoving && in->endsAtHostRest ) {
		return COOP_MOVER_KEEP_LOCAL;		// the host's arrived a little before our clock: ours gets there itself
	}
	return COOP_MOVER_TAKE_HOST;			// a new move
}

int CoopMover_HoldPush( int frameMs ) {
	return frameMs > COOP_MOVER_HOLD_MAX_MS ? COOP_MOVER_HOLD_MAX_MS : frameMs;
}

int CoopMover_BlockHeld( int now, int heldAt, int sameMove ) {
	return heldAt > 0 && sameMove && now >= heldAt && now - heldAt < COOP_MOVER_BLOCK_HOLD_MS;
}

int CoopMover_BlockMayAct( int now, int lastActed ) {
	return lastActed <= 0 || now < lastActed || now - lastActed >= COOP_MOVER_BLOCK_GAP_MS;
}
