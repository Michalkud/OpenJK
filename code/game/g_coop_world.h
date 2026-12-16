#pragma once
// Coop: the world as both players touch it (g_coop_world.cpp): pickups, keys.

// a "player" entity: ours (0) or the partner's puppet (1); solo: entity 0 only (MAX_CLIENTS 1 without coop)
#define G_COOP_PLAYERNUM( n )	( (n) < MAX_CLIENTS )

qboolean	G_CoopWorldCommand( const char *name );					// G_Coop_GameCommand: qtrue = a world command
void		G_CoopItemReset( int num );								// G_CoopEntityInit
int			G_CoopItemTakenBits( int num );							// replication of who took a weapon item
void		G_CoopItemSetTakenBits( int num, int bits );
qboolean	G_CoopItemTakenBy( const gentity_t *item, const gentity_t *player );	// this player already has this weapon
qboolean	G_CoopItemHidden( int num );							// cgame: our player took this weapon
qboolean	G_CoopItemSkipPrediction( int num );					// cgame: the item's owner decides the pickup
qboolean	G_CoopItemTake( const gentity_t *item, const gentity_t *player, qboolean *first );	// qtrue: the item can go
void		G_CoopSendPickup( const gentity_t *item );				// the partner gets this item
gentity_t	*G_CoopKeyHolder( gentity_t *activator );				// whose keys a lock checks
void		G_CoopKeyTaken( const char *keyname );					// our player got a key: the partner's too
void		G_CoopKeyUsed( const char *keyname );					// a lock took a key: the partner's goes too

// breakables draw through cgame, not events: these draw here and in the partner's game (g_breakable.cpp)
void		G_CoopBreakChunks( int owner, vec3_t origin, const vec3_t normal, const vec3_t mins, const vec3_t maxs,
				float speed, int numChunks, material_t chunkType, int customChunk, float baseScale, int customSound = 0 );
void		G_CoopBreakExplosion( vec3_t mins, vec3_t maxs, int size, material_t chunkType );
void		G_CoopBreakGlass( int bmodel, vec3_t dmgPt, vec3_t dmgDir, float dmgRadius );	// the sender's side only

// a station the partner used gave its puppet armor, health or ammo: the partner's player gets the same
void		G_CoopGiveBegin( const gentity_t *puppet );
void		G_CoopGiveEnd( const gentity_t *puppet );

// every frame: a monster's grab of one machine's puppet holds the other machine's player
void		G_CoopHeldFrame( gentity_t *puppet );

void		G_CoopDropItem_f( void );								// console: coop_dropitem <classname> [me|partner] [keyname]
void		G_CoopGuest_f( void );									// console: coop_guest <coop_ command>
void		G_CoopInv_f( void );									// console: coop_inv
gentity_t	*G_CoopFindEnt( const char *name, int index );			// testing: number, targetname, message, classname, NPC_type
void		G_CoopFind_f( void );									// console: coop_list <name>
void		G_CoopGoto_f( void );									// console: coop_goto <name> [index] [dz]
