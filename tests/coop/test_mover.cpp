#include "coop_test.h"
#include "coop_mover.h"

// The guest's copy of a host mover in the middle of a move the guest already runs (same move, same start).
static coopMoverFollowIn_t Running( void ) {
	coopMoverFollowIn_t in = {};
	in.sameMove = 1;
	in.hostMoving = 1;
	return in;
}

COOP_TEST( mover_same_move_runs_on_here ) {
	coopMoverFollowIn_t in = Running();
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_KEEP_LOCAL );
}
COOP_TEST( mover_blocked_a_moment_does_not_jerk_ours ) {
	// 01a29004: the host's mover was blocked a frame or two and is moving again: its start moved on 100 ms
	coopMoverFollowIn_t in = Running();
	in.shiftMs = 100;
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_KEEP_LOCAL );
	in.shiftMs = COOP_MOVER_SHIFT_MS;
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_KEEP_LOCAL );
}
COOP_TEST( mover_blocked_on_the_host_holds_ours ) {
	// kejim_base cell_elevator 396: the lift came down onto Kyle's head on the host and stood there for 40 s;
	// the guest's ran on to the bottom, 65 units away. While the host's is blocked ours takes its start.
	coopMoverFollowIn_t in = Running();
	in.hostBlocked = 1;
	in.shiftMs = 50;			// the first blocked frame
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_TAKE_HOST );
	in.localBlocked = 1;		// held already: each of the host's snapshots would only twitch ours
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_KEEP_LOCAL );
	in.shiftMs = COOP_MOVER_SHIFT_MS + 1;	// but not when ours has drifted off
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_TAKE_HOST );
}
COOP_TEST( mover_long_block_we_missed_takes_the_hosts_start ) {
	// no snapshot we applied had the blocked flag, but the host's start moved on 23 s (or ours ran late)
	coopMoverFollowIn_t in = Running();
	in.shiftMs = 23150;
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_TAKE_HOST );
	in.shiftMs = COOP_MOVER_SHIFT_MS + 1;
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_TAKE_HOST );
	in.shiftMs = -( COOP_MOVER_SHIFT_MS + 1 );
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_TAKE_HOST );
}
COOP_TEST( mover_both_at_rest_stays ) {
	coopMoverFollowIn_t in = {};
	in.sameMove = 1;
	in.hostBlocked = 1;			// a flag left from the host's last blocked frame: nothing moves
	in.shiftMs = 30000;
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_KEEP_LOCAL );
}
COOP_TEST( mover_host_arrived_first_ours_gets_there ) {
	coopMoverFollowIn_t in = {};
	in.endsAtHostRest = 1;		// the host's at rest at our move's end
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_KEEP_LOCAL );
	in.endsAtHostRest = 0;		// at rest somewhere else: placed there (G_Coop_ApplyEntity)
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_TAKE_HOST );
}
COOP_TEST( mover_hold_ignores_a_clock_jump ) {
	CHECK_EQ( CoopMover_HoldPush( 16 ), 16 );
	CHECK_EQ( CoopMover_HoldPush( 2500 ), COOP_MOVER_HOLD_MAX_MS );
}
COOP_TEST( mover_new_move_is_taken ) {
	coopMoverFollowIn_t in = {};
	in.hostMoving = 1;			// another base or delta: the host started a new move
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_TAKE_HOST );
	in.hostBlocked = 1;
	CHECK_EQ( CoopMover_Follow( &in ), COOP_MOVER_TAKE_HOST );
}

COOP_TEST( mover_block_held_for_a_moment_while_the_move_is_the_same ) {
	// issue #29: the guest holds its copy of a door closing on its player until the host's reversal is here
	CHECK_EQ( CoopMover_BlockHeld( 5000, 5000, 1 ), 1 );
	CHECK_EQ( CoopMover_BlockHeld( 5000 + COOP_MOVER_BLOCK_HOLD_MS - 1, 5000, 1 ), 1 );
	CHECK_EQ( CoopMover_BlockHeld( 5000 + COOP_MOVER_BLOCK_HOLD_MS, 5000, 1 ), 0 );	// then the push is tried again
}
COOP_TEST( mover_block_hold_ends_when_the_host_reverses_it ) {
	CHECK_EQ( CoopMover_BlockHeld( 5100, 5000, 0 ), 0 );		// a new move: the door opens, ours runs it
}
COOP_TEST( mover_block_hold_never_started_or_old_clock ) {
	CHECK_EQ( CoopMover_BlockHeld( 100, 0, 1 ), 0 );			// nothing held (the table starts at 0)
	CHECK_EQ( CoopMover_BlockHeld( 100, 90000, 1 ), 0 );		// a held time from the level before
}
COOP_TEST( mover_block_report_acted_on_once_per_gap ) {
	CHECK_EQ( CoopMover_BlockMayAct( 5000, 0 ), 1 );
	CHECK_EQ( CoopMover_BlockMayAct( 5300, 5000 ), 0 );			// the guest's resend while the reversal is on its way
	CHECK_EQ( CoopMover_BlockMayAct( 5000 + COOP_MOVER_BLOCK_GAP_MS, 5000 ), 1 );
	CHECK_EQ( CoopMover_BlockMayAct( 100, 90000 ), 1 );			// a new level's clock
}

COOP_TEST( mover_side_exits_nearest_side_first ) {
	// a dock lift platform 128 x 128 (absmin/absmax padded by 1); our player (box -15..15) stands in its -x half
	const float pmins[3] = { -15, -15, -24 }, pmaxs[3] = { 15, 15, 40 };
	const float absmin[3] = { 99, 199, -330 }, absmax[3] = { 229, 329, -300 };
	const float org[3] = { 120, 260, -310 };
	float out[4][2];
	CHECK_EQ( CoopMover_SideExits( org, pmins, pmaxs, absmin, absmax, out ), 4 );
	CHECK_EQ( out[0][0], 99 - 15 - 1 );		// -x is nearest: 21 units
	CHECK_EQ( out[0][1], 260 );
	// each spot puts the box clear of the platform's bounds
	for ( int i = 0; i < 4; i++ ) {
		const bool clear = out[i][0] + pmaxs[0] < absmin[0] || out[i][0] + pmins[0] > absmax[0]
			|| out[i][1] + pmaxs[1] < absmin[1] || out[i][1] + pmins[1] > absmax[1];
		CHECK( clear );
	}
	// the farthest is +x: 229 + 15 + 1 = 245, 125 units
	CHECK_EQ( out[3][0], 245 );
}
COOP_TEST( mover_side_exits_keep_the_other_axis ) {
	const float pmins[3] = { -15, -15, -24 }, pmaxs[3] = { 15, 15, 40 };
	const float absmin[3] = { 0, 0, 0 }, absmax[3] = { 100, 100, 10 };
	const float org[3] = { 50, 3, 5 };		// near the -y edge
	float out[4][2];
	CoopMover_SideExits( org, pmins, pmaxs, absmin, absmax, out );
	CHECK_EQ( out[0][0], 50 );				// -y: x stays
	CHECK_EQ( out[0][1], 0 - 15 - 1 );
}

COOP_TEST( mover_sweep_step_is_a_rotators_frame ) {
	const float step[3] = { 6.25f, 0, 0 };			// cairn_reactor's *43: 125 deg/s, a 50 ms frame
	const float back[3] = { 0, -2.5f, 0 };			// *44: -50 deg/s
	const float none[3] = { 0, 0, 0 };
	const float jump[3] = { 0, 90.0f, 0 };			// the angle jumped (first frame of a copy, a clock jump)
	const float jumpBack[3] = { 0, 0, -45.0f };
	CHECK_EQ( CoopMover_SweepIsStep( step ), 1 );
	CHECK_EQ( CoopMover_SweepIsStep( back ), 1 );
	CHECK_EQ( CoopMover_SweepIsStep( none ), 0 );	// not turning: nothing swung into him
	CHECK_EQ( CoopMover_SweepIsStep( jump ), 0 );
	CHECK_EQ( CoopMover_SweepIsStep( jumpBack ), 0 );
}
