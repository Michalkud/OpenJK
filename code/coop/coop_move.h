#pragma once
// What a player can do on foot between two places (bot planning): walk, crouch, drop, jump (Force jump when the
// player has it), ride; when a link the bots made is given up; where a walk ends. Pure module: no engine headers
// (unit tested), compiled into the JK2 game DLL. The physics values are the game's own, copied:
// STEPSIZE 18, g_speed 250, g_gravity 800, wp_saber.cpp forceJumpStrength / forceJumpHeight, bg_pmove.cpp
// PM_CrashLand (fall damage from delta |vz|/10 >= 50, i.e. 156 units; the hard fall from 75, 351 units).

#define COOP_MOVE_STEP			18.0f
#define COOP_MOVE_RUN_SPEED		250.0f
#define COOP_MOVE_GRAVITY		800.0f
#define COOP_MOVE_SAFE_DROP		150.0f		// below fall damage (delta 50 = 156 units)
#define COOP_MOVE_HURT_DROP		340.0f		// below the hard fall (delta 75 = 351 units); deeper is no link
#define COOP_MOVE_MAX_FORCE		3			// FP_LEVITATION levels 0..3

typedef enum {
	COOP_LINK_NONE,
	COOP_LINK_WALK,
	COOP_LINK_CROUCH,
	COOP_LINK_DROP,
	COOP_LINK_JUMP,
	COOP_LINK_RIDE
} coopLinkKind_t;

typedef struct {
	float	rise;			// landing floor minus takeoff floor (negative: down)
	float	flat;			// horizontal distance from takeoff to landing
	float	gap;			// longest stretch on the way with no floor down to the lower of the two floors (0: none)
	int		standClear;		// a standing player's box gets from takeoff to landing (measured at the higher floor + a step)
	int		crouchClear;	// a crouching player's box does
} coopMoveProbe_t;

float CoopMove_JumpRise( int forceLevel );		// forceJumpHeight + STEP - 6: 44, 108, 204, 396
float CoopMove_JumpReach( int forceLevel );		// 0.85 * RUN_SPEED * 2 * strength / GRAVITY: 119.5, 223.1, 313.4, 446.3
// what the probe allows, COOP_LINK_NONE: nothing. needForce (may be NULL): the lowest Force level that works
coopLinkKind_t CoopMove_Classify( const coopMoveProbe_t *p, int *needForce );
// the planner's price of a link (comparable with a graph link's length)
float CoopMove_Cost( coopLinkKind_t kind, float flat, float rise, int needForce );
// 1: a player with FP_LEVITATION level playerLevel may take a link that needs needForce, and it is not given up
int   CoopMove_LinkUsable( int needForce, int playerLevel, int ok, int fail );
// 1: the link failed too often to try again (fail >= 3 and fail > 2 * ok)
int   CoopMove_LinkDropped( int ok, int fail );
// 1: a walk from one waypoint to another may become a link: quick (<= 6000 ms), no frame moved the player 300 units
// or more (a teleport, a respawn), and the player did not die on the way
int   CoopMove_WalkLearnable( int elapsedMs, float maxFrameMove, int died );
// how near counts as arrived: a route's radius, at least 8; <= 0 means the default 48
float CoopMove_ArriveRadius( float requested );
// forward speed (usercmd scale, 127 full) when closing in on the last point: full from 96 units out, slower inside,
// never below 40
int   CoopMove_ApproachSpeed( float dist, float radius );

typedef enum {
	COOP_PROBE_NONE,
	COOP_PROBE_WALL,
	COOP_PROBE_LEDGE,			// knee high only: jump onto it
	COOP_PROBE_LOW_CEILING,		// head high only: crouch under it
	COOP_PROBE_GAP				// no floor ahead
} coopProbeKind_t;

// the look-ahead's three box traces (knee, waist, head) and whether there is floor ahead
coopProbeKind_t CoopMove_ProbeKind( int kneeHit, int waistHit, int headHit, int floorAhead );
// plain words, never NULL: "a wall", "a ledge", "a low ceiling", "a gap", "nothing seen"
const char *CoopMove_ProbeWords( coopProbeKind_t k );
// plain words, never NULL: "walk", "crouch", "drop", "jump", "ride"
const char *CoopMove_LinkWords( coopLinkKind_t k );
