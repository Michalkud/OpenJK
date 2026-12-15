#include "g_headers.h"
#include "g_local.h"
#include "g_functions.h"
#include "b_local.h"
#include "g_icarus.h"
#include "g_coop.h"
#include "objectives.h"
#include "wp_saber.h"
#include "../../code/coop/coop_revive.h"
#include "../../code/coop/coop_tram.h"

// Death and respawn, player 2's carried state, skipping levels (design 10, 13, 22-24).

extern vec3_t	playerMins, playerMaxs;
extern qboolean	stop_icarus;
extern int		killPlayerTimer;
extern qboolean	G_ChangeMap( const char *mapname, const char *spawntarget, qboolean hub );	// g_utils: qtrue = the change goes
extern void		PM_SetLegsAnimTimer( gentity_t *ent, int *legsAnimTimer, int time );
extern void		PM_SetTorsoAnimTimer( gentity_t *ent, int *torsoAnimTimer, int time );
extern void		Player_RestoreFromPrevLevel( gentity_t *ent );
extern void		respawn( gentity_t *ent );
extern void		G_SetG2PlayerModel( gentity_t * const ent, const char *modelName, const char *customSkin, const char *surfOff, const char *surfOn );
extern void		target_level_change_use( gentity_t *self, gentity_t *other, gentity_t *activator );
extern void		WP_SaberInitBladeData( gentity_t *ent );
extern void		G_CreateG2AttachedWeaponModel( gentity_t *ent, const char *weaponModel );
extern bool		in_camera;
extern void		CGCam_SetFade( vec4_t dest );

#define COOP_BOTH_DEAD_MS		3000
#define COOP_P2STATE_MS			5000
#define COOP_NEAR_RETRY_MS		5000
#define COOP_RESPAWN_SHIELD_MS	3000	// a revived player stands up next to the partner, maybe in a fire lane
#define COOP_DANGER_SPOTS		8
#define COOP_DANGER_MS			45000	// a few respawn cycles (coop_respawnDelay 10 s and the death): two bad spots don't take turns
#define COOP_DANGER_RADIUS		96.0f
#define COOP_EDGE_RADIUS		48.0f	// a pit's edge we fell over: that bit of the edge, not the walkway next to it

static cvar_t	*coop_respawnDelay;
static int		g_coopDeathTime;		// level.time our player died, 0 alive
static int		g_coopBothDeadTime;
static int		g_coopLastCountdown;
static int		g_coopNextP2State;
static qboolean	g_coopNeedSent;
static qboolean	g_coopArrived;
static qboolean	g_coopObjectivesSent;	// host: the guest in the world has our objective table
static qboolean	g_coopGravityKnown;		// host: the guest in the world has g_gravity as of g_coopGravitySent
static float	g_coopGravitySent;
static byte		g_coopDeathFailed[MAX_MISSION_OBJ];	// pending objectives our player's death failed (a revive undoes it)
static int		g_coopNoSpotSince;		// the respawn has been waiting for a free spot next to the partner since
static qboolean	g_coopOnto;				// G_CoopRevive: onto the partner, not next to it
static int		g_coopPartnerGoneSince;	// dead, the partner is in the world but its character is not here yet, since
#define COOP_PARTNER_COMING_MS	15000	// that long at most: then a missing partner counts as dead
static qboolean	g_coopRevivedOnto;		// our last revive was onto the partner (until the next one)
static int		g_coopLastReviveAt;		// level.time of our last revive, 0 none (kept after the judgement)
static int		g_coopBeatenSent;		// guest: level.time of our last "beaten", 0 none
static int		g_coopTramSince;		// host: level.time the cairn_reactor tram was last seen stuck, 0 not stuck
static qboolean	g_coopTramReloaded;		// host: the reload for it is asked (until the level is loaded again)

qboolean G_CoopOntoPartner( void ) {
	return g_coopOnto;
}

static int		g_coopThrowKnown = -1;	// saber throw while alive (the bit, -1 unknown): dropping the saber at death grants it
static int		g_coopThrowLevel;
static qboolean	g_coopNearPending;		// guest: the host asked us to come next to Kyle
static int		g_coopNearUntil;		// level.time the tries give up, 0 not started
static qboolean	g_coopNeedPending;		// host: p2need waits for player 2's character (a loaded save gives Kyle his weapons late)
static int		g_coopShieldUntil;		// level.time our revived player takes damage again
static qboolean	g_coopCameWithState;	// guest: playersave was set at InitGame (the host's level change), before the map-start autosave fills it

typedef struct {
	vec3_t		org;
	int			time;					// level.time of the last hit there
	qboolean	used;
	qboolean	edge;					// a pit's edge we fell over: no spot there, but the partner may stand at it
} coopDanger_t;
static coopDanger_t	g_coopDanger[COOP_DANGER_SPOTS];	// where the world hurt our player lately
static int			g_coopDangerNext;

// A revive that the world killed right there, at once, was put somewhere bad (a rim, a fire lane): no revive goes
// there for a while. A death after walking away from the spot says nothing about the spot.
#define COOP_BAD_SPOTS			16
#define COOP_BAD_SPOT_MS		10000	// a death this soon after a revive
#define COOP_BAD_SPOT_RADIUS	48.0f	// in 2D: the spot itself, not all of the ring next to the partner (its neighbours are 44-98 away)
#define COOP_BAD_SPOT_HEIGHT	48.0f	// and this close in height (a partner mid-jump looks from higher up)
#define COOP_BAD_SPOT_LIFE		120000	// then the spot may be tried again: the world changes (a ramp, a fire that went out)
#define COOP_WORLD_DEATH_MS		500		// the world hurt us this close to the death: the world killed us
#define COOP_ONTO_HOLD_MS		COOP_REVIVE_WAIT_MAX_MS	// a revive onto the partner died there: the next one waits this
										// long at most for it to move (the supervisor calls a player dead for 60 s a bug, a bot
										// at its goal never moves). The no-spot wait's cap: the bar is older than the wait, so
										// the hold always ends first and the cap never cuts it short
typedef struct {
	vec3_t		org;
	int			time;					// level.time it was barred
	qboolean	used;
	qboolean	onto;					// barred by a revive onto the partner (only these hold the next revive back)
	qboolean	diedThere;				// the world killed us at the spot's height (a hurt, a fire), not below it after a fall
} coopBadSpot_t;
static coopBadSpot_t	g_coopBadSpot[COOP_BAD_SPOTS];
static int			g_coopBadSpotNext;
static vec3_t		g_coopReviveSpot;
static int			g_coopReviveTime;	// level.time of our last revive next to the partner, 0 none
static int			g_coopDiedAt;		// level.time our player's health went to 0, 0 alive
static vec3_t		g_coopDiedOrg;		// where it died
static int			g_coopWorldHitTime;	// level.time the world (not a character) last hurt our player
static qboolean		g_coopWasAlive;
static vec3_t		g_coopPartnerGround;	// where the partner last stood on the ground
static qboolean		g_coopPartnerGroundSet;
static qboolean		g_coopPartnerOnGround;	// it stands on the ground this frame
static int			g_coopTeleportBit;		// our EF_TELEPORT_BIT last frame: a change with a jump in place is a teleport
static int		g_coopCrusherAwakeAt[MAX_GENTITIES];	// level.time a crusher last had an enemy or walked, 0 never

// A level change asked while our player lies dead and the partner lives (G_ChangeMap): SP drops it, a death there
// ends the game. In coop we are back in seconds, but what asked is gone (a used trigger_once, a script that went
// on, coop_skiplevel), and the level could not be left any more. It waits for our revive instead (never carries a
// dead player into the next map); a reload (both dead) drops it with the level.
static qboolean		g_coopHeldChange;
static char			g_coopHeldMap[MAX_QPATH];
static char			g_coopHeldSpawn[MAX_QPATH];
static qboolean		g_coopHeldHub;
static vec3_t		g_coopLastOrigin;		// where we were last frame
#define COOP_TELEPORT_MOVE		48.0f		// a frame's move this far sideways (or twice that up or down) with the bit's
											// change is a teleport; the bit also flips on a duck in the air, in place
#define COOP_PARTNER_GROUND_NEAR	256.0f	// further from it than this: the partner was moved, not jumping

// A pit kills at its bottom, but the danger is where we fell from: our last place on the ground
static vec3_t		g_coopLastGround;
static qboolean		g_coopLastGroundSet;
static int			g_coopFallTime;		// level.time of the last fall hit since we left the ground there, 0 none
#define COOP_FALL_RESET_MS		1000	// back on the ground this long after the last fall hit: a new takeoff

// a falling death (trigger_hurt's, target_kill's) fades our view to black and locks the third person camera: SP
// reloads after it, coop goes on, so the follow of the partner while we wait and the revive undo both. A script's
// or a cutscene's fade is not ours to undo
static qboolean	g_coopFallFade;

void G_CoopNoteFallFade( void ) {
	g_coopFallFade = qtrue;
}

void G_CoopClearFallFade( void ) {
	if ( !g_coopFallFade ) {
		return;
	}
	g_coopFallFade = qfalse;
	vec4_t clear = { 0, 0, 0, 0 };
	CGCam_SetFade( clear );
	cg.overrides.active &= ~CG_OVERRIDE_3RD_PERSON_CDP;
	gi.Printf( "COOP: the falling death's fade and camera lock undone\n" );
}

void G_CoopLifeInit( void ) {
	g_coopFallFade = qfalse;
	coop_respawnDelay = gi.cvar( "coop_respawnDelay", "10", CVAR_ARCHIVE );
	g_coopDeathTime = 0;
	g_coopShieldUntil = 0;
	g_coopBothDeadTime = 0;
	g_coopLastCountdown = -1;
	g_coopNextP2State = 0;
	g_coopNeedSent = qfalse;
	g_coopNeedPending = qfalse;
	g_coopArrived = qfalse;
	g_coopObjectivesSent = qfalse;
	g_coopGravityKnown = qfalse;
	memset( g_coopDeathFailed, 0, sizeof( g_coopDeathFailed ) );
	g_coopNoSpotSince = 0;
	g_coopOnto = qfalse;
	g_coopPartnerGoneSince = 0;
	g_coopRevivedOnto = qfalse;
	g_coopLastReviveAt = 0;
	g_coopBeatenSent = 0;
	g_coopTramSince = 0;
	g_coopTramReloaded = qfalse;
	g_coopPartnerOnGround = qfalse;
	g_coopThrowKnown = -1;
	g_coopNearPending = qfalse;
	memset( g_coopDanger, 0, sizeof( g_coopDanger ) );
	g_coopDangerNext = 0;
	memset( g_coopBadSpot, 0, sizeof( g_coopBadSpot ) );
	g_coopBadSpotNext = 0;
	g_coopReviveTime = 0;
	g_coopDiedAt = 0;
	g_coopWorldHitTime = 0;
	g_coopPartnerGroundSet = qfalse;
	g_coopWasAlive = qfalse;
	g_coopLastGroundSet = qfalse;
	g_coopFallTime = 0;
	memset( g_coopCrusherAwakeAt, 0, sizeof( g_coopCrusherAwakeAt ) );
	g_coopHeldChange = qfalse;
	char s[16];
	gi.Cvar_VariableStringBuffer( "playersave", s, sizeof( s ) );
	g_coopCameWithState = (qboolean)( s[0] != 0 );
	// the host keeps the guest's last state (design 23); a fresh host starts without one
	gi.cvar( "coop_p2save", "", 0 );
	gi.cvar( "coop_p2ammo", "", 0 );
	gi.cvar( "coop_p2inv", "", 0 );
	gi.cvar( "coop_p2fplvl", "", 0 );
}

// ---------------------------------------------------------------- respawn next to the partner (design 10)

// G_Damage: our player was just revived, damage waits a moment (not what DAMAGE_NO_PROTECTION does: pits, kill;
// not a crush either: a mover would stay blocked by us)
qboolean G_CoopRespawnShield( const gentity_t *targ, int dflags, int mod ) {
	return (qboolean)( targ->s.number == 0 && level.time < g_coopShieldUntil && !( dflags & DAMAGE_NO_PROTECTION ) && mod != MOD_CRUSH );
}

// G_Damage: the world hurt our player here (fire lanes, explosions, hurts, lava; not a character's shot,
// a fall or a crush): placing us next to the partner keeps away from it for a while (yavin_final fireballs)
static qboolean G_CoopDangerLive( const coopDanger_t *d ) {
	return (qboolean)( d->used && d->time <= level.time && level.time - d->time < COOP_DANGER_MS );	// a load moves time back
}

static qboolean G_CoopIsCharacter( const gentity_t *ent ) {
	return (qboolean)( ent && ( ent->client || ent->s.eType == ET_PLAYER ) );
}

// qtrue when it is a new spot
static float G_CoopDangerRadius( const coopDanger_t *d ) {
	return d->edge ? COOP_EDGE_RADIUS : COOP_DANGER_RADIUS;
}

static qboolean G_CoopAddDanger( const vec3_t org, qboolean edge ) {
	for ( int i = 0; i < COOP_DANGER_SPOTS; i++ ) {
		coopDanger_t *d = &g_coopDanger[i];
		if ( G_CoopDangerLive( d ) && d->edge == edge
			&& DistanceSquared( d->org, org ) < G_CoopDangerRadius( d ) * G_CoopDangerRadius( d ) * 0.25f ) {
			d->time = level.time;		// the same spot again (a burst is many hits): older spots stay known
			return qfalse;
		}
	}
	coopDanger_t *d = &g_coopDanger[g_coopDangerNext];
	g_coopDangerNext = ( g_coopDangerNext + 1 ) % COOP_DANGER_SPOTS;
	VectorCopy( org, d->org );
	d->time = level.time;
	d->used = qtrue;
	d->edge = edge;
	return qtrue;
}

static qboolean G_CoopSpotsMatch( const vec3_t a, const vec3_t b );

void G_CoopNoteDanger( const gentity_t *targ, const gentity_t *inflictor, const gentity_t *attacker, int mod ) {
	if ( g_coopMode == COOP_MODE_SOLO || targ->s.number != 0 || mod == MOD_CRUSH
		|| G_CoopIsCharacter( attacker ) || G_CoopIsCharacter( inflictor ) ) {
		return;
	}
	if ( targ->health <= 0 ) {
		// our body, hit where it lies (the hit that killed us came while we lived): it says nothing of where a
		// living player gets hurt, and a body next to the partner, hit again and again, kept a danger spot fresh
		// by the partner and our revive waiting for good (artus_topside: 84 hits, dead 76 s)
		return;
	}
	g_coopWorldHitTime = level.time;
	if ( mod == MOD_FALLING ) {
		// a hard landing is no place to avoid; a pit's falling trigger_hurt is, at the edge we fell over: the first
		// hit names it, the rest of the fall (the shield lets us land alive at the bottom) does not move it
		if ( inflictor && inflictor->classname && !Q_stricmp( inflictor->classname, "trigger_hurt" ) ) {
			// not after a revive onto the partner: that edge is the partner's own place, which keeps the spots
			// next to it barred for good if every fall from there renews it
			const qboolean ontoEdge = (qboolean)( g_coopRevivedOnto && g_coopLastReviveAt && level.time >= g_coopLastReviveAt
				&& level.time - g_coopLastReviveAt < COOP_BAD_SPOT_MS && g_coopLastGroundSet && G_CoopSpotsMatch( g_coopLastGround, g_coopReviveSpot ) );
			if ( !g_coopFallTime && g_coopLastGroundSet && !ontoEdge && G_CoopAddDanger( g_coopLastGround, qtrue ) ) {
				gi.Printf( "COOP: fell into a pit from (%.0f %.0f %.0f), placing us keeps away from there\n",
					g_coopLastGround[0], g_coopLastGround[1], g_coopLastGround[2] );
			}
			g_coopFallTime = level.time;
		}
		return;
	}
	if ( G_CoopAddDanger( targ->currentOrigin, qfalse ) ) {
		gi.Printf( "COOP: the world hurt us at (%.0f %.0f %.0f) (mod %d, %s by %s), placing us keeps away from there\n",
			targ->currentOrigin[0], targ->currentOrigin[1], targ->currentOrigin[2], mod,
			inflictor && inflictor->classname ? inflictor->classname : "-", attacker && attacker->classname ? attacker->classname : "-" );
	}
}

// G_CoopLifeFrame: where our player last stood, and when it died
static void G_CoopTrackGround( const gentity_t *self ) {
	if ( !self->client || g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	const qboolean alive = (qboolean)( self->health > 0 );
	if ( g_coopWasAlive && !alive ) {
		g_coopDiedAt = level.time;
		VectorCopy( self->currentOrigin, g_coopDiedOrg );
	}
	g_coopWasAlive = alive;
	const int bit = self->client->ps.eFlags & EF_TELEPORT_BIT;
	if ( bit != g_coopTeleportBit ) {
		g_coopTeleportBit = bit;
		const qboolean jumped = (qboolean)( DistanceHorizontalSquared( self->currentOrigin, g_coopLastOrigin ) > COOP_TELEPORT_MOVE * COOP_TELEPORT_MOVE
			|| fabsf( self->currentOrigin[2] - g_coopLastOrigin[2] ) > 2 * COOP_TELEPORT_MOVE );
		if ( alive && jumped && g_coopReviveTime ) {
			g_coopReviveTime = 0;		// teleported since the revive (setviewpos, a script): its spot is not what kills us now
			gi.Printf( "COOP: moved away by a teleport after the revive, its spot is not judged\n" );
		}
	}
	VectorCopy( self->currentOrigin, g_coopLastOrigin );
	if ( !alive || self->client->ps.groundEntityNum == ENTITYNUM_NONE ) {
		return;
	}
	if ( g_coopFallTime && level.time >= g_coopFallTime && level.time - g_coopFallTime < COOP_FALL_RESET_MS ) {
		return;		// standing at a pit's bottom inside its trigger: not a place we fell from
	}
	g_coopFallTime = 0;
	VectorCopy( self->currentOrigin, g_coopLastGround );
	g_coopLastGroundSet = qtrue;
}

static qboolean G_CoopSpotsMatch( const vec3_t a, const vec3_t b ) {
	const float dx = a[0] - b[0], dy = a[1] - b[1];
	return (qboolean)( dx * dx + dy * dy < COOP_BAD_SPOT_RADIUS * COOP_BAD_SPOT_RADIUS && fabsf( a[2] - b[2] ) < COOP_BAD_SPOT_HEIGHT );
}

// the bot, once dead: this death came from a pit's falling trigger
qboolean G_CoopDiedFalling( void ) {
	return (qboolean)( g_entities[0].health <= 0 && g_coopFallTime != 0 );
}

// G_CoopLifeFrame: where the partner last stood on the ground (a revive onto it goes there, not into the air)
static void G_CoopTrackPartnerGround( void ) {
	g_coopPartnerOnGround = qfalse;
	const gentity_t *partner = G_PlayerNum( 1 );
	if ( !partner || !partner->inuse || partner->health <= 0 || !G_CoopPartnerInWorld() ) {
		return;
	}
	trace_t tr;
	vec3_t down;
	VectorSet( down, partner->currentOrigin[0], partner->currentOrigin[1], partner->currentOrigin[2] - 4 );
	gi.trace( &tr, partner->currentOrigin, playerMins, playerMaxs, down, partner->s.number,
		MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.allsolid || tr.fraction >= 1.0f || tr.plane.normal[2] < MIN_WALK_NORMAL ) {
		return;
	}
	VectorCopy( partner->currentOrigin, g_coopPartnerGround );
	g_coopPartnerGroundSet = qtrue;
	g_coopPartnerOnGround = qtrue;
}

// the partner's place to put us onto: where it last stood if that is near org (a jump, a fall), else org
void G_CoopPartnerGround( const vec3_t org, vec3_t out ) {
	if ( g_coopPartnerGroundSet && DistanceSquared( g_coopPartnerGround, org ) < COOP_PARTNER_GROUND_NEAR * COOP_PARTNER_GROUND_NEAR ) {
		VectorCopy( g_coopPartnerGround, out );
	} else {
		VectorCopy( org, out );
	}
}

// placing our player: a revive there was killed by the world right there, lately
qboolean G_CoopBadSpot( const vec3_t spot ) {
	for ( int i = 0; i < COOP_BAD_SPOTS; i++ ) {
		const coopBadSpot_t *b = &g_coopBadSpot[i];
		if ( b->used && b->time <= level.time && level.time - b->time < COOP_BAD_SPOT_LIFE && G_CoopSpotsMatch( b->org, spot ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

// G_CoopRespawnThink, no free spot: wait before a revive onto the partner? Only when a revive onto it was killed by
// the world right there in the last COOP_ONTO_HOLD_MS, and, if that death was a fall from it, the partner does not stand
// there now: a revive onto a partner standing alive on that ground lands on its floor, a fall from it is our own walk
static qboolean G_CoopOntoHold( const gentity_t *partner, const vec3_t onto ) {
	const qboolean partnerThere = (qboolean)( g_coopPartnerOnGround && G_CoopSpotsMatch( partner->currentOrigin, onto ) );
	for ( int i = 0; i < COOP_BAD_SPOTS; i++ ) {
		const coopBadSpot_t *b = &g_coopBadSpot[i];
		// a fall off the partner's floor was our own walk; dying on it (a hurt the partner stands in, god mode) is not
		if ( b->used && b->onto && ( b->diedThere || !partnerThere ) && b->time <= level.time
			&& level.time - b->time < COOP_ONTO_HOLD_MS && G_CoopSpotsMatch( b->org, onto ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

// G_CoopRespawnThink, the first frame dead: a revive the world killed soon and right there marks its spot
static void G_CoopNoteReviveDeath( void ) {
	const int diedAt = g_coopDiedAt ? g_coopDiedAt : level.time;
	const int lived = diedAt - g_coopReviveTime;
	const qboolean judged = (qboolean)( g_coopReviveTime && lived >= 0 && lived < COOP_BAD_SPOT_MS );
	g_coopReviveTime = 0;
	if ( !judged ) {
		return;
	}
	// the world killed us (a fall, a hurt, a fire), not a character, and where we stood last (a fall: the edge we
	// went over) or where we died is the spot: a bot that walked away and fell elsewhere did not die of the spot
	const qboolean world = (qboolean)( g_coopWorldHitTime && diedAt >= g_coopWorldHitTime && diedAt - g_coopWorldHitTime <= COOP_WORLD_DEATH_MS );
	const qboolean here = (qboolean)( ( g_coopLastGroundSet && G_CoopSpotsMatch( g_coopLastGround, g_coopReviveSpot ) )
		|| G_CoopSpotsMatch( g_coopDiedOrg, g_coopReviveSpot ) );
	if ( !world || !here ) {
		gi.Printf( "COOP: died %.1f s after the revive at (%.0f %.0f %.0f), %s: the spot stays allowed\n", lived / 1000.0f,
			g_coopReviveSpot[0], g_coopReviveSpot[1], g_coopReviveSpot[2], !world ? "not by the world" : "away from it" );
		return;
	}
	// height only: a bot walks on inside a hurt for the 3 s of the shield; a fall dies far below
	const qboolean diedThere = (qboolean)( fabsf( g_coopDiedOrg[2] - g_coopReviveSpot[2] ) < COOP_BAD_SPOT_HEIGHT );
	coopBadSpot_t *b = NULL;
	for ( int i = 0; i < COOP_BAD_SPOTS && !b; i++ ) {
		coopBadSpot_t *o = &g_coopBadSpot[i];
		if ( o->used && o->time <= level.time && level.time - o->time < COOP_BAD_SPOT_LIFE && G_CoopSpotsMatch( o->org, g_coopReviveSpot ) ) {
			b = o;
		}
	}
	if ( b && !g_coopRevivedOnto ) {
		return;		// barred already (only an onto-revive goes there): one bar is enough
	}
	if ( !b ) {		// a bar the onto fallback renews: the next onto-revive there holds back again, not dies every 8 s
		b = &g_coopBadSpot[g_coopBadSpotNext];
		g_coopBadSpotNext = ( g_coopBadSpotNext + 1 ) % COOP_BAD_SPOTS;
		VectorCopy( g_coopReviveSpot, b->org );
	}
	b->time = level.time;
	b->used = qtrue;
	b->onto = g_coopRevivedOnto;
	b->diedThere = diedThere;
	gi.Printf( "COOP: the world killed us %.1f s after the revive%s at (%.0f %.0f %.0f), right there (died at %.0f %.0f %.0f): no revive goes there for %d s\n",
		lived / 1000.0f, b->onto ? " onto the partner" : "", g_coopReviveSpot[0], g_coopReviveSpot[1], g_coopReviveSpot[2],
		g_coopDiedOrg[0], g_coopDiedOrg[1], g_coopDiedOrg[2], COOP_BAD_SPOT_LIFE / 1000 );
}

static qboolean G_CoopNearDangerOf( const vec3_t spot, qboolean edges ) {
	for ( int i = 0; i < COOP_DANGER_SPOTS; i++ ) {
		const coopDanger_t *d = &g_coopDanger[i];
		if ( G_CoopDangerLive( d ) && ( edges || !d->edge ) && DistanceSquared( d->org, spot ) < G_CoopDangerRadius( d ) * G_CoopDangerRadius( d ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

qboolean G_CoopNearDanger( const vec3_t spot ) {
	return G_CoopNearDangerOf( spot, qtrue );
}

// ---------------------------------------------------------------- crushers (coop_revive.h)


// an NPC (a player may be an AT-ST too: bg_pmove), hostile to the players, alive, in the world, not held by a script.
// On a replica too: class and team come from its npcs.cfg entry, health, flags and linking with every snapshot.
static qboolean G_CoopIsCrusher( const gentity_t *ent ) {
	return (qboolean)( ent->inuse && ent->client && ent->s.number >= MAX_CLIENTS && ent->health > 0 && ent->linked
		&& ( ent->client->NPC_class == CLASS_ATST || ent->client->NPC_class == CLASS_GALAKMECH )
		&& ent->client->playerTeam != TEAM_PLAYER && ent->client->enemyTeam == TEAM_PLAYER
		&& !( ent->svFlags & SVF_ICARUS_FREEZE ) );
}

// G_CoopLifeFrame: which crushers are awake (the owner's enemy and move come with every snapshot to a replica)
static void G_CoopTrackCrushers( void ) {
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !G_CoopIsCrusher( ent ) ) {
			g_coopCrusherAwakeAt[i] = 0;
			continue;
		}
		if ( ( ent->enemy && ent->enemy->inuse ) || ent->client->ps.velocity[0] || ent->client->ps.velocity[1] ) {
			g_coopCrusherAwakeAt[i] = level.time;
		}
	}
}

// the awake crusher nearest to spot sideways (NULL none) and whether spot is within its reach
static const gentity_t *G_CoopNearestCrusher( const vec3_t spot, float *dist, qboolean *near ) {
	const gentity_t *best = NULL;
	*near = qfalse;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !G_CoopIsCrusher( ent ) || !CoopRevive_CrusherAwake( level.time, g_coopCrusherAwakeAt[i] ) ) {
			continue;
		}
		const float d = DistanceHorizontal( spot, ent->currentOrigin );
		const qboolean in = (qboolean)CoopRevive_NearCrusher( spot, ent->currentOrigin, ent->currentOrigin[2] + ent->mins[2],
			ent->currentOrigin[2] + ent->maxs[2] );
		if ( in && !*near ) {
			best = NULL;	// one in reach comes before any out of it
		}
		if ( ( in || !*near ) && ( !best || d < *dist ) ) {
			best = ent;
			*dist = d;
			*near = in;
		}
	}
	return best;
}

qboolean G_CoopNearCrusher( const vec3_t spot ) {
	float dist;
	qboolean near;
	return (qboolean)( G_CoopNearestCrusher( spot, &dist, &near ) && near );
}

qboolean G_CoopAnyCrusherAwake( void ) {
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		if ( g_coopCrusherAwakeAt[i] && CoopRevive_CrusherAwake( level.time, g_coopCrusherAwakeAt[i] ) && G_CoopIsCrusher( &g_entities[i] ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

const gentity_t *G_CoopCrusherReaching( const vec3_t spot ) {
	float dist;
	qboolean near;
	const gentity_t *crusher = G_CoopNearestCrusher( spot, &dist, &near );
	return near ? crusher : NULL;
}

// the partner lives, so our death only waits for a respawn: no SP mission failed screen, scripts go on
qboolean G_CoopPartnerAlive( void ) {
	const gentity_t *partner = G_PlayerNum( 1 );
	return (qboolean)( G_CoopPartnerInWorld() && partner && partner->health > 0 );
}

qboolean G_CoopHoldLevelChange( const char *mapname, const char *spawntarget, qboolean hub ) {
	if ( g_coopMode != COOP_MODE_HOST || !mapname || !G_CoopPartnerAlive() ) {
		return qfalse;
	}
	if ( !spawntarget ) {
		spawntarget = "";
	}
	if ( g_coopHeldChange && !Q_stricmp( g_coopHeldMap, mapname ) && !Q_stricmp( g_coopHeldSpawn, spawntarget ) ) {
		return qtrue;	// a trigger touched again while we lie dead: held already, said already
	}
	Q_strncpyz( g_coopHeldMap, mapname, sizeof( g_coopHeldMap ) );
	Q_strncpyz( g_coopHeldSpawn, spawntarget, sizeof( g_coopHeldSpawn ) );
	g_coopHeldHub = hub;
	g_coopHeldChange = qtrue;
	gi.Printf( "COOP: level change to %s waits for our player's respawn\n", mapname );
	return qtrue;
}

static void G_CoopRevive( gentity_t *ent, const vec3_t near );

// G_CoopLifeFrame: we live again, the held level change goes on. In a cutscene nobody is revived (ClientThink_real
// returns for us in a camera before the dead branch), and a change asked inside one (an end-of-level cutscene) would
// wait for good: the revive is done here, next to the partner, and the change goes on at once
static void G_CoopHeldChangeFrame( gentity_t *self ) {
	if ( !g_coopHeldChange || !self->client ) {
		return;
	}
	if ( self->health <= 0 || self->client->ps.pm_type == PM_DEAD ) {
		const gentity_t *partner = G_PlayerNum( 1 );
		if ( !in_camera || !G_CoopPartnerAlive() || !partner ) {
			return;		// the respawn comes (or both are dead: the reload drops the change)
		}
		gi.Printf( "COOP: a cutscene holds our respawn, reviving now for the held level change to %s\n", g_coopHeldMap );
		G_CoopRevive( self, partner->currentOrigin );
		g_coopNoSpotSince = 0;		// as G_CoopRespawnThink after its revive: this death is over
		g_coopDeathTime = 0;
	}
	if ( G_ChangeMap( g_coopHeldMap, g_coopHeldSpawn, g_coopHeldHub ) ) {
		g_coopHeldChange = qfalse;	// only once the game took it (G_ChangeMap still says no while the allies turn on us)
		gi.Printf( "COOP: we live, the held level change to %s goes on\n", g_coopHeldMap );
	}
}

// Whether the partner lives is decided again every frame after our death (G_CoopRespawnThink): a player that
// died alone, the SP way, is still revived when the partner comes in. So a death notes what it failed...
void G_CoopNoteDeathObjectives( const gentity_t *ent ) {
	if ( g_coopMode == COOP_MODE_SOLO || ent->s.number != 0 || !ent->client ) {
		return;
	}
	for ( int i = 0; i < MAX_MISSION_OBJ; i++ ) {
		const objectives_t *obj = &ent->client->sess.mission_objectives[i];
		g_coopDeathFailed[i] = (byte)( obj->status == OBJECTIVE_STAT_PENDING && obj->display );
	}
}

// A dead player's gun: SP drops it (TossClientItems, count 0, never freed) because a death ends the game.
// A coop player is revived with every weapon it had (G_CoopRevive), so the drop would only be a copy, and one
// per death stays for good: deaths in a loop filled the map (kejim_post, G_Spawn: no free entities). The
// saber and a primed thermal still go as in SP; a living player's drop (a script's "drop", a disarm) too.
qboolean G_CoopKeepsDeathWeapon( const gentity_t *self ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && self && self->client && self->s.number < MAX_CLIENTS
		&& self->health <= 0 );
}

// ...and the revive puts those back to pending; the host tells the guest again
static void G_CoopUndoDeathObjectives( gentity_t *ent ) {
	int restored = 0;
	for ( int i = 0; i < MAX_MISSION_OBJ; i++ ) {
		objectives_t *obj = &ent->client->sess.mission_objectives[i];
		if ( g_coopDeathFailed[i] && obj->status == OBJECTIVE_STAT_FAILED ) {
			obj->status = OBJECTIVE_STAT_PENDING;
			restored++;
		}
		g_coopDeathFailed[i] = 0;
	}
	if ( restored ) {
		gi.Printf( "COOP: %d objectives our death had failed are open again\n", restored );
		g_coopObjectivesSent = qfalse;
	}
}

// a weapon in hand when the held one is none or not owned (the dead hold none: a revive, a level change while dead):
// a gun before the saber (Jan has no saber, G_CoopP2Restrict takes Kyle's), else the first one owned
void G_CoopHoldWeapon( gclient_t *cl ) {
	const int owned = cl->ps.stats[STAT_WEAPONS] & ~( 1 << WP_NONE );
	if ( !owned || ( cl->ps.weapon > WP_NONE && cl->ps.weapon < WP_NUM_WEAPONS && ( owned & ( 1 << cl->ps.weapon ) ) ) ) {
		return;
	}
	static const int prefer[] = { WP_BLASTER, WP_BRYAR_PISTOL, WP_SABER };
	int pick = WP_NONE;
	for ( size_t p = 0; p < ARRAY_LEN( prefer ) && pick == WP_NONE; p++ ) {
		if ( owned & ( 1 << prefer[p] ) ) {
			pick = prefer[p];
		}
	}
	for ( int w = WP_NONE + 1; w < WP_NUM_WEAPONS && pick == WP_NONE; w++ ) {
		if ( owned & ( 1 << w ) ) {
			pick = w;
		}
	}
	cl->ps.weapon = pick;
	cl->ps.weaponstate = WEAPON_READY;
}

static void G_CoopRevive( gentity_t *ent, const vec3_t near ) {
	gclient_t *cl = ent->client;
	G_CoopUndoDeathObjectives( ent );
	if ( cl->dismembered || ( ent->flags & FL_DISINTEGRATED ) ) {
		gi.G2API_CleanGhoul2Models( ent->ghoul2 );
		ent->playerModel = -1;
		ent->weaponModel = -1;
		G_SetG2PlayerModel( ent, ent->NPC_type ? ent->NPC_type : "kyle", NULL, NULL, NULL );
		cl->dismembered = qfalse;
	}
	ent->flags &= ~FL_DISINTEGRATED;
	ent->health = cl->ps.stats[STAT_HEALTH] = 100;
	cl->ps.stats[STAT_ARMOR] = 0;
	cl->ps.pm_type = PM_NORMAL;
	cl->ps.eFlags &= ~EF_NODRAW;
	ent->takedamage = qtrue;
	ent->contents = CONTENTS_BODY;
	ent->e_DieFunc = dieF_player_die;
	if ( !ent->sequencer ) {
		// player_die keeps our scripts in coop, but a save an older build made after a revive has none:
		// new ones and the name "kyle" back, as ClientSpawn gives them, or the level's affect( "kyle" ) finds no one
		ICARUS_InitEnt( ent );
	}
	// a stop is the SP "mission over": the dead screen, the guilt death or health 0 by a script, all a death's,
	// and the allies turning on us (NPC_reactions) while no partner lived; the revive undoes each, the last one
	// though the allies stay hostile
	stop_icarus = qfalse;
	killPlayerTimer = 0;	// the allies' turn would kill us again, and a pending one blocks saves and map changes
	cl->ps.friction = 6;	// as ClientSpawn: a fall or blast death set 0 or 1, we would slide
	cl->ps.pm_flags &= ~PMF_SLOW_MO_FALL;	// a pit's falling death: the slow fall animation
	G_CoopClearFallFade();
	ent->flags &= ~FL_NO_KNOCKBACK;	// Q3_Kill
	VectorCopy( playerMins, ent->mins );
	VectorCopy( playerMaxs, ent->maxs );
	if ( cl->ps.stats[STAT_WEAPONS] & ( 1 << WP_SABER ) ) {
		// the death dropped the saber or freed it (player_die): a new one in the hand, as ClientSpawn makes it
		const int saberNum = cl->ps.saberEntityNum;
		if ( saberNum > 0 && saberNum < ENTITYNUM_WORLD && g_entities[saberNum].inuse && g_entities[saberNum].owner == ent ) {
			G_FreeEntity( &g_entities[saberNum] );
		}
		cl->ps.saberEntityNum = ENTITYNUM_NONE;
		cl->ps.saberInFlight = qfalse;
		cl->ps.saberActive = qfalse;
		WP_SaberInitBladeData( ent );
	}
	if ( g_coopThrowKnown >= 0 ) {		// WP_SaberLose gave saber throw level 1
		cl->ps.forcePowersKnown = ( cl->ps.forcePowersKnown & ~( 1 << FP_SABERTHROW ) ) | g_coopThrowKnown;
		cl->ps.forcePowerLevel[FP_SABERTHROW] = g_coopThrowLevel;
	}
	G_CoopHoldWeapon( cl );		// the dead hold none (pmove zeroes a dead player's weapon)
	if ( ent->weaponModel == -1 && cl->ps.weapon == WP_SABER && cl->ps.saberModel ) {
		G_CreateG2AttachedWeaponModel( ent, cl->ps.saberModel );
	} else if ( ent->weaponModel == -1 && cl->ps.weapon > WP_NONE && cl->ps.weapon < WP_NUM_WEAPONS && weaponData[cl->ps.weapon].weaponMdl[0] ) {
		G_CreateG2AttachedWeaponModel( ent, weaponData[cl->ps.weapon].weaponMdl );
	}
	G_CoopP2Restrict( ent );
	PM_SetLegsAnimTimer( ent, &cl->ps.legsAnimTimer, 0 );	// the setters complete a script's wait on the anim
	PM_SetTorsoAnimTimer( ent, &cl->ps.torsoAnimTimer, 0 );
	NPC_SetAnim( ent, SETANIM_BOTH, BOTH_STAND2, SETANIM_FLAG_OVERRIDE );
	if ( level.dmState == DM_DEATH ) {
		level.dmState = DM_AUTO;	// host: SP never leaves the death music, a death always reloads (G_DynamicMusicUpdate)
	}
	G_CoopTeleportNear( ent, near );
	g_coopShieldUntil = level.time + COOP_RESPAWN_SHIELD_MS;
	g_coopReviveTime = level.time;		// onto the partner too: a revive there that dies at once must not repeat
	g_coopLastReviveAt = level.time;
	g_coopRevivedOnto = G_CoopPlacedOnto();	// onto the partner's ground itself; a spot beside it is an ordinary spot
	g_coopTeleportBit = cl->ps.eFlags & EF_TELEPORT_BIT;	// the revive's own teleport is not one since
	VectorCopy( ent->currentOrigin, g_coopLastOrigin );
	VectorCopy( ent->currentOrigin, g_coopReviveSpot );
	VectorCopy( ent->currentOrigin, g_coopLastGround );	// a fall from here starts here, not where the body lies
	g_coopLastGroundSet = qtrue;
	g_coopFallTime = 0;
	g_coopDiedAt = 0;
	G_CoopCenterPrint( "" );
	gi.Printf( "COOP: respawned next to the partner\n" );
	float crusherDist;
	qboolean crusherNear;
	const gentity_t *crusher = G_CoopNearestCrusher( ent->currentOrigin, &crusherDist, &crusherNear );
	if ( crusher ) {
		gi.Printf( "COOP: the revive is %.0f from %s %d (%s, run %s)\n", crusherDist, crusher->NPC_type, crusher->s.number,
			crusherNear ? "within its reach" : "out of its reach", G_CoopOwnsEnt( crusher ) ? "here" : "by the partner" );
	}
}

// the delay runs from the death itself: a player that died before the partner came in has waited already
static int G_CoopRespawnDueAt( void ) {
	const int diedAt = ( g_coopDiedAt && g_coopDiedAt <= level.time && g_coopDiedAt < g_coopDeathTime ) ? g_coopDiedAt : g_coopDeathTime;
	return diedAt + coop_respawnDelay->integer * 1000;
}

// cgame (the death camera's HUD line): ms until the respawn next to the partner; 0 when it is due (it may still
// wait for a free spot next to the partner), -1 when none is coming (alive, both dead, single player)
int G_CoopRespawnLeftMs( void ) {
	if ( g_coopMode == COOP_MODE_SOLO || ( !g_coopDeathTime && !g_coopDiedAt ) || !coop_respawnDelay || !G_CoopPartnerAlive() ) {
		return -1;
	}
	const gentity_t *self = &g_entities[0];
	if ( !self->client || ( self->health > 0 && self->client->ps.pm_type != PM_DEAD ) ) {
		return -1;
	}
	// G_CoopRespawnThink starts a moment after the death (the dying animation first): the delay runs from the death
	const int due = g_coopDeathTime ? G_CoopRespawnDueAt() : g_coopDiedAt + coop_respawnDelay->integer * 1000;
	const int left = due - level.time;
	return left > 0 ? left : 0;
}

// ClientThink, our player is dead: qtrue when coop takes care of it (no SP "press fire to reload")
qboolean G_CoopRespawnThink( gentity_t *ent ) {
	if ( ent->s.number != 0 || !G_CoopPartnerInWorld() ) {
		g_coopDeathTime = 0;
		g_coopNoSpotSince = 0;		// a wait for a spot starts again with the next coop death
		return qfalse;
	}
	gentity_t *partner = G_PlayerNum( 1 );
	const qboolean partnerAlive = (qboolean)( partner && partner->health > 0 );
	if ( !g_coopDeathTime ) {
		g_coopDeathTime = level.time;
		g_coopLastCountdown = -1;
		g_coopPartnerGoneSince = 0;
		gi.Printf( "COOP: our player died, the partner %s (health %d)\n", partnerAlive ? "lives" : partner ? "is dead" : "is coming in",
			partner ? partner->health : -1 );
		G_CoopNoteReviveDeath();
	}
	if ( !partner ) {
		// in the world, but its character is not here yet (it is just coming in: the first snapshot): not dead, a
		// join must not restart the level. A partner that never shows up counts as dead after a while.
		if ( !g_coopPartnerGoneSince ) {
			g_coopPartnerGoneSince = level.time;
		}
		if ( level.time - g_coopPartnerGoneSince < COOP_PARTNER_COMING_MS ) {
			g_coopBothDeadTime = 0;
			return qtrue;
		}
	} else {
		g_coopPartnerGoneSince = 0;
	}
	if ( !partnerAlive ) {
		// both dead (design 10): the host reloads the autosave, the guest follows the host's map
		if ( !g_coopBothDeadTime ) {
			g_coopBothDeadTime = level.time;
			gi.Printf( "COOP: both players are dead (the partner %s)%s\n", partner ? "too" : "never came in",
				g_coopMode == COOP_MODE_HOST ? ", reloading" : "" );
		}
		if ( g_coopMode == COOP_MODE_HOST && level.time - g_coopBothDeadTime > COOP_BOTH_DEAD_MS ) {
			g_coopBothDeadTime = 0;
			respawn( ent );
		}
		return qtrue;
	}
	g_coopBothDeadTime = 0;
	const int left = ( G_CoopRespawnDueAt() - level.time + 999 ) / 1000;
	if ( left > 0 ) {
		// the countdown is cgame's HUD line (cg_view.cpp, the death camera), from G_CoopRespawnLeftMs
		g_coopLastCountdown = left;
		return qtrue;
	}
	// look with the standing box the revive gives us, not the corpse's (player_die lowers maxs)
	vec3_t spot, deadMins, deadMaxs;
	VectorCopy( ent->mins, deadMins );
	VectorCopy( ent->maxs, deadMaxs );
	VectorCopy( playerMins, ent->mins );
	VectorCopy( playerMaxs, ent->maxs );
	const qboolean found = G_CoopFindSpotNear( ent, partner->currentOrigin, spot );
	VectorCopy( deadMins, ent->mins );
	VectorCopy( deadMaxs, ent->maxs );
	if ( !found ) {
		if ( !g_coopNoSpotSince ) {
			g_coopNoSpotSince = level.time;
		}
		// a partner in a fire lane waits for it to move; one at a pit's edge we fell over stands there safely; where
		// a revive onto the partner was just killed, we wait for the partner to move (or the bar to run out)
		// ...each of those for COOP_REVIVE_WAIT_MAX_MS at most: a partner may stand where it is for good
		vec3_t onto;
		G_CoopPartnerGround( partner->currentOrigin, onto );
		const qboolean ontoBad = G_CoopOntoHold( partner, onto );
		// a partner next to an awake AT-ST: a revive there is stood on at once (artus_topside), it waits for the partner
		// to get away from it as from a fire lane
		float crusherDist = 0;
		qboolean crusherNear;
		const gentity_t *crusher = G_CoopNearestCrusher( partner->currentOrigin, &crusherDist, &crusherNear );
		const qboolean byCrusher = (qboolean)( crusher && crusherNear );
		const qboolean worldDanger = G_CoopNearDangerOf( partner->currentOrigin, qfalse );
		const qboolean inDanger = (qboolean)( worldDanger || byCrusher );
		const char *danger = worldDanger ? "where the world hurt us lately"
			: byCrusher ? va( "%.0f from %s %d", crusherDist, crusher->NPC_type, crusher->s.number ) : "";
		const coopReviveWait_t wait = CoopRevive_NoSpot( level.time - g_coopNoSpotSince, inDanger, ontoBad );
		if ( wait == COOP_REVIVE_WAIT_SPOT || wait == COOP_REVIVE_WAIT_DANGER || wait == COOP_REVIVE_WAIT_ONTO ) {
			const int code = -2 - (int)wait;		// the countdown's numbers are > 0, -1 none
			if ( g_coopLastCountdown != code ) {
				g_coopLastCountdown = code;
				G_CoopCenterPrint( "Ceka se, az bude partner na bezpecnem miste" );
				gi.Printf( "COOP: respawn waits: no free spot next to the partner (%.0f %.0f %.0f)%s%s%s\n",
					partner->currentOrigin[0], partner->currentOrigin[1], partner->currentOrigin[2],
					wait == COOP_REVIVE_WAIT_ONTO ? ", and a revive onto it just died there: until it moves (20 s at most)"
					: wait == COOP_REVIVE_WAIT_DANGER ? ", and it stands " : "", wait == COOP_REVIVE_WAIT_DANGER ? danger : "",
					wait == COOP_REVIVE_WAIT_DANGER ? ": until it moves (20 s at most)" : "" );
			}
			return qtrue;
		}
		if ( wait == COOP_REVIVE_WAITED_ENOUGH ) {
			gi.Printf( "COOP: waited %d s for the partner (%.0f %.0f %.0f) to leave %s, respawning onto it anyway\n",
				( level.time - g_coopNoSpotSince ) / 1000, partner->currentOrigin[0], partner->currentOrigin[1], partner->currentOrigin[2],
				ontoBad ? "where a revive onto it died" : danger );
		} else {
			gi.Printf( "COOP: still no free spot next to the partner, respawning onto it\n" );
		}
		g_coopOnto = qtrue;
	}
	g_coopNoSpotSince = 0;
	g_coopDeathTime = 0;
	G_CoopRevive( ent, partner->currentOrigin );
	g_coopOnto = qfalse;
	return qtrue;
}

// ---------------------------------------------------------------- player 2's carried state (design 22, 23)
// The guest's own engine carries its player over level changes (maptransition, coop_session.cpp).
// Saves and fresh joins need the host's copy: the guest sends its state now and then (the
// playersave cvar format, SV_Player_EndOfLevelSave), the host keeps it in coop_p2* and its saves.

static void G_CoopFormatState( const playerState_t *ps, char *save, char *ammo, char *inv, char *fplvl, int size ) {
	Com_sprintf( save, size, "%i %i %i %i %i %i %i %f %f %f %i %i %i %i %i %i",
		ps->stats[STAT_HEALTH], ps->stats[STAT_ARMOR], ps->stats[STAT_WEAPONS], ps->stats[STAT_ITEMS],
		ps->weapon, ps->weaponstate, ps->batteryCharge, ps->viewangles[0], ps->viewangles[1], ps->viewangles[2],
		ps->forcePowersKnown, ps->forcePower, ps->saberActive, ps->saberAnimLevel, ps->saberLockEnemy, ps->saberLockTime );
	int len = 0;
	ammo[0] = inv[0] = fplvl[0] = 0;
	for ( int i = 0; i < AMMO_MAX; i++ ) {
		len += Com_sprintf( ammo + len, size - len, " %i", ps->ammo[i] );
	}
	len = 0;
	for ( int i = 0; i < INV_MAX; i++ ) {
		len += Com_sprintf( inv + len, size - len, " %i", ps->inventory[i] );
	}
	len = 0;
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		len += Com_sprintf( fplvl + len, size - len, " %i", ps->forcePowerLevel[i] );
	}
}

static void G_CoopSendState( const char *cmd, const gentity_t *ent, int health ) {
	playerState_t copy = ent->client->ps;
	char save[256], ammo[256], inv[256], fplvl[256];
	if ( health > 0 ) {		// a copy of Kyle's for a new player 2: full health, no shield
		copy.stats[STAT_HEALTH] = health;
		copy.stats[STAT_ARMOR] = 0;
	}
	if ( ( copy.eFlags & EF_LOCKED_TO_WEAPON ) && ent->owner ) {
		// on an emplaced gun the gun is in hand and in the inventory until ExitEmplacedWeapon; a restore
		// (a load, a rejoin) has no gun to leave: the weapon the gun keeps for us instead (emplaced_gun_use)
		copy.stats[STAT_WEAPONS] &= ~( 1 << WP_EMPLACED_GUN );
		copy.weapon = ent->owner->s.weapon;
	}
	G_CoopFormatState( &copy, save, ammo, inv, fplvl, sizeof( save ) );
	G_CoopSend( "%s \"%s\" \"%s\" \"%s\" \"%s\"", cmd, save, ammo, inv, fplvl );
}

static void G_CoopCmd_P2State( void ) {		// host
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	gi.cvar_set( "coop_p2save", gi.argv( 2 ) );
	gi.cvar_set( "coop_p2ammo", gi.argv( 3 ) );
	gi.cvar_set( "coop_p2inv", gi.argv( 4 ) );
	gi.cvar_set( "coop_p2fplvl", gi.argv( 5 ) );
}

static void G_CoopAnswerNeed( void ) {		// host
	char save[256], ammo[256], inv[256], fplvl[256];
	gi.Cvar_VariableStringBuffer( "coop_p2save", save, sizeof( save ) );
	gi.Cvar_VariableStringBuffer( "coop_p2ammo", ammo, sizeof( ammo ) );
	gi.Cvar_VariableStringBuffer( "coop_p2inv", inv, sizeof( inv ) );
	gi.Cvar_VariableStringBuffer( "coop_p2fplvl", fplvl, sizeof( fplvl ) );
	if ( save[0] ) {
		gi.Printf( "COOP: player 2 gets the saved state\n" );
		G_CoopSend( "p2restore \"%s\" \"%s\" \"%s\" \"%s\"", save, ammo, inv, fplvl );
	} else if ( g_entities[0].client ) {
		gi.Printf( "COOP: player 2 gets a copy of Kyle's weapons\n" );	// design 22
		G_CoopSendState( "p2restore", &g_entities[0], 100 );
	}
	G_CoopP2ForceResend();	// Luke: the restored state may be a Jan's, without the saber and the Force
	G_CoopSendKeys();	// the inventory has the key count, not their names: the team's keys are ours
}

static void G_CoopCmd_P2Need( void ) {		// host: the guest came in without its state
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	if ( !G_CoopP2SendChar() ) {
		g_coopNeedPending = qtrue;
		return;
	}
	G_CoopAnswerNeed();
}

static void G_CoopCmd_P2Restore( void ) {	// guest
	gentity_t *ent = &g_entities[0];
	if ( g_coopMode != COOP_MODE_GUEST || !ent->client ) {
		return;
	}
	gi.cvar_set( "playersave", gi.argv( 2 ) );
	gi.cvar_set( "playerammo", gi.argv( 3 ) );
	gi.cvar_set( "playerinv", gi.argv( 4 ) );
	gi.cvar_set( "playerfplvl", gi.argv( 5 ) );
	Player_RestoreFromPrevLevel( ent );
	G_CoopP2Restrict( ent );	// Jan: Kyle's saber goes before it gets a saber entity
	if ( ent->client->ps.stats[STAT_WEAPONS] & ( 1 << WP_SABER ) ) {
		WP_SaberInitBladeData( ent );
	}
	gi.Printf( "COOP: state restored from the host\n" );
}

// ---------------------------------------------------------------- test loadout (coop_testLoadout, the test bots)
// A "map" / "devmap" start carries nothing over, so a test that starts mid-campaign plays with the wrong weapons.
// With coop_testLoadout 1 each machine gives its own player what the campaign carries into this level
// (coop/testloadout.txt in the game's base folder, written by tools/bot/loadout.py). It fills the carried-state
// cvars as a level change would: the spawn's KEEP_PREV restore applies them, then the spawn point's NOWEAPON flag,
// the level's scripts and the map-start autosave work as after a real level change. The guest gives itself the guns
// and ammo only (Jan: no saber, no Force), but that lasts only moments: it came without a carried state, so it asks
// the host (p2need) and the host's p2restore answer replaces it with a copy of Kyle's (G_CoopP2Restrict then takes
// Jan's saber and Force; Luke keeps them, p2force). Nothing should rely on the guest's own give.

#define COOP_LOADOUT_FILE		"coop/testloadout.txt"
#define COOP_LOADOUT_VERSION	1

extern SavedGameJustLoaded_e	g_eSavedGameJustLoaded;
extern qboolean					g_qbLoadTransition;

typedef struct {
	int		weapons;					// STAT_WEAPONS bits
	int		held;						// the weapon in hand
	int		ammo[AMMO_MAX];
	int		force[NUM_FORCE_POWERS];	// levels
	int		inv[INV_MAX];
} coopLoadout_t;

// "testloadout <version> <AMMO_MAX> <NUM_FORCE_POWERS> <INV_MAX>", then per map:
// "<map> <weapons> <held> <ammo...> <force...> <inv...>" (// comments are skipped)
static qboolean G_CoopReadLoadout( const char *mapname, coopLoadout_t *out ) {
	char *buffer = NULL;
	if ( gi.FS_ReadFile( COOP_LOADOUT_FILE, (void **)&buffer ) <= 0 || !buffer ) {
		gi.Printf( "COOP: test loadout: no %s, nothing given\n", COOP_LOADOUT_FILE );
		return qfalse;
	}
	const int perMap = 2 + AMMO_MAX + NUM_FORCE_POWERS + INV_MAX;
	const int header[] = { COOP_LOADOUT_VERSION, AMMO_MAX, NUM_FORCE_POWERS, INV_MAX };
	qboolean found = qfalse, bad = qfalse;
	const char *p = buffer;
	COM_BeginParseSession();
	if ( Q_stricmp( COM_ParseExt( &p, qtrue ), "testloadout" ) ) {
		bad = qtrue;
	}
	for ( size_t i = 0; i < ARRAY_LEN( header ) && !bad; i++ ) {
		bad = (qboolean)( atoi( COM_ParseExt( &p, qtrue ) ) != header[i] );
	}
	while ( !bad && !found ) {
		char map[MAX_QPATH];
		Q_strncpyz( map, COM_ParseExt( &p, qtrue ), sizeof( map ) );
		if ( !map[0] ) {
			break;
		}
		int values[2 + AMMO_MAX + NUM_FORCE_POWERS + INV_MAX];
		for ( int i = 0; i < perMap && !bad; i++ ) {
			const char *token = COM_ParseExt( &p, qfalse );		// one map, one line: a short line ends here
			bad = (qboolean)!token[0];
			values[i] = atoi( token );
		}
		if ( !bad && COM_ParseExt( &p, qfalse )[0] ) {
			bad = qtrue;		// a long line: more values than this build reads
		}
		if ( bad || Q_stricmp( map, mapname ) ) {
			continue;
		}
		found = qtrue;
		const int *v = values;
		const int playerWeapons = ( 1 << ( WP_STUN_BATON + 1 ) ) - ( 1 << WP_SABER );	// saber .. stun baton
		out->weapons = *v++ & playerWeapons;
		out->held = *v++;
		if ( out->held < WP_NONE || out->held >= WP_NUM_WEAPONS || !( out->weapons & ( 1 << out->held ) ) ) {
			out->held = WP_NONE;
		}
		for ( int i = 0; i < AMMO_MAX; i++ ) {
			out->ammo[i] = *v++;
		}
		for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
			const int level = *v++;
			out->force[i] = level < FORCE_LEVEL_0 ? FORCE_LEVEL_0 : level > FORCE_LEVEL_3 ? FORCE_LEVEL_3 : level;
		}
		for ( int i = 0; i < INV_MAX; i++ ) {
			out->inv[i] = *v++;
		}
	}
	COM_EndParseSession();
	gi.FS_FreeFile( buffer );
	if ( bad ) {
		gi.Printf( "COOP: test loadout: %s does not fit this build (version %d, %d ammo, %d force, %d inventory), nothing given\n",
			COOP_LOADOUT_FILE, COOP_LOADOUT_VERSION, AMMO_MAX, NUM_FORCE_POWERS, INV_MAX );
		return qfalse;
	}
	if ( !found ) {
		gi.Printf( "COOP: test loadout: %s is not in %s, nothing given\n", mapname, COOP_LOADOUT_FILE );
	}
	return found;
}

// InitGame, after G_CoopInitGame (the guest's "came with state" latch) and before the items are registered
// (ClearRegisteredItems caches the carried weapons) and before the player spawns
void G_CoopTestLoadout( const char *mapname ) {
	const cvar_t *enabled = gi.cvar( "coop_testLoadout", "0", 0 );		// testing only: never archived
	if ( !enabled->integer ) {
		return;
	}
	char carried[16];
	gi.Cvar_VariableStringBuffer( "playersave", carried, sizeof( carried ) );
	if ( g_eSavedGameJustLoaded != eNO || g_qbLoadTransition || carried[0] ) {
		return;		// a loaded save or a real level change: the player has its own state
	}
	coopLoadout_t lo;
	if ( !G_CoopReadLoadout( mapname, &lo ) ) {
		return;
	}
	const qboolean guest = (qboolean)( g_coopMode == COOP_MODE_GUEST );
	if ( guest ) {
		lo.weapons &= ~( 1 << WP_SABER );
		memset( lo.force, 0, sizeof( lo.force ) );
		if ( lo.held == WP_SABER || !( lo.weapons & ( 1 << lo.held ) ) ) {
			lo.held = ( lo.weapons & ( 1 << WP_BLASTER ) ) ? WP_BLASTER
				: ( lo.weapons & ( 1 << WP_BRYAR_PISTOL ) ) ? WP_BRYAR_PISTOL : WP_NONE;
		}
	}
	playerState_t ps;
	memset( &ps, 0, sizeof( ps ) );
	ps.stats[STAT_HEALTH] = 100;
	ps.stats[STAT_WEAPONS] = lo.weapons | ( 1 << WP_NONE );
	ps.weapon = lo.held;
	ps.weaponstate = WEAPON_READY;
	ps.batteryCharge = 2500;		// as ClientSpawn
	ps.forcePower = FORCE_POWER_MAX;
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		ps.forcePowerLevel[i] = lo.force[i];
		if ( lo.force[i] > 0 ) {
			ps.forcePowersKnown |= ( 1 << i );
		}
	}
	ps.saberAnimLevel = FORCE_LEVEL_2;		// the medium style: all that saber offense 1 allows (g_svcmds.cpp), WP_SaberInitBladeData's pick
	ps.saberLockEnemy = ENTITYNUM_NONE;
	memcpy( ps.ammo, lo.ammo, sizeof( lo.ammo ) );
	memcpy( ps.inventory, lo.inv, sizeof( lo.inv ) );
	char save[256], ammo[256], inv[256], fplvl[256];
	G_CoopFormatState( &ps, save, ammo, inv, fplvl, sizeof( save ) );
	gi.cvar_set( "playersave", save );
	gi.cvar_set( "playerammo", ammo );
	gi.cvar_set( "playerinv", inv );
	gi.cvar_set( "playerfplvl", fplvl );
	gi.Printf( "COOP: test loadout for %s (%s): weapons 0x%x held %d ammo%s force%s inv%s\n",
		mapname, guest ? "guest" : "host", ps.stats[STAT_WEAPONS], ps.weapon, ammo, fplvl, inv );
}

// guest: just came in, go stand next to Kyle - once the host's world is here (doors and NPCs in their place,
// Kyle where he is now, not where the command said), trying for a while if there is no free spot yet
static void G_CoopCmd_Near( void ) {
	if ( g_coopMode != COOP_MODE_GUEST ) {
		return;
	}
	g_coopNearPending = qtrue;
	g_coopNearUntil = 0;
}

static void G_CoopNearFrame( gentity_t *self ) {
	const gentity_t *kyle = &g_entities[1];
	if ( !gi.Coop_WorldSynced || !gi.Coop_WorldSynced() || !kyle->inuse || !kyle->client || self->health <= 0 ) {
		return;		// the host's world is not synced yet (Kyle's puppet comes before the rest of the first snapshot)
	}
	if ( in_camera ) {
		g_coopNearPending = qfalse;		// the cutscene's end places us (design 21)
		gi.Printf( "COOP: joined in a cutscene, its end places us\n" );
		return;
	}
	if ( kyle->health <= 0 ) {
		// Kyle lies dead: next to him only on a free spot (never onto his body, where whatever killed him is:
		// artus_detention, a pit's hurt); with none we stay where we are, and his revive comes next to us
		vec3_t deadSpot;
		g_coopNearPending = qfalse;
		if ( G_CoopFindSpotNear( self, kyle->currentOrigin, deadSpot ) ) {
			G_CoopTeleportNear( self, kyle->currentOrigin );
		} else {
			gi.Printf( "COOP: joined while the partner is dead (%.0f %.0f %.0f) with no free spot next to it, staying here: its revive comes to us\n",
				kyle->currentOrigin[0], kyle->currentOrigin[1], kyle->currentOrigin[2] );
		}
		return;
	}
	if ( !g_coopNearUntil ) {
		g_coopNearUntil = level.time + COOP_NEAR_RETRY_MS;
	}
	const float dist = Distance( self->currentOrigin, kyle->currentOrigin );
	if ( dist >= 48 && dist <= 128 ) {	// not on top of each other at the spawn point, not far away
		g_coopNearPending = qfalse;
		gi.Printf( "COOP: already next to the partner (%.0f away)\n", dist );
		return;
	}
	vec3_t spot;
	if ( G_CoopFindSpotNear( self, kyle->currentOrigin, spot ) ) {
		g_coopNearPending = qfalse;
		G_CoopTeleportNear( self, kyle->currentOrigin );
	} else if ( level.time >= g_coopNearUntil ) {
		g_coopNearPending = qfalse;
		gi.Printf( "COOP: no free spot next to the partner (%.0f %.0f %.0f, %.0f away), onto it\n",
			kyle->currentOrigin[0], kyle->currentOrigin[1], kyle->currentOrigin[2], dist );
		G_CoopTeleportNear( self, kyle->currentOrigin );	// finds none either: onto the partner's ground
	}
}

// Objectives are shared (Q3_Interface.cpp "kset"), but a kset only reaches a partner that is in the world.
// What the level's first scripts set before the guest came in, and what the guest still holds from the
// previous map, is put right here: the host sends its whole table once the guest has arrived.
static void G_CoopSendObjectives( void ) {
	char text[MAX_MISSION_OBJ + 1];
	const gclient_t *client = &level.clients[0];
	for ( int i = 0; i < MAX_MISSION_OBJ; i++ ) {
		const objectives_t *obj = &client->sess.mission_objectives[i];
		text[i] = (char)( 'a' + ( obj->display ? 4 : 0 ) + ( obj->status & 3 ) );
	}
	text[MAX_MISSION_OBJ] = 0;
	G_CoopSend( "objs %s", text );
}

static void G_CoopCmd_Objectives( void ) {		// guest
	const char *text = gi.argv( 2 );
	if ( g_coopMode != COOP_MODE_GUEST || (int)strlen( text ) != MAX_MISSION_OBJ ) {
		return;
	}
	gclient_t *client = &level.clients[0];
	int shown = 0;
	qboolean changed = qfalse;
	for ( int i = 0; i < MAX_MISSION_OBJ; i++ ) {
		const int v = text[i] - 'a';
		if ( v < 0 || v > 7 ) {
			continue;
		}
		objectives_t *obj = &client->sess.mission_objectives[i];
		const int display = ( v & 4 ) ? OBJECTIVE_SHOW : OBJECTIVE_HIDE;
		if ( display && ( obj->display != display || obj->status != ( v & 3 ) ) ) {
			changed = qtrue;
		}
		obj->display = display;
		obj->status = v & 3;
		shown += ( v & 4 ) ? 1 : 0;
	}
	if ( changed ) {
		missionInfo_Updated = qtrue;			// the datapad flashes, as for a kset
		gi.cvar_set( "cg_updatedDataPadObjective", "1" );
	}
	gi.Printf( "COOP: objectives from the host (%d shown)\n", shown );
}

// g_gravity is a cvar of each machine's own game: target_gravity_change (GLOBAL) or a script sets the host's, and the
// guest's player moves on its own g_gravity (ClientThink). The host sends every change, and the value as the guest
// arrives (the guest's map starts with the worldspawn's). A send that is dropped (queue full) is tried again next frame.
static void G_CoopGravityFrame( void ) {
	if ( g_coopMode != COOP_MODE_HOST || ( g_coopGravityKnown && g_gravity->value == g_coopGravitySent ) ) {
		return;
	}
	const float value = g_gravity->value;
	if ( G_CoopSendChecked( va( "grav %f", value ) ) ) {
		g_coopGravityKnown = qtrue;
		g_coopGravitySent = value;
	}
}

static void G_CoopCmd_Gravity( void ) {			// guest
	if ( g_coopMode != COOP_MODE_GUEST ) {
		return;
	}
	const float value = atof( gi.argv( 2 ) );
	if ( value != g_gravity->value ) {
		gi.Printf( "COOP: the host's gravity is %g (ours was %g)\n", value, g_gravity->value );
		gi.cvar_set( "g_gravity", va( "%f", value ) );
	}
}

static void G_CoopCmd_PlayerGravity( void ) {	// guest: target_gravity_change (not GLOBAL) went off for our player on the host
	gentity_t *self = &g_entities[0];
	if ( g_coopMode != COOP_MODE_GUEST || !self->inuse || !self->client ) {
		return;
	}
	self->client->ps.gravity = floor( atof( gi.argv( 2 ) ) );
	self->svFlags |= SVF_CUSTOM_GRAVITY;
}

// cairn_reactor's tram crashes under the troopers' rockets and its two trigger_once are used up (coop_tram.h). A death
// in the ride with no living player past the crash would revive next to a partner who cannot cross any more (SP
// reloads): the level loads again as for two dead players, which starts the tram, its scripts and triggers over. Host
// only (the reload is the host's); a dead guest is seen as the partner entity with no health. Not asked in a cutscene.
static void G_CoopTramFrame( gentity_t *self ) {
	const gentity_t *partner = G_PlayerNum( 1 );
	if ( g_coopTramReloaded || in_camera || !self->client || !partner ) {
		g_coopTramSince = 0;
		return;
	}
	const gentity_t *tram = G_Find( NULL, FOFS( targetname ), "tram" );
	float living[2][3];
	int numLiving = 0, anyDead = 0;
	const gentity_t *players[2] = { self, partner };
	for ( int i = 0; i < 2; i++ ) {
		if ( players[i]->health > 0 ) {
			VectorCopy( players[i]->currentOrigin, living[numLiving] );
			numLiving++;
		} else {
			anyDead = 1;
		}
	}
	if ( !CoopTram_Stuck( level.mapname, tram != NULL, tram ? tram->currentOrigin : vec3_origin, anyDead, numLiving, living ) ) {
		g_coopTramSince = 0;
		return;
	}
	if ( !g_coopTramSince ) {
		g_coopTramSince = level.time;
		gi.Printf( "COOP: the tram has crashed, a player is dead and nobody living is past it, reloading in %d s unless one gets across\n",
			COOP_TRAM_GRACE_MS / 1000 );
		return;
	}
	if ( level.time - g_coopTramSince >= COOP_TRAM_GRACE_MS ) {
		g_coopTramReloaded = qtrue;
		gi.Printf( "COOP: reloading the level to bring the tram back\n" );
		G_CoopCenterPrint( "Tram se zrutila a nikdo neprosel - nacitam level znovu" );
		respawn( self );
	}
}

void G_CoopLifeFrame( void ) {
	gentity_t *self = &g_entities[0];
	if ( g_coopMode != COOP_MODE_SOLO ) {
		G_CoopTrackCrushers();
	}
	G_CoopTrackGround( self );
	G_CoopTrackPartnerGround();
	G_CoopHeldChangeFrame( self );
	if ( self->client && self->health > 0 ) {
		g_coopThrowKnown = self->client->ps.forcePowersKnown & ( 1 << FP_SABERTHROW );
		g_coopThrowLevel = self->client->ps.forcePowerLevel[FP_SABERTHROW];
	}
	G_CoopCamFrame();	// before "near"
	if ( !G_CoopPartnerInWorld() ) {
		g_coopObjectivesSent = qfalse;
		g_coopGravityKnown = qfalse;
		g_coopArrived = qfalse;
		g_coopNeedSent = qfalse;
		g_coopNearPending = qfalse;
		g_coopNeedPending = qfalse;
		return;
	}
	if ( g_coopMode == COOP_MODE_HOST ) {
		G_CoopTramFrame( self );
	}
	if ( g_coopMode == COOP_MODE_HOST && !g_coopObjectivesSent ) {
		g_coopObjectivesSent = qtrue;
		G_CoopSendObjectives();
	}
	G_CoopGravityFrame();
	if ( !self->inuse || !self->client ) {
		return;
	}
	if ( !g_coopArrived ) {
		g_coopArrived = qtrue;
		if ( g_coopMode == COOP_MODE_HOST ) {
			G_CoopSend( "near %.0f %.0f %.0f", self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2] );
		}
	}
	if ( g_coopNeedPending && G_CoopP2SendChar() ) {
		g_coopNeedPending = qfalse;
		G_CoopAnswerNeed();
	}
	if ( g_coopMode != COOP_MODE_GUEST ) {
		return;
	}
	if ( g_coopNearPending ) {
		G_CoopNearFrame( self );
	}
	if ( !g_coopNeedSent ) {
		g_coopNeedSent = qtrue;
		if ( !g_coopCameWithState ) {
			g_coopCameWithState = qtrue;	// once per level
			gi.Printf( "COOP: came without a carried state, asking the host for it (now %s, weapons 0x%x, force known 0x%x)\n",
				self->NPC_type ? self->NPC_type : "-", self->client->ps.stats[STAT_WEAPONS], self->client->ps.forcePowersKnown );
			G_CoopSend( "p2need" );		// we came with "map", not with the host's level change
		}
	}
	if ( level.time >= g_coopNextP2State && self->health > 0 ) {
		g_coopNextP2State = level.time + COOP_P2STATE_MS;
		G_CoopSendState( "p2state", self, 0 );
	}
}

// ---------------------------------------------------------------- skipping a level (design 13)

typedef struct {
	const char	*map;			// the level being skipped
	qboolean	saber;
	int			force[NUM_FORCE_POWERS];	// minimum levels after it
} coopSkipReward_t;

// what Kyle would have had after these levels: yavin_temple gives no Force (its start script sets every power to 0,
// and yavin_trial's start script resets them again); yavin_trial gives the saber (a pickup, getsaber.ibi: saber 1)
// and the first Force powers (its holocrons); applied to Kyle, player 2 follows through the usual mirroring
static const coopSkipReward_t coopSkipRewards[] = {
	{ "yavin_temple",	qfalse,	{ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 } },	// heal levitation speed push pull | mind grip lightning | throw defense offense
	{ "yavin_trial",	qtrue,	{ 0, 1, 1, 1, 1, 0, 0, 0, 1, 1, 1 } },
};

static void G_CoopApplySkipReward( const char *map ) {
	gentity_t *kyle = &g_entities[0];
	if ( !kyle->client ) {
		return;
	}
	for ( size_t i = 0; i < ARRAY_LEN( coopSkipRewards ); i++ ) {
		const coopSkipReward_t *r = &coopSkipRewards[i];
		if ( Q_stricmp( map, r->map ) ) {
			continue;
		}
		playerState_t *ps = &kyle->client->ps;
		if ( r->saber && !( ps->stats[STAT_WEAPONS] & ( 1 << WP_SABER ) ) ) {
			ps->stats[STAT_WEAPONS] |= ( 1 << WP_SABER );
			WP_SaberInitBladeData( kyle );
		}
		for ( int f = 0; f < NUM_FORCE_POWERS; f++ ) {
			if ( r->force[f] > ps->forcePowerLevel[f] ) {
				ps->forcePowerLevel[f] = r->force[f];
				ps->forcePowersKnown |= ( 1 << f );
			}
		}
		gi.Printf( "COOP: rewards of %s applied\n", map );
	}
}

// console (host): coop_skiplevel - leave through this map's own target_level_change
void G_CoopSkipLevel_f( void ) {
	if ( g_coopMode == COOP_MODE_GUEST ) {
		G_CoopSend( "skiplevel" );
		gi.Printf( "COOP: asked the host to skip this level\n" );
		return;
	}
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->classname || Q_stricmp( ent->classname, "target_level_change" ) || !ent->message
			|| !Q_stricmp( ent->message, "disconnect" ) ) {
			continue;
		}
		gi.Printf( "COOP: skipping %s -> %s\n", level.mapname, ent->message );
		G_CoopApplySkipReward( level.mapname );
		target_level_change_use( ent, &g_entities[0], &g_entities[0] );
		return;
	}
	gi.Printf( "COOP: %s has no level change to skip through\n", level.mapname );
}

// G_Damage, next to an undying one's BSET_DEATH. A fight the story has Kyle lose (artus_topside's Desann, cinematic9)
// makes Kyle undying and goes on with the script of his death. Player 2 is undying with him (Q3_CoopMirrored) but has no
// such script: beaten down to 1 health the enemy stayed on it and the level never ended. So player 2's defeat counts too.
#define COOP_BEATEN_MS	1000		// each further hit beats us again (a grip, lightning): said once a second

void G_CoopUndyingBeaten( const gentity_t *targ ) {
	if ( g_coopMode != COOP_MODE_GUEST || targ->s.number != 0 || !( targ->flags & FL_UNDYING )
		|| ( g_coopBeatenSent && level.time - g_coopBeatenSent < COOP_BEATEN_MS ) ) {
		return;
	}
	g_coopBeatenSent = level.time;
	G_CoopSend( "beaten" );
}

static void G_CoopCmd_Beaten( void ) {	// host: the guest's player was beaten, undying
	gentity_t *kyle = &g_entities[0];
	if ( g_coopMode != COOP_MODE_HOST || in_camera || !( kyle->flags & FL_UNDYING ) || !kyle->behaviorSet[BSET_DEATH] ) {
		return;		// not such a fight, or its end plays already
	}
	gi.Printf( "COOP: the partner is beaten, as if Kyle was: %s\n", kyle->behaviorSet[BSET_DEATH] );
	G_ActivateBehavior( kyle, BSET_DEATH );
}

static void G_CoopCmd_SkipLevel( void ) {	// host: the guest asks
	if ( g_coopMode == COOP_MODE_HOST ) {
		G_CoopCenterPrint( "Partner chce preskocit level (coop_skiplevel)" );
	}
}

void G_CoopLifeCommand( const char *name ) {
	if ( !Q_stricmp( name, "p2state" ) ) {
		G_CoopCmd_P2State();
	} else if ( !Q_stricmp( name, "p2need" ) ) {
		G_CoopCmd_P2Need();
	} else if ( !Q_stricmp( name, "p2restore" ) ) {
		G_CoopCmd_P2Restore();
	} else if ( !Q_stricmp( name, "near" ) ) {
		G_CoopCmd_Near();
	} else if ( !Q_stricmp( name, "objs" ) ) {
		G_CoopCmd_Objectives();
	} else if ( !Q_stricmp( name, "grav" ) ) {
		G_CoopCmd_Gravity();
	} else if ( !Q_stricmp( name, "pgrav" ) ) {
		G_CoopCmd_PlayerGravity();
	} else if ( !Q_stricmp( name, "skiplevel" ) ) {
		G_CoopCmd_SkipLevel();
	} else if ( !Q_stricmp( name, "beaten" ) ) {
		G_CoopCmd_Beaten();
	}
}
