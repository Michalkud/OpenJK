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
	CHECK( CoopMove_ApproachSpeed( 0, 8 ) >= 40 );
	CHECK( CoopMove_ApproachSpeed( 50, 24 ) >= CoopMove_ApproachSpeed( 24, 24 ) );
	CHECK_EQ( CoopMove_ApproachSpeed( 50, 96 ), 127 );
}
COOP_TEST( move_slide_distance ) {
	CHECK_EQ( CoopMove_SlideDistance( 0 ), 0 );
	CHECK( std::fabs( CoopMove_SlideDistance( 60 ) - 3.0f ) < 0.1f );			// under the stop speed: v*v / 1200
	CHECK( std::fabs( CoopMove_SlideDistance( 250 ) - 33.3f ) < 0.5f );		// (250 - 100) / 6 + 8.3
}
// the final review's I1: the slow-down stopped a radius-24 goal 17 short (at the radius); the slide from the radius
// at the approach speed must carry the player to about the point
COOP_TEST( move_approach_slides_to_the_point ) {
	const float radii[] = { 8, 12, 16, 24 };
	for ( float r : radii ) {
		const float speed = CoopMove_ApproachSpeed( r, r ) * COOP_MOVE_RUN_SPEED / 127.0f;
		const float slide = CoopMove_SlideDistance( speed );
		CHECK( slide >= 0.75f * r );
		CHECK( slide <= 1.25f * r + 2 );
	}
}
static int PitAhead( const char *profile, const float *zs = NULL ) {
	// '#': floor at 0 (or zs[i]), '.': none; samples every 8, a pit counts within 48
	int has[64];
	float z[64];
	int n = 0;
	for ( ; profile[n] && n < 64; n++ ) {
		has[n] = profile[n] == '#';
		z[n] = zs ? zs[n] : 0;
	}
	return CoopMove_PitAhead( has, z, n, 8, 48 );
}
COOP_TEST( move_pit_ahead ) {
	CHECK_EQ( PitAhead( "##############" ), 0 );
	CHECK_EQ( PitAhead( "###..........." ), 1 );		// the core pit's edge 24 ahead
	CHECK_EQ( PitAhead( "###...########" ), 0 );		// a 24-unit gap (sampled) a run clears
	CHECK_EQ( PitAhead( "###......#####" ), 0 );		// 48: still cleared
	CHECK_EQ( PitAhead( "###........###" ), 1 );		// 64: too wide
	CHECK_EQ( PitAhead( "######........" ), 1 );		// begins at 48: stop
	CHECK_EQ( PitAhead( "#######......." ), 0 );		// begins at 56: not yet
	const float lower[] = { 0, 0, 0, 0, 0, 0, -40, -40, -40, -40, -40, -40, -40, -40 };
	CHECK_EQ( PitAhead( "###...########", lower ), 1 );	// the far side 40 down: falls into the gap
	CHECK_EQ( PitAhead( "" ), 0 );
}
COOP_TEST( move_auto_use ) {
	CHECK_EQ( CoopMove_AutoUseOk( 1, 0, 0, 0 ), 1 );		// a door
	CHECK_EQ( CoopMove_AutoUseOk( 0, 0, 0, 0 ), 1 );		// fires nothing
	CHECK_EQ( CoopMove_AutoUseOk( 0, 1, 0, 1 ), 1 );		// a door's button
	CHECK_EQ( CoopMove_AutoUseOk( 0, 1, 0, 0 ), 0 );		// kejim_post's g2 wheel: a use trigger firing a func_usable
	CHECK_EQ( CoopMove_AutoUseOk( 0, 0, 1, 0 ), 0 );		// a use script
	CHECK_EQ( CoopMove_AutoUseOk( 0, 1, 1, 1 ), 0 );
}
COOP_TEST( move_hop_verdict ) {
	CHECK_EQ( CoopMove_HopVerdict( 1, 1, 0, 0 ), COOP_HOP_CROSSED );
	CHECK_EQ( CoopMove_HopVerdict( 1, 0, 0, 0 ), COOP_HOP_WAIT );			// arrived in the air: not yet
	CHECK_EQ( CoopMove_HopVerdict( 0, 1, 0, 0 ), COOP_HOP_FAILED );
	CHECK_EQ( CoopMove_HopVerdict( 0, 0, 1, 0 ), COOP_HOP_UNCOUNTED );		// died on the way
	CHECK_EQ( CoopMove_HopVerdict( 0, 1, 0, 1 ), COOP_HOP_UNCOUNTED );		// an enemy held it up
	CHECK_EQ( CoopMove_HopVerdict( 1, 1, 0, 1 ), COOP_HOP_CROSSED );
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

COOP_TEST( unstick_only_from_a_body_we_are_inside ) {
	// artus_topside: Jan (crouched) at 2490 1559 126 inside the AT-ST at 2501 1554 105
	const float janMins[3] = { 2490 - 17, 1559 - 17, 126 - 25 }, janMaxs[3] = { 2490 + 17, 1559 + 17, 126 + 17 };
	const float atMins[3] = { 2501 - 81, 1554 - 81, 80 }, atMaxs[3] = { 2501 + 81, 1554 + 81, 354 };
	CHECK( CoopMove_BoxDepth( janMins, janMaxs, atMins, atMaxs ) == 34.0f );
	CHECK( CoopMove_UnstickFrom( CoopMove_BoxDepth( janMins, janMaxs, atMins, atMaxs ) ) );
	// the AT-ST standing on a player's head, at rest (0.125 off): still solid (it crushes him, stock SP)
	const float kMins[3] = { 2467 - 17, 1543 - 17, 78 }, kMaxs[3] = { 2467 + 17, 1543 + 17, 142 };
	const float onMins[3] = { 2501 - 81, 1554 - 81, 142.125f }, onMaxs[3] = { 2501 + 81, 1554 + 81, 416 };
	CHECK( !CoopMove_UnstickFrom( CoopMove_BoxDepth( kMins, kMaxs, onMins, onMaxs ) ) );
	// side by side, at rest or 1 unit apart (absmin/absmax are 1 larger: EntitiesInBox finds both)
	const float bMins[3] = { 2467 + 17.125f, 1543 - 17, 78 }, bMaxs[3] = { 2467 + 51, 1543 + 17, 142 };
	CHECK( !CoopMove_UnstickFrom( CoopMove_BoxDepth( kMins, kMaxs, bMins, bMaxs ) ) );
	const float cMins[3] = { 2467 + 18, 1543 - 17, 78 }, cMaxs[3] = { 2467 + 52, 1543 + 17, 142 };
	CHECK( CoopMove_BoxDepth( kMins, kMaxs, cMins, cMaxs ) < 0 );
}
COOP_TEST( unstick_never_goes_deeper ) {
	CHECK( !CoopMove_UnstickDeeper( 0, 34, 34 ) );		// across the AT-ST's inside
	CHECK( !CoopMove_UnstickDeeper( 1, 10, 4 ) );		// out
	CHECK( CoopMove_UnstickDeeper( 0, 4, 10 ) );		// in
	CHECK( !CoopMove_UnstickDeeper( 1, 4, 4 + COOP_UNSTICK_SLACK ) );
	CHECK( CoopMove_UnstickDeeper( 0, 1, 1.5f ) );		// half a unit a frame would creep 18 deep in 2 s
	// just short of touching counts as touching: noise, not in; a real step in is taken back
	CHECK( !CoopMove_UnstickDeeper( 0, -0.005f, 0.008f ) );
	CHECK( CoopMove_UnstickDeeper( 0, -0.005f, 0.5f ) );
	// under the AT-ST's foot (inside it least in height): up a slope a little, not up into it
	CHECK( !CoopMove_UnstickDeeper( 2, 1, 2.4f ) );
	CHECK( CoopMove_UnstickDeeper( 2, 1, COOP_UNSTICK_UNDER + 1 ) );
	CHECK( CoopMove_UnstickDeeper( 2, 10, 11 ) );
}
COOP_TEST( unstick_stands_on_a_body_under_it ) {
	// artus_topside: the AT-ST at 2890 1463 160 (feet 136), a player at 2949 1385 98 (top 138): it stands on him
	const float pMins[3] = { 2949 - 17, 1385 - 17, 98 - 24 }, pMaxs[3] = { 2949 + 17, 1385 + 17, 98 + 40 };
	const float aMins[3] = { 2890 - 81, 1463 - 81, 136 }, aMaxs[3] = { 2890 + 81, 1463 + 81, 408 };
	CHECK_EQ( CoopMove_BoxDepthAxis( aMins, aMaxs, pMins, pMaxs ), 2 );
	// 2 in him: the AT-ST steps up off him (G_CoopNudgeOut); when it cannot, it is opened, not held all-solid
	CHECK( !CoopMove_UnstickStandsOn( 2, 160 + 112, 98 + 8, CoopMove_BoxDepth( aMins, aMaxs, pMins, pMaxs ) ) );
	CHECK( !CoopMove_UnstickStandsOn( 2, 160 + 112, 98 + 8, 10 ) );
	CHECK( CoopMove_UnstickStandsOn( 2, 160 + 112, 98 + 8, -0.005f ) );		// just on him: he stays solid, it stands
	CHECK( !CoopMove_UnstickStandsOn( 2, 98 + 8, 160 + 112, -0.005f ) );	// the player's move: the AT-ST is opened
	CHECK( !CoopMove_UnstickStandsOn( 0, 160 + 112, 98 + 8, -0.005f ) );	// side by side: no standing on
}
COOP_TEST( unstick_just_inside_on_top ) {
	// an AT-ST's feet on or a little inside a player's top (a late copy placed it so): a trace from there is stuck
	// (artus_topside: 0.2 held both, and so did the AT-ST at z 164.5 on Jan's top at 140.6, 'by 0.0')
	const float pMins[3] = { -17, -17, -24 }, pMaxs[3] = { 17, 17, 40 };
	const float aMins[3] = { -81, -81, 40 - 0.2f }, aMaxs[3] = { 81, 81, 272 };
	CHECK( CoopMove_UnstickFrom( CoopMove_BoxDepth( pMins, pMaxs, aMins, aMaxs ) ) );
	const float bMins[3] = { -81, -81, 40 - 0.02f }, bMaxs[3] = { 81, 81, 272 };
	CHECK( CoopMove_UnstickFrom( CoopMove_BoxDepth( pMins, pMaxs, bMins, bMaxs ) ) );
	const float cMins[3] = { -81, -81, 40 }, cMaxs[3] = { 81, 81, 272 };		// exactly on it
	CHECK( CoopMove_UnstickFrom( CoopMove_BoxDepth( pMins, pMaxs, cMins, cMaxs ) ) );
	CHECK( CoopMove_UnstickNudge( CoopMove_BoxDepth( pMins, pMaxs, cMins, cMaxs ) ) );	// it steps up off him
	const float dMins[3] = { -81, -81, 40.125f }, dMaxs[3] = { 81, 81, 272 };	// at rest on him
	CHECK( !CoopMove_UnstickFrom( CoopMove_BoxDepth( pMins, pMaxs, dMins, dMaxs ) ) );
}
COOP_TEST( unstick_steps_out_of_a_hair ) {
	CHECK( !CoopMove_UnstickNudge( -0.125f ) );					// at rest beside it: nothing to do
	CHECK( CoopMove_UnstickNudge( 0.3f ) );						// Jan 0.3 inside the AT-ST's side
	CHECK( CoopMove_UnstickNudge( COOP_UNSTICK_NUDGE ) );
	CHECK( !CoopMove_UnstickNudge( 34 ) );							// well inside: opened, walked out of
}

// ---- riding lifts
COOP_TEST( move_ride_yield_never_both_wait ) {
	// every case the two can be in, seen from both sides: never both wait (the host's partner is the guest and back)
	for ( int hostAboard = 0; hostAboard < 2; hostAboard++ ) {
		for ( int guestAboard = 0; guestAboard < 2; guestAboard++ ) {
			for ( int hostAt = 0; hostAt < 2; hostAt++ ) {
				for ( int guestAt = 0; guestAt < 2; guestAt++ ) {
					for ( int ms = 0; ms <= COOP_RIDE_AT_LIFT_MS; ms += COOP_RIDE_AT_LIFT_MS ) {
						const int host = CoopMove_RideYield( 1, hostAboard, guestAboard, guestAt && !guestAboard, ms );
						const int guest = CoopMove_RideYield( 0, guestAboard, hostAboard, hostAt && !hostAboard, ms );
						CHECK( !( host && guest ) );
					}
				}
			}
		}
	}
}
COOP_TEST( move_ride_yield_host_first ) {
	// both on the lift (kejim_base's cell elevator: both dropped onto it): the host rides, the guest gets off
	CHECK_EQ( CoopMove_RideYield( 1, 1, 1, 0, 0 ), 0 );
	CHECK_EQ( CoopMove_RideYield( 0, 1, 1, 0, 0 ), 1 );
	// the guest got on first: the host waits for its trip
	CHECK_EQ( CoopMove_RideYield( 1, 0, 1, 0, 0 ), 1 );
	CHECK_EQ( CoopMove_RideYield( 0, 1, 0, 1, 0 ), 0 );
	// the host stands at the lift, about to get on: the guest leaves it the lift, for a while only
	CHECK_EQ( CoopMove_RideYield( 0, 0, 0, 1, 1000 ), 1 );
	CHECK_EQ( CoopMove_RideYield( 0, 0, 0, 1, COOP_RIDE_AT_LIFT_MS ), 0 );
	// nobody about: nobody waits
	CHECK_EQ( CoopMove_RideYield( 1, 0, 0, 0, 0 ), 0 );
	CHECK_EQ( CoopMove_RideYield( 0, 0, 0, 0, 0 ), 0 );
}
COOP_TEST( move_ride_press_spot_walk_in_strip_from_the_lift ) {
	// kejim_base cell elevator 396 (x -514..-382, y -802..-702, top -126) and its walk-in trigger 398 in front of it
	const float lmin[2] = { -514, -802 }, lmax[2] = { -382, -702 };
	const float tmin[3] = { -514, -698, -130 }, tmax[3] = { -382, -678, -62 };
	const float mid[2] = { -448, -752 };
	float out[2];
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, tmin, tmax, -126, 1, mid, out ), 1 );
	CHECK( std::fabs( out[0] - -448 ) < 0.01f );
	CHECK( out[1] <= lmax[1] - COOP_RIDE_ON_EDGE );						// on the lift
	CHECK( out[1] + COOP_RIDE_HALF >= tmin[1] + COOP_RIDE_IN_TRIGGER );	// and in the trigger
	// beside it, on the floor in front (the lift is up): in the strip, clear of the shaft
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, tmin, tmax, -128, 0, mid, out ), 1 );
	CHECK( out[1] - COOP_RIDE_HALF > lmax[1] );
	CHECK( out[1] - COOP_RIDE_HALF <= tmax[1] - COOP_RIDE_IN_TRIGGER );
	// the panel 399 up at the top floor is not reached from the bottom
	const float pmin[3] = { -378, -802, -2 }, pmax[3] = { -326, -766, 106 };
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, pmin, pmax, -126, 1, mid, out ), 0 );
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, pmin, pmax, -128, 0, mid, out ), 0 );
	// at the top (the lift's top at 2) it is reached from the lift and from the floor beside it
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, pmin, pmax, 2, 1, mid, out ), 1 );
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, pmin, pmax, 2, 0, mid, out ), 1 );
	CHECK( out[0] - COOP_RIDE_HALF > lmax[0] );
}
COOP_TEST( move_ride_press_spot_panel_by_the_lift ) {
	// bespin_undercity lift1 (x 1854..1986, y -802..-670) and the bottom t219 panel over its west edge
	const float lmin[2] = { 1854, -802 }, lmax[2] = { 1986, -670 };
	const float tmin[3] = { 1846, -762, -546 }, tmax[3] = { 1882, -710, -510 };
	const float mid[2] = { 1920, -736 };
	float out[2];
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, tmin, tmax, -576, 1, mid, out ), 1 );
	CHECK( out[0] >= lmin[0] + COOP_RIDE_ON_EDGE && out[0] - COOP_RIDE_HALF <= tmax[0] - COOP_RIDE_IN_TRIGGER );
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, tmin, tmax, -576, 0, mid, out ), 1 );
	CHECK( out[0] + COOP_RIDE_HALF < lmin[0] );
	// the top panel (z -162..-126) is not at the bottom floor
	const float topMin[3] = { 1982, -842, -162 }, topMax[3] = { 2018, -790, -126 };
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, topMin, topMax, -576, 1, mid, out ), 0 );
	// a trigger well away from the lift is not reached from its top
	const float farMin[3] = { 2100, -762, -546 }, farMax[3] = { 2136, -710, -510 };
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, farMin, farMax, -576, 1, mid, out ), 0 );
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, farMin, farMax, -576, 0, mid, out ), 1 );
}
COOP_TEST( move_ride_spot_ok_matches_press_spot ) {
	// the point CoopMove_RidePressSpot gives passes CoopMove_RideSpotOk; points off the region do not
	const float lmin[2] = { -386, -1906 }, lmax[2] = { -270, -1790 };		// kejim_base coolant elevator 388
	const float tmin[3] = { -470, -1890, 126 }, tmax[3] = { -278, -1698, 258 };	// trigger 130's box at the top floor
	const float mid[2] = { -328, -1848 }, landing[2] = { -344, -1740 };
	float out[2];
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, tmin, tmax, 128, 1, mid, out ), 1 );
	CHECK_EQ( CoopMove_RideSpotOk( lmin, lmax, tmin, tmax, 128, 1, out ), 1 );
	CHECK_EQ( CoopMove_RidePressSpot( lmin, lmax, tmin, tmax, 128, 0, mid, out ), 1 );
	CHECK_EQ( CoopMove_RideSpotOk( lmin, lmax, tmin, tmax, 128, 0, out ), 1 );
	CHECK_EQ( CoopMove_RideSpotOk( lmin, lmax, tmin, tmax, 128, 0, landing ), 1 );	// the landing in front of the lift
	CHECK_EQ( CoopMove_RideSpotOk( lmin, lmax, tmin, tmax, 128, 1, landing ), 0 );	// is not on the lift
	CHECK_EQ( CoopMove_RideSpotOk( lmin, lmax, tmin, tmax, 128, 0, mid ), 0 );		// the lift's middle is not beside it
	CHECK_EQ( CoopMove_RideSpotOk( lmin, lmax, tmin, tmax, -88, 0, landing ), 0 );	// nor at the bottom floor
	const float far[2] = { -600, -1740 };
	CHECK_EQ( CoopMove_RideSpotOk( lmin, lmax, tmin, tmax, 128, 0, far ), 0 );		// out of the trigger's box
}
COOP_TEST( move_ride_press_second_press_from_the_same_spot_taps_again ) {
	// the bug: a second press kept the first one's clock, gave up at once and never tapped use
	coopRidePress_t p;
	CoopMove_RidePressBegin( &p, 1 );
	CHECK_EQ( CoopMove_RidePressStep( &p, 1000, 0, 1, 0, 0, 0, 1 ), COOP_PRESS_WALK );
	CHECK_EQ( CoopMove_RidePressStep( &p, 1100, 1, 1, 0, 0, 0, 1 ), COOP_PRESS_WAIT );	// there: waits 300 ms
	CHECK_EQ( CoopMove_RidePressStep( &p, 1400, 1, 1, 0, 0, 0, 1 ), COOP_PRESS_TAP );
	CHECK_EQ( CoopMove_RidePressStep( &p, 5101, 1, 1, 0, 0, 0, 0 ), COOP_PRESS_GIVE_UP );
	CHECK_EQ( CoopMove_RidePressStep( &p, 5200, 1, 1, 0, 0, 0, 1 ), COOP_PRESS_IDLE );	// over
	CoopMove_RidePressBegin( &p, 1 );													// again, standing there
	CHECK_EQ( CoopMove_RidePressStep( &p, 8000, 1, 1, 0, 0, 0, 1 ), COOP_PRESS_WAIT );
	CHECK_EQ( CoopMove_RidePressStep( &p, 8300, 1, 1, 0, 0, 0, 1 ), COOP_PRESS_TAP );
	CHECK_EQ( CoopMove_RidePressStep( &p, 9000, 1, 1, 1, 0, 0, 1 ), COOP_PRESS_WENT );	// switched off: it went
}

COOP_TEST( move_ride_press_walk_in ) {
	coopRidePress_t p;
	CoopMove_RidePressBegin( &p, 1 );
	CHECK_EQ( CoopMove_RidePressStep( &p, 1000, 1, 0, 0, 1, 1000, 1 ), COOP_PRESS_WAIT );	// from the lift's edge
	CHECK_EQ( CoopMove_RidePressStep( &p, 1400, 1, 0, 0, 1, 1000, 1 ), COOP_PRESS_WAIT );
	CHECK_EQ( CoopMove_RidePressStep( &p, 1401, 1, 0, 0, 1, 1000, 1 ), COOP_PRESS_OUT );	// out after 400 ms
	CoopMove_RidePressBegin( &p, 1 );
	CHECK_EQ( CoopMove_RidePressStep( &p, 2000, 1, 0, 0, 0, 1000, 1 ), COOP_PRESS_WAIT );	// beside it: 1500 + delay
	CHECK_EQ( CoopMove_RidePressStep( &p, 4500, 1, 0, 0, 0, 1000, 1 ), COOP_PRESS_WAIT );
	CHECK_EQ( CoopMove_RidePressStep( &p, 4501, 1, 0, 0, 0, 1000, 1 ), COOP_PRESS_OUT );
	CoopMove_RidePressBegin( &p, 1 );
	CHECK_EQ( CoopMove_RidePressStep( &p, 6000, 1, 0, 0, 0, 0, 1 ), COOP_PRESS_WAIT );
	CHECK_EQ( CoopMove_RidePressStep( &p, 6100, 0, 0, 0, 0, 0, 1 ), COOP_PRESS_WALK );		// pushed off: the clock starts over
	CHECK_EQ( CoopMove_RidePressStep( &p, 6200, 1, 0, 0, 0, 0, 1 ), COOP_PRESS_WAIT );
	CHECK_EQ( CoopMove_RidePressStep( &p, 7600, 1, 0, 0, 0, 0, 1 ), COOP_PRESS_WAIT );
	CHECK_EQ( CoopMove_RidePressStep( &p, 7701, 1, 0, 0, 0, 0, 1 ), COOP_PRESS_OUT );
}
COOP_TEST( move_straight_reached_and_failures ) {
	coopStraight_t s;
	CoopMove_StraightBegin( &s, 1000, 300, 0, 0 );
	CHECK_EQ( s.timeMs, 5000 );													// 5 s unless asked
	CHECK_EQ( CoopMove_StraightStep( &s, 1050, 250, 100, 270, 1, 0, 0 ), COOP_STRAIGHT_GO );
	CHECK_EQ( CoopMove_StraightStep( &s, 1500, 30, 0, 30, 1, 0, 0 ), COOP_STRAIGHT_GO );			// 30 across: not yet
	CHECK_EQ( CoopMove_StraightStep( &s, 1550, 20, 0, 20, 0, 0, 0 ), COOP_STRAIGHT_GO );			// in the air: not yet
	CHECK_EQ( CoopMove_StraightStep( &s, 1600, 20, 30, 36, 1, 0, 0 ), COOP_STRAIGHT_GO );		// 30 above: not yet
	CHECK_EQ( CoopMove_StraightStep( &s, 1640, 20, -28, 34, 1, 0, 200 ), COOP_STRAIGHT_GO );	// landed at a run: brake first
	CHECK_EQ( CoopMove_StraightStep( &s, 1650, 20, -28, 34, 1, 0, 60 ), COOP_STRAIGHT_REACHED );
	CoopMove_StraightBegin( &s, 1000, 300, 0, 0 );
	CHECK_EQ( CoopMove_StraightStep( &s, 1200, 50, -49, 70, 0, 0, 0 ), COOP_STRAIGHT_FELL );		// in the air too
	CoopMove_StraightBegin( &s, 1000, 60, -48.6f, 0 );									// a jump up 48.6
	CHECK_EQ( CoopMove_StraightStep( &s, 1050, 40, -48.6f, 63, 1, 0, 0 ), COOP_STRAIGHT_GO );	// not a fall
	CHECK_EQ( CoopMove_StraightStep( &s, 1100, 40, -67, 77, 1, 0, 0 ), COOP_STRAIGHT_FELL );	// down from there
	CoopMove_StraightBegin( &s, 1000, 300, 0, 0 );
	CHECK_EQ( CoopMove_StraightStep( &s, 2000, 296, 0, 296, 1, 0, 0 ), COOP_STRAIGHT_GO );		// 4 nearer is no gain
	CHECK_EQ( CoopMove_StraightStep( &s, 2501, 296, 0, 296, 1, 0, 0 ), COOP_STRAIGHT_STALLED );	// 1.5 s
	CoopMove_StraightBegin( &s, 1000, 3000, 0, 8000 );
	for ( int t = 1050; t <= 9000; t += 50 ) {
		CHECK_EQ( CoopMove_StraightStep( &s, t, 3000 - ( t - 1000 ) * 0.2f, 0, 3000 - ( t - 1000 ) * 0.2f, 1, 0, 0 ), COOP_STRAIGHT_GO );
	}
	CHECK_EQ( CoopMove_StraightStep( &s, 9001, 1400, 0, 1400, 1, 0, 0 ), COOP_STRAIGHT_TIMEOUT );	// the time asked
	CoopMove_StraightBegin( &s, 1000, 100, 0, 0 );												// gap: to the run-up first
	CHECK_EQ( CoopMove_StraightStep( &s, 2400, 100, 0, 100, 1, 0, 0 ), COOP_STRAIGHT_GO );
	CoopMove_StraightHeadFor( &s, 2400, 180 );												// on to the landing
	CHECK_EQ( CoopMove_StraightStep( &s, 3800, 100, 0, 180, 1, 0, 0 ), COOP_STRAIGHT_GO );		// its own clock
}

COOP_TEST( move_straight_waits_for_the_partner ) {
	coopStraight_t s;
	CoopMove_StraightBegin( &s, 1000, 300, 0, 10000 );
	CHECK_EQ( CoopMove_StraightStep( &s, 1100, 300, 0, 300, 1, 1, 0 ), COOP_STRAIGHT_WAIT );
	CHECK_EQ( CoopMove_StraightStep( &s, 3900, 300, 0, 300, 1, 1, 0 ), COOP_STRAIGHT_WAIT );		// waiting is not stalling
	CHECK_EQ( CoopMove_StraightStep( &s, 4000, 300, 0, 300, 1, 0, 0 ), COOP_STRAIGHT_GO );		// gone: on
	CHECK_EQ( CoopMove_StraightStep( &s, 4100, 280, 0, 280, 1, 1, 0 ), COOP_STRAIGHT_WAIT );		// back: a new wait
	CHECK_EQ( CoopMove_StraightStep( &s, 7100, 280, 0, 280, 1, 1, 0 ), COOP_STRAIGHT_WAIT );
	CHECK_EQ( CoopMove_StraightStep( &s, 7101, 280, 0, 280, 1, 1, 0 ), COOP_STRAIGHT_BLOCKED );
	CHECK_EQ( CoopMove_StraightStep( &s, 7200, 280, 0, 280, 0, 1, 0 ), COOP_STRAIGHT_GO );		// in the air: no stopping
}

COOP_TEST( move_straight_jump ) {
	const int J = COOP_STRAIGHT_MODE_JUMP, G = COOP_STRAIGHT_MODE_GAP, D = COOP_STRAIGHT_MODE_DROP;
	CHECK_EQ( CoopMove_StraightJump( J, 1, 0, 0, 0, -1, 20 ), 0 );		// running at the ledge: on
	CHECK_EQ( CoopMove_StraightJump( J, 1, 0, 250, 0, -1, 30 ), 1 );	// against it: jump
	CHECK_EQ( CoopMove_StraightJump( J, 1, 1, 0, 0, -1, 10 ), 1 );		// an edge
	CHECK_EQ( CoopMove_StraightJump( J, 1, 0, 400, 172, -1, 38 ), 0 );	// sliding along the ledge's foot: not from there
	CHECK_EQ( CoopMove_StraightJump( J, 1, 1, 0, 200, -1, 10 ), 1 );		// an edge at a run
	CHECK_EQ( CoopMove_StraightJump( J, 1, 0, 300, 0, 500, 30 ), 0 );	// just jumped
	CHECK_EQ( CoopMove_StraightJump( J, 1, 0, 300, 0, 700, 30 ), 1 );	// it did not get up: again
	CHECK_EQ( CoopMove_StraightJump( J, 0, 1, 300, 0, -1, 30 ), 0 );	// from the ground only
	CHECK_EQ( CoopMove_StraightJump( G, 1, 0, 0, 0, -1, 10 ), 0 );		// on the run to the edge
	CHECK_EQ( CoopMove_StraightJump( G, 1, 0, 300, 0, -1, -10 ), 0 );	// (not on a stall)
	CHECK_EQ( CoopMove_StraightJump( G, 1, 1, 0, 0, -1, 10 ), 1 );		// the floor ends
	CHECK_EQ( CoopMove_StraightJump( G, 1, 0, 0, 0, -1, 24 ), 1 );		// 24 past the takeoff, no edge seen
	CHECK_EQ( CoopMove_StraightJump( G, 1, 1, 0, 0, 900, 30 ), 0 );		// one jump
	CHECK_EQ( CoopMove_StraightJump( D, 1, 1, 300, 0, -1, 30 ), 0 );	// a drop walks off
}

COOP_TEST( move_straight_modes_and_speed ) {
	CHECK_EQ( CoopMove_StraightMode( "gap" ), COOP_STRAIGHT_MODE_GAP );
	CHECK_EQ( CoopMove_StraightMode( "Crouch" ), COOP_STRAIGHT_MODE_CROUCH );
	CHECK_EQ( CoopMove_StraightMode( "jumps" ), -1 );
	CHECK_EQ( CoopMove_StraightMode( "5" ), -1 );
	CHECK_EQ( CoopMove_StraightSpeed( COOP_STRAIGHT_MODE_JUMP, 1, 60 ), 127 );		// jump and gap run
	CHECK_EQ( CoopMove_StraightSpeed( COOP_STRAIGHT_MODE_JUMP, 1, 18 ), 64 );		// a jump at the ledge's foot: half
	CHECK_EQ( CoopMove_StraightSpeed( COOP_STRAIGHT_MODE_JUMP, 0, 18 ), 127 );
	CHECK_EQ( CoopMove_StraightSpeed( COOP_STRAIGHT_MODE_GAP, 1, 18 ), 127 );
	CHECK_EQ( CoopMove_StraightSpeed( COOP_STRAIGHT_MODE_DROP, 1, 200 ), 127 );
	CHECK_EQ( CoopMove_StraightSpeed( COOP_STRAIGHT_MODE_DROP, 1, 18 ), 40 );		// a step off the edge
	CHECK_EQ( CoopMove_StraightSpeed( COOP_STRAIGHT_MODE_WALK, 1, 60 ), 83 );
	CHECK_EQ( CoopMove_StraightSpeed( COOP_STRAIGHT_MODE_DROP, 0, 18 ), 127 );		// in the air: steer back hard
}

COOP_TEST( move_straight_off_the_edge ) {
	CHECK_EQ( CoopMove_StraightOverEdge( 1, 160, 9, 16, 7 ), 0 );		// the coolant drop: 9 to go, on to the point (a hole)
	CHECK_EQ( CoopMove_StraightOverEdge( 1, 160, 1, 16, 15 ), 1 );		// at it, still up: on along the line (a ledge)
	CHECK_EQ( CoopMove_StraightOverEdge( 1, 160, 5, 16, 15 ), 1 );		// at it along the line, a little aside
	CHECK_EQ( CoopMove_StraightOverEdge( 1, 160, 24, 16, 40 ), 1 );		// past the point: on, till the box is off the edge
	CHECK_EQ( CoopMove_StraightOverEdge( 1, 160, 48, 16, 64 ), 0 );		// 48 past it: no further
	CHECK_EQ( CoopMove_StraightOverEdge( 0, 160, 1, 16, 15 ), 0 );		// in the air: at the point
	CHECK_EQ( CoopMove_StraightOverEdge( 1, 20, 1, 16, 15 ), 0 );		// down there: at the point
	CHECK_EQ( CoopMove_StraightOverEdge( 1, -40, 1, 45, 44 ), 0 );		// below it (a jump up)
}

COOP_TEST( move_straight_air_steer ) {
	float dir[2];
	const float far[2] = { 0, 140 }, fast[2] = { 0, 200 };				// a gap: 140 to go at 200
	CHECK_EQ( CoopMove_StraightAirSteer( far, fast, dir ), 127 );			// on at it: 50 more (250 along it)
	CHECK_EQ( dir[1] > 0.99f, 1 );
	const float past[2] = { 0, -4 }, flying[2] = { 0, 107 };				// over the claw's step at 107, 4 past it
	CHECK_EQ( CoopMove_StraightAirSteer( past, flying, dir ), 127 );		// back against the flight, hard (5 x 123)
	CHECK_EQ( dir[1] < -0.99f, 1 );
	const float aside[2] = { 20, 0 }, still[2] = { 0, 0 };
	CHECK_EQ( CoopMove_StraightAirSteer( aside, still, dir ), 127 );		// 80 wanted: 400 (a fifth of it a frame), 250 at most
	CHECK_EQ( dir[0] > 0.99f, 1 );
	const float near[2] = { 0, 2 }, slow[2] = { 0, 4 };
	CHECK_EQ( CoopMove_StraightAirSteer( near, slow, dir ), 10 );			// 8 wanted, 4 more: 20 (4 a frame)
	const float there[2] = { 0, 0 };
	CHECK_EQ( CoopMove_StraightAirSteer( there, still, dir ), 0 );		// at rest over it
}

COOP_TEST( move_straight_parse ) {
	const float here[3] = { 0, 0, 0 };
	coopStraightArgs_t a;
	{ const char *w[] = { "100", "0", "-50" };
	  CHECK_EQ( CoopMove_StraightParse( 3, w, here, &a ) == 0, 1 );
	  CHECK_EQ( a.mode, COOP_STRAIGHT_MODE_WALK ); CHECK_EQ( a.timeMs, 5000 ); CHECK_EQ( a.hasRunup, 0 ); }
	{ const char *w[] = { "100", "0", "-50", "drop", "8" };
	  CHECK_EQ( CoopMove_StraightParse( 5, w, here, &a ) == 0, 1 ); CHECK_EQ( a.mode, COOP_STRAIGHT_MODE_DROP ); CHECK_EQ( a.timeMs, 8000 ); }
	{ const char *w[] = { "100", "0", "-50", "gap", "-20", "0", "0" };				// a run-up, no seconds
	  CHECK_EQ( CoopMove_StraightParse( 7, w, here, &a ) == 0, 1 ); CHECK_EQ( a.hasRunup, 1 ); CHECK_EQ( a.timeMs, 5000 );
	  CHECK_EQ( (int)a.runup[0], -20 ); }
	{ const char *w[] = { "100", "0", "-50", "gap", "60", "-20", "0", "0" };		// seconds cut to 15
	  CHECK_EQ( CoopMove_StraightParse( 8, w, here, &a ) == 0, 1 ); CHECK_EQ( a.timeMs, 15000 ); CHECK_EQ( a.hasRunup, 1 ); }
	{ const char *w[] = { "100", "0", "-50", "jumps" };								// not a mode
	  CHECK_EQ( CoopMove_StraightParse( 4, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "100", "0", "-50", "7" };									// a number where the mode goes
	  CHECK_EQ( CoopMove_StraightParse( 4, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "100", "0", "-50", "gap", "5", "1" };					// two after the mode
	  CHECK_EQ( CoopMove_StraightParse( 6, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "100", "0", "-50", "gap", "5", "1", "2", "3", "4" };		// five
	  CHECK_EQ( CoopMove_StraightParse( 9, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "100", "0", "-50", "drop", "-20", "0", "0" };			// a run-up for a drop
	  CHECK_EQ( CoopMove_StraightParse( 7, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "100", "0", "-50", "walk", "5s" };						// trailing letters
	  CHECK_EQ( CoopMove_StraightParse( 5, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "100", "0", "-50", "walk", "0" };							// no time
	  CHECK_EQ( CoopMove_StraightParse( 5, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "1x", "0", "-50" };
	  CHECK_EQ( CoopMove_StraightParse( 3, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "100", "0" };
	  CHECK_EQ( CoopMove_StraightParse( 2, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "100", "0", "-50", "gap", "-201", "0", "0" };			// a run-up 201 away
	  CHECK_EQ( CoopMove_StraightParse( 7, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "100", "0", "-50", "gap", "5", "-120", "-160", "0" };	// 200 away: fine
	  CHECK_EQ( CoopMove_StraightParse( 8, w, here, &a ) == 0, 1 ); }
	{ const char *w[] = { "400", "0", "10" };										// 400.1 away
	  CHECK_EQ( CoopMove_StraightParse( 3, w, here, &a ) != 0, 1 ); }
	{ const char *w[] = { "300", "0", "-264" };										// 399.6
	  CHECK_EQ( CoopMove_StraightParse( 3, w, here, &a ) == 0, 1 ); }
}

COOP_TEST( move_straight_brake ) {
	// a run braked frame by frame as the game does it (friction, then the push against the run): it stops, and never
	// turns round
	const float speeds[] = { 250, 160, 100, 60 };
	for ( int i = 0; i < 4; i++ ) {
		float v = speeds[i];
		int frames = 0;
		while ( v > 0.5f && frames < 20 ) {
			const int push = CoopMove_StraightBrake( v );
			const float w = push * 250.0f / 127;
			v -= 0.3f * ( v > 100 ? v : 100 );				// friction
			if ( v < 0 ) {
				v = 0;
			}
			float add = 0.6f * w;							// the push, against the run: never past standing still
			if ( add > w + v ) {
				add = w + v;
			}
			v -= add;
			CHECK_EQ( v > -1.0f, 1 );						// not turned round
			if ( v < 0 ) {
				v = 0;
			}
			frames++;
		}
		CHECK_EQ( frames <= 3, 1 );
	}
	CHECK_EQ( CoopMove_StraightBrake( 250 ), 127 );
	CHECK_EQ( CoopMove_StraightBrake( 25 ), 0 );			// friction alone
}

COOP_TEST( move_straight_wait_kept_on_the_walk_back ) {
	coopStraight_t s;
	CoopMove_StraightBegin( &s, 1000, 300, 0, 10000 );
	CHECK_EQ( CoopMove_StraightStep( &s, 1100, 300, 0, 300, 1, 1, 0 ), COOP_STRAIGHT_WAIT );
	s.keepWait = 1;												// back to the run-up for the partner
	CHECK_EQ( CoopMove_StraightStep( &s, 2000, 300, 0, 60, 1, 0, 0 ), COOP_STRAIGHT_GO );
	CHECK_EQ( CoopMove_StraightStep( &s, 3000, 300, 0, 30, 1, 0, 0 ), COOP_STRAIGHT_GO );
	s.keepWait = 0;												// at the run-up: the partner still there
	CHECK_EQ( CoopMove_StraightStep( &s, 3500, 300, 0, 300, 1, 1, 0 ), COOP_STRAIGHT_WAIT );
	CHECK_EQ( CoopMove_StraightStep( &s, 4101, 300, 0, 300, 1, 1, 0 ), COOP_STRAIGHT_BLOCKED );	// 3 s from 1100
	CoopMove_StraightBegin( &s, 1000, 300, 0, 10000 );
	CHECK_EQ( CoopMove_StraightStep( &s, 1100, 300, 0, 300, 1, 1, 0 ), COOP_STRAIGHT_WAIT );
	s.keepWait = 1;
	CHECK_EQ( CoopMove_StraightStep( &s, 4101, 300, 0, 30, 1, 0, 0 ), COOP_STRAIGHT_BLOCKED );	// on the walk back too
}

COOP_TEST( move_straight_partner_in_the_line ) {
	const float from[3] = { 1040, -1536, 24 }, to[3] = { 1040, -1700, -100 };		// a drop off a ledge
	const float onEdge[3] = { 1050, -1580, 24 }, below[3] = { 1040, -1690, -100 }, beside[3] = { 1100, -1600, 24 };
	const float behind[3] = { 1040, -1500, 24 }, farBelow[3] = { 1040, -1690, -300 };
	CHECK_EQ( CoopMove_StraightInWay( from, to, onEdge ), 1 );
	CHECK_EQ( CoopMove_StraightInWay( from, to, below ), 1 );			// where we land
	CHECK_EQ( CoopMove_StraightInWay( from, to, beside ), 0 );
	CHECK_EQ( CoopMove_StraightInWay( from, to, behind ), 0 );
	CHECK_EQ( CoopMove_StraightInWay( from, to, farBelow ), 0 );
	const float longTo[3] = { 1040, -2400, 24 }, farAhead[3] = { 1040, -1800, 24 };
	CHECK_EQ( CoopMove_StraightInWay( from, longTo, farAhead ), 0 );	// 264 ahead (on a long run): not yet
}
