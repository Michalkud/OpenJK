#include "coop_test.h"
#include "coop_standin.h"

// The Jan / Luke NPCs of the levels with a stand-in, as the bsp entity lumps have them (NPC_targetname, spawnflags)
// and as the host logs picked them (bot-runs/*/host.log "stands in for player 2").

COOP_TEST( standin_companion_is_the_character_name ) {
	CHECK( CoopStandIn_IsCompanion( "jan", "jan" ) );					// kejim_post 347, spawnflags 32 (CINEMATIC)
	CHECK( CoopStandIn_IsCompanion( "luke", "luke" ) );					// cairn_bay 203 real_luke, no spawnflags
	CHECK( CoopStandIn_IsCompanion( "Jan", "jan" ) );					// Q_stricmp, as affect() matches names
	CHECK( CoopStandIn_IsCompanion( "LUKE", "luke" ) );
	CHECK( !CoopStandIn_IsCompanion( "jan", "luke" ) );
	CHECK( !CoopStandIn_IsCompanion( "luke", "jan" ) );
}

COOP_TEST( standin_cutscene_actors_are_not_the_companion ) {
	CHECK( !CoopStandIn_IsCompanion( "cinematic37_luke", "luke" ) );	// yavin_final 454, spawnflags 96
	CHECK( !CoopStandIn_IsCompanion( "cinematic24_luke", "luke" ) );	// cairn_bay 1529, spawnflags 96
	CHECK( !CoopStandIn_IsCompanion( "cinematic26_Luke", "luke" ) );	// cairn_dock1 1789, no spawnflags
	CHECK( !CoopStandIn_IsCompanion( "cinematic26_Luke2", "luke" ) );	// cairn_dock1 1810, spawnflags 32
	CHECK( !CoopStandIn_IsCompanion( "cinematic1_jan", "jan" ) );		// kejim_post 1407, spawnflags 224
	CHECK( !CoopStandIn_IsCompanion( "cinematic3_jan", "jan" ) );		// kejim_base 1473, spawnflags 224
	CHECK( !CoopStandIn_IsCompanion( "cinematic9_jan2", "jan" ) );		// artus_topside 829, spawnflags 96
	CHECK( !CoopStandIn_IsCompanion( "janx", "jan" ) );
	CHECK( !CoopStandIn_IsCompanion( "ja", "jan" ) );
	CHECK( !CoopStandIn_IsCompanion( "", "jan" ) );
	CHECK( !CoopStandIn_IsCompanion( NULL, "jan" ) );					// an NPC without NPC_targetname
	CHECK( !CoopStandIn_IsCompanion( "jan", NULL ) );
}

// yavin_final (live run 20261209-121207-87649): cinematic37_luke stood in; cinematic34 ended and the guest was sent
// to (-3184 -1644 760), the sealed room of the ending, while Kyle was at Desann's arena
COOP_TEST( standin_camera_off_with_an_actor_goes_next_to_kyle ) {
	CHECK( !CoopStandIn_CameraOffToRole( 1, "cinematic37_luke", "luke" ) );
	CHECK( !CoopStandIn_CameraOffToRole( 1, "cinematic9_jan2", "jan" ) );	// artus_topside: same, 3900 units off
	CHECK( !CoopStandIn_CameraOffToRole( 1, "cinematic3_jan", "jan" ) );
	CHECK( !CoopStandIn_CameraOffToRole( 1, NULL, "jan" ) );
}

// kejim_post: the companion Jan; cairn_bay: luke, once it has taken over from cinematic24_luke
COOP_TEST( standin_camera_off_with_the_companion_goes_to_the_role ) {
	CHECK( CoopStandIn_CameraOffToRole( 1, "jan", "jan" ) );
	CHECK( CoopStandIn_CameraOffToRole( 1, "luke", "luke" ) );
}

COOP_TEST( standin_camera_off_without_a_stand_in_goes_next_to_kyle ) {
	CHECK( !CoopStandIn_CameraOffToRole( 0, NULL, "jan" ) );		// bespin_*: no Jan / Luke NPC in the level
	CHECK( !CoopStandIn_CameraOffToRole( 0, "jan", "jan" ) );		// no stand-in: its name means nothing
}

// kejim_post (host log 2026-12-11 23:20:19): Jan idle at control_booth3 (jan_control_booth1 set no leader), the
// guest walked into join_jan by the need_jan console; jan_open_doors started before need_jan and its cutscene never ended
COOP_TEST( standin_own_trigger_waits_while_the_companion_is_elsewhere ) {
	CHECK( !CoopStandIn_OwnTriggerFires( 1, 0, 0 ) );		// hidden, idle, no leader: SP's Jan is not here
	CHECK( !CoopStandIn_PlayerFiresForIt( 1, 0 ) );
}

// after the rescue jan_control_booth2 sets BS_FOLLOW_LEADER, leader kyle: she comes along, join_jan opens the door
COOP_TEST( standin_own_trigger_fires_while_the_companion_follows ) {
	CHECK( CoopStandIn_OwnTriggerFires( 1, 0, 1 ) );
	CHECK( CoopStandIn_PlayerFiresForIt( 1, 1 ) );
}

// kejim_post enter_lift: a script walks the hidden Jan onto the lift, her own NPC trigger starts it (act_lift_trig)
COOP_TEST( standin_own_trigger_fires_where_a_script_takes_it ) {
	CHECK( CoopStandIn_OwnTriggerFires( 1, 1, 0 ) );
	CHECK( !CoopStandIn_PlayerFiresForIt( 1, 0 ) );		// it is there itself: no player sets it off for it
}

// shown (a cutscene, or no guest in the world): the SP rules
COOP_TEST( standin_own_trigger_fires_when_shown ) {
	CHECK( CoopStandIn_OwnTriggerFires( 0, 0, 0 ) );
	CHECK( !CoopStandIn_PlayerFiresForIt( 0, 1 ) );
}
