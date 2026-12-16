#pragma once
// Coop (2 players) in the Jedi Academy game module: the prototype (M1) port of codeJK2/game/g_coop*.
// The engine side lives in code/coop. Each machine runs the whole game; every entity has an owner
// (host or guest) who simulates it, the other machine replays it from the owner's snapshots.
// Entity 0 is this machine's player, entity 1 the partner's puppet.

#define COOP_MODE_SOLO		0
#define COOP_MODE_HOST		1		// same values as the engine's coopRole_t and coopOwner_t
#define COOP_MODE_GUEST		2

extern int		g_coopMode;				// latched in InitGame from the engine cvar coop_role

void		G_CoopInitGame( void );									// InitGame, before any entity spawns
void		G_CoopSpawnRange( int *first, int *lastExclusive, qboolean *topDown );	// G_Spawn: where and in which direction
void		G_CoopHookImports( void );								// GetGameAPI, after gi = *import
void		G_CoopSetExports( game_export_t *ge );					// GetGameAPI

int			G_CoopOwner( const gentity_t *ent );
qboolean	G_CoopOwnsEnt( const gentity_t *ent );					// solo: always qtrue
void		G_CoopEntityInit( gentity_t *ent );						// G_InitGentity

qboolean	G_CoopIsPhysicalTrigger( const gentity_t *ent );
qboolean	G_CoopRunsLocally( const gentity_t *ent );				// G_RunFrame: think/move here
void		G_CoopRunReplica( gentity_t *ent );						// G_RunFrame: the partner runs it, we replay it
qboolean	G_CoopBlockTouch( const gentity_t *self );
qboolean	G_CoopBlockDamage( const gentity_t *targ );

// interactions across the ownership boundary, sent to the owner as game commands
void		G_CoopForwardDamage( gentity_t *targ, gentity_t *inflictor, gentity_t *attacker, const vec3_t dir,
				const vec3_t point, int damage, int dflags, int mod, int hitLoc );
qboolean	G_CoopForwardUse( gentity_t *self, gentity_t *other, gentity_t *activator );	// guest: qtrue = sent to the host
qboolean	G_CoopNoFriendlyFire( const gentity_t *targ, const gentity_t *attacker );

qboolean	G_CoopPartnerInWorld( void );
void		G_CoopSend( const char *fmt, ... );
void		G_CoopEnts_f( void );									// console: coop_ents
void		G_CoopHurt_f( void );									// console: coop_hurt <ent> <damage>
void		G_CoopUse_f( void );									// console: coop_use <ent>

// g_coop_test.cpp: smoke-test hooks for tools/ja/smoke.py, off unless the cvar coop_test_dir is set
void		G_CoopTestFrame( void );									// G_RunFrame
void		G_CoopTestExit( gentity_t *self, gentity_t *activator );	// target_level_change_use
void		G_CoopTest_f( void );									// console: coop_test ...
