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
	for ( int v = COOP_DOOR_OPEN; v <= COOP_DOOR_LAST_VERDICT; v++ ) {
		const char *w = CoopDoor_Words( (coopDoorVerdict_t)v );
		CHECK( w != 0 && w[0] != 0 );
	}
	CHECK( CoopDoor_Words( (coopDoorVerdict_t)99 ) != 0 );
}
COOP_TEST( door_walk_in_trigger_opens ) {
	CHECK( CoopDoor_WalkInTrigger( 0, 0, 0 ) );			// encloses the door
	CHECK( CoopDoor_WalkInTrigger( 1, 0, 40 ) );			// PLAYERONLY, close by
	CHECK( !CoopDoor_WalkInTrigger( 0, 0, 200 ) );		// far from the door: a trigger elsewhere
	CHECK( !CoopDoor_WalkInTrigger( 16, 0, 0 ) );			// NPCONLY (cairn_bay *119 around door 215)
	CHECK( !CoopDoor_WalkInTrigger( 8, 0, 0 ) );			// FIRE_BUTTON
	CHECK( !CoopDoor_WalkInTrigger( 0, 1, 0 ) );			// inactive
	CHECK( !CoopDoor_WalkInTrigger( 5, 0, 0 ) );			// a use switch (t399_trig): pressed, not walked into
	CHECK( !CoopDoor_WalkInTrigger( 4, 0, 0 ) );
}
COOP_TEST( door_switch_verdict ) {
	coopDoorInput_t in = Closed();
	in.hasSwitch = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_SWITCH );		// fired elsewhere, a switch by it
	CHECK( CoopDoor_Passable( COOP_DOOR_SWITCH ) );
	in.spawnflags = COOP_MOVER_LOCKED;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_LOCKED );		// locked: left to whatever unlocks it
	in = Closed();
	in.hasSwitch = 1;
	in.hasTouchTrigger = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_APPROACH );	// walking up is enough
	in = Closed();
	in.hasSwitch = 1;
	in.svFlags = COOP_SVF_INACTIVE;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_INACTIVE );	// switched off: no press helps
	in = Closed();
	in.hasSwitch = 1;
	in.moverState = 1;
	CHECK_EQ( CoopDoor_Verdict( &in ), COOP_DOOR_OPEN );
	CHECK( COOP_DOOR_SWITCH > COOP_DOOR_FIRED_ONLY );			// appended: the tools read verdicts by number
}
COOP_TEST( door_switch_usable ) {
	CHECK( CoopDoor_SwitchUsable( 5, 0 ) );
	CHECK( CoopDoor_SwitchUsable( 7, 0 ) );			// FACING too
	CHECK( !CoopDoor_SwitchUsable( 1, 0 ) );			// no use button: a walk-in trigger
	CHECK( !CoopDoor_SwitchUsable( 5, 1 ) );			// inactive or used up
	CHECK( !CoopDoor_SwitchUsable( 4 | 16, 0 ) );		// NPCONLY
	CHECK( !CoopDoor_SwitchUsable( 4 | 8, 0 ) );		// FIRE_BUTTON
}
COOP_TEST( door_pick_switch ) {
	const float doorMins[3] = { -2698, 190, 510 }, doorMaxs[3] = { -2614, 210, 642 };		// cairn_bay door 215
	coopDoorSwitch_t s[4] = {};
	// 0: t399_trig, overlapping the door's east end
	s[0].mins[0] = -2628; s[0].mins[1] = 142; s[0].mins[2] = 510;
	s[0].maxs[0] = -2586; s[0].maxs[1] = 260; s[0].maxs[2] = 642;
	s[0].spawnflags = 5;
	// 1: a switch 386 units away: too far
	s[1] = s[0];
	s[1].mins[0] += 400; s[1].maxs[0] += 400;
	// 2: the NPC-only trigger round the door
	s[2] = s[0];
	s[2].spawnflags = 16;
	CHECK_EQ( CoopDoor_PickSwitch( doorMins, doorMaxs, s, 3 ), 0 );
	CHECK_EQ( CoopDoor_PickSwitch( doorMins, doorMaxs, s + 1, 2 ), -1 );
	// a relayed one as near as a direct one: the direct one
	s[3] = s[0];
	s[3].viaRelay = 1;
	CHECK_EQ( CoopDoor_PickSwitch( doorMins, doorMaxs, s + 3, 1 ), 0 );
	s[0].viaRelay = 1;
	s[3].viaRelay = 0;
	CHECK_EQ( CoopDoor_PickSwitch( doorMins, doorMaxs, s, 4 ), 3 );
	// a used trigger_once
	s[3].inactive = 1;
	s[0].inactive = 1;
	CHECK_EQ( CoopDoor_PickSwitch( doorMins, doorMaxs, s, 4 ), -1 );
	CHECK_EQ( (int)CoopDoor_BoxGap( s[1].mins, s[1].maxs, doorMins, doorMaxs ), 386 );
	// artus_detention t4: its switch (*139) is a floor above the door (*147): not one to walk into from the door
	const float t4Mins[3] = { -546, 4078, 638 }, t4Maxs[3] = { -478, 4098, 770 };
	coopDoorSwitch_t up = {};
	up.mins[0] = -730; up.mins[1] = 4126; up.mins[2] = 838;
	up.maxs[0] = -654; up.maxs[1] = 4170; up.maxs[2] = 954;
	up.spawnflags = 5;
	CHECK_EQ( CoopDoor_PickSwitch( t4Mins, t4Maxs, &up, 1 ), -1 );
	up.mins[2] = 640; up.maxs[2] = 760;			// the same switch on the door's floor
	CHECK_EQ( CoopDoor_PickSwitch( t4Mins, t4Maxs, &up, 1 ), 0 );
}
COOP_TEST( door_rank_switches ) {
	const float doorMins[3] = { -2698, 190, 510 }, doorMaxs[3] = { -2614, 210, 642 };		// cairn_bay door 215
	coopDoorSwitch_t s[4] = {};
	// 0 and 1: one switch each side of the door, at the same gap (cairn_bay t400's kind: one side's spot may be out
	// of reach, so the bot needs both)
	s[0].mins[0] = -2690; s[0].mins[1] = 214; s[0].mins[2] = 510;
	s[0].maxs[0] = -2660; s[0].maxs[1] = 240; s[0].maxs[2] = 600;
	s[0].spawnflags = 5;
	s[1] = s[0];
	s[1].mins[1] = 160; s[1].maxs[1] = 186;
	int order[4] = { -1, -1, -1, -1 };
	CHECK_EQ( (int)CoopDoor_BoxGap( s[0].mins, s[0].maxs, doorMins, doorMaxs ), 4 );
	CHECK_EQ( (int)CoopDoor_BoxGap( s[1].mins, s[1].maxs, doorMins, doorMaxs ), 4 );
	CHECK_EQ( CoopDoor_RankSwitches( doorMins, doorMaxs, s, 2, order ), 2 );
	CHECK_EQ( order[0], 0 );
	CHECK_EQ( order[1], 1 );
	// a relayed one first in entity order, at the same gap: after the direct one
	s[0].viaRelay = 1;
	CHECK_EQ( CoopDoor_RankSwitches( doorMins, doorMaxs, s, 2, order ), 2 );
	CHECK_EQ( order[0], 1 );
	CHECK_EQ( order[1], 0 );
	// a nearer one (overlapping the door) first; an unusable one and a far one left out
	s[2] = s[1];
	s[2].mins[1] = 200; s[2].maxs[1] = 230;
	s[3] = s[1];
	s[3].spawnflags = 4 | 16;
	CHECK_EQ( CoopDoor_RankSwitches( doorMins, doorMaxs, s, 4, order ), 3 );
	CHECK_EQ( order[0], 2 );
	CHECK_EQ( order[1], 1 );
	CHECK_EQ( order[2], 0 );
	CHECK_EQ( CoopDoor_PickSwitch( doorMins, doorMaxs, s, 4 ), 2 );
	CHECK_EQ( CoopDoor_RankSwitches( doorMins, doorMaxs, s + 3, 1, order ), 0 );
}
COOP_TEST( door_press_spots ) {
	const float tMins[3] = { -2628, 142, 510 }, tMaxs[3] = { -2586, 260, 642 };		// t399_trig
	const float from[3] = { -2656, 300, 536 };										// north of door 215
	float out[64][3];
	const int n = CoopDoor_PressSpots( tMins, tMaxs, from, out, 64 );
	CHECK_EQ( n, 64 );
	// nearest first, all inside the box (4 in), at the bot's height
	for ( int i = 0; i < n; i++ ) {
		CHECK( out[i][0] >= tMins[0] + 4 && out[i][0] <= tMaxs[0] - 4 );
		CHECK( out[i][1] >= tMins[1] + 4 && out[i][1] <= tMaxs[1] - 4 );
		CHECK_EQ( (int)out[i][2], 536 );
		if ( i ) {
			const float a = ( out[i - 1][0] - from[0] ) * ( out[i - 1][0] - from[0] ) + ( out[i - 1][1] - from[1] ) * ( out[i - 1][1] - from[1] );
			const float b = ( out[i][0] - from[0] ) * ( out[i][0] - from[0] ) + ( out[i][1] - from[1] ) * ( out[i][1] - from[1] );
			CHECK( a <= b );
		}
	}
	CHECK_EQ( (int)out[0][0], -2624 );
	CHECK_EQ( (int)out[0][1], 250 );
	// a box thinner than 8: its middle
	const float thinMins[3] = { 0, 0, 0 }, thinMaxs[3] = { 6, 100, 50 };
	const int m = CoopDoor_PressSpots( thinMins, thinMaxs, from, out, 64 );
	CHECK( m > 0 );
	CHECK_EQ( (int)out[0][0], 3 );
	CHECK_EQ( CoopDoor_PressSpots( thinMins, thinMaxs, from, out, 0 ), 0 );
}
