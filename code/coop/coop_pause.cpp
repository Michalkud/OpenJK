// coop: the game stands still for both players while either has the menu open (coop_pause.h)
#include "coop_pause.h"

#include <cstring>

int CoopPause_Step( coopPause_t *s, const coopPauseIn_t *in ) {
	const int want = ( in->localMenu || in->partnerMenu ) && !in->loading;
	if ( !want ) {
		memset( s, 0, sizeof( *s ) );
		return 0;
	}
	if ( !s->active && !s->timedOut ) {
		s->active = 1;
		s->since = in->now;
	}
	if ( s->active && ( in->resume || ( in->maxMs > 0 && in->now - s->since >= in->maxMs ) ) ) {
		s->active = 0;
		s->timedOut = 1;
	}
	return s->active;
}

int CoopPause_MenuOpen( int clPaused, int uiCatcher, int dataPad, int cinematic ) {
	return clPaused && uiCatcher && !dataPad && !cinematic;
}

const char *CoopPause_PartnerText( void ) {
	return "Partner je v menu - hra je pozastavena";
}

const char *CoopPause_EndedText( void ) {
	return "Pauza vyprsela - hra pokracuje";
}
