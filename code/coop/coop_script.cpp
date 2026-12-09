#include "coop_script.h"

#include <string.h>
#include <ctype.h>

static int CoopScript_Recent( int now, int since ) {
	return now >= since && now - since < COOP_SCRIPT_RUN_MS;
}

int CoopScript_StillWorks( int now, int runStart, int runOwner, int num, const coopScriptEnt_t *e ) {
	if ( !e || !CoopScript_Recent( now, runStart ) ) {
		return 0;		// no run, an old one, or one from before a level change (level time starts over)
	}
	if ( e->idleAtStart && e->taskPending ) {
		return 1;		// it had nothing to do when the run started and a script waits for it now
	}
	// it carries out what this run handed it, and is not done: its affect block waits, or waits for its move. Not the
	// runner itself: its own script body is no hold (runners sharing a script, each in an endless loop)
	if ( runOwner >= 0 && num != runOwner && e->runBy == runOwner && e->runAt >= runStart && e->runAt <= now
		&& ( e->sequenceRuns || e->taskPending ) ) {
		return 1;
	}
	return 0;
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
