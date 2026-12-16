#pragma once
// Coop: death and survival of two players (g_coop_life.cpp)

void		G_CoopLifeInit( void );									// InitGame, after G_CoopInitGame
void		G_CoopLifeFrame( void );								// G_RunFrame
qboolean	G_CoopRespawnThink( gentity_t *ent );					// ClientThink, our player dead: qtrue = coop handles it
qboolean	G_CoopPartnerAlive( void );								// our death waits for a respawn, not a reload
qboolean	G_CoopRespawnShield( const gentity_t *targ, int dflags, int mod );	// G_Damage: our just revived player is not hurt yet
qboolean	G_CoopHoldLevelChange( const char *mapname, const char *spawntarget, qboolean hub );	// G_ChangeMap, our player dead
void		G_CoopSpawnedPlayer( gentity_t *ent );					// ClientSpawn: a carried state with health 0
qboolean	G_CoopSaveEnt( const gentity_t *ent );					// WriteGEntities: the partner's entities are not ours to save
void		G_CoopBeforeSave( void );								// engine export: before any save is written
void		G_CoopAfterLoad( qboolean qbAutosave );					// ReadLevel, at its end
void		G_CoopLifeCommand( const char *name );					// game commands of this file
