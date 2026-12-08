#pragma once
// Reviving a dead coop player next to the partner (g_coop_life.cpp): whether to wait or revive now. Pure module: no
// engine headers (unit tested), compiled into the JK2 game DLL.

#define COOP_REVIVE_NO_SPOT_MS		3000	// no free spot next to the partner: then onto it (a scripted ride, a tight corridor)
#define COOP_REVIVE_WAIT_MAX_MS		20000	// the longest a revive waits for the partner to leave danger: the supervisor calls a
											// player dead for 60 s a bug, and a partner may stand in one place for good (a bot
											// at its goal, a stuck one, a fight)

typedef enum {
	COOP_REVIVE_NOW,			// revive onto the partner now
	COOP_REVIVE_WAIT_SPOT,		// no free spot yet: wait a moment, one may free up
	COOP_REVIVE_WAIT_DANGER,	// the partner stands where the world hurt us lately (a fire lane): wait for it to move
	COOP_REVIVE_WAIT_ONTO,		// a revive onto the partner was just killed there: wait for it to move
	COOP_REVIVE_WAITED_ENOUGH	// one of those held for COOP_REVIVE_WAIT_MAX_MS: revive onto the partner now anyway
} coopReviveWait_t;

// No free spot next to the partner for noSpotMs: what to do. partnerInDanger: it stands near a live danger spot;
// ontoHold: a revive onto it was killed by the world right there lately.
coopReviveWait_t CoopRevive_NoSpot( int noSpotMs, int partnerInDanger, int ontoHold );
