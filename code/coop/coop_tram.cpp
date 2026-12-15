#include "coop_tram.h"

#include <string.h>

#define COOP_TRAM_MAP			"cairn_reactor"
#define COOP_TRAM_RAIL_Z		110.0f		// the tram below this: it left its rails

// the hall the tram runs through (its start, the rails, the end of the rails) and the pit under the broken track
static const float coopTramHall[2][3] = { { 300, 1000, -2100 }, { 1900, 3000, 330 } };
static const float coopTramPit[2][3] = { { 1400, 3000, -2100 }, { 1900, 4400, 0 } };

static int CoopTram_IsMap( const char *map ) {		// the level name, any case
	const char *want = COOP_TRAM_MAP;
	if ( !map ) {
		return 0;
	}
	for ( ; *want; want++, map++ ) {
		const char c = ( *map >= 'A' && *map <= 'Z' ) ? (char)( *map + 'a' - 'A' ) : *map;
		if ( c != *want ) {
			return 0;
		}
	}
	return !*map;
}

static int CoopTram_In( const float org[3], const float box[2][3] ) {
	for ( int i = 0; i < 3; i++ ) {
		if ( org[i] < box[0][i] || org[i] > box[1][i] ) {
			return 0;
		}
	}
	return 1;
}

int CoopTram_Crashed( int tramFound, const float tramOrg[3] ) {
	return !tramFound || tramOrg[2] < COOP_TRAM_RAIL_Z;
}

int CoopTram_OnStartSide( const float org[3] ) {
	return CoopTram_In( org, coopTramHall ) || CoopTram_In( org, coopTramPit );
}

int CoopTram_Stuck( const char *map, int tramFound, const float tramOrg[3], int anyDead, int numLiving, const float living[][3] ) {
	if ( !CoopTram_IsMap( map ) || !anyDead || numLiving <= 0 || !CoopTram_Crashed( tramFound, tramOrg ) ) {
		return 0;
	}
	for ( int i = 0; i < numLiving; i++ ) {
		if ( !CoopTram_OnStartSide( living[i] ) ) {
			return 0;
		}
	}
	return 1;
}
