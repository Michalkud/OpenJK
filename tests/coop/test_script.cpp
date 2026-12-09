#include "coop_test.h"
#include "coop_script.h"

#include <string.h>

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
	CHECK( CoopScript_StillWorks( START + 4000, START, RUNNER, RUNNER, LIFT, &e ) );
}
COOP_TEST( script_lift_moving_holds_a_rerun ) {
	coopScriptEnt_t e = Lift();
	e.taskPending = 1;			// its move down
	e.sequenceRuns = 1;			// and the wait for it
	CHECK( CoopScript_StillWorks( START + 5000, START, RUNNER, RUNNER, LIFT, &e ) );
	e.sequenceRuns = 0;			// only the move
	CHECK( CoopScript_StillWorks( START + 5000, START, RUNNER, RUNNER, LIFT, &e ) );
	e.idleAtStart = 0;			// busy when the run started, then handed this run's block (FLUSH): still this run's
	CHECK( CoopScript_StillWorks( START + 5000, START, RUNNER, RUNNER, LIFT, &e ) );
}
COOP_TEST( script_lift_back_lets_the_rerun_go ) {
	coopScriptEnt_t e = Lift();		// trip done: nothing left to carry out
	CHECK( !CoopScript_StillWorks( START + 6100, START, RUNNER, RUNNER, LIFT, &e ) );
}
COOP_TEST( script_unrelated_busy_entity_does_not_hold ) {
	coopScriptEnt_t e = Lift();
	e.sequenceRuns = 1;
	e.runBy = 500;				// another script's runner handed it its block (office_elevator's lift)
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, RUNNER, LIFT, &e ) );
	e.runBy = LIFT;				// a script of its own (G_CoopScriptRunOn)
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, RUNNER, LIFT, &e ) );
	e.runBy = -1;				// never handed anything
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, RUNNER, LIFT, &e ) );
	e.runBy = RUNNER;
	e.runAt = START - 1;		// by an earlier run of this runner, before the last one started
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, RUNNER, LIFT, &e ) );
}
COOP_TEST( script_old_rule_still_holds ) {
	coopScriptEnt_t e = {};
	e.idleAtStart = 1;
	e.taskPending = 1;			// kejim_post: a lift idle at the start moves for the run, nothing recorded who
	e.runBy = -1;
	CHECK( CoopScript_StillWorks( START + 1000, START, RUNNER, RUNNER, LIFT, &e ) );
	e.idleAtStart = 0;			// it moved already when the run started
	CHECK( !CoopScript_StillWorks( START + 1000, START, RUNNER, RUNNER, LIFT, &e ) );
}
COOP_TEST( script_runner_body_holds_only_its_own_reuse ) {
	// the runner's own script body (its 'wait 2000', an endless loop) holds no other runner of the same script name:
	// they would lose their one-shot uses (bespin_undercity/updraft, doom_detention/hangarlift_end)
	coopScriptEnt_t e = {};
	e.idleAtStart = 1;
	e.runBy = RUNNER;			// the runner runs its own script (G_CoopScriptRunOn)
	e.runAt = START;
	e.sequenceRuns = 1;
	CHECK( !CoopScript_StillWorks( START + 1000, START, RUNNER, 1348, RUNNER, &e ) );
	// a use of the same runner waits: a second copy queues behind the first on its sequencer and flushes the lift
	// mid-trip when the first ends (in the frame a run starts, its affect has not been carried out yet)
	CHECK( CoopScript_StillWorks( START, START, RUNNER, RUNNER, RUNNER, &e ) );
	CHECK( CoopScript_StillWorks( START + 1000, START, RUNNER, RUNNER, RUNNER, &e ) );
	e.sequenceRuns = 0;			// its body is done
	CHECK( !CoopScript_StillWorks( START + 2100, START, RUNNER, RUNNER, RUNNER, &e ) );
	e.sequenceRuns = 1;
	e.runAt = START - 1;		// busy with an older run of its own
	CHECK( !CoopScript_StillWorks( START + 1000, START, RUNNER, RUNNER, RUNNER, &e ) );
}
COOP_TEST( script_hold_ends_after_the_cap ) {
	coopScriptEnt_t e = Lift();
	e.sequenceRuns = 1;			// a block that loops for good
	CHECK( CoopScript_StillWorks( START + COOP_SCRIPT_RUN_MS - 1, START, RUNNER, RUNNER, LIFT, &e ) );
	CHECK( !CoopScript_StillWorks( START + COOP_SCRIPT_RUN_MS, START, RUNNER, RUNNER, LIFT, &e ) );
}
COOP_TEST( script_time_going_back_never_holds ) {
	coopScriptEnt_t e = Lift();		// a run from before a level change or a save load (level time starts over)
	e.sequenceRuns = 1;
	e.taskPending = 1;
	CHECK( !CoopScript_StillWorks( START - 1, START, RUNNER, RUNNER, LIFT, &e ) );
	e.taskPending = 0;
	e.runAt = START + 9000;			// handed its block after 'now'
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, RUNNER, LIFT, &e ) );
}
COOP_TEST( script_no_owner_no_new_rule ) {
	coopScriptEnt_t e = Lift();
	e.runBy = -1;
	e.sequenceRuns = 1;
	CHECK( !CoopScript_StillWorks( START + 4000, START, -1, RUNNER, LIFT, &e ) );	// runonactivator with no activator
	CHECK( !CoopScript_StillWorks( START + 4000, START, RUNNER, RUNNER, LIFT, NULL ) );
}
COOP_TEST( script_affect_inside_affect_counts_for_the_outer_run ) {
	// the lift's block affects its doors: they count for the runner's run while the lift's block is recent
	CHECK_EQ( CoopScript_AffectRoot( START + 100, LIFT, RUNNER, START ), RUNNER );
	CHECK_EQ( CoopScript_AffectRoot( START + 100, RUNNER, RUNNER, START ), RUNNER );	// the runner's own affect
	CHECK_EQ( CoopScript_AffectRoot( START + 100, LIFT, -1, 0 ), LIFT );				// nothing gave the lift its commands
	CHECK_EQ( CoopScript_AffectRoot( START + COOP_SCRIPT_RUN_MS, LIFT, RUNNER, START ), LIFT );	// that was long ago
	CHECK_EQ( CoopScript_AffectRoot( START - 1, LIFT, RUNNER, START ), LIFT );		// level time started over
}
COOP_TEST( script_slots_by_name ) {
	coopScriptSlot_t slots[COOP_SCRIPT_SLOTS] = {};
	CHECK_EQ( CoopScript_FindSlot( slots, "kejim_base/cell_elevator" ), -1 );
	const int a = CoopScript_StartRun( slots, "kejim_base/cell_elevator", 100, RUNNER );
	CHECK_EQ( CoopScript_FindSlot( slots, "KEJIM_BASE/Cell_Elevator" ), a );
	CHECK_EQ( slots[a].owner, RUNNER );
	CHECK_EQ( CoopScript_StartRun( slots, "kejim_base/cell_elevator", 200, 12 ), a );	// the same script: its slot again
	CHECK_EQ( slots[a].time, 200 );
	CHECK_EQ( slots[a].owner, 12 );
	for ( int i = 0; i < COOP_SCRIPT_SLOTS - 1; i++ ) {
		char name[16];
		name[0] = 's';
		name[1] = (char)( 'a' + i );
		name[2] = 0;
		CoopScript_StartRun( slots, name, 300 + i, i );
	}
	CHECK_EQ( CoopScript_FindSlot( slots, "kejim_base/cell_elevator" ), a );	// all eight in use
	const int b = CoopScript_StartRun( slots, "new", 1000, 1 );						// the oldest gives way
	CHECK_EQ( b, a );
	CHECK_EQ( CoopScript_FindSlot( slots, "kejim_base/cell_elevator" ), -1 );
	CHECK_EQ( CoopScript_FindSlot( slots, "" ), -1 );
}
COOP_TEST( script_held_use_waits_once_per_runner ) {
	coopScriptPending_t p = {};
	CHECK( !CoopScript_TakeReady( &p, 0 ) );				// nothing waits
	CHECK( CoopScript_Defer( &p, 1, 398, 4000 ) );			// the guest in walk-in trigger 398
	CHECK( !CoopScript_Defer( &p, 1, 398, 8000 ) );			// again 4 s later: folds into the one waiting
	CHECK_EQ( p.since, 4000 );
	CHECK( !CoopScript_TakeReady( &p, 1 ) );				// still held
	CHECK( p.active );
	CHECK( CoopScript_TakeReady( &p, 0 ) );					// the lift is back: one more trip
	CHECK_EQ( p.activator, 1 );
	CHECK_EQ( p.other, 398 );
	CHECK( !p.active );
	CHECK( !CoopScript_TakeReady( &p, 0 ) );
}

// ---------------------------------------------------------------- a small world: runners, the entities their runs
// hand blocks to, and the guard with its held uses (g_target.cpp's G_CoopScriptStillRuns and G_CoopScriptFrame)

#define W_ENTS	2048
typedef struct {
	coopScriptSlot_t	slots[COOP_SCRIPT_SLOTS];
	unsigned char		idle[COOP_SCRIPT_SLOTS][W_ENTS];
	int					seqUntil[W_ENTS];		// its task manager has commands until then (-1: for good)
	int					moveUntil[W_ENTS];		// a task of it is pending until then
	int					runBy[W_ENTS], runAt[W_ENTS];
	const char			*script[W_ENTS];		// a runner's script
	coopScriptPending_t	pending[W_ENTS];
	int					runs[W_ENTS];			// runs started per runner
	int					counter;				// yavin_trial's 'finaldoor'
} world_t;

static int W_Busy( const world_t *w, int i, int now, int moveOnly ) {
	if ( w->moveUntil[i] > now ) {
		return 1;
	}
	return !moveOnly && ( w->seqUntil[i] < 0 || w->seqUntil[i] > now );
}

static int W_Held( const world_t *w, int runner, int now ) {
	const int slot = CoopScript_FindSlot( w->slots, w->script[runner] );
	if ( slot < 0 ) {
		return 0;
	}
	for ( int i = 0; i < W_ENTS; i++ ) {
		coopScriptEnt_t s;
		s.idleAtStart = w->idle[slot][i];
		s.taskPending = W_Busy( w, i, now, 1 );
		s.sequenceRuns = W_Busy( w, i, now, 0 ) && !s.taskPending ? 1 : ( w->seqUntil[i] < 0 || w->seqUntil[i] > now );
		s.runBy = w->runBy[i];
		s.runAt = w->runAt[i];
		if ( CoopScript_StillWorks( now, w->slots[slot].time, w->slots[slot].owner, runner, i, &s ) ) {
			return 1;
		}
	}
	return 0;
}

typedef void ( *runFunc_t )( world_t *w, int runner, int now );

static void W_Use( world_t *w, int runner, int now, runFunc_t run ) {
	if ( W_Held( w, runner, now ) ) {
		CoopScript_Defer( &w->pending[runner], -1, -1, now );
		return;
	}
	const int slot = CoopScript_StartRun( w->slots, w->script[runner], now, runner );
	for ( int i = 0; i < W_ENTS; i++ ) {
		w->idle[slot][i] = !W_Busy( w, i, now, 1 );
	}
	w->runBy[runner] = runner;		// G_CoopScriptRunOn
	w->runAt[runner] = now;
	w->runs[runner]++;
	run( w, runner, now );
}

static void W_Frame( world_t *w, int now, runFunc_t run ) {
	for ( int i = 0; i < W_ENTS; i++ ) {
		if ( w->pending[i].active && CoopScript_TakeReady( &w->pending[i], W_Held( w, i, now ) ) ) {
			W_Use( w, i, now, run );
		}
	}
}

static void W_Init( world_t *w ) {
	memset( w, 0, sizeof( *w ) );
	for ( int i = 0; i < W_ENTS; i++ ) {
		w->runBy[i] = -1;
	}
}

// bespin_undercity/updraft: 'loop -1 { use parm1; use parm2; wait 5000; use parm1; use parm3; wait 10000 }' on the
// runner itself, nothing handed to another entity
static void RunUpdraft( world_t *w, int runner, int now ) {
	(void)now;
	w->seqUntil[runner] = -1;
}

COOP_TEST( script_four_runners_sharing_a_looping_script_all_start ) {
	// trigger_once 157 fires four target_delays (3 s plus up to 10 s) into runners 152, 1348, 1354, 1360
	static world_t w;
	W_Init( &w );
	const int runners[4] = { 152, 1348, 1354, 1360 };
	const int at[4] = { 3000, 5500, 9000, 12800 };
	for ( int k = 0; k < 4; k++ ) {
		w.script[runners[k]] = "bespin_undercity/updraft";
	}
	for ( int t = 0; t <= 15000; t += 50 ) {
		for ( int k = 0; k < 4; k++ ) {
			if ( t == at[k] ) {
				W_Use( &w, runners[k], t, RunUpdraft );
			}
		}
		W_Frame( &w, t, RunUpdraft );
	}
	for ( int k = 0; k < 4; k++ ) {
		CHECK_EQ( w.runs[runners[k]], 1 );			// each updraft started, at its own time
		CHECK( !w.pending[runners[k]].active );
	}
}

// yavin_trial/enddoor: 'set finaldoor +1; affect weight (FLUSH) { move 750 }; wait 750; ...; if finaldoor == 2
// use exitdoor' (the count is read at the end of the run; the weight is parm1's: weight1 or weight2)
enum { WEIGHT1 = 300, WEIGHT2 = 301, RUNNER_A = 46, RUNNER_B = 1375 };
static void RunEnddoor( world_t *w, int runner, int now ) {
	const int weight = runner == RUNNER_A ? WEIGHT1 : WEIGHT2;
	w->counter++;
	w->seqUntil[runner] = now + 750;		// its own 'wait 750'
	w->runBy[weight] = runner;				// G_CoopScriptAffect
	w->runAt[weight] = now;
	w->moveUntil[weight] = now + 750;		// the move (TID_MOVE_NAV)
	w->seqUntil[weight] = now + 750;
}

COOP_TEST( script_counter_script_counts_both_runs ) {
	// the two players break func_breakables 46 and 1375 within 0.75 s: the second run is held while weight1 moves for
	// the first, then runs (the old guard dropped it: the count stayed 1 and the exit door never opened)
	static world_t w;
	W_Init( &w );
	w.script[RUNNER_A] = w.script[RUNNER_B] = "yavin_trial/enddoor";
	for ( int t = 0; t <= 5000; t += 50 ) {
		if ( t == 1000 ) {
			W_Use( &w, RUNNER_A, t, RunEnddoor );
		}
		if ( t == 1300 ) {
			W_Use( &w, RUNNER_B, t, RunEnddoor );
			CHECK( w.pending[RUNNER_B].active );		// held: weight1 still moves for the first run
			CHECK_EQ( w.counter, 1 );
		}
		W_Frame( &w, t, RunEnddoor );
	}
	CHECK_EQ( w.runs[RUNNER_A], 1 );
	CHECK_EQ( w.runs[RUNNER_B], 1 );
	CHECK_EQ( w.counter, 2 );							// 'if finaldoor == 2 use exitdoor'
	CHECK( !w.pending[RUNNER_B].active );
}

// kejim_base/cell_elevator with the guest standing in walk-in trigger 398 (it fires every 4 s while switched on)
static void RunCellElevator( world_t *w, int runner, int now ) {
	w->seqUntil[runner] = now + 2000;		// 'wait 2000; use elev3_trigger_acti'
	w->runBy[LIFT] = runner;
	w->runAt[LIFT] = now;
	w->seqUntil[LIFT] = now + 6000;			// move up 2 s with 'wait 4000', move down 2 s
	w->moveUntil[LIFT] = now + 2000;
}

COOP_TEST( script_lift_trips_are_not_restarted ) {
	static world_t w;
	W_Init( &w );
	w.script[RUNNER] = "kejim_base/cell_elevator";
	int lastStart = -1, shortest = 1 << 30;
	for ( int t = 0; t <= 40000; t += 50 ) {
		if ( t % 4000 == 0 && t > 0 ) {
			const int before = w.runs[RUNNER];
			W_Use( &w, RUNNER, t, RunCellElevator );
			if ( w.runs[RUNNER] != before ) {
				if ( lastStart >= 0 && t - lastStart < shortest ) shortest = t - lastStart;
				lastStart = t;
			}
		}
		const int before = w.runs[RUNNER];
		W_Frame( &w, t, RunCellElevator );
		if ( w.runs[RUNNER] != before ) {
			if ( lastStart >= 0 && t - lastStart < shortest ) shortest = t - lastStart;
			lastStart = t;
		}
	}
	CHECK( w.runs[RUNNER] >= 5 );					// trip after trip
	CHECK( shortest >= 6000 );						// never one started before the last came back down
}

// the held use fires at the start of a frame and the guest's touch of 398 comes in the same frame, before the
// runner has carried out the run's first commands (the lift is not affected yet): the touch must be held too
static void RunCellElevatorPrimed( world_t *w, int runner, int now ) {
	w->seqUntil[runner] = now + 2000;		// primed on its sequencer; the affect comes when it thinks
}

COOP_TEST( script_same_frame_second_use_of_a_runner_is_held ) {
	static world_t w;
	W_Init( &w );
	w.script[RUNNER] = "kejim_base/cell_elevator";
	W_Use( &w, RUNNER, 36000, RunCellElevatorPrimed );
	CHECK_EQ( w.runs[RUNNER], 1 );
	W_Use( &w, RUNNER, 36000, RunCellElevatorPrimed );		// the touch, same frame
	CHECK_EQ( w.runs[RUNNER], 1 );
	CHECK( w.pending[RUNNER].active );
	RunCellElevator( &w, RUNNER, 36000 );					// the runner thinks: lift 396 gets its block
	W_Frame( &w, 38000, RunCellElevator );					// trigger back on 2 s in: the lift is up there
	CHECK_EQ( w.runs[RUNNER], 1 );
	W_Frame( &w, 42050, RunCellElevator );					// the lift is back: one more trip
	CHECK_EQ( w.runs[RUNNER], 2 );
}
