
#include "g_headers.h"
#include "g_local.h"
#include "g_coop.h"
#include "../../code/coop/coop_entnum.h"

static_assert( COOP_ENT_MAX_CLIENTS == MAX_CLIENTS, "coop_entnum.h mirrors MAX_CLIENTS" );
static_assert( COOP_ENT_MAX_NORMAL == ENTITYNUM_MAX_NORMAL, "coop_entnum.h mirrors ENTITYNUM_MAX_NORMAL" );

extern qboolean	spawning;	// g_spawn.cpp: map entities are being spawned

int				g_coopMode = COOP_MODE_SOLO;
qboolean		g_coopSpawningReplica = qfalse;

static signed char	g_coopOwner[MAX_GENTITIES];
static int			g_coopPortal[MAX_GENTITIES];
static void			( *g_coopEngineAdjustAreaPortalState )( gentity_t *ent, qboolean open );

static cvar_t *coop_testFull;	// testing, guest only: 1 = coop's own spawns see a full map (their no-free-entity paths)

// Force Speed in coop slows the world for both players, as in solo (issue #5). The host owns the
// clock: while either player has Force Speed active it runs the timescale at the slower of the two
// levels, the guest follows the host clock's rate (CoopSnapshot_GuestClock) and each speeder is
// compensated for their own level (WP_CoopSpeedScale). The guest never touches the timescale.
#define COOP_SPEED_LEVELS 4	// none + the three Force Speed levels, as forceSpeedValue[] in wp_saber.cpp
extern float forceSpeedValue[COOP_SPEED_LEVELS];
extern cvar_t *g_timescale;
static float g_coopSpeedSet;	// the timescale we wrote, 0 = we hold none

static float G_CoopSpeedOf( const gentity_t *ent ) {
	if ( !ent || !ent->inuse || !ent->client || ent->health <= 0 || !( ent->client->ps.forcePowersActive & ( 1 << FP_SPEED ) ) ) {
		return 1.0f;
	}
	const int level = ent->client->ps.forcePowerLevel[FP_SPEED];
	return forceSpeedValue[level < 0 ? 0 : level >= COOP_SPEED_LEVELS ? COOP_SPEED_LEVELS - 1 : level];
}

void G_CoopSpeedClock( void ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	float want = G_CoopSpeedOf( &g_entities[0] );
	if ( G_CoopPartnerInWorld() ) {
		const float other = G_CoopSpeedOf( &g_entities[1] );
		want = other < want ? other : want;
	}
	const float now = g_timescale->value;
	if ( g_coopSpeedSet == 0.0f ) {
		if ( want >= 1.0f || now != 1.0f ) {
			return;	// nothing to do, or a script's slow-mo / fast-forward is running: leave it
		}
	} else if ( now != g_coopSpeedSet && now != 1.0f ) {
		g_coopSpeedSet = 0.0f;	// a script took the clock over meanwhile: it is theirs now
		return;
	}
	if ( want >= 1.0f ) {
		if ( now != 1.0f ) {
			gi.cvar_set( "timescale", "1" );
		}
		g_coopSpeedSet = 0.0f;
		return;
	}
	// like solo: the clock eases down by 0.05 a frame, back to 1 at once
	float next = want;
	if ( now > want ) {
		next = now - 0.05f;
		next = next < want ? want : next;
	}
	if ( next != now ) {
		gi.cvar_set( "timescale", va( "%4.2f", next ) );
	}
	g_coopSpeedSet = g_timescale->value;
	if ( g_coopSpeedSet == 0.0f ) {
		g_coopSpeedSet = next;
	}
}

void G_CoopInitGame( void ) {
	const cvar_t *role = gi.cvar( "coop_role", "0", CVAR_ROM );
	g_coopMode = ( role->integer == COOP_MODE_HOST || role->integer == COOP_MODE_GUEST ) ? role->integer : COOP_MODE_SOLO;
	g_coopSpawningReplica = qfalse;
	coop_testFull = gi.cvar( "coop_testFull", "0", 0 );
	memset( g_coopOwner, COOP_MODE_HOST, sizeof( g_coopOwner ) );
	memset( g_coopPortal, 0, sizeof( g_coopPortal ) );
	G_CoopNpcInit();
	G_CoopP2Init();
	G_CoopLifeInit();
	G_CoopTrackInit();
	G_CoopClaimInit();
	G_CoopTriggerInit();
	G_CoopScriptInit();
	G_CoopPathInit();
	G_CoopSealInit();
	g_coopSpeedSet = 0.0f;
	if ( g_coopMode == COOP_MODE_HOST && g_timescale && g_timescale->value < 1.0f ) {
		for ( int i = 1; i < COOP_SPEED_LEVELS; i++ ) {
			if ( fabsf( g_timescale->value - forceSpeedValue[i] ) < 0.001f ) {
				gi.cvar_set( "timescale", "1" );	// a Force Speed slow-mo left over from the last map
				break;
			}
		}
	}
	g_coopOwner[0] = (signed char)( g_coopMode == COOP_MODE_GUEST ? COOP_MODE_GUEST : COOP_MODE_HOST );
	g_coopOwner[1] = (signed char)( g_coopMode == COOP_MODE_GUEST ? COOP_MODE_HOST : COOP_MODE_GUEST );
	if ( g_coopMode != COOP_MODE_SOLO ) {
		gi.Printf( "COOP: game mode %s\n", g_coopMode == COOP_MODE_HOST ? "host" : "guest" );
	}
}

void G_CoopSpawnRange( int *first, int *lastExclusive, qboolean *topDown ) {
	Coop_DynamicRange( g_coopMode, spawning ? 1 : 0, first, lastExclusive );
	*topDown = (qboolean)Coop_SpawnTopDown( g_coopMode, spawning ? 1 : 0 );
}

// qtrue when G_Spawn has at least n free slots (it stops the game with G_Error when it has none)
qboolean G_CoopFreeSlots( int n ) {
	if ( coop_testFull && coop_testFull->integer && g_coopMode == COOP_MODE_GUEST ) {	// guest only: a test switch
		return qfalse;
	}
	int first, last;
	qboolean topDown;
	G_CoopSpawnRange( &first, &last, &topDown );
	for ( int i = first; i < last && n > 0; i++ ) {
		if ( i >= globals.num_entities || !g_entities[i].inuse ) {
			n--;
		}
	}
	return (qboolean)( n <= 0 );
}

int G_CoopPartnerMode( void ) {
	return g_coopMode == COOP_MODE_HOST ? COOP_MODE_GUEST : COOP_MODE_HOST;
}

static int G_CoopIndex( const gentity_t *ent ) {
	return (int)( ent - g_entities );
}

int G_CoopOwner( const gentity_t *ent ) {
	return g_coopOwner[G_CoopIndex( ent )];
}

qboolean G_CoopOwnsEnt( const gentity_t *ent ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return qtrue;
	}
	return (qboolean)( g_coopOwner[G_CoopIndex( ent )] == g_coopMode );
}

void G_CoopSetOwner( gentity_t *ent, int owner ) {
	g_coopOwner[G_CoopIndex( ent )] = (signed char)owner;
}

void G_CoopEntityInit( gentity_t *ent ) {
	const int n = G_CoopIndex( ent );
	g_coopPortal[n] = 0;
	G_CoopItemReset( n );
	G_CoopNpcSlotInit( n );
	G_CoopDriveSlotInit( n );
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
	return (qboolean)( ( G_CoopOwnsEnt( ent ) && !G_CoopNpcGiving( ent ) && !G_CoopNpcHeld( ent ) )
		|| ( g_coopMode == COOP_MODE_GUEST && G_CoopIsPhysicalTrigger( ent ) ) );
}

qboolean G_CoopBlockUse( const gentity_t *self ) {
	return (qboolean)( g_coopMode == COOP_MODE_GUEST && !G_CoopOwnsEnt( self ) );
}

qboolean G_CoopBlockTouch( const gentity_t *self ) {
	return (qboolean)( g_coopMode == COOP_MODE_GUEST && !G_CoopRunsLocally( self ) );
}

qboolean G_CoopBlockDamage( const gentity_t *targ ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && ( !G_CoopOwnsEnt( targ ) || G_CoopNpcGiving( targ ) ) );
}

void G_CoopAdjustAreaPortal( gentity_t *ent, qboolean open ) {
	g_coopPortal[G_CoopIndex( ent )] += open ? 1 : -1;
	g_coopEngineAdjustAreaPortalState( ent, open );
}

int G_CoopPortalCount( int entNum ) {
	return ( entNum >= 0 && entNum < MAX_GENTITIES ) ? g_coopPortal[entNum] : 0;
}

// A full save keeps the engine's areaportal reference counts (CM_WritePortalState) and a load puts them back over
// the fresh spawn's; the counts here must come back with them. Else a door open in the save kept the spawn's 0 here,
// its close after the load sent -1, and the guest (which never opened it) closed it below zero: Com_Error.
int G_CoopPortalsSize( void ) {
	return (int)sizeof( g_coopPortal );
}

void G_CoopPortalsWrite( void *dst ) {
	memcpy( dst, g_coopPortal, sizeof( g_coopPortal ) );
}

void G_CoopPortalsRead( const void *src ) {
	memcpy( g_coopPortal, src, sizeof( g_coopPortal ) );
}

void G_CoopHookImports( void ) {
	g_coopEngineAdjustAreaPortalState = gi.AdjustAreaPortalState;
	gi.AdjustAreaPortalState = G_CoopAdjustAreaPortal;
}

void G_CoopEnts_f( void ) {
	int total = 0, ours = 0, clients = 0;
	const char *filter = gi.argc() > 1 ? gi.argv( 1 ) : NULL;	// coop_ents <classname>: list those (testing)
	for ( int i = 0; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !ent->inuse ) {
			continue;
		}
		if ( filter && ent->classname && !Q_stricmp( ent->classname, filter ) ) {
			const gentity_t *mover = ent->owner ? ent->owner : ent;
			gi.Printf( "COOP: ent %d %s owner %d linked %d contents 0x%x mover %d state %d spawnflags 0x%x from %.0f %.0f %.0f to %.0f %.0f %.0f\n",
				i, ent->classname, G_CoopOwner( ent ), ent->linked, ent->contents, mover->s.number, mover->moverState, mover->spawnflags,
				ent->absmin[0], ent->absmin[1], ent->absmin[2], ent->absmax[0], ent->absmax[1], ent->absmax[2] );
		}
		total++;
		if ( G_CoopOwnsEnt( ent ) ) {
			ours++;
		}
		if ( ent->client ) {
			clients++;
		}
	}
	gi.Printf( "COOP: entities %d (ours %d, other %d, clients %d)\n", total, ours, total - ours, clients );
}


gentity_t *G_SpawnAtNum( int num ) {
	if ( num < MAX_CLIENTS || num >= ENTITYNUM_MAX_NORMAL || g_entities[num].inuse ) {
		return NULL;
	}
	gentity_t *e = &g_entities[num];
	g_coopSpawningReplica = qtrue;
	G_InitGentity( e );		// owner: host (G_CoopEntityInit)
	g_coopSpawningReplica = qfalse;
	if ( num >= globals.num_entities ) {
		globals.num_entities = num + 1;
	}
	return e;
}

void G_CoopEntInfo_f( void ) {
	const int num = atoi( gi.argv( 1 ) ) < 0 ? G_CoopLastDroppedItem() : atoi( gi.argv( 1 ) );
	if ( gi.argc() != 2 || num < 0 || num >= MAX_GENTITIES ) {
		gi.Printf( "usage: coop_entinfo <entity number>\n" );
		return;
	}
	coopEntExtra_t ex;
	G_Coop_GetEntityExtra( num, &ex );
	const gentity_t *ent = &g_entities[num];
	gi.Printf( "COOP: entinfo %d owner %d class %s npc \"%s\" linked %d portal %d health %d origin %.0f %.0f %.0f hidden %d takedamage %d\n",
		num, G_Coop_EntityOwner( num ), ex.inuse ? ex.classname : "(free)", ex.npcType, ex.linked, ex.areaPortalOpen, ex.health,
		ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2], G_CoopItemHidden( num ), ent->takedamage ? 1 : 0 );
	if ( ent->inuse && ( ent->s.weapon == WP_TRIP_MINE || ent->s.weapon == WP_DET_PACK ) && !ent->client ) {
		gi.Printf( "COOP: entinfo %d placed %s, ghoul2 %d, beam end %.1f %.1f %.1f\n", num, ent->s.weapon == WP_TRIP_MINE ? "trip mine" : "det pack",
			ent->ghoul2.IsValid() ? 1 : 0, ent->pos4[0], ent->pos4[1], ent->pos4[2] );
	}
}

#define COOP_MAX_PORTAL_STEPS	8

void G_CoopSetPortalCount( gentity_t *ent, int count ) {
	const int n = G_CoopIndex( ent );
	if ( count < 0 ) {
		// the partner's count went below zero (an older save, or a close it never matched with an open):
		// closing further here would drive the engine's area-portal count negative, a Com_Error
		gi.Printf( "COOP: areaportal of %d asked to go to %d, kept at 0\n", n, count );
		count = 0;
	}
	int diff = count - g_coopPortal[n];
	if ( diff > COOP_MAX_PORTAL_STEPS || diff < -COOP_MAX_PORTAL_STEPS ) {
		gi.Printf( "COOP: areaportal of %d off by %d, clamped\n", n, diff );
		diff = diff > 0 ? COOP_MAX_PORTAL_STEPS : -COOP_MAX_PORTAL_STEPS;
	}
	if ( diff ) {
		gi.Printf( "COOP: areaportal of %d (%s) follows the partner: %d -> %d\n", n, ent->classname ? ent->classname : "", g_coopPortal[n], g_coopPortal[n] + diff );
	}
	for ( ; diff > 0; diff-- ) {
		G_CoopAdjustAreaPortal( ent, qtrue );
	}
	for ( ; diff < 0; diff++ ) {
		G_CoopAdjustAreaPortal( ent, qfalse );
	}
}

// ---------------------------------------------------------------- game commands between the two games
// G_CoopSend writes "<name> <args>" to the partner's game (reliable, in order); there the engine
// tokenizes it with argv(0) = "g" and calls G_Coop_GameCommand. Entity numbers go out in the
// partner's numbering: G_CoopWireNum swaps 0 <-> 1.

int G_CoopWireNum( int entNum ) {
	return entNum == 0 ? 1 : entNum == 1 ? 0 : entNum;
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

qboolean G_CoopSendChecked( const char *text ) {
	return (qboolean)( G_CoopPartnerInWorld() && gi.Coop_SendGameCommand( text ) );
}

void G_CoopGTest_f( void ) {
	G_CoopSend( "echo \"%s\"", gi.argv( 1 ) );
}

// ---------------------------------------------------------------- two players (M7, design 6, 17, 20, 26)
// Entity 0 is this machine's player, entity 1 the partner's puppet. Code that meant "the player"
// asks these instead of comparing with g_entities[0].

qboolean G_IsPlayer( const gentity_t *ent ) {
	if ( !ent || !ent->client ) {
		return qfalse;
	}
	return (qboolean)( ent->s.number == 0 || ( ent->s.number == 1 && g_coopMode != COOP_MODE_SOLO && ent->inuse ) );
}

gentity_t *G_PlayerNum( int i ) {
	if ( i < 0 || i >= MAX_CLIENTS ) {
		return NULL;
	}
	gentity_t *ent = &g_entities[i];
	return ( ent->inuse && ent->client && ( i == 0 || g_coopMode != COOP_MODE_SOLO ) ) ? ent : NULL;
}

gentity_t *G_ClosestPlayer( const vec3_t org, qboolean aliveOnly ) {
	gentity_t *best = NULL;
	float bestDist = 0;
	for ( int i = 0; i < MAX_CLIENTS; i++ ) {
		gentity_t *p = G_PlayerNum( i );
		if ( !p || ( aliveOnly && p->health <= 0 ) ) {
			continue;
		}
		const float d = DistanceSquared( org, p->currentOrigin );
		if ( !best || d < bestDist ) {
			best = p;
			bestDist = d;
		}
	}
	return best ? best : &g_entities[0];
}

qboolean G_AnyPlayerAlive( void ) {
	for ( int i = 0; i < MAX_CLIENTS; i++ ) {
		const gentity_t *p = G_PlayerNum( i );
		if ( p && p->health > 0 ) {
			return qtrue;
		}
	}
	return qfalse;
}

// saves (host only, design 23): everything we own, and the NPCs the guest runs right now - they come
// back to the host with the save; never the puppet or the guest's missiles. A gun the guest sits in is a map
// entity too: left out, it would be gone from the loaded level (G_CoopClaimLoaded empties it).
qboolean G_CoopSaveEnt( const gentity_t *ent ) {
	if ( G_CoopOwnsEnt( ent ) || G_CoopClaimKeep( ent ) ) {
		return qtrue;
	}
	return (qboolean)( ent->NPC && ent->client && ent->s.number >= MAX_CLIENTS );
}

// design 20: g_coopFriendlyFire 0 - neither player's attacks hurt the other one
qboolean G_CoopNoFriendlyFire( const gentity_t *targ, const gentity_t *attacker ) {
	static cvar_t *g_coopFriendlyFire;
	if ( g_coopMode == COOP_MODE_SOLO || targ == attacker || !G_IsPlayer( targ ) || !G_IsPlayer( attacker ) ) {
		return qfalse;
	}
	if ( !g_coopFriendlyFire ) {
		g_coopFriendlyFire = gi.cvar( "g_coopFriendlyFire", "0", CVAR_ARCHIVE );
	}
	return (qboolean)!g_coopFriendlyFire->integer;
}

// design 20: the allies follow Kyle; while he waits to respawn, they follow player 2
void G_CoopAlliesFollow( void ) {
	gentity_t *kyle = &g_entities[0];
	gentity_t *p2 = G_PlayerNum( 1 );
	if ( g_coopMode != COOP_MODE_HOST || !p2 ) {
		return;
	}
	const qboolean kyleDown = (qboolean)( kyle->health <= 0 && p2->health > 0 );
	gentity_t *from = kyleDown ? kyle : p2;
	gentity_t *to = kyleDown ? p2 : kyle;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->client && ent->NPC && ent->client->leader == from && ent->client->playerTeam == TEAM_PLAYER ) {
			ent->client->leader = to;
		}
	}
}

// a centerprint on this machine only (gi.SendServerCommand "cp" from the host also goes to the guest)
void G_CoopHint_f( void ) {		// console (the engine runs it): coop_hint "text", a center print on this machine
	G_CoopCenterPrint( gi.argv( 1 ) );
}

void G_CoopCenterPrint( const char *text ) {
	extern void CG_CenterPrint( const char *str, int y );
	CG_CenterPrint( text, SCREEN_HEIGHT * 0.25 );
}
