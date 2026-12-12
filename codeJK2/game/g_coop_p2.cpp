#include "g_headers.h"
#include "g_local.h"
#include "g_functions.h"
#include "b_local.h"
#include "g_coop.h"
#include "wp_saber.h"
#include "Q3_Interface.h"
#include "g_icarus.h"
#include "../../code/coop/coop_standin.h"

// Player 2 (design 11, 12, 15, 22): the guest plays Jan in the missions where Kyle fights without a
// saber and Luke once Kyle has one - decided by the host at level start from Kyle's weapons, and Jan becomes
// Luke when Kyle gets the saber in the level (yavin_trial). Jan never has the Force or a saber; Luke has Kyle's
// Force levels (plus coop_lukeForceBonus).

extern void		G_SetG2PlayerModel( gentity_t * const ent, const char *modelName, const char *customSkin, const char *surfOff, const char *surfOn );
extern void		G_CreateG2AttachedWeaponModel( gentity_t *ent, const char *psWeaponModel );
extern void		WP_SaberInitBladeData( gentity_t *ent );
extern void		Q3_CoopMirrorSet( const char *type_name, const char *data );
extern int			ICARUS_GetScript( const char *name, char **buf );

int					g_coopP2Char = COOP_P2_NONE;	// both machines: who player 2 is in this level
static qboolean		g_coopP2Sent;
static int			g_coopP2ForceSent[NUM_FORCE_POWERS + 1];
static int			g_coopP2NextForceCheck;
static int			g_coopCarriedWeapons;		// host: Kyle's weapons in the state he brought into this level (0: none)
static cvar_t		*coop_lukeForceBonus;
static int			g_coopStandIn = -1;			// the stand-in (bottom of this file)
static int			g_coopStandInContents;
static qboolean		g_coopStandInHidden;
static qboolean		g_coopStandInGod;
static qboolean		g_coopStandInParked;		// put on player 2's spot; no script has moved it since (G_CoopStandInMayTouch)
static qboolean		g_coopStandInAway;			// a script put it far from player 2 and it has followed no player since (in the save)
static vec3_t		g_coopStandInAwaySpot;		// ...there (it is parked on player 2 again once the script is over)
static int			g_coopStandInHintTime;		// level time of the players' last hint about it (G_CoopStandInHint)
static int			g_coopStandInScanTime;		// a cutscene actor stands in: look for the companion once a frame
// per entity, the move its script waits on from a SET_NAVGOAL that found its goal: that task and that goal, -1 none.
// Only that move is the hidden stand-in's to end: TID_MOVE_NAV is also a blocked teleport, a ROFF, or a SET_NAVGOAL
// whose goal was not found (the old goal still set)
static int			g_coopNavTask[MAX_GENTITIES];
static int			g_coopNavGoal[MAX_GENTITIES];
static void			G_CoopStandInRelease( void );
static qboolean		G_CoopJanInStory( void );
static const gentity_t	*G_CoopSavedJanStandIn( void );
static qboolean		g_coopJanStoryNoted;		// host: the switch to Luke was refused once in this level (the log)

const char *G_CoopP2Name( void ) {
	return g_coopP2Char == COOP_P2_LUKE ? "luke" : "jan";
}

qboolean G_CoopP2HasForce( void ) {
	return (qboolean)( g_coopP2Char == COOP_P2_LUKE );
}

void G_CoopP2Init( void ) {
	g_coopP2Char = COOP_P2_NONE;
	g_coopP2Sent = qfalse;
	g_coopP2NextForceCheck = 0;
	g_coopCarriedWeapons = 0;
	g_coopJanStoryNoted = qfalse;
	memset( g_coopP2ForceSent, -1, sizeof( g_coopP2ForceSent ) );
	coop_lukeForceBonus = gi.cvar( "coop_lukeForceBonus", "0", CVAR_ARCHIVE );
	g_coopStandIn = -1;
	g_coopStandInHidden = qfalse;
	g_coopStandInGod = qfalse;
	g_coopStandInParked = qfalse;
	g_coopStandInAway = qfalse;
	g_coopStandInHintTime = -100000;
	g_coopStandInScanTime = -1;
	memset( g_coopNavTask, -1, sizeof( g_coopNavTask ) );
	memset( g_coopNavGoal, -1, sizeof( g_coopNavGoal ) );
}

void G_CoopNoteScriptNavGoal( const gentity_t *ent, int taskID ) {
	const int n = ent->s.number;
	g_coopNavTask[n] = taskID;
	g_coopNavGoal[n] = ( taskID >= 0 && ent->NPC && ent->NPC->goalEntity ) ? ent->NPC->goalEntity->s.number : -1;
}

// the notes sleep in the save (g_savegame.cpp, chunk COP2 after player 2's state): a load in the middle of such a
// move (kejim_post: Jan on her way to control_booth3) must still end it, or the stall the notes fixed comes back
int G_CoopNavNotesSize( void ) {
	return (int)( 2 * MAX_GENTITIES * sizeof( int32_t ) );
}

void G_CoopNavNotesWrite( void *dst ) {
	int32_t *out = (int32_t *)dst;
	for ( int i = 0; i < MAX_GENTITIES; i++ ) {
		out[i] = g_coopNavTask[i];
		out[MAX_GENTITIES + i] = g_coopNavGoal[i];
	}
}

void G_CoopNavNotesRead( const void *src ) {
	const int32_t *in = (const int32_t *)src;
	int kept = 0;
	for ( int i = 0; i < MAX_GENTITIES; i++ ) {
		g_coopNavTask[i] = in[i];
		g_coopNavGoal[i] = in[MAX_GENTITIES + i];
		kept += g_coopNavTask[i] >= 0;
	}
	if ( kept ) {
		gi.Printf( "COOP: %d script moves to a navgoal kept from the save\n", kept );
	}
}

// the stand-in's script waits on the move to the goal its own SET_NAVGOAL set
static qboolean G_CoopStandInScriptMove( const gentity_t *ent ) {
	const int n = ent->s.number;
	return (qboolean)( ent->NPC->goalEntity && g_coopNavTask[n] >= 0 && Q3_TaskIDPending( (gentity_t *)ent, TID_MOVE_NAV )
		&& ent->taskID[TID_MOVE_NAV] == g_coopNavTask[n] && ent->NPC->goalEntity->s.number == g_coopNavGoal[n] );
}

// ---------------------------------------------------------------- placing player 2 next to Kyle

static trace_t	g_coopSpotFloor;	// the ground trace of the last spot G_CoopSpotFree took (the placement's log)

#define COOP_SPOT_RIM		32.0f	// from the middle: ground all round this far, a box on a rim slips off at the first step
#define COOP_SPOT_LEDGE		36.0f	// lower than our floor by more than this (two steps) under our middle: a drop edge
#define COOP_SPOT_TREAD		16.0f	// around us also one tread more: on 45-degree stairs the box rests on the highest
										// tread it covers, and the stairs fall 16 per 16 out from there
#define COOP_SPOT_BELOW		40.0f	// our floor lower than the partner's by more than this: a ledge or a beam under it
#define COOP_SPOT_HURT_NEAR	64.0f	// a trigger_hurt this far under our floor is right there (a pit's lip)

// ground under the middle of the spot and all round it: no drop edge within COOP_SPOT_RIM. A wall or a railing
// between the middle and a sample keeps us from that side, and on a slope (normal: our floor's) each sample's drop
// is measured from where the slope would put its floor; stairs (16 down per 16 out) are allowed that much more, plus
// the tread the box may rest on above its middle.
static qboolean G_CoopSpotOffRim( const gentity_t *ent, const vec3_t org, const vec3_t normal ) {
	const int mask = ( MASK_PLAYERSOLID & ~CONTENTS_BODY ) | CONTENTS_LAVA | CONTENTS_SLIME;	// bodies, lava, slime: no ground
	const float floorZ = org[2] + ent->mins[2];
	const float above = org[2] - floorZ;
	for ( int a = -1; a < 8; a++ ) {
		vec3_t start, end;
		float floorHere = floorZ;
		VectorCopy( org, start );
		if ( a >= 0 ) {
			const float yaw = DEG2RAD( a * 45.0f );
			const float dx = cosf( yaw ) * COOP_SPOT_RIM, dy = sinf( yaw ) * COOP_SPOT_RIM;
			trace_t side;
			vec3_t to = { org[0] + dx, org[1] + dy, org[2] };
			gi.trace( &side, org, vec3_origin, vec3_origin, to, ent->s.number, mask, G2_NOCOLLIDE, 0 );
			if ( side.startsolid || side.fraction < 1.0f ) {
				continue;		// a wall or a railing on that side: nobody walks off there
			}
			if ( normal[2] > 0.0f ) {
				floorHere -= ( normal[0] * dx + normal[1] * dy ) / normal[2];	// on our slope's plane
			}
			VectorSet( start, to[0], to[1], floorHere + above );
		}
		const float ledge = a < 0 ? COOP_SPOT_LEDGE : COOP_SPOT_LEDGE + COOP_SPOT_TREAD;
		VectorSet( end, start[0], start[1], floorHere - ledge );
		trace_t tr;
		gi.trace( &tr, start, vec3_origin, vec3_origin, end, ent->s.number, mask, G2_NOCOLLIDE, 0 );
		if ( tr.startsolid || tr.allsolid ) {
			if ( a < 0 ) {
				return qfalse;
			}
			continue;		// the slope or a step rises there: not a drop
		}
		if ( tr.fraction >= 1.0f || ( tr.contents & ( CONTENTS_LAVA | CONTENTS_SLIME ) ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

// standing at floor (a box origin resting on the ground), we would be inside or right above a hazard that hurts a
// player and is on (an off trigger_hurt is unlinked or inactive)
static qboolean G_CoopSpotHurts( const gentity_t *ent, const vec3_t floor ) {
	vec3_t mins, maxs;
	VectorAdd( floor, ent->mins, mins );
	VectorAdd( floor, ent->maxs, maxs );
	mins[0] -= COOP_SPOT_RIM - ent->maxs[0];
	mins[1] -= COOP_SPOT_RIM - ent->maxs[1];
	maxs[0] += COOP_SPOT_RIM - ent->maxs[0];
	maxs[1] += COOP_SPOT_RIM - ent->maxs[1];
	mins[2] -= COOP_SPOT_HURT_NEAR;
	gentity_t *touch[MAX_GENTITIES];
	const int num = gi.EntitiesInBox( mins, maxs, touch, MAX_GENTITIES );
	for ( int i = 0; i < num; i++ ) {
		const gentity_t *hurt = touch[i];
		// as hurt_touch: on, hurts players, not used up (a wait < 0 trigger clears its touch after the first hit);
		// and its brush, not its bounding box (a pit's trigger under a whole room boxes in the walkways above it)
		if ( hurt->classname && !Q_stricmp( hurt->classname, "trigger_hurt" ) && !( hurt->svFlags & SVF_INACTIVE )
			&& hurt->e_TouchFunc == touchF_hurt_touch && hurt->damage > 0 && !( hurt->NPC_targetname && hurt->NPC_targetname[0] )
			&& gi.EntityContact( mins, maxs, hurt ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static qboolean G_CoopSpotFree( gentity_t *ent, const vec3_t from, int inside, const vec3_t spot, float lowest ) {
	trace_t tr;
	if ( ent->s.number == 0 && ( G_CoopNearDanger( spot ) || G_CoopBadSpot( spot ) || G_CoopNearCrusher( spot ) ) ) {
		return qfalse;		// the world hurt us here lately (a fire lane, an explosion, a pit's edge), or a revive here died at
							// once, or an awake AT-ST would stand on us
	}
	// from is inside the body standing at it (inside): that body must not block the way out; ours is unlinked
	gi.trace( &tr, from, ent->mins, ent->maxs, spot, inside, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.allsolid || tr.fraction < 1.0f ) {
		return qfalse;
	}
	vec3_t down;
	VectorCopy( spot, down );
	down[2] -= 128;
	// lava and slime stop the trace too: a shallow pool's floor is no ground
	gi.trace( &tr, spot, ent->mins, ent->maxs, down, ent->s.number, MASK_PLAYERSOLID | CONTENTS_LAVA | CONTENTS_SLIME, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.fraction >= 1.0f ) {
		return qfalse;		// no ground below, a pit
	}
	if ( ( tr.contents & ( CONTENTS_LAVA | CONTENTS_SLIME ) )
		|| ( gi.pointcontents( tr.endpos, ent->s.number ) & ( CONTENTS_LAVA | CONTENTS_SLIME ) ) ) {
		return qfalse;
	}
	if ( tr.plane.normal[2] < MIN_WALK_NORMAL ) {
		return qfalse;		// too steep to stand on: we would slide
	}
	if ( tr.entityNum < ENTITYNUM_WORLD && ( g_entities[tr.entityNum].client || g_entities[tr.entityNum].s.eType == ET_PLAYER ) ) {
		return qfalse;		// on someone's head
	}
	if ( tr.endpos[2] < lowest ) {
		return qfalse;		// far below the partner's floor: a beam or a ledge under the edge it stands at
	}
	if ( !G_CoopSpotOffRim( ent, tr.endpos, tr.plane.normal ) ) {
		return qfalse;		// at a drop edge: the box catches the rim, the first step falls
	}
	if ( G_CoopSpotHurts( ent, tr.endpos ) ) {
		return qfalse;
	}
	g_coopSpotFloor = tr;
	return qtrue;
}

// placing next to org: the body standing there (the partner, entity 1, or after a cutscene the stand-in, solid on
// the guest) and the lowest floor we may stand on (the partner's, in the air where it will land, a step or two lower)
static void G_CoopSpotBase( gentity_t *ent, const vec3_t org, const vec3_t from, int *inside, float *lowest ) {
	*inside = 1;
	gentity_t *touch[MAX_GENTITIES];
	const int num = gi.EntitiesInBox( from, from, touch, MAX_GENTITIES );
	for ( int i = 0; i < num; i++ ) {
		if ( touch[i]->contents & CONTENTS_BODY ) {
			*inside = touch[i]->s.number;
			break;
		}
	}
	trace_t tr;
	vec3_t down;
	VectorSet( down, org[0], org[1], org[2] - 512 );
	gi.trace( &tr, org, ent->mins, ent->maxs, down, *inside, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
	*lowest = ( tr.startsolid || tr.allsolid || tr.fraction >= 1.0f ? org[2] : tr.endpos[2] ) - COOP_SPOT_BELOW;
}

// The close-in spot (G_CoopTeleportNear when the usual search found none): right beside org, a box that is clear of
// the partner and everything else, reached from org without a wall between, resting on walkable floor that is under
// its middle and all four corners (no box hanging over a drop), no hurt, lava or slime, no barred spot, no danger.
// It keeps G_CoopSpotFree's rim rule (COOP_SPOT_RIM) unless no spot off a rim is clear: still better than onto the partner.
#define COOP_CLEAR_LEDGE	18.0f	// a corner's floor lower than this under the box's: a drop (a stair step is 16)
typedef enum { COOP_CLEAR_OK, COOP_CLEAR_DANGER, COOP_CLEAR_BLOCKED, COOP_CLEAR_WALL, COOP_CLEAR_FLOOR, COOP_CLEAR_EDGE, COOP_CLEAR_HURT, COOP_CLEAR_RIM, COOP_CLEAR_NUM } coopClear_t;
static coopClear_t G_CoopClearSpot( gentity_t *ent, const vec3_t from, qboolean pointWay, int inside, const vec3_t spot, float lowest, qboolean rim, vec3_t out ) {
	trace_t tr;
	if ( ent->s.number == 0 && ( G_CoopNearDanger( spot ) || G_CoopBadSpot( spot ) || G_CoopNearCrusher( spot ) ) ) {
		return COOP_CLEAR_DANGER;
	}
	// the box itself, the partner's body included (only our own is left out): no two boxes inside each other
	gi.trace( &tr, spot, ent->mins, ent->maxs, spot, ent->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.allsolid ) {
		return COOP_CLEAR_BLOCKED;
	}
	// the way from the partner's middle, past its body: no wall or railing between. A line only (pointWay) when the
	// partner's box is inside the world (a wall's edge, a crouch in a vent); none at all when its very middle is: from NULL
	if ( from ) {
		gi.trace( &tr, from, pointWay ? vec3_origin : ent->mins, pointWay ? vec3_origin : ent->maxs, spot, inside, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
		if ( tr.startsolid || tr.allsolid || tr.fraction < 1.0f ) {
			return COOP_CLEAR_WALL;
		}
	}
	vec3_t down;
	VectorSet( down, spot[0], spot[1], spot[2] - 64 );
	gi.trace( &tr, spot, ent->mins, ent->maxs, down, ent->s.number, MASK_PLAYERSOLID | CONTENTS_LAVA | CONTENTS_SLIME, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.fraction >= 1.0f || tr.plane.normal[2] < MIN_WALK_NORMAL || tr.endpos[2] < lowest
		|| ( tr.contents & ( CONTENTS_LAVA | CONTENTS_SLIME ) )
		|| ( gi.pointcontents( tr.endpos, ent->s.number ) & ( CONTENTS_LAVA | CONTENTS_SLIME ) ) ) {
		return COOP_CLEAR_FLOOR;
	}
	if ( tr.entityNum < ENTITYNUM_WORLD && ( g_entities[tr.entityNum].client || g_entities[tr.entityNum].s.eType == ET_PLAYER ) ) {
		return COOP_CLEAR_FLOOR;		// on someone's head
	}
	vec3_t floor;
	VectorCopy( tr.endpos, floor );
	const float floorZ = floor[2] + ent->mins[2];
	const int mask = ( MASK_PLAYERSOLID & ~CONTENTS_BODY ) | CONTENTS_LAVA | CONTENTS_SLIME;
	for ( int c = 0; c < 5; c++ ) {
		const float inset = 2.0f;
		const float x = c == 0 ? 0.0f : ( ( c & 1 ) ? ent->maxs[0] - inset : ent->mins[0] + inset );
		const float y = c == 0 ? 0.0f : ( ( c & 2 ) ? ent->maxs[1] - inset : ent->mins[1] + inset );
		trace_t g;
		vec3_t a = { floor[0] + x, floor[1] + y, floorZ + 1.0f };
		vec3_t b = { a[0], a[1], floorZ - COOP_CLEAR_LEDGE };
		gi.trace( &g, a, vec3_origin, vec3_origin, b, ent->s.number, mask, G2_NOCOLLIDE, 0 );
		if ( g.startsolid ) {
			continue;		// a step rises under this corner: floor
		}
		if ( g.fraction >= 1.0f || ( g.contents & ( CONTENTS_LAVA | CONTENTS_SLIME ) ) ) {
			return COOP_CLEAR_EDGE;
		}
	}
	if ( G_CoopSpotHurts( ent, floor ) ) {
		return COOP_CLEAR_HURT;
	}
	if ( !rim && !G_CoopSpotOffRim( ent, floor, tr.plane.normal ) ) {
		return COOP_CLEAR_RIM;		// a box on a rim slips off at the first step: first every spot off the rim
	}
	g_coopSpotFloor = tr;
	VectorCopy( floor, out );
	return COOP_CLEAR_OK;
}

// the nearest close-in spot around org, qfalse when there is none
static qboolean G_CoopFindClearSpotNear( gentity_t *ent, const vec3_t org, vec3_t out ) {
	static const float dists[] = { 32, 40, 48, 64, 80, 96 };
	vec3_t from;
	VectorCopy( org, from );
	from[2] += 8;
	const qboolean linked = ent->linked;
	gi.unlinkentity( ent );
	int inside;
	float lowest;
	G_CoopSpotBase( ent, org, from, &inside, &lowest );
	// the partner's box may be inside the world (a teleport put it into a wall's edge, kejim_post's core ledge; a
	// crouch in a vent): no box-wide way out of it to trace, and onto it we would be stuck in the wall as well. Then
	// the way is a line from its middle, and with its very middle in the wall, none.
	const float *way = from;
	qboolean pointWay = qfalse;
	trace_t at;
	gi.trace( &at, from, ent->mins, ent->maxs, from, inside, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
	if ( at.startsolid || at.allsolid ) {
		gi.trace( &at, org, ent->mins, ent->maxs, org, inside, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
		way = at.startsolid || at.allsolid ? NULL : org;
		if ( !way ) {
			const int in = at.entityNum;
			gi.trace( &at, org, vec3_origin, vec3_origin, org, inside, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
			if ( !at.startsolid && !at.allsolid ) {
				way = org;
				pointWay = qtrue;
			}
			gi.Printf( "COOP: the partner's place (%.0f %.0f %.0f) is inside %s (entity %d): a clear box near it, %s\n",
				org[0], org[1], org[2], in < ENTITYNUM_WORLD && g_entities[in].classname ? g_entities[in].classname : "the world",
				in, pointWay ? "in sight of its middle" : "its middle too, no way traced" );
		}
	}
	qboolean found = qfalse;
	int why[COOP_CLEAR_NUM] = { 0 };
	// off the rim first (the rule G_CoopSpotFree keeps), then, still better than onto the partner, on one: a fall from
	// there marks its edge a danger as from any spot (G_CoopNoteDanger), so the next placement keeps away
	for ( int rim = 0; rim < 2 && !found; rim++ ) {
		if ( rim && !why[COOP_CLEAR_RIM] ) {
			break;
		}
		for ( size_t d = 0; d < ARRAY_LEN( dists ) && !found; d++ ) {
			for ( int a = 0; a < 16 && !found; a++ ) {
				const float yaw = DEG2RAD( a * 22.5f );
				vec3_t spot = { from[0] + cosf( yaw ) * dists[d], from[1] + sinf( yaw ) * dists[d], from[2] };
				const coopClear_t verdict = G_CoopClearSpot( ent, way, pointWay, inside, spot, lowest, (qboolean)rim, out );
				if ( !rim ) {
					why[verdict]++;
				}
				found = (qboolean)( verdict == COOP_CLEAR_OK );
			}
		}
		if ( found && rim ) {
			gi.Printf( "COOP: right beside (%.0f %.0f %.0f) only on a rim: no spot off one is clear\n", org[0], org[1], org[2] );
		}
	}
	if ( linked ) {
		gi.linkentity( ent );
	}
	if ( !found ) {
		gi.Printf( "COOP: nothing clear right beside (%.0f %.0f %.0f): %d near danger, %d inside a body or wall, %d behind a wall, "
			"%d no floor, %d over an edge, %d at a hurt, %d on a rim\n", org[0], org[1], org[2], why[COOP_CLEAR_DANGER], why[COOP_CLEAR_BLOCKED],
			why[COOP_CLEAR_WALL], why[COOP_CLEAR_FLOOR], why[COOP_CLEAR_EDGE], why[COOP_CLEAR_HURT], why[COOP_CLEAR_RIM] );
	}
	return found;
}

// a free spot near org, qfalse when there is none
qboolean G_CoopFindSpotNear( gentity_t *ent, const vec3_t org, vec3_t out ) {
	// the stricter spots (no rim, no ledge) need more to choose from: every other ring turned half a step
	static const float dists[] = { 64, 96, 128, 160 };
	vec3_t from;
	VectorCopy( org, from );
	from[2] += 8;
	const qboolean linked = ent->linked;
	gi.unlinkentity( ent );
	int inside;
	float lowest;
	G_CoopSpotBase( ent, org, from, &inside, &lowest );
	qboolean found = qfalse;
	for ( size_t d = 0; d < ARRAY_LEN( dists ) && !found; d++ ) {
		for ( int a = 0; a < 8; a++ ) {
			const float yaw = DEG2RAD( a * 45.0f + ( d & 1 ? 22.5f : 0.0f ) );
			vec3_t spot = { from[0] + cosf( yaw ) * dists[d], from[1] + sinf( yaw ) * dists[d], from[2] };
			if ( G_CoopSpotFree( ent, from, inside, spot, lowest ) ) {
				VectorCopy( spot, out );
				found = qtrue;
				break;
			}
		}
	}
	if ( linked ) {
		gi.linkentity( ent );
	}
	return found;
}

// TeleportPlayer without G_KillBox: never telefrag the partner standing at org
static qboolean g_coopPlacedOnto;		// the last G_CoopTeleportNear put us onto the partner's ground itself
qboolean G_CoopPlacedOnto( void ) {
	return g_coopPlacedOnto;
}

void G_CoopTeleportNear( gentity_t *ent, const vec3_t org ) {
	vec3_t spot;
	qboolean free = qfalse;
	if ( !ent->client ) {
		return;
	}
	g_coopPlacedOnto = qfalse;
	if ( !( ent->s.number == 0 && G_CoopOntoPartner() ) && G_CoopFindSpotNear( ent, org, spot ) ) {
		free = qtrue;
	} else {
		// a respawn that found no free spot, a script's teleport, a cutscene's end, the join: staying behind could
		// leave us behind a door. Onto the partner's ground (onto org itself when it is no partner's place), but
		// beside the partner's box there, not inside it, nor inside the wall the partner may stand in (kejim_post's
		// core ledge, the bot "stuck, nothing seen"). With no room even for that, onto it: a player walks out of
		// another one (artus_detention's start, run 20261208-013717-44101), not out of a wall.
		vec3_t onto;
		G_CoopPartnerGround( org, onto );
		if ( G_CoopFindClearSpotNear( ent, onto, spot ) ) {
			free = qtrue;
			gi.Printf( "COOP: no free spot next to (%.0f %.0f %.0f), right beside its ground (%.0f %.0f %.0f) at %.0f\n",
				org[0], org[1], org[2], onto[0], onto[1], onto[2], DistanceHorizontal( onto, spot ) );
		} else {
			VectorCopy( onto, spot );
			g_coopPlacedOnto = qtrue;
			gi.Printf( "COOP: no free spot next to (%.0f %.0f %.0f) nor right beside it, onto it (%.0f %.0f %.0f)\n",
				org[0], org[1], org[2], spot[0], spot[1], spot[2] );
		}
	}
	gi.unlinkentity( ent );
	VectorCopy( spot, ent->client->ps.origin );
	VectorCopy( spot, ent->currentOrigin );
	VectorClear( ent->client->ps.velocity );
	ent->client->ps.eFlags ^= EF_TELEPORT_BIT;
	PlayerStateToEntityState( &ent->client->ps, &ent->s );
	gi.linkentity( ent );
	gi.Printf( "COOP: moved next to the partner (%.0f %.0f %.0f)\n", spot[0], spot[1], spot[2] );
	if ( free ) {
		// what we stand on there: the box's floor, and what is under our middle (a rim: far below, or nothing)
		trace_t mid;
		vec3_t down;
		VectorSet( down, spot[0], spot[1], spot[2] - 2048 );
		gi.trace( &mid, spot, vec3_origin, vec3_origin, down, ent->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
		gi.Printf( "COOP: the spot's floor: box at %.0f %.0f %.0f normal %.2f %.2f %.2f entity %d; under the middle %.0f below\n",
			g_coopSpotFloor.endpos[0], g_coopSpotFloor.endpos[1], g_coopSpotFloor.endpos[2], g_coopSpotFloor.plane.normal[0],
			g_coopSpotFloor.plane.normal[1], g_coopSpotFloor.plane.normal[2], g_coopSpotFloor.entityNum,
			mid.fraction < 1.0f ? spot[2] - mid.endpos[2] : 2048.0f );
	}
}

// ---------------------------------------------------------------- character

// guest: our own player becomes Jan or Luke (the host builds its puppet from our NPC_type)
static void G_CoopBecome( int which ) {
	gentity_t *ent = &g_entities[0];
	g_coopP2Char = which;
	if ( !ent->inuse || !ent->client ) {
		return;
	}
	const char *name = G_CoopP2Name();
	if ( !ent->NPC_type || Q_stricmp( ent->NPC_type, name ) ) {
		gi.G2API_CleanGhoul2Models( ent->ghoul2 );
		ent->playerModel = -1;
		ent->weaponModel = -1;
		G_SetG2PlayerModel( ent, name, NULL, NULL, NULL );
		ent->NPC_type = G_NewString( name );
		ent->client->NPC_class = which == COOP_P2_LUKE ? CLASS_LUKE : CLASS_JAN;
		const int weapon = ent->client->ps.weapon;
		if ( weapon == WP_SABER && ent->client->ps.saberModel ) {
			G_CreateG2AttachedWeaponModel( ent, ent->client->ps.saberModel );
		} else if ( weapon > WP_NONE && weapon < WP_NUM_WEAPONS && weaponData[weapon].weaponMdl[0] ) {
			G_CreateG2AttachedWeaponModel( ent, weaponData[weapon].weaponMdl );
		}
	}
	const int forceBefore = ent->client->ps.forcePowersKnown;
	G_CoopP2Restrict( ent );
	gi.Printf( "COOP: player 2 is %s (force known 0x%x -> 0x%x, weapons 0x%x)\n", name, forceBefore,
		ent->client->ps.forcePowersKnown, ent->client->ps.stats[STAT_WEAPONS] );
}

// Jan: no saber, no Force (design 15)
void G_CoopP2Restrict( gentity_t *ent ) {
	if ( g_coopMode != COOP_MODE_GUEST || g_coopP2Char != COOP_P2_JAN || !ent->client ) {
		return;
	}
	playerState_t *ps = &ent->client->ps;
	ps->stats[STAT_WEAPONS] &= ~( 1 << WP_SABER );
	if ( ps->weapon == WP_SABER ) {
		ps->weapon = WP_BRYAR_PISTOL;
		ps->stats[STAT_WEAPONS] |= ( 1 << WP_BRYAR_PISTOL );
	}
	ps->saberActive = qfalse;
	ps->forcePowersKnown = 0;
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		ps->forcePowerLevel[i] = 0;
	}
	ps->forcePowersActive = 0;
}

// host, Touch_Item: Jan's puppet touched a saber Kyle has not got (yavin_trial's weapon_saber, the default order when the
// guest leads). Jan cannot have it, and Kyle would only get it by walking there himself: player 2 stayed Jan meanwhile,
// while the item's targets (getsaber) had already played Kyle's line and set his saber skills. Kyle takes it now
qboolean G_CoopJanTakesSaber( const gentity_t *item ) {
	const gentity_t *kyle = &g_entities[0];
	return (qboolean)( g_coopMode == COOP_MODE_HOST && g_coopP2Char == COOP_P2_JAN && item->item && item->item->giType == IT_WEAPON
		&& item->item->giTag == WP_SABER && kyle->inuse && kyle->client && !( kyle->client->ps.stats[STAT_WEAPONS] & ( 1 << WP_SABER ) )
		&& !G_CoopJanInStory() );
}

static void G_CoopCmd_P2Char( void ) {
	const int which = !Q_stricmp( gi.argv( 2 ), "luke" ) ? COOP_P2_LUKE : COOP_P2_JAN;
	if ( g_coopMode == COOP_MODE_GUEST ) {
		G_CoopBecome( which );
	}
}

// Luke: Kyle's Force levels, all the time (design 15)
static void G_CoopCmd_P2Force( void ) {
	gentity_t *ent = &g_entities[0];
	if ( g_coopMode != COOP_MODE_GUEST || g_coopP2Char != COOP_P2_LUKE || !ent->client ) {
		return;
	}
	playerState_t *ps = &ent->client->ps;
	ps->forcePowersKnown = atoi( gi.argv( 2 ) );
	const int bonus = coop_lukeForceBonus ? coop_lukeForceBonus->integer : 0;
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		int level = atoi( gi.argv( 3 + i ) );
		if ( level > 0 && bonus > 0 ) {
			level = level + bonus > FORCE_LEVEL_3 ? FORCE_LEVEL_3 : level + bonus;
		}
		ps->forcePowerLevel[i] = level;
	}
	if ( !( ps->stats[STAT_WEAPONS] & ( 1 << WP_SABER ) ) ) {
		ps->stats[STAT_WEAPONS] |= ( 1 << WP_SABER );
		WP_SaberInitBladeData( ent );
	}
}

static void G_CoopCmd_KSet( void ) {
	if ( g_coopMode == COOP_MODE_GUEST ) {
		Q3_CoopMirrorSet( gi.argv( 2 ), gi.argv( 3 ) );
	}
}

void G_CoopP2Command( const char *name ) {
	if ( !Q_stricmp( name, "p2char" ) ) {
		G_CoopCmd_P2Char();
	} else if ( !Q_stricmp( name, "p2force" ) ) {
		G_CoopCmd_P2Force();
	} else if ( !Q_stricmp( name, "kset" ) ) {
		G_CoopCmd_KSet();
	}
}

// guest: our Jan / Luke is built before the host's configstrings arrive, and the sync can overwrite its
// skin slot (CS_CHARSKINS) with one of the host's skins, which cgame then puts on our model every frame
static void G_CoopP2KeepSkin( void ) {
	gentity_t *ent = &g_entities[0];
	if ( g_coopP2Char == COOP_P2_NONE || !ent->inuse || !ent->client || !ent->NPC_type
		|| ent->playerModel < 0 || ent->playerModel >= ent->ghoul2.size() || ent->ghoul2[ent->playerModel].mCustomSkin <= 0 ) {
		return;
	}
	CGhoul2Info *g2 = &ent->ghoul2[ent->playerModel];
	char name[MAX_QPATH], slot[MAX_QPATH];
	Com_sprintf( name, sizeof( name ), "models/players/%s/model_default.skin", ent->NPC_type );
	gi.GetConfigstring( CS_CHARSKINS + g2->mCustomSkin, slot, sizeof( slot ) );
	if ( !Q_stricmp( slot, name ) ) {
		return;
	}
	const int skin = gi.RE_RegisterSkin( name );
	if ( !skin ) {
		return;
	}
	const int index = G_SkinIndex( name );
	gi.Printf( "COOP: our skin slot %d became \"%s\", %s is slot %d now\n", g2->mCustomSkin, slot, name, index );
	gi.G2API_SetSkin( g2, index, skin );
}

// host: tell the guest who it plays, before anything that depends on it (p2restore: Jan gets no saber);
// qfalse while that is not decided yet
qboolean G_CoopP2SendChar( void ) {
	if ( g_coopP2Char == COOP_P2_NONE ) {
		return qfalse;
	}
	if ( !g_coopP2Sent ) {
		g_coopP2Sent = qtrue;
		G_CoopSend( "p2char %s", G_CoopP2Name() );
	}
	return qtrue;
}

// host: a p2restore just went out, and its state can be a Jan's (the saved one: no saber, no Force): Luke gets
// Kyle's Force and the saber again with the next p2force, which goes after it
void G_CoopP2ForceResend( void ) {
	g_coopP2NextForceCheck = 0;
	memset( g_coopP2ForceSent, -1, sizeof( g_coopP2ForceSent ) );
}

// Player_RestoreFromPrevLevel: our player got the state carried into this level (a level change, an autosave)
void G_CoopNoteCarriedWeapons( const gentity_t *ent, int weapons ) {
	if ( g_coopMode == COOP_MODE_HOST && ent == &g_entities[0] ) {
		g_coopCarriedWeapons = weapons;
	}
}

// host, every frame: decide the character once Kyle is in, tell the guest, keep Luke's Force in step (guest: our skin)
void G_CoopP2Frame( void ) {
	if ( g_coopMode == COOP_MODE_GUEST ) {
		G_CoopP2KeepSkin();
		return;
	}
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	gentity_t *kyle = &g_entities[0];
	if ( !kyle->inuse || !kyle->client ) {
		return;
	}
	if ( g_coopP2Char == COOP_P2_NONE ) {
		// an autosave or a level change gives Kyle his weapons only in ClientSpawn: wait for ClientBegin (it sets
		// CON_CONNECTED and spawns him in the same call; ClientConnect set CON_CONNECTING, a full save's client too).
		// Not the WP_NONE bit: a carried state or a save can lack it (kejim: lost in kejim_post, carried on to every
		// later level and save), and then player 2 was never decided, so the guest stayed Kyle with all the Force.
		if ( kyle->client->pers.connected != CON_CONNECTED ) {
			return;
		}
		// the carried weapons too: a spawn point with NOWEAPON (ns_streets) takes them all, the level's start script
		// gives them back only later, so at the spawn Kyle holds no saber although he brought it
		const int weapons = kyle->client->ps.stats[STAT_WEAPONS] | g_coopCarriedWeapons;
		g_coopP2Char = ( weapons & ( 1 << WP_SABER ) ) ? COOP_P2_LUKE : COOP_P2_JAN;
		gi.Printf( "COOP: player 2 plays %s (Kyle's weapons 0x%x, carried 0x%x)\n", G_CoopP2Name(),
			kyle->client->ps.stats[STAT_WEAPONS], g_coopCarriedWeapons );
		const gentity_t *jan = g_coopP2Char == COOP_P2_LUKE ? G_CoopSavedJanStandIn() : NULL;
		if ( jan ) {
			// a save taken while player 2 played Jan in her story (kejim_post after a cheat's give all): her companion
			// is still hidden and undying from it, and her triggers wait for player 2 - player 2 stays Jan
			g_coopP2Char = COOP_P2_JAN;
			gi.Printf( "COOP: jan (%d) stood in for player 2 when this was saved: player 2 plays jan\n", jan->s.number );
		}
	} else if ( g_coopP2Char == COOP_P2_JAN && ( kyle->client->ps.stats[STAT_WEAPONS] & ( 1 << WP_SABER ) )
		&& !G_CoopJanInStory() ) {
		// Kyle got the saber in this level (yavin_trial: weapon_saber, getsaber; or a load of ns_streets' level-start
		// autosave, written before its start script gave the saber back): player 2 is Luke from now on, as at the start
		// of every later level. The guest keeps its health, armor and weapons (G_CoopBecome), the next p2force gives it
		// the saber and Kyle's Force, and the puppet here is rebuilt as Luke from its next snapshot
		G_CoopStandInRelease();
		g_coopP2Char = COOP_P2_LUKE;
		g_coopP2Sent = qfalse;
		G_CoopP2ForceResend();
		gi.Printf( "COOP: Kyle has the saber now (weapons 0x%x): player 2 plays luke from here on\n", kyle->client->ps.stats[STAT_WEAPONS] );
	}
	if ( !G_CoopPartnerInWorld() ) {
		g_coopP2Sent = qfalse;
		memset( g_coopP2ForceSent, -1, sizeof( g_coopP2ForceSent ) );
		return;
	}
	G_CoopP2SendChar();
	if ( g_coopP2Char != COOP_P2_LUKE || level.time < g_coopP2NextForceCheck ) {
		return;
	}
	g_coopP2NextForceCheck = level.time + 500;
	const playerState_t *ps = &kyle->client->ps;
	qboolean changed = (qboolean)( g_coopP2ForceSent[NUM_FORCE_POWERS] != ps->forcePowersKnown );
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		changed = (qboolean)( changed || g_coopP2ForceSent[i] != ps->forcePowerLevel[i] );
	}
	if ( !changed ) {
		return;
	}
	char text[256];
	int len = Com_sprintf( text, sizeof( text ), "p2force %d", ps->forcePowersKnown );
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		len += Com_sprintf( text + len, sizeof( text ) - len, " %d", ps->forcePowerLevel[i] );
		g_coopP2ForceSent[i] = ps->forcePowerLevel[i];
	}
	g_coopP2ForceSent[NUM_FORCE_POWERS] = ps->forcePowersKnown;
	G_CoopSend( "%s", text );
}

// ---------------------------------------------------------------- the stand-in (design 11, 14)
// The mission's NPC of player 2's character stays in the game, so every script that talks to "jan" or
// "luke" runs exactly as in SP. Outside cutscenes it is invisible, not solid, never targeted, never
// hurt and fights nobody: player 2 is that character. In cutscenes it plays the role, player 2 is
// hidden, and afterwards player 2 appears where the script left the stand-in.

extern bool		in_camera;


// the gameplay companion that affect("jan") / affect("luke") and NPC_targetname "jan" mean, not a cinematicNN_* actor
static qboolean G_CoopStandInNamed( const gentity_t *ent ) {
	return (qboolean)CoopStandIn_IsCompanion( ent->script_targetname, G_CoopP2Name() );
}

// spawned and its spawnscript started (NPC_Begin ran): until then its contents and place are not its own yet
static qboolean G_CoopStandInCandidate( const gentity_t *ent ) {
	return (qboolean)( ent->inuse && ent->NPC && ent->client && ent->NPC_type && !Q_stricmp( ent->NPC_type, G_CoopP2Name() )
		&& ent->e_ThinkFunc != thinkF_NPC_Begin );
}

// the stand-in plays by the SP rules again: shown, solid, fights
static void G_CoopStandInShow( gentity_t *ent ) {
	g_coopStandInHidden = qfalse;
	ent->s.eFlags &= ~EF_NODRAW;
	ent->client->ps.eFlags &= ~EF_NODRAW;
	ent->contents = g_coopStandInContents;
	ent->flags &= ~FL_NOTARGET;
	ent->svFlags &= ~SVF_IGNORE_ENEMIES;
	ent->NPC->scriptFlags &= ~SCF_DONT_FIRE;
}

// player 2 becomes another character (Kyle got the saber): the old stand-in is no longer player 2's and plays by the SP
// rules again (shown, solid, mortal); the next G_CoopStandIn picks the new character's NPC. After a load the frame notes
// again that we hide it and keep it undying (G_CoopStandInFrame), but the contents it noted are the hidden ones (0)
static void G_CoopStandInRelease( void ) {
	if ( g_coopStandIn >= 0 ) {
		gentity_t *ent = &g_entities[g_coopStandIn];
		if ( ent->inuse && ent->NPC && ent->client ) {
			if ( g_coopStandInHidden ) {
				if ( !g_coopStandInContents ) {
					g_coopStandInContents = CONTENTS_BODY;	// noted while hidden (a load): an NPC's own contents
				}
				G_CoopStandInShow( ent );
			}
			if ( g_coopStandInGod ) {
				ent->flags &= ~FL_GODMODE;	// undying only while player 2 plays it (design 12)
			}
			gi.Printf( "COOP: %s (%d) no longer stands in for player 2\n", ent->targetname ? ent->targetname : ent->NPC_type, ent->s.number );
		}
	}
	g_coopStandIn = -1;
	g_coopStandInHidden = qfalse;
	g_coopStandInGod = qfalse;
	g_coopStandInParked = qfalse;
	g_coopStandInAway = qfalse;
	g_coopStandInScanTime = -1;
}

// host: Jan is a companion in this level's story (kejim_post's "jan"): player 2 stays Jan even if Kyle has a saber (a
// cheat's "give all"); the switch to Luke is for levels where Kyle gets the saber on his own (yavin_trial, ns_streets)
static qboolean G_CoopJanInStory( void ) {
	if ( g_coopP2Char != COOP_P2_JAN ) {
		return qfalse;
	}
	const gentity_t *ent = G_CoopStandIn();
	if ( !ent || !G_CoopStandInNamed( ent ) ) {
		return qfalse;
	}
	if ( !g_coopJanStoryNoted ) {
		g_coopJanStoryNoted = qtrue;
		gi.Printf( "COOP: %s (%d) is in this level's story: player 2 stays jan (no switch to luke, a saber stays Kyle's to take)\n",
			ent->NPC_type, ent->s.number );
	}
	return qtrue;
}

// host, deciding player 2 after a load: the companion Jan as we hide her for player 2 (hidden, undying), from the save
static const gentity_t *G_CoopSavedJanStandIn( void ) {
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->NPC && ent->client && ent->NPC_type && !Q_stricmp( ent->NPC_type, "jan" )
			&& CoopStandIn_IsCompanion( ent->script_targetname, "jan" )
			&& ( ent->s.eFlags & EF_NODRAW ) && ( ent->flags & FL_GODMODE ) ) {
			return ent;
		}
	}
	return NULL;
}

gentity_t *G_CoopStandIn( void ) {
	gentity_t *cur = NULL;
	if ( g_coopStandIn >= 0 ) {
		gentity_t *ent = &g_entities[g_coopStandIn];
		if ( ent->inuse && ent->NPC && ent->NPC_type && !Q_stricmp( ent->NPC_type, G_CoopP2Name() ) ) {
			if ( G_CoopStandInNamed( ent ) ) {
				return ent;
			}
			cur = ent;		// a cutscene actor: the companion takes over as soon as it is there (cairn_bay: luke)
		} else {
			g_coopStandIn = -1;
		}
	}
	if ( g_coopP2Char == COOP_P2_NONE || ( cur && g_coopStandInScanTime == level.time ) ) {
		return cur;
	}
	g_coopStandInScanTime = level.time;
	gentity_t *pick = NULL;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !G_CoopStandInCandidate( ent ) ) {
			continue;
		}
		if ( G_CoopStandInNamed( ent ) ) {
			pick = ent;
			break;
		}
		if ( !pick && !cur ) {
			pick = ent;
		}
	}
	if ( !pick || pick == cur ) {
		return cur;
	}
	if ( cur ) {
		if ( g_coopStandInHidden ) {
			G_CoopStandInShow( cur );
		}
		if ( g_coopStandInGod ) {
			cur->flags &= ~FL_GODMODE;
			g_coopStandInGod = qfalse;
		}
		gi.Printf( "COOP: %s (%d) no longer stands in for player 2\n", cur->targetname ? cur->targetname : cur->NPC_type, cur->s.number );
	}
	g_coopStandIn = pick->s.number;
	g_coopStandInContents = pick->contents;
	g_coopStandInHidden = qfalse;
	gi.Printf( "COOP: %s (%d, %s) stands in for player 2\n", pick->NPC_type, pick->s.number, pick->targetname ? pick->targetname : "-" );
	return pick;
}

// a script has it: it runs, or a script waits for one of its tasks (IsRunning is false meanwhile)
static qboolean G_CoopStandInBusy( gentity_t *ent ) {
	qboolean busy = (qboolean)( ent->taskManager && ent->taskManager->IsRunning() );
	for ( int t = 0; t < NUM_TIDS && !busy; t++ ) {
		busy = Q3_TaskIDPending( ent, (taskID_t)t );
	}
	return busy;
}

// it follows a player, as SP's companion followed Kyle (SET_LEADER kyle, BS_FOLLOW_LEADER)
static qboolean G_CoopStandInFollowsPlayer( const gentity_t *ent ) {
	return (qboolean)( ent->NPC->behaviorState == BS_FOLLOW_LEADER && ent->client->leader && G_IsPlayer( ent->client->leader ) );
}

// it would follow, but has no leader: a script left it behind (kejim_post stop_jan: Kyle went the wrong way, Jan stays)
static qboolean G_CoopStandInFollowsNobody( const gentity_t *ent ) {
	return (qboolean)( ent->NPC->behaviorState == BS_FOLLOW_LEADER && !ent->client->leader );
}

// Both players read what the hidden companion's trigger waits for (coop_standin.h): in SP Kyle saw Jan stay behind,
// or heard her pinned down in the warehouse, where she was; the guest plays her and nobody sees the stand-in. At once
// (now) when a script takes it away, else at most every 15 s while a player stands in its trigger. from: where the
// compass is read from (the player)
#define COOP_STANDIN_HINT_MSEC	15000
#define COOP_STANDIN_AWAY		512		// a script put it this far from player 2: it is elsewhere in SP
static void G_CoopStandInHint( const gentity_t *ent, const gentity_t *from, qboolean now ) {
	const int hint = CoopStandIn_WaitHint( g_coopStandInHidden, G_CoopStandInFollowsPlayer( ent ),
		G_CoopStandInFollowsNobody( ent ), g_coopStandInAway );
	if ( hint == COOP_STANDIN_HINT_NONE || ( !now && level.time >= g_coopStandInHintTime
		&& level.time - g_coopStandInHintTime < COOP_STANDIN_HINT_MSEC ) ) {
		return;
	}
	g_coopStandInHintTime = level.time;
	const qboolean luke = (qboolean)( g_coopP2Char == COOP_P2_LUKE );
	char text[128];
	if ( hint == COOP_STANDIN_HINT_LEFT ) {
		Com_sprintf( text, sizeof( text ), luke ? "Luke zustal stat - vratte se pro nej" : "Jan zustala stat - vratte se pro ni" );
	} else {
		const float dx = from ? g_coopStandInAwaySpot[0] - from->currentOrigin[0] : 0;
		const float dy = from ? g_coopStandInAwaySpot[1] - from->currentOrigin[1] : 0;
		Com_sprintf( text, sizeof( text ), luke ? "Luke je v nesnazich na %s - zachrante ho" : "Jan je v nesnazich na %s - zachrante ji",
			CoopStandIn_Compass( dx, dy ) );
	}
	gi.Printf( "COOP: hint to both players: %s\n", text );
	gi.SendServerCommand( 0, va( "cp \"%s\"", text ) );	// the guest gets it too (Coop_ForwardServerCommand)
}

// the companion's trigger waits: once a while in the log, not every frame the trigger is touched
static void G_CoopStandInTriggerWaits( const gentity_t *ent, const gentity_t *trigger, const char *how ) {
	static int lastTrigger = -1, lastTime;
	if ( lastTrigger == trigger->s.number && level.time - lastTime < 10000 && level.time >= lastTime ) {
		return;
	}
	lastTrigger = trigger->s.number;
	lastTime = level.time;
	gi.Printf( "COOP: %s's trigger %d (%s -> %s) waits: %s, and in SP %s is elsewhere (no script has it, it follows nobody)\n",
		ent->NPC_type, trigger->s.number, trigger->targetname ? trigger->targetname : "-", trigger->target ? trigger->target : "-",
		how, ent->NPC_type );
}

// host: the hidden stand-in when a player walks into a trigger that waits for it (NPC_targetname "jan"), else NULL.
// In SP the companion followed Kyle, so a player walking in was enough (kejim_post: join_jan opens the monitor room
// once Jan follows Kyle again); while it follows nobody it is elsewhere and the trigger waits (coop_standin.h)
gentity_t *G_CoopHiddenStandIn( const gentity_t *trigger, const gentity_t *player ) {
	const char *npcTargetname = trigger->NPC_targetname;
	if ( g_coopMode != COOP_MODE_HOST || !npcTargetname || !npcTargetname[0] ) {
		return NULL;
	}
	gentity_t *ent = G_CoopStandIn();
	if ( !ent || !g_coopStandInHidden || !ent->script_targetname || Q_stricmp( ent->script_targetname, npcTargetname ) ) {
		return NULL;
	}
	if ( !CoopStandIn_PlayerFiresForIt( g_coopStandInHidden, G_CoopStandInFollowsPlayer( ent ) ) ) {
		G_CoopStandInTriggerWaits( ent, trigger, "a player walked in for it" );
		G_CoopStandInHint( ent, player, qfalse );
		return NULL;
	}
	return ent;
}

// Touch_Multi (host): the hidden stand-in itself touches a trigger that waits for it by name. qfalse while it only
// stands there because player 2 is there (coop_standin.h): SP's companion is elsewhere
qboolean G_CoopStandInMayTouch( gentity_t *ent, const gentity_t *trigger ) {
	if ( g_coopMode != COOP_MODE_HOST || !g_coopStandInHidden || ent != G_CoopStandIn() || !G_CoopStandInNamed( ent ) ) {
		return qtrue;
	}
	// a script has it only once the script has moved it off player 2's spot (a navgoal, SET_ORIGIN): on the first
	// frame of an affect("jan") it still stands where player 2 parked it (kejim_post: the host presses need_jan while
	// the guest stands in join_jan, need_jan takes Jan, and her own touch there would start jan_open_doors)
	const qboolean scripted = (qboolean)( !g_coopStandInParked && ( G_CoopStandInBusy( ent ) || G_CoopStandInScriptMove( ent ) ) );
	if ( CoopStandIn_OwnTriggerFires( g_coopStandInHidden, scripted, G_CoopStandInFollowsPlayer( ent ) ) ) {
		return qtrue;
	}
	G_CoopStandInTriggerWaits( ent, trigger, "the hidden stand-in stands where player 2 is" );
	return qfalse;
}

// Q3_Set SET_ORIGIN / SET_TELEPORT_DEST (host): a script put this entity at dest; for the stand-in that is its own
// spot again, no longer player 2's (G_CoopStandInMayTouch). Far from player 2 while it follows nobody it is elsewhere
// in SP and waits there for Kyle (kejim_post need_jan: Jan pinned down in the warehouse until Kyle gets there and
// jan_control_booth2 makes her follow him): both players are told where
void G_CoopStandInScriptPlaced( const gentity_t *ent, const vec3_t dest ) {
	if ( g_coopMode != COOP_MODE_HOST || g_coopStandIn < 0 || ent != &g_entities[g_coopStandIn] ) {
		return;
	}
	g_coopStandInParked = qfalse;
	const gentity_t *p2 = G_PlayerNum( 1 );
	if ( !g_coopStandInHidden || !p2 || !ent->NPC || !ent->client || !G_CoopStandInNamed( ent ) ) {
		return;
	}
	const qboolean away = (qboolean)( !G_CoopStandInFollowsPlayer( ent )
		&& DistanceSquared( dest, p2->currentOrigin ) > COOP_STANDIN_AWAY * COOP_STANDIN_AWAY );
	if ( !away ) {
		g_coopStandInAway = qfalse;
		return;
	}
	VectorCopy( dest, g_coopStandInAwaySpot );
	if ( !g_coopStandInAway ) {
		g_coopStandInAway = qtrue;
		gi.Printf( "COOP: a script put hidden %s (%d) at %.0f %.0f %.0f, %.0f from player 2, following nobody: in SP it waits there for Kyle\n",
			ent->NPC_type, ent->s.number, dest[0], dest[1], dest[2], Distance( dest, p2->currentOrigin ) );
		G_CoopStandInHint( ent, G_PlayerNum( 0 ), qtrue );
	}
}

// Touch_Multi (host): player 2 walks into a player-only trigger (CLIENTONLY, in SP Kyle's). qfalse when the trigger's
// own script leaves the companion behind (coop_standin.h): player 2 plays the companion, which in SP followed Kyle and
// never crossed the line that says Kyle left it. kejim_post stop_jan: the guest ran over it on the way back from the
// warehouse, the hidden Jan lost her leader, and join_jan at the console waited for a leader nobody saw her lose.
// join_jan (SET_LEADER kyle) and the rescue (jan_control_booth2) still count for player 2.
qboolean G_CoopP2SetsOff( const gentity_t *trigger, const gentity_t *other ) {
	const char *script = trigger->behaviorSet[BSET_USE];
	if ( g_coopMode != COOP_MODE_HOST || !g_coopStandInHidden || other != G_PlayerNum( 1 ) || !script || !script[0] ) {
		return qtrue;
	}
	const gentity_t *ent = G_CoopStandIn();
	if ( !ent || !G_CoopStandInNamed( ent ) ) {
		return qtrue;
	}
	char *buf = NULL;
	const int len = ICARUS_GetScript( va( "%s/%s", Q3_SCRIPT_DIR, script ), &buf );
	const int leaves = len > 0 && CoopStandIn_ScriptLeavesCompanion( (const unsigned char *)buf, len, G_CoopP2Name() );
	if ( CoopStandIn_Player2SetsOff( g_coopStandInHidden, leaves ) ) {
		return qtrue;
	}
	static int lastTrigger = -1, lastTime;
	if ( lastTrigger != trigger->s.number || level.time - lastTime >= 10000 || level.time < lastTime ) {
		lastTrigger = trigger->s.number;
		lastTime = level.time;
		gi.Printf( "COOP: player 2 walks through trigger %d (%s, %s): not set off, its script leaves %s behind and player 2 is %s (in SP only Kyle crossed it)\n",
			trigger->s.number, trigger->targetname ? trigger->targetname : "-", script, ent->NPC_type, ent->NPC_type );
	}
	return qfalse;
}

// the stand-in's hint state sleeps in the save (g_savegame.cpp, chunk COP2 after the areaportal counts): a load while
// Jan is pinned down must still tell the players where she is
int G_CoopStandInNotesSize( void ) {
	return (int)( 4 * sizeof( int32_t ) );
}

void G_CoopStandInNotesWrite( void *dst ) {
	int32_t *out = (int32_t *)dst;
	out[0] = g_coopStandInAway ? 1 : 0;
	for ( int i = 0; i < 3; i++ ) {
		memcpy( &out[1 + i], &g_coopStandInAwaySpot[i], sizeof( int32_t ) );
	}
}

void G_CoopStandInNotesRead( const void *src ) {
	const int32_t *in = (const int32_t *)src;
	g_coopStandInAway = (qboolean)( in[0] != 0 );
	for ( int i = 0; i < 3; i++ ) {
		memcpy( &g_coopStandInAwaySpot[i], &in[1 + i], sizeof( int32_t ) );
	}
	if ( g_coopStandInAway ) {
		gi.Printf( "COOP: from the save: player 2's companion waits for Kyle at %.0f %.0f %.0f\n",
			g_coopStandInAwaySpot[0], g_coopStandInAwaySpot[1], g_coopStandInAwaySpot[2] );
	}
}

// Q3_Kill (host): a script kills the companion while player 2 plays it. Design 12: the stand-in never dies then, it is
// no mission failure (FL_GODMODE, which a script kill passes by). kejim_post jan_in_trouble kills the pinned-down Jan
// when Kyle is late (its jan_death fails the mission); the guest as Jan is not pinned down anywhere.
qboolean G_CoopStandInSparedKill( const gentity_t *victim ) {
	// whether player 2 is in the world, not g_coopStandInGod: a save brings Jan back with FL_GODMODE on, and the
	// frame never sets that flag again (a mid-level load, then the countdown)
	if ( g_coopMode != COOP_MODE_HOST || !G_CoopPartnerInWorld() || victim != G_CoopStandIn() || !G_CoopStandInNamed( victim ) ) {
		return qfalse;
	}
	gi.Printf( "COOP: a script kills %s (%d): refused, player 2 plays it (design 12, no mission failure)\n",
		victim->NPC_type, victim->s.number );
	return qtrue;
}

// a script sends the hidden stand-in somewhere (kejim_post: Jan into the lift, its NPC trigger starts
// the lift): nobody sees it walk, so it is there at once and the script goes on. The move is done right
// there: where the floor under a navgoal is not where the mapper put it (kejim_post control_booth3, Jan's box
// rests 33 above the navgoal's origin), its own check never hits the goal, it walked off and was put back
// every frame, and its script (jan_control_booth1) waited on go_control_booth3 for the rest of the level
static void G_CoopStandInToGoal( gentity_t *ent, const vec3_t goal ) {
	g_coopStandInParked = qfalse;	// the script moves it: it is where the script wants it (G_CoopStandInMayTouch)
	g_coopStandInAway = qfalse;		// and no longer waits for Kyle where a script put it (G_CoopStandInHint)
	trace_t	tr;
	vec3_t	start, end;
	static const float ups[] = { 48, 24, 8, 1 };	// navgoals sit at the floor or a bit above it, under low ceilings too
	VectorSet( end, goal[0], goal[1], goal[2] - 64 );
	for ( size_t i = 0; ; i++ ) {
		if ( i == ARRAY_LEN( ups ) ) {
			return;		// no room there: it walks, as in SP
		}
		VectorSet( start, goal[0], goal[1], goal[2] + ups[i] - ent->mins[2] );
		// bodies do not count: it is not solid, and a player on the navgoal would leave it standing on his head
		gi.trace( &tr, start, ent->mins, ent->maxs, end, ent->s.number, MASK_NPCSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
		if ( !tr.startsolid && !tr.allsolid && tr.fraction < 1.0f ) {
			break;
		}
	}
	if ( Distance( tr.endpos, ent->currentOrigin ) >= 1.0f ) {
		gi.Printf( "COOP: hidden %s goes straight to its navgoal (%.0f %.0f %.0f)\n", ent->NPC_type, tr.endpos[0], tr.endpos[1], tr.endpos[2] );
		G_SetOrigin( ent, tr.endpos );
		VectorCopy( tr.endpos, ent->client->ps.origin );
		VectorClear( ent->client->ps.velocity );
		gi.linkentity( ent );
	}
	// as NPC_ReachedGoal in its own think: the goal cleared, the script's move task done
	SaveNPCGlobals();
	SetNPCGlobals( ent );
	NPC_ReachedGoal();
	RestoreNPCGlobals();
}

static void G_CoopStandInFrame( void ) {
	gentity_t *ent = G_CoopStandIn();
	if ( !ent ) {
		return;
	}
	const qboolean partner = G_CoopPartnerInWorld();
	const qboolean hide = (qboolean)( partner && !in_camera );
	if ( partner ) {
		ent->flags |= FL_GODMODE;	// never dies while player 2 plays it (design 12: not a mission failure)
		g_coopStandInGod = qtrue;	// ours, also when a load brought it back with the flag on
	} else if ( !partner && g_coopStandInGod ) {
		ent->flags &= ~FL_GODMODE;	// without a guest the SP rules apply
		g_coopStandInGod = qfalse;
	}
	if ( hide ) {
		if ( !g_coopStandInHidden ) {
			g_coopStandInContents = ent->contents;
			g_coopStandInHidden = qtrue;
		}
		ent->s.eFlags |= EF_NODRAW;
		ent->client->ps.eFlags |= EF_NODRAW;
		ent->contents = 0;
		ent->flags |= FL_NOTARGET;
		ent->svFlags |= SVF_IGNORE_ENEMIES;
		ent->NPC->scriptFlags |= SCF_DONT_FIRE;		// an invisible ally must not start fights (its targets turn on Kyle)
		ent->NPC->confusionTime = level.time + 500;	// and picks no enemies at all (G_SetEnemy, NPC_FindEnemy)
		if ( ent->enemy ) {
			G_ClearEnemy( ent );
		}
		if ( g_coopStandInAway && G_CoopStandInFollowsPlayer( ent ) ) {
			g_coopStandInAway = qfalse;		// Kyle got there (kejim_post jan_control_booth2): it is with him again
		}
		const gentity_t *p2 = G_PlayerNum( 1 );
		const qboolean busy = G_CoopStandInBusy( ent );
		if ( G_CoopStandInScriptMove( ent ) ) {
			G_CoopStandInToGoal( ent, ent->NPC->goalEntity->currentOrigin );
		} else if ( p2 && !busy && G_CoopStandInNamed( ent ) ) {
			// player 2 is this character: it stands where player 2 is, so a script that takes it
			// (kejim_post: Jan shoots the big door) starts there, not where Kyle left it. Cutscene actors
			// stay where the map put them (cairn_bay: cinematic24_luke must walk to its mark from there)
			G_SetOrigin( ent, p2->currentOrigin );
			VectorCopy( p2->currentOrigin, ent->client->ps.origin );
			VectorClear( ent->client->ps.velocity );
			gi.linkentity( ent );
			g_coopStandInParked = qtrue;
		}
	} else if ( g_coopStandInHidden ) {
		G_CoopStandInShow( ent );
	}
}

// guest: hidden in cutscenes, the stand-in plays the role
static void G_CoopHideInCutscenes( void ) {
	static qboolean hidden;
	gentity_t *self = &g_entities[0];
	if ( g_coopMode != COOP_MODE_GUEST || !self->client ) {
		return;
	}
	if ( in_camera ) {
		self->client->ps.eFlags |= EF_NODRAW;
		hidden = qtrue;
	} else if ( hidden ) {
		self->client->ps.eFlags &= ~EF_NODRAW;
		hidden = qfalse;
	}
}

void G_CoopStandInRunFrame( void ) {
	if ( g_coopMode == COOP_MODE_HOST ) {
		G_CoopStandInFrame();
	} else {
		G_CoopHideInCutscenes();
	}
}
