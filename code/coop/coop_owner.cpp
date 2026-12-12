#include "coop_owner.h"

int CoopOwner_Decide( const coopOwnerInput_t *in ) {
	int want;
	const int driven = in->driven && ( in->forcedPlayer == 0 || in->forcedPlayer == 1 );
	if ( in->pullAll || in->scripted || in->dead ) {
		want = 1;	// the host keeps scripts and deaths (death scripts, mission counters)
	} else if ( driven ) {
		want = in->forcedPlayer == 1 ? 2 : 1;	// it runs on its driver's usercmd, an ally too (doom_comm's droids)
	} else if ( in->ally ) {
		want = 1;	// the host keeps allies
	} else if ( in->forcedPlayer == 0 || in->forcedPlayer == 1 ) {
		want = in->forcedPlayer == 1 ? 2 : 1;
	} else if ( in->enemyPlayer == 1 ) {
		want = 2;
	} else {
		want = 1;	// the host's player, no player or no enemy at all
	}
	if ( want == in->currentOwner ) {
		return want;
	}
	if ( in->pullAll || in->scripted || in->dead ) {
		return want;	// these do not wait
	}
	if ( driven ) {	// to its driver after a short hold: a script that pulls it again and again does not bounce it each frame
		return in->now - in->lastTransferTime < COOP_OWNER_DRIVE_HOLD_MS ? in->currentOwner : want;
	}
	if ( in->inAttack || in->now - in->lastTransferTime < COOP_OWNER_HYSTERESIS_MS ) {
		return in->currentOwner;
	}
	return want;
}
