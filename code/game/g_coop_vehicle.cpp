// Coop: vehicles for both players (swoops, tauntauns). The machine of the player who boards a vehicle
// takes it over (ownership) and drives it with that player's usercmds as in solo; the other machine
// replays it from snapshots, with the partner's puppet sitting on it.
#include "g_local.h"
#include "b_local.h"
#include "g_functions.h"
#include "g_vehicles.h"
#include "g_coop.h"
#include "g_coop_world.h"
#include "g_coop_vehicle.h"

extern void G_CreateAnimalNPC( Vehicle_t **pVeh, const char *strAnimalType );
extern void G_CreateSpeederNPC( Vehicle_t **pVeh, const char *strType );
extern void G_CreateFighterNPC( Vehicle_t **pVeh, const char *strType );
extern void G_CreateWalkerNPC( Vehicle_t **pVeh, const char *strType );
extern int  BG_VehicleGetIndex( const char *vehicleName );
extern gentity_t *NPC_Spawn_Do( gentity_t *ent, qboolean fullSpawnNow );
extern void SP_NPC_Vehicle( gentity_t *self );

#define COOP_VEH_STALE_MS	3000	// after a claim: snapshots the old owner sent before it heard of it

static int			g_coopVehClaimed[MAX_GENTITIES];	// level.time we took it over (at least 1), 0: not ours by claim
static int			g_coopVehLost[MAX_GENTITIES];		// level.time the partner took it over, 0: never
static qboolean		g_coopVehReplica;					// the entity being applied is a vehicle
static int			g_coopUseNum;						// guest: the gun, camera or AT-ST we have, 0 none
static int			g_coopVehBoardNext;					// guest: the spare the host made for us, 0 none
static char			g_coopVehBoardType[64];				// ...and what and where it is: the slot may still hold
static vec3_t		g_coopVehBoardOrigin;				// an older entity until the snapshot with the spare comes
static int			g_coopVehSpare;						// host: the last spare made for the partner
static int			g_coopPartnerGoneAt = -1;			// host: level.time of the engine's pass that frees what a leaving guest had

void G_CoopVehicleReset( int num ) {
	if ( num < MAX_CLIENTS ) {
		g_coopVehBoardNext = g_coopVehSpare = g_coopUseNum = 0;	// a new map
		g_coopPartnerGoneAt = -1;
	}
	g_coopVehClaimed[num] = 0;
	g_coopVehLost[num] = 0;
}

// ---------------------------------------------------------------- replication

void G_CoopVehicleMarkExtra( const gentity_t *ent, coopEntExtra_t *out ) {
	if ( ent->client && ent->m_pVehicle && ent->NPC_type ) {
		Com_sprintf( out->npcType, sizeof( out->npcType ), "$%s", ent->NPC_type );
	}
}

const coopEntExtra_t *G_CoopVehicleExtra( const coopEntExtra_t *ex, coopEntExtra_t *copy ) {
	g_coopVehReplica = (qboolean)( ex->hasClient && ex->npcType[0] == '$' );
	if ( !g_coopVehReplica ) {
		return ex;
	}
	*copy = *ex;
	memmove( copy->npcType, copy->npcType + 1, sizeof( copy->npcType ) - 1 );
	copy->npcType[sizeof( copy->npcType ) - 1] = 0;
	return copy;
}

void G_CoopVehicleCreate( gentity_t *ent ) {
	if ( !g_coopVehReplica ) {
		return;
	}
	const int index = BG_VehicleGetIndex( ent->NPC_type );
	if ( index < 0 ) {
		return;
	}
	switch ( g_vehicleInfo[index].type ) {
	case VH_ANIMAL:		G_CreateAnimalNPC( &ent->m_pVehicle, ent->NPC_type ); break;
	case VH_SPEEDER:	G_CreateSpeederNPC( &ent->m_pVehicle, ent->NPC_type ); break;
	case VH_FIGHTER:	G_CreateFighterNPC( &ent->m_pVehicle, ent->NPC_type ); break;
	case VH_WALKER:		G_CreateWalkerNPC( &ent->m_pVehicle, ent->NPC_type ); break;
	default:			return;
	}
	ent->soundSet = NULL;
	ent->m_pVehicle->m_pParentEntity = ent;
}

void G_CoopVehicleInit( gentity_t *ent ) {
	if ( !ent->m_pVehicle ) {
		return;
	}
	ent->m_pVehicle->m_pVehicleInfo->Initialize( ent->m_pVehicle );
	ent->client->NPC_class = CLASS_VEHICLE;
	gi.Printf( "COOP: replica vehicle %d (%s)\n", ent->s.number, ent->NPC_type );
}

static int G_CoopSwapPlayer( int n ) {
	return n == 0 ? 1 : n == 1 ? 0 : n;
}

void G_CoopVehicleApplied( gentity_t *ent ) {
	if ( !ent->m_pVehicle || !ent->client ) {
		return;
	}
	Vehicle_t *veh = ent->m_pVehicle;
	// a vehicle's m_iVehicleNum is its pilot's number + 1, in the sender's numbering
	int pilot = -1;
	if ( ent->s.m_iVehicleNum > 0 ) {
		pilot = G_CoopSwapPlayer( ent->s.m_iVehicleNum - 1 );
		ent->s.m_iVehicleNum = pilot + 1;
	}
	veh->m_pPilot = ( pilot >= 0 && pilot < ENTITYNUM_WORLD && PInUse( pilot ) ) ? &g_entities[pilot] : NULL;
	VectorCopy( ent->client->ps.viewangles, veh->m_vOrientation );
	veh->m_iBoarding = 0;
}

qboolean G_CoopVehicleKeep( int num ) {
	return (qboolean)( g_coopVehClaimed[num] && PInUse( num ) && G_CoopOwnsEnt( &g_entities[num] ) );
}

static qboolean G_CoopTakeBackOnLoss( gentity_t *ent );

qboolean G_CoopVehicleKeepOnFree( int num ) {
	if ( PInUse( num ) && G_CoopTakeBackOnLoss( &g_entities[num] ) ) {
		return qtrue;	// the guest left while it had it: the host's again, not freed
	}
	// an AT-ST the partner is walking in is out of its snapshots altogether
	if ( PInUse( num ) && !G_CoopOwnsEnt( &g_entities[num] ) && g_entities[num].classname
		&& !Q_stricmp( g_entities[num].classname, "misc_atst_drivable" ) ) {
		return qtrue;
	}
	return (qboolean)( g_coopVehLost[num] && level.time - g_coopVehLost[num] < COOP_VEH_STALE_MS );
}

static gentity_t *G_CoopVehicleArg( void );
static void G_CoopCmd_Release( void );
static void G_CoopCmd_TakeUse( void );
static void G_CoopCmd_UseRelease( void );

// ---------------------------------------------------------------- taking a vehicle over

// ours from now on: what NPC_Spawn_Do and NPC_Begin set up that a replica never ran
static void G_CoopVehicleWake( gentity_t *ent ) {
	if ( ent->e_ThinkFunc != thinkF_NPC_Think ) {
		if ( ent->NPC && !ent->NPC->tempGoal ) {
			ent->NPC->tempGoal = G_Spawn();
			ent->NPC->tempGoal->classname = "NPC_goal";
			ent->NPC->tempGoal->owner = ent;
			ent->NPC->tempGoal->svFlags |= SVF_NOCLIENT;
		}
		ent->e_ThinkFunc = thinkF_NPC_Think;
		ent->e_DieFunc = dieF_player_die;
		ent->e_PainFunc = painF_NPC_Pain;
		ent->e_TouchFunc = touchF_NPC_Touch;
		ent->takedamage = qtrue;
		ent->clipmask = MASK_NPCSOLID;
		if ( !ent->client->moveType ) {
			ent->client->moveType = MT_RUNJUMP;
		}
	}
	ent->nextthink = level.time + FRAMETIME / 2;
	ent->client->ps.commandTime = level.time - 50;
	VectorCopy( ent->client->ps.viewangles, ent->m_pVehicle->m_vOrientation );
	VectorCopy( ent->client->ps.viewangles, ent->m_pVehicle->m_vPrevOrientation );
	ent->m_pVehicle->m_iArmor = ent->health;
}

qboolean G_CoopVehicleBoard( gentity_t *veh, gentity_t *rider ) {
	if ( g_coopMode == COOP_MODE_SOLO || rider->s.number >= MAX_CLIENTS ) {
		return qtrue;
	}
	if ( rider->s.number != 0 ) {
		return qfalse;		// the partner's puppet: the partner boards in its own game
	}
	const gentity_t *pilot = (gentity_t *)veh->m_pVehicle->m_pPilot;
	if ( pilot && pilot != rider && pilot->s.number < MAX_CLIENTS ) {
		static int lastAsk;
		gi.Printf( "COOP: vehicle %d is taken by the partner\n", veh->s.number );
		if ( g_coopMode == COOP_MODE_GUEST && ( level.time - lastAsk > 2000 || level.time < lastAsk ) ) {
			lastAsk = level.time;
			G_CoopSend( "vneed %d", veh->s.number );	// a level may start both players at one swoop
		}
		return qfalse;
	}
	if ( !G_CoopOwnsEnt( veh ) ) {
		const int n = veh->s.number;
		G_CoopSetOwner( veh, g_coopMode );
		g_coopVehClaimed[n] = level.time ? level.time : 1;
		g_coopVehLost[n] = 0;
		G_CoopVehicleWake( veh );
		gi.Printf( "COOP: vehicle %d (%s) is ours now\n", n, veh->NPC_type );
		G_CoopSend( "vclaim %d", n );
	}
	return qtrue;
}

static gentity_t *G_CoopVehicleArg( void ) {
	const int n = atoi( gi.argv( 2 ) );
	if ( n < MAX_CLIENTS || n >= ENTITYNUM_WORLD || !PInUse( n ) || !g_entities[n].client || !g_entities[n].m_pVehicle ) {
		return NULL;
	}
	return &g_entities[n];
}

// host: the guest wants the vehicle we sit on (t2_trip starts both players at one swoop): one of the same
// kind next to it, and the guest is told to board that one
static void G_CoopVehicleSpare( const gentity_t *taken ) {
	gentity_t *spare = g_coopVehSpare && PInUse( g_coopVehSpare ) ? &g_entities[g_coopVehSpare] : NULL;
	if ( !spare || !spare->m_pVehicle || spare->m_pVehicle->m_pPilot || spare->health <= 0 ) {
		vec3_t right, origin, angles, down;
		VectorSet( angles, 0, taken->currentAngles[YAW], 0 );
		AngleVectors( angles, NULL, right, NULL );
		trace_t tr;
		float side = 96.0f;
		for ( int i = 0; i < 2; i++, side = -side ) {
			VectorMA( taken->currentOrigin, side, right, origin );
			gi.trace( &tr, taken->currentOrigin, taken->mins, taken->maxs, origin, taken->s.number, taken->clipmask, (EG2_Collision)0, 0 );
			if ( !tr.startsolid && tr.fraction == 1.0f ) {
				break;
			}
		}
		VectorCopy( origin, down );
		down[2] -= 256;
		gi.trace( &tr, origin, taken->mins, taken->maxs, down, taken->s.number, taken->clipmask, (EG2_Collision)0, 0 );
		if ( !tr.startsolid && tr.fraction < 1.0f ) {
			VectorCopy( tr.endpos, origin );
		}
		gentity_t *spawner = G_Spawn();
		spawner->classname = "NPC_Vehicle";
		spawner->NPC_type = G_NewString( taken->NPC_type );
		VectorCopy( origin, spawner->s.origin );
		VectorCopy( angles, spawner->s.angles );
		spawner->targetname = G_NewString( "coop_spare_spawner" );
		spawner->count = 1;
		SP_NPC_Vehicle( spawner );
		spare = NPC_Spawn_Do( spawner, qtrue );
		if ( !spare || !spare->m_pVehicle ) {
			gi.Printf( "COOP: no spare vehicle for the partner\n" );
			return;
		}
		g_coopVehSpare = spare->s.number;
		gi.Printf( "COOP: spare %s %d for the partner\n", spare->NPC_type, spare->s.number );
	}
	G_CoopSend( "vboard %d \"%s\" %.0f %.0f %.0f", spare->s.number, spare->NPC_type,
		spare->currentOrigin[0], spare->currentOrigin[1], spare->currentOrigin[2] );
}

static void G_CoopCmd_Claim( void ) {
	gentity_t *veh = G_CoopVehicleArg();
	if ( !veh ) {
		return;
	}
	const int n = veh->s.number;
	if ( g_coopMode == COOP_MODE_HOST && g_entities[0].s.m_iVehicleNum == n ) {
		gi.Printf( "COOP: the partner cannot have vehicle %d, we sit on it\n", n );
		G_CoopSend( "vdeny %d", n );
		G_CoopVehicleSpare( veh );
		return;
	}
	G_CoopSetOwner( veh, g_coopMode == COOP_MODE_HOST ? COOP_MODE_GUEST : COOP_MODE_HOST );
	g_coopVehClaimed[n] = 0;
	g_coopVehLost[n] = level.time ? level.time : 1;
	gi.Printf( "COOP: the partner took vehicle %d (%s)\n", n, veh->NPC_type );
}

qboolean G_CoopVehicleCommand( const char *name ) {
	if ( !Q_stricmp( name, "vclaim" ) ) {
		G_CoopCmd_Claim();
	} else if ( !Q_stricmp( name, "vrelease" ) ) {
		G_CoopCmd_Release();
	} else if ( !Q_stricmp( name, "takeuse" ) ) {
		G_CoopCmd_TakeUse();
	} else if ( !Q_stricmp( name, "userelease" ) ) {
		G_CoopCmd_UseRelease();
	} else if ( !Q_stricmp( name, "vneed" ) ) {
		const gentity_t *veh = G_CoopVehicleArg();
		if ( veh && g_coopMode == COOP_MODE_HOST && g_entities[0].s.m_iVehicleNum == veh->s.number ) {
			G_CoopVehicleSpare( veh );
		}
	} else if ( !Q_stricmp( name, "vdeny" ) ) {
		gentity_t *veh = G_CoopVehicleArg();
		if ( veh && g_coopMode == COOP_MODE_GUEST ) {
			gentity_t *player = &g_entities[0];
			if ( player->client && player->s.m_iVehicleNum == veh->s.number ) {
				veh->m_pVehicle->m_iBoarding = 0;
				veh->m_pVehicle->m_pVehicleInfo->Eject( veh->m_pVehicle, player, qtrue );
			}
			G_CoopSetOwner( veh, COOP_MODE_HOST );
			g_coopVehClaimed[veh->s.number] = 0;
			gi.Printf( "COOP: vehicle %d stays the partner's\n", veh->s.number );
		}
	} else if ( !Q_stricmp( name, "vboard" ) ) {
		if ( g_coopMode == COOP_MODE_GUEST ) {
			g_coopVehBoardNext = atoi( gi.argv( 2 ) );	// it comes with a later snapshot
			Q_strncpyz( g_coopVehBoardType, gi.argv( 3 ), sizeof( g_coopVehBoardType ) );
			for ( int i = 0; i < 3; i++ ) {
				g_coopVehBoardOrigin[i] = atof( gi.argv( 4 + i ) );
			}
		}
	} else {
		return qfalse;
	}
	return qtrue;
}

// every frame, for every replica: board the spare once it is here
void G_CoopVehicleRunReplica( gentity_t *ent ) {
	if ( !g_coopVehBoardNext || ent->s.number != g_coopVehBoardNext || !ent->m_pVehicle || !ent->client
		|| Q_stricmp( ent->NPC_type, g_coopVehBoardType ) || DistanceSquared( ent->currentOrigin, g_coopVehBoardOrigin ) > 256 * 256 ) {
		return;
	}
	gentity_t *player = &g_entities[0];
	if ( !player->client || player->health <= 0 || player->s.m_iVehicleNum ) {
		return;
	}
	g_coopVehBoardNext = 0;
	vec3_t origin;
	VectorCopy( ent->currentOrigin, origin );
	origin[2] += 32;
	TeleportPlayer( player, origin, ent->currentAngles );
	const bool ok = ent->m_pVehicle->m_pVehicleInfo->Board( ent->m_pVehicle, player );
	gi.Printf( "COOP: boarding the spare vehicle %d: %d\n", ent->s.number, ok );
}

// ---------------------------------------------------------------- giving it back
// The guest owns only what its player uses right now: on dismount a vehicle is the host's again, else it
// would go with the guest when the guest leaves.

void G_CoopVehicleEjected( gentity_t *veh, const gentity_t *rider ) {
	const int n = veh->s.number;
	if ( g_coopMode != COOP_MODE_GUEST || rider->s.number != 0 || !G_CoopOwnsEnt( veh ) || veh->health <= 0 ) {
		return;
	}
	G_CoopSetOwner( veh, COOP_MODE_HOST );
	g_coopVehClaimed[n] = 0;
	g_coopVehLost[n] = level.time ? level.time : 1;	// the host does not send it until it hears of this
	gi.Printf( "COOP: vehicle %d goes back to the host\n", n );
	G_CoopSend( "vrelease %d", n );
}

// host: a vehicle the guest rode is ours again, empty
static void G_CoopVehicleBack( gentity_t *veh ) {
	G_CoopSetOwner( veh, COOP_MODE_HOST );
	g_coopVehLost[veh->s.number] = 0;
	veh->m_pVehicle->m_pPilot = NULL;
	veh->owner = NULL;
	veh->s.m_iVehicleNum = 0;
	veh->s.loopSound = 0;
	memset( &veh->m_pVehicle->m_ucmd, 0, sizeof( usercmd_t ) );
	G_CoopVehicleWake( veh );
}

static void G_CoopCmd_Release( void ) {		// host
	gentity_t *veh = G_CoopVehicleArg();
	if ( !veh || g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	G_CoopVehicleBack( veh );
	gi.Printf( "COOP: the partner gave vehicle %d back\n", veh->s.number );
}

// ---------------------------------------------------------------- guns, cameras, the drivable AT-ST
// They are map entities, so the guest has them in full. When the host sees the partner's puppet use one, it
// hands it over: the guest's game runs the use on its own player and simulates the thing until the player
// leaves it, then it goes back.

static int		g_coopUseIdle;		// ...level.time our player was last on it
#define COOP_USE_SETTLE_MS	600		// off it this long (its last state has reached the host), then it goes back

static qboolean G_CoopClaimable( const gentity_t *ent ) {
	return (qboolean)( ent->classname && ( !Q_stricmp( ent->classname, "emplaced_gun" ) || !Q_stricmp( ent->classname, "emplaced_eweb" )
		|| !Q_stricmp( ent->classname, "misc_panel_turret" ) || !Q_stricmp( ent->classname, "misc_camera" )
		|| !Q_stricmp( ent->classname, "misc_atst_drivable" ) ) );
}

static qboolean G_CoopOnThing( const gentity_t *player, const gentity_t *ent ) {
	const playerState_t *ps = &player->client->ps;
	if ( ps->viewEntity == ent->s.number ) {
		return qtrue;
	}
	if ( !Q_stricmp( ent->classname, "misc_atst_drivable" ) ) {
		return (qboolean)( player->client->NPC_class == CLASS_ATST && player->activator == ent );
	}
	return (qboolean)( ( ps->eFlags & EF_LOCKED_TO_WEAPON ) && player->owner == ent );
}

// GEntity_UseFunc: qtrue = not to be run here
qboolean G_CoopClaimUse( gentity_t *self, gentity_t *activator ) {
	if ( g_coopMode == COOP_MODE_SOLO || !G_CoopClaimable( self ) ) {
		return qfalse;
	}
	if ( !G_CoopOwnsEnt( self ) ) {
		return qtrue;		// the partner is on it
	}
	if ( g_coopMode != COOP_MODE_HOST || !activator || activator->s.number != 1 ) {
		return qfalse;
	}
	const gentity_t *player = &g_entities[0];
	if ( player->client && G_CoopOnThing( player, self ) ) {
		return qtrue;		// ours
	}
	const int n = self->s.number;
	G_CoopSetOwner( self, COOP_MODE_GUEST );
	g_coopVehLost[n] = level.time ? level.time : 1;
	if ( !Q_stricmp( self->classname, "misc_atst_drivable" ) ) {
		// the guest's snapshots leave it out while it walks (SVF_NOCLIENT): out of sight here too
		self->s.eFlags |= EF_NODRAW;
		self->svFlags |= SVF_NOCLIENT;
		self->contents = 0;
	}
	gi.Printf( "COOP: the partner takes %d (%s)\n", n, self->classname );
	G_CoopSend( "takeuse %d", n );
	return qtrue;
}

static void G_CoopUseBack( gentity_t *ent ) {		// guest
	const int n = ent->s.number;
	g_coopUseNum = 0;
	G_CoopSetOwner( ent, COOP_MODE_HOST );
	g_coopVehClaimed[n] = 0;
	g_coopVehLost[n] = level.time ? level.time : 1;
	gi.Printf( "COOP: %s %d goes back to the host\n", ent->classname, n );
	G_CoopSend( "userelease %d %.1f %.1f %.1f %.1f %d", n, ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2],
		ent->currentAngles[YAW], ent->health );
}

static void G_CoopCmd_TakeUse( void ) {		// guest
	const int n = atoi( gi.argv( 2 ) );
	gentity_t *player = &g_entities[0];
	if ( g_coopMode != COOP_MODE_GUEST || n < MAX_CLIENTS || n >= ENTITYNUM_WORLD || !PInUse( n ) || !player->client
		|| !G_CoopClaimable( &g_entities[n] ) ) {
		return;
	}
	gentity_t *ent = &g_entities[n];
	G_CoopSetOwner( ent, COOP_MODE_GUEST );
	g_coopVehClaimed[n] = level.time ? level.time : 1;
	g_coopVehLost[n] = 0;
	g_coopUseNum = n;
	g_coopUseIdle = level.time;
	GEntity_UseFunc( ent, player, player );
	gi.Printf( "COOP: using %s %d here: %s\n", ent->classname, n, G_CoopOnThing( player, ent ) ? "on it" : "refused" );
}

#define COOP_ATST_CONTENTS	( CONTENTS_SOLID|CONTENTS_BODY|CONTENTS_MONSTERCLIP|CONTENTS_BOTCLIP )

static qboolean G_CoopIsAtst( const gentity_t *ent ) {
	return (qboolean)( ent->classname && !Q_stricmp( ent->classname, "misc_atst_drivable" ) );
}

// host: a gun, camera or AT-ST the guest used is ours again; the AT-ST stands where the guest left it
static void G_CoopUseThingBack( gentity_t *ent, const vec3_t origin, float yaw, int health ) {
	G_CoopSetOwner( ent, COOP_MODE_HOST );
	g_coopVehLost[ent->s.number] = 0;
	if ( G_CoopIsAtst( ent ) ) {
		vec3_t org, angles;
		VectorCopy( origin, org );
		VectorSet( angles, 0, yaw, 0 );
		ent->s.eFlags &= ~EF_NODRAW;
		ent->svFlags &= ~SVF_NOCLIENT;
		ent->contents = COOP_ATST_CONTENTS;
		ent->takedamage = qtrue;
		ent->health = health;
		G_SetOrigin( ent, org );
		G_SetAngles( ent, angles );
		gi.linkentity( ent );
	}
}

static void G_CoopCmd_UseRelease( void ) {		// host
	const int n = atoi( gi.argv( 2 ) );
	if ( g_coopMode != COOP_MODE_HOST || n < MAX_CLIENTS || n >= ENTITYNUM_WORLD || !PInUse( n ) || !G_CoopClaimable( &g_entities[n] ) ) {
		return;
	}
	gentity_t *ent = &g_entities[n];
	vec3_t origin;
	VectorSet( origin, atof( gi.argv( 3 ) ), atof( gi.argv( 4 ) ), atof( gi.argv( 5 ) ) );
	G_CoopUseThingBack( ent, origin, atof( gi.argv( 6 ) ), atoi( gi.argv( 7 ) ) );
	gi.Printf( "COOP: the partner gave %d (%s) back\n", n, ent->classname );
}

// ---------------------------------------------------------------- claims, saves and a guest who leaves

// host: a map entity the guest has by a claim (a vehicle it rides, a gun, camera or AT-ST it uses)
qboolean G_CoopClaimedByPartner( const gentity_t *ent ) {
	const int n = ent->s.number;
	return (qboolean)( g_coopMode == COOP_MODE_HOST && n >= MAX_CLIENTS && n < ENTITYNUM_WORLD && g_coopVehLost[n]
		&& !G_CoopOwnsEnt( ent ) && ( G_CoopClaimable( ent ) || ( ent->client && ent->m_pVehicle ) ) );
}

void G_CoopVehiclePartnerGone( void ) {
	g_coopPartnerGoneAt = level.time;
}

// host, G_Coop_FreeEntity: the guest left (link down, a new map for it) while it had a claimed map entity:
// it comes back as after a release instead of going with the guest (the AT-ST stood hidden for good).
// The link may still count as up in that pass, hence the stamp.
static qboolean G_CoopTakeBackOnLoss( gentity_t *ent ) {
	if ( !G_CoopClaimedByPartner( ent ) || ( G_CoopPartnerInWorld() && g_coopPartnerGoneAt != level.time ) ) {
		return qfalse;
	}
	if ( G_CoopClaimable( ent ) ) {
		G_CoopUseThingBack( ent, ent->currentOrigin, ent->currentAngles[YAW], ent->health > 0 ? ent->health : 1 );
	} else {
		G_CoopVehicleBack( ent );
	}
	gi.Printf( "COOP: the partner left, %d (%s) is ours again\n", ent->s.number, ent->classname );
	return qtrue;
}

// WriteGEntities, the copy of a claimed one it writes: saved as the host's, as after a release
void G_CoopSaveClaimed( gentity_t *copy ) {
	if ( !G_CoopClaimedByPartner( &g_entities[copy->s.number] ) ) {
		return;
	}
	if ( G_CoopIsAtst( copy ) ) {
		copy->s.eFlags &= ~EF_NODRAW;
		copy->svFlags &= ~SVF_NOCLIENT;
		copy->contents = COOP_ATST_CONTENTS;
		copy->takedamage = qtrue;
		if ( copy->health <= 0 ) {
			copy->health = 1;
		}
	}
	if ( copy->m_pVehicle ) {
		copy->owner = NULL;
		copy->s.m_iVehicleNum = 0;
		copy->s.loopSound = 0;
	}
	gi.Printf( "COOP: saving %d (%s), which the partner has, as ours\n", copy->s.number, copy->classname );
}

// a loaded game: no claims, and no vehicle has the partner's puppet (not in the save) as its pilot
void G_CoopVehicleLoaded( void ) {
	memset( g_coopVehClaimed, 0, sizeof( g_coopVehClaimed ) );
	memset( g_coopVehLost, 0, sizeof( g_coopVehLost ) );
	g_coopUseNum = g_coopVehBoardNext = g_coopVehSpare = 0;
	g_coopPartnerGoneAt = -1;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !PInUse( i ) || !ent->m_pVehicle || ent->m_pVehicle->m_pPilot != &g_entities[1] ) {
			continue;
		}
		ent->m_pVehicle->m_pPilot = NULL;
		if ( ent->s.m_iVehicleNum == 2 ) {
			ent->s.m_iVehicleNum = 0;
		}
		gi.Printf( "COOP: loaded vehicle %d had the partner as its pilot, empty now\n", i );
	}
}

void G_CoopUseFrame( void ) {		// guest, every frame
	if ( !g_coopUseNum || !PInUse( g_coopUseNum ) || !g_entities[0].client ) {
		g_coopUseNum = 0;
		return;
	}
	gentity_t *ent = &g_entities[g_coopUseNum];
	if ( G_CoopOnThing( &g_entities[0], ent ) ) {
		g_coopUseIdle = level.time;
	} else if ( level.time - g_coopUseIdle > COOP_USE_SETTLE_MS ) {
		G_CoopUseBack( ent );
	}
}

// ---------------------------------------------------------------- testing

void G_CoopVehicles_f( void ) {
	for ( int i = 0; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !PInUse( i ) || !ent->client || !ent->m_pVehicle ) {
			continue;
		}
		const gentity_t *pilot = (gentity_t *)ent->m_pVehicle->m_pPilot;
		gi.Printf( "COOP: veh %d %s owner %d pilot %d health %d speed %.0f at %.0f %.0f %.0f\n", i, ent->NPC_type, G_CoopOwner( ent ),
			pilot ? pilot->s.number : -1, ent->health, ent->client->ps.speed,
			ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2] );
	}
	for ( int i = 0; i < MAX_CLIENTS; i++ ) {
		const gentity_t *p = &g_entities[i];
		if ( PInUse( i ) && p->client ) {
			gi.Printf( "COOP: player %d in vehicle %d at %.0f %.0f %.0f anim %d\n", i, p->s.m_iVehicleNum,
				p->currentOrigin[0], p->currentOrigin[1], p->currentOrigin[2], p->client->ps.legsAnim );
		}
	}
}

// console: coop_board <ent> - board it as the use key does; coop_board off - get off
void G_CoopBoard_f( void ) {
	gentity_t *player = &g_entities[0];
	if ( !player->client ) {
		return;
	}
	if ( !Q_stricmp( gi.argv( 1 ), "off" ) ) {
		gentity_t *veh = player->s.m_iVehicleNum ? &g_entities[player->s.m_iVehicleNum] : NULL;
		const bool ok = veh && veh->m_pVehicle && veh->m_pVehicle->m_pVehicleInfo->Eject( veh->m_pVehicle, player, qtrue );
		gi.Printf( "COOP: get off: %d\n", ok );
		return;
	}
	gentity_t *veh = G_CoopFindEnt( gi.argv( 1 ), atoi( gi.argv( 2 ) ) );
	if ( !veh || !veh->m_pVehicle ) {
		gi.Printf( "COOP: board %s: no vehicle\n", gi.argv( 1 ) );
		return;
	}
	const bool ok = veh->m_pVehicle->m_pVehicleInfo->Board( veh->m_pVehicle, player );
	gi.Printf( "COOP: board %d: %d\n", veh->s.number, ok );
}
