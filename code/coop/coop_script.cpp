#include "coop_script.h"

static int CoopScript_Recent( int now, int since ) {
	return now >= since && now - since < COOP_SCRIPT_RUN_MS;
}

int CoopScript_StillWorks( int now, int runStart, int runOwner, const coopScriptEnt_t *e ) {
	if ( !e || !CoopScript_Recent( now, runStart ) ) {
		return 0;		// no run, an old one, or one from before a level change (level time starts over)
	}
	if ( e->idleAtStart && e->taskPending ) {
		return 1;		// it had nothing to do when the run started and a script waits for it now
	}
	// it carries out what this run gave it, and is not done: its affect block waits, or waits for its move
	if ( runOwner >= 0 && e->runBy == runOwner && e->runAt >= runStart && e->runAt <= now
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
