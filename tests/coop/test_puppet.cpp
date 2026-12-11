#include "coop_test.h"
#include "coop_puppet.h"
#include <math.h>

static coopPuppetState_t State( float x, float vx, int time ) {
	coopPuppetState_t s = {};
	s.origin[0] = x;
	s.velocity[0] = vx;
	s.time = time;
	return s;
}

// The partner runs at 300 u/s. Its game makes a state every 50 ms; a packet goes every 33 ms with the newest one,
// so they come 33 or 66 ms apart. We draw at 60 fps: the body moves on every frame, never back, never jumps.
COOP_TEST( puppet_steady_run_moves_smoothly ) {
	coopPuppetDraw_t d;
	CoopPuppet_Reset( &d );
	const float speed = 300.0f;
	int sent = -1, nextPacket = 0, pending = -1, arrive = 0;
	float last = 0.0f, maxStep = 0.0f, minStep = 1e9f, maxLag = 0.0f;
	int frames = 0;
	for ( int now = 0; now < 3000; now++ ) {
		if ( now == nextPacket ) {
			const int newest = now / 50 * 50;	// the partner's newest game frame
			if ( newest != sent ) {
				sent = newest;
				pending = newest;
				arrive = now + 2;				// LAN
			}
			nextPacket += 33;
		}
		if ( pending >= 0 && now == arrive ) {
			coopPuppetState_t s = State( speed * pending / 1000.0f, speed, now );
			CoopPuppet_Take( &d, &s, now );
			pending = -1;
		}
		if ( now % 16 == 0 && d.valid ) {
			float o[3], a[3];
			CoopPuppet_Draw( &d, now, o, a );
			if ( frames++ > 10 ) {
				const float step = o[0] - last;
				maxStep = step > maxStep ? step : maxStep;
				minStep = step < minStep ? step : minStep;
				const float lag = speed * now / 1000.0f - o[0];
				maxLag = fabsf( lag ) > maxLag ? fabsf( lag ) : maxLag;
			}
			last = o[0];
		}
	}
	// 4.8 units a frame on average
	CHECK( minStep > 0.5f );
	CHECK( maxStep < 9.0f );
	CHECK( maxLag < 30.0f );	// the lerp path trailed by 115 ms (35 units)
}

COOP_TEST( puppet_new_state_does_not_pop ) {
	coopPuppetDraw_t d;
	CoopPuppet_Reset( &d );
	coopPuppetState_t s = State( 0.0f, 300.0f, 0 );
	CoopPuppet_Take( &d, &s, 0 );
	float o[3], a[3], o2[3];
	CoopPuppet_Draw( &d, 40, o, a );
	CHECK( fabsf( o[0] - 12.0f ) < 0.01f );		// 40 ms on at 300 u/s
	s = State( 30.0f, 300.0f, 40 );				// 18 units further than drawn
	CoopPuppet_Take( &d, &s, 40 );
	CoopPuppet_Draw( &d, 40, o2, a );
	CHECK( fabsf( o2[0] - o[0] ) < 0.01f );		// the same place in this frame
	CoopPuppet_Draw( &d, 40 + COOP_PUPPET_BLEND_MS, o2, a );
	CHECK( fabsf( o2[0] - ( 30.0f + 300.0f * COOP_PUPPET_EXTRAP_MS / 1000.0f ) ) < 0.01f );	// caught up
}

COOP_TEST( puppet_extrapolation_is_capped ) {
	coopPuppetState_t s = State( 0.0f, 300.0f, 0 );
	float o[3];
	CoopPuppet_Extrapolate( &s, 1000, nullptr, o );
	CHECK( fabsf( o[0] - 300.0f * COOP_PUPPET_EXTRAP_MS / 1000.0f ) < 0.01f );
	s.noExtrap = 1;		// on a lift: the lift carries the partner here too
	CoopPuppet_Extrapolate( &s, 50, nullptr, o );
	CHECK( o[0] == 0.0f );
	s.noExtrap = 0;
	s.gravity = 800.0f;
	CoopPuppet_Extrapolate( &s, 50, nullptr, o );
	CHECK( fabsf( o[2] + 1.0f ) < 0.01f );		// 0.5 * 800 * 0.05^2
}

COOP_TEST( puppet_teleport_snaps ) {
	coopPuppetDraw_t d;
	CoopPuppet_Reset( &d );
	coopPuppetState_t s = State( 0.0f, 0.0f, 0 );
	CoopPuppet_Take( &d, &s, 0 );
	float o[3], a[3];
	CoopPuppet_Draw( &d, 16, o, a );
	s = State( 100.0f, 0.0f, 20 );
	s.teleportBit = 1;							// a trigger_teleport, even a short one
	CoopPuppet_Take( &d, &s, 20 );
	CoopPuppet_Draw( &d, 20, o, a );
	CHECK( o[0] == 100.0f );
	s = State( 1000.0f, 0.0f, 40 );				// a respawn far away, bit unchanged
	s.teleportBit = 1;
	CoopPuppet_Take( &d, &s, 40 );
	CoopPuppet_Draw( &d, 40, o, a );
	CHECK( o[0] == 1000.0f );
	s = State( 1100.0f, 0.0f, 1000 );			// not drawn for a while (out of view)
	s.teleportBit = 1;
	CoopPuppet_Take( &d, &s, 1000 );
	CoopPuppet_Draw( &d, 1000, o, a );
	CHECK( o[0] == 1100.0f );
}

COOP_TEST( puppet_turn_blends_the_short_way ) {
	coopPuppetDraw_t d;
	CoopPuppet_Reset( &d );
	coopPuppetState_t s = State( 0.0f, 0.0f, 0 );
	s.angles[1] = 170.0f;
	CoopPuppet_Take( &d, &s, 0 );
	float o[3], a[3];
	CoopPuppet_Draw( &d, 10, o, a );
	s.angles[1] = -170.0f;
	s.time = 20;
	CoopPuppet_Take( &d, &s, 20 );
	CoopPuppet_Draw( &d, 20 + COOP_PUPPET_BLEND_MS / 2, o, a );
	CHECK( fabsf( a[1] - ( -170.0f - 10.0f ) ) < 0.01f );		// halfway through 20 degrees, across 180
}

COOP_TEST( anim_restart_replays_a_repeated_swing ) {
	// a 400 ms swing, then the same swing again: 380 left 50 ms after the second started
	CHECK_EQ( CoopAnim_Restarted( 5, 5, 0, 380, 50 ), 1 );
	CHECK_EQ( CoopAnim_Restarted( 5, 5, 100, 380, 50 ), 1 );	// started again before the first ended
	CHECK_EQ( CoopAnim_Restarted( 5, 5, 300, 380, 100 ), 1 );
	CHECK_EQ( CoopAnim_Restarted( 5, 5, 300, 250, 50 ), 0 );		// the same swing running on
	CHECK_EQ( CoopAnim_Restarted( 5, 5, 300, 300, 0 ), 0 );
	CHECK_EQ( CoopAnim_Restarted( 5, 5, 0, 0, 50 ), 0 );			// a looping walk: no timer
	CHECK_EQ( CoopAnim_Restarted( 5, 5, 0, 100, 50 ), 0 );		// a knockdown held 100 ms more
	CHECK_EQ( CoopAnim_Restarted( 5, 6, 0, 380, 50 ), 0 );		// another anim: set anyway
	CHECK_EQ( CoopAnim_Restarted( 5, 5, -1, 380, 50 ), 0 );
	CHECK_EQ( CoopAnim_Restarted( 5, 5, 300, 380, -5 ), 0 );		// the clock went back: unknown, 80 up is a top-up
	CHECK_EQ( CoopAnim_Restarted( 5, 5, 0, 380, 5000 ), 1 );		// after a long still while
}

static int g_clipGrounded = -1;
static void ClipRecord( const float from[3], float to[3], int grounded ) {
	(void)from;
	(void)to;
	g_clipGrounded = grounded;
}

COOP_TEST( puppet_clip_steps_only_when_walking ) {
	// on the ground the clip may step up and down stairs; in the air it must not climb ledges
	coopPuppetState_t s = State( 0.0f, 300.0f, 0 );
	float o[3];
	CoopPuppet_Extrapolate( &s, 50, ClipRecord, o );
	CHECK_EQ( g_clipGrounded, 1 );
	s.gravity = 800.0f;
	CoopPuppet_Extrapolate( &s, 50, ClipRecord, o );
	CHECK_EQ( g_clipGrounded, 0 );
}
