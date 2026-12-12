#include "g_headers.h"
#include "g_local.h"
#include "g_functions.h"
#include "b_local.h"
#include "g_icarus.h"
#include "wp_saber.h"
#include "g_coop.h"
#include "../../code/coop/coop_owner.h"

// NPC authority migration (design 6, 9): an NPC runs (AI and physics) on the machine of the player
// it has as enemy. The host decides (CoopOwner_Decide) for every NPC; the owner gives the NPC away:
//   giver:    G_CoopGiveNpc -> frozen (G_CoopRunsLocally false), still in its snapshots,
//             "npcst" parts + "npcgive" to the partner
//   receiver: "npcgive" -> applies the state, owns it, runs the AI, answers "npctaken"
//   giver:    "npctaken" -> the partner owns it, its snapshots now carry it
// The guest -> host direction starts with the host asking ("npcreq"). An NPC keeps its number (design 9).
// State: the AI-relevant gentity_t fields, gNPC_t and some gclient_t fields with pointers as entity
// numbers (like the savegame code, g_savegame.cpp savefields_gNPC / savefields_gClient), the entity's
// timers; position, animation, health and playerState_t come with the snapshots anyway.

extern qboolean	PM_SaberInAttack( int move );
extern int		WP_SetSaberModel( gclient_t *client, class_t npcClass );
extern void		G_CreateG2AttachedWeaponModel( gentity_t *ent, const char *weaponModel );
extern void		Q3_RemoveEnt( gentity_t *victim );

#define COOP_NPC_PART_BYTES		480			// hex encoded in one reliable command (<= COOP_MAX_WIRE_CMD_LEN)
#define COOP_NPC_DECIDE_MS		200
#define COOP_MIG_NONE			0
#define COOP_MIG_GIVING			1
#define COOP_NPC_STATE_VERSION	2			// npcgive: bump with any change to coopNpcState_t (2: ent.flags)

typedef struct {
	int		thinkFunc, painFunc, dieFunc, touchFunc, useFunc;
	int		nextthink;
	int		enemy, lastEnemy;
	int		painDebounceTime, attackDebounceTime;
	int		takedamage;
	int		clipmask, mass;			// physics: a replica has neither until it runs here
	int		flags;					// FL_NOTARGET & co.: a host script's set on a replica is in no snapshot of the owner
} coopNpcEnt_t;

typedef struct {
	int		playerTeam, enemyTeam;
	int		leader, teamLeader, follower, numFollowers, formationGoal, nextFormGoal;
	int		npcClass;
	float	hiddenDist, hiddenDir[3];
	int		fireDelay;
	float	pushVec[3];
	int		pushVecTime, poisonDamage, poisonTime;
	int		standheight, crouchheight;
} coopNpcClient_t;

// the wire format of the NPC state between the two games: bump COOP_PROTOCOL (code/coop/coop_version.h) with any change
typedef struct {
	coopNpcEnt_t	ent;
	coopNpcClient_t	cl;
	gNPC_t			npc;		// pointers hold entity numbers (intptr_t), group an index into level.groups
} coopNpcState_t;

static_assert( std::is_trivially_copyable<gNPC_t>::value, "gNPC_t is migrated raw" );
// the state is sent raw: no padding the two builds could fill differently (COOP_NPC_STATE_VERSION tells builds apart)
// (version 1 had 13 ints here and 4 bytes of padding before npc, where flags went: same size, so only the version tells)
static_assert( sizeof( coopNpcEnt_t ) == 14 * sizeof( int ), "coopNpcEnt_t: ints only, bump COOP_NPC_STATE_VERSION" );
static_assert( sizeof( coopNpcClient_t ) == 22 * sizeof( int ), "coopNpcClient_t: 4-byte fields only, bump COOP_NPC_STATE_VERSION" );
static_assert( offsetof( coopNpcState_t, cl ) == sizeof( coopNpcEnt_t ), "no padding before cl" );
static_assert( offsetof( coopNpcState_t, npc ) == sizeof( coopNpcEnt_t ) + sizeof( coopNpcClient_t ), "no padding before npc" );
static_assert( sizeof( coopNpcState_t ) == offsetof( coopNpcState_t, npc ) + sizeof( gNPC_t ), "no padding at the end" );

static byte		g_coopMig[MAX_GENTITIES];
static int		g_coopMigTime[MAX_GENTITIES];
static int		g_coopNextDecide;
static qboolean	g_coopPullAll;
static qboolean	g_coopHadPartner;
// NPC state version (COOP_NPC_STATE_VERSION): the guest says its version ("npcver") when it sees the host; the host
// gives no NPC before a matching one. A guest that does not say it (a build before this) or says another one gets
// none at all (g_coopNoMigration, till it leaves): gives back it cannot read would leave NPCs stuck on it.
#define COOP_NPC_VERSION_WAIT_MS	10000		// host, real time: asked every 2 s this long, then every 10 s
#define COOP_NPC_VERSION_WARN_MS	30000		// host, real time: no "npcver" this long: a build without it, say so
static int		g_coopPeerVersion;		// host: the guest's, 0 not known yet
static int		g_coopPeerSince;		// host: the guest in our world since, 0 not
static int		g_coopPeerAsked;		// host: last "npcverreq"
static qboolean	g_coopNoMigration;		// host: the guest said another state version (till a matching one)
static qboolean	g_coopVersionWarned;	// the mismatch was told this level
static qboolean	g_coopVersionSent;		// guest: "npcver" sent to this host

// host: a death the host's own code gave an NPC the guest runs (a script's kill, npc kill), done on the
// NPC's return (G_CoopNpcDeathToOwner)
typedef struct {
	qboolean	pending;
	qboolean	kill;			// a death (G_CoopNpcDeathToOwner)
	qboolean	remove;			// a script removes it (G_CoopNpcRemoveAtOwner), after the death if there is one too
	int			inflictor, attacker, damage, mod, dflags, hitLoc;	// local entity numbers, -1 none
} coopNpcDeath_t;
static coopNpcDeath_t	g_coopDeath[MAX_GENTITIES];
static byte		g_coopRepair[MAX_GENTITIES];	// no goal entity or blade (G_CoopNpcNoteRepair); cleared when G_CoopNpcRepair is done
static qboolean	g_coopRepairAny;
static int		g_coopRefusedTime[MAX_GENTITIES];	// the partner answered npctaken 0 (no free entity there, or no state it can read)
// host: what a script set on an NPC the guest runs (G_CoopNpcScriptSet). The guest's state overwrites the replica's
// fields when it comes back (G_CoopNpcUnpack), its snapshots the flags: put back on arrival (doom_comm's
// bust_the_droid makes the droid the guest drives TEAM_PLAYER and targetable, and that pulls it home: scripted).
static byte		g_coopScriptSets[MAX_GENTITIES];
static int		g_coopScriptTeam[MAX_GENTITIES], g_coopScriptEnemyTeam[MAX_GENTITIES];
static qboolean	g_coopScriptNoTarget[MAX_GENTITIES];
#define COOP_NPC_REFUSED_RETRY_MS	5000

// receiving
static byte		g_coopRxState[sizeof( coopNpcState_t )];
static int		g_coopRxNum = -1, g_coopRxLen;

void G_CoopNpcInit( void ) {
	memset( g_coopMig, 0, sizeof( g_coopMig ) );
	memset( g_coopMigTime, 0, sizeof( g_coopMigTime ) );
	g_coopNextDecide = 0;
	g_coopPullAll = qfalse;
	g_coopHadPartner = qfalse;
	g_coopPeerVersion = g_coopPeerSince = g_coopPeerAsked = 0;
	g_coopNoMigration = qfalse;
	g_coopVersionSent = qfalse;
	g_coopVersionWarned = qfalse;
	g_coopRxNum = -1;
	g_coopRxLen = 0;
	memset( g_coopRepair, 0, sizeof( g_coopRepair ) );
	g_coopRepairAny = qfalse;
	memset( g_coopDeath, 0, sizeof( g_coopDeath ) );
	memset( g_coopRefusedTime, 0, sizeof( g_coopRefusedTime ) );
	memset( g_coopScriptSets, 0, sizeof( g_coopScriptSets ) );
}

// G_CoopEntityInit: a new entity in the slot inherits no kill or repair of the one before
void G_CoopNpcSlotInit( int n ) {
	g_coopDeath[n].pending = g_coopDeath[n].kill = g_coopDeath[n].remove = qfalse;
	g_coopRepair[n] = 0;
	g_coopRefusedTime[n] = 0;
	g_coopScriptSets[n] = 0;
}

// Q3_Set (host): a script set the team, enemy team or notarget of an NPC the guest runs (or is on its way to it)
void G_CoopNpcScriptSet( const gentity_t *ent, int what ) {
	const int n = (int)( ent - g_entities );
	if ( g_coopMode != COOP_MODE_HOST || n < MAX_CLIENTS || !ent->NPC || !ent->client ) {
		return;
	}
	if ( G_CoopOwnsEnt( ent ) && g_coopMig[n] == COOP_MIG_NONE ) {
		g_coopScriptSets[n] = 0;	// it runs here: the set is in its own state, an older record is stale
		return;
	}
	if ( what == COOP_SET_TEAM ) {
		g_coopScriptTeam[n] = ent->client->playerTeam;
	} else if ( what == COOP_SET_ENEMYTEAM ) {
		g_coopScriptEnemyTeam[n] = ent->client->enemyTeam;
	} else if ( what == COOP_SET_NOTARGET ) {
		g_coopScriptNoTarget[n] = (qboolean)( ( ent->flags & FL_NOTARGET ) != 0 );
	} else {
		return;
	}
	g_coopScriptSets[n] |= what;
}

// the NPC is back on the host: what the host's scripts set while the guest ran it wins over the guest's state
static void G_CoopNpcScriptSetsBack( gentity_t *ent ) {
	const int n = ent->s.number;
	if ( !g_coopScriptSets[n] ) {
		return;
	}
	if ( g_coopScriptSets[n] & COOP_SET_TEAM ) {
		ent->client->playerTeam = (team_t)g_coopScriptTeam[n];
	}
	if ( g_coopScriptSets[n] & COOP_SET_ENEMYTEAM ) {
		ent->client->enemyTeam = (team_t)g_coopScriptEnemyTeam[n];
	}
	if ( g_coopScriptSets[n] & COOP_SET_NOTARGET ) {
		ent->flags = g_coopScriptNoTarget[n] ? ( ent->flags | FL_NOTARGET ) : ( ent->flags & ~FL_NOTARGET );
	}
	gi.Printf( "COOP: npc %d (%s) back with what our scripts set meanwhile (team %d, enemy team %d, notarget %d)\n", n,
		ent->NPC_type, ent->client->playerTeam, ent->client->enemyTeam, ( ent->flags & FL_NOTARGET ) ? 1 : 0 );
	g_coopScriptSets[n] = 0;
}

// an NPC without its goal entity or blade: G_CoopNpcRepair makes them when an entity frees
static void G_CoopNpcNoteRepair( const gentity_t *ent ) {
	g_coopRepair[ent->s.number] = 1;
	g_coopRepairAny = qtrue;
}

// an NPC we run that has no goal entity does not think: the AI uses tempGoal without a NULL check
// (AI_Stormtrooper, NPC_behavior, NPC_combat). G_CoopRunsLocally; G_CoopNpcRepair lets it go.
qboolean G_CoopNpcHeld( const gentity_t *ent ) {
	const int n = (int)( ent - g_entities );
	return (qboolean)( g_coopRepair[n] && ent->NPC && ent->client && ent->health > 0 && g_coopMode != COOP_MODE_SOLO
		&& !( ent->NPC->tempGoal && ent->NPC->tempGoal->inuse && ent->NPC->tempGoal->owner == ent ) );
}

qboolean G_CoopNpcGiving( const gentity_t *ent ) {
	return (qboolean)( g_coopMig[ent - g_entities] == COOP_MIG_GIVING );
}

static int G_CoopEntNumOf( const gentity_t *ent ) {
	return ( ent && ent->inuse ) ? G_CoopWireNum( ent->s.number ) : -1;
}

static gentity_t *G_CoopEntFromNum( intptr_t n ) {
	return ( n >= 0 && n < ENTITYNUM_WORLD && g_entities[n].inuse ) ? &g_entities[n] : NULL;
}

// ---------------------------------------------------------------- saber

// The NPC's saber entity (the blade WP_SaberUpdate moves and links to block shots) belongs to the machine
// that runs the NPC, like tempGoal: it is SVF_NOCLIENT, so the partner has no copy, and ps.saberEntityNum
// from the partner's snapshots names the partner's slot, here a free one or another entity (a ref_tag).
// WP_SaberUpdate would turn that into a blade without an owner, and a shot into it crashes G_MissileImpact.
static gentity_t *G_CoopOwnSaber( gentity_t *ent ) {
	const int n = ent->client ? ent->client->ps.saberEntityNum : 0;
	gentity_t *saber = ( n > 0 && n < ENTITYNUM_WORLD ) ? &g_entities[n] : NULL;
	// s.weapon: the NPC's tempGoal has it as owner too
	return ( saber && saber->inuse && saber->owner == ent && saber->s.weapon == WP_SABER && G_CoopOwnsEnt( saber ) ) ? saber : NULL;
}

// a saber of our own in the hand, made as WP_SaberInitBladeData makes it
static void G_CoopNpcMakeSaber( gentity_t *ent ) {
	gclient_t *cl = ent->client;
	if ( !G_CoopFreeSlots( 1 ) ) {
		// WP_SaberUpdate returns on ENTITYNUM_NONE (>= ENTITYNUM_WORLD); not in flight, so WP_SaberDamageTrace does not
		// drop or return a blade in that slot either
		cl->ps.saberEntityNum = ENTITYNUM_NONE;
		cl->ps.saberInFlight = qfalse;
		if ( !g_coopRepair[ent->s.number] ) {
			gi.Printf( "COOP: npc %d (%s) has no saber entity yet, no free entity\n", ent->s.number, ent->NPC_type );
		}
		G_CoopNpcNoteRepair( ent );		// G_CoopNpcRepair tries again
		return;
	}
	gentity_t *saber = G_Spawn();
	saber->classname = "lightsaber";
	saber->s.eType = ET_GENERAL;
	saber->svFlags = SVF_USE_CURRENT_ORIGIN | SVF_NOCLIENT;
	saber->s.weapon = WP_SABER;
	saber->owner = ent;
	saber->s.otherEntityNum = ent->s.number;
	saber->clipmask = MASK_SOLID | CONTENTS_LIGHTSABER;
	saber->contents = CONTENTS_LIGHTSABER;
	VectorSet( saber->mins, -3.0f, -3.0f, -3.0f );
	VectorSet( saber->maxs, 3.0f, 3.0f, 3.0f );
	saber->mass = 10;
	saber->s.eFlags |= EF_NODRAW;
	saber->s.modelindex = WP_SetSaberModel( cl, cl->NPC_class );
	gi.G2API_InitGhoul2Model( saber->ghoul2, cl->ps.saberModel, saber->s.modelindex, NULL_HANDLE, NULL_HANDLE, 0, 0 );
	gi.G2API_AddBolt( &saber->ghoul2[0], "*flash" );
	cl->ps.saberEntityNum = saber->s.number;
	cl->ps.saberInFlight = qfalse;		// a thrown saber stayed with the giver
	cl->ps.saberEntityDist = 0;
	cl->ps.saberEntityState = SES_LEAVING;
	if ( ent->weaponModel < 0 && cl->ps.weapon == WP_SABER ) {
		// a throw (WP_SaberLaunch) took the hilt off the hand and only the catch puts it back
		G_CreateG2AttachedWeaponModel( ent, cl->ps.saberModel );
	}
}

// receiver: the partner's ps.saberEntityNum names the partner's slot; ours is made here
static qboolean G_CoopNpcWantsSaber( gentity_t *ent ) {
	gclient_t *cl = ent->client;
	const int n = cl ? cl->ps.saberEntityNum : 0;
	if ( !cl || ent->health <= 0 || G_CoopOwnSaber( ent ) ) {
		return qfalse;	// dead (player_die, dismemberment, WP_SaberUpdate set ENTITYNUM_NONE), or ours already
	}
	// a blade number (WP_SaberUpdate skips the others), or a saber in the hand whose blade a takeover or a full
	// map took (G_CoopNpcLocalLost, G_CoopNpcMakeSaber)
	return (qboolean)( ( n > 0 && n < ENTITYNUM_WORLD ) || ( n == ENTITYNUM_NONE && cl->ps.weapon == WP_SABER ) );
}

static void G_CoopNpcTakeSaber( gentity_t *ent ) {
	gclient_t *cl = ent->client;
	if ( cl && ent->health <= 0 && g_coopMode != COOP_MODE_SOLO && !G_CoopOwnSaber( ent ) ) {
		// dead: no blade made, and a number from the partner names its slot, here an unrelated entity that
		// player_die and NPC_RemoveBody would free
		cl->ps.saberEntityNum = ENTITYNUM_NONE;
		return;
	}
	if ( G_CoopNpcWantsSaber( ent ) ) {
		G_CoopNpcMakeSaber( ent );
	}
}

// ---------------------------------------------------------------- goal entity

// the per-NPC goal entity of this machine (NPC_SetMoveGoal moves it), made as NPC_Spawn_Go makes it
static gentity_t *G_CoopNpcNewGoal( gentity_t *ent ) {
	if ( !G_CoopFreeSlots( 1 ) ) {		// G_Spawn would stop the game
		if ( !g_coopRepair[ent->s.number] ) {
			gi.Printf( "COOP: npc %d (%s) has no goal entity yet, no free entity\n", ent->s.number, ent->NPC_type );
		}
		G_CoopNpcNoteRepair( ent );		// held (G_CoopNpcHeld) until G_CoopNpcRepair makes one
		return NULL;
	}
	gentity_t *goal = G_Spawn();
	goal->classname = "NPC_goal";
	goal->owner = ent;
	goal->svFlags |= SVF_NOCLIENT;
	return goal;
}

// ent->NPC->tempGoal, when it is this machine's goal entity of ent and still there
static gentity_t *G_CoopNpcOwnGoal( gentity_t *ent ) {
	gentity_t *goal = ent->NPC ? ent->NPC->tempGoal : NULL;
	// (never sent, SVF_NOCLIENT: no partner entity in the slot is an NPC_goal)
	return ( goal && goal != ent && goal->inuse && goal->owner == ent && goal->classname
		&& !Q_stricmp( goal->classname, "NPC_goal" ) ) ? goal : NULL;
}

// a replica NPC dies or is freed here (G_Coop_ApplyEntity, G_Coop_FreeEntity, a mismatch): its goal entity goes.
// SP frees the goal in the death code (and Q3_Remove), but an NPC this machine ran and handed back keeps the
// goal it made (G_CoopNpcUnpack) while it is a replica, and a replica never runs the death code here: the
// owner's death frees only the owner's goal. One goal stayed for good per NPC this machine ever ran.
void G_CoopNpcFreed( gentity_t *ent ) {
	if ( g_coopMode == COOP_MODE_SOLO || !ent->NPC ) {
		return;
	}
	gentity_t *goal = G_CoopNpcOwnGoal( ent );
	ent->NPC->tempGoal = NULL;
	if ( goal ) {
		gNPC_t *n = ent->NPC;
		gentity_t **goals[] = { &n->goalEntity, &n->lastGoalEntity, &n->eventualGoal };
		for ( size_t i = 0; i < ARRAY_LEN( goals ); i++ ) {
			if ( *goals[i] == goal ) {
				*goals[i] = NULL;
			}
		}
		G_FreeEntity( goal );
	}
}

// an NPC this machine runs needs its goal entity: the AI uses tempGoal without a NULL check
// (AI_Stormtrooper, NPC_behavior, NPC_combat). qfalse: none and no free entity for one.
static qboolean G_CoopNpcEnsureGoal( gentity_t *ent ) {
	if ( G_CoopNpcOwnGoal( ent ) ) {
		return qtrue;
	}
	ent->NPC->tempGoal = G_CoopNpcNewGoal( ent );
	if ( ent->NPC->tempGoal ) {
		gi.Printf( "COOP: npc %d (%s) has a new goal entity %d\n", ent->s.number, ent->NPC_type, ent->NPC->tempGoal->s.number );
	}
	return (qboolean)( ent->NPC->tempGoal != NULL );
}

// guest, G_Coop_ApplyEntity: a host entity takes the slot of one of our own (the map is nearly full, coop_entnum.h).
// An NPC_goal there is an NPC's tempGoal: NPC_SetMoveGoal would write the NPC's moves into the host's entity, and
// G_CoopNpcUnpack would take it as the NPC's goal again. Every NPC lets go of the lost entity; the ones we run get
// a new goal (and saber) from G_CoopNpcRepair once the host's entity is in the slot.

void G_CoopNpcLocalLost( const gentity_t *lost ) {
	const int lostNum = (int)( lost - g_entities );
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->NPC || !ent->client || ent == lost ) {
			continue;
		}
		gNPC_t *n = ent->NPC;
		gentity_t **ptrs[] = { &n->tempGoal, &n->goalEntity, &n->lastGoalEntity, &n->eventualGoal, &n->captureGoal,
			&n->coverTarg, &n->defendEnt, &n->greetEnt, &n->watchTarget, &n->touchedByPlayer, &n->aimingBeam, &n->eventOwner };
		qboolean hit = qfalse;
		for ( size_t k = 0; k < ARRAY_LEN( ptrs ); k++ ) {
			if ( *ptrs[k] == lost ) {
				*ptrs[k] = NULL;
				hit = qtrue;
			}
		}
		if ( n->tempGoal && n->tempGoal->enemy == lost ) {
			n->tempGoal->enemy = NULL;	// NPC_SetMoveGoal's target entity (read by NPC_combat, AI_Stormtrooper)
		}
		if ( ent->client->ps.saberEntityNum == lostNum && lost->owner == ent ) {
			// its blade: WP_SaberUpdate and G_MissileImpact would use the host's entity in the slot
			ent->client->ps.saberEntityNum = ENTITYNUM_NONE;
			ent->client->ps.saberInFlight = qfalse;
			hit = qtrue;
		}
		if ( hit ) {
			gi.Printf( "COOP: npc %d (%s) lets go of entity %d (%s)\n", i, ent->NPC_type, lostNum, lost->classname );
			G_CoopNpcNoteRepair( ent );
		}
	}
}

// after G_CoopNpcLocalLost, the host's entity in the slot: a living NPC we run gets a goal and saber of its own
// (one we do not run gets its goal from G_CoopNpcUnpack when it comes to us)
// No free entity: the NPC stays noted and goes back to the host, which has its own goal and saber, until one frees.
void G_CoopNpcRepair( void ) {
	if ( !g_coopRepairAny ) {
		return;
	}
	g_coopRepairAny = qfalse;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		if ( !g_coopRepair[i] ) {
			continue;
		}
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->NPC || !ent->client || !G_CoopOwnsEnt( ent ) || ent->health <= 0 || g_coopMig[i] != COOP_MIG_NONE ) {
			// gone, a replica (G_CoopNpcUnpack makes its goal when it comes back), dead, or being handed over
			g_coopRepair[i] = ( ent->inuse && ent->NPC && g_coopMig[i] != COOP_MIG_NONE ) ? 1 : 0;
			g_coopRepairAny = (qboolean)( g_coopRepairAny || g_coopRepair[i] );
			continue;
		}
		const qboolean goal = G_CoopNpcEnsureGoal( ent );
		G_CoopNpcTakeSaber( ent );
		if ( goal && !G_CoopNpcWantsSaber( ent ) ) {
			g_coopRepair[i] = 0;
			continue;
		}
		g_coopRepairAny = qtrue;
		if ( g_coopMode == COOP_MODE_GUEST && G_CoopPartnerInWorld()
			&& ( !g_coopRefusedTime[i] || level.time - g_coopRefusedTime[i] >= COOP_NPC_REFUSED_RETRY_MS ) ) {
			gi.Printf( "COOP: npc %d (%s) goes back to the host until an entity frees\n", i, ent->NPC_type );
			G_CoopGiveNpc( ent );		// (the host full too: npctaken 0, again after COOP_NPC_REFUSED_RETRY_MS)
		}
	}
}

// Q3_RemoveEnt: in coop the slot ps.saberEntityNum names holds owner's blade only if it is owner's (a replica's
// number is the partner's slot, here an unrelated entity)
qboolean G_CoopMayFreeSaber( const gentity_t *owner, int saberNum ) {
	return (qboolean)( g_coopMode == COOP_MODE_SOLO || g_entities[saberNum].owner == owner );
}

// a loaded save: a guest-run NPC was saved with the guest's slot as its saber (G_CoopSaveEnt)
void G_CoopNpcLoadedSabers( void ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;		// SP's own save has the NPCs' blades (G_CoopNpcWantsSaber would make one for a dead saber user)
	}
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->NPC && ent->client && G_CoopOwnsEnt( ent ) ) {
			G_CoopNpcTakeSaber( ent );
		}
	}
}

// giver: the NPC is the partner's now; our blade would stay behind as an invisible blocker, and once the
// replica is freed its owner pointer would name another entity
static void G_CoopNpcDropSaber( gentity_t *ent ) {
	gentity_t *saber = G_CoopOwnSaber( ent );
	if ( saber ) {
		G_FreeEntity( saber );
	}
}

// ---------------------------------------------------------------- state

static void G_CoopNpcPack( gentity_t *ent, coopNpcState_t *st ) {
	memset( st, 0, sizeof( *st ) );
	st->ent.thinkFunc = ent->e_ThinkFunc;
	st->ent.painFunc = ent->e_PainFunc;
	st->ent.dieFunc = ent->e_DieFunc;
	st->ent.touchFunc = ent->e_TouchFunc;
	st->ent.useFunc = ent->e_UseFunc;
	st->ent.nextthink = ent->nextthink;
	st->ent.enemy = G_CoopEntNumOf( ent->enemy );
	st->ent.lastEnemy = G_CoopEntNumOf( ent->lastEnemy );
	st->ent.painDebounceTime = ent->painDebounceTime;
	st->ent.attackDebounceTime = ent->attackDebounceTime;
	st->ent.takedamage = ent->takedamage;
	st->ent.clipmask = ent->clipmask;
	st->ent.mass = ent->mass;
	st->ent.flags = ent->flags;
	gclient_t *cl = ent->client;
	st->cl.playerTeam = cl->playerTeam;
	st->cl.enemyTeam = cl->enemyTeam;
	st->cl.leader = G_CoopEntNumOf( cl->leader );
	st->cl.teamLeader = G_CoopEntNumOf( cl->team_leader );
	st->cl.follower = G_CoopEntNumOf( cl->follower );
	st->cl.numFollowers = cl->numFollowers;
	st->cl.formationGoal = G_CoopEntNumOf( cl->formationGoal );
	st->cl.nextFormGoal = cl->nextFormGoal;
	st->cl.npcClass = cl->NPC_class;
	st->cl.hiddenDist = cl->hiddenDist;
	VectorCopy( cl->hiddenDir, st->cl.hiddenDir );
	st->cl.fireDelay = cl->fireDelay;
	VectorCopy( cl->pushVec, st->cl.pushVec );
	st->cl.pushVecTime = cl->pushVecTime;
	st->cl.poisonDamage = cl->poisonDamage;
	st->cl.poisonTime = cl->poisonTime;
	st->cl.standheight = cl->standheight;
	st->cl.crouchheight = cl->crouchheight;
	memcpy( &st->npc, ent->NPC, sizeof( gNPC_t ) );
	gNPC_t *n = &st->npc;
	gentity_t **ptrs[] = { &n->touchedByPlayer, &n->aimingBeam, &n->eventOwner, &n->coverTarg, &n->tempGoal, &n->goalEntity,
		&n->lastGoalEntity, &n->eventualGoal, &n->captureGoal, &n->defendEnt, &n->greetEnt, &n->watchTarget };
	for ( size_t i = 0; i < ARRAY_LEN( ptrs ); i++ ) {
		const intptr_t num = G_CoopEntNumOf( *ptrs[i] );
		memcpy( ptrs[i], &num, sizeof( num ) );
	}
	const intptr_t group = -1;	// AI groups are per machine: the receiver regroups
	memcpy( &n->group, &group, sizeof( group ) );
}

static gentity_t *G_CoopNpcPtr( gentity_t *const *field ) {
	intptr_t num;
	memcpy( &num, field, sizeof( num ) );
	return G_CoopEntFromNum( num );
}

static void G_CoopNpcUnpack( gentity_t *ent, const coopNpcState_t *st ) {
	ent->e_ThinkFunc = (thinkFunc_t)st->ent.thinkFunc;
	ent->e_PainFunc = (painFunc_t)st->ent.painFunc;
	ent->e_DieFunc = (dieFunc_t)st->ent.dieFunc;
	ent->e_TouchFunc = (touchFunc_t)st->ent.touchFunc;
	ent->e_UseFunc = (useFunc_t)st->ent.useFunc;
	ent->nextthink = st->ent.nextthink > level.time ? st->ent.nextthink : level.time + FRAMETIME;
	ent->enemy = G_CoopEntFromNum( st->ent.enemy );
	ent->lastEnemy = G_CoopEntFromNum( st->ent.lastEnemy );
	ent->painDebounceTime = st->ent.painDebounceTime;
	ent->attackDebounceTime = st->ent.attackDebounceTime;
	ent->takedamage = (qboolean)st->ent.takedamage;
	ent->clipmask = st->ent.clipmask ? st->ent.clipmask : MASK_NPCSOLID;
	ent->mass = st->ent.mass;
	ent->flags = st->ent.flags;
	gclient_t *cl = ent->client;
	cl->playerTeam = (team_t)st->cl.playerTeam;
	cl->enemyTeam = (team_t)st->cl.enemyTeam;
	cl->leader = G_CoopEntFromNum( st->cl.leader );
	cl->team_leader = G_CoopEntFromNum( st->cl.teamLeader );
	cl->follower = G_CoopEntFromNum( st->cl.follower );
	cl->numFollowers = st->cl.numFollowers;
	cl->formationGoal = G_CoopEntFromNum( st->cl.formationGoal );
	cl->nextFormGoal = st->cl.nextFormGoal;
	cl->NPC_class = (class_t)st->cl.npcClass;
	cl->hiddenDist = st->cl.hiddenDist;
	VectorCopy( st->cl.hiddenDir, cl->hiddenDir );
	cl->fireDelay = st->cl.fireDelay;
	VectorCopy( st->cl.pushVec, cl->pushVec );
	cl->pushVecTime = st->cl.pushVecTime;
	cl->poisonDamage = st->cl.poisonDamage;
	cl->poisonTime = st->cl.poisonTime;
	cl->standheight = st->cl.standheight ? st->cl.standheight : DEFAULT_MAXS_2;
	cl->crouchheight = st->cl.crouchheight ? st->cl.crouchheight : CROUCH_MAXS_2;

	gentity_t *ownGoal = G_CoopNpcOwnGoal( ent );	// a per-NPC helper entity on each machine, never replicated
	memcpy( ent->NPC, &st->npc, sizeof( gNPC_t ) );
	gNPC_t *n = ent->NPC;
	gentity_t **ptrs[] = { &n->touchedByPlayer, &n->aimingBeam, &n->eventOwner, &n->coverTarg, &n->tempGoal, &n->goalEntity,
		&n->lastGoalEntity, &n->eventualGoal, &n->captureGoal, &n->defendEnt, &n->greetEnt, &n->watchTarget };
	gentity_t *const senderGoal = G_CoopNpcPtr( &n->tempGoal );
	for ( size_t i = 0; i < ARRAY_LEN( ptrs ); i++ ) {
		*ptrs[i] = G_CoopNpcPtr( ptrs[i] );
	}
	n->group = NULL;
	if ( !ownGoal ) {
		ownGoal = G_CoopNpcNewGoal( ent );
	}
	n->tempGoal = ownGoal;
	if ( senderGoal ) {
		// the sender's goal entity is not ours: the goals that pointed at it point at our own one
		gentity_t **goals[] = { &n->goalEntity, &n->lastGoalEntity, &n->eventualGoal };
		for ( size_t i = 0; i < ARRAY_LEN( goals ); i++ ) {
			if ( *goals[i] == senderGoal ) {
				*goals[i] = ownGoal;
			}
		}
	}
	ent->client->ps.eFlags |= EF_NPC;
	ent->svFlags |= SVF_NPC;
	G_CoopNpcTakeSaber( ent );
}

// host, an NPC comes home without the guest's state (reclaim, G_CoopNpcKeep): one the guest ran keeps the replica's
// fields, whose flags each guest snapshot overwrote (G_CoopApplyEntityExtra): what our scripts set goes back on. One we
// were still giving has it all in its own state already.
static void G_CoopNpcSetsOnReclaim( gentity_t *ent ) {
	if ( ent->NPC && ent->client && G_CoopOwner( ent ) == COOP_MODE_GUEST ) {
		G_CoopNpcScriptSetsBack( ent );
	}
	g_coopScriptSets[ent->s.number] = 0;
}

// a partner whose NPC state we cannot read (or who cannot read ours): no NPC goes over, both are told once a level
static void G_CoopNpcVersionMismatch( int version ) {
	if ( g_coopMode == COOP_MODE_HOST ) {
		g_coopNoMigration = qtrue;	// until a matching "npcver" (G_CoopCmd_NpcVersion)
	}
	if ( g_coopVersionWarned ) {
		return;
	}
	g_coopVersionWarned = qtrue;
	gi.Printf( "COOP: the %s's NPC state is version %d, ours %d: no NPC goes over (update both games)\n",
		g_coopMode == COOP_MODE_HOST ? "guest" : "host", version, COOP_NPC_STATE_VERSION );
	if ( g_coopMode == COOP_MODE_HOST ) {
		gi.SendServerCommand( 0, "cp \"Ruzne verze hry: aktualizujte obe hry\"" );	// the engine shows it on both machines
	} else {
		G_CoopCenterPrint( "Ruzne verze hry: aktualizujte obe hry" );	// an older host does not say it
	}
}

qboolean G_CoopNpcMigrationAllowed( void ) {
	return (qboolean)( g_coopMode != COOP_MODE_HOST || ( !g_coopNoMigration && g_coopPeerVersion == COOP_NPC_STATE_VERSION ) );
}

static void G_CoopCmd_NpcVersion( void ) {		// host
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	const int version = atoi( gi.argv( 2 ) );
	if ( version == g_coopPeerVersion && ( version != COOP_NPC_STATE_VERSION || !g_coopNoMigration ) ) {
		return;
	}
	g_coopPeerVersion = version;
	if ( version != COOP_NPC_STATE_VERSION ) {
		G_CoopNpcVersionMismatch( version );
	} else {
		g_coopNoMigration = qfalse;
		gi.Printf( "COOP: the guest's NPC state is version %d too: NPCs may go to the guest\n", version );
	}
}

// real time (gi.Milliseconds): a timescale (the bots' sim mode) speeds up level.time
static void G_CoopNpcVersionFrame( void ) {
	const qboolean partner = G_CoopPartnerInWorld();
	if ( g_coopMode == COOP_MODE_GUEST ) {
		if ( !partner ) {
			g_coopVersionSent = qfalse;
		} else if ( !g_coopVersionSent ) {
			g_coopVersionSent = G_CoopSendChecked( va( "npcver %d", COOP_NPC_STATE_VERSION ) );	// dropped: next frame
		}
		return;
	}
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	if ( !partner ) {	// a new guest (another build, perhaps) says its version again
		g_coopPeerVersion = g_coopPeerSince = g_coopPeerAsked = 0;
		g_coopNoMigration = qfalse;
		return;
	}
	const int now = gi.Milliseconds();
	if ( !g_coopPeerSince ) {
		g_coopPeerSince = now;
	}
	if ( g_coopPeerVersion ) {
		return;
	}
	// no answer yet: no NPC goes over (G_CoopNpcMigrationAllowed); ask, slower after a while (an older guest never says it)
	const int waited = now - g_coopPeerSince;
	if ( !g_coopPeerAsked || now - g_coopPeerAsked >= ( waited < COOP_NPC_VERSION_WAIT_MS ? 2000 : 10000 ) ) {
		g_coopPeerAsked = now;
		G_CoopSend( "npcverreq" );
	}
	if ( waited > COOP_NPC_VERSION_WARN_MS && !g_coopVersionWarned ) {
		G_CoopNpcVersionMismatch( 0 );		// told once; no latch, a late "npcver" lets NPCs go over
		g_coopNoMigration = qfalse;
	}
}

// ---------------------------------------------------------------- protocol

static void G_CoopSendHex( int num, const byte *data, int len ) {
	static const char hex[] = "0123456789abcdef";
	char text[COOP_NPC_PART_BYTES * 2 + 1];
	for ( int part = 0, off = 0; off < len; part++, off += COOP_NPC_PART_BYTES ) {
		const int n = len - off < COOP_NPC_PART_BYTES ? len - off : COOP_NPC_PART_BYTES;
		for ( int i = 0; i < n; i++ ) {
			text[i * 2] = hex[data[off + i] >> 4];
			text[i * 2 + 1] = hex[data[off + i] & 15];
		}
		text[n * 2] = 0;
		G_CoopSend( "npcst %d %d %s", G_CoopWireNum( num ), off, text );
	}
}

// the owner hands an NPC to the partner; it stays frozen here until "npctaken". dying: it comes to die
// ("npcdie" follows), so a full partner takes it all the same (it needs no goal or blade).
static void G_CoopGiveNpcAs( gentity_t *ent, qboolean dying ) {
	const int num = ent->s.number;
	if ( !G_CoopPartnerInWorld() || !G_CoopOwnsEnt( ent ) || g_coopMig[num] != COOP_MIG_NONE || !ent->NPC || !ent->client ) {
		return;
	}
	if ( !G_CoopNpcMigrationAllowed() ) {
		return;		// the guest could not give it back (G_CoopNpcVersionFrame)
	}
	static coopNpcState_t st;
	G_CoopNpcPack( ent, &st );
	G_CoopSendHex( num, (const byte *)&st, sizeof( st ) );
	char timers[900];
	TIMER_Export( num, timers, sizeof( timers ) );
	G_CoopSend( "npcgive %d %d \"%s\" %d %d", G_CoopWireNum( num ), (int)sizeof( st ), timers, dying ? 1 : 0,
		COOP_NPC_STATE_VERSION );
	g_coopMig[num] = COOP_MIG_GIVING;
	g_coopMigTime[num] = level.time;
}

void G_CoopGiveNpc( gentity_t *ent ) {
	G_CoopGiveNpcAs( ent, qfalse );
}

static void G_CoopCmd_NpcState( void ) {
	const int num = atoi( gi.argv( 2 ) );
	const int off = atoi( gi.argv( 3 ) );
	const char *text = gi.argv( 4 );
	if ( off == 0 ) {
		g_coopRxNum = num;
		g_coopRxLen = 0;
	}
	if ( num != g_coopRxNum || off != g_coopRxLen ) {
		g_coopRxNum = -1;	// out of order: cannot happen on the reliable channel, drop the transfer
		return;
	}
	for ( int i = 0; text[i] && text[i + 1] && g_coopRxLen < (int)sizeof( g_coopRxState ); i += 2 ) {
		const char hi = text[i], lo = text[i + 1];
		const int h = hi <= '9' ? hi - '0' : hi - 'a' + 10;
		const int l = lo <= '9' ? lo - '0' : lo - 'a' + 10;
		g_coopRxState[g_coopRxLen++] = (byte)( ( h << 4 ) | l );
	}
}

static void G_CoopCmd_NpcGive( void ) {
	const int num = atoi( gi.argv( 2 ) );
	const int len = atoi( gi.argv( 3 ) );
	gentity_t *ent = G_CoopEntFromNum( num );
	const int version = gi.argc() > 6 ? atoi( gi.argv( 6 ) ) : 0;	// none: a build before COOP_NPC_STATE_VERSION
	if ( version != COOP_NPC_STATE_VERSION ) {
		if ( !g_coopVersionWarned ) {	// once a level (G_CoopNpcVersionMismatch)
			gi.Printf( "COOP: npc %d not taken: the partner's NPC state is version %d, ours %d\n", num, version, COOP_NPC_STATE_VERSION );
		}
		g_coopRxNum = -1;
		G_CoopSend( "npctaken %d 0", G_CoopWireNum( num ) );
		G_CoopNpcVersionMismatch( version );
		return;
	}
	if ( num != g_coopRxNum || len != (int)sizeof( coopNpcState_t ) || g_coopRxLen != len
		|| !ent || !ent->client || !ent->NPC || num < MAX_CLIENTS ) {
		gi.Printf( "COOP: npc %d transfer failed (%d of %d bytes)\n", num, g_coopRxLen, len );
		G_CoopSend( "npctaken %d 0", G_CoopWireNum( num ) );
		return;
	}
	g_coopRxNum = -1;
	if ( g_coopMode == COOP_MODE_HOST && G_CoopOwnsEnt( ent ) && ent->health <= 0 ) {
		// we took it and ran a kill of ours before this came (G_CoopNpcBeforeSave): it stays dead, the guest's copy
		// is a replica (its "npcdie" finds it dead)
		gi.Printf( "COOP: npc %d (%s) died here already, the guest's state is dropped\n", num, ent->NPC_type );
		G_CoopSend( "npctaken %d 1", G_CoopWireNum( num ) );
		return;
	}
	const qboolean dying = (qboolean)( atoi( gi.argv( 5 ) ) != 0 );		// G_CoopGiveNpcAs
	if ( !dying && !g_coopDeath[num].pending && !G_CoopNpcOwnGoal( ent ) && !G_CoopFreeSlots( 2 ) ) {
		// no room for its goal entity (and blade): the AI needs one, the giver keeps it
		gi.Printf( "COOP: npc %d not taken, no free entity for its goal\n", num );
		G_CoopSend( "npctaken %d 0", G_CoopWireNum( num ) );
		return;
	}
	G_CoopNpcUnpack( ent, (const coopNpcState_t *)g_coopRxState );
	if ( g_coopMode == COOP_MODE_HOST ) {
		G_CoopNpcScriptSetsBack( ent );
	}
	TIMER_Import( ent, gi.argv( 4 ) );
	G_CoopSetOwner( ent, g_coopMode );
	g_coopMig[num] = COOP_MIG_NONE;
	g_coopMigTime[num] = level.time;
	gi.Printf( "COOP: npc %d (%s) -> %s\n", num, ent->NPC_type, g_coopMode == COOP_MODE_HOST ? "host" : "guest" );
	G_CoopSend( "npctaken %d 1", G_CoopWireNum( num ) );
	G_CoopNpcPendingDeath( ent );
}

static void G_CoopCmd_NpcTaken( void ) {
	const int num = atoi( gi.argv( 2 ) );
	gentity_t *ent = G_CoopEntFromNum( num );
	if ( !ent || g_coopMig[num] != COOP_MIG_GIVING ) {
		return;
	}
	g_coopMig[num] = COOP_MIG_NONE;
	g_coopMigTime[num] = level.time;
	if ( atoi( gi.argv( 3 ) ) ) {
		G_CoopNpcDropSaber( ent );
		G_CoopSetOwner( ent, G_CoopPartnerMode() );		// from now on a replica here
		if ( g_coopDeath[num].pending ) {
			G_CoopSend( "npcreq %d", G_CoopWireNum( num ) );	// killed here while it was on its way
		}
	} else {
		g_coopScriptSets[num] = 0;		// it stays ours: the sets made while giving are in its own state
		g_coopRefusedTime[num] = level.time;	// G_CoopNpcRepair waits before it gives it again
		G_CoopNpcPendingDeath( ent );	// it stays ours
	}
}

// guest: the host took the NPC (G_CoopNpcBeforeSave): from now on a replica here
static void G_CoopCmd_NpcClaim( void ) {
	gentity_t *ent = G_CoopEntFromNum( atoi( gi.argv( 2 ) ) );
	if ( g_coopMode != COOP_MODE_GUEST || !ent || !ent->NPC || !ent->client || !G_CoopOwnsEnt( ent ) ) {
		return;
	}
	G_CoopNpcDropSaber( ent );
	G_CoopSetOwner( ent, COOP_MODE_HOST );
	g_coopMig[ent->s.number] = COOP_MIG_NONE;		// a "npctaken" for a give of ours is ignored then
	g_coopRepair[ent->s.number] = 0;
	gi.Printf( "COOP: npc %d (%s) taken by the host\n", ent->s.number, ent->NPC_type );
}

static void G_CoopCmd_NpcRequest( void ) {
	gentity_t *ent = G_CoopEntFromNum( atoi( gi.argv( 2 ) ) );
	if ( ent && g_coopMode == COOP_MODE_GUEST ) {
		G_CoopGiveNpc( ent );
	}
}

// ---------------------------------------------------------------- decisions (host)

static qboolean G_CoopNpcScripted( const gentity_t *ent ) {
	return (qboolean)( ent->taskManager && ent->taskManager->IsRunning() );
}

static int G_CoopPlayerIndex( const gentity_t *ent ) {
	if ( ent == &g_entities[0] ) {
		return 0;
	}
	if ( ent == &g_entities[1] ) {
		return 1;
	}
	return -1;
}

// host, link gone: the guest's NPCs come home with their last state and forget their target (design 9)
static void G_CoopReclaimAll( void ) {
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse ) {
			continue;
		}
		g_coopMig[i] = COOP_MIG_NONE;
		G_CoopNpcSetsOnReclaim( ent );
		if ( G_CoopOwner( ent ) == COOP_MODE_GUEST && ent->NPC ) {
			G_CoopSetOwner( ent, COOP_MODE_HOST );
			G_CoopNpcEnsureGoal( ent );		// none and no free entity: held, G_CoopNpcRepair (G_CoopNpcNewGoal)
			G_CoopNpcTakeSaber( ent );
			ent->enemy = NULL;
			ent->NPC->goalEntity = NULL;
			ent->nextthink = level.time + FRAMETIME;
			gi.Printf( "COOP: npc %d (%s) back on the host\n", i, ent->NPC_type );
		}
		// a kill kept for it, also one of an NPC we were giving when the link went (G_CoopNpcDeathToOwner)
		G_CoopNpcPendingDeath( ent );
	}
}

// who an entity is, for the logs: our player, the partner, or an entity number
static const char *G_CoopWho( const gentity_t *ent ) {
	if ( !ent ) {
		return "none";
	}
	if ( ent->s.number == 0 ) {
		return va( "our player (health %d)", ent->health );
	}
	if ( ent->s.number == 1 ) {
		return va( "the partner (health %d)", ent->health );
	}
	return va( "%d", ent->s.number );
}

// where it runs, a crusher's (the AT-ST's, Galak's mech's) enemy changes: who it goes after decides who runs it.
// Only with the partner in the world, at most once a second per NPC (a flip back and forth within it is not said).
static void G_CoopLogCrusherEnemies( void ) {
	static int lastEnemy[MAX_GENTITIES];	// the enemy's number + 1, 0 none
	static int lastSaid[MAX_GENTITIES];		// level.time of the last line, 0 none
	if ( !G_CoopPartnerInWorld() ) {
		return;
	}
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->client || !ent->NPC || !G_CoopOwnsEnt( ent )
			|| ( ent->client->NPC_class != CLASS_ATST && ent->client->NPC_class != CLASS_GALAKMECH ) ) {
			lastEnemy[i] = 0;
			continue;
		}
		const int e = ent->enemy ? ent->enemy->s.number + 1 : 0;
		if ( e != lastEnemy[i] && ( !lastSaid[i] || level.time < lastSaid[i] || level.time - lastSaid[i] >= 1000 ) ) {
			lastSaid[i] = level.time;
			const gentity_t *was = lastEnemy[i] ? &g_entities[lastEnemy[i] - 1] : NULL;
			char wasText[64];
			Q_strncpyz( wasText, G_CoopWho( was ), sizeof( wasText ) );
			gi.Printf( "COOP: npc %d (%s) enemy %s -> %s, run here\n", i, ent->NPC_type, wasText, G_CoopWho( ent->enemy ) );
			lastEnemy[i] = e;
		}
	}
}

void G_CoopNpcFrame( void ) {
	G_CoopNpcRepair();	// a takeover whose snapshot apply returned early
	if ( g_coopMode != COOP_MODE_SOLO ) {
		G_CoopLogCrusherEnemies();
	}
	G_CoopNpcVersionFrame();
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	const qboolean partner = G_CoopPartnerInWorld();
	if ( !partner ) {
		if ( g_coopHadPartner ) {
			g_coopHadPartner = qfalse;
			G_CoopReclaimAll();
		}
		return;
	}
	g_coopHadPartner = qtrue;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		// a kill waiting for its NPC (G_CoopNpcDeathToOwner): ask again, the guest may have been giving it or
		// we may have refused it (G_CoopCmd_NpcGive, no free entity)
		gentity_t *ent = &g_entities[i];
		if ( g_coopDeath[i].pending && ent->inuse && !G_CoopOwnsEnt( ent ) && g_coopMig[i] == COOP_MIG_NONE
			&& level.time - g_coopMigTime[i] >= 1000 ) {
			G_CoopSend( "npcreq %d", G_CoopWireNum( i ) );
			g_coopMigTime[i] = level.time;
		}
	}
	static int lastEnemy[MAX_GENTITIES];
	static cvar_t *coop_debug;
	if ( !coop_debug ) {
		coop_debug = gi.cvar( "coop_debug", "0", 0 );
	}
	for ( int i = MAX_CLIENTS; coop_debug->integer && i < globals.num_entities; i++ ) {	// logging: who goes after whom
		const gentity_t *ent = &g_entities[i];
		const int e = ( ent->inuse && ent->NPC && ent->enemy ) ? ent->enemy->s.number : -1;
		if ( e != lastEnemy[i] && ent->inuse && ent->NPC ) {
			gi.Printf( "COOP: npc %d (%s) enemy %d -> %d, run by %s\n", i, ent->NPC_type, lastEnemy[i], e,
				G_CoopOwner( ent ) == COOP_MODE_HOST ? "host" : "guest" );
		}
		lastEnemy[i] = e;
	}
	if ( level.time < g_coopNextDecide ) {
		return;
	}
	g_coopNextDecide = level.time + COOP_NPC_DECIDE_MS;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->client || !ent->NPC || g_coopMig[i] != COOP_MIG_NONE ) {
			continue;
		}
		coopOwnerInput_t in;
		in.enemyPlayer = G_CoopPlayerIndex( ent->enemy );
		in.scripted = G_CoopNpcScripted( ent );
		in.ally = ent->client->playerTeam == TEAM_PLAYER;
		in.forcedPlayer = -1;
		if ( ent->client->ps.saberLockTime > level.time ) {
			in.forcedPlayer = G_CoopPlayerIndex( G_CoopEntFromNum( ent->client->ps.saberLockEnemy ) );
		}
		const int driver = G_CoopNpcDriver( ent );	// a player looks through it and drives it: it runs on his usercmd
		in.driven = driver >= 0;
		if ( driver >= 0 ) {
			in.forcedPlayer = driver;
		}
		in.pullAll = g_coopPullAll;
		in.currentOwner = G_CoopOwner( ent );
		in.lastTransferTime = g_coopMigTime[i];
		in.now = level.time;
		// a thrown or dropped saber stays with the machine that runs it: not handed over in flight
		in.inAttack = ( ent->client->ps.weapon == WP_SABER && PM_SaberInAttack( ent->client->ps.saberMove ) )
			|| ent->client->ps.saberInFlight;
		in.dead = ent->health <= 0;
		const int want = CoopOwner_Decide( &in );
		static int said[MAX_GENTITIES];		// the hand-over last said for this NPC (want, owner, reasons), 0 none
		if ( want == in.currentOwner || ( want == COOP_MODE_GUEST && !G_CoopNpcMigrationAllowed() ) ) {
			said[i] = 0;
			continue;
		}
		const int state = 1 + ( want | ( in.currentOwner << 2 ) | ( in.scripted << 4 ) | ( in.dead << 5 ) | ( in.pullAll << 6 )
			| ( ( in.forcedPlayer >= 0 ) << 7 ) | ( ( in.enemyPlayer + 1 ) << 8 ) );
		if ( said[i] != state ) {	// the request path asks again every decision (pullAll, scripted, dead): said once
			said[i] = state;
			gi.Printf( "COOP: npc %d (%s) goes to the %s: enemy %s%s%s%s, %d ms since its last hand-over, players %.0f / %.0f away\n",
				i, ent->NPC_type, want == COOP_MODE_HOST ? "host" : "guest", G_CoopWho( ent->enemy ), in.scripted ? ", scripted" : "",
				in.dead ? ", dead" : "", in.forcedPlayer >= 0 ? ( driver >= 0 ? ", driven" : ", locked" ) : "", level.time - g_coopMigTime[i],
				Distance( ent->currentOrigin, g_entities[0].currentOrigin ),
				g_entities[1].inuse ? Distance( ent->currentOrigin, g_entities[1].currentOrigin ) : -1.0f );
		}
		if ( in.currentOwner == COOP_MODE_HOST ) {
			G_CoopGiveNpc( ent );
		} else {
			G_CoopSend( "npcreq %d", G_CoopWireNum( i ) );
			g_coopMigTime[i] = level.time;		// ask again only after the hysteresis
		}
	}
}

// host: before a save, a cutscene or a level change (design 9); qtrue when no NPC is on the guest
qboolean G_CoopPullAllToHost( qboolean pull ) {
	g_coopPullAll = pull;
	if ( !pull || g_coopMode != COOP_MODE_HOST ) {
		return qtrue;
	}
	g_coopNextDecide = 0;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->NPC && ( G_CoopOwner( ent ) == COOP_MODE_GUEST || g_coopMig[i] != COOP_MIG_NONE ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

// ---------------------------------------------------------------- deaths (design 6)
// NPC deaths run on the host only: its scripts, counters (NPC_target) and saves see every one. A guest
// NPC that dies, however it dies, does not die here: it goes home and the host runs the death.

// GEntity_DieFunc, guest: qtrue when the host runs this death
qboolean G_CoopNpcDeathToHost( gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod, int dflags, int hitLoc ) {
	if ( g_coopMode != COOP_MODE_GUEST || !self->NPC || !self->client || self->s.number < MAX_CLIENTS
		|| !G_CoopOwnsEnt( self ) || !G_CoopPartnerInWorld() ) {
		return qfalse;
	}
	const int num = self->s.number;
	if ( g_coopMig[num] == COOP_MIG_NONE ) {
		G_CoopGiveNpcAs( self, qtrue );
	}
	if ( g_coopMig[num] != COOP_MIG_GIVING ) {
		return qfalse;
	}
	G_CoopSend( "npcdie %d %d %d %d %d %d %d %d", G_CoopWireNum( num ), G_CoopEntNumOf( inflictor ), G_CoopEntNumOf( attacker ),
		damage, mod, dflags, hitLoc, self->health );
	gi.Printf( "COOP: npc %d (%s) killed here, it dies on the host\n", num, self->NPC_type );
	return qtrue;
}

// host, GEntity_DieFunc: our code kills an NPC the guest runs (Q3_Kill, NPC_Kill_f set health 0 and call the die
// function on our replica). player_die here would fire its death targets, drop its weapon and free our goal
// while the guest's NPC lives on, and its real death would fire the targets again. It comes home and dies
// here then, once (G_CoopNpcPendingDeath).
qboolean G_CoopNpcDeathToOwner( gentity_t *self, gentity_t *inflictor, gentity_t *attacker, int damage, int mod, int dflags, int hitLoc ) {
	if ( g_coopMode != COOP_MODE_HOST || !self->NPC || !self->client || self->s.number < MAX_CLIENTS
		|| ( G_CoopOwnsEnt( self ) && !G_CoopNpcGiving( self ) ) ) {
		return qfalse;	// ours (a giving NPC's live state is on its way to the guest: G_CoopCmd_NpcTaken decides)
	}
	const int num = self->s.number;
	coopNpcDeath_t *d = &g_coopDeath[num];
	if ( self->health <= 0 ) {
		// the caller set 0: the guest's next snapshot gives the replica its health again, but the NPC can come
		// home before it, and G_CoopNpcPendingDeath kills it then
		self->health = self->client->ps.stats[STAT_HEALTH] > 0 ? self->client->ps.stats[STAT_HEALTH] : 1;
	}
	if ( !d->pending ) {
		d->pending = d->kill = qtrue;
		d->inflictor = inflictor ? inflictor->s.number : -1;
		d->attacker = attacker ? attacker->s.number : -1;
		d->damage = damage;
		d->mod = mod;
		d->dflags = dflags;
		d->hitLoc = hitLoc;
		if ( !G_CoopOwnsEnt( self ) ) {
			G_CoopSend( "npcreq %d", G_CoopWireNum( num ) );	// G_CoopNpcFrame asks again until it is back
			g_coopMigTime[num] = level.time;
		}
		gi.Printf( "COOP: npc %d (%s) killed here while the guest runs it, it dies when it is back\n", num, self->NPC_type );
	}
	return qtrue;
}

// host, Q3_RemoveEnt: a script removes an NPC the guest runs. Our replica does not think, so it would never be freed,
// and the guest's snapshots would bring it back (artus_topside's Desann in the scene after the fight). It comes home
// and is removed here then (G_CoopNpcPendingDeath); the script that asked sees it gone (no targetname) at once.
qboolean G_CoopNpcRemoveAtOwner( gentity_t *self ) {
	if ( g_coopMode != COOP_MODE_HOST || !self->inuse || !self->NPC || !self->client || self->s.number < MAX_CLIENTS
		|| ( G_CoopOwnsEnt( self ) && !G_CoopNpcGiving( self ) ) ) {
		return qfalse;
	}
	const int num = self->s.number;
	coopNpcDeath_t *d = &g_coopDeath[num];
	if ( !d->pending && !G_CoopOwnsEnt( self ) ) {
		G_CoopSend( "npcreq %d", G_CoopWireNum( num ) );	// G_CoopNpcFrame asks again until it is back
		g_coopMigTime[num] = level.time;
	}
	d->pending = d->remove = qtrue;
	self->targetname = NULL;
	gi.Printf( "COOP: npc %d (%s) removed by a script while the guest runs it, it goes when it is back\n", num, self->NPC_type );
	return qtrue;
}

// host: the NPC is ours again; a death G_CoopNpcDeathToOwner kept for it happens now
void G_CoopNpcPendingDeath( gentity_t *ent ) {
	coopNpcDeath_t *d = &g_coopDeath[ent->s.number];
	if ( !d->pending ) {
		return;
	}
	const coopNpcDeath_t was = *d;
	d->pending = d->kill = d->remove = qfalse;
	if ( !ent->inuse || !ent->NPC || !ent->client || !G_CoopOwnsEnt( ent ) ) {
		return;
	}
	if ( was.kill && ent->client->ps.pm_type != PM_DEAD ) {		// not dead already (the guest's own death of it came first)
		gentity_t *inflictor = was.inflictor >= 0 ? G_CoopEntFromNum( was.inflictor ) : NULL;
		gentity_t *attacker = was.attacker >= 0 ? G_CoopEntFromNum( was.attacker ) : NULL;
		gi.Printf( "COOP: npc %d (%s) back on the host, dies now\n", ent->s.number, ent->NPC_type );
		ent->health = ent->client->ps.stats[STAT_HEALTH] = 0;
		GEntity_DieFunc( ent, inflictor, attacker, was.damage, was.mod, was.dflags, was.hitLoc );
	}
	if ( was.remove && ent->inuse && ent->NPC && ent->client ) {
		gi.Printf( "COOP: npc %d (%s) back on the host, removed now\n", ent->s.number, ent->NPC_type );
		Q3_RemoveEnt( ent );
	}
}

// host, SG_WriteSavegame (Coop_BeforeSave), before the engine writes anything: a kill still waiting for its NPC
// happens now, so the save has the NPC dead and what its death did (targets, portals, configstrings); the load
// would have it alive and the kill forgotten. The NPC is taken from the guest ("npcclaim") and dies here.
void G_CoopNpcBeforeSave( void ) {
	G_CoopTrackEvent( "save" );
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;		// solo and guest: no kills are kept
	}
	// a death's targets and scripts can kill another guest NPC, which keeps a kill again: until none is left
	for ( int pass = 0; pass < 8; pass++ ) {
		qboolean any = qfalse;
		for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
			gentity_t *ent = &g_entities[i];
			if ( !g_coopDeath[i].pending ) {
				continue;
			}
			if ( !ent->inuse || !ent->NPC || !ent->client ) {
				g_coopDeath[i].pending = g_coopDeath[i].kill = g_coopDeath[i].remove = qfalse;
				continue;
			}
			any = qtrue;
			if ( !G_CoopOwnsEnt( ent ) || G_CoopNpcGiving( ent ) ) {
				gi.Printf( "COOP: npc %d (%s) taken from the guest for a save, it dies now\n", i, ent->NPC_type );
				if ( G_CoopPartnerInWorld() ) {
					G_CoopSend( "npcclaim %d", G_CoopWireNum( i ) );
				}
			}
			G_CoopNpcKeep( ent );	// ours, its own blade (player_die frees the one ps.saberEntityNum names), dies
			g_coopDeath[i].pending = g_coopDeath[i].kill = g_coopDeath[i].remove = qfalse;
		}
		if ( !any ) {
			return;
		}
	}
}

static void G_CoopCmd_NpcDie( void ) {	// host: comes after the "npcgive" of the same NPC
	gentity_t *ent = G_CoopEntFromNum( atoi( gi.argv( 2 ) ) );
	if ( g_coopMode != COOP_MODE_HOST || !ent || !ent->NPC || !ent->client || !G_CoopOwnsEnt( ent ) ) {
		gi.Printf( "COOP: npc %d death from the guest lost\n", atoi( gi.argv( 2 ) ) );
		return;
	}
	if ( ent->health <= 0 && ( ent->client->ps.pm_type == PM_DEAD || ent->e_ThinkFunc == thinkF_G_FreeEntity ) ) {
		gi.Printf( "COOP: npc %d (%s) died here already\n", ent->s.number, ent->NPC_type );	// G_CoopNpcPendingDeath
		return;
	}
	gentity_t *inflictor = G_CoopEntFromNum( atoi( gi.argv( 3 ) ) );
	gentity_t *attacker = G_CoopEntFromNum( atoi( gi.argv( 4 ) ) );
	const int health = atoi( gi.argv( 9 ) );
	ent->health = ent->client->ps.stats[STAT_HEALTH] = health < 0 ? health : 0;
	gi.Printf( "COOP: npc %d (%s) killed on the guest by %d\n", ent->s.number, ent->NPC_type, attacker ? attacker->s.number : -1 );
	GEntity_DieFunc( ent, inflictor ? inflictor : &g_entities[ENTITYNUM_WORLD], attacker ? attacker : &g_entities[ENTITYNUM_WORLD],
		atoi( gi.argv( 5 ) ), atoi( gi.argv( 6 ) ), atoi( gi.argv( 7 ) ), atoi( gi.argv( 8 ) ) );
}

// the host freed / reclaims a guest NPC instead of losing it (G_Coop_FreeEntity)
qboolean G_CoopNpcKeep( gentity_t *ent ) {
	if ( g_coopMode != COOP_MODE_HOST || !ent->NPC || ent->s.number < MAX_CLIENTS ) {
		return qfalse;
	}
	G_CoopNpcSetsOnReclaim( ent );
	G_CoopSetOwner( ent, COOP_MODE_HOST );
	G_CoopNpcEnsureGoal( ent );		// none and no free entity: held, G_CoopNpcRepair (G_CoopNpcNewGoal)
	G_CoopNpcTakeSaber( ent );
	g_coopMig[ent->s.number] = COOP_MIG_NONE;
	ent->enemy = NULL;
	ent->NPC->goalEntity = NULL;
	ent->nextthink = level.time + FRAMETIME;
	G_CoopNpcPendingDeath( ent );
	return qtrue;
}

// console: coop_npcs - who runs which NPC
void G_CoopNpcs_f( void ) {
	int host = 0, guest = 0, giving = 0;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->NPC || !ent->client ) {
			continue;
		}
		if ( g_coopMig[i] != COOP_MIG_NONE ) {
			giving++;
		} else if ( G_CoopOwner( ent ) == COOP_MODE_GUEST ) {
			guest++;
		} else {
			host++;
		}
	}
	gi.Printf( "COOP: npcs host %d guest %d in transfer %d\n", host, guest, giving );
}

// console: coop_npcgive <entity> - give one of our NPCs to the partner now (testing)
void G_CoopNpcGive_f( void ) {
	gentity_t *ent = G_CoopEntFromNum( atoi( gi.argv( 1 ) ) );
	if ( atoi( gi.argv( 1 ) ) < 0 ) {	// -1: the first enemy NPC we run
		ent = NULL;
		for ( int i = MAX_CLIENTS; i < globals.num_entities && !ent; i++ ) {
			gentity_t *e = &g_entities[i];
			if ( e->inuse && e->NPC && e->client && e->health > 0 && e->client->playerTeam == TEAM_ENEMY && G_CoopOwnsEnt( e ) ) {
				ent = e;
			}
		}
	}
	if ( !ent || !ent->NPC ) {
		gi.Printf( "usage: coop_npcgive <npc entity>\n" );
		return;
	}
	g_coopMigTime[ent->s.number] = level.time;	// the decision would take it back otherwise... for a while
	G_CoopGiveNpc( ent );
}

void G_CoopNpcCommand( const char *name ) {
	if ( !Q_stricmp( name, "npcst" ) ) {
		G_CoopCmd_NpcState();
	} else if ( !Q_stricmp( name, "npcgive" ) ) {
		G_CoopCmd_NpcGive();
	} else if ( !Q_stricmp( name, "npctaken" ) ) {
		G_CoopCmd_NpcTaken();
	} else if ( !Q_stricmp( name, "npcreq" ) ) {
		G_CoopCmd_NpcRequest();
	} else if ( !Q_stricmp( name, "npcdie" ) ) {
		G_CoopCmd_NpcDie();
	} else if ( !Q_stricmp( name, "npcclaim" ) ) {
		G_CoopCmd_NpcClaim();
	} else if ( !Q_stricmp( name, "npcver" ) ) {
		G_CoopCmd_NpcVersion();
	} else if ( !Q_stricmp( name, "npcverreq" ) ) {
		g_coopVersionSent = qfalse;		// guest: G_CoopNpcVersionFrame says it again
	}
}

extern void CG_CoopLerpOrigin( int num, vec3_t out );	// cg_main.cpp

// console: coop_npcinfo - every NPC's enemy and state, where it is drawn, and how the partner looks to them (debugging)
void G_CoopNpcInfo_f( void ) {
	extern bool in_camera;
	const gentity_t *p = &g_entities[1];
	gi.Printf( "COOP: in_camera %d, player 0 health %d flags 0x%x origin %.0f %.0f %.0f view %d\n", in_camera ? 1 : 0, g_entities[0].health,
		g_entities[0].flags, g_entities[0].currentOrigin[0], g_entities[0].currentOrigin[1], g_entities[0].currentOrigin[2],
		g_entities[0].client ? g_entities[0].client->ps.viewEntity : -1 );
	if ( p->inuse && p->client ) {
		gi.Printf( "COOP: light partner %.1f player0 %.1f\n", p->lightLevel, g_entities[0].lightLevel );
		gi.Printf( "COOP: partner health %d team %d flags 0x%x svFlags 0x%x contents 0x%x linked %d takedamage %d eFlags 0x%x origin %.0f %.0f %.0f eye %.0f %.0f %.0f\n",
			p->health, p->client->playerTeam, p->flags, p->svFlags, p->contents, p->linked, p->takedamage, p->s.eFlags,
			p->currentOrigin[0], p->currentOrigin[1], p->currentOrigin[2],
			p->client->renderInfo.eyePoint[0], p->client->renderInfo.eyePoint[1], p->client->renderInfo.eyePoint[2] );
	} else {
		gi.Printf( "COOP: no partner puppet\n" );
	}
	for ( int i = 1; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->client ) {
			continue;
		}
		vec3_t drawn;
		CG_CoopLerpOrigin( i, drawn );
		gi.Printf( "COOP: draw %d %s at %.0f %.0f %.0f eye %.0f %.0f %.0f client %d\n", i, ent->NPC_type, drawn[0], drawn[1], drawn[2],
			ent->client->renderInfo.eyePoint[0], ent->client->renderInfo.eyePoint[1], ent->client->renderInfo.eyePoint[2],
			ent->client == &level.clients[1] ? 1 : ent->client == &level.clients[0] ? 0 : -1 );
		if ( i < MAX_CLIENTS ) {
			continue;
		}
		gi.Printf( "COOP: npc %d %s health %d eFlags 0x%x svFlags 0x%x owner %d team %d enemyTeam %d enemy %d bState %d scriptFlags 0x%x dist0 %.0f dist1 %.0f at %.0f %.0f %.0f\n",
			i, ent->NPC_type, ent->health, ent->s.eFlags, ent->svFlags, G_CoopOwner( ent ), ent->client->playerTeam, ent->client->enemyTeam,
			ent->enemy ? ent->enemy->s.number : -1, ent->NPC ? ent->NPC->behaviorState : -1, ent->NPC ? ent->NPC->scriptFlags : 0,
			Distance( ent->currentOrigin, g_entities[0].currentOrigin ), p->inuse ? Distance( ent->currentOrigin, p->currentOrigin ) : -1.0f,
			ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2] );
	}
}

// console: coop_npcmove <entity> <x> <y> <z> - put one of our NPCs there, no telefrag (testing overlaps)
void G_CoopNpcMove_f( void ) {
	gentity_t *ent = G_CoopEntFromNum( atoi( gi.argv( 1 ) ) );
	if ( gi.argc() != 5 || !ent || !ent->NPC || !G_CoopOwnsEnt( ent ) ) {
		gi.Printf( "usage: coop_npcmove <our npc entity> <x> <y> <z>\n" );
		return;
	}
	vec3_t origin = { (float)atof( gi.argv( 2 ) ), (float)atof( gi.argv( 3 ) ), (float)atof( gi.argv( 4 ) ) };
	G_SetOrigin( ent, origin );
	VectorCopy( origin, ent->client->ps.origin );
	gi.linkentity( ent );
	gi.Printf( "COOP: npc %d moved to %.0f %.0f %.0f\n", ent->s.number, origin[0], origin[1], origin[2] );
}

// console: coop_droppuppet - free the partner's puppet here (testing the snapshot self-repair)
void G_CoopDropPuppet_f( void ) {
	if ( g_entities[1].inuse && !G_CoopOwnsEnt( &g_entities[1] ) ) {
		G_FreeEntity( &g_entities[1] );
		gi.Printf( "COOP: puppet dropped (test)\n" );
	}
}
