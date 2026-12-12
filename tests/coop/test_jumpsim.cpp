// The jump simulator against the game's numbers (docs/coop/jump-physics.md 4: flat floor, 8 ms Pmoves).
#include "coop_test.h"
#include "../../code/coop/coop_jumpsim.h"
#include <cmath>
#include <cstring>

// an endless floor: solid below z = 0
static void FloorTrace( void *, const float start[3], const float mins[3], const float maxs[3], const float end[3], int,
	coopSimTrace_t *out ) {
	memset( out, 0, sizeof( *out ) );
	out->normal[2] = 1;
	const float sb = start[2] + mins[2], eb = end[2] + mins[2];
	if ( sb < 0 ) {
		out->startSolid = 1;
		if ( eb < 0 ) {
			out->allSolid = 1;
			for ( int i = 0; i < 3; i++ ) out->endpos[i] = start[i];
			return;
		}
	}
	if ( eb >= 0 ) {
		out->fraction = 1;
		for ( int i = 0; i < 3; i++ ) out->endpos[i] = end[i];
		return;
	}
	float f = ( sb - 0.03125f ) / ( sb - eb );
	f = f < 0 ? 0 : f;
	out->fraction = f;
	for ( int i = 0; i < 3; i++ ) out->endpos[i] = start[i] + f * ( end[i] - start[i] );
}

static coopJumpResult_t FlatJump( int L, int holdMs, float speed ) {
	coopSimWorld_t w;
	CoopJumpSim_DefaultWorld( &w );
	w.trace = FloorTrace;
	coopJumpPlan_t p;
	memset( &p, 0, sizeof( p ) );
	p.L = L;
	p.holdMs = holdMs;
	p.speed = speed;
	p.forcePoints = 100;
	p.to[0] = 0;
	const float feet[3] = { 0, 0, 0 }, vel[3] = { speed, 0, 0 };
	coopJumpResult_t r;
	CoopJumpSim_Run( &w, &p, feet, vel, &r );
	return r;
}

#define NEAR( a, b, tol ) CHECK( std::fabs( ( a ) - ( b ) ) <= ( tol ) )

COOP_TEST( jumpsim_force0_apex_and_reach ) {
	const coopJumpResult_t r = FlatJump( 0, 50, 250 );
	CHECK_EQ( r.result, COOPSIM_LANDED );
	NEAR( r.apexZ, 31.6f, 0.6f );
	NEAR( r.land[0] - r.pressPos[0], 142.0f, 6.0f );
	CHECK( !r.hurt );
}

COOP_TEST( jumpsim_shortest_hold_apex ) {
	const float want[4] = { 31.6f, 55.3f, 62.4f, 73.1f };
	for ( int L = 1; L <= 3; L++ ) {
		const coopJumpResult_t r = FlatJump( L, 50, 250 );
		CHECK_EQ( r.result, COOPSIM_LANDED );
		NEAR( r.apexZ, want[L], 1.0f );
	}
}

COOP_TEST( jumpsim_full_hold_apex_and_reach ) {
	const float apex[4] = { 31.6f, 95.2f, 190.5f, 383.4f }, reach[4] = { 142, 220, 364, 612 };
	for ( int L = 1; L <= 3; L++ ) {
		const coopJumpResult_t r = FlatJump( L, 3000, 250 );
		CHECK_EQ( r.result, COOPSIM_LANDED );
		NEAR( r.apexZ, apex[L], 1.5f );
		NEAR( r.land[0] - r.pressPos[0], reach[L], 10.0f );
		std::printf( "  L%d full hold: apex %.1f reach %.1f\n", L, r.apexZ, r.land[0] - r.pressPos[0] );
	}
}

COOP_TEST( jumpsim_hold_table ) {
	// apex against hold, game at 8 ms (jump-physics.md 4)
	const int holds[5] = { 100, 200, 300, 400, 600 };
	const float want[4][5] = { { 0 }, { 65.8f, 86.4f, 95.8f, 95.2f, 95.2f }, { 74.1f, 97.3f, 121.6f, 143.5f, 187.3f },
		{ 86.3f, 112.5f, 140.2f, 165.3f, 216.1f } };
	for ( int L = 1; L <= 3; L++ ) {
		for ( int k = 0; k < 5; k++ ) {
			const coopJumpResult_t r = FlatJump( L, holds[k], 250 );
			NEAR( r.apexZ, want[L][k], 2.0f );
		}
	}
}

COOP_TEST( jumpsim_speed_after ) {
	CHECK( CoopJumpSim_SpeedAfter( 400, 8 ) > 249 );
	CHECK( CoopJumpSim_SpeedAfter( 0, 8 ) == 0 );
	CHECK_EQ( CoopJumpSim_Stick( 250 ), 127 );
	CHECK_EQ( CoopJumpSim_Stick( 88.58f ), 45 );
}

// a floor at z 0 for x < 0, a pit beyond, and a 64-wide platform (top at z 0) coming in along -x at 100 u/s from x 300
// (stopping at the edge), stepping once a 50 ms server frame like a mover: the simulated time decides where it is
static void PlatformTrace( void *, const float start[3], const float mins[3], const float maxs[3], const float end[3], int timeMs,
	coopSimTrace_t *out ) {
	float px = 300 - 100 * ( timeMs / 50 * 50 ) / 1000.0f;
	px = px < 0 ? 0 : px;
	coopSimTrace_t tr;
	FloorTrace( nullptr, start, mins, maxs, end, 0, &tr );
	// over the floor or the platform (the box's x extent overlaps), else nothing under
	const float lo = start[0] + mins[0] < end[0] + mins[0] ? start[0] + mins[0] : end[0] + mins[0];
	const float hi = start[0] + maxs[0] > end[0] + maxs[0] ? start[0] + maxs[0] : end[0] + maxs[0];
	const bool solidUnder = lo < 0 || ( hi > px && lo < px + 64 );
	if ( !solidUnder ) {
		memset( out, 0, sizeof( *out ) );
		out->fraction = 1;
		for ( int i = 0; i < 3; i++ ) out->endpos[i] = end[i];
		return;
	}
	*out = tr;
}

COOP_TEST( jumpsim_moving_platform_window ) {
	coopSimWorld_t w;
	CoopJumpSim_DefaultWorld( &w );
	w.trace = PlatformTrace;
	coopJumpPlan_t p;
	memset( &p, 0, sizeof( p ) );
	p.L = 0;
	p.holdMs = 50;
	p.speed = 120;
	p.to[0] = -16;
	p.failBelowZ = -200;
	const float feet[3] = { -80, 0, 0 };
	// a slow hop comes down ~60 past the edge ~1.2 s after the start: with no wait the platform is still far out (a fall);
	// a wait of a second or two brings it under the landing
	int landedAt = -1, fellAt = -1;
	for ( int delay = 0; delay <= 3000; delay += 100 ) {
		p.startDelayMs = delay;
		coopJumpResult_t r;
		CoopJumpSim_Run( &w, &p, feet, nullptr, &r );
		if ( r.result == COOPSIM_LANDED && r.land[2] > -1 && r.land[0] > 0 && landedAt < 0 ) {
			landedAt = delay;
		}
		if ( r.result == COOPSIM_FELL && fellAt < 0 ) {
			fellAt = delay;
		}
	}
	std::printf( "  platform: first landing on it with a wait of %d ms, first fall at %d ms\n", landedAt, fellAt );
	CHECK( landedAt >= 0 );
	CHECK( fellAt == 0 );			// no wait: the pit
	CHECK( landedAt >= 500 && landedAt <= 2500 );
}
