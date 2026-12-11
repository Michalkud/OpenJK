#pragma once
// The partner's player as this machine draws it (entity 1). Its state comes in the partner's snapshots, ~20 a
// second and unevenly (packets every 33 ms, a new state every 50 ms game frame: gaps of 33 and 66 ms). cgame's
// lerp between two snapshots of our own server added 50-80 ms more, so the body trailed the partner's machine by
// ~115 ms on a LAN while its animations (set when a snapshot is applied) showed after ~35 ms. So cgame draws the
// newest state instead, moved on with its velocity for the time since it came, and a new state that disagrees
// with where the body is drawn is blended in over a short while instead of popping. Drawing only: the game's
// entity (collision, AI) stays at the newest state. Also when a repeated animation restarted on the partner's
// machine. Pure module: no engine headers (unit tested), compiled into the JK2 game DLL.

#define COOP_PUPPET_EXTRAP_MS		80		// at most this far past the newest state (a gap is 66 ms at most)
#define COOP_PUPPET_BLEND_MS		100		// a correction is blended away over this
#define COOP_PUPPET_SNAP_DIST		256.0f	// a teleport or a respawn: taken as it is, no blend
#define COOP_PUPPET_STALE_MS		300		// not drawn this long (out of view): the next state is taken as it is

typedef struct {
	float	origin[3];
	float	velocity[3];
	float	angles[3];		// the partner's view angles, as a player is drawn
	float	gravity;		// in the air: pulls the extrapolated origin down (0 on the ground)
	int		noExtrap;		// on a mover (it carries the partner, not the velocity), dead, frozen: no extrapolation
	int		teleportBit;	// EF_TELEPORT_BIT: toggled when the origin jumps
	int		time;			// cgame's clock (cg.time) when it was applied: game time, which a slow-mo slows as it
							// slows the velocity (wall-clock ms overshot and pulled back in a slow-mo)
} coopPuppetState_t;

// moves to back so the box does not go into a wall or floor on the way from from (cgame's traces); grounded:
// the partner walks (steps up and down stairs), else it is in the air (no steps)
typedef void ( *coopPuppetClip_t )( const float from[3], float to[3], int grounded );

typedef struct {
	int					valid;
	coopPuppetState_t	state;
	float				posErr[3];		// where the body was drawn minus the new state's place, blended away
	float				angErr[3];
	int					errTime;
	int					drawnTime;		// the last draw (-1: none)
	int					cached;			// drawnOrigin/drawnAngles are for drawnTime and the current state
	float				drawnOrigin[3];	// the last draw's result: cgame draws several times a frame (effects)
	float				drawnAngles[3];
	coopPuppetClip_t	clip;
} coopPuppetDraw_t;

void	CoopPuppet_Reset( coopPuppetDraw_t *d );
void	CoopPuppet_Extrapolate( const coopPuppetState_t *s, int now, coopPuppetClip_t clip, float out[3] );
void	CoopPuppet_Take( coopPuppetDraw_t *d, const coopPuppetState_t *s, int now );	// a new state came
void	CoopPuppet_Draw( coopPuppetDraw_t *d, int now, float origin[3], float angles[3] );

#define COOP_ANIM_RESTART_MS		100		// the timer went up this much over what the time since the last state leaves

// the same animation as before, but its timer went up: the partner played it again (a second swing just like the
// first). elapsedMs is on the partner's clock (its commandTime), so our uneven gaps do not count; unknown: -1.
// A small top-up (a knockdown held 100 ms more) is no restart.
int		CoopAnim_Restarted( int oldAnim, int newAnim, int oldTimer, int newTimer, int elapsedMs );
