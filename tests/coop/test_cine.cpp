#include "coop_test.h"
#include "coop_cine.h"

#include <cstring>

// ---------------------------------------------------------------- the game stands still for a video

static coopCineStillIn_t Still( int local, int peer, int now ) {
	coopCineStillIn_t in = {};
	in.local = local;
	in.peer = peer;
	in.now = now;
	in.maxMs = 300000;
	return in;
}

COOP_TEST( cine_still_while_either_machine_plays_a_video ) {
	coopCineStill_t s = {};
	coopCineStillIn_t in = Still( 0, 0, 0 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 0 );
	in = Still( 1, 0, 100 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 1 );		// the host's own video: as cl_paused in single player
	in = Still( 0, 1, 200 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 1 );		// the host skipped, the guest still watches: the story waits
	in = Still( 0, 0, 300 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 0 );		// both over
}

COOP_TEST( cine_still_one_skip_does_not_end_the_wait_for_the_other ) {
	coopCineStill_t s = {};
	coopCineStillIn_t in = Still( 1, 1, 0 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 1 );
	in = Still( 0, 1, 50 );								// the local player skipped, the partner watches
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 1 );
	in = Still( 0, 0, 90000 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 0 );
}

COOP_TEST( cine_still_time_limit_ends_it_until_the_videos_end ) {
	coopCineStill_t s = {};
	coopCineStillIn_t in = Still( 0, 1, 1000 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 1 );
	in = Still( 0, 1, 1000 + 299999 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 1 );
	in = Still( 0, 1, 1000 + 300000 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 0 );		// a partner that never reports its end cannot freeze the game
	in = Still( 0, 1, 1000 + 400000 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 0 );		// and it stays off
	in = Still( 0, 0, 1000 + 500000 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 0 );
	in = Still( 1, 0, 1000 + 600000 );
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 1 );		// a new video stands it still again
}

COOP_TEST( cine_still_without_a_limit_lasts_as_long_as_the_video ) {
	coopCineStill_t s = {};
	coopCineStillIn_t in = Still( 1, 0, 0 );
	in.maxMs = 0;
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 1 );
	in.now = 100000000;
	CHECK_EQ( CoopCineStill_Step( &s, &in ), 1 );
}

// ---------------------------------------------------------------- the texts of a skip

COOP_TEST( cine_skipper_hears_the_partner_still_watches ) {
	CHECK( CoopCine_SkipperText( 1 ) != NULL );
	CHECK( CoopCine_SkipperText( 0 ) == NULL );			// nobody else watches: nothing to say
}

COOP_TEST( cine_watcher_hears_the_partner_skipped_only_while_watching ) {
	CHECK( CoopCine_WatcherText( 1 ) != NULL );
	CHECK( CoopCine_WatcherText( 0 ) == NULL );			// our video is over too: it would only confuse
	CHECK( std::strcmp( CoopCine_SkipperText( 1 ), CoopCine_WatcherText( 1 ) ) != 0 );
}

// ---------------------------------------------------------------- the start hold

static coopCineHoldIn_t Hold( int now ) {
	coopCineHoldIn_t in = {};
	in.linked = 1;
	in.localReady = 1;
	in.guestIn = 0;
	in.trigger = 1;
	in.now = now;
	in.maxMs = 30000;
	return in;
}

COOP_TEST( cine_hold_waits_for_the_guest_while_a_cutscene_runs ) {
	coopCineHold_t h = {};
	CoopCineHold_Arm( &h, 1000, 30000 );
	coopCineHoldIn_t in = Hold( 1100 );
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 1 );
	in = Hold( 9000 );
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 1 );
	in.guestIn = 1;
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );		// the guest is in: both start together
	in.guestIn = 0;
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );		// and it does not come back for this map
}

COOP_TEST( cine_hold_needs_a_cutscene_or_a_video_to_hold ) {
	coopCineHold_t h = {};
	CoopCineHold_Arm( &h, 0, 30000 );
	coopCineHoldIn_t in = Hold( 100 );
	in.trigger = 0;
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );		// no cutscene: the host plays on while the guest loads, as before
	in.trigger = 1;
	in.now = 5000;
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 1 );		// one starts a moment later: it waits
}

COOP_TEST( cine_hold_times_out_after_the_map_load_and_says_so_once ) {
	coopCineHold_t h = {};
	CoopCineHold_Arm( &h, 1000, 30000 );
	coopCineHoldIn_t in = Hold( 30999 );
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 1 );
	CHECK_EQ( CoopCineHold_Waiting( &h, &in ), 1 );
	in = Hold( 31000 );
	CHECK_EQ( CoopCineHold_Waiting( &h, &in ), 0 );		// a video may start now
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );
	CHECK_EQ( CoopCineHold_TakeTimeout( &h ), 1 );
	CHECK_EQ( CoopCineHold_TakeTimeout( &h ), 0 );
	in = Hold( 40000 );
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );		// a guest that never arrives does not block for ever
}

COOP_TEST( cine_hold_time_counts_from_the_map_load_not_from_the_cutscene ) {
	coopCineHold_t h = {};
	CoopCineHold_Arm( &h, 0, 30000 );
	coopCineHoldIn_t in = Hold( 40000 );				// a cutscene 40 s into the map, the guest still missing
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );
}

COOP_TEST( cine_hold_never_before_the_hosts_own_client_is_in ) {
	coopCineHold_t h = {};
	CoopCineHold_Arm( &h, 0, 30000 );
	coopCineHoldIn_t in = Hold( 100 );
	in.localReady = 0;									// the host is still on its loading screen
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );
	CHECK_EQ( CoopCineHold_Waiting( &h, &in ), 1 );		// but a video still waits
	in.localReady = 1;
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 1 );
}

COOP_TEST( cine_hold_solo_and_no_link_play_unchanged ) {
	coopCineHold_t h = {};
	CoopCineHold_Arm( &h, 0, 30000 );
	coopCineHoldIn_t in = Hold( 100 );
	in.linked = 0;
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );
	CHECK_EQ( CoopCineHold_Waiting( &h, &in ), 0 );
	in.linked = 1;
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );		// a link that came up later does not start a hold
	coopCineHold_t off = {};
	CoopCineHold_Arm( &off, 0, 0 );						// coop_startHold 0: switched off
	in = Hold( 100 );
	CHECK_EQ( CoopCineHold_Step( &off, &in ), 0 );
	CHECK_EQ( CoopCineHold_Waiting( &off, &in ), 0 );
	coopCineHold_t never = {};							// never armed (a late join into a running map)
	CHECK_EQ( CoopCineHold_Step( &never, &in ), 0 );
}

COOP_TEST( cine_hold_arms_again_for_the_next_map ) {
	coopCineHold_t h = {};
	CoopCineHold_Arm( &h, 0, 30000 );
	coopCineHoldIn_t in = Hold( 100 );
	in.guestIn = 1;
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 0 );
	CoopCineHold_Arm( &h, 200000, 30000 );				// the next map
	in = Hold( 200100 );
	CHECK_EQ( CoopCineHold_Step( &h, &in ), 1 );
}
