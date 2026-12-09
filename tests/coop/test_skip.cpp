#include "coop_test.h"
#include "coop_skip.h"

// bespin_platform cin22: cinematic22_start turns the camera on and waits 400 ms; cinematic22 then names
// cinematic22_skip. Both bots pressed within those 400 ms (live run 20261209-073335-63026): a bare fast-forward.

COOP_TEST( skip_named_after_a_bare_skip_runs_once ) {
	coopSkip_t s = {};
	CoopSkip_Begin( &s, 0 );					// pressed before the cutscene named its skip script
	CHECK( !CoopSkip_TakeDue( &s, 1, 1 ) );		// nothing named yet: fast-forward only
	CoopSkip_ScriptNamed( &s, 1, 1, "cinematics/cinematic22_skip" );
	CHECK( CoopSkip_TakeDue( &s, 1, 1 ) );		// the next frame runs it
	CHECK( !CoopSkip_TakeDue( &s, 1, 1 ) );		// once
	CoopSkip_ScriptNamed( &s, 1, 1, "cinematics/other_skip" );
	CHECK( !CoopSkip_TakeDue( &s, 1, 1 ) );		// the skip is spent: a later name is the cutscene's business
}

COOP_TEST( skip_that_began_with_a_script_is_left_alone ) {
	coopSkip_t s = {};
	CoopSkip_Begin( &s, 1 );					// the stock skip ran the named script itself
	CoopSkip_ScriptNamed( &s, 1, 1, "cinematics/next_skip" );	// a chained cutscene names its own
	CHECK( !CoopSkip_TakeDue( &s, 1, 1 ) );
}

COOP_TEST( skip_cleared_script_does_not_count ) {
	coopSkip_t s = {};
	CoopSkip_Begin( &s, 0 );
	CoopSkip_ScriptNamed( &s, 1, 1, "" );		// SET_CINEMATIC_SKIPSCRIPT NULL: still nothing to run
	CHECK( !CoopSkip_TakeDue( &s, 1, 1 ) );
	CoopSkip_ScriptNamed( &s, 1, 1, "cinematics/cinematic22_skip" );
	CHECK( CoopSkip_TakeDue( &s, 1, 1 ) );
}

COOP_TEST( skip_no_skip_going_on_runs_nothing ) {
	coopSkip_t s = {};
	CoopSkip_ScriptNamed( &s, 0, 1, "cinematics/cinematic22_skip" );	// nobody pressed: the cutscene plays
	CHECK( !CoopSkip_TakeDue( &s, 0, 1 ) );
	CoopSkip_Begin( &s, 0 );
	CoopSkip_End( &s );							// a second press stopped the skip
	CoopSkip_ScriptNamed( &s, 0, 1, "cinematics/cinematic22_skip" );
	CHECK( !CoopSkip_TakeDue( &s, 0, 1 ) );
}

COOP_TEST( skip_due_dropped_when_skip_or_camera_ended ) {
	coopSkip_t s = {};
	CoopSkip_Begin( &s, 0 );
	CoopSkip_ScriptNamed( &s, 1, 1, "cinematics/cinematic22_skip" );
	CHECK( !CoopSkip_TakeDue( &s, 1, 0 ) );		// the camera went off before the frame: not run
	CHECK( !CoopSkip_TakeDue( &s, 1, 1 ) );		// and not later either
	CoopSkip_Begin( &s, 0 );
	CoopSkip_ScriptNamed( &s, 1, 0, "cinematics/cinematic22_skip" );	// named outside a cutscene
	CHECK( !CoopSkip_TakeDue( &s, 1, 1 ) );
}
