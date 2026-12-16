// Coop: the world as both players touch it - item pickups and the team's keys (a port of the item and
// key parts of codeJK2/game/g_coop_act.cpp).
#include "g_local.h"
#include "g_functions.h"
#include "g_items.h"
#include "g_coop.h"
#include "g_coop_world.h"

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
	gi.Printf( "COOP: inv (%s): weapons 0x%x health %d armor %d blaster %d supplykeys %d securitykeys %d%s at %.0f %.0f %.0f\n", why,
		ps->stats[STAT_WEAPONS], player->health, ps->stats[STAT_ARMOR], ps->ammo[AMMO_BLASTER],
		ps->inventory[INV_GOODIE_KEY], ps->inventory[INV_SECURITY_KEY], keys,
		player->currentOrigin[0], player->currentOrigin[1], player->currentOrigin[2] );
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
		G_CoopPrintInv( "partner took a key" );
	} else {
		if ( goodie ) {
			INV_GoodieKeyTake( player );
		} else {
			INV_SecurityKeyTake( player, keyname );
		}
		G_CoopPrintInv( "partner used a key" );
	}
}

// ---------------------------------------------------------------- dispatcher and testing

qboolean G_CoopWorldCommand( const char *name ) {
	if ( !Q_stricmp( name, "pickup" ) ) {
		G_CoopCmd_Pickup();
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

void G_CoopInv_f( void ) {
	G_CoopPrintInv( "coop_inv" );
}
