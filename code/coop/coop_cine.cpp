// coop: video cutscenes of two players (coop_cine.h, issue #33)
#include "coop_cine.h"

#include <cstring>

int CoopCineStill_Step( coopCineStill_t *s, const coopCineStillIn_t *in ) {
	if ( !in->local && !in->peer ) {
		memset( s, 0, sizeof( *s ) );
		return 0;
	}
	if ( !s->active && !s->timedOut ) {
		s->active = 1;
		s->since = in->now;
	}
	if ( s->active && in->maxMs > 0 && in->now - s->since >= in->maxMs ) {
		s->active = 0;
		s->timedOut = 1;
	}
	return s->active;
}

void CoopCineHold_Arm( coopCineHold_t *h, int now, int maxMs ) {
	memset( h, 0, sizeof( *h ) );
	if ( maxMs > 0 ) {
		h->armed = 1;
		h->since = now;
	}
}

// the hold is over for this map: a guest that is in, a link that went down, or the time
static void CoopCineHold_Check( coopCineHold_t *h, const coopCineHoldIn_t *in ) {
	if ( !h->armed ) {
		return;
	}
	if ( !in->linked || in->guestIn || in->maxMs <= 0 ) {
		h->armed = 0;
	} else if ( in->now - h->since >= in->maxMs ) {
		h->armed = 0;
		h->timedOut = 1;
	}
}

int CoopCineHold_Step( coopCineHold_t *h, const coopCineHoldIn_t *in ) {
	CoopCineHold_Check( h, in );
	return h->armed && in->localReady && in->trigger;
}

int CoopCineHold_Waiting( const coopCineHold_t *h, const coopCineHoldIn_t *in ) {
	coopCineHold_t copy = *h;
	CoopCineHold_Check( &copy, in );
	return copy.armed;
}

int CoopCineHold_TakeTimeout( coopCineHold_t *h ) {
	const int t = h->timedOut;
	h->timedOut = 0;
	return t;
}

const char *CoopCine_SkipperText( int peerWatching ) {
	return peerWatching ? "Preskoceno - partner jeste sleduje cutscenu" : NULL;
}

const char *CoopCine_WatcherText( int localWatching ) {
	return localWatching ? "Partner preskocil cutscenu" : NULL;
}

const char *CoopCine_WaitText( void ) {
	return "Partner sleduje cutscenu - hra ceka";
}

const char *CoopCine_HoldText( void ) {
	return "Ceka se na partnera - cutscena zacne, az budete oba ve hre";
}

const char *CoopCine_HoldTimeoutText( void ) {
	return "Partner se nenacetl - hra pokracuje bez nej";
}
