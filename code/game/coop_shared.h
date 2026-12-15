#pragma once
// Types shared by the engine (code/coop) and the JK2 game DLL for coop replication. Both are always
// built together. Include after q_shared.h (entityState_t, playerState_t).
#include <type_traits>
#include <cstddef>

typedef enum {
	COOP_OWNER_NONE		= -1,	// free slot
	COOP_OWNER_LOCAL	= 0,	// each machine runs its own copy, never in snapshots (dropped weapons)
	COOP_OWNER_HOST		= 1,	// same values as coopRole_t
	COOP_OWNER_GUEST	= 2
} coopOwner_t;

#define COOP_MAX_SURFACES	24

// Game state of an entity that the engine does not see in entityState_t / playerState_t but the other
// machine needs to rebuild it. Entity numbers are in the receiver's numbering (the sender swaps 0 <-> 1).
typedef struct coopEntExtra_s {
	int		inuse;
	char	classname[32];
	char	npcType[32];			// NPC_type of entities with a client, "" otherwise
	int		spawnflags;
	int		health, maxHealth;
	int		ownerNum, enemyNum;		// ENTITYNUM_NONE when unset
	int		flags, svFlags, contents;
	int		hasClient;
	int		linked;
	float	mins[3], maxs[3];
	int		areaPortalOpen;			// net count of AdjustAreaPortalState(open) minus (close) since the entity spawned
	int		triggerEnabled;			// !(svFlags & SVF_INACTIVE); applied from M5
	int		buttons;				// clients: usercmd buttons (BUTTON_USE triggers on the other machine)
	int		saberInFlight;			// clients: the thrown saber's place (design 16: sent every frame)
	float	saberOrigin[3], saberAngles[3];
	int		itemTaken;				// weapon items: bit ( 1 << coopOwner_t ) per player who took it (design 19: per player)
	// a mover's loopSound and an EV_BMODEL_SOUND's eventParm are sound handles of the sender's sound system
	// (cg_ents.cpp CG_EntityEffects, cg_event.cpp), numbered in its own registration order: their names
	char	loopSound[MAX_QPATH];
	char	eventSound[MAX_QPATH];
	// missiles, their explosions and temp entities: cgame's events and missile drawing read these game-only
	// fields (cg_event.cpp EV_MISSILE_HIT/MISS normal pos1 and alt_fire, EV_PLAY_EFFECT axis pos3/pos4)
	int		fx;						// 1: the four below are set
	int		altFire;
	float	fxPos1[3], fxPos3[3], fxPos4[3];
	float	beamEnd[3];				// laser trip mines: where the beam ends (game-only pos4, laserTrapThink; CG_General draws it)
	// clients: what the head and eyes turn to (renderInfo, set by scripts and AI; cgame CG_GetLookAngles). A replica
	// had none set, and lookTarget 0 is the player: every NPC stared at the receiver's player (issue #12)
	int		lookTarget;				// an entity (lookMode 0, LM_ENT; ENTITYNUM_NONE: none) or an interest point
	int		lookMode;
	// clients: which parts of the model are hidden (Ghoul2 surface overrides, code/coop/coop_surf.h): Galak's mech
	// shows its armour and hides the man inside at spawn, which the replica never runs (issue #32)
	int		surfCount;
	int		surfaces[COOP_MAX_SURFACES];	// CoopSurf_Pack
} coopEntExtra_t;

static_assert( std::is_trivially_copyable<coopEntExtra_t>::value, "coopEntExtra_t is replicated raw" );
static_assert( sizeof( coopEntExtra_t ) % 4 == 0, "the delta codec works on 32-bit words" );
// the layout is the wire format between a Mac and a Windows build: change these two with the struct, on purpose,
// and bump COOP_PROTOCOL (code/coop/coop_version.h) so builds with the old layout refuse to join
static_assert( sizeof( coopEntExtra_t ) == 468, "coopEntExtra_t changed size: the other platform's build must change with it" );
static_assert( offsetof( coopEntExtra_t, beamEnd ) == 348, "coopEntExtra_t's layout changed: the other platform's build must change with it" );
static_assert( offsetof( coopEntExtra_t, lookTarget ) == 360, "coopEntExtra_t's layout changed: the other platform's build must change with it" );
static_assert( offsetof( coopEntExtra_t, surfCount ) == 368, "coopEntExtra_t's layout changed: the other platform's build must change with it" );
static_assert( std::is_trivially_copyable<entityState_t>::value, "coop replicates entityState_t raw" );
static_assert( sizeof( entityState_t ) % 4 == 0, "the delta codec works on 32-bit words" );
// playerState_t is copied raw too, except saberModel: a pointer into the sender's memory (plan-M3 R1)
static_assert( std::is_trivially_copyable<playerState_t>::value, "coop replicates playerState_t raw" );
static_assert( sizeof( playerState_t ) % 4 == 0, "the delta codec works on 32-bit words" );
