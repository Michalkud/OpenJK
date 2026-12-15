#include "coop_test.h"
#include "coop_cutbuf.h"
#include <cmath>
#include <cstring>

COOP_TEST( cutbuf_hold_scales_with_rate ) {
	CHECK_EQ( CoopCutBuf_HoldHostMs( 100, 1.0 ), 100 );
	CHECK_EQ( CoopCutBuf_HoldHostMs( 100, 0.5 ), 50 );
	CHECK_EQ( CoopCutBuf_HoldHostMs( 100, 0.01 ), 5 );		// clamped to 0.05
	CHECK_EQ( CoopCutBuf_HoldHostMs( 100, 2.0 ), 100 );		// never more than D
	CHECK_EQ( CoopCutBuf_HoldHostMs( 0, 1.0 ), 0 );
}

COOP_TEST( cutbuf_frame_follows_slowmo_rate ) {	// issue #24: snapshots come per server frame
	CHECK_EQ( CoopCutBuf_FrameMs( 50, 1.0 ), 50 );
	CHECK_EQ( CoopCutBuf_FrameMs( 50, 2.0 ), 50 );		// fast-forward: unchanged
	CHECK_EQ( CoopCutBuf_FrameMs( 50, 0.5 ), 25 );
	CHECK_EQ( CoopCutBuf_FrameMs( 50, 0.25 ), 13 );		// 200 ms real before, now ~50
	CHECK_EQ( CoopCutBuf_FrameMs( 50, 0.01 ), 10 );		// never below the floor
	CHECK_EQ( CoopCutBuf_FrameMs( 5, 0.25 ), 5 );		// a frame already below it stays
}

COOP_TEST( cutbuf_stamp_roundtrip ) {
	char buf[64];
	CHECK_EQ( CoopCutBuf_Stamp( "g cam move", 12345, buf, sizeof( buf ) ), (int)strlen( "@12345 g cam move" ) );
	CHECK( !strcmp( buf, "@12345 g cam move" ) );
	int t = 0;
	const char *rest = CoopCutBuf_Unstamp( buf, &t );
	CHECK( !strcmp( rest, "g cam move" ) );
	CHECK_EQ( t, 12345 );
	const char *plain = "svcmd ct x";
	CHECK( CoopCutBuf_Unstamp( plain, &t ) == plain );
	CHECK_EQ( t, -1 );
	char tiny[8];
	CHECK_EQ( CoopCutBuf_Stamp( "g cam move", 12345, tiny, sizeof( tiny ) ), -1 );
	CHECK( CoopCutBuf_Unstamp( "@abc g x", &t ) != NULL && t == -1 );	// not a stamp
}

COOP_TEST( cutbuf_command_due ) {
	CHECK( CoopCutBuf_CommandDue( -1, 0, true, 0, 1100 ) );
	CHECK( CoopCutBuf_CommandDue( 1000, 0, false, 0, 1100 ) );
	CHECK( !CoopCutBuf_CommandDue( 1000, 999, true, 0, 1100 ) );
	CHECK( CoopCutBuf_CommandDue( 1000, 1000, true, 0, 1100 ) );
	CHECK( CoopCutBuf_CommandDue( 1000, 0, true, 1100, 1100 ) );
}

COOP_TEST( cutbuf_pick_frame ) {
	const int times[] = { 100, 150, 200 };
	CHECK_EQ( CoopCutBuf_PickFrame( times, 3, 99 ), -1 );
	CHECK_EQ( CoopCutBuf_PickFrame( times, 3, 150 ), 1 );
	CHECK_EQ( CoopCutBuf_PickFrame( times, 3, 260 ), 2 );
	CHECK_EQ( CoopCutBuf_PickFrame( times, 0, 260 ), -1 );
}

COOP_TEST( cutbuf_gap_fraction ) {
	CHECK( CoopCutBuf_GapFraction( 100, 200, 140, 50 ) < 0 );		// not yet a missing frame
	CHECK( std::fabs( CoopCutBuf_GapFraction( 100, 200, 150, 50 ) - 0.5f ) < 1e-5f );	// one frame lost
	CHECK( std::fabs( CoopCutBuf_GapFraction( 100, 200, 175, 50 ) - 0.75f ) < 1e-5f );
	CHECK( CoopCutBuf_GapFraction( 100, 200, 200, 50 ) < 0 );		// the next frame is due: apply it
}

COOP_TEST( cutbuf_bridge_skips_teleports_and_jumps ) {	// review: a lost frame at a cut must not slide an actor
	const float a[3] = { 0, 0, 0 }, near[3] = { 40, 30, 0 }, far[3] = { 400, 0, 0 };
	CHECK( CoopCutBuf_CanBridge( a, near, false ) );
	CHECK( !CoopCutBuf_CanBridge( a, near, true ) );		// the script teleported it
	CHECK( !CoopCutBuf_CanBridge( a, far, false ) );		// too far for one gap
}

COOP_TEST( cutbuf_delay_is_clamped ) {
	CHECK_EQ( CoopCutBuf_ClampDelay( -5 ), 0 );
	CHECK_EQ( CoopCutBuf_ClampDelay( 100 ), 100 );
	CHECK_EQ( CoopCutBuf_ClampDelay( 5000 ), COOP_CUTBUF_MAX_DELAY_MS );
}
