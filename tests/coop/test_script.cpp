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
COOP_TEST( script_endless_script_of_another_entity_does_not_hold ) {
	// artus_mine's hall lift: an unrelated func_static (309) runs an endless script of its own; it was between two
	// moves when the lift's run started, and its next move held every rerun of the lift ("still works on 309")
	enum { PISTON = 309 };
	coopScriptEnt_t e = {};
	e.idleAtStart = 1;
	e.taskPending = 1;
	e.runBy = PISTON;			// its own script (G_CoopScriptRunOn), started long before the run
	e.runAt = START - 20000;
	CHECK( !CoopScript_StillWorks( START + 1000, START, RUNNER, RUNNER, PISTON, &e ) );
	e.runBy = 500;				// or another run's block, handed before this run started
	CHECK( !CoopScript_StillWorks( START + 1000, START, RUNNER, RUNNER, PISTON, &e ) );
	e.runBy = PISTON;			// its own script started while this run was under way (the run used it): holds
	e.runAt = START + 300;
	CHECK( CoopScript_StillWorks( START + 1000, START, RUNNER, RUNNER, PISTON, &e ) );
	e.runBy = RUNNER;			// the block this run handed it: holds
	CHECK( CoopScript_StillWorks( START + 1000, START, RUNNER, RUNNER, LIFT, &e ) );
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
	// a use of the same runner waits: CSequencer::Run stacks a second copy in front of the first on its sequencer,
	// and its affect flushes the lift mid-trip (in the frame a run starts, its affect has not been carried out yet)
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

COOP_TEST( script_run_starting_mark ) {
	// recorded, its runner not updated yet: nothing shows what the run will work on, every use of the script waits
	coopScriptSlot_t slots[COOP_SCRIPT_SLOTS] = {};
	const int a = CoopScript_StartRun( slots, "kejim_post/tower_elevator", START, 705 );
	CHECK( CoopScript_RunStarting( &slots[a], START ) );
	CHECK( CoopScript_RunStarting( &slots[a], START + 5000 ) );			// no time rule: a 'delay' runner, a frozen one
	CHECK( !CoopScript_RunStarting( &slots[a], START + COOP_SCRIPT_RUN_MS ) );	// the cap is the backstop
	CHECK( !CoopScript_RunStarting( &slots[a], START - 50 ) );			// level time started over
	CoopScript_RunBegun( slots, 706 );									// another runner's update: no matter
	CHECK( CoopScript_RunStarting( &slots[a], START + 50 ) );
	CoopScript_RunBegun( slots, 705 );									// its runner carried out its first commands
	CHECK( !CoopScript_RunStarting( &slots[a], START + 50 ) );
	CHECK( !CoopScript_RunStarting( NULL, START ) );
	CHECK( CoopScript_RunStarting( &slots[CoopScript_StartRun( slots, "kejim_post/tower_elevator", START + 9000, 706 )], START + 9000 ) );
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
	int					primed[W_ENTS];			// a script was run on it, its task manager not updated since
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
	if ( CoopScript_RunStarting( &w->slots[slot], now ) ) {
		return 1;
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
	w->primed[runner] = 1;
	w->runs[runner]++;
	run( w, runner, now );
}

// the entity loop: each runner a script was run on updates its task manager (G_CoopScriptUpdated)
static void W_Think( world_t *w ) {
	for ( int i = 0; i < W_ENTS; i++ ) {
		if ( w->primed[i] ) {
			w->primed[i] = 0;
			CoopScript_RunBegun( w->slots, i );
		}
	}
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
		W_Think( &w );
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
		W_Think( &w );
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
		W_Think( &w );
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
	W_Think( &w );
	W_Frame( &w, 38000, RunCellElevator );					// trigger back on 2 s in: the lift is up there
	CHECK_EQ( w.runs[RUNNER], 1 );
	W_Frame( &w, 42050, RunCellElevator );					// the lift is back: one more trip
	CHECK_EQ( w.runs[RUNNER], 2 );
	W_Think( &w );
}

// kejim_post/tower_elevator: runners 375, 705, 706 (one per floor button) run the same script; it toggles the
// buttons and FLUSHes the lift with its trip. The runner carries out the affect when it thinks, later in the frame
// than the uses (G_CoopScriptFrame runs before the entity loop).
enum { TOWER_LIFT = 380 };
static int towerAffectDue[W_ENTS];
static int towerToggles;
static void RunTower( world_t *w, int runner, int now ) {
	(void)w;
	towerAffectDue[runner] = now + 1;		// marks "this frame, in the entity loop"
	towerToggles++;							// 'use towerbutt'
}
static void W_ThinkTower( world_t *w, int now ) {
	for ( int i = 0; i < W_ENTS; i++ ) {
		if ( towerAffectDue[i] == now + 1 ) {
			towerAffectDue[i] = 0;
			w->runBy[TOWER_LIFT] = i;
			w->runAt[TOWER_LIFT] = now;
			w->seqUntil[TOWER_LIFT] = now + 8000;
			w->moveUntil[TOWER_LIFT] = now + 4000;
		}
	}
	W_Think( w );
}

static void TowerInit( world_t *w ) {
	W_Init( w );
	memset( towerAffectDue, 0, sizeof( towerAffectDue ) );
	towerToggles = 0;
	w->script[375] = w->script[705] = w->script[706] = "kejim_post/tower_elevator";
}

COOP_TEST( script_two_held_runners_of_one_script_fire_one_at_a_time ) {
	// during a trip player A presses floor 2 (held on 705) and player B floor 3 (held on 706): when the trip ends
	// only one fires that frame; the other waits for that trip (bot dropped both, the old kejim_post bug if both ran)
	static world_t w;
	TowerInit( &w );
	int maxPerFrame = 0;
	for ( int t = 0; t <= 40000; t += 50 ) {
		const int before = w.runs[375] + w.runs[705] + w.runs[706];
		if ( t == 0 ) {
			W_Use( &w, 375, t, RunTower );
		}
		if ( t == 2000 ) {
			W_Use( &w, 705, t, RunTower );
			W_Use( &w, 706, t, RunTower );
			CHECK( w.pending[705].active && w.pending[706].active );
		}
		W_Frame( &w, t, RunTower );
		W_ThinkTower( &w, t );
		const int started = w.runs[375] + w.runs[705] + w.runs[706] - before;
		if ( started > maxPerFrame ) {
			maxPerFrame = started;
		}
	}
	CHECK_EQ( maxPerFrame, 1 );
	CHECK_EQ( w.runs[705], 1 );					// neither press lost
	CHECK_EQ( w.runs[706], 1 );
	CHECK_EQ( towerToggles, 3 );
	CHECK( !w.pending[705].active && !w.pending[706].active );
}

COOP_TEST( script_held_fire_and_a_direct_use_in_one_frame ) {
	// a held use of 705 fires at the start of the frame the trip ends; player B's press of 706 lands in the same
	// frame (before 705 has carried out its affect): 706 is held, not run beside it
	static world_t w;
	TowerInit( &w );
	W_Use( &w, 375, 0, RunTower );
	W_ThinkTower( &w, 0 );
	W_Use( &w, 705, 2000, RunTower );
	CHECK( w.pending[705].active );
	W_Frame( &w, 8000, RunTower );				// the trip is over: 705 fires
	CHECK_EQ( w.runs[705], 1 );
	W_Use( &w, 706, 8000, RunTower );			// the direct press, same frame
	CHECK_EQ( w.runs[706], 0 );
	CHECK( w.pending[706].active );
	W_ThinkTower( &w, 8000 );					// 705's affect: the lift's next trip
	W_Frame( &w, 12000, RunTower );
	CHECK_EQ( w.runs[706], 0 );					// still on that trip
	W_Frame( &w, 16000, RunTower );
	CHECK_EQ( w.runs[706], 1 );
}

COOP_TEST( script_press_between_frames_then_held_fire ) {
	// 705 is held while the lift's trip runs. The trip ends in frame N-1's entity loop; the host's press of 706
	// arrives through ClientThink before frame N, at N-1's level time, and runs (nothing holds it). At the top of
	// frame N 705's hold is checked: 706 has not carried out its affect yet (no time tells: N-1 != N), its starting
	// mark holds 705 until 706's runner has updated and the lift carries 706's block
	static world_t w;
	TowerInit( &w );
	W_Use( &w, 375, 0, RunTower );
	W_ThinkTower( &w, 0 );
	W_Use( &w, 705, 2000, RunTower );
	CHECK( w.pending[705].active );
	const int n1 = 7950, n = 8000;
	W_Frame( &w, n1, RunTower );				// top of frame N-1: the lift still runs its block
	CHECK( w.pending[705].active );
	w.seqUntil[TOWER_LIFT] = 0;					// frame N-1's entity loop: the trip ends
	w.moveUntil[TOWER_LIFT] = 0;
	W_ThinkTower( &w, n1 );
	W_Use( &w, 706, n1, RunTower );				// ClientThink between the frames
	CHECK_EQ( w.runs[706], 1 );
	W_Frame( &w, n, RunTower );					// top of frame N
	CHECK_EQ( w.runs[705], 0 );					// held: 706's run has not begun
	CHECK( w.pending[705].active );
	towerAffectDue[706] = n + 1;				// 706's runner thinks in frame N: its affect, then its mark clears
	W_ThinkTower( &w, n );
	W_Frame( &w, n + 50, RunTower );
	CHECK_EQ( w.runs[705], 0 );					// now the lift carries 706's trip
	W_Frame( &w, n + 8000, RunTower );			// that trip over
	CHECK_EQ( w.runs[705], 1 );
	CHECK_EQ( towerToggles, 3 );
}
