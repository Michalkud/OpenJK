#include "coop_script.h"

#include <string.h>
#include <ctype.h>

static int CoopScript_Recent( int now, int since ) {
	return now >= since && now - since < COOP_SCRIPT_RUN_MS;
}

int CoopScript_RunStarting( const coopScriptSlot_t *slot, int now ) {
	// recorded, but its runner has not carried out its first commands (the affects) yet: nothing shows what it will
	// work on. Two runners of one script both run then (kejim_post's tower elevator floors: both FLUSHes on the lift
	// and its buttons toggled twice), whatever order the uses come in (a held use firing, a press between frames,
	// a runner's 'delay'). Cleared by CoopScript_RunBegun; the cap is the backstop.
	return slot && slot->starting && CoopScript_Recent( now, slot->time );
}

void CoopScript_RunBegun( coopScriptSlot_t *slots, int owner ) {
	for ( int i = 0; i < COOP_SCRIPT_SLOTS; i++ ) {
		if ( slots[i].owner == owner ) {
			slots[i].starting = 0;
		}
	}
}

int CoopScript_StillWorks( int now, int runStart, int runOwner, int user, int num, const coopScriptEnt_t *e ) {
	if ( !e || !CoopScript_Recent( now, runStart ) ) {
		return 0;		// no run, an old one, or one from before a level change (level time starts over)
	}
	if ( e->idleAtStart && e->taskPending ) {
		if ( e->runBy >= 0 && e->runAt < runStart ) {
			// it moves for commands it got before this run started (its own endless script, another run's block):
			// it was only between two moves when the run began. artus_mine's hall lift (el_in_hall) was held by an
			// unrelated func_static (log: "still works on 309 (func_static)") for seconds, on every rerun
			return 0;
		}
		return 1;		// it had nothing to do when the run started and a script waits for it now
	}
	if ( runOwner < 0 || e->runBy != runOwner || e->runAt < runStart || e->runAt > now ) {
		return 0;		// not what this run handed it (another run's, its own script's, or older)
	}
	if ( num != runOwner ) {
		// it carries out what this run handed it, and is not done: its affect block waits, or waits for its move
		return e->sequenceRuns || e->taskPending;
	}
	// the runner itself, its body not done: holds a use of this same runner only (CSequencer::Run recalls the current
	// command and stacks a second copy in front of the first; its affect flushes the lift's block mid-trip). Other
	// runners of the same script name go on (updraft's four loops)
	return num == user && e->sequenceRuns;
}

int CoopScript_AffectRoot( int now, int owner, int ownerRunBy, int ownerRunAt ) {
	if ( ownerRunBy >= 0 && CoopScript_Recent( now, ownerRunAt ) ) {
		return ownerRunBy;
	}
	return owner;
}

static int CoopScript_SameName( const char *a, const char *b ) {
	for ( ;; a++, b++ ) {
		if ( tolower( (unsigned char)*a ) != tolower( (unsigned char)*b ) ) {
			return 0;
		}
		if ( !*a ) {
			return 1;
		}
	}
}

int CoopScript_FindSlot( const coopScriptSlot_t *slots, const char *script ) {
	if ( !script || !script[0] ) {
		return -1;
	}
	for ( int i = 0; i < COOP_SCRIPT_SLOTS; i++ ) {
		if ( slots[i].script[0] && CoopScript_SameName( slots[i].script, script ) ) {
			return i;
		}
	}
	return -1;
}

int CoopScript_StartRun( coopScriptSlot_t *slots, const char *script, int now, int owner ) {
	int slot = CoopScript_FindSlot( slots, script );
	if ( slot < 0 ) {
		slot = 0;
		for ( int i = 0; i < COOP_SCRIPT_SLOTS; i++ ) {
			if ( !slots[i].script[0] ) {
				slot = i;
				break;
			}
			if ( slots[i].time < slots[slot].time ) {
				slot = i;
			}
		}
	}
	strncpy( slots[slot].script, script ? script : "", COOP_SCRIPT_NAME - 1 );
	slots[slot].script[COOP_SCRIPT_NAME - 1] = 0;
	slots[slot].time = now;
	slots[slot].owner = owner;
	slots[slot].starting = 1;
	return slot;
}

int CoopScript_Defer( coopScriptPending_t *p, int activator, int other, int now ) {
	if ( p->active ) {
		return 0;
	}
	p->active = 1;
	p->activator = activator;
	p->other = other;
	p->since = now;
	return 1;
}

int CoopScript_TakeReady( coopScriptPending_t *p, int held ) {
	if ( !p->active || held ) {
		return 0;
	}
	p->active = 0;
	return 1;
}
