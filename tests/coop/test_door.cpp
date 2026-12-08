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
	CHECK( CoopDoor_WalkInTrigger( 0, 0, 0, 1 ) );		// encloses the door
	CHECK( CoopDoor_WalkInTrigger( 0, 0, 0, 0 ) );		// not a use switch: where the bot presses does not matter
	CHECK( CoopDoor_WalkInTrigger( 4, 0, 40, 1 ) );		// USE_BUTTON the bot presses up against the door
	CHECK( !CoopDoor_WalkInTrigger( 0, 0, 200, 1 ) );		// far from the door: a trigger elsewhere
	CHECK( !CoopDoor_WalkInTrigger( 16, 0, 0, 1 ) );		// NPCONLY
	CHECK( !CoopDoor_WalkInTrigger( 8, 0, 0, 1 ) );		// FIRE_BUTTON
	CHECK( !CoopDoor_WalkInTrigger( 0, 1, 0, 1 ) );		// inactive
}
COOP_TEST( door_use_switch_beside_it_is_not_walk_up ) {
	// cairn_bay door 215 (t399): its use trigger t399_trig (PLAYERONLY|USE_BUTTON) overlaps the door's east end only,
	// in front of the sw02 panel; the NPC-only trigger around the door does not count
	CHECK( !CoopDoor_WalkInTrigger( 5, 0, 0, 0 ) );
	CHECK( !CoopDoor_WalkInTrigger( 4, 0, 40, 0 ) );
}
COOP_TEST( door_trigger_at_door_face ) {
	const float doorMins[3] = { -2698, 190, 510 }, doorMaxs[3] = { -2614, 210, 642 };		// door 215, thin in y
	const float panelMins[3] = { -2628, 142, 510 }, panelMaxs[3] = { -2586, 260, 642 };	// t399_trig
	CHECK( !CoopDoor_TriggerAtDoorFace( doorMins, doorMaxs, panelMins, panelMaxs ) );
	const float aroundMins[3] = { -2706, 138, 510 }, aroundMaxs[3] = { -2606, 262, 642 };	// *119 around the door
	CHECK( CoopDoor_TriggerAtDoorFace( doorMins, doorMaxs, aroundMins, aroundMaxs ) );
	const float northMins[3] = { -2680, 212, 510 }, northMaxs[3] = { -2630, 240, 560 };		// only on the north face
	CHECK( CoopDoor_TriggerAtDoorFace( doorMins, doorMaxs, northMins, northMaxs ) );
	const float highMins[3] = { -2680, 150, 600 }, highMaxs[3] = { -2630, 250, 640 };		// above a player's head
	CHECK( !CoopDoor_TriggerAtDoorFace( doorMins, doorMaxs, highMins, highMaxs ) );
	// a door thin in x (cairn_bay door 219, t400): the faces are east and west
	const float xMins[3] = { -2354, 318, 510 }, xMaxs[3] = { -2334, 386, 642 };
	const float westMins[3] = { -2380, 340, 510 }, westMaxs[3] = { -2356, 364, 600 };
	CHECK( CoopDoor_TriggerAtDoorFace( xMins, xMaxs, westMins, westMaxs ) );
	const float sideMins[3] = { -2380, 390, 510 }, sideMaxs[3] = { -2356, 420, 600 };		// past the door's end
	CHECK( !CoopDoor_TriggerAtDoorFace( xMins, xMaxs, sideMins, sideMaxs ) );
}
