#include "coop_test.h"
#include "coop_pause.h"

#include <cstring>

static coopPauseIn_t In( int local, int partner, int now ) {
	coopPauseIn_t in = {};
	in.localMenu = local;
	in.partnerMenu = partner;
	in.now = now;
	in.maxMs = 120000;
	return in;
}

COOP_TEST( pause_stands_while_either_menu_is_open ) {
	coopPause_t s = {};
	coopPauseIn_t in = In( 0, 0, 0 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );
	in = In( 1, 0, 100 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );		// the host's own menu
	in = In( 0, 0, 200 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );
	in = In( 0, 1, 300 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );		// the guest's menu
}

COOP_TEST( pause_ends_when_the_last_menu_closes ) {
	coopPause_t s = {};
	coopPauseIn_t in = In( 1, 1, 0 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );
	in = In( 0, 1, 50 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );		// both were in: it goes on until the last one closes
	in = In( 0, 0, 100 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );
}

COOP_TEST( pause_loading_is_no_pause ) {
	coopPause_t s = {};
	coopPauseIn_t in = In( 0, 1, 0 );
	in.loading = 1;
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );
	in.loading = 0;
	in.now = 10;
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );		// the load is over and the menu is still open
}

COOP_TEST( pause_time_limit_ends_it_until_the_menus_close ) {
	coopPause_t s = {};
	coopPauseIn_t in = In( 0, 1, 1000 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );
	in.now = 1000 + 119999;
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );
	in.now = 1000 + 120000;
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );		// one player cannot freeze the other for good
	in.now += 5000;
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );		// and it does not start again by itself
	in = In( 0, 0, 200000 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );
	in = In( 0, 1, 200100 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );		// a new menu pauses again, with a new limit
	in.now = 200100 + 119999;
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );
}

COOP_TEST( pause_resume_command_ends_it ) {
	coopPause_t s = {};
	coopPauseIn_t in = In( 0, 1, 0 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );
	in.resume = 1;
	in.now = 500;
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );
	in.resume = 0;
	in.now = 600;
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );
}

COOP_TEST( pause_no_limit_when_zero ) {
	coopPause_t s = {};
	coopPauseIn_t in = In( 1, 0, 0 );
	in.maxMs = 0;
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );
	in.now = 100000000;
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );
}

COOP_TEST( pause_texts_are_plain_ascii ) {
	for ( const char *t : { CoopPause_PartnerText(), CoopPause_EndedText() } ) {
		CHECK( t && t[0] );
		for ( const char *p = t; *p; p++ ) {
			CHECK( (unsigned char)*p < 128 );
		}
	}
}

// issue #28: the datapad (Tab) does not pause co-op, the Esc menu does
COOP_TEST( pause_menu_open_esc_menu_counts ) {
	CHECK_EQ( CoopPause_MenuOpen( 1, 1, 0, 0 ), 1 );		// cl_paused + UI catcher, the datapad flag is off
}

COOP_TEST( pause_menu_open_datapad_does_not_count ) {
	CHECK_EQ( CoopPause_MenuOpen( 1, 1, 1, 0 ), 0 );		// even if something left cl_paused at 1
	CHECK_EQ( CoopPause_MenuOpen( 0, 1, 1, 0 ), 0 );		// the datapad over a running game
}

COOP_TEST( pause_menu_open_needs_pause_and_catcher ) {
	CHECK_EQ( CoopPause_MenuOpen( 0, 1, 0, 0 ), 0 );		// the console / nothing
	CHECK_EQ( CoopPause_MenuOpen( 1, 0, 0, 0 ), 0 );		// the partner's pause held on this machine
	CHECK_EQ( CoopPause_MenuOpen( 1, 1, 0, 1 ), 0 );		// an in-game cinematic
}

COOP_TEST( pause_datapad_does_not_stand_the_game_still ) {
	coopPause_t s = {};
	coopPauseIn_t in = In( CoopPause_MenuOpen( 0, 1, 1, 0 ), 0, 0 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );				// host: datapad open
	in = In( CoopPause_MenuOpen( 0, 0, 0, 0 ), 0, 100 );
	in.partnerMenu = CoopPause_MenuOpen( 0, 1, 1, 0 );		// the guest's datapad (it reports no menu)
	CHECK_EQ( CoopPause_Step( &s, &in ), 0 );
	in = In( CoopPause_MenuOpen( 1, 1, 0, 0 ), 0, 200 );
	CHECK_EQ( CoopPause_Step( &s, &in ), 1 );				// the Esc menu does
}
