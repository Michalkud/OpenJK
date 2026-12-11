#include "coop_test.h"
#include "coop_deathcam.h"
#include <math.h>
#include <string.h>

COOP_TEST( deathcam_off_alive_solo_or_disabled ) {
	CHECK_EQ( CoopDeathCam_Mode( 0, 1, 1, 5000, 1, 0, 0 ), COOP_DEATHCAM_OFF );	// single player unchanged
	CHECK_EQ( CoopDeathCam_Mode( 1, 0, 1, 5000, 1, 0, 0 ), COOP_DEATHCAM_OFF );
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 0, 5000, 1, 0, 0 ), COOP_DEATHCAM_OFF );	// respawned: back at once
}
COOP_TEST( deathcam_holds_the_death_view_first ) {
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 1, 0, 1, 0, 0 ), COOP_DEATHCAM_DEATH );
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 1, COOP_DEATHCAM_HOLD_MS - 1, 1, 0, 0 ), COOP_DEATHCAM_DEATH );
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 1, -1, 1, 0, 0 ), COOP_DEATHCAM_DEATH );
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 1, COOP_DEATHCAM_HOLD_MS, 1, 0, 0 ), COOP_DEATHCAM_FOLLOW );
}
COOP_TEST( deathcam_no_follow_without_a_living_partner ) {
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 1, 5000, 0, 0, 0 ), COOP_DEATHCAM_DEATH );
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 1, 5000, 1, 0, 1 ), COOP_DEATHCAM_DEATH );	// a camera entity has the view
}
COOP_TEST( deathcam_cutscene_wins ) {
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 1, 5000, 1, 1, 0 ), COOP_DEATHCAM_CUTSCENE );
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 1, 5000, 0, 1, 0 ), COOP_DEATHCAM_CUTSCENE );
	CHECK_EQ( CoopDeathCam_Mode( 1, 1, 0, 5000, 1, 1, 0 ), COOP_DEATHCAM_OFF );
}

static float Dist( const float a[3], const float b[3] ) {
	const float d[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
	return sqrtf( d[0] * d[0] + d[1] * d[1] + d[2] * d[2] );
}

COOP_TEST( deathcam_behind_and_above_the_partner ) {
	const float org[3] = { 100, 200, 0 };
	const float level[3] = { 0, 90, 0 };	// looking along +y
	float focus[3], eye[3], ang[3];
	CoopDeathCam_Ideal( org, level, focus, eye, ang );
	CHECK( fabsf( eye[0] - 100 ) < 0.01f );
	CHECK( fabsf( eye[1] - ( 200 - COOP_DEATHCAM_RANGE ) ) < 0.01f );		// behind
	CHECK( eye[2] > focus[2] && focus[2] > org[2] );							// above
	CHECK( fabsf( ang[1] - 90 ) < 0.01f && ang[2] == 0.0f );					// looking where the partner looks
	const float down[3] = { 30, 90, 0 };
	float eyeDown[3];
	CoopDeathCam_Ideal( org, down, focus, eyeDown, ang );
	CHECK( eyeDown[2] > eye[2] );			// looking down lifts the camera
	const float steep[3] = { 89, 0, 0 };
	CoopDeathCam_Ideal( org, steep, focus, eye, ang );
	CHECK( fabsf( ang[0] - COOP_DEATHCAM_PITCH_MAX ) < 0.01f );
	const float up[3] = { 300, 0, 0 };		// -60 as the engine keeps it
	CoopDeathCam_Ideal( org, up, focus, eye, ang );
	CHECK( fabsf( ang[0] - COOP_DEATHCAM_PITCH_MIN ) < 0.01f );
	CHECK( Dist( eye, focus ) > COOP_DEATHCAM_RANGE - COOP_DEATHCAM_LIFT );	// the lift is straight up, the range along the view
}

COOP_TEST( deathcam_smoothing_is_frame_rate_independent ) {
	const float ideal[3] = { 100, 0, 0 };
	float a[3] = { 0, 0, 0 }, b[3] = { 0, 0, 0 };
	for ( int i = 0; i < 10; i++ ) {
		CoopDeathCam_Smooth( a, ideal, 10, COOP_DEATHCAM_POS_TAU_MS, 0 );
	}
	for ( int i = 0; i < 2; i++ ) {
		CoopDeathCam_Smooth( b, ideal, 50, COOP_DEATHCAM_POS_TAU_MS, 0 );
	}
	CHECK( fabsf( a[0] - b[0] ) < 0.01f );
	CHECK( a[0] > 50 && a[0] < 100 );
	float c[3] = { 0, 0, 0 };
	CoopDeathCam_Smooth( c, ideal, 0, COOP_DEATHCAM_POS_TAU_MS, 0 );
	CHECK( c[0] == 0.0f );					// paused
	CoopDeathCam_Smooth( c, ideal, 16, COOP_DEATHCAM_POS_TAU_MS, 1 );
	CHECK( c[0] == 100.0f );				// snap
	const float far[3] = { 100 + COOP_DEATHCAM_SNAP_DIST + 1, 0, 0 };
	CoopDeathCam_Smooth( c, far, 16, COOP_DEATHCAM_POS_TAU_MS, 0 );
	CHECK( c[0] == far[0] );				// a teleport: no slide across the map
}

COOP_TEST( deathcam_angles_go_the_short_way ) {
	float cur[3] = { 0, 350, 0 };
	const float ideal[3] = { 0, 10, 0 };
	CoopDeathCam_SmoothAngles( cur, ideal, 16, COOP_DEATHCAM_ANG_TAU_MS, 0 );
	CHECK( cur[1] > 350 || cur[1] < 10 );	// through 0, not back through 180
	for ( int i = 0; i < 200; i++ ) {
		CoopDeathCam_SmoothAngles( cur, ideal, 16, COOP_DEATHCAM_ANG_TAU_MS, 0 );
	}
	CHECK( fabsf( cur[1] - 10 ) < 0.01f );
	float s[3] = { 0, 0, 0 };
	const float to[3] = { -20, 270, 0 };
	CoopDeathCam_SmoothAngles( s, to, 16, COOP_DEATHCAM_ANG_TAU_MS, 1 );
	CHECK( fabsf( s[0] - 340 ) < 0.01f && fabsf( s[1] - 270 ) < 0.01f );
}

COOP_TEST( deathcam_text ) {
	char buf[64];
	CHECK( !strcmp( CoopDeathCam_Text( COOP_DEATHCAM_FOLLOW, 7, buf, sizeof( buf ) ), "Sledujes partnera - respawn za 7 s" ) );
	CHECK( !strcmp( CoopDeathCam_Text( COOP_DEATHCAM_FOLLOW, 0, buf, sizeof( buf ) ), "Sledujes partnera" ) );
	CHECK( !strcmp( CoopDeathCam_Text( COOP_DEATHCAM_DEATH, 9, buf, sizeof( buf ) ), "Respawn za 9 s" ) );
	CHECK( !strcmp( CoopDeathCam_Text( COOP_DEATHCAM_DEATH, -1, buf, sizeof( buf ) ), "" ) );		// both dead
	CHECK( !strcmp( CoopDeathCam_Text( COOP_DEATHCAM_DEATH, 0, buf, sizeof( buf ) ), "" ) );		// never "za 0 s"
	CHECK( !strcmp( CoopDeathCam_Text( COOP_DEATHCAM_CUTSCENE, 5, buf, sizeof( buf ) ), "" ) );
	CHECK( !strcmp( CoopDeathCam_Text( COOP_DEATHCAM_OFF, 5, buf, sizeof( buf ) ), "" ) );
	for ( const char *p = CoopDeathCam_Text( COOP_DEATHCAM_FOLLOW, 10, buf, sizeof( buf ) ); *p; p++ ) {
		CHECK( (unsigned char)*p < 128 );
	}
}
