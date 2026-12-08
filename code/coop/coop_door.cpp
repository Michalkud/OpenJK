#include "coop_door.h"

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
	return COOP_DOOR_FIRED_ONLY;
}

int CoopDoor_Passable( coopDoorVerdict_t v ) {
	switch ( v ) {
	case COOP_DOOR_OPEN: case COOP_DOOR_MOVING: case COOP_DOOR_APPROACH:
	case COOP_DOOR_USE: case COOP_DOOR_SHOOT: case COOP_DOOR_FORCE:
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
	}
	return "unknown";
}

int CoopDoor_WalkInTrigger( int triggerSpawnflags, int triggerInactive, float gap, int pressedAtDoor ) {
	if ( triggerInactive || ( triggerSpawnflags & ( 8 | 16 ) ) ) {
		return 0;			// fires only on attack, only for NPCs, or switched off
	}
	if ( ( triggerSpawnflags & 4 ) && !pressedAtDoor ) {
		return 0;			// a use switch the bot does not press where the door stops it
	}
	return gap <= COOP_DOOR_TRIGGER_REACH;
}

// a standing player's box (bg_public playerMins/playerMaxs)
#define COOP_DOOR_PLAYER_HALF	15.0f
#define COOP_DOOR_PLAYER_HIGH	64.0f

int CoopDoor_TriggerAtDoorFace( const float doorMins[3], const float doorMaxs[3], const float trigMins[3], const float trigMaxs[3] ) {
	const int thin = ( doorMaxs[0] - doorMins[0] ) < ( doorMaxs[1] - doorMins[1] ) ? 0 : 1;
	const int wide = 1 - thin;
	const float mid = ( doorMins[wide] + doorMaxs[wide] ) * 0.5f;
	for ( int side = 0; side < 2; side++ ) {
		float mins[3], maxs[3];
		mins[wide] = mid - COOP_DOOR_PLAYER_HALF;
		maxs[wide] = mid + COOP_DOOR_PLAYER_HALF;
		if ( side == 0 ) {
			mins[thin] = doorMaxs[thin];
			maxs[thin] = doorMaxs[thin] + 2 * COOP_DOOR_PLAYER_HALF;
		} else {
			mins[thin] = doorMins[thin] - 2 * COOP_DOOR_PLAYER_HALF;
			maxs[thin] = doorMins[thin];
		}
		mins[2] = doorMins[2];
		maxs[2] = doorMins[2] + COOP_DOOR_PLAYER_HIGH;
		int in = 1;
		for ( int k = 0; k < 3; k++ ) {
			if ( mins[k] >= trigMaxs[k] || trigMins[k] >= maxs[k] ) {
				in = 0;
			}
		}
		if ( in ) {
			return 1;
		}
	}
	return 0;
}
