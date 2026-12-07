#include "coop_test.h"
#include "coop_door.h"

static coopDoorInput_t Closed( void ) {
	coopDoorInput_t in = {};
	in.moverState = 0;		// POS1
	return in;
}

COOP_TEST( door_open_is_open ) {
	coopDoorInput_t in = Closed();
	in.moverState = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_OPEN );
	CHECK( CoopDoor_Passable( COOP_DOOR_OPEN ) );
}
COOP_TEST( door_moving_is_wait ) {
	coopDoorInput_t in = Closed();
	in.moverState = 2;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_MOVING );
	in.moverState = 3;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_MOVING );
	CHECK( CoopDoor_Passable( COOP_DOOR_MOVING ) );
}
COOP_TEST( door_touch_opens ) {
	coopDoorInput_t in = Closed();
	in.hasTouchTrigger = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_APPROACH );
	CHECK( CoopDoor_Passable( COOP_DOOR_APPROACH ) );
}
COOP_TEST( door_locked_blocks ) {
	coopDoorInput_t in = Closed();
	in.spawnflags = 16;
	in.hasTouchTrigger = 1;			// locked doors still get a trigger
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_LOCKED );
	CHECK( !CoopDoor_Passable( COOP_DOOR_LOCKED ) );
}
COOP_TEST( door_inactive_blocks ) {
	coopDoorInput_t in = Closed();
	in.svFlags = 2;
	in.hasTouchTrigger = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_INACTIVE );
	CHECK( !CoopDoor_Passable( COOP_DOOR_INACTIVE ) );
}
COOP_TEST( door_goodie_needs_key ) {
	coopDoorInput_t in = Closed();
	in.spawnflags = 32;
	in.hasTouchTrigger = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_NEED_KEY );
	CHECK( !CoopDoor_Passable( COOP_DOOR_NEED_KEY ) );
	in.hasGoodieKey = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_APPROACH );
}
COOP_TEST( door_use_and_shoot ) {
	coopDoorInput_t in = Closed();
	in.spawnflags = 64;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_USE );
	in = Closed();
	in.health = 50;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_SHOOT );
	CHECK( CoopDoor_Passable( COOP_DOOR_USE ) );
	CHECK( CoopDoor_Passable( COOP_DOOR_SHOOT ) );
}
COOP_TEST( door_force_needs_power ) {
	coopDoorInput_t in = Closed();
	in.spawnflags = 2;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_FIRED_ONLY );
	in.canForcePush = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_FORCE );
	CHECK( CoopDoor_Passable( COOP_DOOR_FORCE ) );
}
COOP_TEST( door_targetname_only_is_fired ) {
	coopDoorInput_t in = Closed();
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_FIRED_ONLY );
	CHECK( !CoopDoor_Passable( COOP_DOOR_FIRED_ONLY ) );
}
COOP_TEST( door_start_open_pos1_is_open ) {
	coopDoorInput_t in = Closed();
	in.startOpen = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_OPEN );
	in.moverState = 1;				// a start-open door in POS2 is shut
	in.hasTouchTrigger = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_APPROACH );
}
COOP_TEST( door_words_never_null ) {
	for ( int v = COOP_DOOR_OPEN; v <= COOP_DOOR_FIRED_ONLY; v++ ) {
		const char *w = CoopDoor_Words( (coopDoorVerdict_t)v );
		CHECK( w != 0 && w[0] != 0 );
	}
	CHECK( CoopDoor_Words( (coopDoorVerdict_t)99 ) != 0 );
}
COOP_TEST( door_walk_in_trigger_opens ) {
	CHECK( CoopDoor_WalkInTrigger( 0, 0, 0 ) );			// encloses the door
	CHECK( CoopDoor_WalkInTrigger( 4, 0, 40 ) );			// USE_BUTTON, close by
	CHECK( !CoopDoor_WalkInTrigger( 0, 0, 200 ) );		// far from the door: a trigger elsewhere
	CHECK( !CoopDoor_WalkInTrigger( 16, 0, 0 ) );			// NPCONLY
	CHECK( !CoopDoor_WalkInTrigger( 8, 0, 0 ) );			// FIRE_BUTTON
	CHECK( !CoopDoor_WalkInTrigger( 0, 1, 0 ) );			// inactive
}
