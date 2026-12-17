#pragma once
// Coop: vehicles for both players (g_coop_vehicle.cpp). Whoever boards one runs it from then on.
#include "../game/coop_shared.h"

// replication (g_coop.cpp): a vehicle's NPC type goes out as "$name"
void		G_CoopVehicleMarkExtra( const gentity_t *ent, coopEntExtra_t *out );
const coopEntExtra_t *G_CoopVehicleExtra( const coopEntExtra_t *ex, coopEntExtra_t *copy );	// the "$" off again
void		G_CoopVehicleCreate( gentity_t *ent );					// replica NPC, before NPC_ParseParms
void		G_CoopVehicleInit( gentity_t *ent );					// ...and after it
void		G_CoopVehicleApplied( gentity_t *ent );					// after a snapshot of the partner's vehicle
qboolean	G_CoopVehicleKeep( int num );							// we took it over: the old owner's snapshot is stale
qboolean	G_CoopVehicleKeepOnFree( int num );						// ...and so is its removal
void		G_CoopVehicleReset( int num );							// a new entity in this slot

qboolean	G_CoopVehicleBoard( gentity_t *veh, gentity_t *rider );	// Board(): qfalse = this player may not now
void		G_CoopVehicleEjected( gentity_t *veh, const gentity_t *rider );	// Eject(): the guest's goes back
qboolean	G_CoopClaimUse( gentity_t *self, gentity_t *activator );	// GEntity_UseFunc: guns, cameras, AT-ST
void		G_CoopUseFrame( void );									// guest, every frame
qboolean	G_CoopClaimedByPartner( const gentity_t *ent );		// host: the guest has this map entity by a claim
void		G_CoopSaveClaimed( gentity_t *copy );					// WriteGEntities: such a one is saved as ours
void		G_CoopVehiclePartnerGone( void );						// G_Coop_FreeEntity: the guest's puppet goes
void		G_CoopVehicleLoaded( void );							// G_CoopAfterLoad: no claims, no puppet pilots
qboolean	G_CoopVehicleCommand( const char *name );				// "vclaim", "vneed", "vdeny", "vboard" from the partner
void		G_CoopVehicleRunReplica( gentity_t *ent );				// G_CoopRunReplica, client entities

void		G_CoopVehicles_f( void );								// console: coop_veh
void		G_CoopBoard_f( void );									// console: coop_board <ent> / coop_board off
