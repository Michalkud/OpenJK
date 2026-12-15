#include "g_headers.h"
#include "g_local.h"
#include "b_local.h"
#include "g_functions.h"
#include "g_coop.h"
#include "../../code/coop/coop_mover.h"
#include "../../code/coop/coop_puppet.h"
#include "../../code/coop/coop_surf.h"

#define COOP_USE_HOLD_MS	300		// a tap of use is reported this long (G_Coop_GetEntityExtra)

extern gNPC_t	*New_NPC_t( void );
extern void		G_CreateG2AttachedWeaponModel( gentity_t *ent, const char *weaponModel );
extern int		WP_SetSaberModel( gclient_t *client, class_t npcClass );
extern void		Q3_TaskIDClear( int *taskID );

// Replicas: entities another machine simulates. The engine (code/coop/coop_snapshot.cpp) calls these
// game exports with the owner's state; the game rebuilds what the engine cannot see.

int G_Coop_EntityOwner( int entNum ) {
	if ( entNum < 0 || entNum >= MAX_GENTITIES || !g_entities[entNum].inuse ) {
		return COOP_OWNER_NONE;
	}
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return COOP_OWNER_HOST;
	}
	return G_CoopDropPaired( entNum ) ? COOP_OWNER_LOCAL : G_CoopOwner( &g_entities[entNum] );
}

static int G_CoopEvent( const entityState_t *es ) {
	return es->eType > ET_EVENTS ? es->eType - ET_EVENTS : ( es->event & ~EV_EVENT_BITS );
}

// a missile, its explosion (G_MissileImpact: ET_GENERAL, freed after the event) or a temp entity: cgame draws
// its effect from game-only fields, which the partner's copy of it lacks (an impact's smoke and sparks went
// along a zero normal, a G_PlayEffect pointed up)
static qboolean G_CoopFxEnt( const gentity_t *ent ) {
	return (qboolean)( ent->s.eType == ET_MISSILE || ent->s.eType > ET_EVENTS
		|| ( ent->s.eType == ET_GENERAL && ent->freeAfterEvent ) );
}

static qboolean G_CoopFxVec( const float *v ) {
	return (qboolean)( fabs( v[0] ) <= 65536.0f && fabs( v[1] ) <= 65536.0f && fabs( v[2] ) <= 65536.0f );	// NaN fails
}

// the model surfaces an NPC's code hides and shows (NPC_GalakMech_Init, a droid losing its head: Ghoul2 overrides in
// mSlist) are in no snapshot, and a replica built from the NPC's file never runs that code: Galak's mech was an empty
// suit of armour on the guest (issue #32). The owner sends its overrides, the replica sets the same by name.
static const CGhoul2Info *G_CoopSurfaceModel( const gentity_t *ent ) {
	if ( !ent->ghoul2.IsValid() || ent->playerModel < 0 || ent->playerModel >= ent->ghoul2.size() ) {
		return NULL;
	}
	return &ent->ghoul2[ent->playerModel];
}

static void G_CoopSurfacesOut( const gentity_t *ent, coopEntExtra_t *out ) {
	const CGhoul2Info *g2 = G_CoopSurfaceModel( ent );
	if ( !g2 ) {
		return;
	}
	for ( size_t i = 0; i < g2->mSlist.size(); i++ ) {
		out->surfCount = CoopSurf_Add( out->surfaces, out->surfCount, COOP_MAX_SURFACES, g2->mSlist[i].surface, g2->mSlist[i].offFlags );
	}
}

static void G_CoopSurfacesApply( gentity_t *ent, const coopEntExtra_t *ex ) {
	if ( !G_CoopSurfaceModel( ent ) ) {
		return;
	}
	CGhoul2Info *g2 = &ent->ghoul2[ent->playerModel];
	for ( int i = 0; i < ex->surfCount && i < COOP_MAX_SURFACES; i++ ) {
		const int packed = ex->surfaces[i];
		if ( !CoopSurf_Valid( packed ) ) {
			continue;
		}
		const int surf = CoopSurf_Surface( packed ), flags = CoopSurf_Flags( packed );
		qboolean same = qfalse;
		for ( size_t j = 0; j < g2->mSlist.size(); j++ ) {
			if ( g2->mSlist[j].surface == surf ) {
				same = (qboolean)( ( g2->mSlist[j].offFlags & COOPSURF_FLAGS_MASK ) == flags );
				break;
			}
		}
		if ( !same ) {
			const char *name = gi.G2API_GetSurfaceName( g2, surf );
			if ( name && name[0] ) {
				gi.G2API_SetSurfaceOnOff( g2, name, flags );
			}
		}
	}
}

void G_Coop_GetEntityExtra( int entNum, coopEntExtra_t *out ) {
	memset( out, 0, sizeof( *out ) );
	out->ownerNum = ENTITYNUM_NONE;
	out->enemyNum = ENTITYNUM_NONE;
	out->lookTarget = ENTITYNUM_NONE;
	out->lookMode = LM_ENT;
	if ( entNum < 0 || entNum >= MAX_GENTITIES ) {
		return;
	}
	const gentity_t *ent = &g_entities[entNum];
	if ( !ent->inuse ) {
		return;
	}
	out->inuse = 1;
	Q_strncpyz( out->classname, ent->classname ? ent->classname : "", sizeof( out->classname ) );
	if ( ent->client && ent->NPC_type ) {
		Q_strncpyz( out->npcType, ent->NPC_type, sizeof( out->npcType ) );
	}
	out->spawnflags = ent->spawnflags;
	out->health = ent->health;
	out->maxHealth = ent->max_health;
	if ( ent->owner && ent->owner->inuse ) {
		out->ownerNum = ent->owner->s.number;
	}
	if ( ent->enemy && ent->enemy->inuse ) {
		out->enemyNum = ent->enemy->s.number;
	}
	out->flags = ent->flags;
	out->svFlags = ent->svFlags;
	out->contents = ent->contents;
	out->hasClient = ent->client ? 1 : 0;
	if ( ent->client ) {
		out->lookTarget = ent->client->renderInfo.lookTarget;
		out->lookMode = ent->client->renderInfo.lookMode;
		G_CoopSurfacesOut( ent, out );
	}
	out->linked = ent->linked ? 1 : 0;
	VectorCopy( ent->mins, out->mins );
	VectorCopy( ent->maxs, out->maxs );
	out->areaPortalOpen = G_CoopPortalCount( entNum );
	out->triggerEnabled = ( ent->svFlags & SVF_INACTIVE ) ? 0 : 1;
	out->buttons = ent->client ? ent->client->usercmd.buttons : 0;
	if ( entNum == 0 ) {
		// a tap of use lasts one frame here, and the partner applies only its newest snapshot: the press
		// would often never reach the partner's triggers (switches with USE_BUTTON). Report it a while longer.
		static int lastUse;
		const int view = ent->client ? ent->client->ps.viewEntity : 0;
		if ( view > 0 && view < ENTITYNUM_WORLD && g_entities[view].NPC ) {
			// driving an NPC (a droid): the buttons are its, our body presses nothing (SP clears the body's usercmd,
			// ClientThink), so the droid's use does not set off a switch our body stands in on the partner's machine,
			// not even held over after a jump out
			out->buttons = 0;
			lastUse = 0;
		} else if ( out->buttons & BUTTON_USE ) {
			lastUse = level.time;
		} else if ( lastUse && level.time - lastUse < COOP_USE_HOLD_MS && level.time >= lastUse ) {
			out->buttons |= BUTTON_USE;
		}
	}
	out->itemTaken = G_CoopItemTakenBits( entNum );
	if ( ent->client && ent->client->ps.saberInFlight && ent->client->ps.saberEntityNum > 0
		&& ent->client->ps.saberEntityNum < ENTITYNUM_WORLD && g_entities[ent->client->ps.saberEntityNum].inuse ) {
		const gentity_t *saber = &g_entities[ent->client->ps.saberEntityNum];
		out->saberInFlight = 1;
		VectorCopy( saber->currentOrigin, out->saberOrigin );
		VectorCopy( saber->currentAngles, out->saberAngles );
	}
	if ( ent->s.eType == ET_MOVER && ent->s.loopSound > 0 ) {
		Q_strncpyz( out->loopSound, gi.Coop_SoundName( ent->s.loopSound ), sizeof( out->loopSound ) );
	}
	if ( G_CoopEvent( &ent->s ) == EV_BMODEL_SOUND && ent->s.eventParm > 0 ) {
		Q_strncpyz( out->eventSound, gi.Coop_SoundName( ent->s.eventParm ), sizeof( out->eventSound ) );
	}
	if ( G_CoopFxEnt( ent ) ) {
		out->fx = 1;
		out->altFire = ent->alt_fire ? 1 : 0;
		VectorCopy( ent->pos1, out->fxPos1 );
		VectorCopy( ent->pos3, out->fxPos3 );
		VectorCopy( ent->pos4, out->fxPos4 );
	}
	if ( !ent->client && ent->s.weapon == WP_TRIP_MINE ) {
		VectorCopy( ent->pos4, out->beamEnd );
	}
}

static gentity_t *G_CoopEntityPtr( int num ) {
	return ( num >= 0 && num < ENTITYNUM_NONE && g_entities[num].inuse ) ? &g_entities[num] : NULL;
}

static qboolean G_CoopReplicaMismatch( const gentity_t *ent, const coopEntExtra_t *ex ) {
	if ( Q_stricmpn( ent->classname ? ent->classname : "", ex->classname, sizeof( ex->classname ) - 1 ) ) {
		return qtrue;
	}
	if ( ( ent->client != NULL ) != ( ex->hasClient != 0 ) ) {
		return qtrue;
	}
	if ( ex->npcType[0] && Q_stricmpn( ent->NPC_type ? ent->NPC_type : "", ex->npcType, sizeof( ex->npcType ) - 1 ) ) {
		return qtrue;
	}
	return qfalse;
}

extern vec3_t	playerMins, playerMaxs;

// Entity 1: the partner's player (design 2). A client like ours, built from the partner's NPC type
// ("kyle", M8: "jan" / "luke") for model, animations and sounds; no ucmds, no think: every snapshot
// places it. NPC_ParseParms works without ent->NPC, so the puppet is no NPC for the AI.
static gentity_t *G_CoopSpawnPuppet( const coopEntExtra_t *ex ) {
	gentity_t *ent = &g_entities[1];
	G_InitGentity( ent );
	ent->client = &level.clients[1];
	memset( ent->client, 0, sizeof( *ent->client ) );
	ent->client->ps.clientNum = 1;
	ent->s.eType = ET_PLAYER;
	ent->classname = "player";
	const char *type = ex->npcType[0] ? ex->npcType : "kyle";
	ent->NPC_type = G_NewString( type );
	ent->weaponModel = -1;
	ent->playerModel = -1;
	if ( !NPC_ParseParms( ent->NPC_type, ent ) ) {
		gi.Printf( "COOP: cannot build the partner as %s\n", type );
		G_FreeEntity( ent );
		return NULL;
	}
	ent->targetname = ent->script_targetname = NULL;	// scripts name Kyle, not the partner (M8 names it)
	ent->client->playerTeam = TEAM_PLAYER;
	ent->client->enemyTeam = TEAM_ENEMY;
	ent->takedamage = qtrue;
	ent->flags &= ~FL_NOTARGET;
	ent->svFlags &= ~SVF_NPC;
	VectorCopy( playerMins, ent->mins );
	VectorCopy( playerMaxs, ent->maxs );
	ent->client->crouchheight = CROUCH_MAXS_2;
	ent->client->standheight = DEFAULT_MAXS_2;
	ent->client->renderInfo.lookTarget = ENTITYNUM_NONE;
	Q_strncpyz( ent->client->clientInfo.name, "partner", sizeof( ent->client->clientInfo.name ) );
	gi.Printf( "COOP: partner puppet ready (%s)\n", type );
	return ent;
}

// the partner's thrown saber (design 16): a local saber entity the puppet owns, placed every snapshot;
// it touches nothing here, the thrower's machine decides what it hits
static void G_CoopPuppetSaber( gentity_t *ent, const coopEntExtra_t *ex ) {
	gclient_t *cl = ent->client;
	if ( !cl ) {
		return;
	}
	const int n = cl->ps.saberEntityNum;
	gentity_t *saber = ( n > 0 && n < ENTITYNUM_WORLD && g_entities[n].inuse && g_entities[n].owner == ent ) ? &g_entities[n] : NULL;
	if ( !ex->saberInFlight ) {
		cl->ps.saberInFlight = qfalse;
		if ( saber && saber->linked ) {
			gi.unlinkentity( saber );
		}
		return;
	}
	if ( !saber && !G_CoopFreeSlots( 1 ) ) {
		static int logged;		// G_Spawn would stop the game: no thrown blade drawn here this time
		if ( logged++ < 5 ) {
			gi.Printf( "COOP: the partner's thrown saber not shown, no free entity\n" );
		}
		return;
	}
	if ( !saber ) {
		saber = G_Spawn();
		saber->classname = "lightsaber";
		saber->s.eType = ET_GENERAL;
		saber->svFlags = SVF_USE_CURRENT_ORIGIN;
		saber->s.weapon = WP_SABER;
		saber->owner = ent;
		saber->s.otherEntityNum = ent->s.number;
		VectorSet( saber->mins, -3.0f, -3.0f, -3.0f );
		VectorSet( saber->maxs, 3.0f, 3.0f, 3.0f );
		saber->s.modelindex = WP_SetSaberModel( cl, cl->NPC_class );
		gi.G2API_InitGhoul2Model( saber->ghoul2, cl->ps.saberModel, saber->s.modelindex, NULL_HANDLE, NULL_HANDLE, 0, 0 );
		gi.G2API_AddBolt( &saber->ghoul2[0], "*flash" );
		cl->ps.saberEntityNum = saber->s.number;
	}
	saber->contents = 0;
	saber->s.eFlags &= ~EF_NODRAW;
	saber->svFlags &= ~SVF_NOCLIENT;
	G_SetOrigin( saber, ex->saberOrigin );
	G_SetAngles( saber, ex->saberAngles );
	gi.linkentity( saber );
}

// cgame draws the puppet from the newest state the partner sent (code/coop/coop_puppet.h), not from the lerp
// between two snapshots of our own server, which put the body ~115 ms behind the partner and its animations
static coopPuppetState_t	g_coopPuppetDraw;
static int					g_coopPuppetDrawSeq;		// a new state
static int					g_coopPuppetDrawLife;		// a new puppet: nothing to blend from
static qboolean				g_coopPuppetDrawValid;

extern int CG_CoopPuppetClock( void );

static void G_CoopPuppetStoreDraw( const gentity_t *ent, qboolean fresh ) {
	const playerState_t *ps = &ent->client->ps;
	coopPuppetState_t *s = &g_coopPuppetDraw;
	if ( fresh || !g_coopPuppetDrawValid ) {
		g_coopPuppetDrawLife++;
	}
	VectorCopy( ps->origin, s->origin );
	VectorCopy( ps->velocity, s->velocity );
	VectorCopy( ps->viewangles, s->angles );	// a player is drawn with its view angles (as our own: cg_ents.cpp)
	// on a lift the lift carries the partner (its velocity does not have the lift's), and the lift moves here
	// too: extrapolating would only fight it. Dead or frozen, the velocity means nothing.
	const int ground = ps->groundEntityNum;
	s->noExtrap = ( ground >= 0 && ground < ENTITYNUM_WORLD && g_entities[ground].inuse && g_entities[ground].s.eType == ET_MOVER )
		|| ps->pm_type != PM_NORMAL || ent->health <= 0;
	s->gravity = ground == ENTITYNUM_NONE ? (float)ps->gravity : 0.0f;
	s->teleportBit = ( ent->s.eFlags & EF_TELEPORT_BIT ) ? 1 : 0;
	s->time = CG_CoopPuppetClock();		// cgame's game time: a slow-mo slows it with the velocity
	g_coopPuppetDrawSeq++;
	g_coopPuppetDrawValid = qtrue;
}

const coopPuppetState_t *G_CoopPuppetDrawState( int *seq, int *life ) {
	*seq = g_coopPuppetDrawSeq;
	*life = g_coopPuppetDrawLife;
	return ( g_coopMode != COOP_MODE_SOLO && g_coopPuppetDrawValid && g_entities[1].inuse && g_entities[1].client ) ? &g_coopPuppetDraw : NULL;
}

static void G_CoopFreePuppetSaber( gentity_t *ent ) {
	if ( !ent->client ) {
		return;
	}
	const int n = ent->client->ps.saberEntityNum;
	if ( n > 0 && n < ENTITYNUM_WORLD && g_entities[n].inuse && g_entities[n].owner == ent ) {
		G_FreeEntity( &g_entities[n] );
	}
}

static gentity_t *G_CoopSpawnReplica( int num, const coopEntExtra_t *ex ) {
	if ( num == 1 ) {
		return G_CoopSpawnPuppet( ex );
	}
	gentity_t *ent = G_SpawnAtNum( num );
	if ( !ent ) {
		return NULL;
	}
	ent->classname = G_NewString( ex->classname );
	if ( !ex->hasClient ) {
		if ( !Q_stricmp( ex->classname, "func_usable" ) ) {
			// a panel the host switched off (hidden: freed here) and on again: without its use function TryUse
			// finds nothing to press (ValidUseTarget) and the press never reaches the host (G_CoopForwardUse).
			// kejim_base's poot1, which the mouse droid presses to open mouse_door for 6 s, comes back like that.
			ent->e_UseFunc = useF_func_usable_use;
		}
		return ent;
	}
	// an NPC: built like NPC_Spawn_Go does (NPC_spawn.cpp:1191-1266), without spawner, AI or scripts
	ent->client = (gclient_t *)G_Alloc( sizeof( gclient_t ) );
	ent->NPC = New_NPC_t();
	if ( !ent->client || !ent->NPC ) {
		G_FreeEntity( ent );
		return NULL;
	}
	memset( ent->client, 0, sizeof( *ent->client ) );
	ent->NPC_type = G_NewString( ex->npcType[0] ? ex->npcType : "stormtrooper" );
	ent->svFlags |= SVF_NPC;
	ent->s.eType = ET_PLAYER;
	if ( !NPC_ParseParms( ent->NPC_type, ent ) ) {
		gi.Printf( "COOP: cannot build NPC %s for entity %d\n", ent->NPC_type, num );
		G_FreeEntity( ent );
		return NULL;
	}
	ent->clipmask = MASK_NPCSOLID;	// as NPC_Begin: needed once this NPC runs here (design 6 migration)
	ent->mass = 10;
	ent->client->standheight = DEFAULT_MAXS_2;
	ent->client->crouchheight = CROUCH_MAXS_2;
	gi.Printf( "COOP: replica npc %d (%s)\n", num, ent->NPC_type );
	return ent;
}

// what a replica's animations were in the snapshot before this one (G_CoopReplicaAnims)
typedef struct {
	int		legs, torso;			// -1: no animation yet, set it
	int		legsTimer, torsoTimer;
	int		commandTime;			// the owner's clock then
} coopOldAnims_t;

// replay an animation from its start. NPC_SetAnim zeroes its timer first, and a zeroed timer completes a script's
// wait on the animation (PM_SetLegsAnimTimer: TID_ANIM_*). The owner's script waits there, not ours, and the
// animation did not end: an NPC replica that kept a task from when it ran here (a migration) keeps it. The tasks
// are taken off while it is replayed (restoring them after would be too late: the task manager was told).
static void G_CoopReplayAnim( gentity_t *ent, int parts, int anim ) {
	const int upper = ent->taskID[TID_ANIM_UPPER], lower = ent->taskID[TID_ANIM_LOWER], both = ent->taskID[TID_ANIM_BOTH];
	Q3_TaskIDClear( &ent->taskID[TID_ANIM_UPPER] );
	Q3_TaskIDClear( &ent->taskID[TID_ANIM_LOWER] );
	Q3_TaskIDClear( &ent->taskID[TID_ANIM_BOTH] );
	NPC_SetAnim( ent, parts, anim, SETANIM_FLAG_OVERRIDE | SETANIM_FLAG_RESTART );
	ent->taskID[TID_ANIM_UPPER] = upper;
	ent->taskID[TID_ANIM_LOWER] = lower;
	ent->taskID[TID_ANIM_BOTH] = both;
}

// Ghoul2 animations are set by the game (PM_SetAnimFinal), not by copying numbers: restart what changed.
// The same animation again (a second swing just like the first, a shot after a shot) has the same number: only
// its timer, which went up on the owner's machine, tells. Then it is played again from its start here too.
static void G_CoopReplicaAnims( gentity_t *ent, const coopOldAnims_t *old ) {
	playerState_t *ps = &ent->client->ps;
	const int legs = ps->legsAnim, torso = ps->torsoAnim;
	const int legsTimer = ps->legsAnimTimer, torsoTimer = ps->torsoAnimTimer;
	const int elapsed = old->legs >= 0 ? ps->commandTime - old->commandTime : -1;
	if ( legs != old->legs ) {
		ps->legsAnim = old->legs;
		ps->legsAnimTimer = 0;
		NPC_SetAnim( ent, SETANIM_LEGS, legs, SETANIM_FLAG_OVERRIDE );
	} else if ( CoopAnim_Restarted( old->legs, legs, old->legsTimer, legsTimer, elapsed ) ) {
		G_CoopReplayAnim( ent, SETANIM_LEGS, legs );
	}
	if ( torso != old->torso ) {
		ps->torsoAnim = old->torso;
		ps->torsoAnimTimer = 0;
		NPC_SetAnim( ent, SETANIM_TORSO, torso, SETANIM_FLAG_OVERRIDE );
	} else if ( CoopAnim_Restarted( old->torso, torso, old->torsoTimer, torsoTimer, elapsed ) ) {
		G_CoopReplayAnim( ent, SETANIM_TORSO, torso );
	}
	ps->legsAnim = legs;		// the host's values win over what NPC_SetAnim computed
	ps->torsoAnim = torso;
	ps->legsAnimTimer = legsTimer;
	ps->torsoAnimTimer = torsoTimer;
}

// the weapon in the hand is a Ghoul2 model bolted to the NPC (NPC_combat.cpp:820-838)
static void G_CoopReplicaWeaponModel( gentity_t *ent, int oldWeapon ) {
	const int weapon = ent->client->ps.weapon;
	if ( weapon == oldWeapon ) {
		return;
	}
	if ( ent->weaponModel >= 0 && ent->weaponModel != ent->playerModel ) {
		gi.G2API_RemoveGhoul2Model( ent->ghoul2, ent->weaponModel );
	}
	ent->weaponModel = -1;
	if ( weapon <= WP_NONE || weapon >= WP_NUM_WEAPONS || ent->playerModel < 0 ) {
		return;
	}
	if ( weapon == WP_SABER ) {
		if ( !ent->client->ps.saberModel ) {
			WP_SetSaberModel( ent->client, ent->client->NPC_class );
		}
		G_CreateG2AttachedWeaponModel( ent, ent->client->ps.saberModel );
	} else if ( weaponData[weapon].weaponMdl[0] ) {
		G_CreateG2AttachedWeaponModel( ent, weaponData[weapon].weaponMdl );
	}
}

static qboolean G_CoopSameMove( const trajectory_t *a, const trajectory_t *b ) {
	return (qboolean)( a->trType == b->trType && a->trDuration == b->trDuration
		&& VectorCompare( a->trBase, b->trBase ) && VectorCompare( a->trDelta, b->trDelta ) );
}

// a mover runs its moves here by itself (design 4): the host's trajectory counts only when a new move starts.
// The same move with a shifted start (the host's mover was blocked a moment) or the host arriving a little
// earlier than our clock would only jerk ours. While the host's is blocked (hostBlocked: EF_BLOCKED_MOVER), or once
// its start moved on further than a moment, ours takes the host's start (code/coop/coop_mover.h).
static qboolean G_CoopKeepLocalMove( const trajectory_t *local, const trajectory_t *host, int hostBlocked,
	int localBlocked ) {
	coopMoverFollowIn_t in;
	in.sameMove = G_CoopSameMove( local, host );
	in.shiftMs = host->trTime - local->trTime;
	in.hostMoving = host->trType != TR_STATIONARY;
	in.hostBlocked = hostBlocked;
	in.localBlocked = localBlocked;
	in.endsAtHostRest = 0;
	if ( host->trType == TR_STATIONARY && ( local->trType == TR_LINEAR_STOP || local->trType == TR_NONLINEAR_STOP ) ) {
		vec3_t end;
		EvaluateTrajectory( local, local->trTime + local->trDuration, end );
		in.endsAtHostRest = Distance( end, host->trBase ) < 1.0f;
	}
	return (qboolean)( CoopMover_Follow( &in ) == COOP_MOVER_KEEP_LOCAL );
}

// Map entities that only tidy up after the load: info_null frees itself (g_misc.cpp), a targeted ref_tag
// adds its tag (TAG_Add) and frees itself (ref_link). The guest runs no think of a host entity, so these
// stayed here (unlinked: the snapshot sweep keeps them), aliased the slots the host reuses ("entity N mismatch
// (ref_tag -> ammo_blaster)", G_CoopEntityPtr) and the guest lacked the tags. Run those two thinks here too,
// when due, or now (soon): when the host already sent something else in the slot. No other think
// (FinishSpawningItem would give the host's map items a touch here).
static qboolean G_CoopRunLoadThink( gentity_t *ent, qboolean soon ) {
	if ( g_coopMode != COOP_MODE_GUEST || !ent->inuse || ent->nextthink <= 0 || G_CoopOwnsEnt( ent ) ) {
		return qfalse;
	}
	if ( ent->e_ThinkFunc != thinkF_ref_link
		&& !( ent->e_ThinkFunc == thinkF_G_FreeEntity && ent->classname && !Q_stricmp( ent->classname, "info_null" ) ) ) {
		return qfalse;
	}
	if ( !soon && ent->nextthink > level.time ) {
		return qfalse;
	}
	ent->nextthink = 0;
	GEntity_ThinkFunc( ent );
	return qtrue;
}

// a Ghoul2 handle that is not valid but not 0 either (its array slot was freed and may belong to another entity by
// now): G2API_InitGhoul2Model would add our model to that array ("Ghoul2 model was reloaded and has changed").
// CGhoul2Info_v is only its handle (mItem, private): read it, and zero it without freeing.
static void G_CoopDropStaleGhoul2( gentity_t *ent ) {
	static_assert( sizeof( CGhoul2Info_v ) == sizeof( int ), "CGhoul2Info_v is its handle" );
	int handle;
	memcpy( &handle, &ent->ghoul2, sizeof( handle ) );
	if ( !handle || ent->ghoul2.IsValid() ) {
		return;
	}
	static int lastLog = -100000;
	if ( level.time - lastLog >= 10000 || level.time < lastLog ) {
		lastLog = level.time;
		gi.Printf( "COOP: entity %d (%s) had a stale Ghoul2 handle %d, dropped\n", ent->s.number,
			ent->classname ? ent->classname : "", handle );
	}
	ent->ghoul2.kill();
}

void G_Coop_ApplyEntity( int entNum, const entityState_t *es, const playerState_t *ps, const coopEntExtra_t *ex ) {
	if ( g_coopMode == COOP_MODE_SOLO || entNum < 1 || entNum >= ENTITYNUM_MAX_NORMAL ) {
		return;		// entity 0 is always our own player
	}
	gentity_t *ent = &g_entities[entNum];
	if ( entNum >= MAX_CLIENTS && ent->inuse && G_CoopOwnsEnt( ent ) && ent->client ) {
		return;		// an NPC we run (migrated, design 9): the partner's frames from before the transfer are stale
	}
	qboolean tookOver = qfalse;
	if ( entNum >= MAX_CLIENTS && ent->inuse && G_CoopOwnsEnt( ent ) ) {
		// the guest allocates its own entities top-down (code/coop/coop_entnum.h); when the map is nearly
		// full both can reach the same slot. The host's entity wins, the guest's local one goes.
		if ( g_coopMode == COOP_MODE_HOST ) {
			return;
		}
		gi.Printf( "COOP: entity %d taken over by the host (%s -> %s)\n", entNum, ent->classname, ex->classname );
		G_CoopNpcLocalLost( ent );	// an NPC's goal entity or saber: the NPC lets go of it
		G_CoopDropMove( ent );		// our copy of a paired dropped weapon: to another slot
		G_FreeEntity( ent );
		tookOver = qtrue;
	}
	if ( entNum < MAX_CLIENTS && ent->inuse && ex->npcType[0] && Q_stricmp( ent->NPC_type ? ent->NPC_type : "", ex->npcType ) ) {
		gi.Printf( "COOP: partner changed to %s\n", ex->npcType );		// M8: Jan <-> Luke
		G_FreeEntity( ent );
	}
	G_CoopRunLoadThink( ent, qtrue );	// the host freed it and reused the slot before its think was due here
	if ( ent->inuse && G_CoopReplicaMismatch( ent, ex ) ) {
		gi.Printf( "COOP: entity %d mismatch (%s -> %s)\n", entNum, ent->classname, ex->classname );
		G_CoopNpcFreed( ent );
		G_FreeEntity( ent );
	}
	qboolean fresh = qfalse;
	if ( !ent->inuse ) {
		ent = G_CoopSpawnReplica( entNum, ex );
		if ( !ent ) {
			return;
		}
		fresh = qtrue;
	}
	const int oldWeapon = ( ent->client && !fresh ) ? ent->client->ps.weapon : WP_NONE;
	coopOldAnims_t oldAnims = { -1, -1, 0, 0, 0 };
	if ( ent->client && !fresh ) {
		const playerState_t *was = &ent->client->ps;
		oldAnims.legs = was->legsAnim;
		oldAnims.torso = was->torsoAnim;
		oldAnims.legsTimer = was->legsAnimTimer;
		oldAnims.torsoTimer = was->torsoAnimTimer;
		oldAnims.commandTime = was->commandTime;
	}
	const trajectory_t localPos = ent->s.pos, localApos = ent->s.apos;
	const int localBlocked = ( ent->s.eFlags & EF_BLOCKED_MOVER ) ? 1 : 0;
	ent->s = *es;
	ent->s.number = entNum;
	if ( es->eType == ET_ITEM && !ent->item && es->modelindex > 0 && es->modelindex < bg_numItems ) {
		// an item the partner spawned while playing (a drop, a breakable's goodies) is a bare replica here:
		// modelindex is its item number (LaunchItem, G_SpawnItem). The item's rules (a security key is not
		// pushed or crushed, NPCs see it is a weapon) need it; Touch_Item still refuses items we do not own.
		ent->item = &bg_itemlist[es->modelindex];
	}
	// the sender swaps 0 <-> 1 in every entity number field, also where 0 is no entity: an effect attached
	// to nothing would follow the partner's player, a speaker without "random" would play all the time
	const int event = G_CoopEvent( es );
	if ( event == EV_PLAY_EFFECT && ent->s.otherEntityNum == 1 ) {
		ent->s.otherEntityNum = 0;
	}
	// the sender's sound handles mean other sounds here (a door's loop played a monster's streamed MP3,
	// which S_AddLoopSounds refuses with ERR_DROP): our handle of the same name
	if ( es->eType == ET_MOVER && es->loopSound > 0 ) {
		ent->s.loopSound = cgi_S_RegisterSound( ex->loopSound );
	}
	if ( event == EV_BMODEL_SOUND && es->eventParm > 0 ) {
		ent->s.eventParm = cgi_S_RegisterSound( ex->eventSound );
	}
	if ( es->eType == ET_SPEAKER && ( es->clientNum == 0 || es->clientNum == 1 ) ) {
		ent->s.clientNum = 1 - es->clientNum;	// random * 10, no entity
	}
	if ( !ent->client && !ent->bmodel && es->solid == SOLID_BMODEL && es->modelindex > 0 ) {
		// a map brush entity we freed while the host hid it, rebuilt from its classname: without its inline
		// model cgame draws model_draw[modelindex] (nothing or a wrong model) and linking makes it a box
		gi.SetBrushModel( ent, va( "*%d", es->modelindex ) );
	}
	if ( !fresh && es->eType == ET_MOVER ) {
		// a host mover at rest somewhere else than ours (its move ended before we joined, a script placed it):
		// G_CoopRunReplicaMover only replays moves, so put ours there, as G_SetOrigin does on the host
		const int hostBlocked = ( es->eFlags & EF_BLOCKED_MOVER ) ? 1 : 0;
		if ( G_CoopKeepLocalMove( &localPos, &es->pos, hostBlocked, localBlocked ) ) {
			ent->s.pos = localPos;
		} else if ( es->pos.trType == TR_STATIONARY ) {
			VectorCopy( es->pos.trBase, ent->currentOrigin );
		}
		if ( G_CoopKeepLocalMove( &localApos, &es->apos, hostBlocked, localBlocked ) ) {
			ent->s.apos = localApos;
		} else if ( es->apos.trType == TR_STATIONARY ) {
			VectorCopy( es->apos.trBase, ent->currentAngles );
		}
	}
	if ( ent->client && ps ) {
		char *saberModel = ent->client->ps.saberModel;	// a pointer into this machine's memory (plan-M3 R1)
		const int saberEntityNum = ent->client->ps.saberEntityNum;	// the puppet's saber entity is ours
		if ( entNum == 1 ) {
			// the AI's stealth check counts turning from lastAngles, which only ClientThink sets: from the
			// previous snapshot's view, not from 0 0 0 (the puppet's yaw itself would count as turning)
			VectorCopy( fresh ? ps->viewangles : ent->client->ps.viewangles, ent->lastAngles );
		}
		ent->client->ps = *ps;
		ent->client->ps.saberModel = saberModel;
		if ( entNum == 1 ) {
			ent->client->ps.saberEntityNum = saberEntityNum;
			ent->client->usercmd.upmove = ( ps->pm_flags & PMF_DUCKED ) ? -127 : 0;	// the AI sees crouching here
		}
		ent->client->usercmd.buttons = ex->buttons;
	}
	ent->spawnflags = ex->spawnflags;
	G_CoopItemSetTakenBits( entNum, ex->itemTaken );
	ent->health = ex->health;
	if ( ent->client && entNum >= MAX_CLIENTS ) {
		// shots and blows hit a living partner NPC here (G_MissileImpacted & co. test takedamage); the hit goes
		// to its owner, whose G_Damage decides (invincible, undying...)
		ent->takedamage = (qboolean)( ent->health > 0 );
		if ( ent->health <= 0 ) {
			G_CoopNpcFreed( ent );	// dead: our goal entity goes, as SP's death code frees the owner's
		}
	}
	ent->max_health = ex->maxHealth;
	ent->flags = ex->flags;
	ent->svFlags = ex->svFlags;
	ent->contents = ex->contents;
	VectorCopy( ex->mins, ent->mins );
	VectorCopy( ex->maxs, ent->maxs );
	ent->owner = G_CoopEntityPtr( ex->ownerNum );
	ent->enemy = G_CoopEntityPtr( ex->enemyNum );
	if ( ent->client && entNum >= MAX_CLIENTS ) {
		G_CoopSurfacesApply( ent, ex );
		// where the owner's NPC looks (a cutscene's speakers at each other). The puppet keeps none: a player's head
		// follows its view. Unset, lookTarget is 0, our player: every NPC turned its head to us (issue #12)
		renderInfo_t *ri = &ent->client->renderInfo;
		if ( ex->lookMode == LM_INTEREST && ex->lookTarget >= 0 && ex->lookTarget < MAX_INTEREST_POINTS ) {
			ri->lookMode = LM_INTEREST;
			ri->lookTarget = ex->lookTarget;
		} else {
			ri->lookMode = LM_ENT;
			ri->lookTarget = ( ex->lookMode == LM_ENT && ex->lookTarget >= 0 && ex->lookTarget < ENTITYNUM_WORLD ) ? ex->lookTarget : ENTITYNUM_NONE;
		}
	}
	if ( ent->client ) {
		VectorCopy( ent->client->ps.origin, ent->currentOrigin );
		VectorCopy( ent->s.apos.trBase, ent->currentAngles );
	} else if ( ent->s.eType != ET_MOVER || fresh ) {
		EvaluateTrajectory( &ent->s.pos, level.time, ent->currentOrigin );
		EvaluateTrajectory( &ent->s.apos, level.time, ent->currentAngles );
	}
	if ( ex->fx && !ent->client && G_CoopFxVec( ex->fxPos1 ) && G_CoopFxVec( ex->fxPos3 ) && G_CoopFxVec( ex->fxPos4 ) ) {
		ent->alt_fire = (qboolean)( ex->altFire != 0 );
		VectorCopy( ex->fxPos1, ent->pos1 );
		VectorCopy( ex->fxPos3, ent->pos3 );
		VectorCopy( ex->fxPos4, ent->pos4 );
	}
	// the effect's axis: cgame takes it from the game-only pos3/pos4 (cg_event.cpp EV_PLAY_EFFECT)
	if ( !ent->client && ent->classname && !Q_stricmp( ent->classname, "fx_runner" ) ) {
		vec3_t temp;	// as fx_runner_think
		AngleVectors( ent->currentAngles, ent->pos3, NULL, NULL );
		MakeNormalVectors( ent->pos3, ent->pos4, temp );
	} else if ( es->eType == ET_EVENTS + EV_PLAY_EFFECT && VectorLengthSquared( ent->pos3 ) == 0 ) {
		vec3_t temp;	// G_PlayEffect's direction is not in entityState_t: up
		VectorSet( ent->pos3, 0, 0, 1 );
		MakeNormalVectors( ent->pos3, ent->pos4, temp );
	}
	// a severed limb keeps its body's s.weapon (G_Dismember): not a mine or a det pack
	const qboolean placedExplosive = (qboolean)( !ent->client && ( es->weapon == WP_TRIP_MINE || es->weapon == WP_DET_PACK )
		&& !( ent->classname && !Q_stricmp( ent->classname, "limb" ) ) );
	if ( placedExplosive && es->weapon == WP_TRIP_MINE ) {
		// a laser trip mine: cgame draws its beam to the game-only pos4, which only the owner's laserTrapThink
		// traces (here it stayed 0 0 0: the beam went to the world's origin, through walls)
		VectorCopy( ex->beamEnd, ent->pos4 );
	}
	if ( placedExplosive && !ent->ghoul2.IsValid() ) {
		// a placed trip mine or det pack is only a Ghoul2 model (CreateLaserTrap, WP_DropDetPack: no modelindex),
		// else CG_General draws nothing of it here
		G_CoopDropStaleGhoul2( ent );
		gi.G2API_InitGhoul2Model( ent->ghoul2, weaponData[es->weapon].missileMdl, 0, NULL_HANDLE, NULL_HANDLE, 0, 0 );
	}
	if ( !ent->client && es->eType == ET_GENERAL && es->weapon == WP_TURRET && es->modelindex > 0 && es->modelindex < MAX_MODELS
		&& !ent->ghoul2.IsValid() ) {
		// a sentry the partner placed (place_portable_assault_sentry: SP_PAS) or a turret whose map copy we lack is only a
		// Ghoul2 model named by its modelindex (CG_General draws a .glm through Ghoul2 only: the bare replica was invisible)
		char model[MAX_QPATH];
		gi.GetConfigstring( CS_MODELS + es->modelindex, model, sizeof( model ) );
		const int len = (int)strlen( model );
		if ( len > 4 && !Q_stricmp( model + len - 4, ".glm" ) ) {
			G_CoopDropStaleGhoul2( ent );
			ent->playerModel = gi.G2API_InitGhoul2Model( ent->ghoul2, model, es->modelindex, NULL_HANDLE, NULL_HANDLE, 0, 0 );
		}
	}
	if ( ex->linked ) {
		gi.linkentity( ent );
	} else if ( ent->linked ) {
		gi.unlinkentity( ent );
	}
	if ( ent->linked ) {
		G_CoopSetPortalCount( ent, ex->areaPortalOpen );	// after linking: the engine needs the entity's areas
	}
	if ( ent->client ) {
		G_CoopReplicaAnims( ent, &oldAnims );
		G_CoopReplicaWeaponModel( ent, oldWeapon );
	}
	if ( entNum == 1 ) {
		G_CoopPuppetSaber( ent, ex );
		if ( ent->client && ps ) {
			G_CoopPuppetStoreDraw( ent, fresh );
		}
	}
	if ( tookOver ) {
		G_CoopNpcRepair();	// the host's entity holds the slot now: new goals go elsewhere
	}
}

void G_Coop_FreeEntity( int entNum ) {
	if ( g_coopMode == COOP_MODE_SOLO || entNum < 1 || entNum >= ENTITYNUM_MAX_NORMAL ) {
		return;
	}
	gentity_t *ent = &g_entities[entNum];
	if ( ent->inuse && !G_CoopOwnsEnt( ent ) ) {
		if ( entNum == 1 ) {
			gi.Printf( "COOP: partner puppet removed\n" );
			g_coopPuppetDrawValid = qfalse;
			G_CoopFreePuppetSaber( ent );
		} else if ( G_CoopNpcKeep( ent ) || G_CoopClaimKeep( ent ) ) {
			return;
		}
		G_CoopNpcFreed( ent );	// the goal entity we made while we ran this NPC
		G_FreeEntity( ent );
	}
}

void G_CoopRunReplica( gentity_t *ent ) {
	if ( G_CoopRunLoadThink( ent, qfalse ) ) {
		return;		// freed
	}
	if ( ent->client ) {
		G_CoopRunPuppet( ent );	// NPCs: every snapshot places them (ps.origin), nothing to integrate
		return;
	}
	if ( ent->s.eType == ET_MOVER ) {
		G_CoopRunReplicaMover( ent );
		return;
	}
	if ( !ent->linked || ( ent->s.pos.trType == TR_STATIONARY && ent->s.apos.trType == TR_STATIONARY ) ) {
		return;
	}
	// missiles, debris, dropped items: follow the trajectory, no collisions (the owner decides hits)
	EvaluateTrajectory( &ent->s.pos, level.time, ent->currentOrigin );
	EvaluateTrajectory( &ent->s.apos, level.time, ent->currentAngles );
	gi.linkentity( ent );
}
