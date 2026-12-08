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
