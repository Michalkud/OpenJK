#include "coop_test.h"
#include "coop_move.h"
#include <cmath>

static coopMoveProbe_t Probe( float rise, float flat, float gap ) {
	coopMoveProbe_t p = {};
	p.rise = rise;
	p.flat = flat;
	p.gap = gap;
	p.standClear = 1;
	p.crouchClear = 1;
	return p;
}

COOP_TEST( move_jump_rise_by_level ) {
	CHECK_EQ( CoopMove_JumpRise( 0 ), 44 );
	CHECK_EQ( CoopMove_JumpRise( 1 ), 108 );
	CHECK_EQ( CoopMove_JumpRise( 2 ), 204 );
	CHECK_EQ( CoopMove_JumpRise( 3 ), 396 );
}
COOP_TEST( move_jump_reach_by_level ) {
	CHECK( std::fabs( CoopMove_JumpReach( 0 ) - 119.5f ) < 0.5f );
	CHECK( std::fabs( CoopMove_JumpReach( 1 ) - 223.1f ) < 0.5f );
	CHECK( std::fabs( CoopMove_JumpReach( 2 ) - 313.4f ) < 0.5f );
	CHECK( std::fabs( CoopMove_JumpReach( 3 ) - 446.3f ) < 0.5f );
}
COOP_TEST( move_walk_when_clear_and_level ) {
	coopMoveProbe_t p = Probe( 10, 100, 0 );
	int need = -1;
	CHECK_EQ( CoopMove_Classify( &p, &need ), COOP_LINK_WALK );
	CHECK_EQ( need, 0 );
}
COOP_TEST( move_crouch_when_only_crouch_fits ) {
	coopMoveProbe_t p = Probe( 0, 100, 0 );
	p.standClear = 0;
	CHECK_EQ( CoopMove_Classify( &p, NULL ), COOP_LINK_CROUCH );
}
COOP_TEST( move_blocked_is_none ) {
	coopMoveProbe_t p = Probe( 0, 100, 0 );
	p.standClear = 0;
	p.crouchClear = 0;
	CHECK_EQ( CoopMove_Classify( &p, NULL ), COOP_LINK_NONE );
}
COOP_TEST( move_drop_safe_hurt_too_deep ) {
	coopMoveProbe_t p = Probe( -140, 60, 0 );
	CHECK_EQ( CoopMove_Classify( &p, NULL ), COOP_LINK_DROP );
	p.rise = -300;
	CHECK_EQ( CoopMove_Classify( &p, NULL ), COOP_LINK_DROP );
	CHECK( CoopMove_Cost( COOP_LINK_DROP, 60, -300, 0 ) >= CoopMove_Cost( COOP_LINK_DROP, 60, -140, 0 ) + 400 );
	p.rise = -400;
	CHECK_EQ( CoopMove_Classify( &p, NULL ), COOP_LINK_NONE );
}
COOP_TEST( move_drop_reverse_is_not_drop ) {
	coopMoveProbe_t p = Probe( 140, 60, 0 );		// the way back up a 140 drop
	int need = -1;
	CHECK_EQ( CoopMove_Classify( &p, &need ), COOP_LINK_JUMP );
	CHECK_EQ( need, 2 );
	p.rise = 300;
	CHECK_EQ( CoopMove_Classify( &p, &need ), COOP_LINK_JUMP );
	CHECK_EQ( need, 3 );
}
COOP_TEST( move_jump_up_needs_level ) {
	coopMoveProbe_t p = Probe( 40, 60, 0 );
	int need = -1;
	CHECK_EQ( CoopMove_Classify( &p, &need ), COOP_LINK_JUMP );
	CHECK_EQ( need, 0 );
	p.rise = 100;
	CHECK_EQ( CoopMove_Classify( &p, &need ), COOP_LINK_JUMP );
	CHECK_EQ( need, 1 );
	p.rise = 500;
	CHECK_EQ( CoopMove_Classify( &p, &need ), COOP_LINK_NONE );
}
COOP_TEST( move_gap_jump ) {
	coopMoveProbe_t p = Probe( 0, 160, 100 );
	int need = -1;
	CHECK_EQ( CoopMove_Classify( &p, &need ), COOP_LINK_JUMP );
	CHECK_EQ( need, 0 );
	p.gap = 200;
	CHECK_EQ( CoopMove_Classify( &p, &need ), COOP_LINK_JUMP );
	CHECK_EQ( need, 1 );
	p.gap = 500;
	CHECK_EQ( CoopMove_Classify( &p, &need ), COOP_LINK_NONE );
}
COOP_TEST( move_jump_needs_standing_room ) {
	coopMoveProbe_t p = Probe( 0, 160, 100 );		// a gap in a passage only a crouching player fits
	p.standClear = 0;
	CHECK_EQ( CoopMove_Classify( &p, NULL ), COOP_LINK_NONE );
}
COOP_TEST( move_link_usable_needs_force ) {
	CHECK_EQ( CoopMove_LinkUsable( 1, 0, 0, 0 ), 0 );
	CHECK_EQ( CoopMove_LinkUsable( 1, 2, 0, 0 ), 1 );
	CHECK_EQ( CoopMove_LinkUsable( 0, 0, 0, 3 ), 0 );
}
COOP_TEST( move_link_dropped ) {
	CHECK_EQ( CoopMove_LinkDropped( 0, 3 ), 1 );
	CHECK_EQ( CoopMove_LinkDropped( 2, 3 ), 0 );
	CHECK_EQ( CoopMove_LinkDropped( 1, 5 ), 1 );
	CHECK_EQ( CoopMove_LinkDropped( 0, 2 ), 0 );
}
COOP_TEST( move_walk_learnable ) {
	CHECK_EQ( CoopMove_WalkLearnable( 3000, 20, 0 ), 1 );
	CHECK_EQ( CoopMove_WalkLearnable( 7000, 20, 0 ), 0 );
	CHECK_EQ( CoopMove_WalkLearnable( 3000, 800, 0 ), 0 );
	CHECK_EQ( CoopMove_WalkLearnable( 3000, 20, 1 ), 0 );
}
COOP_TEST( move_arrive_radius ) {
	CHECK_EQ( CoopMove_ArriveRadius( 0 ), 48 );
	CHECK_EQ( CoopMove_ArriveRadius( 4 ), 8 );
	CHECK_EQ( CoopMove_ArriveRadius( 20 ), 20 );
}
COOP_TEST( move_approach_speed ) {
	CHECK_EQ( CoopMove_ApproachSpeed( 200, 8 ), 127 );
	const int mid = CoopMove_ApproachSpeed( 16, 8 );
	CHECK( mid >= 40 && mid < 127 );
	CHECK_EQ( CoopMove_ApproachSpeed( 0, 8 ), 40 );
}
COOP_TEST( move_probe_kind ) {
	CHECK_EQ( CoopMove_ProbeKind( 1, 0, 0, 1 ), COOP_PROBE_LEDGE );
	CHECK_EQ( CoopMove_ProbeKind( 0, 0, 1, 1 ), COOP_PROBE_LOW_CEILING );
	CHECK_EQ( CoopMove_ProbeKind( 0, 1, 0, 1 ), COOP_PROBE_WALL );
	CHECK_EQ( CoopMove_ProbeKind( 1, 1, 1, 1 ), COOP_PROBE_WALL );
	CHECK_EQ( CoopMove_ProbeKind( 0, 0, 0, 0 ), COOP_PROBE_GAP );
	CHECK_EQ( CoopMove_ProbeKind( 0, 0, 0, 1 ), COOP_PROBE_NONE );
}
COOP_TEST( move_words_never_null ) {
	for ( int k = COOP_PROBE_NONE; k <= COOP_PROBE_GAP; k++ ) {
		const char *w = CoopMove_ProbeWords( (coopProbeKind_t)k );
		CHECK( w != 0 && w[0] != 0 );
	}
	for ( int k = COOP_LINK_NONE; k <= COOP_LINK_RIDE; k++ ) {
		const char *w = CoopMove_LinkWords( (coopLinkKind_t)k );
		CHECK( w != 0 && w[0] != 0 );
	}
}
