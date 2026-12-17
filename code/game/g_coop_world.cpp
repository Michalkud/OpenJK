// Coop: the world as both players touch it - item pickups and the team's keys (a port of the item and
// key parts of codeJK2/game/g_coop_act.cpp).
#include "g_local.h"
#include "g_functions.h"
#include "g_items.h"
#include "g_coop.h"
#include "g_coop_world.h"
#include "../cgame/cg_media.h"	// cgs: a glass brush's draw model

extern void NPC_SetAnim( gentity_t *ent, int setAnimParts, int anim, int setAnimFlags, int iBlend );

extern void			G_ItemPickupInto( gentity_t *item, gentity_t *other );		// g_items.cpp
extern qboolean		INV_GoodieKeyGive( gentity_t *target );
extern qboolean		INV_GoodieKeyTake( gentity_t *target );
extern qboolean		INV_SecurityKeyGive( gentity_t *target, const char *keyname );
extern void			INV_SecurityKeyTake( gentity_t *target, const char *keyname );

// ---------------------------------------------------------------- items (design 19)
// The item's owner decides (the host for map items): the partner's puppet touches it there like the
// partner's player would. Weapons are per player: each player takes every weapon once, it stays for the
// other, and only the one who took it no longer sees it. Keys go to both players, the rest (and weapons
// an NPC dropped) to who touched it.

static int			g_coopHeldTold;		// the monster's side: what the partner was last told (monster number)
static gentity_t	*g_coopHeldBy;		// the victim's side: the monster holding our player
static int			g_coopHeldFlag;
static byte	g_coopItemTaken[MAX_GENTITIES];	// weapon items: bit ( 1 << coop mode ) = that machine's player took it

static int G_CoopPartner( void ) {
	return g_coopMode == COOP_MODE_HOST ? COOP_MODE_GUEST : COOP_MODE_HOST;
}

static qboolean G_CoopPerPlayerItem( const gentity_t *item, const gentity_t *taker ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && item->item && item->item->giType == IT_WEAPON
		&& taker->s.number < MAX_CLIENTS			// an NPC picking a weapon up takes it away for both
		&& !( item->flags & FL_DROPPED_ITEM ) );	// so does a player taking a dropped one
}

static int G_CoopTakerBit( const gentity_t *player ) {
	return 1 << ( G_CoopOwnsEnt( player ) ? g_coopMode : G_CoopPartner() );
}

void G_CoopItemReset( int num ) {
	g_coopItemTaken[num] = 0;
	if ( g_coopHeldBy == &g_entities[num] ) {
		g_coopHeldBy = NULL;
	}
	if ( num == 1 ) {
		g_coopHeldTold = 0;
	}
}

int G_CoopItemTakenBits( int num ) {
	return g_coopItemTaken[num];
}

void G_CoopItemSetTakenBits( int num, int bits ) {
	g_coopItemTaken[num] |= (byte)bits;	// ours may be ahead: the partner's "pickup" can come before its snapshot
}

qboolean G_CoopItemTakenBy( const gentity_t *item, const gentity_t *player ) {
	return (qboolean)( G_CoopPerPlayerItem( item, player ) && ( g_coopItemTaken[item->s.number] & G_CoopTakerBit( player ) ) );
}

qboolean G_CoopItemHidden( int num ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && num >= 0 && num < MAX_GENTITIES && ( g_coopItemTaken[num] & ( 1 << g_coopMode ) ) );
}

qboolean G_CoopItemSkipPrediction( int num ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && num >= 0 && num < MAX_GENTITIES
		&& ( G_CoopItemHidden( num ) || !G_CoopOwnsEnt( &g_entities[num] ) ) );
}

// player took the item: *first = nobody had taken it before; qtrue = it can go (a weapon: both players have it)
qboolean G_CoopItemTake( const gentity_t *item, const gentity_t *player, qboolean *first ) {
	*first = (qboolean)( g_coopItemTaken[item->s.number] == 0 );
	if ( !G_CoopPerPlayerItem( item, player ) ) {
		return qtrue;
	}
	g_coopItemTaken[item->s.number] |= G_CoopTakerBit( player );
	gi.Printf( "COOP: %s %d taken by %s player\n", item->classname, item->s.number, G_CoopOwnsEnt( player ) ? "our" : "the partner's" );
	return (qboolean)( g_coopItemTaken[item->s.number] == ( ( 1 << COOP_MODE_HOST ) | ( 1 << COOP_MODE_GUEST ) ) );
}

static const char *G_CoopStr( const char *s ) {
	return s ? s : "";
}

void G_CoopSendPickup( const gentity_t *item ) {
	gi.Printf( "COOP: the partner gets %s\n", item->classname );
	G_CoopSend( "pickup %d %d %d %d %d %d \"%s\" \"%s\" \"%s\"", (int)( item->item - bg_itemlist ), item->count,
		item->flags & FL_DROPPED_ITEM, item->spawnflags, item->alt_fire ? 1 : 0,
		item->s.number == 0 ? 1 : item->s.number,
		G_CoopStr( item->message ), G_CoopStr( item->NPC_type ), G_CoopStr( item->NPC_targetname ) );
}

static void G_CoopPrintInv( const char *why ) {
	const gentity_t *player = &g_entities[0];
	if ( !player->inuse || !player->client ) {
		return;
	}
	const playerState_t *ps = &player->client->ps;
	char keys[1024] = "";
	for ( int i = 0; i < MAX_SECURITY_KEYS; i++ ) {
		if ( ps->security_key_message[i][0] ) {
			Q_strcat( keys, sizeof( keys ), va( " %s", ps->security_key_message[i] ) );
		}
	}
	gi.Printf( "COOP: inv (%s): weapons 0x%x health %d armor %d blaster %d supplykeys %d securitykeys %d%s at %.0f %.0f %.0f locked %d view %d class %d puppet %d\n", why,
		ps->stats[STAT_WEAPONS], player->health, ps->stats[STAT_ARMOR], ps->ammo[AMMO_BLASTER],
		ps->inventory[INV_GOODIE_KEY], ps->inventory[INV_SECURITY_KEY], keys,
		player->currentOrigin[0], player->currentOrigin[1], player->currentOrigin[2],
		( ps->eFlags & EF_LOCKED_TO_WEAPON ) && player->owner ? player->owner->s.number : 0, ps->viewEntity,
		player->client->NPC_class, g_entities[1].inuse && g_entities[1].client ? g_entities[1].client->NPC_class : -1 );
}

static void G_CoopCmd_Pickup( void ) {
	const int index = atoi( gi.argv( 2 ) );
	gentity_t *player = &g_entities[0];
	if ( index <= 0 || index >= bg_numItems || !player->inuse || !player->client ) {
		return;
	}
	const gitem_t *item = &bg_itemlist[index];
	const qboolean key = (qboolean)( item->giType == IT_HOLDABLE && ( item->giTag == INV_SECURITY_KEY || item->giTag == INV_GOODIE_KEY ) );
	if ( player->health <= 0 && !key ) {
		return;		// keys reach our player dead too: they are the team's
	}
	static gentity_t tmp;	// stands in for the owner's item entity
	memset( &tmp, 0, sizeof( tmp ) );
	tmp.item = &bg_itemlist[index];
	tmp.classname = G_NewString( tmp.item->classname );
	tmp.s.modelindex = index;
	tmp.s.number = ENTITYNUM_NONE;
	tmp.count = atoi( gi.argv( 3 ) );
	tmp.flags = atoi( gi.argv( 4 ) );
	tmp.spawnflags = atoi( gi.argv( 5 ) );
	tmp.alt_fire = (qboolean)( atoi( gi.argv( 6 ) ) != 0 );
	const int num = atoi( gi.argv( 7 ) );
	tmp.message = gi.argv( 8 )[0] ? G_NewString( gi.argv( 8 ) ) : NULL;
	tmp.NPC_type = gi.argv( 9 )[0] ? G_NewString( gi.argv( 9 ) ) : NULL;
	tmp.NPC_targetname = gi.argv( 10 )[0] ? G_NewString( gi.argv( 10 ) ) : NULL;
	VectorCopy( player->currentOrigin, tmp.currentOrigin );
	VectorCopy( player->currentAngles, tmp.currentAngles );
	gi.Printf( "COOP: picked up %s (the partner decided)\n", tmp.classname );
	G_ItemPickupInto( &tmp, player );
	if ( num >= MAX_CLIENTS && num < MAX_GENTITIES && tmp.item->giType == IT_WEAPON && !( tmp.flags & FL_DROPPED_ITEM ) ) {
		g_coopItemTaken[num] |= 1 << g_coopMode;	// the weapon stays for the partner only
	}
	G_CoopPrintInv( "after pickup" );
}

// ---------------------------------------------------------------- shield, ammo and health stations
// Map entities (the host's): the partner's use reaches them with its puppet. Whatever that use added to
// the puppet goes to the partner's player (the puppet's state is overwritten by the next snapshot).

static int g_coopGive[5];	// health, armor, blaster, power cell, metal bolts before the use

static void G_CoopGiveRead( const gentity_t *p, int *v ) {
	v[0] = p->health;
	v[1] = p->client->ps.stats[STAT_ARMOR];
	v[2] = p->client->ps.ammo[AMMO_BLASTER];
	v[3] = p->client->ps.ammo[AMMO_POWERCELL];
	v[4] = p->client->ps.ammo[AMMO_METAL_BOLTS];
}

void G_CoopGiveBegin( const gentity_t *puppet ) {
	if ( puppet && puppet->s.number == 1 && puppet->client ) {
		G_CoopGiveRead( puppet, g_coopGive );
	}
}

void G_CoopGiveEnd( const gentity_t *puppet ) {
	if ( !puppet || puppet->s.number != 1 || !puppet->client ) {
		return;
	}
	int now[5];
	G_CoopGiveRead( puppet, now );
	for ( int i = 0; i < 5; i++ ) {
		now[i] = now[i] > g_coopGive[i] ? now[i] - g_coopGive[i] : 0;
	}
	if ( now[0] || now[1] || now[2] || now[3] || now[4] ) {
		G_CoopSend( "sgive %d %d %d %d %d", now[0], now[1], now[2], now[3], now[4] );
	}
}

static void G_CoopCmd_StationGive( void ) {
	gentity_t *player = &g_entities[0];
	if ( !player->inuse || !player->client || player->health <= 0 ) {
		return;
	}
	playerState_t *ps = &player->client->ps;
	const int health = atoi( gi.argv( 2 ) ), armor = atoi( gi.argv( 3 ) );
	if ( health > 0 ) {
		player->health = Q_min( player->health + health, ps->stats[STAT_MAX_HEALTH] );
		ps->stats[STAT_HEALTH] = player->health;
	}
	if ( armor > 0 ) {
		ps->stats[STAT_ARMOR] = Q_min( ps->stats[STAT_ARMOR] + armor, ps->stats[STAT_MAX_HEALTH] );
		ps->powerups[PW_BATTLESUIT] = Q3_INFINITE;
	}
	const int ammoTypes[3] = { AMMO_BLASTER, AMMO_POWERCELL, AMMO_METAL_BOLTS };
	for ( int i = 0; i < 3; i++ ) {
		const int add = atoi( gi.argv( 4 + i ) );
		if ( add > 0 ) {
			ps->ammo[ammoTypes[i]] = Q_min( ps->ammo[ammoTypes[i]] + add, ammoData[ammoTypes[i]].max );
		}
	}
	static int lastLog;		// a station gives every 100 ms: one line a second
	if ( level.time - lastLog >= 1000 || level.time < lastLog ) {
		lastLog = level.time;
		G_CoopPrintInv( "station" );
	}
}

// ---------------------------------------------------------------- held by a rancor, wampa or sand creature
// The monster runs on its owner and grabs the partner's puppet there. The partner's own player has to be
// held too: told "held", it does what the AI did to the puppet, and G_HeldByMonster carries it in the fist.

#define COOP_HELD_FLAGS	( EF_HELD_BY_RANCOR | EF_HELD_BY_WAMPA | EF_HELD_BY_SAND_CREATURE )


static int G_CoopHeldFlag( const gentity_t *monster ) {
	switch ( monster->client->NPC_class ) {
	case CLASS_RANCOR:			return EF_HELD_BY_RANCOR;
	case CLASS_WAMPA:			return EF_HELD_BY_WAMPA;
	case CLASS_SAND_CREATURE:	return EF_HELD_BY_SAND_CREATURE;
	default:					return 0;
	}
}

static void G_CoopHeldEnd( void ) {
	gentity_t *player = &g_entities[0];
	if ( !g_coopHeldBy ) {
		return;
	}
	g_coopHeldBy = NULL;
	if ( player->client ) {
		player->activator = NULL;
		player->client->ps.eFlags &= ~COOP_HELD_FLAGS;
		player->contents = CONTENTS_BODY;
		player->clipmask = MASK_PLAYERSOLID;
		gi.linkentity( player );
		gi.Printf( "COOP: let go\n" );
	}
}

static void G_CoopCmd_Held( void ) {
	const int n = atoi( gi.argv( 2 ) );
	gentity_t *player = &g_entities[0];
	if ( !n ) {
		G_CoopHeldEnd();
		return;
	}
	if ( n < MAX_CLIENTS || n >= ENTITYNUM_WORLD || !PInUse( n ) || !g_entities[n].client || !player->client || player->health <= 0 ) {
		return;
	}
	gentity_t *monster = &g_entities[n];
	const int flag = G_CoopHeldFlag( monster );
	if ( !flag ) {
		return;
	}
	g_coopHeldBy = monster;
	g_coopHeldFlag = flag;
	monster->count = atoi( gi.argv( 3 ) );		// in the hand or in the mouth
	monster->activator = player;
	player->activator = monster;
	player->client->ps.eFlags |= flag;
	player->client->ps.SaberDeactivate();
	if ( flag == EF_HELD_BY_WAMPA ) {
		NPC_SetAnim( player, SETANIM_BOTH, BOTH_GRABBED, SETANIM_FLAG_OVERRIDE | SETANIM_FLAG_HOLD, 100 );
	} else {
		NPC_SetAnim( player, SETANIM_BOTH, BOTH_SWIM_IDLE1, SETANIM_FLAG_OVERRIDE | SETANIM_FLAG_HOLD, 100 );
	}
	if ( flag == EF_HELD_BY_SAND_CREATURE ) {
		player->contents = player->clipmask = 0;
	}
	gi.Printf( "COOP: grabbed by %d (%s)\n", n, monster->NPC_type );
}

void G_CoopHeldFrame( gentity_t *puppet ) {
	if ( !puppet->client ) {
		return;
	}
	// our player in the partner's monster
	if ( g_coopHeldBy ) {
		gentity_t *player = &g_entities[0];
		if ( !g_coopHeldBy->inuse || g_coopHeldBy->health <= 0 || !player->client ) {
			G_CoopHeldEnd();
		} else {
			player->client->ps.eFlags |= g_coopHeldFlag;
			player->activator = g_coopHeldBy;
			if ( g_coopHeldFlag == EF_HELD_BY_SAND_CREATURE ) {
				// the sand creature drags its victim itself, and only there: follow it
				VectorCopy( g_coopHeldBy->currentOrigin, player->client->ps.origin );
				VectorClear( player->client->ps.velocity );
				gi.linkentity( player );
			}
		}
	}
	// the partner's puppet in our monster
	gentity_t *monster = puppet->activator;
	const int flag = monster && monster->inuse && monster->client && monster->health > 0 && monster->activator == puppet
		&& G_CoopOwnsEnt( monster ) ? G_CoopHeldFlag( monster ) : 0;
	if ( flag ) {
		puppet->client->ps.eFlags |= flag;		// its snapshots come without it for a moment
		puppet->s.eFlags |= flag;
		if ( g_coopHeldTold != monster->s.number * 4 + monster->count ) {
			g_coopHeldTold = monster->s.number * 4 + monster->count;
			G_CoopSend( "held %d %d", monster->s.number, monster->count );
			gi.Printf( "COOP: %d (%s) holds the partner\n", monster->s.number, monster->NPC_type );
		}
	} else if ( g_coopHeldTold ) {
		g_coopHeldTold = 0;
		puppet->activator = NULL;
		G_CoopSend( "held 0" );
		gi.Printf( "COOP: the partner is free again\n" );
	}
}

// ---------------------------------------------------------------- keys: the team's (design 19)
// Every key either player takes is the team's: each machine's player (entity 0) holds all of them, and a
// lock either player opens takes the key from both. The partner's puppet only holds a stale copy of the
// partner's inventory, so a lock it reaches checks our player's.

gentity_t *G_CoopKeyHolder( gentity_t *activator ) {
	if ( g_coopMode != COOP_MODE_SOLO && activator && activator->s.number < MAX_CLIENTS
		&& g_entities[0].inuse && g_entities[0].client ) {
		return &g_entities[0];
	}
	return activator;
}

void G_CoopKeyTaken( const char *keyname ) {
	if ( g_coopMode == COOP_MODE_SOLO || !keyname || !keyname[0] ) {
		return;
	}
	gi.Printf( "COOP: our player holds key %s now, the partner's too\n", keyname );
	G_CoopSend( "keygive \"%s\"", keyname );
}

void G_CoopKeyUsed( const char *keyname ) {
	if ( g_coopMode == COOP_MODE_SOLO || !keyname ) {
		return;
	}
	gi.Printf( "COOP: key %s used, gone for both players\n", keyname );
	G_CoopSend( "keytake \"%s\"", keyname );
}

static void G_CoopCmd_Key( void ) {
	gentity_t *player = &g_entities[0];
	const char *keyname = gi.argv( 2 );
	if ( !player->inuse || !player->client || !keyname[0] ) {
		return;
	}
	const qboolean goodie = (qboolean)( Q_stricmp( keyname, "goodie" ) == 0 );
	if ( !Q_stricmp( gi.argv( 1 ), "keygive" ) ) {
		if ( goodie ) {
			INV_GoodieKeyGive( player );
		} else {
			INV_SecurityKeyGive( player, keyname );
		}
		G_CoopPrintInv( "key given by the partner" );
	} else {
		if ( goodie ) {
			INV_GoodieKeyTake( player );
		} else {
			INV_SecurityKeyTake( player, keyname );
		}
		G_CoopPrintInv( "key taken by the partner" );
	}
}

// ---------------------------------------------------------------- breakables' chunks, explosions and glass
// The breakables draw straight through cgame: only the machine where one broke showed it. It sends the
// same call to the partner (brush models and sound indexes match: same map, the host's configstrings).

extern void CG_Chunks( int owner, vec3_t origin, const vec3_t normal, const vec3_t mins, const vec3_t maxs,
	float speed, int numChunks, material_t chunkType, int customChunk, float baseScale, int customSound );
extern void CG_MiscModelExplosion( vec3_t mins, vec3_t maxs, int size, material_t chunkType );
extern void CG_DoGlass( vec3_t verts[4], vec3_t normal, vec3_t dmgPt, vec3_t dmgDir, float dmgRadius );
extern void cgi_R_GetBModelVerts( int bmodelIndex, vec3_t *verts, vec3_t normal );
extern cgs_t cgs;

void G_CoopBreakChunks( int owner, vec3_t origin, const vec3_t normal, const vec3_t mins, const vec3_t maxs,
	float speed, int numChunks, material_t chunkType, int customChunk, float baseScale, int customSound ) {
	CG_Chunks( owner, origin, normal, mins, maxs, speed, numChunks, chunkType, customChunk, baseScale, customSound );
	if ( g_coopMode != COOP_MODE_SOLO ) {
		G_CoopSend( "fxchunks %d %.1f %.1f %.1f %.3f %.3f %.3f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %d %d %d %.4f %d",
			owner, origin[0], origin[1], origin[2], normal[0], normal[1], normal[2], mins[0], mins[1], mins[2],
			maxs[0], maxs[1], maxs[2], speed, numChunks, (int)chunkType, customChunk, baseScale, customSound );
	}
}

void G_CoopBreakExplosion( vec3_t mins, vec3_t maxs, int size, material_t chunkType ) {
	CG_MiscModelExplosion( mins, maxs, size, chunkType );
	if ( g_coopMode != COOP_MODE_SOLO ) {
		G_CoopSend( "fxexplode %.1f %.1f %.1f %.1f %.1f %.1f %d %d", mins[0], mins[1], mins[2],
			maxs[0], maxs[1], maxs[2], size, (int)chunkType );
	}
}

void G_CoopBreakGlass( int bmodel, vec3_t dmgPt, vec3_t dmgDir, float dmgRadius ) {
	if ( g_coopMode != COOP_MODE_SOLO ) {
		G_CoopSend( "fxglass %d %.1f %.1f %.1f %.3f %.3f %.3f %.1f", bmodel, dmgPt[0], dmgPt[1], dmgPt[2],
			dmgDir[0], dmgDir[1], dmgDir[2], dmgRadius );
	}
}

// argv first..first+2 as a vector (NaN and inf fail)
static qboolean G_CoopArgVec( int first, vec3_t out ) {
	for ( int i = 0; i < 3; i++ ) {
		out[i] = (float)atof( gi.argv( first + i ) );
		if ( !( fabs( out[i] ) <= 65536.0f ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

static void G_CoopCmd_Fx( const char *name ) {
	vec3_t a, b, c, d;
	if ( !Q_stricmp( name, "fxchunks" ) ) {
		const int owner = atoi( gi.argv( 2 ) ), num = atoi( gi.argv( 16 ) ), type = atoi( gi.argv( 17 ) );
		if ( gi.argc() != 21 || owner < 0 || owner >= MAX_GENTITIES || num < 0 || num > 512 || type <= MAT_METAL - 1
			|| type >= NUM_MATERIALS || !G_CoopArgVec( 3, a ) || !G_CoopArgVec( 6, b ) || !G_CoopArgVec( 9, c )
			|| !G_CoopArgVec( 12, d ) ) {
			return;
		}
		if ( type != MAT_NONE ) {
			CG_Chunks( owner, a, b, c, d, atof( gi.argv( 15 ) ), num, (material_t)type, atoi( gi.argv( 18 ) ),
				atof( gi.argv( 19 ) ), atoi( gi.argv( 20 ) ) );
		}
		gi.Printf( "COOP: drew the partner's chunks (material %d, %d)\n", type, num );
	} else if ( !Q_stricmp( name, "fxexplode" ) ) {
		const int size = atoi( gi.argv( 8 ) ), type = atoi( gi.argv( 9 ) );
		if ( gi.argc() != 10 || size < 0 || size > 2 || type < 0 || type >= NUM_MATERIALS
			|| !G_CoopArgVec( 2, a ) || !G_CoopArgVec( 5, b ) ) {
			return;
		}
		CG_MiscModelExplosion( a, b, size, (material_t)type );
		gi.Printf( "COOP: drew the partner's explosion (material %d)\n", type );
	} else {
		const int bmodel = atoi( gi.argv( 2 ) );
		if ( gi.argc() != 10 || bmodel < 1 || bmodel >= cgs.numInlineModels || !cgs.inlineDrawModel[bmodel]
			|| !G_CoopArgVec( 3, a ) || !G_CoopArgVec( 6, b ) ) {
			return;
		}
		vec3_t verts[4], normal;
		cgi_R_GetBModelVerts( cgs.inlineDrawModel[bmodel], verts, normal );	// as funcGlassDie: our copy of the brush
		CG_DoGlass( verts, normal, a, b, atof( gi.argv( 9 ) ) );
		gi.Printf( "COOP: drew the partner's glass (model %d)\n", bmodel );
	}
}

// ---------------------------------------------------------------- dispatcher and testing

// testing: "coop_guest <command>" on the host runs a coop_ command in the guest's game, so one host cfg
// times both players. The guest takes it only with +set coop_testremote 1.
void G_CoopGuest_f( void ) {
	char text[256] = "";
	for ( int i = 1; i < gi.argc(); i++ ) {
		Q_strcat( text, sizeof( text ), va( "%s%s", i > 1 ? " " : "", gi.argv( i ) ) );
	}
	G_CoopSend( "gtest \"%s\"", text );	// not "test": g_coop_cine.cpp has that one
}

static void G_CoopCmd_Test( void ) {
	const char *text = gi.argv( 2 );
	if ( !gi.cvar( "coop_testremote", "0", 0 )->integer || ( Q_stricmpn( text, "coop_", 5 ) && text[0] != '+' && text[0] != '-' ) || strchr( text, ';' ) || strchr( text, '\n' ) ) {
		gi.Printf( "COOP: test command refused: %s\n", text );
		return;
	}
	gi.SendConsoleCommand( va( "%s\n", text ) );
}

qboolean G_CoopWorldCommand( const char *name ) {
	if ( !Q_stricmp( name, "pickup" ) ) {
		G_CoopCmd_Pickup();
	} else if ( !Q_stricmp( name, "fxchunks" ) || !Q_stricmp( name, "fxexplode" ) || !Q_stricmp( name, "fxglass" ) ) {
		G_CoopCmd_Fx( name );
	} else if ( !Q_stricmp( name, "held" ) ) {
		G_CoopCmd_Held();
	} else if ( !Q_stricmp( name, "sgive" ) ) {
		G_CoopCmd_StationGive();
	} else if ( !Q_stricmp( name, "gtest" ) ) {
		G_CoopCmd_Test();
	} else if ( !Q_stricmp( name, "keygive" ) || !Q_stricmp( name, "keytake" ) ) {
		G_CoopCmd_Key();
	} else {
		return qfalse;
	}
	return qtrue;
}

// console: coop_dropitem <classname> [me|partner] [keyname] - an item of ours at that player's feet (testing)
void G_CoopDropItem_f( void ) {
	extern gentity_t *LaunchItem( gitem_t *item, const vec3_t origin, const vec3_t velocity, char *target );
	gitem_t *item = gi.argc() >= 2 ? FindItem( gi.argv( 1 ) ) : NULL;
	const int who = !Q_stricmp( gi.argv( 2 ), "partner" ) ? 1 : 0;
	if ( !item || !g_entities[who].inuse || !g_entities[who].client ) {
		gi.Printf( "usage: coop_dropitem <classname> [me|partner] [keyname]\n" );
		return;
	}
	vec3_t origin, velocity = { 0, 0, 0 };
	VectorCopy( g_entities[who].currentOrigin, origin );
	gentity_t *ent = LaunchItem( item, origin, velocity, NULL );
	ent->flags &= ~FL_DROPPED_ITEM;		// like a map item
	ent->e_ThinkFunc = thinkF_NULL;		// stays until taken
	ent->nextthink = -1;
	if ( gi.argc() > 3 ) {
		ent->message = G_NewString( gi.argv( 3 ) );
	}
	gi.Printf( "COOP: dropped %s as entity %d at player %d\n", item->classname, ent->s.number, who );
}

// testing: an entity by number, targetname, key message or classname (the index'th match)
static qboolean G_CoopEntMatches( const gentity_t *ent, const char *name ) {
	return (qboolean)( ( ent->targetname && !Q_stricmp( ent->targetname, name ) )
		|| ( ent->message && !Q_stricmp( ent->message, name ) )
		|| ( ent->classname && !Q_stricmp( ent->classname, name ) )
		|| ( ent->NPC_type && !Q_stricmp( ent->NPC_type, name ) ) );
}

gentity_t *G_CoopFindEnt( const char *name, int index ) {
	if ( name[0] >= '0' && name[0] <= '9' ) {
		const int n = atoi( name );
		return ( n >= 0 && n < ENTITYNUM_WORLD && PInUse( n ) ) ? &g_entities[n] : NULL;
	}
	for ( int i = 0; i < globals.num_entities; i++ ) {
		if ( PInUse( i ) && G_CoopEntMatches( &g_entities[i], name ) && index-- <= 0 ) {
			return &g_entities[i];
		}
	}
	return NULL;
}

// console: coop_list <name> - list the matching entities (testing)
void G_CoopFind_f( void ) {
	int found = 0;
	for ( int i = 0; i < globals.num_entities && found < 20; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( PInUse( i ) && G_CoopEntMatches( ent, gi.argv( 1 ) ) ) {
			vec3_t c;
			VectorAdd( ent->absmin, ent->absmax, c );
			VectorScale( c, 0.5f, c );
			gi.Printf( "COOP: found %d %s targetname %s health %d owner %d at %.0f %.0f %.0f flags 0x%x sv 0x%x\n", i,
				ent->classname, ent->targetname ? ent->targetname : "-", ent->health, G_CoopOwner( ent ), c[0], c[1], c[2],
				ent->spawnflags, ent->svFlags );
			found++;
		}
	}
	gi.Printf( "COOP: find %s: %d\n", gi.argv( 1 ), found );
}

// console: coop_goto <name> [index] [dz] - our player jumps to that entity (testing)
void G_CoopGoto_f( void ) {
	gentity_t *ent = gi.argc() >= 2 ? G_CoopFindEnt( gi.argv( 1 ), atoi( gi.argv( 2 ) ) ) : NULL;
	gentity_t *player = &g_entities[0];
	if ( !ent || !player->client ) {
		gi.Printf( "COOP: goto %s: not found\n", gi.argv( 1 ) );
		return;
	}
	vec3_t origin;
	if ( ent->client ) {
		VectorCopy( ent->currentOrigin, origin );
	} else {
		VectorAdd( ent->absmin, ent->absmax, origin );
		VectorScale( origin, 0.5f, origin );
	}
	origin[2] += gi.argc() > 3 ? atof( gi.argv( 3 ) ) : 0;
	vec3_t angles;
	VectorCopy( player->client->ps.viewangles, angles );
	if ( gi.argc() > 4 ) {		// that far behind a gun, facing where it points
		vec3_t fwd;
		VectorSet( angles, 0, ent->s.angles[YAW] + ent->pos1[YAW], 0 );
		AngleVectors( angles, fwd, NULL, NULL );
		VectorMA( origin, -atof( gi.argv( 4 ) ), fwd, origin );
	}
	gi.Printf( "COOP: going to %d (%s) at %.0f %.0f %.0f\n", ent->s.number, ent->classname, origin[0], origin[1], origin[2] );
	TeleportPlayer( player, origin, angles );
}

void G_CoopInv_f( void ) {
	G_CoopPrintInv( "coop_inv" );
}
