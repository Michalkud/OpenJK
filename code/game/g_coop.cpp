// Coop (2 players) in the Jedi Academy game module: the prototype (M1) port of codeJK2/game/g_coop.cpp,
// g_coop_replica.cpp and the damage/use parts of g_coop_act.cpp. Left out for now: bots, guide line,
// revive/respawn, item rules, NPC hand-over, scripts across machines, cutscene skip, saves.
#include "g_local.h"
#include "b_local.h"
#include "g_functions.h"
#include "../cgame/cg_local.h"
#include "Q3_Interface.h"
#include "g_coop.h"
#include "g_coop_world.h"
#include "g_coop_vehicle.h"
#include "../coop/coop_entnum.h"
#include "../coop/coop_mover.h"
#include "../coop/coop_puppet.h"

static_assert( COOP_ENT_MAX_CLIENTS == MAX_CLIENTS, "coop_entnum.h mirrors MAX_CLIENTS" );
static_assert( COOP_ENT_MAX_NORMAL == ENTITYNUM_MAX_NORMAL, "coop_entnum.h mirrors ENTITYNUM_MAX_NORMAL" );

extern qboolean	spawning;	// g_spawn.cpp: map entities are being spawned
extern vec3_t	playerMins, playerMaxs;
extern cvar_t	*g_char_model;
extern void		G_SetG2PlayerModel( gentity_t * const ent, const char *modelName, const char *customSkin, const char *surfOff, const char *surfOn );
extern void		G_RemovePlayerModel( gentity_t *ent );
extern void		G_RemoveWeaponModels( gentity_t *ent );
extern void		G_AddWeaponModels( gentity_t *ent );
extern void		G_TouchTriggers( gentity_t *ent );
extern void		G_CoopRunReplicaMover( gentity_t *ent );	// g_mover.cpp

int				g_coopMode = COOP_MODE_SOLO;
static qboolean	g_coopSpawningReplica = qfalse;

static signed char	g_coopOwner[MAX_GENTITIES];
static int			g_coopPortal[MAX_GENTITIES];
static void			( *g_coopEngineAdjustAreaPortalState )( gentity_t *ent, qboolean open );

#define COOP_USE_HOLD_MS	300		// a tap of use is reported this long (G_Coop_GetEntityExtra)

// ---------------------------------------------------------------- ownership

void G_CoopInitGame( void ) {
	const cvar_t *role = gi.cvar( "coop_role", "0", CVAR_ROM );
	g_coopMode = ( role->integer == COOP_MODE_HOST || role->integer == COOP_MODE_GUEST ) ? role->integer : COOP_MODE_SOLO;
	g_coopSpawningReplica = qfalse;
	memset( g_coopOwner, COOP_MODE_HOST, sizeof( g_coopOwner ) );
	memset( g_coopPortal, 0, sizeof( g_coopPortal ) );
	g_coopOwner[0] = (signed char)( g_coopMode == COOP_MODE_GUEST ? COOP_MODE_GUEST : COOP_MODE_HOST );
	g_coopOwner[1] = (signed char)( g_coopMode == COOP_MODE_GUEST ? COOP_MODE_HOST : COOP_MODE_GUEST );
	if ( g_coopMode != COOP_MODE_SOLO ) {
		gi.Printf( "COOP: game mode %s (Jedi Academy prototype)\n", g_coopMode == COOP_MODE_HOST ? "host" : "guest" );
	}
}

void G_CoopSpawnRange( int *first, int *lastExclusive, qboolean *topDown ) {
	Coop_DynamicRange( g_coopMode, spawning ? 1 : 0, first, lastExclusive );
	*topDown = (qboolean)Coop_SpawnTopDown( g_coopMode, spawning ? 1 : 0 );
}

static qboolean G_CoopFreeSlots( int n ) {
	int first, last;
	qboolean topDown;
	G_CoopSpawnRange( &first, &last, &topDown );
	for ( int i = first; i < last && n > 0; i++ ) {
		if ( i >= globals.num_entities || !PInUse( i ) ) {
			n--;
		}
	}
	return (qboolean)( n <= 0 );
}

static int G_CoopPartnerMode( void ) {
	return g_coopMode == COOP_MODE_HOST ? COOP_MODE_GUEST : COOP_MODE_HOST;
}

static int G_CoopIndex( const gentity_t *ent ) {
	return (int)( ent - g_entities );
}

int G_CoopOwner( const gentity_t *ent ) {
	return g_coopOwner[G_CoopIndex( ent )];
}

void G_CoopSetOwner( gentity_t *ent, int owner ) {
	g_coopOwner[G_CoopIndex( ent )] = (signed char)owner;
}

qboolean G_CoopOwnsEnt( const gentity_t *ent ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return qtrue;
	}
	return (qboolean)( g_coopOwner[G_CoopIndex( ent )] == g_coopMode );
}

void G_CoopEntityInit( gentity_t *ent ) {
	const int n = G_CoopIndex( ent );
	g_coopPortal[n] = 0;
	G_CoopItemReset( n );
	G_CoopVehicleReset( n );
	if ( n < MAX_CLIENTS ) {
		return;	// set in G_CoopInitGame
	}
	// map entities spawn identically on both machines and belong to the host. Whatever a machine
	// allocates while playing (missiles, temp entities) is its own; replicas belong to the partner.
	if ( g_coopMode == COOP_MODE_SOLO || spawning ) {
		g_coopOwner[n] = COOP_MODE_HOST;
	} else if ( g_coopSpawningReplica ) {
		g_coopOwner[n] = (signed char)G_CoopPartnerMode();
	} else {
		g_coopOwner[n] = (signed char)g_coopMode;
	}
}

qboolean G_CoopIsPhysicalTrigger( const gentity_t *ent ) {
	const char *c = ent->classname;
	return (qboolean)( c && ( !Q_stricmp( c, "trigger_push" ) || !Q_stricmp( c, "trigger_teleport" ) || !Q_stricmp( c, "trigger_hurt" ) ) );
}

qboolean G_CoopRunsLocally( const gentity_t *ent ) {
	return (qboolean)( G_CoopOwnsEnt( ent ) || ( g_coopMode == COOP_MODE_GUEST && G_CoopIsPhysicalTrigger( ent ) ) );
}

qboolean G_CoopBlockTouch( const gentity_t *self ) {
	return (qboolean)( g_coopMode == COOP_MODE_GUEST && !G_CoopRunsLocally( self ) );
}

qboolean G_CoopBlockDamage( const gentity_t *targ ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && !G_CoopOwnsEnt( targ ) );
}

static void G_CoopAdjustAreaPortal( gentity_t *ent, qboolean open ) {
	g_coopPortal[G_CoopIndex( ent )] += open ? 1 : -1;
	g_coopEngineAdjustAreaPortalState( ent, open );
}

void G_CoopHookImports( void ) {
	g_coopEngineAdjustAreaPortalState = gi.AdjustAreaPortalState;
	gi.AdjustAreaPortalState = G_CoopAdjustAreaPortal;
}

#define COOP_MAX_PORTAL_STEPS	8

static void G_CoopSetPortalCount( gentity_t *ent, int count ) {
	const int n = G_CoopIndex( ent );
	if ( count < 0 ) {
		count = 0;	// closing below zero would be a Com_Error in the engine
	}
	int diff = count - g_coopPortal[n];
	if ( diff > COOP_MAX_PORTAL_STEPS || diff < -COOP_MAX_PORTAL_STEPS ) {
		diff = diff > 0 ? COOP_MAX_PORTAL_STEPS : -COOP_MAX_PORTAL_STEPS;
	}
	for ( ; diff > 0; diff-- ) {
		G_CoopAdjustAreaPortal( ent, qtrue );
	}
	for ( ; diff < 0; diff++ ) {
		G_CoopAdjustAreaPortal( ent, qfalse );
	}
}

static gentity_t *G_SpawnAtNum( int num ) {
	if ( num < MAX_CLIENTS || num >= ENTITYNUM_MAX_NORMAL || PInUse( num ) ) {
		return NULL;
	}
	gentity_t *e = &g_entities[num];
	g_coopSpawningReplica = qtrue;
	G_InitGentity( e, qtrue );		// owner: the partner (G_CoopEntityInit)
	g_coopSpawningReplica = qfalse;
	if ( num >= globals.num_entities ) {
		globals.num_entities = num + 1;
	}
	return e;
}

void G_CoopEnts_f( void ) {
	int total = 0, ours = 0, clients = 0;
	for ( int i = 0; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !PInUse( i ) ) {
			continue;
		}
		total++;
		if ( G_CoopOwnsEnt( ent ) ) {
			ours++;
		}
		if ( ent->client ) {
			clients++;
			gi.Printf( "COOP: client %d %s (%s) owner %d health %d at %.0f %.0f %.0f\n", i, ent->classname ? ent->classname : "",
				ent->NPC_type ? ent->NPC_type : "", G_CoopOwner( ent ), ent->health,
				ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2] );
		}
	}
	gi.Printf( "COOP: entities %d (ours %d, other %d, clients %d)\n", total, ours, total - ours, clients );
}

// ---------------------------------------------------------------- game commands between the two games
// G_CoopSend writes "<name> <args>" to the partner's game; there the engine tokenizes it with
// argv(0) = "g" and calls G_Coop_GameCommand. Entity numbers go out in the partner's numbering.

static int G_CoopWireNum( int entNum ) {
	return entNum == 0 ? 1 : entNum == 1 ? 0 : entNum;
}

static int G_CoopWireEnt( const gentity_t *ent ) {
	return ent ? G_CoopWireNum( ent->s.number ) : ENTITYNUM_NONE;
}

qboolean G_CoopPartnerInWorld( void ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && gi.Coop_PartnerInWorld && gi.Coop_PartnerInWorld() );
}

void G_CoopSend( const char *fmt, ... ) {
	if ( !G_CoopPartnerInWorld() ) {
		return;
	}
	va_list	argptr;
	char	text[1024];
	va_start( argptr, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );
	gi.Coop_SendGameCommand( text );
}

static gentity_t *G_CoopLocalEnt( const char *arg, qboolean allowWorld ) {
	const int n = atoi( arg );
	if ( n == ENTITYNUM_WORLD ) {
		return allowWorld ? &g_entities[ENTITYNUM_WORLD] : NULL;
	}
	if ( n < 0 || n >= ENTITYNUM_WORLD || !PInUse( n ) ) {
		return NULL;
	}
	return &g_entities[n];
}

static qboolean g_coopRemoteHit;	// applying a partner's hit

static qboolean G_CoopOurCause( const gentity_t *ent ) {
	return (qboolean)( g_coopRemoteHit || !ent || ent->s.number == ENTITYNUM_WORLD || G_CoopOwnsEnt( ent ) );
}

static qboolean G_CoopArgVec( int first, vec3_t out ) {
	for ( int i = 0; i < 3; i++ ) {
		out[i] = (float)atof( gi.argv( first + i ) );
		if ( !( fabs( out[i] ) <= 65536.0f ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

qboolean G_CoopNoFriendlyFire( const gentity_t *targ, const gentity_t *attacker ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && targ && attacker && targ != attacker
		&& targ->s.number < MAX_CLIENTS && attacker->s.number < MAX_CLIENTS && targ->client && attacker->client );
}

// damage to an entity the partner owns: its owner applies it (JK2 design 7)
void G_CoopForwardDamage( gentity_t *targ, gentity_t *inflictor, gentity_t *attacker, const vec3_t dir,
	const vec3_t point, int damage, int dflags, int mod, int hitLoc ) {
	if ( !G_CoopOurCause( attacker ) || !G_CoopOurCause( inflictor ) ) {
		return;		// a replica's damage is reported by its owner
	}
	vec3_t d, p;
	VectorClear( d );
	VectorClear( p );
	int has = 0;
	if ( dir ) {
		VectorCopy( dir, d );
		has |= 1;
	}
	if ( point ) {
		VectorCopy( point, p );
		has |= 2;
	}
	G_CoopSend( "hit %d %d %d %d %d %d %d %d %.3f %.3f %.3f %.1f %.1f %.1f",
		G_CoopWireEnt( targ ), G_CoopWireEnt( inflictor ), G_CoopWireEnt( attacker ), damage, dflags, mod, hitLoc, has,
		d[0], d[1], d[2], p[0], p[1], p[2] );
}

static void G_CoopCmd_Hit( void ) {
	gentity_t *targ = G_CoopLocalEnt( gi.argv( 2 ), qfalse );
	if ( !targ || !G_CoopOwnsEnt( targ ) ) {
		return;
	}
	gentity_t *inflictor = G_CoopLocalEnt( gi.argv( 3 ), qtrue );
	gentity_t *attacker = G_CoopLocalEnt( gi.argv( 4 ), qtrue );
	const int damage = atoi( gi.argv( 5 ) );
	const int dflags = atoi( gi.argv( 6 ) );
	const int mod = atoi( gi.argv( 7 ) );
	const int hitLoc = atoi( gi.argv( 8 ) );
	const int has = atoi( gi.argv( 9 ) );
	vec3_t dir, point;
	if ( !G_CoopArgVec( 10, dir ) || !G_CoopArgVec( 13, point ) ) {
		return;
	}
	gi.Printf( "COOP: hit on %d (%s) for %d from the partner (mod %d)\n", targ->s.number, targ->classname, damage, mod );
	g_coopRemoteHit = qtrue;
	G_Damage( targ, inflictor, attacker, ( has & 1 ) ? dir : NULL, ( has & 2 ) ? point : NULL, damage, dflags, mod, hitLoc );
	g_coopRemoteHit = qfalse;
}

// use of an entity the host owns, by the guest: the host uses it (JK2 design 18)
qboolean G_CoopForwardUse( gentity_t *self, gentity_t *other, gentity_t *activator ) {
	if ( g_coopMode != COOP_MODE_GUEST || G_CoopOwnsEnt( self ) ) {
		return qfalse;
	}
	if ( G_CoopOurCause( activator ) ) {
		G_CoopSend( "use %d %d %d", G_CoopWireEnt( self ), G_CoopWireEnt( other ), G_CoopWireEnt( activator ) );
	}
	return qtrue;
}

static void G_CoopCmd_Use( void ) {
	gentity_t *self = G_CoopLocalEnt( gi.argv( 2 ), qfalse );
	if ( !self || !G_CoopOwnsEnt( self ) ) {
		return;
	}
	gentity_t *other = G_CoopLocalEnt( gi.argv( 3 ), qtrue );
	gentity_t *activator = G_CoopLocalEnt( gi.argv( 4 ), qtrue );
	gi.Printf( "COOP: partner used %d (%s)\n", self->s.number, self->classname );
	G_CoopGiveBegin( activator );
	GEntity_UseFunc( self, other, activator );
	G_CoopGiveEnd( activator );
}

// console (testing): coop_hurt <entity> <damage> - our player damages an entity (a partner's one goes as a hit)
void G_CoopHurt_f( void ) {
	gentity_t *targ = G_CoopFindEnt( gi.argv( 1 ), 0 );
	if ( gi.argc() != 3 || !targ ) {
		gi.Printf( "usage: coop_hurt <entity> <damage>\n" );
		return;
	}
	const int damage = atoi( gi.argv( 2 ) );
	gi.Printf( "COOP: hurting %d (%s, health %d) for %d\n", targ->s.number, targ->classname, targ->health, damage );
	G_Damage( targ, &g_entities[0], &g_entities[0], NULL, NULL, damage, DAMAGE_NO_KNOCKBACK, MOD_BLASTER, HL_NONE );
}

// console (testing): coop_use <entity> - our player uses an entity (a host one from the guest goes to the host)
void G_CoopUse_f( void ) {
	gentity_t *ent = G_CoopFindEnt( gi.argv( 1 ), 0 );
	if ( gi.argc() != 2 || !ent ) {
		gi.Printf( "usage: coop_use <entity>\n" );
		return;
	}
	gi.Printf( "COOP: using %d (%s)\n", ent->s.number, ent->classname );
	GEntity_UseFunc( ent, &g_entities[0], &g_entities[0] );
}

static void G_CoopCmd_Echo( void ) {
	gi.Printf( "COOP: partner says %s\n", gi.argv( 2 ) );
}

typedef struct {
	const char	*name;
	void		( *fn )( void );
} coopGameCmd_t;

static const coopGameCmd_t coopGameCmds[] = {
	{ "hit",	G_CoopCmd_Hit },
	{ "use",	G_CoopCmd_Use },
	{ "echo",	G_CoopCmd_Echo },
};

static void G_Coop_GameCommand( void ) {
	const char *name = gi.argv( 1 );
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	for ( size_t i = 0; i < ARRAY_LEN( coopGameCmds ); i++ ) {
		if ( !Q_stricmp( name, coopGameCmds[i].name ) ) {
			coopGameCmds[i].fn();
			return;
		}
	}
	if ( !G_CoopWorldCommand( name ) && !G_CoopVehicleCommand( name ) ) {
		gi.Printf( "COOP: unknown game command %s\n", name );
	}
}

// ---------------------------------------------------------------- replicas (engine exports)

static int G_Coop_EntityOwner( int entNum ) {
	if ( entNum < 0 || entNum >= MAX_GENTITIES || !PInUse( entNum ) ) {
		return COOP_OWNER_NONE;
	}
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return COOP_OWNER_HOST;
	}
	return G_CoopOwner( &g_entities[entNum] );
}

static int G_CoopEvent( const entityState_t *es ) {
	return es->eType > ET_EVENTS ? es->eType - ET_EVENTS : ( es->event & ~EV_EVENT_BITS );
}

static qboolean G_CoopFxEnt( const gentity_t *ent ) {
	return (qboolean)( ent->s.eType == ET_MISSILE || ent->s.eType > ET_EVENTS
		|| ( ent->s.eType == ET_GENERAL && ent->freeAfterEvent ) );
}

static qboolean G_CoopFxVec( const float *v ) {
	return (qboolean)( fabs( v[0] ) <= 65536.0f && fabs( v[1] ) <= 65536.0f && fabs( v[2] ) <= 65536.0f );
}

static void G_Coop_GetEntityExtra( int entNum, coopEntExtra_t *out ) {
	memset( out, 0, sizeof( *out ) );
	out->ownerNum = ENTITYNUM_NONE;
	out->enemyNum = ENTITYNUM_NONE;
	out->lookTarget = ENTITYNUM_NONE;
	out->lookMode = LM_ENT;
	if ( entNum < 0 || entNum >= MAX_GENTITIES || !PInUse( entNum ) ) {
		return;
	}
	const gentity_t *ent = &g_entities[entNum];
	out->inuse = 1;
	Q_strncpyz( out->classname, ent->classname ? ent->classname : "", sizeof( out->classname ) );
	if ( entNum == 0 ) {
		// our player: JA builds it from the character cvars, its NPC_type is just "player". The partner
		// builds its puppet with this model (default skin for now).
		Q_strncpyz( out->npcType, ent->client && ent->client->NPC_class == CLASS_ATST ? "atst"
			: g_char_model && g_char_model->string[0] ? g_char_model->string : "kyle", sizeof( out->npcType ) );
	} else if ( ent->client && ent->NPC_type ) {
		Q_strncpyz( out->npcType, ent->NPC_type, sizeof( out->npcType ) );
	}
	G_CoopVehicleMarkExtra( ent, out );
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
	}
	out->linked = ent->linked ? 1 : 0;
	VectorCopy( ent->mins, out->mins );
	VectorCopy( ent->maxs, out->maxs );
	out->areaPortalOpen = g_coopPortal[entNum];
	out->itemTaken = G_CoopItemTakenBits( entNum );
	out->triggerEnabled = ( ent->svFlags & SVF_INACTIVE ) ? 0 : 1;
	out->buttons = ent->client ? ent->client->usercmd.buttons : 0;
	if ( entNum == 0 ) {
		// a tap of use lasts one frame; the partner applies only its newest snapshot: hold it a while longer
		static int lastUse;
		if ( out->buttons & BUTTON_USE ) {
			lastUse = level.time;
		} else if ( lastUse && level.time - lastUse < COOP_USE_HOLD_MS && level.time >= lastUse ) {
			out->buttons |= BUTTON_USE;
		}
	}
	if ( ent->client && ent->client->ps.saberInFlight && ent->client->ps.saberEntityNum > 0
		&& ent->client->ps.saberEntityNum < ENTITYNUM_WORLD && g_entities[ent->client->ps.saberEntityNum].inuse ) {
		const gentity_t *saber = &g_entities[ent->client->ps.saberEntityNum];
		out->saberInFlight = 1;
		VectorCopy( saber->currentOrigin, out->saberOrigin );
		VectorCopy( saber->currentAngles, out->saberAngles );
	}
	if ( ent->s.eType == ET_MOVER && ent->s.loopSound > 0 && gi.Coop_SoundName ) {
		Q_strncpyz( out->loopSound, gi.Coop_SoundName( ent->s.loopSound ), sizeof( out->loopSound ) );
	}
	if ( G_CoopEvent( &ent->s ) == EV_BMODEL_SOUND && ent->s.eventParm > 0 && gi.Coop_SoundName ) {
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
	return ( num >= 0 && num < ENTITYNUM_NONE && PInUse( num ) ) ? &g_entities[num] : NULL;
}

static qboolean G_CoopReplicaMismatch( const gentity_t *ent, const coopEntExtra_t *ex ) {
	if ( Q_stricmpn( ent->classname ? ent->classname : "", ex->classname, sizeof( ex->classname ) - 1 ) ) {
		return qtrue;
	}
	if ( ( ent->client != NULL ) != ( ex->hasClient != 0 ) ) {
		return qtrue;
	}
	if ( ent->s.number >= MAX_CLIENTS && ex->npcType[0]
		&& Q_stricmpn( ent->NPC_type ? ent->NPC_type : "", ex->npcType, sizeof( ex->npcType ) - 1 ) ) {
		return qtrue;
	}
	return qfalse;
}

// Entity 1: the partner's player. A client built like a Jedi NPC for stats and animations, with the
// partner's character model; no usercmds, no think: every snapshot places it. No ent->NPC, so the AI
// does not treat it as an NPC.
static char g_coopPuppetModel[64];	// the model the puppet was built with

static gentity_t *G_CoopSpawnPuppet( const coopEntExtra_t *ex ) {
	gentity_t *ent = &g_entities[1];
	G_InitGentity( ent, qtrue );
	ent->client = &level.clients[1];
	memset( ent->client, 0, sizeof( *ent->client ) );
	ent->client->ps.clientNum = 1;
	ent->s.eType = ET_PLAYER;
	ent->classname = "player";
	ent->NPC_type = G_NewString( "jedi" );
	ent->weaponModel[0] = ent->weaponModel[1] = -1;
	ent->playerModel = -1;
	if ( !NPC_ParseParms( ent->NPC_type, ent ) ) {
		gi.Printf( "COOP: cannot build the partner\n" );
		G_FreeEntity( ent );
		return NULL;
	}
	const char *model = ex->npcType[0] ? ex->npcType : "jedi_hm";
	if ( Q_stricmp( model, "jedi" ) ) {
		G_RemoveWeaponModels( ent );
		G_RemovePlayerModel( ent );
		G_SetG2PlayerModel( ent, model, NULL, NULL, NULL );
	}
	if ( !Q_stricmp( model, "atst" ) ) {
		ent->client->NPC_class = CLASS_ATST;
		ent->s.radius = 320;
	}
	Q_strncpyz( g_coopPuppetModel, model, sizeof( g_coopPuppetModel ) );
	ent->targetname = ent->script_targetname = NULL;	// scripts name the player, not the partner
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
	gi.Printf( "COOP: partner puppet ready (%s)\n", model );
	return ent;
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
			ent->e_UseFunc = useF_func_usable_use;	// so the guest's use finds it and goes to the host
		}
		return ent;
	}
	// an NPC: built like NPC_Spawn_Go does, without spawner, AI or scripts. Zone memory, so G_FreeEntity
	// frees client and NPC as it does for an NPC.
	ent->client = (gclient_t *)gi.Malloc( sizeof( gclient_t ), TAG_G_ALLOC, qtrue );
	ent->NPC = (gNPC_t *)gi.Malloc( sizeof( gNPC_t ), TAG_G_ALLOC, qtrue );
	ent->NPC_type = Q_strlwr( G_NewString( ex->npcType[0] ? ex->npcType : "stormtrooper" ) );
	ent->svFlags |= SVF_NPC;
	ent->s.eType = ET_PLAYER;
	ent->weaponModel[0] = ent->weaponModel[1] = -1;
	ent->playerModel = -1;
	G_CoopVehicleCreate( ent );
	if ( !NPC_ParseParms( ent->NPC_type, ent ) ) {
		gi.Printf( "COOP: cannot build NPC %s for entity %d\n", ent->NPC_type, num );
		G_FreeEntity( ent );
		return NULL;
	}
	ent->clipmask = MASK_NPCSOLID;
	ent->mass = 10;
	ent->client->standheight = DEFAULT_MAXS_2;
	ent->client->crouchheight = CROUCH_MAXS_2;
	G_CoopVehicleInit( ent );
	gi.Printf( "COOP: replica npc %d (%s)\n", num, ent->NPC_type );
	return ent;
}

typedef struct {
	int		legs, torso;
	int		legsTimer, torsoTimer;
	int		commandTime;
} coopOldAnims_t;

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

// Ghoul2 animations are set by the game, not by copying numbers: restart what changed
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
	ps->legsAnim = legs;
	ps->torsoAnim = torso;
	ps->legsAnimTimer = legsTimer;
	ps->torsoAnimTimer = torsoTimer;
}

// the weapon in the hand is a Ghoul2 model bolted to the body
static void G_CoopReplicaWeaponModel( gentity_t *ent, int oldWeapon ) {
	if ( ent->client->ps.weapon == oldWeapon || ent->playerModel < 0 ) {
		return;
	}
	G_RemoveWeaponModels( ent );
	G_AddWeaponModels( ent );
}

static qboolean G_CoopSameMove( const trajectory_t *a, const trajectory_t *b ) {
	return (qboolean)( a->trType == b->trType && a->trDuration == b->trDuration
		&& VectorCompare( a->trBase, b->trBase ) && VectorCompare( a->trDelta, b->trDelta ) );
}

// a mover runs its moves here by itself: the host's trajectory counts only when a new move starts (coop_mover.h)
static qboolean G_CoopKeepLocalMove( const trajectory_t *local, const trajectory_t *host, int hostBlocked, int localBlocked ) {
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

// JA's saberInfo_t holds pointers into this machine's memory: the sender blanks them (coop_snapshot.cpp),
// we keep ours; everything else (blade lengths, colours, the active flags) comes from the owner
typedef struct {
	char	*name, *fullName, *model, *skin, *broken1, *broken2;
} coopSaberPtrs_t;

static qboolean G_CoopRunLoadThink( gentity_t *ent, qboolean soon );

static void G_Coop_ApplyEntity( int entNum, const entityState_t *es, const playerState_t *ps, const coopEntExtra_t *ex ) {
	if ( g_coopMode == COOP_MODE_SOLO || entNum < 1 || entNum >= ENTITYNUM_MAX_NORMAL ) {
		return;		// entity 0 is always our own player
	}
	gentity_t *ent = &g_entities[entNum];
	if ( G_CoopVehicleKeep( entNum ) ) {
		return;
	}
	coopEntExtra_t exCopy;
	ex = G_CoopVehicleExtra( ex, &exCopy );
	if ( entNum >= MAX_CLIENTS && PInUse( entNum ) && G_CoopOwnsEnt( ent ) ) {
		// both machines reached the same free slot: the host's entity wins, the guest's local one goes
		if ( g_coopMode == COOP_MODE_HOST ) {
			return;
		}
		gi.Printf( "COOP: entity %d taken over by the host (%s -> %s)\n", entNum, ent->classname, ex->classname );
		G_FreeEntity( ent );
	}
	if ( entNum < MAX_CLIENTS && PInUse( entNum ) && ex->npcType[0] && Q_stricmp( g_coopPuppetModel, ex->npcType ) ) {
		gi.Printf( "COOP: partner changed to %s\n", ex->npcType );
		G_FreeEntity( ent );
	}
	G_CoopRunLoadThink( ent, qtrue );	// the host freed it and reused the slot before its think was due here
	if ( PInUse( entNum ) && G_CoopReplicaMismatch( ent, ex ) ) {
		gi.Printf( "COOP: entity %d mismatch (%s -> %s)\n", entNum, ent->classname, ex->classname );
		G_FreeEntity( ent );
	}
	qboolean fresh = qfalse;
	if ( !PInUse( entNum ) ) {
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
		ent->item = &bg_itemlist[es->modelindex];
	}
	const int event = G_CoopEvent( es );
	if ( event == EV_PLAY_EFFECT && ent->s.otherEntityNum == 1 ) {
		ent->s.otherEntityNum = 0;
	}
	// sound handles differ per machine: our handle of the same name
	if ( es->eType == ET_MOVER && es->loopSound > 0 ) {
		ent->s.loopSound = ex->loopSound[0] ? cgi_S_RegisterSound( ex->loopSound ) : 0;
	}
	if ( event == EV_BMODEL_SOUND && es->eventParm > 0 ) {
		ent->s.eventParm = ex->eventSound[0] ? cgi_S_RegisterSound( ex->eventSound ) : 0;
	}
	if ( es->eType == ET_SPEAKER && ( es->clientNum == 0 || es->clientNum == 1 ) ) {
		ent->s.clientNum = 1 - es->clientNum;	// random * 10, no entity
	}
	if ( !ent->client && !ent->bmodel && es->solid == SOLID_BMODEL && es->modelindex > 0 ) {
		gi.SetBrushModel( ent, va( "*%d", es->modelindex ) );
	}
	if ( !fresh && es->eType == ET_MOVER ) {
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
		coopSaberPtrs_t keep[MAX_SABERS];
		for ( int i = 0; i < MAX_SABERS; i++ ) {
			const saberInfo_t *s = &ent->client->ps.saber[i];
			keep[i].name = s->name;
			keep[i].fullName = s->fullName;
			keep[i].model = s->model;
			keep[i].skin = s->skin;
			keep[i].broken1 = s->brokenSaber1;
			keep[i].broken2 = s->brokenSaber2;
		}
		const int saberEntityNum = ent->client->ps.saberEntityNum;
		if ( entNum == 1 ) {
			VectorCopy( fresh ? ps->viewangles : ent->client->ps.viewangles, ent->lastAngles );
		}
		ent->client->ps = *ps;
		for ( int i = 0; i < MAX_SABERS; i++ ) {
			saberInfo_t *s = &ent->client->ps.saber[i];
			s->name = keep[i].name;
			s->fullName = keep[i].fullName;
			s->model = keep[i].model;
			s->skin = keep[i].skin;
			s->brokenSaber1 = keep[i].broken1;
			s->brokenSaber2 = keep[i].broken2;
		}
		if ( entNum == 1 ) {
			ent->client->ps.saberEntityNum = saberEntityNum;	// the puppet's saber entity is ours
			ent->client->usercmd.upmove = ( ps->pm_flags & PMF_DUCKED ) ? -127 : 0;
		}
		ent->client->usercmd.buttons = ex->buttons;
	}
	ent->spawnflags = ex->spawnflags;
	ent->health = ex->health;
	G_CoopItemSetTakenBits( entNum, ex->itemTaken );
	if ( ent->client && entNum >= MAX_CLIENTS ) {
		// shots and blows hit a living partner NPC here; the hit goes to its owner
		ent->takedamage = (qboolean)( ent->health > 0 );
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
	if ( !ent->client && ent->classname && !Q_stricmp( ent->classname, "fx_runner" ) ) {
		vec3_t temp;	// as fx_runner_think
		AngleVectors( ent->currentAngles, ent->pos3, NULL, NULL );
		MakeNormalVectors( ent->pos3, ent->pos4, temp );
	} else if ( es->eType == ET_EVENTS + EV_PLAY_EFFECT && VectorLengthSquared( ent->pos3 ) == 0 ) {
		vec3_t temp;
		VectorSet( ent->pos3, 0, 0, 1 );
		MakeNormalVectors( ent->pos3, ent->pos4, temp );
	}
	if ( !ent->client && es->weapon == WP_TRIP_MINE ) {
		VectorCopy( ex->beamEnd, ent->pos4 );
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
		G_CoopVehicleApplied( ent );
	}
}

static void G_Coop_FreeEntity( int entNum ) {
	if ( g_coopMode == COOP_MODE_SOLO || entNum < 1 || entNum >= ENTITYNUM_MAX_NORMAL ) {
		return;
	}
	gentity_t *ent = &g_entities[entNum];
	if ( PInUse( entNum ) && !G_CoopOwnsEnt( ent ) && !G_CoopVehicleKeepOnFree( entNum ) ) {
		if ( entNum == 1 ) {
			gi.Printf( "COOP: partner puppet removed\n" );
			g_coopPuppetModel[0] = 0;
		}
		G_FreeEntity( ent );
	}
}

// host: logical triggers react to the guest's puppet like to a player; the guest runs the physical
// ones (push, teleport, hurt) for its own player
static void G_CoopRunPuppet( gentity_t *ent ) {
	if ( g_coopMode != COOP_MODE_HOST || ent->s.number != 1 || !ent->client || ent->health <= 0 ) {
		return;
	}
	G_TouchTriggers( ent );
}

// Map entities that only tidy up after the load: info_null frees itself, a ref_tag adds its tag and frees
// itself (ref_link). The guest runs no think of a host entity, so these stayed and aliased the slots the
// host reuses. Run those two thinks here too, when due, or now (soon) when the host sent something else there.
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

void G_CoopRunReplica( gentity_t *ent ) {
	if ( G_CoopRunLoadThink( ent, qfalse ) ) {
		return;		// freed
	}
	if ( ent->client ) {
		G_CoopRunPuppet( ent );	// every snapshot places it, nothing to integrate
		if ( ent->s.number == 1 ) {
			if ( g_coopMode == COOP_MODE_GUEST ) {
				G_CoopUseFrame();
			}
			G_CoopHeldFrame( ent );
		}
		G_CoopVehicleRunReplica( ent );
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

void G_CoopSetExports( game_export_t *ge ) {
	ge->Coop_EntityOwner = G_Coop_EntityOwner;
	ge->Coop_GetEntityExtra = G_Coop_GetEntityExtra;
	ge->Coop_ApplyEntity = G_Coop_ApplyEntity;
	ge->Coop_FreeEntity = G_Coop_FreeEntity;
	ge->Coop_GameCommand = G_Coop_GameCommand;
	ge->Bot_UserCmd = NULL;
	ge->Coop_BeforeSave = NULL;
}
