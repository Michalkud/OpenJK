#pragma once
// The jump simulator: an engine-free port of the game's movement rules for a jump (Pmove's walk, jump, Force jump hold,
// air move, step-slide, ground trace, fall damage; docs/coop/jump-physics.md 2), driven by the bot's own jump executor
// (g_coop_bot.cpp Bot_JumpStep: inputs change on 50 ms server frames, Pmove runs every 8 ms usercmd). It predicts what
// the bot's jump really does, so a plan can be checked before the bot tries it, and searched for (brute force).
//
// The world is a trace callback with a time: in the game gi.trace with the movers moved to where their trajectories put
// them at that time, so a jump is checked against platforms and doors as they will be. Pure module: no engine headers
// (unit tested), compiled into the JK2 game DLL.

#define COOPJUMPSIM_VERSION		1		// bump with every change to what the simulator predicts

typedef struct {
	float	fraction;
	float	endpos[3];
	float	normal[3];
	int		startSolid, allSolid;
} coopSimTrace_t;

// a box (mins, maxs around the origin) from start to end; timeMs: the simulated time since the simulation began
typedef void ( *coopSimTraceFn )( void *ctx, const float start[3], const float mins[3], const float maxs[3],
	const float end[3], int timeMs, coopSimTrace_t *out );

typedef struct {
	coopSimTraceFn	trace;
	void			*ctx;
	float			gravity;		// 800 (the worldspawn's "gravity")
	float			mins[3], maxs[3];	// the player's box around its origin (feet = origin + mins[2])
	int				stepMs;			// one Pmove (8: com_maxfps 125)
	int				decideMs;		// one server frame (50): the bot's inputs change only then
} coopSimWorld_t;

typedef struct {
	float	to[3];				// takeoff (feet)
	float	aim[3];				// faced from turnMs on (feet)
	float	yaw;				// facing during the run-up and the press, degrees
	float	speed;				// the run-up stick's speed (0..250): stick round(127 * speed / 250), kept in the air
	int		holdMs;				// jump held this long from the press (a multiple of 50); with releaseZ: at most this
	float	releaseZ;			// with useReleaseZ: let go at the first server frame the feet are at least this high
	int		useReleaseZ;
	int		turnMs;				// 0 none
	int		L;					// Force jump level 0..3
	int		forcePoints;		// 0..100 at the start
	int		startDelayMs;		// stand still (facing yaw) this long before running (a moving thing's window)
	float	failBelowZ;			// feet below this: fell, stop early
} coopJumpPlan_t;

#define COOPSIM_LANDED		1
#define COOPSIM_NO_PRESS	-1		// past the takeoff without a press (in the air there, or never reached it)
#define COOPSIM_TIMEOUT		-2		// not down within holdMs + 3000 of the press (or 6 s overall)
#define COOPSIM_FELL		-3		// below failBelowZ
#define COOPSIM_STUCK		-4		// inside something (all solid)

#define COOPSIM_MAX_ARC		64

typedef struct {
	int		result;				// COOPSIM_*
	float	land[3];			// feet where it came down (or where it ended)
	float	landNormal[3];
	float	apexZ;				// highest feet z after the press
	int		pressMs, landMs;	// from the simulation's start
	int		heldMs;				// how long jump was held (whole server frames)
	float	pressPos[3];		// feet at the press
	float	pressSpeed;
	int		hurt;				// the landing hurts (fall damage)
	int		fallDelta;
	int		steps, traces;
	int		numArc;				// feet every server frame from the press to the landing
	float	arc[COOPSIM_MAX_ARC][3];
	int		arcMs[COOPSIM_MAX_ARC];
} coopJumpResult_t;

void	CoopJumpSim_DefaultWorld( coopSimWorld_t *w );

// one jump as the bot would do it: from standing (or moving with startVel) at startFeet: wait startDelayMs, run up at
// yaw with the plan's stick, press at the takeoff, hold, turn, land. Returns out->result.
int		CoopJumpSim_Run( const coopSimWorld_t *w, const coopJumpPlan_t *plan, const float startFeet[3], const float startVel[3],
			coopJumpResult_t *out );

// the speed a standing run of this length reaches (8 ms frames: ground accel 12, friction 6, stopspeed 100)
float	CoopJumpSim_SpeedAfter( float runup, float stepMs );

// the stick (forwardmove) that runs at this speed
int		CoopJumpSim_Stick( float speed );

// the highest the feet rise at a Force level (a full hold), and the farthest a 50 ms-quantized hold carries at 250
extern const float coopJumpRise[4], coopJumpReach[4];
