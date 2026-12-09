#pragma once
// coop: one run of a level script at a time (g_target.cpp's target_scriptrunner). Pure module: no engine headers
// (unit tested), compiled into the JK2 game DLL.
//
// Two players can set a script off again before its last run is done. A new run flushes what the last one still
// does on the entities it affects, so a lift's trip starts over: kejim_base's cell elevator script switches its
// walk-in trigger back on 2 s into the lift's 6 s trip, and a player waiting in that trigger restarted the trip every
// 4 s, so the lift never came back. In single player the one player rides the lift and cannot stand in the trigger.
// A run therefore still works on an entity while that entity carries out what the run handed it (its affect block:
// a wait, a move, a wait for a move), and a new run of the same script is held until it is done. A held use is not
// lost: it waits on its runner (one per runner) and fires once the hold is over, as in single player both runs
// complete (yavin_trial/enddoor counts two broken pieces: a lost run leaves the exit door shut).
//
// Runs are known by script name, and several runners can share a script (bespin_undercity/updraft: four runners,
// each in its own endless loop). The runner's own script body therefore holds only a new use of that same runner;
// for the others only the entities the run hands commands to count.

#define COOP_SCRIPT_RUN_MS		30000	// a run older than this holds no new run back (scripts that loop for good)
#define COOP_SCRIPT_SLOTS		8		// scripts remembered at once (the oldest gives way)
#define COOP_SCRIPT_NAME		64

typedef struct {
	int	idleAtStart;	// no task of it was pending when the last run started
	int	taskPending;	// a script waits for a task of it now (a move: TID_MOVE_NAV)
	int	sequenceRuns;	// its ICARUS task manager still has commands to carry out (a wait, a wait for a move)
	int	runBy;			// the entity whose script run gave it its commands (an affect, or its own script), -1: none
	int	runAt;			// level time it got them
} coopScriptEnt_t;

// 1: the last run of a script, started at runStart on runOwner's sequencer, still works on entity `num` (a non-client
// one; the caller leaves players and NPCs out: their own behaviour scripts keep them busy), so a use of runner `user`
// is held. The runner's own body holds only a use of that same runner.
int CoopScript_StillWorks( int now, int runStart, int runOwner, int user, int num, const coopScriptEnt_t *e );

// who a script run's affect from `owner` on another entity counts for: the run that gave owner its commands, when
// owner itself carries out an affect block (an affect inside an affect), else owner
int CoopScript_AffectRoot( int now, int owner, int ownerRunBy, int ownerRunAt );

// the last run of each script
typedef struct {
	char	script[COOP_SCRIPT_NAME];
	int		time;			// level time it started
	int		owner;			// the entity whose sequencer runs it (the runner, or its activator: runonactivator), -1
	int		starting;		// recorded, and its runner has not carried out its first commands yet
} coopScriptSlot_t;

// the slot of this script's last run, or -1 (names compare without case, as the engine's do)
int CoopScript_FindSlot( const coopScriptSlot_t *slots, const char *script );
// a new run of the script starts now: its slot (the script's own, else the oldest), filled in and marked starting
int CoopScript_StartRun( coopScriptSlot_t *slots, const char *script, int now, int owner );
// 1: the slot's run is marked starting (not yet carried out its first commands) and not older than the cap: every
// use of the script waits, whichever runner, whatever order the uses come in
int CoopScript_RunStarting( const coopScriptSlot_t *slot, int now );
// owner's task manager has run its first update since a script was run on it: its runs are under way
void CoopScript_RunBegun( coopScriptSlot_t *slots, int owner );

// a use of a runner held back until the last run is done
typedef struct {
	int		active;
	int		activator;		// entity numbers (-1: none)
	int		other;
	int		since;
} coopScriptPending_t;

// keep a held use to fire later: 1 kept, 0 one already waits on this runner (this use folds into it)
int CoopScript_Defer( coopScriptPending_t *p, int activator, int other, int now );
// 1: the waiting use fires now (the hold is over), and it is taken off the runner
int CoopScript_TakeReady( coopScriptPending_t *p, int held );
