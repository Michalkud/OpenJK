#include "coop_test.h"
#include "coop_standin.h"

#include <cstring>
#include <vector>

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

// ---------------------------------------------------------------- the stop_jan lines and the wait hints

// a compiled script as ICARUS writes it: "IBI\0", a version float, then blocks (id, member count, flags byte, members:
// type id, size, data). Ids: affect 19, block_end 25, set 26, use 30, task 41, sound 20 (interpreter.h)
struct IbiWriter {
	std::vector<unsigned char> b;
	IbiWriter() { raw( "IBI", 4 ); f32( 1.55f ); }
	void raw( const void *p, size_t n ) { b.insert( b.end(), (const unsigned char *)p, (const unsigned char *)p + n ); }
	void i32( int v ) { for ( int i = 0; i < 4; i++ ) b.push_back( (unsigned char)( (unsigned)v >> ( 8 * i ) ) ); }
	void f32( float v ) { raw( &v, 4 ); }
	void block( int id, int count ) { i32( id ); i32( count ); b.push_back( 0 ); }
	void str( const char *s ) { i32( 3 ); i32( (int)std::strlen( s ) + 1 ); raw( s, std::strlen( s ) + 1 ); }
	void num( float v ) { i32( 6 ); i32( 4 ); f32( v ); }
	IbiWriter &affect( const char *who ) { block( 19, 2 ); str( who ); num( 56.0f ); return *this; }
	IbiWriter &task( const char *name ) { block( 41, 1 ); str( name ); return *this; }
	IbiWriter &end() { block( 25, 0 ); return *this; }
	IbiWriter &set( const char *what, const char *value ) { block( 26, 2 ); str( what ); str( value ); return *this; }
	IbiWriter &use( const char *name ) { block( 30, 1 ); str( name ); return *this; }
	int leaves( const char *name ) const { return CoopStandIn_ScriptLeavesCompanion( b.data(), (int)b.size(), name ); }
};

// kejim_post/stop_jan.ibi (decoded by tools/bot/ibi.py): use deact_stop_jan; affect jan { SET_LEADER NULL ... }
static IbiWriter StopJan() {
	IbiWriter w;
	w.use( "deact_stop_jan" ).affect( "jan" ).set( "SET_LEADER", "NULL" ).set( "SET_NAVGOAL", "jan" )
		.set( "SET_BEHAVIOR_STATE", "BS_FOLLOW_LEADER" ).set( "SET_VIEWTARGET", "kyle" ).use( "wrong_way_speech" ).end();
	return w;
}

COOP_TEST( standin_stop_jan_leaves_the_companion ) {
	const IbiWriter w = StopJan();
	CHECK( w.leaves( "jan" ) );
	CHECK( w.leaves( "JAN" ) );			// affect() matches names as Q_stricmp does
	CHECK( !w.leaves( "luke" ) );		// it affects Jan, not player 2's Luke
}

// join_jan and jan_control_booth2 (the rescue) make her follow Kyle: they still count for the guest
COOP_TEST( standin_join_jan_and_the_rescue_do_not_leave_her ) {
	IbiWriter join;
	join.use( "act_stop_jan" ).affect( "jan" ).set( "SET_LEADER", "kyle" ).set( "SET_BEHAVIOR_STATE", "BS_FOLLOW_LEADER" ).end();
	CHECK( !join.leaves( "jan" ) );
	IbiWriter rescue;
	rescue.affect( "jan" ).task( "long_enough" ).end().set( "SET_BEHAVIOR_STATE", "BS_FOLLOW_LEADER" )
		.set( "SET_LEADER", "kyle" ).use( "act_join_jan" ).end();
	CHECK( !rescue.leaves( "jan" ) );
}

// SET_LEADER NULL counts only inside an affect on the companion, nested blocks included; NONE as NULL
COOP_TEST( standin_leaves_only_inside_the_companions_affect ) {
	IbiWriter other;
	other.affect( "imp_booth1" ).set( "SET_LEADER", "NULL" ).end().affect( "jan" ).set( "SET_LEADER", "kyle" ).end();
	CHECK( !other.leaves( "jan" ) );
	IbiWriter nested;
	nested.affect( "jan" ).task( "go" ).set( "SET_LEADER", "NONE" ).end().end();
	CHECK( nested.leaves( "jan" ) );
	IbiWriter after;		// the affect has ended: a later set is the runner's own
	after.affect( "jan" ).set( "SET_WALKING", "true" ).end().set( "SET_LEADER", "NULL" );
	CHECK( !after.leaves( "jan" ) );
}

COOP_TEST( standin_leaves_reads_only_whole_scripts ) {
	const IbiWriter w = StopJan();
	CHECK( !CoopStandIn_ScriptLeavesCompanion( NULL, 0, "jan" ) );
	CHECK( !CoopStandIn_ScriptLeavesCompanion( w.b.data(), (int)w.b.size(), NULL ) );
	IbiWriter upToSet;		// where the SET_LEADER NULL block ends
	upToSet.use( "deact_stop_jan" ).affect( "jan" ).set( "SET_LEADER", "NULL" );
	const int setEnd = (int)upToSet.b.size();
	for ( int cut = 0; cut < setEnd; cut++ ) {
		CHECK( !CoopStandIn_ScriptLeavesCompanion( w.b.data(), cut, "jan" ) );	// cut off before the set ends
	}
	CHECK( CoopStandIn_ScriptLeavesCompanion( w.b.data(), setEnd, "jan" ) );
	std::vector<unsigned char> bad( w.b );
	bad[0] = 'X';
	CHECK( !CoopStandIn_ScriptLeavesCompanion( bad.data(), (int)bad.size(), "jan" ) );
	std::vector<unsigned char> huge( w.b );
	huge[8 + 9 + 4] = 0x7f;		// the first member's size byte: far past the end
	CHECK( !CoopStandIn_ScriptLeavesCompanion( huge.data(), (int)huge.size(), "jan" ) );
}

// the guest is Jan: a stop_jan line it crosses is not Kyle leaving her; without a hidden companion the SP rules
COOP_TEST( standin_player2_does_not_set_off_the_line_that_leaves_it ) {
	CHECK( !CoopStandIn_Player2SetsOff( 1, 1 ) );
	CHECK( CoopStandIn_Player2SetsOff( 1, 0 ) );		// join_jan, the rescue trigger (need_jan): either player
	CHECK( CoopStandIn_Player2SetsOff( 0, 1 ) );		// shown (no guest in the world, a cutscene)
}

// kejim_post: what the players read at join_jan while it waits
COOP_TEST( standin_wait_hint ) {
	CHECK_EQ( CoopStandIn_WaitHint( 1, 0, 0, 0 ), COOP_STANDIN_HINT_NONE );	// before need_jan: Jan at control_booth3
	CHECK_EQ( CoopStandIn_WaitHint( 1, 0, 0, 1 ), COOP_STANDIN_HINT_AWAY );	// need_jan: pinned down in the warehouse
	CHECK_EQ( CoopStandIn_WaitHint( 1, 0, 1, 0 ), COOP_STANDIN_HINT_LEFT );	// Kyle crossed stop_jan, no join_jan back
	CHECK_EQ( CoopStandIn_WaitHint( 1, 0, 1, 1 ), COOP_STANDIN_HINT_LEFT );
	CHECK_EQ( CoopStandIn_WaitHint( 1, 1, 0, 1 ), COOP_STANDIN_HINT_NONE );	// she follows a player: it fires, no wait
	CHECK_EQ( CoopStandIn_WaitHint( 0, 0, 1, 1 ), COOP_STANDIN_HINT_NONE );	// shown: SP, no co-op hint
}

COOP_TEST( standin_compass ) {
	CHECK( !std::strcmp( CoopStandIn_Compass( 0, 100 ), "severu" ) );
	CHECK( !std::strcmp( CoopStandIn_Compass( 100, 0 ), "vychode" ) );
	CHECK( !std::strcmp( CoopStandIn_Compass( 0, -100 ), "jihu" ) );
	CHECK( !std::strcmp( CoopStandIn_Compass( -100, 0 ), "zapade" ) );
	CHECK( !std::strcmp( CoopStandIn_Compass( 872, -990 ), "jihovychode" ) );	// need_jan console to jan_in_trouble
	CHECK( !std::strcmp( CoopStandIn_Compass( -100, 100 ), "severozapade" ) );
	CHECK( !std::strcmp( CoopStandIn_Compass( -100, -100 ), "jihozapade" ) );
	CHECK( !std::strcmp( CoopStandIn_Compass( 100, 100 ), "severovychode" ) );
}
