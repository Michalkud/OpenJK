#include "coop_door.h"
#include <math.h>

coopDoorVerdict_t CoopDoor_Verdict( const coopDoorInput_t *in ) {
	if ( in->moverState == 2 || in->moverState == 3 ) {
		return COOP_DOOR_MOVING;
	}
	const int atPos1 = in->moverState == 0;
	if ( in->startOpen ? atPos1 : !atPos1 ) {
		return COOP_DOOR_OPEN;
	}
	if ( in->svFlags & COOP_SVF_INACTIVE ) {
		return COOP_DOOR_INACTIVE;
	}
	if ( in->spawnflags & COOP_MOVER_LOCKED ) {
		return COOP_DOOR_LOCKED;
	}
	if ( ( in->spawnflags & COOP_MOVER_GOODIE ) && !in->hasGoodieKey ) {
		return COOP_DOOR_NEED_KEY;
	}
	if ( in->hasTouchTrigger ) {
		return COOP_DOOR_APPROACH;
	}
	if ( in->spawnflags & COOP_MOVER_PLAYER_USE ) {
		return COOP_DOOR_USE;
	}
	if ( in->health > 0 ) {
		return COOP_DOOR_SHOOT;
	}
	if ( ( in->spawnflags & COOP_MOVER_FORCE_ACTIVATE ) && in->canForcePush ) {
		return COOP_DOOR_FORCE;
	}
	return in->hasSwitch ? COOP_DOOR_SWITCH : COOP_DOOR_FIRED_ONLY;
}

int CoopDoor_Passable( coopDoorVerdict_t v ) {
	switch ( v ) {
	case COOP_DOOR_OPEN: case COOP_DOOR_MOVING: case COOP_DOOR_APPROACH:
	case COOP_DOOR_USE: case COOP_DOOR_SHOOT: case COOP_DOOR_FORCE: case COOP_DOOR_SWITCH:
		return 1;
	default:
		return 0;
	}
}

const char *CoopDoor_Words( coopDoorVerdict_t v ) {
	switch ( v ) {
	case COOP_DOOR_OPEN:		return "open";
	case COOP_DOOR_MOVING:		return "moving";
	case COOP_DOOR_APPROACH:	return "closed: opens when you walk up";
	case COOP_DOOR_USE:			return "closed: opens with the use key";
	case COOP_DOOR_SHOOT:		return "closed: opens when shot";
	case COOP_DOOR_FORCE:		return "closed: opens with Force push or pull";
	case COOP_DOOR_NEED_KEY:	return "locked: needs a key";
	case COOP_DOOR_LOCKED:		return "locked: something else unlocks it";
	case COOP_DOOR_INACTIVE:	return "switched off: a script turns it on";
	case COOP_DOOR_FIRED_ONLY:	return "closed: a switch, trigger or script elsewhere opens it";
	case COOP_DOOR_SWITCH:		return "closed: a use switch by it opens it (the bot presses it)";
	}
	return "unknown";
}

int CoopDoor_WalkInTrigger( int triggerSpawnflags, int triggerInactive, float gap ) {
	if ( triggerInactive || ( triggerSpawnflags & ( 4 | 8 | 16 ) ) ) {
		return 0;			// a use switch, fires only on attack, only for NPCs, or switched off
	}
	return gap <= COOP_DOOR_TRIGGER_REACH;
}

int CoopDoor_SwitchUsable( int spawnflags, int inactive ) {
	return !inactive && ( spawnflags & 4 ) && !( spawnflags & ( 8 | 16 ) );
}

float CoopDoor_BoxGap( const float aMins[3], const float aMaxs[3], const float bMins[3], const float bMaxs[3] ) {
	float sq = 0;
	for ( int k = 0; k < 3; k++ ) {
		const float d = aMins[k] > bMaxs[k] ? aMins[k] - bMaxs[k] : bMins[k] > aMaxs[k] ? bMins[k] - aMaxs[k] : 0;
		sq += d * d;
	}
	return (float)sqrt( sq );
}

int CoopDoor_RankSwitches( const float doorMins[3], const float doorMaxs[3], const coopDoorSwitch_t *s, int n, int *order ) {
	int m = 0;
	for ( int i = 0; i < n; i++ ) {
		if ( !CoopDoor_SwitchUsable( s[i].spawnflags, s[i].inactive ) ) {
			continue;
		}
		const float gap = CoopDoor_BoxGap( s[i].mins, s[i].maxs, doorMins, doorMaxs );
		if ( gap > COOP_DOOR_SWITCH_REACH ) {
			continue;
		}
		if ( s[i].mins[2] >= doorMins[2] + 64 + COOP_DOOR_SWITCH_CLIMB || s[i].maxs[2] <= doorMins[2] - COOP_DOOR_SWITCH_CLIMB ) {
			continue;			// not where a player on the door's floor stands (artus_detention t4's is a floor up)
		}
		// insertion after every one nearer, or as near and direct (or as near and relayed, as this one is)
		int at = m;
		while ( at > 0 ) {
			const int o = order[at - 1];
			const float og = CoopDoor_BoxGap( s[o].mins, s[o].maxs, doorMins, doorMaxs );
			if ( og < gap || ( og == gap && ( !s[o].viaRelay || s[i].viaRelay ) ) ) {
				break;
			}
			order[at] = o;
			at--;
		}
		order[at] = i;
		m++;
	}
	return m;
}

int CoopDoor_PickSwitch( const float doorMins[3], const float doorMaxs[3], const coopDoorSwitch_t *s, int n ) {
	int order[64];
	if ( n > 64 ) {
		n = 64;
	}
	return CoopDoor_RankSwitches( doorMins, doorMaxs, s, n, order ) ? order[0] : -1;
}

int CoopDoor_PressSpots( const float trigMins[3], const float trigMaxs[3], const float from[3], float out[][3], int max ) {
	float lo[2], hi[2];
	for ( int k = 0; k < 2; k++ ) {
		lo[k] = trigMins[k] + 4;
		hi[k] = trigMaxs[k] - 4;
		if ( lo[k] > hi[k] ) {
			lo[k] = hi[k] = ( trigMins[k] + trigMaxs[k] ) * 0.5f;
		}
	}
	int n = 0;
	for ( float x = lo[0]; x <= hi[0] + 0.01f; x += 8 ) {
		for ( float y = lo[1]; y <= hi[1] + 0.01f; y += 8 ) {
			const float d = ( x - from[0] ) * ( x - from[0] ) + ( y - from[1] ) * ( y - from[1] );
			// insertion into the list kept nearest first; past max, the farthest falls off
			int at = n < max ? n : max;
			while ( at > 0 && ( out[at - 1][0] - from[0] ) * ( out[at - 1][0] - from[0] )
				+ ( out[at - 1][1] - from[1] ) * ( out[at - 1][1] - from[1] ) > d ) {
				if ( at < max ) {
					out[at][0] = out[at - 1][0];
					out[at][1] = out[at - 1][1];
					out[at][2] = out[at - 1][2];
				}
				at--;
			}
			if ( at < max ) {
				out[at][0] = x;
				out[at][1] = y;
				out[at][2] = from[2];
				if ( n < max ) {
					n++;
				}
			}
		}
	}
	return n;
}
