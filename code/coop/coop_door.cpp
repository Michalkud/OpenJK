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

int CoopDoor_WalkInTrigger( int triggerSpawnflags, int triggerInactive, float gap ) {
	if ( triggerInactive || ( triggerSpawnflags & ( 8 | 16 ) ) ) {
		return 0;			// fires only on attack, only for NPCs, or switched off
	}
	return gap <= COOP_DOOR_TRIGGER_REACH;
}
