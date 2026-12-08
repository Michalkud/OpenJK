#include "coop_test.h"
#include "coop_script.h"

// kejim_base/cell_elevator: scriptrunner 397 runs it at 10000 and hands the lift 396 the block
// 'move up 2 s; wait 4000; move down 2 s' (affect FLUSH); its walk-in trigger is back on 2 s later.
enum { RUNNER = 397, LIFT = 396, START = 10000 };

static coopScriptEnt_t Lift( void ) {
	coopScriptEnt_t e = {};
	e.idleAtStart = 1;
	e.runBy = RUNNER;
	e.runAt = START;
	return e;
}

COOP_TEST( script_lift_waiting_at_the_top_holds_a_rerun ) {
	coopScriptEnt_t e = Lift();
	e.sequenceRuns = 1;			// its 'wait 4000': no task ID pending (the bug: the old check let the rerun through)
	CHECK( CoopScript_StillWorks( START + 4000, START, RUNNER, &e ) );
}
COOP_TEST( script_lift_moving_holds_a_rerun ) {
	coopScriptEnt_t e = Lift();
	e.taskPending = 1;			// its move down
	e.sequenceRuns = 1;			// and the wait for it
	CHECK( CoopScript_StillWorks( START + 5000, START, RUNNER, &e ) );
	e.sequenceRuns = 0;			// only the move
	CHECK( CoopScript_StillWorks( START + 5000, START, RUNNER, &e ) );
	e.idleAtStart = 0;			// busy when the run started, then handed this run's block (FLUSH): still this run's
	CHECK( CoopScript_StillWorks( START + 5000, START, RUNNER, &e ) );
}
COOP_TEST( script_lift_back_lets_the_rerun_go ) {
	coopScriptEnt_t e = Lift();		// trip done: nothing left to carry out
	CHECK( !CoopScript_StillWorks( START + 6100, START, RUNNER, &e ) );
}
COOP_TEST( script_unrelated_busy_entity_does_not_hold ) {
	coopScriptEnt_t e = Lift();
	e.sequenceRuns = 1;
	e.runBy = 500;				// another script's runner handed it its block (office_elevator's lift)
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, &e ) );
	e.runBy = LIFT;				// a script of its own (G_CoopScriptRunOn)
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, &e ) );
	e.runBy = -1;				// never handed anything
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, &e ) );
	e.runBy = RUNNER;
	e.runAt = START - 1;		// by an earlier run of this runner, before the last one started
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, &e ) );
}
COOP_TEST( script_old_rule_still_holds ) {
	coopScriptEnt_t e = {};
	e.idleAtStart = 1;
	e.taskPending = 1;			// kejim_post: a lift idle at the start moves for the run, nothing recorded who
	e.runBy = -1;
	CHECK( CoopScript_StillWorks( START + 1000, START, RUNNER, &e ) );
	e.idleAtStart = 0;			// it moved already when the run started
	CHECK( !CoopScript_StillWorks( START + 1000, START, RUNNER, &e ) );
}
COOP_TEST( script_runner_itself_still_running ) {
	coopScriptEnt_t e = {};
	e.idleAtStart = 1;
	e.runBy = RUNNER;			// the runner runs its own script (G_CoopScriptRunOn)
	e.runAt = START;
	e.sequenceRuns = 1;			// its 'wait 2000'
	CHECK( CoopScript_StillWorks( START + 1000, START, RUNNER, &e ) );
}
COOP_TEST( script_hold_ends_after_the_cap ) {
	coopScriptEnt_t e = Lift();
	e.sequenceRuns = 1;			// a block that loops for good
	CHECK( CoopScript_StillWorks( START + COOP_SCRIPT_RUN_MS - 1, START, RUNNER, &e ) );
	CHECK( !CoopScript_StillWorks( START + COOP_SCRIPT_RUN_MS, START, RUNNER, &e ) );
}
COOP_TEST( script_time_going_back_never_holds ) {
	coopScriptEnt_t e = Lift();		// a run from before a level change or a save load (level time starts over)
	e.sequenceRuns = 1;
	e.taskPending = 1;
	CHECK( !CoopScript_StillWorks( START - 1, START, RUNNER, &e ) );
	e.taskPending = 0;
	e.runAt = START + 9000;			// handed its block after 'now'
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, &e ) );
}
COOP_TEST( script_no_owner_no_new_rule ) {
	coopScriptEnt_t e = Lift();
	e.runBy = -1;
	e.sequenceRuns = 1;
	CHECK( !CoopScript_StillWorks( START + 4000, START, -1, &e ) );	// runonactivator with no activator
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, NULL ) );
}
COOP_TEST( script_affect_inside_affect_counts_for_the_outer_run ) {
	// the lift's block affects its doors: they count for the runner's run while the lift's block is recent
	CHECK_EQ( CoopScript_AffectRoot( START + 100, LIFT, RUNNER, START ), RUNNER );
	CHECK_EQ( CoopScript_AffectRoot( START + 100, RUNNER, RUNNER, START ), RUNNER );	// the runner's own affect
	CHECK_EQ( CoopScript_AffectRoot( START + 100, LIFT, -1, 0 ), LIFT );				// nothing gave the lift its commands
	CHECK_EQ( CoopScript_AffectRoot( START + COOP_SCRIPT_RUN_MS, LIFT, RUNNER, START ), LIFT );	// that was long ago
	CHECK_EQ( CoopScript_AffectRoot( START - 1, LIFT, RUNNER, START ), LIFT );		// level time started over
}
