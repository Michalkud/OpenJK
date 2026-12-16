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
void		G_CoopSetOwner( gentity_t *ent, int owner );			// who simulates it from now on (vehicles)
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
// g_coop_gaps.cpp
void		G_CoopSaberChoiceFrame( void );							// G_RunFrame
qboolean	G_CoopNoSaberLock( const gentity_t *a, const gentity_t *b );
qboolean	G_CoopNoViewEntity( const gentity_t *self, const gentity_t *view );
qboolean	G_CoopReplicaDeflects( gentity_t *missile, gentity_t *npc, trace_t *trace );
void		G_CoopSend( const char *fmt, ... );
void		G_CoopEnts_f( void );									// console: coop_ents
void		G_CoopHurt_f( void );									// console: coop_hurt <ent> <damage>
void		G_CoopUse_f( void );									// console: coop_use <ent>

// g_coop_test.cpp: smoke-test hooks for tools/ja/smoke.py, off unless the cvar coop_test_dir is set
void		G_CoopTestFrame( void );									// G_RunFrame
void		G_CoopTestExit( gentity_t *self, gentity_t *activator );	// target_level_change_use
void		G_CoopTest_f( void );									// console: coop_test ...
// g_coop_force.cpp: combat and identity of the players
struct coopEntExtra_s;
extern qboolean		g_coopMirroring;		// running the partner's grip/drain: no damage here
extern gentity_t	*g_coopThrowTarget;		// ForceThrow for this one target (the partner chose it)
extern gentity_t	*g_coopTeleTarget;		// ForceTelepathy on this one (the partner chose it)
void		G_CoopForceInit( void );
void		G_CoopForceFrame( void );								// G_RunFrame
qboolean	G_CoopForceCommand( const char *name );					// qtrue: one of ours
void		G_CoopForcePuppetSpawned( void );
void		G_CoopApplySabers( playerState_t *ps, const playerState_t *in );	// a replica's ps, our saberInfo kept
void		G_CoopPuppetSaber( gentity_t *ent, const struct coopEntExtra_s *ex );
void		G_CoopReplicaSaberEnt( gentity_t *ent );
void		G_CoopFreePuppetSaber( gentity_t *ent );
void		G_CoopForwardDrain( gentity_t *self, gentity_t *target, int points );
qboolean	G_CoopForwardThrow( gentity_t *self, gentity_t *target, qboolean pull );
qboolean	G_CoopForwardMindTrick( gentity_t *self, gentity_t *target );
void		G_CoopLook_f( void );									// console: coop_look, coop_force, coop_who
void		G_CoopForce_f( void );
void		G_CoopWho_f( void );
void		G_CoopNpcForce_f( void );								// console: coop_npcforce
// campaign progression (g_coop_flow.cpp)
void		G_CoopFlowInit( void );
void		G_CoopFlowFrame( void );								// G_RunFrame: the host tells the guest its progression
void		G_CoopSync_f( void );									// console: coop_sync (the engine, coop_flow.cpp)
void		G_CoopCmd_Progress( void );								// game commands "progress" and "skiplevel"
void		G_CoopCmd_SkipLevel( void );
void		G_CoopSkipLevel_f( void );								// console: coop_skiplevel
void		G_CoopProgress_f( void );								// console: coop_progress
