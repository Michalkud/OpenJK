#include "g_headers.h"
#include "g_local.h"
#include "g_functions.h"
#include "g_coop.h"
#include "../../code/coop/coop_move.h"
#include "../cgame/cg_media.h"	// cgs: a glass brush's draw model

// Interactions across the ownership boundary (design 7, 16-19). The machine where something happens
// to an entity it does not own sends it to the owner as a game command (g_coop.cpp G_CoopSend);
// the owner applies it with the partner's puppet or replica as the cause. Entity numbers on the wire
// are already in the receiver's numbering (G_CoopWireNum).

extern void		ForceThrowClient( gentity_t *self, gentity_t *target, qboolean pull );	// wp_saber.cpp
extern void		ForceThrowObject( gentity_t *self, gentity_t *obj, qboolean pull );	// wp_saber.cpp
extern int		G_ItemPickupInto( gentity_t *item, gentity_t *other );					// g_items.cpp
extern void		G_TouchTriggers( gentity_t *ent );

static gentity_t *G_CoopLocalEnt( const char *arg, qboolean allowWorld ) {
	const int n = atoi( arg );
	if ( n == ENTITYNUM_WORLD ) {
		return allowWorld ? &g_entities[ENTITYNUM_WORLD] : NULL;
	}
	if ( n < 0 || n >= ENTITYNUM_WORLD || !g_entities[n].inuse ) {
		return NULL;
	}
	return &g_entities[n];
}

static int G_CoopWireEnt( const gentity_t *ent ) {
	return ent ? G_CoopWireNum( ent->s.number ) : ENTITYNUM_NONE;
}

// a cause we may report: ours, or none (world). A replica's damage is reported by its owner.
static qboolean g_coopRemoteHit;	// applying a partner's hit: passing it on (to the host, with the NPC) is fine

static qboolean G_CoopOurCause( const gentity_t *ent ) {
	return (qboolean)( g_coopRemoteHit || !ent || ent->s.number == ENTITYNUM_WORLD || G_CoopOwnsEnt( ent ) );
}

// ---------------------------------------------------------------- checking what the partner sends

// a refused command: values a working partner never sends (one line a second)
static void G_CoopFxRefused( const char *why ) {
	static int lastLog;
	if ( level.time - lastLog >= 1000 || level.time < lastLog ) {
		lastLog = level.time;
		gi.Printf( "COOP: %s from the partner refused: %s\n", gi.argv( 1 ), why );
	}
}

// a partner's breakable effect drawn here (one line in 5 s: a crate stack breaks into many)
static void G_CoopFxDrawn( int material ) {
	static int lastLog;
	if ( !lastLog || level.time - lastLog >= 5000 || level.time < lastLog ) {
		lastLog = level.time;
		gi.Printf( "COOP: drew the partner's %s (material %d)\n", gi.argv( 1 ), material );
	}
}

// argv first..first+2 as a vector inside +-limit (NaN and inf fail)
static qboolean G_CoopArgVec( int first, float limit, vec3_t out ) {
	for ( int i = 0; i < 3; i++ ) {
		out[i] = (float)atof( gi.argv( first + i ) );
		if ( !( fabs( out[i] ) <= limit ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

static qboolean G_CoopArgFloat( int n, float lo, float hi, float *out ) {
	*out = (float)atof( gi.argv( n ) );
	return (qboolean)( *out >= lo && *out <= hi );
}

static qboolean G_CoopArgInt( int n, int lo, int hi, int *out ) {
	*out = atoi( gi.argv( n ) );
	return (qboolean)( *out >= lo && *out <= hi );
}

#define COOP_FX_WORLD	65536.0f	// beyond any map

// ---------------------------------------------------------------- damage (design 7)

void G_CoopForwardDamage( gentity_t *targ, gentity_t *inflictor, gentity_t *attacker, const vec3_t dir,
	const vec3_t point, int damage, int dflags, int mod, int hitLoc ) {
	// no takedamage check: a replica never has it set here, the owner's G_Damage decides
	if ( !G_CoopOurCause( attacker ) || !G_CoopOurCause( inflictor ) ) {
		return;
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
		return;		// gone meanwhile, or ownership moved on (M6): the hit is lost
	}
	gentity_t *inflictor = G_CoopLocalEnt( gi.argv( 3 ), qtrue );
	gentity_t *attacker = G_CoopLocalEnt( gi.argv( 4 ), qtrue );
	const int damage = atoi( gi.argv( 5 ) );
	const int dflags = atoi( gi.argv( 6 ) );
	const int mod = atoi( gi.argv( 7 ) );
	const int hitLoc = atoi( gi.argv( 8 ) );
	const int has = atoi( gi.argv( 9 ) );
	vec3_t dir, point;
	if ( !G_CoopArgVec( 10, COOP_FX_WORLD, dir ) || !G_CoopArgVec( 13, COOP_FX_WORLD, point ) ) {
		G_CoopFxRefused( "a direction or point out of range" );
		return;
	}
	if ( targ->s.number == 0 || g_coopMode == COOP_MODE_HOST ) {
		gi.Printf( "COOP: hit on %d (%s) for %d from the partner (mod %d, %s by %s)\n", targ->s.number, targ->classname, damage, mod,
			inflictor && inflictor->classname ? inflictor->classname : "-", attacker && attacker->classname ? attacker->classname : "-" );
	}
	g_coopRemoteHit = qtrue;
	G_Damage( targ, inflictor, attacker, ( has & 1 ) ? dir : NULL, ( has & 2 ) ? point : NULL, damage, dflags, mod, hitLoc );
	g_coopRemoteHit = qfalse;
}

// ---------------------------------------------------------------- use (design 18)

qboolean G_CoopForwardUse( gentity_t *self, gentity_t *other, gentity_t *activator ) {
	if ( g_coopMode != COOP_MODE_GUEST || G_CoopOwnsEnt( self ) ) {
		return qfalse;
	}
	if ( !G_CoopOurCause( activator ) ) {
		return qtrue;	// blocked, and not ours to report
	}
	G_CoopSend( "use %d %d %d", G_CoopWireEnt( self ), G_CoopWireEnt( other ), G_CoopWireEnt( activator ) );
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
	GEntity_UseFunc( self, other, activator );
}

// ---------------------------------------------------------------- items (design 19)
// The item's owner decides (the host for map items): the partner's puppet touches it there like the
// partner's player would. Weapons are per player: each player takes every weapon once, it stays for the
// other, and only the one who took it no longer sees it. Keys go to both players, the rest to who touched it.

static byte	g_coopItemTaken[MAX_GENTITIES];	// weapon items: bit ( 1 << coop mode ) = that machine's player took it
static int	g_coopLastDropped = -1;			// testing: the last coop_dropitem, or (the receiver) the last weapon the partner decided

qboolean G_CoopSharedItem( const gitem_t *item ) {
	return (qboolean)( item->giType == IT_HOLDABLE && ( item->giTag == INV_SECURITY_KEY || item->giTag == INV_GOODIE_KEY ) );
}

// A holocron's Force goes to Kyle (the host's player), as if he had touched it, whoever did: Jan never has the Force,
// and Luke has Kyle's (design 15). In the partner's hands it was lost for both (yavin_trial: Jan took the push holocron,
// Kyle never got push, the trials need it). The partner still gets the pickup: its message and sound, and as Luke the power
// a moment before the mirroring brings it (G_CoopP2Restrict takes it from Jan again).
qboolean G_CoopKylesItem( const gitem_t *item ) {
	return (qboolean)( item->giType == IT_HOLOCRON );
}

static int G_CoopTakerBit( const gentity_t *player ) {
	return 1 << ( G_CoopOwnsEnt( player ) ? g_coopMode : G_CoopPartnerMode() );
}

static int	g_coopDropId[MAX_GENTITIES];	// dropped weapons: the pair's id (the host's entity number) + 1, 0 = none

static qboolean G_CoopPerPlayerItem( const gentity_t *item, const gentity_t *taker ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && item->item && item->item->giType == IT_WEAPON
		&& taker->s.number < MAX_CLIENTS		// an NPC picking a weapon up takes it away for both
		&& !g_coopDropId[item->s.number] );	// so does a player taking a dropped one
}

void G_CoopItemReset( int num ) {
	g_coopItemTaken[num] = 0;
	g_coopDropId[num] = 0;
}

// ---------------------------------------------------------------- dropped weapons
// An NPC's weapon drops on both machines: deaths run on the host (design 6), which sends where its copy
// fell; the guest drops its own there. Each machine runs its copy (no snapshots, COOP_OWNER_LOCAL), the
// pair shares an id. Whoever takes it, the other machine's copy goes.

qboolean G_CoopDropPaired( int num ) {
	return (qboolean)( g_coopDropId[num] != 0 );
}

void G_CoopWeaponDropped( gentity_t *dropped ) {		// host: TossClientItems
	if ( g_coopMode != COOP_MODE_HOST || !dropped || !dropped->item || !G_CoopPartnerInWorld() ) {
		return;
	}
	const int n = dropped->s.number;
	g_coopDropId[n] = n + 1;
	G_CoopSend( "drop %d %d %d %.1f %.1f %.1f %.1f %.1f %.1f", n, (int)( dropped->item - bg_itemlist ), dropped->count,
		dropped->s.pos.trBase[0], dropped->s.pos.trBase[1], dropped->s.pos.trBase[2],
		dropped->s.pos.trDelta[0], dropped->s.pos.trDelta[1], dropped->s.pos.trDelta[2] );
}

// guest: our copy of the host's dropped weapon (pair id), still where the host's fell or lies
static gentity_t *G_CoopDropCopy( gitem_t *item, int count, vec3_t origin, vec3_t velocity, int id ) {
	extern gentity_t *LaunchItem( gitem_t *item, vec3_t origin, vec3_t velocity, char *target );
	gentity_t *dropped = LaunchItem( item, origin, velocity, NULL );
	dropped->e_ThinkFunc = thinkF_NULL;	// as TossClientItems: NPC weapons stay
	dropped->nextthink = -1;
	dropped->count = count;
	if ( item->giType == IT_WEAPON && item->giTag != WP_THERMAL && item->giTag != WP_TRIP_MINE && item->giTag != WP_DET_PACK ) {
		gi.G2API_InitGhoul2Model( dropped->ghoul2, item->world_model, G_ModelIndex( item->world_model ), NULL_HANDLE, NULL_HANDLE, 0, 0 );
		dropped->s.radius = 10;
	}
	g_coopDropId[dropped->s.number] = id + 1;
	g_coopLastDropped = dropped->s.number;
	return dropped;
}

static void G_CoopCmd_Drop( void ) {		// guest
	const int id = atoi( gi.argv( 2 ) ), index = atoi( gi.argv( 3 ) );
	if ( id < 0 || id >= MAX_GENTITIES || index <= 0 || index >= bg_numItems ) {
		return;
	}
	gitem_t *item = &bg_itemlist[index];
	if ( !G_CoopFreeSlots( 1 ) ) {		// G_Spawn would stop the game: the drop is the host's only
		gi.Printf( "COOP: %s (pair %d) not dropped here, no free entity\n", item->classname, id );
		return;
	}
	vec3_t origin = { (float)atof( gi.argv( 5 ) ), (float)atof( gi.argv( 6 ) ), (float)atof( gi.argv( 7 ) ) };
	vec3_t velocity = { (float)atof( gi.argv( 8 ) ), (float)atof( gi.argv( 9 ) ), (float)atof( gi.argv( 10 ) ) };
	gentity_t *dropped = G_CoopDropCopy( item, atoi( gi.argv( 4 ) ), origin, velocity, id );
	gi.Printf( "COOP: %s dropped here as %d (pair %d)\n", item->classname, dropped->s.number, id );
}

// guest, G_Coop_ApplyEntity: a host entity takes the slot of our copy of a paired drop (the map is nearly full).
// The host sends no snapshots of it (each machine runs its own copy): freed, it would be gone for our player
// only, and the host's "dropgone" would find no copy. It moves to another slot, lying where it lay.
void G_CoopDropMove( gentity_t *old ) {
	const int id = g_coopDropId[old->s.number];
	if ( !id || !old->item ) {
		return;
	}
	if ( !G_CoopFreeSlots( 1 ) ) {		// G_Spawn would stop the game: the copy is lost for our player only
		gi.Printf( "COOP: %s (pair %d) at %d lost, no free entity\n", old->item->classname, id - 1, old->s.number );
		return;
	}
	vec3_t origin, still = { 0, 0, 0 };
	VectorCopy( old->currentOrigin, origin );
	gentity_t *copy = G_CoopDropCopy( old->item, old->count, origin, still, id - 1 );
	g_coopDropId[old->s.number] = 0;
	gi.Printf( "COOP: %s (pair %d) moved from %d to %d\n", old->item->classname, id - 1, old->s.number, copy->s.number );
}

void G_CoopDropTaken( const gentity_t *item ) {		// Touch_Item: our player took our copy
	if ( g_coopDropId[item->s.number] ) {
		G_CoopSend( "dropgone %d", g_coopDropId[item->s.number] - 1 );
	}
}

static void G_CoopCmd_DropGone( void ) {
	const int id = atoi( gi.argv( 2 ) );
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( ent->inuse && g_coopDropId[i] == id + 1 ) {
			gi.Printf( "COOP: %s (pair %d) taken by the partner\n", ent->classname, id );
			G_FreeEntity( ent );
			return;
		}
	}
}

// replication: the item's owner knows who took it (G_Coop_GetEntityExtra / G_Coop_ApplyEntity)
int G_CoopItemTakenBits( int num ) {
	return g_coopItemTaken[num];
}

void G_CoopItemSetTakenBits( int num, int bits ) {
	g_coopItemTaken[num] |= (byte)bits;	// ours may be ahead: the partner's "pickup" can come before its snapshot
	if ( bits & ( 1 << g_coopMode ) ) {
		g_coopLastDropped = num;
	}
}

qboolean G_CoopItemTakenBy( const gentity_t *item, const gentity_t *player ) {
	return (qboolean)( G_CoopPerPlayerItem( item, player ) && ( g_coopItemTaken[item->s.number] & G_CoopTakerBit( player ) ) );
}

// player took the item: *first = nobody had taken it before; qtrue = it can go (a weapon: both players have it)
qboolean G_CoopItemTake( const gentity_t *item, const gentity_t *player, qboolean *first ) {
	*first = (qboolean)( g_coopItemTaken[item->s.number] == 0 );
	if ( !G_CoopPerPlayerItem( item, player ) ) {
		return qtrue;
	}
	g_coopItemTaken[item->s.number] |= G_CoopTakerBit( player );
	return (qboolean)( g_coopItemTaken[item->s.number] == ( ( 1 << COOP_MODE_HOST ) | ( 1 << COOP_MODE_GUEST ) ) );
}

// cgame: our player took this weapon, it is gone for us
qboolean G_CoopItemHidden( int num ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && num >= 0 && num < MAX_GENTITIES && ( g_coopItemTaken[num] & ( 1 << g_coopMode ) ) );
}

void G_CoopSendPickup( const gentity_t *item ) {
	G_CoopSend( "pickup %d %d %d %d \"%s\" %d", (int)( item->item - bg_itemlist ), item->count, item->flags & FL_DROPPED_ITEM,
		item->spawnflags, item->message ? item->message : "", G_CoopWireEnt( item ) );
}

static void G_CoopCmd_Pickup( void ) {
	const int index = atoi( gi.argv( 2 ) );
	gentity_t *player = &g_entities[0];
	if ( index <= 0 || index >= bg_numItems || !player->inuse || !player->client
		|| ( player->health <= 0 && !G_CoopSharedItem( &bg_itemlist[index] ) && !G_CoopKylesItem( &bg_itemlist[index] ) ) ) {
		return;		// keys reach our player dead too (they are the team's, a revive keeps them), and so does a holocron's pickup
	}
	static gentity_t tmp;	// stands in for the host's item entity
	memset( &tmp, 0, sizeof( tmp ) );
	tmp.item = &bg_itemlist[index];
	tmp.classname = tmp.item->classname;
	tmp.s.modelindex = index;
	tmp.s.number = ENTITYNUM_NONE;
	tmp.count = atoi( gi.argv( 3 ) );
	tmp.flags = atoi( gi.argv( 4 ) );
	tmp.spawnflags = atoi( gi.argv( 5 ) );
	tmp.message = gi.argv( 6 )[0] ? G_NewString( gi.argv( 6 ) ) : NULL;
	gi.Printf( "COOP: picked up %s (the partner decided)\n", tmp.item->classname );
	if ( G_CoopKylesItem( tmp.item ) && !G_CoopP2HasForce() ) {
		G_AddEvent( player, EV_ITEM_PICKUP, index );	// Jan: the message and the sound only, no power, no datapad flash
	} else {
		G_ItemPickupInto( &tmp, player );
	}
	G_CoopP2Restrict( player );
	if ( G_CoopKylesItem( tmp.item ) ) {
		gi.Printf( "COOP: %s went to Kyle; our force known 0x%x, level %d\n", tmp.item->classname,
			player->client->ps.forcePowersKnown, player->client->ps.forcePowerLevel[tmp.item->giTag] );
	}
	const gentity_t *item = G_CoopLocalEnt( gi.argv( 7 ), qfalse );	// our replica of the partner's item
	if ( item && item->s.number >= MAX_CLIENTS && tmp.item->giType == IT_WEAPON ) {
		g_coopItemTaken[item->s.number] |= 1 << g_coopMode;	// the weapon stays for the partner only
		g_coopLastDropped = item->s.number;
	}
}

// ---------------------------------------------------------------- shield and ammo stations
// The stations are map entities (the host's): the partner's use reaches them through its puppet here
// (G_CoopCmd_Use). The puppet's armor and ammo are the partner's, replicated: they are raised here too, so the
// station's next tick sees them until the partner's next snapshot, and the partner's player gets the same.

void G_CoopStationGive( const gentity_t *player, int armor, int blaster, int powerCell, int metalBolts ) {
	if ( g_coopMode == COOP_MODE_SOLO || !player || G_CoopOwnsEnt( player ) ) {
		return;		// our own player: the station gave it already
	}
	if ( armor > 0 || blaster > 0 || powerCell > 0 || metalBolts > 0 ) {
		G_CoopSend( "sgive %d %d %d %d", armor, blaster, powerCell, metalBolts );
	}
}

static void G_CoopCmd_StationGive( void ) {
	gentity_t *player = &g_entities[0];
	if ( !player->inuse || !player->client || player->health <= 0 ) {
		return;
	}
	playerState_t *ps = &player->client->ps;
	const int armor = atoi( gi.argv( 2 ) );
	if ( armor > 0 ) {
		ps->stats[STAT_ARMOR] += armor;
		if ( ps->stats[STAT_ARMOR] > 100 ) {	// the station's max (g_misc.cpp shield_power_converter_use)
			ps->stats[STAT_ARMOR] = 100;
		}
		ps->powerups[PW_BATTLESUIT] = Q3_INFINITE;
	}
	const int ammoTypes[3] = { AMMO_BLASTER, AMMO_POWERCELL, AMMO_METAL_BOLTS };
	for ( int i = 0; i < 3; i++ ) {
		const int add = atoi( gi.argv( 3 + i ) );
		if ( add > 0 ) {
			ps->ammo[ammoTypes[i]] += add;
			if ( ps->ammo[ammoTypes[i]] > ammoData[ammoTypes[i]].max ) {
				ps->ammo[ammoTypes[i]] = ammoData[ammoTypes[i]].max;
			}
		}
	}
	static int lastLog;		// a station gives every 100 ms: one line a second
	if ( level.time - lastLog >= 1000 || level.time < lastLog ) {
		lastLog = level.time;
		gi.Printf( "COOP: station gave our player %s %s %s %s\n", gi.argv( 2 ), gi.argv( 3 ), gi.argv( 4 ), gi.argv( 5 ) );
	}
}

// ---------------------------------------------------------------- breakables' chunks, explosions and glass
// misc_model_breakable_die, funcBBrushDie and their pain draw chunks and explosions, funcGlassDie its shards,
// straight through cgame (CG_Chunks, CG_MiscModelExplosion, CG_DoGlass), not as events: only the machine where
// the breakable broke (its owner, the host for map entities) showed them. The breaking machine sends them, the
// partner draws the same. Model indexes (customChunk, a glass brush's inline model) match: both load the same
// map and the host's configstrings are the guest's.

extern void CG_Chunks( int owner, vec3_t origin, const vec3_t normal, const vec3_t mins, const vec3_t maxs,
	float speed, int numChunks, material_t chunkType, int customChunk, float baseScale );
extern void CG_MiscModelExplosion( vec3_t mins, vec3_t maxs, int size, material_t chunkType );
extern void CG_DoGlass( vec3_t verts[4], vec3_t normal, vec3_t dmgPt, vec3_t dmgDir, float dmgRadius );
extern void cgi_R_GetBModelVerts( int bmodelIndex, vec3_t *verts, vec3_t normal );
extern cgs_t cgs;

void G_CoopSendChunks( int owner, const vec3_t origin, const vec3_t normal, const vec3_t mins, const vec3_t maxs,
	float speed, int numChunks, int chunkType, int customChunk, float baseScale ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	G_CoopSend( "fxchunks %d %.1f %.1f %.1f %.3f %.3f %.3f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %d %d %d %.4f",
		G_CoopWireNum( owner ), origin[0], origin[1], origin[2], normal[0], normal[1], normal[2],
		mins[0], mins[1], mins[2], maxs[0], maxs[1], maxs[2], speed, numChunks, chunkType, customChunk, baseScale );
}

void G_CoopSendExplosion( const vec3_t mins, const vec3_t maxs, int size, int chunkType ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	G_CoopSend( "fxexplode %.1f %.1f %.1f %.1f %.1f %.1f %d %d", mins[0], mins[1], mins[2], maxs[0], maxs[1], maxs[2], size, chunkType );
}

void G_CoopSendGlass( int bmodel, const vec3_t dmgPt, const vec3_t dmgDir, float dmgRadius ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	G_CoopSend( "fxglass %d %.1f %.1f %.1f %.3f %.3f %.3f %.1f", bmodel, dmgPt[0], dmgPt[1], dmgPt[2],
		dmgDir[0], dmgDir[1], dmgDir[2], dmgRadius );
}

static void G_CoopCmd_FxChunks( void ) {
	vec3_t origin, normal, mins, maxs;
	int owner, numChunks, chunkType, customChunk;
	float speed, baseScale;
	if ( gi.argc() != 20 ) {
		G_CoopFxRefused( "argument count" );
		return;
	}
	if ( !G_CoopArgInt( 2, 0, ENTITYNUM_WORLD, &owner ) || !G_CoopArgVec( 3, COOP_FX_WORLD, origin )
		|| !G_CoopArgVec( 6, 1.5f, normal ) || !G_CoopArgVec( 9, COOP_FX_WORLD, mins ) || !G_CoopArgVec( 12, COOP_FX_WORLD, maxs )
		|| !G_CoopArgFloat( 15, 0, 5000, &speed ) || !G_CoopArgInt( 16, 0, 512, &numChunks )
		|| !G_CoopArgInt( 17, MAT_METAL, NUM_MATERIALS - 1, &chunkType ) || !G_CoopArgInt( 18, -1, MAX_MODELS - 1, &customChunk )
		|| !G_CoopArgFloat( 19, -1000, 1000, &baseScale ) ) {
		G_CoopFxRefused( "a value out of range" );
		return;
	}
	if ( chunkType == MAT_NONE ) {
		return;		// CG_Chunks draws nothing for it
	}
	// owner: the sound's entity. A breakable freed here already still has its last place in the sound system.
	CG_Chunks( owner, origin, normal, mins, maxs, speed, numChunks, (material_t)chunkType, customChunk, baseScale );
	G_CoopFxDrawn( chunkType );
}

static void G_CoopCmd_FxExplode( void ) {
	vec3_t mins, maxs;
	int size, chunkType;
	if ( gi.argc() != 10 ) {
		G_CoopFxRefused( "argument count" );
		return;
	}
	if ( !G_CoopArgVec( 2, COOP_FX_WORLD, mins ) || !G_CoopArgVec( 5, COOP_FX_WORLD, maxs ) || !G_CoopArgInt( 8, 0, 2, &size )
		|| !G_CoopArgInt( 9, MAT_METAL, NUM_MATERIALS - 1, &chunkType ) ) {	// MAT_NONE still explodes (only CG_Chunks skips it)
		G_CoopFxRefused( "a value out of range" );
		return;
	}
	CG_MiscModelExplosion( mins, maxs, size, (material_t)chunkType );
	G_CoopFxDrawn( chunkType );
}

static void G_CoopCmd_FxGlass( void ) {
	vec3_t verts[4], normal, dmgPt, dmgDir;
	int bmodel;
	float dmgRadius;
	if ( gi.argc() != 10 ) {
		G_CoopFxRefused( "argument count" );
		return;
	}
	if ( !G_CoopArgInt( 2, 1, cgs.numInlineModels - 1, &bmodel ) || !cgs.inlineDrawModel[bmodel]
		|| !G_CoopArgVec( 3, COOP_FX_WORLD, dmgPt ) || !G_CoopArgVec( 6, COOP_FX_WORLD, dmgDir )
		|| !G_CoopArgFloat( 9, 0, 4096, &dmgRadius ) ) {
		G_CoopFxRefused( "a value out of range" );
		return;
	}
	cgi_R_GetBModelVerts( cgs.inlineDrawModel[bmodel], verts, normal );	// as funcGlassDie: our copy of the same brush
	CG_DoGlass( verts, normal, dmgPt, dmgDir, dmgRadius );
	G_CoopFxDrawn( MAT_GLASS );
}

// ---------------------------------------------------------------- scripts' voice lines (issue #12)
// A script's line (Q3_PlaySound on CHAN_VOICE*: every cutscene's dialogue) is a straight cgi_S_StartSound on the
// host, not an event, and the guest runs no ICARUS: the guest heard none of it (only its subtitle, a forwarded
// "ct"). The mouths stood still there too, because lip sync is the sound system's volume of the voice playing on
// the speaker's entity (s_entityWavVol, gi.VoiceVolume, CG_G2PlayerHeadAnims). The host sends each line, the guest
// plays it on its copy of the same entity.

extern void CG_TryPlayCustomSound( vec3_t origin, int entityNum, soundChannel_t channel, const char *soundName, int customSoundSet );

void G_CoopSendVoice( const gentity_t *ent, int channel, const char *soundPath ) {
	if ( g_coopMode != COOP_MODE_HOST || !ent || !soundPath || !soundPath[0] || strchr( soundPath, '"' ) ) {
		return;
	}
	G_CoopSend( "voice %d %d \"%s\"", G_CoopWireNum( ent->s.number ), channel, soundPath );
}

static void G_CoopCmd_Voice( void ) {
	int entNum, channel;
	if ( g_coopMode != COOP_MODE_GUEST ) {
		return;		// only the host runs scripts
	}
	if ( gi.argc() != 5 ) {
		G_CoopFxRefused( "argument count" );
		return;
	}
	const char *name = gi.argv( 4 );
	if ( !G_CoopArgInt( 2, 0, ENTITYNUM_WORLD - 1, &entNum ) || !G_CoopArgInt( 3, 0, CHAN_VOICE_GLOBAL, &channel )
		|| ( channel != CHAN_VOICE && channel != CHAN_VOICE_ATTEN && channel != CHAN_VOICE_GLOBAL )
		|| !name[0] || strlen( name ) >= MAX_QPATH || strstr( name, ".." ) || strchr( name, '\\' ) || name[0] == '/' ) {
		G_CoopFxRefused( "a value out of range" );
		return;
	}
	// entNum is already in our numbering: 1 is the host's player (its puppet here). The sound goes on entNum, not
	// on ent->s.number: a slot we have not filled yet (a replica the next snapshot brings) has s.number 0 or
	// ENTITYNUM_NONE.
	const gentity_t *ent = &g_entities[entNum];
	int playChannel = channel;
	if ( ent->inuse ) {
		cgi_S_UpdateEntityPosition( entNum, ent->currentOrigin );
	} else {
		playChannel = CHAN_VOICE_GLOBAL;	// no place for it yet: heard anyway, and its lips move once it is here
	}
	// The host's player is the host's listener, so the host heard that line at full volume wherever it stood (a
	// briefing, a comm call). Here its puppet says it on the unattenuated global voice channel: as loud, and the
	// puppet's mouth still moves (any voice channel drives the lips).
	if ( entNum == 1 ) {
		playChannel = CHAN_VOICE_GLOBAL;
	}
	// G_SoundOnEnt without G_SoundIndex: a sound configstring made here would be ours only
	if ( name[0] == '*' ) {
		CG_TryPlayCustomSound( NULL, entNum, (soundChannel_t)playChannel, name, -1 );
	} else {
		const sfxHandle_t sound = cgi_S_RegisterSound( name );
		if ( sound ) {
			cgi_S_StartSound( NULL, entNum, playChannel, sound );
		}
	}
	static int lastLog;		// a cutscene is a line every few seconds: one log line in 10 s
	if ( !lastLog || level.time - lastLog >= 10000 || level.time < lastLog ) {
		lastLog = level.time;
		gi.Printf( "COOP: the host's voice line %s on entity %d (channel %d%s)\n", name, entNum, playChannel,
			ent->inuse ? "" : ", not here yet" );
	}
}

// ---------------------------------------------------------------- keys: the team's (design 19)
// Every key either player takes is the team's: each machine's player (entity 0) holds all of them, and a
// lock either player opens takes the key from both. The partner's puppet holds none, so a lock the
// partner's use reaches here (panels and goodie doors are map entities: the host's) checks our player's.

gentity_t *G_CoopKeyHolder( gentity_t *activator ) {
	if ( g_coopMode != COOP_MODE_SOLO && G_IsPlayer( activator ) && g_entities[0].inuse && g_entities[0].client ) {
		return &g_entities[0];
	}
	return activator;
}

void G_CoopKeyTaken( const char *keyname, const gentity_t *body ) {	// our player got this key from body ("goodie": a supply key)
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	gi.Printf( "COOP: our player holds key %s now, the partner's too\n", keyname );
	G_CoopSend( "keygive \"%s\" %d", keyname, G_CoopWireEnt( body ) );
}

// host, a guest that came without its carried state (late join, load): its keys are the host player's, by name
void G_CoopSendKeys( void ) {
	const gclient_t *cl = g_entities[0].client;
	if ( g_coopMode != COOP_MODE_HOST || !cl ) {
		return;
	}
	char names[MAX_SECURITY_KEYS * ( MAX_SECURITY_KEY_MESSSAGE + 3 ) + 1] = "";
	for ( int i = 0; i < MAX_SECURITY_KEYS; i++ ) {
		if ( cl->ps.security_key_message[i][0] ) {
			Q_strcat( names, sizeof( names ), va( " \"%s\"", cl->ps.security_key_message[i] ) );
		}
	}
	gi.Printf( "COOP: the guest gets our keys:%s (%d supply)\n", names[0] ? names : " none", cl->ps.inventory[INV_GOODIE_KEY] );
	G_CoopSend( "keyset %d%s", cl->ps.inventory[INV_GOODIE_KEY], names );
}

void G_CoopKeyUsed( const char *keyname ) {		// a lock took it from our player
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	gi.Printf( "COOP: key %s used, gone for both players\n", keyname );
	G_CoopSend( "keytake \"%s\"", keyname );
}

static void G_CoopCmd_Key( void ) {
	extern qboolean INV_GoodieKeyGive( gentity_t *target );
	extern qboolean INV_GoodieKeyTake( gentity_t *target );
	extern qboolean INV_SecurityKeyGive( gentity_t *target, const char *keyname );
	extern void INV_SecurityKeyTake( gentity_t *target, const char *keyname );
	gentity_t *player = &g_entities[0];
	const char *keyname = gi.argv( 2 );
	if ( !player->inuse || !player->client || !keyname[0] ) {
		return;
	}
	if ( !Q_stricmp( gi.argv( 1 ), "keyset" ) ) {		// guest: the host's keys replace ours (argv 2: supply keys, then the names)
		playerState_t *ps = &player->client->ps;
		memset( ps->security_key_message, 0, sizeof( ps->security_key_message ) );
		ps->inventory[INV_SECURITY_KEY] = 0;
		ps->inventory[INV_GOODIE_KEY] = atoi( keyname );
		for ( int i = 3; i < gi.argc(); i++ ) {
			INV_SecurityKeyGive( player, gi.argv( i ) );
		}
		gi.Printf( "COOP: our keys set from the host's: %d security, %d supply\n", ps->inventory[INV_SECURITY_KEY],
			ps->inventory[INV_GOODIE_KEY] );
		return;
	}
	const qboolean goodie = (qboolean)( Q_stricmp( keyname, "goodie" ) == 0 );
	if ( !Q_stricmp( gi.argv( 1 ), "keygive" ) ) {
		const qboolean given = goodie ? INV_GoodieKeyGive( player ) : INV_SecurityKeyGive( player, keyname );
		gentity_t *body = G_CoopLocalEnt( gi.argv( 3 ), qfalse );	// our copy of the body it came from
		// only a dead NPC holding no other key (no argv 3 is atoi( "" ) = 0: our own player). A replica built here
		// (G_CoopSpawnReplica) has no message: it never had the key sleeve on, turning it off does nothing
		const qboolean hand = (qboolean)( body && body->NPC && body->client && body->s.number >= MAX_CLIENTS && body->health <= 0
			&& ( !body->message || !Q_stricmp( body->message, keyname ) ) && body->ghoul2.size() && body->playerModel >= 0 );
		if ( hand ) {
			gi.G2API_SetSurfaceOnOff( &body->ghoul2[body->playerModel], "l_arm_key", 0x00000002 );	// as NPC_Touch
			body->message = NULL;
		}
		gi.Printf( "COOP: the partner took key %s, %s%s\n", keyname, given ? "our player holds it too" : "no room for it here",
			hand ? va( ", gone from body %d's hand here", body->s.number ) : "" );
	} else {
		if ( goodie ) {
			INV_GoodieKeyTake( player );
		} else {
			INV_SecurityKeyTake( player, keyname );
		}
		gi.Printf( "COOP: the partner used key %s, gone here too (%d left)\n", keyname,
			player->client->ps.inventory[goodie ? INV_GOODIE_KEY : INV_SECURITY_KEY] );
	}
}

int G_CoopLastDroppedItem( void ) {
	return g_coopLastDropped;
}

// console: coop_dropitem <classname> <x> <y> <z> - drop an item of ours there (testing; coop_entinfo -1 shows it)
void G_CoopDropItem_f( void ) {
	extern gentity_t *LaunchItem( gitem_t *item, vec3_t origin, vec3_t velocity, char *target );
	gitem_t *item = gi.argc() == 5 ? FindItem( gi.argv( 1 ) ) : NULL;
	if ( !item ) {
		gi.Printf( "usage: coop_dropitem <classname> <x> <y> <z>\n" );
		return;
	}
	vec3_t origin = { (float)atof( gi.argv( 2 ) ), (float)atof( gi.argv( 3 ) ), (float)atof( gi.argv( 4 ) ) };
	vec3_t velocity = { 0, 0, 0 };
	gentity_t *ent = LaunchItem( item, origin, velocity, NULL );
	ent->e_ThinkFunc = thinkF_NULL;		// stays until taken
	g_coopLastDropped = ent->s.number;
	gi.Printf( "COOP: dropped %s as entity %d\n", item->classname, ent->s.number );
}

// console: coop_goto <entity, -1: the last dropped item> - our player jumps there (testing)
void G_CoopGoto_f( void ) {
	const int num = atoi( gi.argv( 1 ) ) < 0 ? g_coopLastDropped : atoi( gi.argv( 1 ) );
	gentity_t *player = &g_entities[0];
	if ( gi.argc() != 2 || num < 0 || num >= MAX_GENTITIES || !g_entities[num].inuse || !player->client ) {
		gi.Printf( "usage: coop_goto <entity, -1: the last dropped item>\n" );
		return;
	}
	vec3_t origin;
	VectorCopy( g_entities[num].currentOrigin, origin );
	origin[2] += 24;
	gi.Printf( "COOP: going to %d (%s)\n", num, g_entities[num].classname );
	TeleportPlayer( player, origin, player->client->ps.viewangles );
}

// ---------------------------------------------------------------- force push / pull (design 7)

qboolean G_CoopForwardThrow( gentity_t *self, gentity_t *target, qboolean pull ) {
	if ( g_coopMode == COOP_MODE_SOLO || G_CoopOwnsEnt( target ) ) {
		return qfalse;
	}
	G_CoopSend( "fthrow %d %d %d", G_CoopWireEnt( self ), G_CoopWireEnt( target ), pull ? 1 : 0 );
	return qtrue;
}

static void G_CoopCmd_Throw( void ) {
	gentity_t *self = G_CoopLocalEnt( gi.argv( 2 ), qfalse );
	gentity_t *target = G_CoopLocalEnt( gi.argv( 3 ), qfalse );
	if ( !self || !self->client || !target || !G_CoopOwnsEnt( target ) ) {
		return;
	}
	const qboolean pull = (qboolean)( atoi( gi.argv( 4 ) ) != 0 );
	if ( !target->client ) {
		// the slot may have been freed and reused since the partner chose it: take only what a toss can move
		if ( target->s.eFlags & ( EF_MISSILE_STICK | EF_NODRAW ) ) {
			return;
		}
		if ( target->s.eType == ET_MISSILE && target->s.weapon != WP_THERMAL ) {
			return;
		}
		if ( !pull && ( target->flags & FL_FORCE_PULLABLE_ONLY ) ) {
			return;
		}
		if ( target->item && target->item->giTag == INV_SECURITY_KEY && ( !pull || !G_IsPlayer( self ) ) ) {
			return;	// a key moves only by a player's pull, as on the pusher's side
		}
	}
	if ( target->client ) {
		ForceThrowClient( self, target, pull );
	} else if ( target->s.eType == ET_MISSILE || target->s.eType == ET_ITEM || target->e_ThinkFunc == thinkF_G_RunObject
		|| ( target->classname && !Q_stricmp( target->classname, "limb" ) ) ) {
		ForceThrowObject( self, target, pull );	// the partner's machine chose it (a key: only its player's pull)
	}
}

// ---------------------------------------------------------------- alerts (M7: the AI hears and sees both players)

#define COOP_ALERT_INTERVAL_MS	100

void G_CoopForwardAlert( int type, const gentity_t *owner, const vec3_t pos, float radius, int alertLevel, float extra ) {
	static int lastSent[2], lastLevel[2];
	if ( owner != &g_entities[0] || !G_CoopPartnerInWorld() || type < 0 || type > 1 ) {
		return;
	}
	if ( alertLevel < AEL_DANGER && alertLevel <= lastLevel[type] && level.time - lastSent[type] < COOP_ALERT_INTERVAL_MS
		&& level.time >= lastSent[type] ) {
		return;		// footsteps and the like: a few per second is enough (a shot after a step still goes)
	}
	lastSent[type] = level.time;
	lastLevel[type] = alertLevel;
	G_CoopSend( "alert %d %.0f %.0f %.0f %.0f %d %.2f", type, pos[0], pos[1], pos[2], radius, alertLevel, extra );
}

extern void AddSoundEvent( gentity_t *owner, vec3_t position, float radius, alertEventLevel_e alertLevel, qboolean needLOS );
extern void AddSightEvent( gentity_t *owner, vec3_t position, float radius, alertEventLevel_e alertLevel, float addLight );

static void G_CoopCmd_Alert( void ) {
	gentity_t *puppet = G_PlayerNum( 1 );
	if ( !puppet ) {
		return;
	}
	vec3_t pos;
	for ( int i = 0; i < 3; i++ ) {
		pos[i] = atof( gi.argv( 3 + i ) );
	}
	const float radius = atof( gi.argv( 6 ) );
	const alertEventLevel_e alertLevel = (alertEventLevel_e)atoi( gi.argv( 7 ) );
	const float extra = atof( gi.argv( 8 ) );
	if ( atoi( gi.argv( 2 ) ) == AET_SOUND ) {
		AddSoundEvent( puppet, pos, radius, alertLevel, (qboolean)( extra != 0.0f ) );
	} else {
		AddSightEvent( puppet, pos, radius, alertLevel, extra );
	}
}

// ---------------------------------------------------------------- the partner in our world

// An enemy NPC that runs here and stands against the partner's puppet takes it as its enemy, as SP's player does by
// walking into one (ClientImpacts -> NPC_Touch, no sight, light or look-for-enemies needed: it wakes the trooper a
// script holds still). The puppet has no pmove here, and the NPC's own move only touches it when it walks into it,
// so a trooper that stands there never heard of the partner at its elbow (issue #3, kejim_base). Only the bump at an
// enemy: an ally's touch (touchedByPlayer) is left to its own moves. absmin/absmax are a unit larger than the body:
// beside it counts, as the pmove's touch.
static void G_CoopPuppetBumpsNpc( gentity_t *puppet, gentity_t *hit ) {
	if ( !hit->inuse || hit == puppet || !hit->NPC || !hit->client || hit->health <= 0 || hit->e_TouchFunc != touchF_NPC_Touch
		|| !G_CoopRunsLocally( hit ) || hit->client->enemyTeam != puppet->client->playerTeam || hit->enemy == puppet ) {
		return;
	}
	trace_t trace;
	memset( &trace, 0, sizeof( trace ) );
	GEntity_TouchFunc( hit, puppet, &trace );
	if ( hit->enemy == puppet ) {
		gi.Printf( "COOP: npc %d (%s) bumped into the partner: enemy the partner\n", hit->s.number, hit->NPC_type ? hit->NPC_type : hit->classname );
	}
}

// host: logical triggers react to the guest's puppet like to a player (design 17); the guest runs
// the physical ones (push, teleport, hurt) for its own player. The guest owns the items dropped by
// the NPCs that ran on it: the host's player takes them through its puppet there (design 19).
void G_CoopRunPuppet( gentity_t *ent ) {
	if ( g_coopMode == COOP_MODE_SOLO || ent->s.number != 1 || !ent->client || ent->health <= 0 ) {
		return;
	}
	if ( g_coopMode == COOP_MODE_HOST ) {
		// only cgame sets it, while it draws the puppet: not before, in a video, while hidden, nor while our player
		// is somewhere else (out of our PVS). It kept the value of wherever we last saw the partner, and the AI's
		// stealth check (NPC_CheckEnemyStealth: "too dark") ignored the partner lit up next to it. So every frame,
		// the same value as CG_GetPlayerLightLevel; cgame sets the same when it draws the puppet.
		vec3_t ambient = { 0 }, directed, lightDir;
		cgi_R_GetLighting( ent->currentOrigin, ambient, directed, lightDir );
		ent->lightLevel = directed[0] > directed[1] ? directed[0] : directed[1];
		if ( directed[2] > ent->lightLevel ) {
			ent->lightLevel = directed[2];
		}
		if ( ent->client->ps.weapon == WP_SABER && ent->client->ps.saberLength > 0 && ent->client->ps.saberLengthMax > 0 ) {
			ent->lightLevel += ( ent->client->ps.saberLength / ent->client->ps.saberLengthMax ) * 200;
		}
		G_TouchTriggers( ent );
		gentity_t *beside[MAX_GENTITIES];
		const int numNear = gi.EntitiesInBox( ent->absmin, ent->absmax, beside, MAX_GENTITIES );
		for ( int i = 0; i < numNear; i++ ) {
			G_CoopPuppetBumpsNpc( ent, beside[i] );
		}
		return;
	}
	gentity_t *touch[MAX_GENTITIES];
	const int num = gi.EntitiesInBox( ent->absmin, ent->absmax, touch, MAX_GENTITIES );
	for ( int i = 0; i < num; i++ ) {
		gentity_t *hit = touch[i];
		G_CoopPuppetBumpsNpc( ent, hit );
		if ( hit->inuse && hit->s.eType == ET_ITEM && hit->e_TouchFunc == touchF_Touch_Item && G_CoopOwnsEnt( hit ) ) {
			GEntity_TouchFunc( hit, ent, NULL );
		}
	}
}

// The partner moves its bodies (its player, the NPCs it runs) without our collision: with the delay one
// can end up inside ours. A full overlap blocks every move of both (each trace starts and ends inside),
// so for our own pmove a partner body we already are inside is not solid until we are apart.
// A player and an NPC (judged): inside, not touching. absmin/absmax are a unit larger than the body, so
// EntitiesInBox also finds a body right beside ours, and one that was walked into (the AT-ST into a player it stood
// beside, artus_topside). Exactly on a body's side counts as inside (a trace from there is stuck). And never deeper
// along the axis we are inside it least (up a slope under the AT-ST's foot a little): that part of a move is taken
// back. A hair inside (a few units) we step out instead, and it stays solid (the AT-ST then stands on a player and
// crushes him, as in SP). Our player and an NPC that both run here can be inside each other too (a hand-over of an
// NPC that was inside us, a revive onto the partner next to one): SP never has that, and nothing else parts them,
// so the same goes for them.
// The two players, two NPCs, and a corpse's move (not judged): a partner body found is not solid, as before.
// No guest in the world: a player and an NPC are left alone, as in SP.
static gentity_t	*g_coopUnstuck[16];
static int			g_coopUnstuckContents[16];
static qboolean		g_coopUnstuckJudged[16];	// a player and an NPC: the move may not take us deeper
static float		g_coopUnstuckDepth[16];		// our overlap on its axis before the move
static int			g_coopUnstuckAxis[16];
static int			g_coopNumUnstuck;
static gentity_t	*g_coopUnstickEnt;
static vec3_t		g_coopUnstickFrom;

// ent standing at org and hit: the axis ent is inside hit least on, and the overlap on an axis
static void G_CoopBodyBoxes( const gentity_t *ent, const vec3_t org, const gentity_t *hit, vec3_t amins, vec3_t amaxs, vec3_t bmins, vec3_t bmaxs ) {
	VectorAdd( org, ent->mins, amins );
	VectorAdd( org, ent->maxs, amaxs );
	VectorAdd( hit->currentOrigin, hit->mins, bmins );
	VectorAdd( hit->currentOrigin, hit->maxs, bmaxs );
}

static int G_CoopBodyAxis( const gentity_t *ent, const vec3_t org, const gentity_t *hit ) {
	vec3_t amins, amaxs, bmins, bmaxs;
	G_CoopBodyBoxes( ent, org, hit, amins, amaxs, bmins, bmaxs );
	return CoopMove_BoxDepthAxis( amins, amaxs, bmins, bmaxs );
}

static float G_CoopBodyOverlap( const gentity_t *ent, const vec3_t org, const gentity_t *hit, int axis ) {
	vec3_t amins, amaxs, bmins, bmaxs;
	G_CoopBodyBoxes( ent, org, hit, amins, amaxs, bmins, bmaxs );
	return CoopMove_BoxOverlap( amins, amaxs, bmins, bmaxs, axis );
}

static const char *G_CoopBodyName( const gentity_t *ent ) {
	if ( ent->s.number == 0 ) {
		return "our player";
	}
	if ( ent->s.number == 1 ) {
		return "the partner";
	}
	return va( "npc %d (%s)", ent->s.number, ent->NPC_type ? ent->NPC_type : ent->classname );
}

// a player and an NPC inside each other (inside), or touching where the partner runs one of them (the body that was
// walked into before): said once every 5 s per NPC
static void G_CoopLogInside( const gentity_t *ent, const gentity_t *hit, float depth, qboolean inside ) {
	static int lastLog[2][MAX_GENTITIES];
	const gentity_t *npc = ent->s.number < MAX_CLIENTS ? hit : ent;
	if ( hit->health <= 0 || !( ent->contents & CONTENTS_BODY ) ) {
		return;		// a body that is dead (a corpse the AT-ST stands in after a crush): not logged
	}
	if ( !inside && ( depth < -1.0f || G_CoopRunsLocally( hit ) ) ) {
		return;		// apart, or the old rule would not have opened it either
	}
	const int n = npc->s.number;
	int *last = &lastLog[inside][n];
	if ( *last && level.time >= *last && level.time - *last < 5000 ) {
		return;
	}
	*last = level.time;
	char who[64];
	Q_strncpyz( who, G_CoopBodyName( ent ), sizeof( who ) );
	if ( !inside ) {
		gi.Printf( "COOP: %s touches %s (by %.1f): solid to it\n", who, G_CoopBodyName( hit ), depth );
		return;
	}
	gi.Printf( "COOP: %s at %.0f %.0f %.0f is inside %s at %.0f %.0f %.0f by %.1f (the NPC runs %s): it may move out, not in\n",
		who, ent->client->ps.origin[0], ent->client->ps.origin[1], ent->client->ps.origin[2], G_CoopBodyName( hit ),
		hit->currentOrigin[0], hit->currentOrigin[1], hit->currentOrigin[2], depth, G_CoopRunsLocally( npc ) ? "here" : "on the partner" );
}

// ent a hair inside hit: step it out along axis, away from hit's middle, when the way there is clear. Never up onto
// a body of its own team (stock: an AT-ST does not step up onto allies, bg_slidemove.cpp)
static qboolean G_CoopNudgeOut( gentity_t *ent, gentity_t *hit, int axis, float depth ) {
	vec3_t to;
	VectorCopy( ent->client->ps.origin, to );
	const float ours = ent->client->ps.origin[axis] + ( ent->mins[axis] + ent->maxs[axis] ) * 0.5f;
	const float its = hit->currentOrigin[axis] + ( hit->mins[axis] + hit->maxs[axis] ) * 0.5f;
	const float dir = ours >= its ? 1.0f : -1.0f;
	if ( axis == 2 && dir > 0 && ent->client->playerTeam == hit->client->playerTeam ) {
		return qfalse;
	}
	to[axis] += dir * ( ( depth > 0 ? depth : 0 ) + COOP_UNSTICK_NUDGE_GAP );
	const int contents = hit->contents;
	hit->contents &= ~CONTENTS_BODY;
	trace_t tr;
	gi.trace( &tr, ent->client->ps.origin, ent->mins, ent->maxs, to, ent->s.number, ent->clipmask, G2_NOCOLLIDE, 0 );
	hit->contents = contents;
	if ( tr.startsolid || tr.allsolid || tr.fraction < 1.0f ) {
		return qfalse;
	}
	gi.trace( &tr, to, ent->mins, ent->maxs, to, ent->s.number, ent->clipmask, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.allsolid ) {
		return qfalse;
	}
	static int lastLog;
	if ( !lastLog || level.time < lastLog || level.time - lastLog >= 5000 ) {
		lastLog = level.time;
		char who[64];
		Q_strncpyz( who, G_CoopBodyName( ent ), sizeof( who ) );
		gi.Printf( "COOP: %s was %.1f inside %s, stepped out\n", who, depth, G_CoopBodyName( hit ) );
	}
	VectorCopy( to, ent->client->ps.origin );
	return qtrue;
}

void G_CoopUnstickBegin( gentity_t *ent ) {
	g_coopNumUnstuck = 0;
	g_coopUnstickEnt = NULL;
	if ( g_coopMode == COOP_MODE_SOLO || !ent->client || !ent->linked ) {
		return;
	}
	const qboolean partnerIn = G_CoopPartnerInWorld();
	if ( !( ent->clipmask & CONTENTS_BODY ) || ent->client->ps.pm_type == PM_NOCLIP ) {
		return;		// bodies are no obstacle to this move anyway (a script's walk-through, noclip)
	}
	gentity_t *touch[MAX_GENTITIES];
	const int num = gi.EntitiesInBox( ent->absmin, ent->absmax, touch, MAX_GENTITIES );
	for ( int i = 0; i < num && g_coopNumUnstuck < (int)ARRAY_LEN( g_coopUnstuck ); i++ ) {
		gentity_t *hit = touch[i];
		if ( hit == ent || !hit->client || !( hit->contents & CONTENTS_BODY ) ) {
			continue;
		}
		float depth = 0;
		int axis = 0;
		const qboolean judged = (qboolean)( ( ent->s.number < MAX_CLIENTS ) != ( hit->s.number < MAX_CLIENTS ) && ent->health > 0 );
		if ( !judged ) {
			// the two players (the bots share waypoints, lifts and narrow ways), two NPCs, a corpse: as before
			if ( G_CoopRunsLocally( hit ) ) {
				continue;
			}
		} else {
			if ( !partnerIn || ( G_CoopRunsLocally( hit ) && ent->s.number != 0 && hit->s.number != 0 ) ) {
				continue;		// no guest in the world, or both run here and neither is our player: as in SP
			}
			axis = G_CoopBodyAxis( ent, ent->client->ps.origin, hit );
			depth = G_CoopBodyOverlap( ent, ent->client->ps.origin, hit, axis );
			if ( !CoopMove_UnstickFrom( depth ) ) {
				G_CoopLogInside( ent, hit, depth, qfalse );
				continue;		// beside it, touching: solid
			}
			if ( CoopMove_UnstickNudge( depth ) && G_CoopNudgeOut( ent, hit, axis, depth ) ) {
				continue;		// it stays solid: the AT-ST steps onto a player, a player walks round it, as in SP
			}
			if ( CoopMove_UnstickStandsOn( axis, ent->client->ps.origin[2] + ( ent->mins[2] + ent->maxs[2] ) * 0.5f,
				hit->currentOrigin[2] + ( hit->mins[2] + hit->maxs[2] ) * 0.5f, depth ) ) {
				continue;		// just above it, not in it: we stand on it (the AT-ST crushes it, as in SP)
			}
			G_CoopLogInside( ent, hit, depth, qtrue );
		}
		g_coopUnstuck[g_coopNumUnstuck] = hit;
		g_coopUnstuckJudged[g_coopNumUnstuck] = judged;
		g_coopUnstuckDepth[g_coopNumUnstuck] = depth;
		g_coopUnstuckAxis[g_coopNumUnstuck] = axis;
		g_coopUnstuckContents[g_coopNumUnstuck++] = hit->contents;
		hit->contents &= ~CONTENTS_BODY;
	}
	if ( g_coopNumUnstuck ) {
		g_coopUnstickEnt = ent;
		VectorCopy( ent->client->ps.origin, g_coopUnstickFrom );
	}
}

// the part of the move that took us deeper into a judged body (along the axis we are inside it least) is taken back,
// and our speed along it stopped; the rest of the move (and gravity) stays. When the way back to that is not clear,
// the whole move is
void G_CoopUnstickEnd( void ) {
	gentity_t *ent = g_coopUnstickEnt;
	int back[3] = { 0, 0, 0 };
	qboolean any = qfalse;
	for ( int i = 0; ent && i < g_coopNumUnstuck; i++ ) {
		if ( g_coopUnstuckJudged[i] && CoopMove_UnstickDeeper( g_coopUnstuckAxis[i], g_coopUnstuckDepth[i],
			G_CoopBodyOverlap( ent, ent->client->ps.origin, g_coopUnstuck[i], g_coopUnstuckAxis[i] ) ) ) {
			back[g_coopUnstuckAxis[i]] = 1;
			any = qtrue;
		}
	}
	if ( any ) {
		vec3_t to;
		VectorCopy( ent->client->ps.origin, to );
		for ( int a = 0; a < 3; a++ ) {
			if ( back[a] ) {
				to[a] = g_coopUnstickFrom[a];
			}
		}
		trace_t tr;		// the opened bodies are still not solid
		gi.trace( &tr, g_coopUnstickFrom, ent->mins, ent->maxs, to, ent->s.number, ent->clipmask, G2_NOCOLLIDE, 0 );
		if ( tr.startsolid || tr.allsolid || tr.fraction < 1.0f ) {
			VectorCopy( g_coopUnstickFrom, ent->client->ps.origin );
			VectorClear( ent->client->ps.velocity );
		} else {
			VectorCopy( to, ent->client->ps.origin );
			for ( int a = 0; a < 3; a++ ) {
				if ( back[a] ) {
					ent->client->ps.velocity[a] = 0;
				}
			}
		}
	}
	for ( int i = 0; i < g_coopNumUnstuck; i++ ) {
		g_coopUnstuck[i]->contents = g_coopUnstuckContents[i];
	}
	g_coopNumUnstuck = 0;
	g_coopUnstickEnt = NULL;
}

// ---------------------------------------------------------------- dispatcher

typedef struct {
	const char	*name;
	void		( *fn )( void );
} coopGameCmd_t;

static void G_CoopCmd_Claimed( void );
static void G_CoopCmd_MindTrick( void );
static void G_CoopCmd_Killed( void );
static void G_CoopCmd_Trigger( void );
static void G_CoopCmd_Secret( void );
static void G_CoopCmd_Busy( void );
static void G_CoopCmd_MoverBlock( void );
static void G_CoopCmd_Release( void );
static void G_CoopCmd_Drive( void );
static void G_CoopCmd_Undrive( void );

static void G_CoopCmd_Echo( void ) {
	gi.Printf( "COOP: game command echo %s\n", gi.argv( 2 ) );
}

static void G_CoopCmd_SealWait( void ) {	// guest
	if ( g_coopMode == COOP_MODE_GUEST ) {
		G_CoopSealWaitCmd();
	}
}

static void G_CoopCmd_Cam( void ) {
	G_CoopCamCommand( gi.argv( 1 ) );
}

static void G_CoopCmd_Life( void ) {
	G_CoopLifeCommand( gi.argv( 1 ) );
}

static void G_CoopCmd_P2( void ) {
	G_CoopP2Command( gi.argv( 1 ) );
}

static void G_CoopCmd_Npc( void ) {
	G_CoopNpcCommand( gi.argv( 1 ) );
}

static const coopGameCmd_t coopGameCmds[] = {
	{ "echo",	G_CoopCmd_Echo },
	{ "hit",	G_CoopCmd_Hit },
	{ "use",	G_CoopCmd_Use },
	{ "pickup",	G_CoopCmd_Pickup },
	{ "sgive",	G_CoopCmd_StationGive },
	{ "fxchunks",	G_CoopCmd_FxChunks },
	{ "fxexplode",	G_CoopCmd_FxExplode },
	{ "fxglass",	G_CoopCmd_FxGlass },
	{ "voice",	G_CoopCmd_Voice },
	{ "keygive",	G_CoopCmd_Key },
	{ "keytake",	G_CoopCmd_Key },
	{ "keyset",	G_CoopCmd_Key },
	{ "drop",	G_CoopCmd_Drop },
	{ "dropgone",	G_CoopCmd_DropGone },
	{ "fthrow",	G_CoopCmd_Throw },
	{ "claimed",	G_CoopCmd_Claimed },
	{ "mtrick",	G_CoopCmd_MindTrick },
	{ "killed",	G_CoopCmd_Killed },
	{ "trig",	G_CoopCmd_Trigger },
	{ "secret",	G_CoopCmd_Secret },
	{ "busy",	G_CoopCmd_Busy },
	{ "mblock",	G_CoopCmd_MoverBlock },
	{ "sealwait",	G_CoopCmd_SealWait },
	{ "release",	G_CoopCmd_Release },
	{ "drive",	G_CoopCmd_Drive },
	{ "undrive",	G_CoopCmd_Undrive },
	{ "alert",	G_CoopCmd_Alert },
	{ "cam",	G_CoopCmd_Cam },
	{ "skipreq",	G_CoopCmd_Cam },
	{ "p2state",	G_CoopCmd_Life },
	{ "p2need",	G_CoopCmd_Life },
	{ "p2restore",	G_CoopCmd_Life },
	{ "near",	G_CoopCmd_Life },
	{ "skiplevel",	G_CoopCmd_Life },
	{ "beaten",	G_CoopCmd_Life },
	{ "objs",	G_CoopCmd_Life },
	{ "grav",	G_CoopCmd_Life },
	{ "pgrav",	G_CoopCmd_Life },
	{ "p2char",	G_CoopCmd_P2 },
	{ "p2force",	G_CoopCmd_P2 },
	{ "kset",	G_CoopCmd_P2 },
	{ "npcst",	G_CoopCmd_Npc },
	{ "npcgive",	G_CoopCmd_Npc },
	{ "npctaken",	G_CoopCmd_Npc },
	{ "npcreq",	G_CoopCmd_Npc },
	{ "npcdie",	G_CoopCmd_Npc },
	{ "npcclaim",	G_CoopCmd_Npc },
	{ "npcver",	G_CoopCmd_Npc },
	{ "npcverreq",	G_CoopCmd_Npc },
};

void G_Coop_GameCommand( void ) {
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
	gi.Printf( "COOP: unknown game command %s\n", name );
}

// ---------------------------------------------------------------- testing

// console: coop_hurt <entity> <damage> [hitloc] - our player damages an entity (a partner's one goes as a hit);
// damage 0: just over half its health, so only a head hit (hitloc 16, x2) kills
void G_CoopHurt_f( void ) {
	gentity_t *targ = G_CoopLocalEnt( gi.argv( 1 ), qfalse );
	if ( ( gi.argc() != 3 && gi.argc() != 4 ) || !targ ) {
		gi.Printf( "usage: coop_hurt <entity> <damage, 0: half its health + 1> [hitloc]\n" );
		return;
	}
	const int damage = atoi( gi.argv( 2 ) ) > 0 ? atoi( gi.argv( 2 ) ) : targ->health / 2 + 1;
	const int hitLoc = gi.argc() == 4 ? atoi( gi.argv( 3 ) ) : HL_NONE;
	gi.Printf( "COOP: hurting %d (health %d) for %d at hitloc %d\n", targ->s.number, targ->health, damage, hitLoc );
	G_Damage( targ, &g_entities[0], &g_entities[0], NULL, NULL, damage, DAMAGE_NO_KNOCKBACK | DAMAGE_HEAVY_WEAP_CLASS, hitLoc == HL_NONE ? MOD_UNKNOWN : MOD_BLASTER, hitLoc );
}

// console: coop_use <entity> - our player uses an entity (a host one from the guest goes to the host)
void G_CoopUse_f( void ) {
	gentity_t *ent = G_CoopLocalEnt( gi.argv( 1 ), qfalse );
	if ( gi.argc() != 2 || !ent ) {
		gi.Printf( "usage: coop_use <entity>\n" );
		return;
	}
	GEntity_UseFunc( ent, &g_entities[0], &g_entities[0] );
}

// ---------------------------------------------------------------- emplaced guns, turrets, cameras (design 26)
// Whoever uses one owns it while using it, so aiming and firing run without delay on that machine; the
// other player gets "occupied". The host hands it over when the guest's use arrives (directly or
// through a panel's targets) and takes it back when the guest lets go.

static byte g_coopClaimed[MAX_GENTITIES];

static void G_CoopDriveInit( void );

void G_CoopClaimInit( void ) {
	memset( g_coopClaimed, 0, sizeof( g_coopClaimed ) );
	G_CoopDriveInit();
}

static qboolean G_CoopClaimable( const gentity_t *ent ) {
	const char *c = ent->classname;
	return (qboolean)( c && ( !Q_stricmp( c, "emplaced_gun" ) || !Q_stricmp( c, "misc_panel_turret" ) || !Q_stricmp( c, "misc_camera" ) ) );
}

// the local player is using it
static qboolean G_CoopUsing( const gentity_t *ent, const gentity_t *player ) {
	if ( !player || !player->client ) {
		return qfalse;
	}
	if ( !Q_stricmp( ent->classname, "emplaced_gun" ) ) {
		return (qboolean)( ent->activator == player );
	}
	return (qboolean)( player->client->ps.viewEntity == ent->s.number );
}

// A gun keeps its user's previous weapon in s.weapon while used (emplaced_gun_use) and gets itself back on the way
// out (ExitEmplacedWeapon). That field travels in the user's snapshots, and the user lets go in the same frame it
// leaves the gun, so the other machine keeps the user's weapon there: the next user would sit down holding a
// blaster and leave without one. Nobody sits in a gun that changes hands: it holds itself, and the rest
// ExitEmplacedWeapon undoes (only on the user's machine) goes too, or the empty gun stays the NPCs' target.
static void G_CoopFreeGun( gentity_t *ent ) {
	if ( !Q_stricmp( ent->classname, "emplaced_gun" ) ) {
		ent->s.weapon = WP_EMPLACED_GUN;
		ent->s.loopSound = 0;
		ent->svFlags &= ~SVF_NONNPC_ENEMY;
		ent->noDamageTeam = TEAM_FREE;
	}
	ent->activator = NULL;
}

// GEntity_UseFunc on the host: qtrue = coop took care of this use
qboolean G_CoopClaimUse( gentity_t *self, gentity_t *activator ) {
	if ( g_coopMode != COOP_MODE_HOST || !G_CoopClaimable( self ) || !activator ) {
		return qfalse;
	}
	const int n = self->s.number;
	if ( activator->s.number == 1 ) {		// the guest wants it
		// an NPC in the gun is its activator too (emplaced_gun_use); our player is one of those
		const qboolean occupied = (qboolean)( !Q_stricmp( self->classname, "emplaced_gun" ) && self->activator );
		if ( occupied || G_CoopUsing( self, &g_entities[0] ) || !G_CoopOwnsEnt( self ) ) {
			G_CoopSend( "busy" );
			return qtrue;
		}
		G_CoopSetOwner( self, COOP_MODE_GUEST );
		g_coopClaimed[n] = 1;
		G_CoopSend( "claimed %d %d %d", n, self->count, self->health );
		return qtrue;
	}
	if ( activator->s.number == 0 && !G_CoopOwnsEnt( self ) ) {
		G_CoopCenterPrint( "Obsazeno partnerem" );
		return qtrue;
	}
	return qfalse;
}

static void G_CoopCmd_Claimed( void ) {		// guest
	const int n = atoi( gi.argv( 2 ) );
	gentity_t *ent = G_CoopLocalEnt( gi.argv( 2 ), qfalse );
	if ( g_coopMode != COOP_MODE_GUEST || !ent || !g_entities[0].client ) {
		return;
	}
	G_CoopSetOwner( ent, COOP_MODE_GUEST );
	g_coopClaimed[n] = 1;
	ent->count = atoi( gi.argv( 3 ) );
	ent->health = atoi( gi.argv( 4 ) );
	G_CoopFreeGun( ent );	// the host's snapshot of the gun after its own player left may not be here yet
	GEntity_UseFunc( ent, &g_entities[0], &g_entities[0] );
	gi.Printf( "COOP: using %s (%d)\n", ent->classname, n );
}

static void G_CoopCmd_MoverBlock( void ) {	// host: the guest's player blocks a mover (issue #29)
	gentity_t *ent = G_CoopLocalEnt( gi.argv( 2 ), qfalse );
	if ( g_coopMode == COOP_MODE_HOST && ent ) {
		G_CoopPartnerBlocks( ent );
	}
}

static void G_CoopCmd_Busy( void ) {		// guest
	G_CoopCenterPrint( "Obsazeno partnerem" );
}

static void G_CoopCmd_Release( void ) {		// host
	const int n = atoi( gi.argv( 2 ) );
	gentity_t *ent = G_CoopLocalEnt( gi.argv( 2 ), qfalse );
	if ( g_coopMode != COOP_MODE_HOST || !ent || !g_coopClaimed[n] ) {
		return;
	}
	g_coopClaimed[n] = 0;
	G_CoopSetOwner( ent, COOP_MODE_HOST );
	ent->count = atoi( gi.argv( 3 ) );
	ent->health = atoi( gi.argv( 4 ) );
	G_CoopFreeGun( ent );
}

// guest: let go of what we no longer use; host: everything comes back when the guest leaves
void G_CoopClaimFrame( void ) {
	static qboolean hadPartner;
	const qboolean partner = G_CoopPartnerInWorld();
	for ( int n = MAX_CLIENTS; n < globals.num_entities; n++ ) {
		if ( !g_coopClaimed[n] ) {
			continue;
		}
		gentity_t *ent = &g_entities[n];
		if ( g_coopMode == COOP_MODE_HOST ) {
			if ( !partner && hadPartner ) {
				g_coopClaimed[n] = 0;
				G_CoopSetOwner( ent, COOP_MODE_HOST );
				G_CoopFreeGun( ent );
			}
			continue;
		}
		if ( !ent->inuse || !G_CoopUsing( ent, &g_entities[0] ) ) {
			g_coopClaimed[n] = 0;
			G_CoopSetOwner( ent, COOP_MODE_HOST );
			G_CoopSend( "release %d %d %d", n, ent->count, ent->health );
		}
	}
	hadPartner = partner;
}

// a loaded save: the claims are gone (G_CoopClaimInit), a gun the guest sat in is the host's and empty again
void G_CoopClaimLoaded( void ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	for ( int n = MAX_CLIENTS; n < globals.num_entities; n++ ) {
		gentity_t *ent = &g_entities[n];
		if ( ent->inuse && G_CoopClaimable( ent ) && !ent->activator ) {
			G_CoopFreeGun( ent );
		}
	}
}

// the host keeps a claimed entity the guest's snapshots stop carrying (G_Coop_FreeEntity), and saves it
qboolean G_CoopClaimKeep( const gentity_t *ent ) {
	const int n = ent->s.number;
	if ( g_coopMode != COOP_MODE_HOST || n < MAX_CLIENTS || !G_CoopClaimable( ent ) ) {
		return qfalse;
	}
	return qtrue;	// a map entity: never ours to free because the guest's frame lost it
}

// ---------------------------------------------------------------- driving a droid (design 26)
// A script on "kyle" can put the player's view in an NPC (SET_VIEWENTITY: kejim_base's mouse droid, doom_comm's
// droids); in SP the player then drives it with his own controls (ClientThink hands his usercmd to it) until he
// jumps out or it is destroyed. In coop the scripts run on the host and "kyle" is the host's player, so a guest
// who pressed the droid's switch put the host into the droid and got nothing himself. Now the view goes to the
// player who set the script off: for the guest the host hands the NPC over (like a claimed gun), keeps it there
// while the guest drives (CoopOwner_Decide's forcedPlayer + driven, which beats ally) and tells the guest to look
// through it; the guest's own SP code then drives it with no delay. A host script that takes it home meanwhile
// (doom_comm's bust_the_droid: scripted) does not end the drive: the guest keeps looking through it and drives it
// again when it comes back. The guest says when it is over (a jump out, the droid dead or gone, not back in
// time), the host's AI gets it back. The host runs the NPC-only triggers the guest's droid drives into
// (mouse_door2's): the guest's copies of host triggers do nothing (design 17). The host's own player looks into
// an NPC still on the guest's machine (just jumped out of) only when it is home.

extern qboolean	G_ClearViewEntity( gentity_t *ent );					// g_active.cpp
extern void		G_SetViewEntity( gentity_t *self, gentity_t *viewEntity );
extern void		CG_SetClientViewAngles( vec3_t angles, qboolean overrideViewEnt );

static byte	g_coopDriven[MAX_GENTITIES];	// host: the guest drives it
static int	g_coopDrivePending = -1;		// guest: told to drive it, waiting for it to be ours
static int	g_coopDrivePendingSince;
static int	g_coopDriving = -1;				// guest: our player looks through it
static int	g_coopDriveAwaySince;			// guest: the host has it (a script's pull) since, 0: ours
static int	g_coopDriveBackSince;			// guest: back from such a pull since, 0: away or never was
static int	g_coopDriveAwayTotal;			// guest: ms away in earlier pulls not yet settled (COOP_DRIVE_SETTLE_MS)
static int	g_coopViewWait = -1;			// host: our player's view goes into it when it is home
static int	g_coopViewWaitSince;
#define COOP_DRIVE_WAIT_MS	5000			// for an NPC to come to the guest, or home for the host's view
#define COOP_DRIVE_AWAY_MS	15000			// for a driven NPC a host script took home to come back
#define COOP_DRIVE_SETTLE_MS	3000			// back this long: the next pull starts a new COOP_DRIVE_AWAY_MS

static void G_CoopDriveInit( void ) {
	memset( g_coopDriven, 0, sizeof( g_coopDriven ) );
	g_coopDrivePending = g_coopDriving = g_coopViewWait = -1;
	g_coopDriveAwaySince = g_coopDriveBackSince = g_coopDriveAwayTotal = 0;
}

// G_CoopEntityInit: a new entity in the slot is driven by no one, whoever drove (or waited for) the one before
void G_CoopDriveSlotInit( int n ) {
	g_coopDriven[n] = 0;
	if ( g_coopViewWait == n ) {
		g_coopViewWait = -1;
	}
	if ( g_coopMode != COOP_MODE_GUEST || ( g_coopDriving != n && g_coopDrivePending != n ) ) {
		return;
	}
	const qboolean driving = (qboolean)( g_coopDriving == n );
	if ( driving ) {
		g_coopDriving = -1;
		g_coopDriveAwaySince = g_coopDriveBackSince = g_coopDriveAwayTotal = 0;
	}
	if ( g_coopDrivePending == n ) {
		g_coopDrivePending = -1;
	}
	gentity_t *self = &g_entities[0];
	if ( self->client && self->client->ps.viewEntity == n ) {
		self->client->ps.viewEntity = 0;	// not G_ClearViewEntity: it would set up the new entity as the old NPC
		CG_SetClientViewAngles( self->pos4, qtrue );
		SetClientViewAngle( self, self->pos4 );
	}
	gi.Printf( "COOP: we no longer %s %d: a new entity in its slot\n", driving ? "drive" : "wait to drive", n );
	G_CoopSend( "undrive %d \"a new entity in its slot\"", G_CoopWireNum( n ) );
}

// Q3_SetViewEntity on our player with no view, or a view for our player (G_CoopScriptViewEntity): it replaces one
// still waiting for its NPC to come home
void G_CoopScriptViewChange( void ) {
	if ( g_coopViewWait >= 0 ) {
		gi.Printf( "COOP: our view into %d no longer waits: a newer view for our player\n", g_coopViewWait );
		g_coopViewWait = -1;
	}
}

int G_CoopNpcDriver( const gentity_t *ent ) {
	const int n = ent->s.number;
	if ( ( g_entities[0].client && g_entities[0].client->ps.viewEntity == n ) || g_coopViewWait == n ) {
		return 0;
	}
	return g_coopDriven[n] ? 1 : -1;
}

static const char *G_CoopDriveName( const gentity_t *ent ) {
	return ent->NPC_type ? ent->NPC_type : ent->classname ? ent->classname : "-";
}

// Q3_SetViewEntity (host, on our player): qtrue = not our player's view
qboolean G_CoopScriptViewEntity( gentity_t *self, gentity_t *view ) {
	if ( g_coopMode != COOP_MODE_HOST || self->s.number != 0 ) {
		return qfalse;
	}
	if ( !view || view->s.number < MAX_CLIENTS || !G_CoopPartnerInWorld() ) {
		G_CoopScriptViewChange();	// our player's view as in SP: an older one waiting gives way
		return qfalse;
	}
	const int n = view->s.number;
	if ( G_CoopScriptActivator( 0 ) != &g_entities[1] ) {
		G_CoopScriptViewChange();	// a view for our player: an older one waiting gives way (the guest's do not)
		if ( g_coopDriven[n] ) {	// we set it off, the guest drives it
			gi.Printf( "COOP: our view into %d (%s) not taken, the partner drives it\n", n, G_CoopDriveName( view ) );
			G_CoopCenterPrint( "Obsazeno partnerem" );
			return qtrue;
		}
		if ( view->NPC && view->client && ( !G_CoopOwnsEnt( view ) || G_CoopNpcGiving( view ) ) ) {
			// the guest just jumped out of it and still runs it: home first (driven: after a short hold), then the view
			g_coopViewWait = n;
			g_coopViewWaitSince = level.time;
			gi.Printf( "COOP: our view into %d (%s) waits for it to come home\n", n, G_CoopDriveName( view ) );
			return qtrue;
		}
		return qfalse;		// our player set it off (or a level event): as in SP
	}
	if ( self->client->ps.viewEntity == n ) {
		gi.Printf( "COOP: the partner's view into %d (%s) not given, our player drives it\n", n, G_CoopDriveName( view ) );
		G_CoopSend( "busy" );
		return qtrue;
	}
	if ( view->NPC && view->client && !G_CoopNpcMigrationAllowed() ) {
		gi.Printf( "COOP: the partner's view into %d (%s) not given: no NPC goes to the guest (state version)\n", n,
			G_CoopDriveName( view ) );
		G_CoopSend( "busy" );
		return qtrue;
	}
	if ( !g_coopDriven[n] ) {
		g_coopDriven[n] = 1;
		if ( view->NPC && view->client && G_CoopOwnsEnt( view ) && !G_CoopNpcGiving( view ) ) {
			G_CoopGiveNpc( view );		// a refused give: CoopOwner_Decide gives it again (forcedPlayer)
		}
		gi.Printf( "COOP: the partner set off the view into %d (%s): the partner drives it\n", n, G_CoopDriveName( view ) );
	}
	G_CoopSend( "drive %d", G_CoopWireEnt( view ) );
	return qtrue;
}

static void G_CoopDriveEnd( int n, const char *why );

static void G_CoopCmd_Drive( void ) {		// guest
	const int n = atoi( gi.argv( 2 ) );
	if ( g_coopMode != COOP_MODE_GUEST || n < MAX_CLIENTS || n >= ENTITYNUM_WORLD ) {
		return;
	}
	if ( g_coopDriving == n || g_coopDrivePending == n ) {
		return;
	}
	if ( g_coopDrivePending >= 0 ) {	// the host keeps the old one for us until we say so
		const int old = g_coopDrivePending;
		g_coopDrivePending = -1;
		G_CoopDriveEnd( old, "another one" );
	}
	g_coopDrivePending = n;
	g_coopDrivePendingSince = level.time;
}

static void G_CoopCmd_Undrive( void ) {	// host
	const int n = atoi( gi.argv( 2 ) );
	if ( g_coopMode != COOP_MODE_HOST || n < MAX_CLIENTS || n >= ENTITYNUM_WORLD || !g_coopDriven[n] ) {
		return;
	}
	g_coopDriven[n] = 0;
	gi.Printf( "COOP: the partner no longer drives %d (%s): %s\n", n, g_entities[n].inuse ? G_CoopDriveName( &g_entities[n] ) : "gone",
		gi.argc() > 3 ? gi.argv( 3 ) : "-" );
}

// we can look through it: an NPC must be ours (it runs here on our usercmd) and alive
static qboolean G_CoopDriveReady( const gentity_t *ent ) {
	if ( !ent->inuse ) {
		return qfalse;
	}
	if ( ent->NPC && ent->client ) {
		return (qboolean)( G_CoopOwnsEnt( ent ) && !G_CoopNpcGiving( ent ) && ent->health > 0 );
	}
	return qtrue;
}

// host: the triggers a driven replica is in, as its owner's copies of them do nothing (design 17). Logical triggers
// only: the guest runs push / teleport / hurt for its own entities.
static void G_CoopDrivenTouch( gentity_t *ent ) {
	gentity_t *touch[MAX_GENTITIES];
	vec3_t mins, maxs;
	VectorAdd( ent->currentOrigin, ent->mins, mins );
	VectorAdd( ent->currentOrigin, ent->maxs, maxs );
	static int said[MAX_GENTITIES];		// 1 + the trigger last said for this driven entity, 0: in none
	qboolean in = qfalse;
	const int num = gi.EntitiesInBox( mins, maxs, touch, MAX_GENTITIES );
	for ( int i = 0; i < num; i++ ) {
		gentity_t *hit = touch[i];
		if ( !hit->inuse || !( hit->contents & CONTENTS_TRIGGER ) || hit->e_TouchFunc == touchF_NULL || !hit->classname
			|| Q_strncmp( hit->classname, "trigger_", 8 ) || G_CoopIsPhysicalTrigger( hit ) || !gi.EntityContact( mins, maxs, hit ) ) {
			continue;
		}
		in = qtrue;
		if ( said[ent->s.number] != hit->s.number + 1 ) {
			said[ent->s.number] = hit->s.number + 1;
			gi.Printf( "COOP: the partner's %d (%s) is in %s %d (-> %s)\n", ent->s.number, G_CoopDriveName( ent ), hit->classname,
				hit->s.number, hit->target ? hit->target : "-" );
		}
		trace_t trace;
		memset( &trace, 0, sizeof( trace ) );
		GEntity_TouchFunc( hit, ent, &trace );
	}
	if ( !in ) {
		said[ent->s.number] = 0;
	}
}

static void G_CoopDriveEnd( int n, const char *why ) {		// guest
	gentity_t *self = &g_entities[0];
	if ( self->client && self->client->ps.viewEntity == n ) {
		G_ClearViewEntity( self );
	}
	gi.Printf( "COOP: we no longer drive %d (%s): %s\n", n, g_entities[n].inuse ? G_CoopDriveName( &g_entities[n] ) : "gone", why );
	G_CoopSend( "undrive %d \"%s\"", G_CoopWireNum( n ), why );
}

void G_CoopDriveFrame( void ) {
	if ( g_coopMode == COOP_MODE_HOST ) {
		const qboolean partner = G_CoopPartnerInWorld();
		for ( int n = MAX_CLIENTS; n < globals.num_entities; n++ ) {
			if ( !g_coopDriven[n] ) {
				continue;
			}
			gentity_t *ent = &g_entities[n];
			if ( !partner || !ent->inuse ) {
				g_coopDriven[n] = 0;
				gi.Printf( "COOP: the partner no longer drives %d: %s\n", n, partner ? "gone" : "the partner left" );
				continue;
			}
			if ( ent->client && ent->health > 0 && !G_CoopOwnsEnt( ent ) ) {
				G_CoopDrivenTouch( ent );
			}
		}
		if ( g_coopViewWait >= 0 ) {
			const int n = g_coopViewWait;
			gentity_t *ent = &g_entities[n];
			gentity_t *self = &g_entities[0];
			const char *why = !ent->inuse ? "it is gone" : ( ent->client && ent->health <= 0 ) ? "it was destroyed"
				: g_coopDriven[n] ? "the partner drives it" : !self->client || self->health <= 0 ? "our player is dead"
				: level.time - g_coopViewWaitSince > COOP_DRIVE_WAIT_MS ? "it did not come home" : NULL;
			if ( why ) {
				g_coopViewWait = -1;
				gi.Printf( "COOP: our view into %d not taken: %s\n", n, why );
			} else if ( G_CoopOwnsEnt( ent ) && !G_CoopNpcGiving( ent ) ) {
				g_coopViewWait = -1;
				G_SetViewEntity( self, ent );
				gi.Printf( "COOP: our view into %d (%s), it is home\n", n, G_CoopDriveName( ent ) );
			}
		}
		return;
	}
	if ( g_coopMode != COOP_MODE_GUEST || !g_entities[0].client ) {
		return;
	}
	gentity_t *self = &g_entities[0];
	if ( g_coopDriving >= 0 ) {
		const int n = g_coopDriving;
		const gentity_t *ent = &g_entities[n];
		const qboolean away = (qboolean)( ent->inuse && ent->NPC && ent->client && !G_CoopOwnsEnt( ent ) );
		// a host script took it home: we look on, it comes back (driven). COOP_DRIVE_AWAY_MS counts the time away
		// only, over pulls with brief returns between them, so a script that keeps pulling it ends the drive all the same.
		if ( away ) {
			if ( !g_coopDriveAwaySince ) {
				g_coopDriveAwaySince = level.time;
				g_coopDriveBackSince = 0;
				if ( g_coopDriveAwayTotal ) {
					gi.Printf( "COOP: the host took %d (%s) home again, away %d ms before\n", n, G_CoopDriveName( ent ),
						g_coopDriveAwayTotal );
				} else {
					gi.Printf( "COOP: the host took %d (%s) home for a while, we wait for it\n", n, G_CoopDriveName( ent ) );
				}
			}
		} else if ( g_coopDriveAwaySince && ent->inuse ) {
			g_coopDriveAwayTotal += level.time - g_coopDriveAwaySince;
			g_coopDriveAwaySince = 0;
			g_coopDriveBackSince = level.time;
			gi.Printf( "COOP: %d (%s) is back, we drive it again\n", n, G_CoopDriveName( ent ) );
		} else if ( g_coopDriveBackSince && level.time - g_coopDriveBackSince >= COOP_DRIVE_SETTLE_MS ) {
			g_coopDriveAwayTotal = g_coopDriveBackSince = 0;	// settled
		}
		const char *why = self->client->ps.viewEntity != n ? "our player left it"
			: !ent->inuse ? "it is gone"
			: ( ent->NPC && ent->client && ent->health <= 0 ) ? "it was destroyed"
			: ( away && g_coopDriveAwayTotal + level.time - g_coopDriveAwaySince > COOP_DRIVE_AWAY_MS ) ? "the host did not give it back"
			: self->health <= 0 ? "our player died" : NULL;
		if ( why ) {
			g_coopDriving = -1;
			g_coopDriveAwaySince = g_coopDriveBackSince = g_coopDriveAwayTotal = 0;
			G_CoopDriveEnd( n, why );
		}
	}
	if ( g_coopDrivePending >= 0 ) {
		const int n = g_coopDrivePending;
		gentity_t *ent = &g_entities[n];
		if ( !ent->inuse || self->health <= 0 || level.time - g_coopDrivePendingSince > COOP_DRIVE_WAIT_MS ) {
			g_coopDrivePending = -1;
			G_CoopDriveEnd( n, !ent->inuse ? "it is gone" : self->health <= 0 ? "our player is dead" : "it did not come to us" );
		} else if ( G_CoopDriveReady( ent ) ) {
			g_coopDrivePending = -1;
			if ( g_coopDriving >= 0 && g_coopDriving != n ) {
				const int old = g_coopDriving;
				g_coopDriving = -1;
				G_CoopDriveEnd( old, "another one" );
			}
			G_SetViewEntity( self, ent );
			g_coopDriving = n;
			g_coopDriveAwaySince = g_coopDriveBackSince = g_coopDriveAwayTotal = 0;
			gi.Printf( "COOP: we drive %d (%s)\n", n, G_CoopDriveName( ent ) );
		}
	}
}

// ---------------------------------------------------------------- mind trick (design 26)

extern void WP_CoopApplyMindTrick( gentity_t *self, gentity_t *traceEnt, int level );

qboolean G_CoopForwardMindTrick( gentity_t *self, gentity_t *target ) {
	if ( g_coopMode == COOP_MODE_SOLO || G_CoopOwnsEnt( target ) || !self->client ) {
		return qfalse;
	}
	G_CoopSend( "mtrick %d %d %d", G_CoopWireEnt( self ), G_CoopWireEnt( target ), self->client->ps.forcePowerLevel[FP_TELEPATHY] );
	return qtrue;
}

static void G_CoopCmd_MindTrick( void ) {
	gentity_t *self = G_CoopLocalEnt( gi.argv( 2 ), qfalse );
	gentity_t *target = G_CoopLocalEnt( gi.argv( 3 ), qfalse );
	if ( self && self->client && target && G_CoopOwnsEnt( target ) ) {
		WP_CoopApplyMindTrick( self, target, atoi( gi.argv( 4 ) ) );
	}
}

// ---------------------------------------------------------------- statistics (design 24)

static void G_CoopCmd_Killed( void ) {		// our kill, the NPC died on the partner's machine
	level.clients[0].sess.missionStats.enemiesKilled++;
}

static void G_CoopCmd_Secret( void ) {		// secrets are shared
	level.clients[0].sess.missionStats.secretsFound++;
}

// ---------------------------------------------------------------- triggers on / off (design 17)
// The guest runs trigger_push / trigger_teleport / trigger_hurt for its own player from its own map
// copy; whether one is switched on or off is the host's (scripts), so the host sends the changes.
// A trigger_hurt also switches by linking (hurt_use), and a removed trigger (REMOVE) is off.
// The other triggers (trigger_multiple, trigger_once...) run on the host only (the guest's player
// touches them there as the puppet), but they are SVF_NOCLIENT, never in a snapshot: the guest's copy
// kept the state the map spawned it with, whatever target_activate / target_deactivate / SET_INACTIVE
// did on the host since (the guest's bot pressed switches the host had turned off, cairn_bay). Their
// SVF_INACTIVE goes to the guest the same way; the host still decides every touch and use by its own.

static signed char g_coopTrigSpawn[MAX_GENTITIES];	// -1 no trigger here at the map's spawn, else on/off as the map spawns it
static signed char g_coopTrigSent[MAX_GENTITIES];	// -1 nothing sent: the guest's copy is as spawned, 0 off, 1 on
static qboolean		g_coopTrigChanged[MAX_GENTITIES];	// a trig went out for it since the guest came: the re-send covers it
static char			g_coopTrigClass[MAX_GENTITIES][32];	// the classname of the trigger the slot had (spawn, or adopted)
static qboolean		g_coopTrigGone[MAX_GENTITIES];	// that trigger was seen freed or replaced: the slot is off for good
static int			g_coopTrigResendTime;			// level.time of the next re-send of the changed triggers
static int			g_coopTrigResendNext;			// where that re-send goes on
static char			g_coopTrigBuf[512];				// "trig <entity> <on> [<entity> <on>...]": one command for many
static int			g_coopTrigBufLen;

#define COOP_TRIG_RESEND_MS		2000
#define COOP_TRIG_RESEND_MAX	32		// per re-send: a longer list goes out over the next ones

// every trigger_* the map has: the physical ones run on both machines, the rest on the host only
static qboolean G_CoopMirroredTrigger( const gentity_t *ent ) {
	return (qboolean)( ent->classname && !ent->client && !Q_stricmpn( ent->classname, "trigger_", 8 ) );
}

static void G_CoopTrigFlush( void ) {
	if ( g_coopTrigBufLen ) {
		G_CoopSend( "%s", g_coopTrigBuf );
	}
	g_coopTrigBufLen = 0;
}

static void G_CoopTrigQueue( int num, int active ) {
	if ( g_coopTrigBufLen > (int)sizeof( g_coopTrigBuf ) - 32 ) {
		G_CoopTrigFlush();
	}
	if ( !g_coopTrigBufLen ) {
		g_coopTrigBufLen = Com_sprintf( g_coopTrigBuf, sizeof( g_coopTrigBuf ), "trig" );
	}
	g_coopTrigBufLen += Com_sprintf( g_coopTrigBuf + g_coopTrigBufLen, sizeof( g_coopTrigBuf ) - g_coopTrigBufLen, " %d %d", num, active );
}

void G_CoopTriggerInit( void ) {
	memset( g_coopTrigSpawn, -1, sizeof( g_coopTrigSpawn ) );
	memset( g_coopTrigSent, -1, sizeof( g_coopTrigSent ) );
	memset( g_coopTrigChanged, 0, sizeof( g_coopTrigChanged ) );
	memset( g_coopTrigClass, 0, sizeof( g_coopTrigClass ) );
	memset( g_coopTrigGone, 0, sizeof( g_coopTrigGone ) );
	g_coopTrigResendTime = 0;
	g_coopTrigResendNext = MAX_CLIENTS;
	g_coopTrigBufLen = 0;
}

static signed char G_CoopTriggerSpawnState( const gentity_t *ent ) {	// InitTrigger, SP_trigger_hurt START_OFF
	return ( ( ent->spawnflags & 128 ) || ( !Q_stricmp( ent->classname, "trigger_hurt" ) && ( ent->spawnflags & 1 ) ) ) ? 0 : 1;
}

// InitGame, after G_SpawnEntitiesFromString: a loaded save replaces the entities later, a trigger the
// save no longer has (REMOVEd before the save) is known all the same and the frame sends it off.
// The rest of the triggers: their SVF_INACTIVE right after the spawn (the guest spawns the same map),
// not a rule from the spawnflags (not every trigger_* spawns through InitTrigger)
void G_CoopTriggerRecordSpawn( void ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( ent->inuse && G_CoopIsPhysicalTrigger( ent ) ) {
			g_coopTrigSpawn[i] = G_CoopTriggerSpawnState( ent );
		} else if ( ent->inuse && G_CoopMirroredTrigger( ent ) ) {
			g_coopTrigSpawn[i] = ( ent->svFlags & SVF_INACTIVE ) ? 0 : 1;
		} else {
			continue;
		}
		Q_strncpyz( g_coopTrigClass[i], ent->classname, sizeof( g_coopTrigClass[i] ) );
	}
}

void G_CoopTriggerFrame( void ) {
	static qboolean hadPartner;
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	const qboolean partner = G_CoopPartnerInWorld();
	if ( !partner || !hadPartner ) {
		memset( g_coopTrigSent, -1, sizeof( g_coopTrigSent ) );	// a (new) guest gets every change since the spawn
		memset( g_coopTrigChanged, 0, sizeof( g_coopTrigChanged ) );
		g_coopTrigResendTime = level.time + COOP_TRIG_RESEND_MS;
	}
	hadPartner = partner;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		signed char active = 0;		// removed, or its slot reused by something else
		if ( g_coopTrigSpawn[i] != -1 && !g_coopTrigGone[i]
			&& ( !ent->inuse || Q_stricmp( ent->classname ? ent->classname : "", g_coopTrigClass[i] ) ) ) {
			g_coopTrigGone[i] = qtrue;	// once gone, gone: whatever takes the slot later is not the guest's copy
		}
		if ( g_coopTrigGone[i] ) {
			// off for good (the guest's copy of the removed one stays unseen in its slot)
		} else if ( ent->inuse && G_CoopIsPhysicalTrigger( ent ) ) {
			const qboolean hurt = (qboolean)!Q_stricmp( ent->classname, "trigger_hurt" );
			if ( g_coopTrigSpawn[i] == -1 ) {	// spawned after the map
				g_coopTrigSpawn[i] = G_CoopTriggerSpawnState( ent );
				Q_strncpyz( g_coopTrigClass[i], ent->classname, sizeof( g_coopTrigClass[i] ) );
			}
			active = ( !( ent->svFlags & SVF_INACTIVE ) && ( ent->linked || !hurt ) ) ? 1 : 0;
		} else if ( g_coopTrigSpawn[i] == -1 ) {
			continue;	// no trigger at the map's spawn (one a script spawns later the guest does not have)
		} else if ( ent->inuse && G_CoopMirroredTrigger( ent ) ) {
			active = ( ent->svFlags & SVF_INACTIVE ) ? 0 : 1;
		}
		if ( !partner ) {
			continue;
		}
		const signed char guest = g_coopTrigSent[i] == -1 ? g_coopTrigSpawn[i] : g_coopTrigSent[i];
		g_coopTrigSent[i] = active;
		if ( active != guest ) {
			G_CoopTrigQueue( i, active );
			g_coopTrigChanged[i] = qtrue;
		}
	}
	G_CoopTrigFlush();	// a guest that just came can get dozens at once: a few commands, not one each
	// G_CoopSend can't tell when a full reliable queue dropped a trig (a one-shot REMOVE would stay
	// wrong for the level): now and then each trigger we switched goes out again, also one back as spawned
	if ( !partner || ( level.time < g_coopTrigResendTime && g_coopTrigResendTime - level.time <= COOP_TRIG_RESEND_MS ) ) {
		return;		// (a loaded save may have moved level.time back)
	}
	g_coopTrigResendTime = level.time + COOP_TRIG_RESEND_MS;
	const int count = globals.num_entities - MAX_CLIENTS;
	const int start = g_coopTrigResendNext - MAX_CLIENTS;	// fixed for the pass: each trigger goes out at most once
	int sent = 0;
	for ( int n = 0; n < count && sent < COOP_TRIG_RESEND_MAX; n++ ) {
		const int i = MAX_CLIENTS + ( start + n ) % count;
		if ( g_coopTrigChanged[i] && g_coopTrigSent[i] != -1 ) {
			G_CoopTrigQueue( i, g_coopTrigSent[i] );
			g_coopTrigResendNext = i + 1;
			sent++;
		}
	}
	G_CoopTrigFlush();
}

// "trig <entity> <on> [<entity> <on>...]"
static void G_CoopCmd_Trigger( void ) {		// guest
	if ( g_coopMode != COOP_MODE_GUEST ) {
		return;
	}
	for ( int a = 2; a + 1 < gi.argc(); a += 2 ) {
		gentity_t *ent = G_CoopLocalEnt( gi.argv( a ), qfalse );
		// the slot may hold something else here by now (a replica of what the host put there): only our copy
		// of the host's trigger
		if ( !ent || G_CoopOwnsEnt( ent ) || !G_CoopMirroredTrigger( ent ) ) {
			continue;
		}
		const qboolean active = (qboolean)( atoi( gi.argv( a + 1 ) ) != 0 );
		if ( !G_CoopIsPhysicalTrigger( ent ) ) {
			const qboolean was = (qboolean)!( ent->svFlags & SVF_INACTIVE );
			if ( active == was ) {
				continue;	// a re-send
			}
			if ( active ) {
				ent->svFlags &= ~SVF_INACTIVE;
			} else {
				ent->svFlags |= SVF_INACTIVE;
			}
			gi.Printf( "COOP: trigger %d %s (%s) switched %s by the host\n", ent->s.number, ent->classname,
				ent->targetname ? ent->targetname : "-", active ? "on" : "off" );
			continue;
		}
		const qboolean hurt = (qboolean)!Q_stricmp( ent->classname, "trigger_hurt" );
		if ( active ) {
			ent->svFlags &= ~SVF_INACTIVE;
			if ( hurt ) {
				gi.linkentity( ent );
			}
		} else {
			ent->svFlags |= SVF_INACTIVE;
			if ( hurt ) {
				gi.unlinkentity( ent );
			}
		}
	}
}
