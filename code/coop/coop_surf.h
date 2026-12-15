#pragma once
// coop: a client entity's Ghoul2 surface overrides (which parts of its model are shown or hidden) as they travel in
// coopEntExtra_t (code/game/coop_shared.h). Header only, no engine headers (unit tested).
//
// An NPC hides and shows parts of its model by name (Galak's mech: the armour is shown and the man inside hidden at
// spawn, NPC_GalakMech_Init; shields, limbs, droid heads, Mark 1 tubes break off in a fight). The game keeps that as
// a list of overrides in its CGhoul2Info (mSlist: model surface number + flags). The replica on the other machine is
// built from the NPC's file, which never runs that code: the mech was an empty suit of armour (issue #32). The
// surface number is the same on both machines (same model file), the flags are what the game set.

#define COOPSURF_FLAG_OFF			0x00000002		// G2SURFACEFLAG_OFF
#define COOPSURF_FLAG_NODESCENDANTS	0x00000100		// G2SURFACEFLAG_NODESCENDANTS (what the NPC code calls TURN_OFF)
#define COOPSURF_FLAG_GENERATED		0x00000200		// G2SURFACEFLAG_GENERATED: a surface made by a hit (gore), not a model's
#define COOPSURF_FLAGS_MASK			( COOPSURF_FLAG_OFF | COOPSURF_FLAG_NODESCENDANTS )
#define COOPSURF_MAX_SURFACE		10000			// 10000 and -1 in mSlist mark entries that are no model surface

// one override as an int: ( surface number << 2 ) | 1 off | 2 nodescendants. -1: not a model's surface override.
static inline int CoopSurf_Pack( int surface, int offFlags ) {
	if ( surface < 0 || surface >= COOPSURF_MAX_SURFACE || ( offFlags & COOPSURF_FLAG_GENERATED ) ) {
		return -1;
	}
	return ( surface << 2 ) | ( ( offFlags & COOPSURF_FLAG_OFF ) ? 1 : 0 ) | ( ( offFlags & COOPSURF_FLAG_NODESCENDANTS ) ? 2 : 0 );
}

static inline int CoopSurf_Surface( int packed ) {
	return packed >> 2;
}

// the flags to give the game (G2API_SetSurfaceOnOff)
static inline int CoopSurf_Flags( int packed ) {
	return ( ( packed & 1 ) ? COOPSURF_FLAG_OFF : 0 ) | ( ( packed & 2 ) ? COOPSURF_FLAG_NODESCENDANTS : 0 );
}

// a packed value off the wire is a model's surface (a corrupt or foreign one is not looked up in the model)
static inline int CoopSurf_Valid( int packed ) {
	return packed >= 0 && CoopSurf_Surface( packed ) < COOPSURF_MAX_SURFACE;
}

// add one override of the entity's list to `packed` (count entries so far, room for max): the new count. Overrides
// that are no model surface are skipped, what does not fit is dropped.
static inline int CoopSurf_Add( int *packed, int count, int max, int surface, int offFlags ) {
	const int p = CoopSurf_Pack( surface, offFlags );
	if ( p < 0 || count < 0 || count >= max ) {
		return count;
	}
	packed[count] = p;
	return count + 1;
}
