#include "coop_portal.h"

#include <string.h>

typedef struct {
	int		known;			// span is an actual pair
	int		span[2];		// the first two areas it touched at once on this map
	int		opened;			// opens the engine did for it and no close undid
	int		pair[2];		// between these areas (opened > 0)
} coopPortalEnt_t;

static coopPortalEnt_t	portal_ents[COOP_PORTAL_ENTS];

void CoopPortal_Reset( void ) {
	memset( portal_ents, 0, sizeof( portal_ents ) );
}

void CoopPortal_Linked( int ent, int area, int area2 ) {
	if ( ent < 0 || ent >= COOP_PORTAL_ENTS || area < 0 || area2 < 0 ) {
		return;
	}
	coopPortalEnt_t *p = &portal_ents[ent];
	if ( p->known ) {
		return;				// a door's recess may lie between two other areas
	}
	p->known = 1;
	p->span[0] = area;
	p->span[1] = area2;
}

int CoopPortal_Adjust( int ent, int area, int area2, int open, int pair[2] ) {
	if ( ent < 0 || ent >= COOP_PORTAL_ENTS ) {
		return 0;
	}
	coopPortalEnt_t *p = &portal_ents[ent];
	CoopPortal_Linked( ent, area, area2 );
	if ( open ) {
		if ( !p->opened ) {
			if ( !p->known ) {
				return 0;		// never stood between two areas: it has no portal
			}
			p->pair[0] = p->span[0];
			p->pair[1] = p->span[1];
		}
		p->opened++;
	} else {
		if ( !p->opened ) {
			return 0;			// the engine never opened it
		}
		p->opened--;
	}
	pair[0] = p->pair[0];
	pair[1] = p->pair[1];
	return 1;
}
