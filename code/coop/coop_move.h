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
// down to the speed whose slide (no move pressed once arrived) carries the player from the radius to the point itself
int   CoopMove_ApproachSpeed( float dist, float radius );
// units a player moving at speed (units/s) slides on the ground with no move pressed (bg_pmove.cpp PM_Friction:
// pm_friction 6, pm_stopspeed 100)
float CoopMove_SlideDistance( float speed );

// A pit on a walk's way: floor samples every `spacing` units along the way ahead (has[i]: floor under a player's
// footprint within a hurting fall, z[i] its height; sample 0 is under the player). 1: a stretch with no floor begins
// within `within` units and a running player does not clear it (wider than COOP_MOVE_RUN_GAP, no floor seen after it,
// or the floor after it more than a step below the floor before it).
#define COOP_MOVE_RUN_GAP		48.0f		// footprint-sampled: a gap of about 72 (a run at 250 falls < a step)
int   CoopMove_PitAhead( const int *has, const float *z, int n, float spacing, float within );

// may the bot press use by itself (not a route's use step) where this would be pressed: a door, or a thing that
// opens doors only or nothing; never a thing with a use script or one that fires anything else (code wheels, panels)
int   CoopMove_AutoUseOk( int isDoor, int hasTarget, int hasScript, int targetsOnlyDoors );

typedef enum {
	COOP_HOP_FAILED,		// counts against the link
	COOP_HOP_CROSSED,		// counts for it
	COOP_HOP_UNCOUNTED,		// over, but says nothing about the link (the bot died, or met an enemy on the way)
	COOP_HOP_WAIT			// at the far end in the air: over once it lands
} coopHopVerdict_t;
// how a link hop's end counts: crossed only on the ground; a death or an enemy met on the way is not the link's fault
coopHopVerdict_t CoopMove_HopVerdict( int crossed, int onGround, int died, int enemyMet );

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

// Two bodies inside each other (co-op: each machine moves its own against the other's late copy; a hand-over or a revive
// onto the partner can leave them so). A trace that starts inside a body is stuck, so such a body is not solid for our
// move (G_CoopUnstickBegin), but only when we are really inside it, not touching it, and the move may not go deeper.
#define COOP_UNSTICK_INSIDE		-0.01f	// inside by more than this on every axis. A trace that starts exactly on a body's
										// side is already stuck in it (cm_trace: startout needs d1 > 0), so touching to
										// within this counts as inside; a body at rest stops 0.125 off (SURFACE_CLIP_EPSILON).
										// artus_topside: the AT-ST and Jan 0.2, and later 0.0-0.05, inside held both for minutes
#define COOP_UNSTICK_SLACK		0.01f	// a move that leaves us deeper by more than float noise is taken back (any more
										// a frame and a body creeps in: 0.5 let an AT-ST 18 deep into a player in 2 s)
#define COOP_UNSTICK_UNDER		8.0f	// under a body's edge (inside it least in height): as deep as this in height may
										// be walked (artus_topside's slopes raise a player under the AT-ST's foot)

#define COOP_UNSTICK_NUDGE		4.0f	// a hair inside (up to this): we step out of it, and it stays solid (artus_topside:
										// Jan 0.3 inside the AT-ST's side, both pushing in, stood for minutes)
#define COOP_UNSTICK_NUDGE_GAP	0.25f	// and this far past its side

// how far box a is inside box b on one axis (0 x, 1 y, 2 z; <= 0: apart or touching on it)
float CoopMove_BoxOverlap( const float amins[3], const float amaxs[3], const float bmins[3], const float bmaxs[3], int axis );
// the axis box a is inside box b least on: bodies part along it
int CoopMove_BoxDepthAxis( const float amins[3], const float amaxs[3], const float bmins[3], const float bmaxs[3] );
// how far box a is inside box b: the overlap on that axis (<= 0: apart or touching)
float CoopMove_BoxDepth( const float amins[3], const float amaxs[3], const float bmins[3], const float bmaxs[3] );
// a body we are this deep inside does not hold our move
int CoopMove_UnstickFrom( float depth );
// a body we are inside least in height and stand above, just on its top (depth < 0: a trace from there is not stuck):
// it stays solid, we stand on it (as SP). Deeper in it would hold us all-solid with no ground: it is opened
int CoopMove_UnstickStandsOn( int axis, float ourMiddleZ, float itsMiddleZ, float depth );
// so little inside that we step out of it instead of opening it
int CoopMove_UnstickNudge( float depth );
// a move changed our overlap on axis (the one we were inside least) from before to after: it went in too far
// (a before just short of touching counts as 0)
int CoopMove_UnstickDeeper( int axis, float before, float after );

// ---- riding lifts (bot_ride and RIDE links)
// One rider at a time: two players on one lift are pushed as one stuck body and the lift reverses on them. Who waits
// is fixed, so the two never both wait: the host goes first and waits only while the guest is aboard and it is not.
// The guest waits while the host is aboard (and gets off when both are), and, off the lift itself, while the host
// stands at the lift resting at their stop, about to get on, for at most COOP_RIDE_AT_LIFT_MS (a host that is not
// riding does not hold it longer). 1: this player waits off the lift for the partner's trip.
#define COOP_RIDE_AT_LIFT_MS	6000
int   CoopMove_RideYield( int isHost, int meAboard, int partnerAboard, int partnerAtLift, int atLiftMs );

// Where a player stands to set off a lift's trigger (a call panel, a use button, a walk-in trigger): its box inside
// the trigger's box by COOP_RIDE_IN_TRIGGER at least, and onLift 1: on the lift's top (its middle COOP_RIDE_ON_EDGE
// or more in from the top's edge), 0: beside the lift (its box COOP_RIDE_OFF_GAP clear of the lift's footprint).
// lift: the footprint's x y; trig: the trigger's box; feet: the floor the player stands on there (the top, or the
// floor by the lift). The point nearest prefer (x y) is out. 0: no such place (the trigger is not at that height,
// or not reachable that way).
#define COOP_RIDE_HALF			16.0f	// a player's box, half its width
#define COOP_RIDE_IN_TRIGGER	4.0f
#define COOP_RIDE_ON_EDGE		4.0f
#define COOP_RIDE_OFF_GAP		1.0f
int   CoopMove_RidePressSpot( const float liftMins[2], const float liftMaxs[2], const float trigMins[3], const float trigMaxs[3],
	float feet, int onLift, const float prefer[2], float out[2] );
// 1: a player at p (x y) stands where CoopMove_RidePressSpot looks (in the trigger's box, on or beside the lift). A
// trigger's brushes may fill only part of its box (kejim_base's coolant elevator: trigger 130 rings the shaft at the
// top floor, not the lift's top), so the bot tries such points against the brushes themselves.
// bot_straight: one leg of the supervisor's walk map, straight from where the bot stands (the takeoff) to a landing
// point, off the waypoint graph and with no pit guard. Modes: walk; crouch (held all the leg); drop (walk off the
// edge, up to 150 down); jump (a step up of 48 at most, no run-up: jump at the edge or on a stall, holding forward);
// gap (back to a run-up point first, then full speed through the takeoff, jump where the floor ends: 48-96 across,
// 136 diagonal, landing 24 higher to 96 lower). Done: within 24 across and 28 up or down, on the ground. Failed:
// more than 48 below the landing, 1.5 s without getting 8 nearer, or out of time (5 s unless asked). The partner in
// the line holds it (no pushing them off a ledge): it waits, the stall clock stopped, for 3 s at most.
enum { COOP_STRAIGHT_MODE_WALK, COOP_STRAIGHT_MODE_CROUCH, COOP_STRAIGHT_MODE_DROP, COOP_STRAIGHT_MODE_JUMP, COOP_STRAIGHT_MODE_GAP };
#define COOP_STRAIGHT_REACH			24.0f
#define COOP_STRAIGHT_REACH_Z		28.0f
#define COOP_STRAIGHT_FALL			48.0f
#define COOP_STRAIGHT_GAIN			8.0f
#define COOP_STRAIGHT_STALL_MS		1500
#define COOP_STRAIGHT_TIME_MS		5000	// unless asked
#define COOP_STRAIGHT_PARTNER_MS	3000
#define COOP_STRAIGHT_STUCK_MS		250		// jump mode: pressed on, no nearer for this long (against the ledge): jump
#define COOP_STRAIGHT_PRESSED		80.0f	// and moving slower than this
#define COOP_STRAIGHT_SETTLED		100.0f	// reached: at the landing and slower than this (else on, braking at it)
#define COOP_STRAIGHT_JUMP_AGAIN	700		// a jump that did not get it up: again after this
#define COOP_STRAIGHT_PAST_TAKEOFF	24.0f	// gap mode: this far past the takeoff with no edge seen: jump
#define COOP_STRAIGHT_OVER_EDGE		48.0f	// at the point but still up on the ground: on along the line up to this far past it
#define COOP_STRAIGHT_SLOW			40		// the slowest move (about 80 a second): less does not beat the floor's friction
#define COOP_STRAIGHT_WAY_SIDE		40.0f	// the partner this near the line (two half boxes and 10)
#define COOP_STRAIGHT_WAY_AHEAD		256.0f	// and at most this far ahead (past the point by 32 at most): where we land too
typedef struct {
	int		start;
	int		timeMs;
	float	best;			// the nearest it has been (3D) to what it heads for
	int		bestAt;
	int		waitSince;		// the partner in the line since (0: not)
	int		keepWait;		// set: the partner out of the line does not end the wait (a gap's walk back to its run-up
							// for the partner: the 3 s run on, and BLOCKED comes on time)
	float	startDz;		// the takeoff's z less the landing's (a jump up starts more than 48 below it)
} coopStraight_t;
enum {
	COOP_STRAIGHT_GO,
	COOP_STRAIGHT_WAIT,		// the partner in the line: stand
	COOP_STRAIGHT_REACHED,
	COOP_STRAIGHT_STALLED,	// 1.5 s without getting nearer
	COOP_STRAIGHT_FELL,		// more than 48 below the landing (and down from the takeoff)
	COOP_STRAIGHT_TIMEOUT,	// out of time
	COOP_STRAIGHT_BLOCKED	// the partner stayed in the line for 3 s
};
const char *CoopMove_StraightModeWord( int mode );
int   CoopMove_StraightMode( const char *word );			// -1: not a mode
// bot_straight's words after the command: <x> <y> <z> [<mode> [seconds] [<runup x> <y> <z>]]. Strict: numbers
// must be whole numbers in the text (no trailing letters), the word after z a mode, then exactly 0, 1, 3 or 4 numbers;
// a run-up only for a gap, within 200 of here; seconds above 0, 15 at most (more is cut to 15); the landing within 400 of here (a leg
// starts within 48 of its takeoff and is 136 across at most). 0 and *out filled, or the reason it is refused.
#define COOP_STRAIGHT_MAX_SECONDS	15
#define COOP_STRAIGHT_MAX_REACH		400.0f
#define COOP_STRAIGHT_MAX_RUNUP		200.0f	// a run-up point within this of the bot (a gap's is 64 back at most)
typedef struct {
	float	target[3];
	int		mode;
	int		timeMs;
	int		hasRunup;
	float	runup[3];
} coopStraightArgs_t;
const char *CoopMove_StraightParse( int count, const char *const *words, const float here[3], coopStraightArgs_t *out );
void  CoopMove_StraightBegin( coopStraight_t *s, int now, float dist, float startDz, int timeMs );
// a new thing to head for (gap: from the run-up point on to the landing): the stall clock starts over
void  CoopMove_StraightHeadFor( coopStraight_t *s, int now, float dist );
// flat, dz (our z less the landing's): to the landing; dist: 3D to what it heads for now; partnerInWay:
// CoopMove_StraightInWay (on the ground only: in the air there is no stopping); speed: across, now (reached only under
// COOP_STRAIGHT_SETTLED: on kejim_base's claw a bot that landed at a run and was told done slid on off its narrow top)
int   CoopMove_StraightStep( coopStraight_t *s, int now, float flat, float dz, float dist, int onGround, int partnerInWay, float speed );
// 1: jump now. edgeAhead: the floor ends before the next frame (this is the last ground contact); stuckMs: pressing on
// and getting no nearer that long, and moving at under COOP_STRAIGHT_PRESSED (against the ledge, not sliding along its
// foot: a jump from a slide flies back off it); speed: across, now; sinceJump: ms since the last jump (-1: none yet); pastTakeoff: how far
// along the line past the takeoff (gap). jump: at the edge or against the ledge, again if it did not get up; gap: once,
// at the edge (24 past the takeoff when no edge is seen)
int   CoopMove_StraightJump( int mode, int onGround, int edgeAhead, int stuckMs, float speed, int sinceJump, float pastTakeoff );
// the move (0..127) toward the point: a gap runs; a jump runs, but from 48 out to 24 slows to half (at the ledge's
// foot a bot at a run slides to and fro past the point); walk, crouch and drop slow from 96 out to 40 (about 80 a
// second) at the landing, so a drop is a step off the edge, not a flight past the ledge below, and a box-wide hole is
// not stepped over; in the air full again
int   CoopMove_StraightSpeed( int mode, int onGround, float flat );
// on the ground, stopping for the partner: the push (0..127) against the run (speed: across, now) that with the
// floor's friction (6 x the speed, 100 at least, a second) takes the speed to about 0 in one 50 ms frame and not
// past it: the game adds at most 12 x the push's speed a second (about 0.6 of it a frame). A full push at 250 flipped
// the run around, the bot ran back and turned again.
int   CoopMove_StraightBrake( float speed );
// in the air: the push (0..127) and its direction (dir, flat, unit) that turn the flight's velocity (vel, flat) toward
// the one that comes to rest at the landing (toPoint: from us to it, flat): 4 times the way left a second, 250 at most,
// in about one frame.
// Not "at the point at full push": on kejim_base's claw the bot flew over its landing at 107 and came down 10 past it,
// on the narrow top's edge, and slid off.
int   CoopMove_StraightAirSteer( const float toPoint[2], const float vel[2], float dir[2] );
// 1: on along the takeoff-to-landing line, not at the point: at the point (flat: across to it; past: how far along
// the line from the takeoff) but still up on the ground above the landing (dz: our z less the landing's): the floor
// holds the box until it is off the edge. At most COOP_STRAIGHT_OVER_EDGE past it
int   CoopMove_StraightOverEdge( int onGround, float dz, float flat, float lineLen, float past );
// 1: a partner at p stands in the line from `from` to `to` (ahead of us, near it across, at a height on the way)
int   CoopMove_StraightInWay( const float from[3], const float to[3], const float p[3] );
const char *CoopMove_StraightWords( int verdict );

// One press of a lift's control (Bot_RidePress) as a small state machine: Begin starts its clock over, so a second
// press from the same spot taps use again (a press used to keep the first one's clock and gave up at once).
typedef struct {
	int	pressing;
	int	since;			// at the spot since (0: not there yet)
} coopRidePress_t;
enum {
	COOP_PRESS_IDLE,	// no press
	COOP_PRESS_WALK,	// to the spot
	COOP_PRESS_WAIT,	// there: wait
	COOP_PRESS_TAP,		// there: tap use now
	COOP_PRESS_WENT,	// its script switched it off: it went (the press is over)
	COOP_PRESS_OUT,		// a walk-in one had its chance: out of it (over)
	COOP_PRESS_GIVE_UP	// a use one did not answer in 4 s (over)
};
#define COOP_PRESS_TAP_AFTER	300
#define COOP_PRESS_GIVE_UP_MS	4000
#define COOP_PRESS_ON_LIFT_MS	400
#define COOP_PRESS_WALK_IN_MS	1500
void  CoopMove_RidePressBegin( coopRidePress_t *p, int pressing );
// now: the time; atSpot: within reach of the spot; use: a use-button control; inactive: a script switched it off;
// onLift: set off from the lift's top (a walk-in one: out after 400 ms); delayMs: the trigger's delay; useDue: a use
// tap may go now
int   CoopMove_RidePressStep( coopRidePress_t *p, int now, int atSpot, int use, int inactive, int onLift, int delayMs, int useDue );
int   CoopMove_RideSpotOk( const float liftMins[2], const float liftMaxs[2], const float trigMins[3], const float trigMaxs[3],
	float feet, int onLift, const float p[2] );
