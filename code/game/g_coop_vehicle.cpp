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
static int			g_coopVehBoardNext;					// guest: the spare the host made for us, 0 none
static char			g_coopVehBoardType[64];				// ...and what and where it is: the slot may still hold
static vec3_t		g_coopVehBoardOrigin;				// an older entity until the snapshot with the spare comes
static int			g_coopVehSpare;						// host: the last spare made for the partner

void G_CoopVehicleReset( int num ) {
	if ( num < MAX_CLIENTS ) {
		g_coopVehBoardNext = g_coopVehSpare = 0;	// a new map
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

qboolean G_CoopVehicleKeepOnFree( int num ) {
	return (qboolean)( g_coopVehLost[num] && level.time - g_coopVehLost[num] < COOP_VEH_STALE_MS );
}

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
