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

int CoopMover_SideExits( const float *org, const float *pmins, const float *pmaxs,
						const float *absmin, const float *absmax, float out[4][2] ) {
	// a spot per side: the player's box a unit clear of the mover's bounds (which linking has padded by 1 already)
	float	spot[4][2], dist[4];
	spot[0][0] = absmin[0] - pmaxs[0] - 1;	spot[0][1] = org[1];	// -x
	spot[1][0] = absmax[0] - pmins[0] + 1;	spot[1][1] = org[1];	// +x
	spot[2][0] = org[0];	spot[2][1] = absmin[1] - pmaxs[1] - 1;	// -y
	spot[3][0] = org[0];	spot[3][1] = absmax[1] - pmins[1] + 1;	// +y
	for ( int i = 0; i < 4; i++ ) {
		const float dx = spot[i][0] - org[0], dy = spot[i][1] - org[1];
		dist[i] = dx * dx + dy * dy;
	}
	int order[4] = { 0, 1, 2, 3 };
	for ( int i = 1; i < 4; i++ ) {		// insertion sort, stable: the ties keep the -x, +x, -y, +y order
		const int o = order[i];
		int j = i;
		for ( ; j > 0 && dist[order[j - 1]] > dist[o]; j-- ) {
			order[j] = order[j - 1];
		}
		order[j] = o;
	}
	for ( int i = 0; i < 4; i++ ) {
		out[i][0] = spot[order[i]][0];
		out[i][1] = spot[order[i]][1];
	}
	return 4;
}

int CoopMover_SweepIsStep( const float *amove ) {
	int moving = 0;
	for ( int i = 0; i < 3; i++ ) {
		const float a = amove[i] < 0 ? -amove[i] : amove[i];
		if ( a > COOP_MOVER_SWEEP_MAX_DEG ) {
			return 0;
		}
		moving |= a > 0;
	}
	return moving;
}
