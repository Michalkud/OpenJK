#include "coop_revive.h"

coopReviveWait_t CoopRevive_NoSpot( int noSpotMs, int partnerInDanger, int ontoHold ) {
	if ( noSpotMs < COOP_REVIVE_NO_SPOT_MS ) {
		return COOP_REVIVE_WAIT_SPOT;
	}
	if ( !partnerInDanger && !ontoHold ) {
		return COOP_REVIVE_NOW;
	}
	if ( noSpotMs >= COOP_REVIVE_WAIT_MAX_MS ) {
		return COOP_REVIVE_WAITED_ENOUGH;
	}
	return ontoHold ? COOP_REVIVE_WAIT_ONTO : COOP_REVIVE_WAIT_DANGER;
}

int CoopRevive_NearCrusher( const float spot[3], const float org[3], float bottom, float top ) {
	const float dx = spot[0] - org[0], dy = spot[1] - org[1];
	return dx * dx + dy * dy < COOP_CRUSHER_RADIUS * COOP_CRUSHER_RADIUS && spot[2] > bottom - COOP_CRUSHER_BELOW && spot[2] < top;
}

int CoopRevive_CrusherAwake( int now, int awakeAt ) {
	return awakeAt > 0 && awakeAt <= now && now - awakeAt < COOP_CRUSHER_AWAKE_MS;	// a load moves time back
}
