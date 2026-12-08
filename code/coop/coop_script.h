#pragma once
// coop: one run of a level script at a time (g_target.cpp's target_scriptrunner). Pure module: no engine headers
// (unit tested), compiled into the JK2 game DLL.
//
// Two players can set a script off again before its last run is done. A new run flushes what the last one still
// does on the entities it affects, so a lift's trip starts over: kejim_base's cell elevator script switches its
// walk-in trigger back on 2 s into the lift's 6 s trip, and a player waiting in that trigger restarted the trip every
// 4 s, so the lift never came back. In single player the one player rides the lift and cannot stand in the trigger.
// A run therefore still works on an entity while that entity carries out what the run handed it (its affect block:
// a wait, a move, a wait for a move), and a new run of the same script waits until it is done.

#define COOP_SCRIPT_RUN_MS		30000	// a run older than this holds no new run back (scripts that loop for good)

typedef struct {
	int	idleAtStart;	// no task of it was pending when the last run started
	int	taskPending;	// a script waits for a task of it now (a move: TID_MOVE_NAV)
	int	sequenceRuns;	// its ICARUS task manager still has commands to carry out (a wait, a wait for a move)
	int	runBy;			// the entity whose script run gave it its commands (an affect, or the script's own runner), -1: none
	int	runAt;			// level time it got them
} coopScriptEnt_t;

// 1: the last run of a script, started at runStart on runOwner's sequencer, still works on this entity (a non-client
// one; the caller leaves players and NPCs out: their own behaviour scripts keep them busy), so a new run must wait
int CoopScript_StillWorks( int now, int runStart, int runOwner, const coopScriptEnt_t *e );

// who a script run's affect from `owner` on another entity counts for: the run that gave owner its commands, when
// owner itself carries out an affect block (an affect inside an affect), else owner
int CoopScript_AffectRoot( int now, int owner, int ownerRunBy, int ownerRunAt );
