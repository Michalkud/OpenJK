
#pragma once
// Coop (2 players) in the JK2 game DLL. The engine side lives in code/coop.

#define COOP_MODE_SOLO		0
#define COOP_MODE_HOST		1		// same values as the engine's coopRole_t and coopOwner_t
#define COOP_MODE_GUEST		2

extern int		g_coopMode;				// latched in InitGame from the engine cvar coop_role, fixed for the level
extern qboolean	g_coopSpawningReplica;	// G_SpawnAtNum is building a replica of a host entity

void		G_CoopInitGame( void );									// InitGame, before any entity spawns
void		G_CoopSpawnRange( int *first, int *lastExclusive, qboolean *topDown );	// G_Spawn: where and in which direction
qboolean	G_CoopFreeSlots( int n );								// G_Spawn has n free slots (none: G_Error)
void		G_CoopHookImports( void );								// GetGameAPI, after gi = *import

// ownership (design 2, 3, 6): the owner simulates an entity, the other machine only replays it
int			G_CoopOwner( const gentity_t *ent );					// COOP_MODE_HOST or COOP_MODE_GUEST
int			G_CoopPartnerMode( void );								// the other machine's mode
qboolean	G_CoopOwnsEnt( const gentity_t *ent );					// solo: always qtrue
void		G_CoopSetOwner( gentity_t *ent, int owner );
void		G_CoopEntityInit( gentity_t *ent );						// G_InitGentity: owner by who allocates, portal count 0
void		G_CoopNpcSlotInit( int n );								// ...and no NPC kill or repair left from the slot's last entity

// what the guest may do to host entities (M5 turns the blocked cases into messages to the host)
qboolean	G_CoopIsPhysicalTrigger( const gentity_t *ent );		// design 17: each machine runs these for its own player
qboolean	G_CoopRunsLocally( const gentity_t *ent );				// G_RunFrame: think/move here
qboolean	G_CoopBlockUse( const gentity_t *self );
qboolean	G_CoopBlockTouch( const gentity_t *self );
qboolean	G_CoopBlockDamage( const gentity_t *targ );

// areaportals: net count of open calls per entity (the engine keeps reference counts)
void		G_CoopAdjustAreaPortal( gentity_t *ent, qboolean open );
int			G_CoopPortalCount( int entNum );
int			G_CoopPortalsSize( void );								// the save keeps the counts with the engine's (g_savegame.cpp, chunk COP2)
void		G_CoopPortalsWrite( void *dst );
void		G_CoopPortalsRead( const void *src );

void		G_CoopEnts_f( void );									// console: coop_ents

// replicas (g_coop.cpp, g_coop_replica.cpp)
gentity_t	*G_SpawnAtNum( int num );								// a replica on exactly this free slot, owned by the host
int			G_Coop_EntityOwner( int entNum );						// game exports, see code/game/coop_shared.h
void		G_Coop_GetEntityExtra( int entNum, coopEntExtra_t *out );
void		G_Coop_ApplyEntity( int entNum, const entityState_t *es, const playerState_t *ps, const coopEntExtra_t *ex );
void		G_Coop_FreeEntity( int entNum );
void		G_CoopEntInfo_f( void );								// console: coop_entinfo <num>
// game commands to the partner's game (code/coop: reliable "g <text>")
int			G_CoopWireNum( int entNum );							// our entity number in the partner's numbering
qboolean	G_CoopPartnerInWorld( void );
void		G_CoopSend( const char *fmt, ... );						// "<name> <args>", dropped when the partner is not here
qboolean	G_CoopSendChecked( const char *text );					// G_CoopSend of a ready line: qfalse dropped (queue full, ...)
qboolean	G_CoopNpcMigrationAllowed( void );						// host: the guest can take NPCs (and give them back)
void		G_Coop_GameCommand( void );								// game export: argv(1) is the name
void		G_CoopGTest_f( void );									// console: coop_gtest <text>
// interactions across the ownership boundary (g_coop_act.cpp, design 7, 16-19)
void		G_CoopForwardDamage( gentity_t *targ, gentity_t *inflictor, gentity_t *attacker, const vec3_t dir,
				const vec3_t point, int damage, int dflags, int mod, int hitLoc );	// G_Damage on a target we do not own
qboolean	G_CoopForwardUse( gentity_t *self, gentity_t *other, gentity_t *activator );	// qtrue: not ours, sent / dropped
qboolean	G_CoopSharedItem( const gitem_t *item );				// keys: both players get them
qboolean	G_CoopKylesItem( const gitem_t *item );					// holocrons: Kyle gets them, whoever touches them
gentity_t	*G_CoopKeyHolder( gentity_t *activator );				// whose keys a lock checks: a player's use, our player's (the team's)
void		G_CoopKeyTaken( const char *keyname, const gentity_t *body );	// our player got a key from a body: the partner's too
void		G_CoopSendKeys( void );									// host: the guest's keys become ours (it came without its state)
void		G_CoopKeyUsed( const char *keyname );					// a lock took a key from our player: the partner's goes too
qboolean	G_CoopItemTakenBy( const gentity_t *item, const gentity_t *player );	// weapons: this player has taken it
qboolean	G_CoopItemTake( const gentity_t *item, const gentity_t *player, qboolean *first );	// qtrue: the item can go
qboolean	G_CoopItemHidden( int num );							// cgame: our player took this weapon
void		G_CoopItemReset( int num );								// a new entity in this slot
int			G_CoopItemTakenBits( int num );							// replication of who took a weapon item
void		G_CoopItemSetTakenBits( int num, int bits );
void		G_CoopSendPickup( const gentity_t *item );				// the partner gets this item
void		G_CoopStationGive( const gentity_t *player, int armor, int blaster, int powerCell, int metalBolts );	// a shield/ammo station gave the partner's puppet this: the partner's player gets it
void		G_CoopSendChunks( int owner, const vec3_t origin, const vec3_t normal, const vec3_t mins, const vec3_t maxs,
				float speed, int numChunks, int chunkType, int customChunk, float baseScale );	// g_breakable.cpp: the partner draws the same chunks
void		G_CoopSendExplosion( const vec3_t mins, const vec3_t maxs, int size, int chunkType );	// ...and the same explosion
void		G_CoopSendGlass( int bmodel, const vec3_t dmgPt, const vec3_t dmgDir, float dmgRadius );	// funcGlassDie: ...and the same shards
void		G_CoopSendVoice( const gentity_t *ent, int channel, const char *soundPath );	// Q3_PlaySound: a script's voice line, for the guest (issue #12)
qboolean	G_CoopDropPaired( int num );							// a dropped weapon each machine runs a copy of
void		G_CoopWeaponDropped( gentity_t *dropped );				// host, TossClientItems: the guest drops its copy
void		G_CoopDropTaken( const gentity_t *item );				// Touch_Item: our player took a paired drop
void		G_CoopDropMove( gentity_t *old );						// guest: a host entity takes the slot of our paired drop
void		G_CoopNpcLocalLost( const gentity_t *lost );			// guest: a host entity takes the slot of one of our own
void		G_CoopNpcRepair( void );								// ...and once it is in: our NPCs get a goal (and saber) again
qboolean	G_CoopForwardThrow( gentity_t *self, gentity_t *target, qboolean pull );	// qtrue: the target's owner pushes it
void		G_CoopForwardAlert( int type, const gentity_t *owner, const vec3_t pos, float radius, int alertLevel, float extra );	// AddSound/SightEvent
void		G_CoopRunPuppet( gentity_t *ent );						// G_RunFrame, entity 1
void		G_CoopUnstickBegin( gentity_t *ent );					// ClientThink_real around Pmove: partner bodies we are inside are not solid
void		G_CoopUnstickEnd( void );
void		G_CoopHurt_f( void );									// console: coop_hurt <entity> <damage> [hitloc]
void		G_CoopUse_f( void );									// console: coop_use <entity>
// NPC authority migration (g_coop_npc.cpp, design 6, 9)
void		G_CoopNpcInit( void );
void		G_CoopNpcFrame( void );									// G_RunFrame (host): who should run which NPC
qboolean	G_CoopNpcGiving( const gentity_t *ent );				// handed to the partner, frozen until it confirms
#define COOP_SET_TEAM		1
#define COOP_SET_ENEMYTEAM	2
#define COOP_SET_NOTARGET	4
void		G_CoopNpcScriptSet( const gentity_t *ent, int what );	// Q3_Set (host): a script set COOP_SET_* on an NPC the guest runs
void		G_CoopGiveNpc( gentity_t *ent );
qboolean	G_CoopPullAllToHost( qboolean pull );					// host: qtrue when every NPC is home
qboolean	G_CoopNpcDeathToHost( gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod, int dflags, int hitLoc );	// GEntity_DieFunc: a guest NPC dies on the host
qboolean	G_CoopNpcKeep( gentity_t *ent );						// host: a guest NPC that would be freed comes home
qboolean	G_CoopNpcDeathToOwner( gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod, int dflags, int hitLoc );	// GEntity_DieFunc (host): a guest NPC comes home first
qboolean	G_CoopNpcRemoveAtOwner( gentity_t *self );				// Q3_RemoveEnt (host): the same for an NPC a script removes
void		G_CoopNpcPendingDeath( gentity_t *ent );				// host: that death, once the NPC is back
qboolean	G_CoopMayFreeSaber( const gentity_t *owner, int saberNum );	// Q3_RemoveEnt: the blade in that slot is owner's
void		G_CoopNpcFreed( gentity_t *ent );						// before freeing a replica NPC: its goal entity goes with it
void		G_CoopNpcBeforeSave( void );							// Coop_BeforeSave (host): kills waiting for their NPC happen now
qboolean	G_CoopNpcHeld( const gentity_t *ent );					// G_CoopRunsLocally: our NPC has no goal entity yet
void		G_CoopNpcLoadedSabers( void );							// ReadLevel: NPCs saved while the guest ran them
void		G_CoopNpcCommand( const char *name );
void		G_CoopNpcs_f( void );									// console: coop_npcs
void		G_CoopNpcGive_f( void );								// console: coop_npcgive <entity>
// replica motion (design 4, 16)
void		G_CoopRunReplica( gentity_t *ent );						// G_RunFrame on the guest, every host entity
void		G_CoopRunReplicaMover( gentity_t *ent );				// g_mover.cpp: a host mover pushes only our entities
void		G_CoopPartnerBlocks( gentity_t *ent );					// g_mover.cpp, host: the guest's player is in this mover's way (issue #29)
void		G_CoopSetPortalCount( gentity_t *ent, int count );		// match the host's areaportal open count
// two players (g_coop.cpp, M7): entity 0 is our player, entity 1 the partner's puppet
qboolean	G_IsPlayer( const gentity_t *ent );
gentity_t	*G_PlayerNum( int i );									// NULL when that player is not here
gentity_t	*G_ClosestPlayer( const vec3_t org, qboolean aliveOnly );	// never NULL: falls back to entity 0
qboolean	G_AnyPlayerAlive( void );
// player 2 as Jan / Luke (g_coop_p2.cpp, M8, design 11, 15, 26)
#define COOP_P2_NONE		0
#define COOP_P2_JAN			1
#define COOP_P2_LUKE		2
extern int	g_coopP2Char;
void		G_CoopP2Init( void );
void		G_CoopP2Frame( void );									// G_RunFrame (host): decide, tell the guest, Luke's Force
void		G_CoopP2Command( const char *name );
const char	*G_CoopP2Name( void );									// "jan" / "luke"
qboolean	G_CoopP2HasForce( void );
qboolean	G_CoopP2SendChar( void );								// host: p2char now, qfalse while undecided
void		G_CoopP2Restrict( gentity_t *ent );						// guest as Jan: no saber, no Force
void		G_CoopP2Voice( int clientNum );							// guest as Jan / Luke: that character's sound sets
qboolean	G_CoopJanTakesSaber( const gentity_t *item );			// host: Jan's puppet touched a saber Kyle has not got: Kyle takes it
void		G_CoopP2ForceResend( void );								// host: p2force again (after a p2restore)
void		G_CoopNoteCarriedWeapons( const gentity_t *ent, int weapons );	// host: Kyle's carried weapons (the choice of player 2)
qboolean	G_CoopFindSpotNear( gentity_t *ent, const vec3_t org, vec3_t out );
void		G_CoopTeleportNear( gentity_t *ent, const vec3_t org );	// next to org, never telefragging
qboolean	G_CoopPlacedOnto( void );								// the last G_CoopTeleportNear put us onto the partner's ground itself
void		G_CoopHoldWeapon( gclient_t *cl );						// a weapon in hand when the held one is none or not owned
qboolean	G_CoopOntoPartner( void );								// the respawn going on puts us onto the partner (no free spot)
// cutscenes (g_coop_cam.cpp, M9, design 14, 21)
struct interface_export_s;
void		G_CoopCamGroup( const gentity_t *ent, const char *group );	// Q3_CameraGroup
void		G_CoopCamGroupSettings( void );							// Q3_CameraGroupZOfs / Tag
qboolean	G_CoopCinematicSkipPressed( void );						// qtrue: skip now
void		G_CoopCamCommand( const char *name );
void		G_CoopCamFrame( void );								// G_CoopLifeFrame: a guest that comes into a running cutscene joins it
void		G_CoopHookCamera( struct interface_export_s *pe );		// Interface_Init: camera calls also go to the guest
// death, respawn, player 2's state, skipping levels (g_coop_life.cpp, M10, design 10, 13, 22-24)
void		G_CoopLifeInit( void );
void		G_CoopTrackInit( void );			// g_coop_track.cpp: the progress record
void		G_CoopTrackFrame( void );
void		G_CoopState_f( void );									// console: coop_state
void		G_CoopTrackEvent( const char *event );
void		G_CoopLifeFrame( void );								// G_RunFrame
void		G_CoopLifeCommand( const char *name );
qboolean	G_CoopRespawnThink( gentity_t *ent );					// ClientThink, dead: qtrue = coop handles it
qboolean	G_CoopPartnerAlive( void );							// our death waits for a respawn, not a reload
int			G_CoopRespawnLeftMs( void );						// cgame: ms to our respawn, 0 due, -1 none coming
void		G_CoopNoteFallFade( void );							// a falling death faded our view to black, locked the camera
void		G_CoopClearFallFade( void );						// the revive and the death camera's follow undo it
qboolean	G_CoopHoldLevelChange( const char *mapname, const char *spawntarget, qboolean hub );	// G_ChangeMap, our player dead: qtrue = held for the respawn
void		G_CoopNoteDeathObjectives( const gentity_t *ent );		// player_die, before it fails the pending objectives
qboolean	G_CoopKeepsDeathWeapon( const gentity_t *self );		// TossClientItems: a dead coop player drops no weapon item
void		G_CoopUndyingBeaten( const gentity_t *targ );			// G_Damage: undying, down to 1 health (player 2's counts as Kyle's)
qboolean	G_CoopRespawnShield( const gentity_t *targ, int dflags, int mod );	// G_Damage: our just revived player is not hurt yet
void		G_CoopNoteDanger( const gentity_t *targ, const gentity_t *inflictor, const gentity_t *attacker, int mod );	// G_Damage: the world hurt our player here
qboolean	G_CoopNearDanger( const vec3_t spot );					// placing our player: the world hurt it near spot lately
qboolean	G_CoopNearCrusher( const vec3_t spot );					// placing our player: an awake hostile AT-ST could stand on it there
const gentity_t	*G_CoopCrusherReaching( const vec3_t spot );		// that crusher (the nearest in reach), NULL none
qboolean	G_CoopAnyCrusherAwake( void );							// an awake hostile crusher anywhere (the bot's planning skips the look without)
void		G_CoopPartnerGround( const vec3_t org, vec3_t out );		// where to put our player onto the partner: its last ground near org
qboolean	G_CoopBadSpot( const vec3_t spot );						// placing our player: the world killed a revive right there lately
qboolean	G_CoopDiedFalling( void );								// our dead player fell into a pit (the test bot counts the fall)
void		G_CoopTestLoadout( const char *mapname );				// InitGame: coop_testLoadout 1, a fresh map start gets what the campaign carries into it
void		G_CoopSkipLevel_f( void );								// console: coop_skiplevel
qboolean	G_CoopSaveEnt( const gentity_t *ent );					// WriteGEntities: ours, and the guest's NPCs
qboolean	G_CoopNoFriendlyFire( const gentity_t *targ, const gentity_t *attacker );	// G_Damage: players never hurt each other
void		G_CoopAlliesFollow( void );								// G_RunFrame (host): allies follow player 2 while Kyle is down
gentity_t	*G_CoopStandIn( void );									// host: the NPC of player 2's character, NULL if none
gentity_t	*G_CoopHiddenStandIn( const gentity_t *trigger );		// Touch_Multi (host): a player sets off the hidden companion's trigger
qboolean	G_CoopStandInMayTouch( gentity_t *ent, const gentity_t *trigger );	// Touch_Multi (host): the hidden companion's own touch
qboolean	G_CoopStandInSparedKill( const gentity_t *victim );		// Q3_Kill (host): no script kill of the companion player 2 plays
void		G_CoopStandInScriptPlaced( const gentity_t *ent );		// Q3_Set SET_ORIGIN / SET_TELEPORT_DEST (host): moved by a script
void		G_CoopNoteScriptNavGoal( const gentity_t *ent, int taskID );	// Q3_Set SET_NAVGOAL: the move a script waits on (-1: none set)
int			G_CoopNavNotesSize( void );								// the save: those notes (g_savegame.cpp, chunk COP2)
void		G_CoopNavNotesWrite( void *dst );
void		G_CoopNavNotesRead( const void *src );
void		G_CoopStandInRunFrame( void );							// G_RunFrame: hide / show the stand-in, the guest in cutscenes
// guns, turrets, cameras owned by who uses them (g_coop_act.cpp, design 26)
void		G_CoopClaimInit( void );
void		G_CoopClaimFrame( void );
qboolean	G_CoopClaimUse( gentity_t *self, gentity_t *activator );	// GEntity_UseFunc (host): qtrue = handled
qboolean	G_CoopClaimKeep( const gentity_t *ent );
void		G_CoopClaimLoaded( void );									// ReadLevel: guns the guest sat in are empty
// a script's view entity (SET_VIEWENTITY on "kyle": the kejim_base mouse droid) goes to the player who set it off
qboolean	G_CoopScriptViewEntity( gentity_t *self, gentity_t *view );	// Q3_SetViewEntity: qtrue = coop took care of it
void		G_CoopDriveFrame( void );								// G_RunFrame: hand-over of the view and the end of a drive
void		G_CoopScriptViewChange( void );							// Q3_SetViewEntity on player 0: no older view waits
void		G_CoopDriveSlotInit( int n );							// G_CoopEntityInit: a new entity is driven by no one
int			G_CoopNpcDriver( const gentity_t *ent );				// the player (0 host, 1 guest) driving this NPC, -1 none
gentity_t	*G_CoopScriptActivator( int ent );						// g_target.cpp: who set off the run that gave ent its commands
qboolean	G_CoopForwardMindTrick( gentity_t *self, gentity_t *target );	// ForceTelepathy: qtrue = the owner applies it
void		G_CoopTriggerInit( void );								// G_CoopInitGame: no trigger states from the previous map
void		G_CoopTriggerRecordSpawn( void );						// InitGame, after G_SpawnEntitiesFromString (host): the map's triggers
void		G_CoopTriggerFrame( void );								// G_RunFrame (host): triggers on/off to the guest
// one run of a script at a time (g_target.cpp, coop_script.h): who gave an entity the commands it carries out
void		G_CoopScriptInit( void );								// G_CoopInitGame: no runs from the previous map
void		G_CoopScriptAffect( int owner, int target );			// CSequencer::CheckAffect: owner's script hands target a block
void		G_CoopScriptRunOn( int ent );							// ICARUS_RunScript: a script of its own on ent
void		G_CoopScriptUpdated( int ent );							// CTaskManager::Update: ent carried out its new script's first commands
void		G_CoopScriptFrame( void );								// G_RunFrame (host): held uses of script runners fire once free
// a cutscene skip that began before the cutscene named its skip script (g_coop_cam.cpp, coop_skip.h)
void		G_CoopSkipBegin( qboolean hasScript );					// G_StartCinematicSkip
void		G_CoopSkipEnd( void );									// G_StopCinematicSkip, ClientThink when the camera is off
void		G_CoopSkipScriptNamed( const char *script );			// Q3_SetCinematicSkipScript
void		G_CoopSkipFrame( void );								// G_RunFrame (host): run a skip script named after the skip began
// traps that shut the way behind the players fire once both are past them (g_coop_seal.cpp, coop_seal.h, issue #7)
void		G_CoopSpeedClock( void );								// G_RunFrame, host: Force Speed of either player slows the world (issue #5)
void		G_CoopSealInit( void );									// G_CoopInitGame
qboolean	G_CoopSealHold( gentity_t *self, gentity_t *other );	// Touch_Multi (host): qtrue = held, not set off now
void		G_CoopSealFrame( void );								// G_RunFrame (host): held traps fire once both are past
void		G_CoopCrossNow_f( void );								// console: coop_crossnow (held traps fire now)
void		G_CoopSealWaitCmd( void );								// guest: "sealwait", the hint to wait for the partner
void		G_CoopHint_f( void );									// console: coop_hint "text" (the engine shows a pause notice with it)
void		G_CoopCenterPrint( const char *text );					// local only: coop messages (Czech, no diacritics: the fonts lack them)
void		G_CoopNpcInfo_f( void );								// console: coop_npcinfo
void		G_CoopDropPuppet_f( void );								// console: coop_droppuppet (testing)
void		G_CoopNpcMove_f( void );								// console: coop_npcmove <npc> <x> <y> <z> (testing)
void		G_CoopDropItem_f( void );								// console: coop_dropitem <classname> <x> <y> <z> (testing)
void		G_CoopGoto_f( void );									// console: coop_goto <entity, -1: last dropped item> (testing)
int			G_CoopLastDroppedItem( void );
// the test bot's body (g_coop_bot.cpp): drives our own player when bot_enable is 1
void		G_CoopBotNoteShot( const gentity_t *ent );										// FireWeapon: shots the bot fires
void		G_CoopBotNoteHit( const gentity_t *targ, const gentity_t *attacker, const vec3_t point );	// G_Damage: where the bot's hits land
void		G_CoopBotInit( void );									// InitGame
void		G_CoopBotFrame( void );									// G_RunFrame
qboolean	G_CoopBotOn( void );									// the bot drives our player (it wants the level's mesh)
qboolean	G_Coop_BotUserCmd( usercmd_t *cmd, float *viewangles );	// game export: the client's usercmd for this frame
void		G_CoopBotGoto_f( void );								// console: bot_goto <x> <y> <z> [radius]
void		G_CoopBotBadLink_f( void );								// console: bot_badlink <from> <to> <count> | none
void		G_CoopBotLook_f( void );								// console: bot_look <x> <y> <z> | off
void		G_CoopBotTap_f( void );									// console: bot_tap <button> [msec]
void		G_CoopBotStop_f( void );								// console: bot_stop
void		G_CoopBotWeapon_f( void );								// console: bot_weapon <n>
void		G_CoopBotLinks_f( void );								// console: bot_links <file>
void		G_CoopBotLink_f( void );								// console: bot_link <from> <to> <kind> <need> <ok> <fail> | none
void		G_CoopBotStraight_f( void );							// console: bot_straight <x> <y> <z> [walk|crouch|drop|jump|gap [seconds] [<runup x> <y> <z>]]
void		G_CoopBotRide_f( void );								// console: bot_ride <entity|targetname> <x> <y> <z>
void		G_CoopBotDump_f( void );								// console: bot_dump <file>						// the entity of the last coop_dropitem, -1: none
// reaching the partner (g_coop_path.cpp): a guide line on the floor to it (cgame draws it), a jump to its side
void		G_CoopPathInit( void );									// G_CoopInitGame
void		G_CoopPathFrame( void );								// G_RunFrame: the route again twice a second while on
int			G_CoopPathPoints( const float ( **pts )[3], int *kind, int *seq );	// cgame: the floor points to draw, 0 none
void		G_CoopFindPartner_f( void );							// console: coop_findpartner (toggle, key H)
void		G_CoopFindPartnerCheck_f( void );						// console: coop_findpartnerCheck [<from> <to> | sample <n> [seed]]
// the level's navigation mesh (g_coop_nav.cpp): built on a thread, kept in coopnav/ in the home path; its view (key N)
typedef struct coopNavMesh_s coopNavMesh_t;
void		G_CoopNavFrame( qboolean need );						// G_CoopPathFrame: a new level's mesh starts (need: in co-op)
coopNavMesh_t *G_CoopNavMesh( int *state );							// the mesh when ready, else NULL
coopNavMesh_t *G_CoopNavMeshWait( void );							// ...waiting for the build (debug commands)
const char	*G_CoopNavStateName( void );
void		G_CoopNavShutdown( void );								// ShutdownGame: the build thread stops
void		G_CoopNavInfo_f( void );								// console: coop_navmeshInfo
qboolean	G_CoopNavViewOn( void );
void		G_CoopNavView_f( void );								// console: coop_navview (toggle, key N)
void		G_CoopToPartner_f( void );								// console: coop_topartner (key J)
