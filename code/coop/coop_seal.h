#pragma once
// coop: traps that shut the way behind the players fire only once both players are past them (g_coop_seal.cpp,
// issue #7). Pure module: no engine headers (unit tested), compiled into the JK2 game DLL.
//
// In single player a trap trigger shuts the way back behind Kyle: kejim_base's trigger_once "trap" (by the emplaced
// gun room's door) runs kejim_base/trap, whose first command turns the red force field trap_field on behind the door.
// In co-op the first player to cross it set it off and the other one stood outside the field (the gun room's switch,
// "gunfield", is what turns the field off again). The host now holds such a trigger while the other player is on the
// wrong side of what it would shut, tells the first one to wait, and fires it once both are past.
//
// What shuts the way is read from the trigger's targets as they stand when it is touched: a func_usable or
// func_wall that is off now (its use turns it on), a TOGGLE func_door standing open (its use closes it), a
// trigger_hurt that is off or inactive (a laser its use or a target_activate switches on). Targets are followed
// through relays, delays, target_activate and the `use` / `run` commands of the scripts on the way. Only a blocker
// across a way counts (CoopSeal_Shape), near the trigger (COOP_SEAL_REACH).

#define COOP_SEAL_MAX			8			// blockers one trigger can shut that are looked at
#define COOP_SEAL_CLEAR			16.0f		// a player is past a blocker with its box this far clear of it (15 wide)
#define COOP_SEAL_REACH			384.0f		// a blocker this close to the trigger's box (trap and field side by side)
#define COOP_SEAL_THIN			64.0f		// a blocker across a way: its thin side at most this
#define COOP_SEAL_SPAN			56.0f		// ...its long side and its height at least this (a player gets through less)
#define COOP_SEAL_WAIT_MS		60000		// coop_bothCrossWait default (s * 1000): then it fires anyway
#define COOP_SEAL_HINT_MS		3000		// the first player's hint again after this

// 1: a box (a blocker's) stands across a way: its thinner horizontal side is at most COOP_SEAL_THIN and at most half
// its long side, its long side and its height at least COOP_SEAL_SPAN. *axis: the thin side (0 x, 1 y). A switch's
// light (32x8x32), a hurt volume over a whole pit and a chunk of debris are not.
int CoopSeal_Shape( const float mins[3], const float maxs[3], int *axis );

// 1: the blocker lies within COOP_SEAL_REACH of the trigger's box (the gap between the boxes)
int CoopSeal_Near( const float trigMins[3], const float trigMaxs[3], const float mins[3], const float maxs[3] );

// the side of the blocker point p is on along axis: -1 below, +1 above, 0 in it or within COOP_SEAL_CLEAR of it
int CoopSeal_Side( const float mins[3], const float maxs[3], int axis, const float p[3] );

// the side a trap was crossed to: the first player's when it touched the trigger, else the trigger's middle's,
// else 0 (the trigger lies in the blocker: the partner's own touch says it is past)
int CoopSeal_Forward( const float mins[3], const float maxs[3], int axis, const float firstAt[3],
	const float trigMins[3], const float trigMaxs[3] );

typedef struct {
	float	mins[3], maxs[3];
	int		axis;
	int		forward;		// CoopSeal_Forward when the trigger was held
} coopSeal_t;

typedef enum {
	COOP_SEAL_HOLD,				// the partner is not past yet: wait
	COOP_SEAL_FIRE_PAST,		// both players are past every blocker
	COOP_SEAL_FIRE_ALONE,		// the partner is dead or not in the level: as in single player
	COOP_SEAL_FIRE_CUTSCENE,	// a cutscene plays: as in single player
	COOP_SEAL_FIRE_TIMEOUT,		// held for coop_bothCrossWait: fires anyway, nobody is stuck for good
	COOP_SEAL_FIRE_OVERRIDE		// coop_crossnow
} coopSealVerdict_t;

typedef struct {
	int					partnerHere;	// the other player is in the level and alive
	int					cutscene;
	int					override;
	int					heldMs;			// since the trigger was held (0: touched just now)
	int					waitMs;			// 0: no time limit
	float				first[3];		// the player who touched it first, now
	float				partner[3];		// the other one, now
	int					partnerTouched;	// the other one has touched the trigger while it was held
	const coopSeal_t	*seals;
	int					numSeals;
} coopSealInput_t;

// Fire when both players stand clear of every blocker on its forward side (a blocker with forward 0: the partner has
// touched the trigger and stands clear of it). The first player counts too: one who went back for the partner is not
// shut out behind the field either.
coopSealVerdict_t CoopSeal_Decide( const coopSealInput_t *in );
// 1 for every verdict but COOP_SEAL_HOLD
int CoopSeal_Fires( coopSealVerdict_t v );
// plain words for the log; never NULL
const char *CoopSeal_Words( coopSealVerdict_t v );
// 1: the first player gets the hint again (lastHint -1: never got it)
int CoopSeal_HintDue( int now, int lastHint );

// what a compiled ICARUS script (.IBI) does that matters here: each `use` (a targetname) and `run` (a script)
// command's first text argument goes to fn, in file order; *camera is set when it has a camera command (a cutscene:
// its triggers fire as in single player). Returns 0 when the data is not a whole IBI script (nothing or part of it
// was reported), else 1.
#define COOP_SEAL_IBI_USE		30		// interpreter.h ID_USE (block ids: 19 + the command's index)
#define COOP_SEAL_IBI_RUN		32		// ID_RUN
#define COOP_SEAL_IBI_CAMERA	35		// ID_CAMERA
int CoopSeal_ScanScript( const unsigned char *data, int len, int *camera,
	void ( *fn )( void *ctx, int command, const char *name ), void *ctx );

// hand-checked traps (map, the trigger's target): 1 hold it whatever the blocker's shape, distance or the cutscene
// rule say, 2 hold it for blockers across a way (CoopSeal_Shape) however far from the trigger (a switch far from
// what it toggles), -1 never hold it, 0 the rule decides. Names compare without case.
int CoopSeal_Listed( const char *map, const char *target );
