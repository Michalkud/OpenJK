// Coop (2 players), Jedi Academy: death and respawn next to the partner, the guest's carried state
// (loadout over deaths of both, loads and joins), saves. Port of the core of codeJK2/game/g_coop_life.cpp.
#include "g_local.h"
#include "b_local.h"
#include "g_functions.h"
#include "../cgame/cg_local.h"
#include "Q3_Interface.h"
#include "wp_saber.h"
#include "g_coop.h"
#include "g_coop_track.h"
#include "g_coop_life.h"
#include "g_coop_vehicle.h"

extern vec3_t		playerMins, playerMaxs;
extern qboolean		stop_icarus;
extern int			killPlayerTimer;
extern bool			in_camera;
extern SavedGameJustLoaded_e	g_eSavedGameJustLoaded;
extern void			respawn( gentity_t *ent );
extern void			SetClientViewAngle( gentity_t *ent, vec3_t angle );
extern void			G_RemoveWeaponModels( gentity_t *ent );
extern void			G_ChangePlayerModel( gentity_t *ent, const char *newModel );
extern void			G_ChangeMap( const char *mapname, const char *spawntarget, qboolean hub );
extern void			CG_ChangeWeapon( int num );
extern int			G_CoopPortalCount( int entNum );				// g_coop.cpp
extern void			G_CoopSetSavedPortalCount( int entNum, int count );

#define COOP_BOTH_DEAD_MS		3000
#define COOP_P2STATE_MS			2000
#define COOP_RESPAWN_SHIELD_MS	3000	// a revived player stands up next to the partner, maybe in a fire lane
#define COOP_SPOT_WAIT_MS		20000	// no free spot next to the partner: then onto it
#define COOP_NEAR_RETRY_MS		5000
#define COOP_STATE_WAIT_MS		15000	// guest: no answer to p2need: report our own state again after this
#define COOP_STATE_CVAR			"coop_p2state"
#define COOP_PORTAL_CVAR		"coop_portals"
#define COOP_PORTAL_CHARS		1000

static cvar_t	*coop_respawnDelay;
static int		g_coopDeathTime;		// level.time our player died, 0 alive
static int		g_coopBothDeadTime;
static qboolean	g_coopReloading;
static int		g_coopLastCountdown;
static int		g_coopShieldUntil;
static int		g_coopNextState;
static qboolean	g_coopArrived;
static qboolean	g_coopNearPending;		// guest: the host asked us to come next to it
static int		g_coopNearUntil;
static qboolean	g_coopNeedState;		// guest: came in with "map", not with its own carried state
static qboolean	g_coopNeedSent;
static int		g_coopNeedSentAt;
static qboolean	g_coopHeldChange;		// host: a level change asked while our player lay dead
static char		g_coopHeldMap[MAX_QPATH];
static char		g_coopHeldSpawn[MAX_QPATH];
static qboolean	g_coopHeldHub;

void G_CoopLifeInit( void ) {
	coop_respawnDelay = gi.cvar( "coop_respawnDelay", "10", CVAR_ARCHIVE );
	g_coopDeathTime = 0;
	g_coopBothDeadTime = 0;
	g_coopReloading = qfalse;
	g_coopLastCountdown = -1;
	g_coopShieldUntil = 0;
	g_coopNextState = 0;
	g_coopArrived = qfalse;
	g_coopNearPending = qfalse;
	g_coopNeedSent = qfalse;
	g_coopHeldChange = qfalse;
	g_coopNeedState = qfalse;
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	char carried[16];
	gi.Cvar_VariableStringBuffer( "playersave", carried, sizeof( carried ) );
	if ( g_coopMode == COOP_MODE_GUEST ) {
		g_coopNeedState = (qboolean)( !carried[0] );
		return;
	}
	// the host keeps the guest's last state and the areaportal counts, and its saves carry them
	// (CVAR_SAVEGAME cvars, no change of the save format)
	gi.cvar( COOP_STATE_CVAR, "", CVAR_SAVEGAME );
	gi.cvar( COOP_PORTAL_CVAR, "", CVAR_SAVEGAME );
	if ( g_eSavedGameJustLoaded == eNO && !carried[0] ) {
		gi.cvar_set( COOP_STATE_CVAR, "" );		// a fresh start, not a level change and not a load
	}
}

// ---------------------------------------------------------------- the player's state as text
// health armor weapons items weapon battery forceKnown force forceMax regenRate regenAmount styles style
// saber0 color0 saber1 color1, then ammo, inventory and force levels. A saber "-" means: keep your own.

static void G_CoopFormatState( const gentity_t *ent, qboolean ownSaber, char *out, int size ) {
	const playerState_t *ps = &ent->client->ps;
	const char *name[2] = { "-", "-" };
	for ( int i = 0; i < 2 && ownSaber; i++ ) {
		name[i] = ( ps->saber[i].name && ps->saber[i].name[0] && ( i == 0 || ps->dualSabers ) ) ? ps->saber[i].name : "none";
	}
	int weapons = ps->stats[STAT_WEAPONS], weapon = ps->weapon;
	if ( ( ps->eFlags & EF_LOCKED_TO_WEAPON ) && ent->owner ) {	// on an emplaced gun: the weapon kept for us
		weapons &= ~( 1 << WP_EMPLACED_GUN );
		weapon = ent->owner->s.weapon;
	}
	Com_sprintf( out, size, "%d %d %d %d %d %d %d %d %d %d %d %d %d %s %d %s %d",
		ent->health, ps->stats[STAT_ARMOR], weapons, ps->stats[STAT_ITEMS], weapon, ps->batteryCharge,
		ps->forcePowersKnown, ps->forcePower, ps->forcePowerMax, ps->forcePowerRegenRate, ps->forcePowerRegenAmount,
		ps->saberStylesKnown, ps->saberAnimLevel, name[0], (int)ps->saber[0].blade[0].color, name[1], (int)ps->saber[1].blade[0].color );
	for ( int i = 0; i < AMMO_MAX; i++ ) {
		Q_strcat( out, size, va( " %d", ps->ammo[i] ) );
	}
	for ( int i = 0; i < INV_MAX; i++ ) {
		Q_strcat( out, size, va( " %d", ps->inventory[i] ) );
	}
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		Q_strcat( out, size, va( " %d", ps->forcePowerLevel[i] ) );
	}
}

static void G_CoopPrintState( const char *what, const gentity_t *ent ) {
	const playerState_t *ps = &ent->client->ps;
	char force[NUM_FORCE_POWERS + 1];
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		force[i] = (char)( '0' + Com_Clampi( 0, 9, ps->forcePowerLevel[i] ) );
	}
	force[NUM_FORCE_POWERS] = 0;
	int ammo = 0;
	for ( int i = 0; i < AMMO_MAX; i++ ) {
		ammo += ps->ammo[i];
	}
	gi.Printf( "COOP: %s: health %d armor %d weapons 0x%x held %d ammo %d force %s saber %s color %d\n", what, ent->health,
		ps->stats[STAT_ARMOR], ps->stats[STAT_WEAPONS], ps->weapon, ammo, force,
		ps->saber[0].name ? ps->saber[0].name : "-", (int)ps->saber[0].blade[0].color );
}

// the weapon in the hand is a Ghoul2 model on the body, a saber also an entity of its own
static void G_CoopWeaponModels( gentity_t *ent ) {
	playerState_t *ps = &ent->client->ps;
	G_RemoveWeaponModels( ent );
	if ( ps->stats[STAT_WEAPONS] & ( 1 << WP_SABER ) ) {
		WP_SaberInitBladeData( ent );
		ps->SaberDeactivate();
	}
	if ( ps->weapon == WP_SABER ) {
		WP_SaberAddG2SaberModels( ent );
	} else if ( ps->weapon > WP_NONE && ps->weapon < WP_NUM_WEAPONS && weaponData[ps->weapon].weaponMdl[0] ) {
		G_CreateG2AttachedWeaponModel( ent, weaponData[ps->weapon].weaponMdl, ent->handRBolt, 0 );
	}
	ps->weaponstate = WEAPON_READY;
	ps->weaponTime = 0;
	CG_ChangeWeapon( ps->weapon );	// our next usercmd asks for it
}

static qboolean G_CoopApplyState( gentity_t *ent, const char *text ) {
	playerState_t *ps = &ent->client->ps;
	char buf[MAX_STRING_CHARS];
	Q_strncpyz( buf, text, sizeof( buf ) );
	const char *tok[17 + AMMO_MAX + INV_MAX + NUM_FORCE_POWERS];
	int n = 0;
	for ( char *t = strtok( buf, " " ); t && n < (int)ARRAY_LEN( tok ); t = strtok( NULL, " " ) ) {
		tok[n++] = t;
	}
	if ( n != (int)ARRAY_LEN( tok ) ) {
		gi.Printf( "COOP: bad player state (%d values)\n", n );
		return qfalse;
	}
	int i = 0;
	const int health = atoi( tok[i++] );
	ent->health = ps->stats[STAT_HEALTH] = health > 0 ? health : ps->stats[STAT_MAX_HEALTH];
	ps->stats[STAT_ARMOR] = atoi( tok[i++] );
	ps->stats[STAT_WEAPONS] = atoi( tok[i++] );
	ps->stats[STAT_ITEMS] = atoi( tok[i++] );
	ps->weapon = atoi( tok[i++] );
	ps->batteryCharge = atoi( tok[i++] );
	ps->forcePowersKnown = atoi( tok[i++] );
	ps->forcePower = atoi( tok[i++] );
	ps->forcePowerMax = atoi( tok[i++] );
	ps->forcePowerRegenRate = atoi( tok[i++] );
	ps->forcePowerRegenAmount = atoi( tok[i++] );
	ps->saberStylesKnown = atoi( tok[i++] );
	const int style = atoi( tok[i++] );
	for ( int s = 0; s < 2; s++ ) {
		const char *name = tok[i++];
		const int color = atoi( tok[i++] );
		if ( !strcmp( name, "-" ) ) {
			continue;
		}
		if ( !Q_stricmp( name, "none" ) ) {
			if ( s == 1 ) {
				ps->dualSabers = qfalse;
			}
			continue;
		}
		if ( !ps->saber[s].name || Q_stricmp( ps->saber[s].name, name ) ) {
			WP_SaberParseParms( name, &ps->saber[s] );
		}
		if ( s == 1 ) {
			ps->dualSabers = qtrue;
		}
		for ( int b = 0; b < MAX_BLADES; b++ ) {
			ps->saber[s].blade[b].color = (saber_colors_t)color;
		}
	}
	for ( int a = 0; a < AMMO_MAX; a++ ) {
		ps->ammo[a] = atoi( tok[i++] );
	}
	for ( int a = 0; a < INV_MAX; a++ ) {
		ps->inventory[a] = atoi( tok[i++] );
	}
	for ( int a = 0; a < NUM_FORCE_POWERS; a++ ) {
		ps->forcePowerLevel[a] = atoi( tok[i++] );
	}
	if ( ps->weapon < WP_NONE || ps->weapon >= WP_NUM_WEAPONS || !( ps->stats[STAT_WEAPONS] & ( 1 << ps->weapon ) ) ) {
		ps->weapon = WP_NONE;
	}
	ps->saberAnimLevel = style;
	G_CoopWeaponModels( ent );
	ps->saberAnimLevel = cg.saberAnimLevelPending = style;
	return qtrue;
}

// ---------------------------------------------------------------- a spot next to the partner

static qboolean G_CoopInHurt( const vec3_t spot ) {
	vec3_t mins, maxs;
	VectorAdd( spot, playerMins, mins );
	VectorAdd( spot, playerMaxs, maxs );
	gentity_t *list[MAX_GENTITIES];
	const int num = gi.EntitiesInBox( mins, maxs, list, MAX_GENTITIES );
	for ( int i = 0; i < num; i++ ) {
		if ( list[i]->classname && !Q_stricmp( list[i]->classname, "trigger_hurt" ) && !( list[i]->svFlags & SVF_INACTIVE ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

// a place for a standing player near org: no wall between, floor under it, room for the box, no body, no hurt
static qboolean G_CoopFindSpot( gentity_t *ent, const gentity_t *partner, vec3_t out ) {
	static const float dists[] = { 48, 72, 104, 144 };
	static const float yaws[] = { 180, 135, 225, 90, 270, 45, 315, 0 };	// behind the partner first
	vec3_t org;
	VectorCopy( partner->currentOrigin, org );
	org[2] += 2;
	const qboolean linked = ent->linked;
	gi.unlinkentity( ent );
	qboolean found = qfalse;
	for ( size_t d = 0; d < ARRAY_LEN( dists ) && !found; d++ ) {
		for ( size_t a = 0; a < ARRAY_LEN( yaws ) && !found; a++ ) {
			const float yaw = DEG2RAD( partner->client->ps.viewangles[YAW] + yaws[a] );
			vec3_t over = { org[0] + cosf( yaw ) * dists[d], org[1] + sinf( yaw ) * dists[d], org[2] + 16 };
			vec3_t from = { org[0], org[1], org[2] + 16 };
			trace_t tr;
			gi.trace( &tr, from, playerMins, playerMaxs, over, partner->s.number, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
			if ( tr.startsolid || tr.allsolid || tr.fraction < 1.0f ) {
				continue;
			}
			vec3_t down = { over[0], over[1], org[2] - 64 };
			gi.trace( &tr, over, playerMins, playerMaxs, down, ent->s.number, MASK_PLAYERSOLID | CONTENTS_LAVA | CONTENTS_SLIME, G2_NOCOLLIDE, 0 );
			if ( tr.startsolid || tr.allsolid || tr.fraction >= 1.0f || tr.plane.normal[2] < MIN_WALK_NORMAL
				|| ( tr.contents & ( CONTENTS_LAVA | CONTENTS_SLIME | CONTENTS_BODY ) ) ) {
				continue;
			}
			if ( G_CoopInHurt( tr.endpos ) ) {
				continue;
			}
			VectorCopy( tr.endpos, out );
			found = qtrue;
		}
	}
	if ( linked ) {
		gi.linkentity( ent );
	}
	return found;
}

static void G_CoopMoveTo( gentity_t *ent, const vec3_t spot, const gentity_t *partner ) {
	gi.unlinkentity( ent );
	VectorCopy( spot, ent->client->ps.origin );
	VectorCopy( spot, ent->currentOrigin );
	VectorClear( ent->client->ps.velocity );
	ent->client->ps.eFlags ^= EF_TELEPORT_BIT;
	vec3_t angles = { 0, partner->client->ps.viewangles[YAW], 0 };
	SetClientViewAngle( ent, angles );
	PlayerStateToEntityState( &ent->client->ps, &ent->s );
	gi.linkentity( ent );
	gi.Printf( "COOP: moved next to the partner (%.0f %.0f %.0f), it is at (%.0f %.0f %.0f)\n", spot[0], spot[1], spot[2],
		partner->currentOrigin[0], partner->currentOrigin[1], partner->currentOrigin[2] );
}

// ---------------------------------------------------------------- death and respawn

static gentity_t *G_CoopPartner( void ) {
	gentity_t *partner = &g_entities[1];
	return ( G_CoopPartnerInWorld() && PInUse( 1 ) && partner->client ) ? partner : NULL;
}

qboolean G_CoopPartnerAlive( void ) {
	const gentity_t *partner = G_CoopPartner();
	return (qboolean)( partner && partner->health > 0 );
}

qboolean G_CoopRespawnShield( const gentity_t *targ, int dflags, int mod ) {
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && targ->s.number == 0 && level.time < g_coopShieldUntil
		&& !( dflags & DAMAGE_NO_PROTECTION ) && mod != MOD_CRUSH );	// a mover would stay blocked by us
}

static void G_CoopRevive( gentity_t *ent, const vec3_t spot, const gentity_t *partner ) {
	gclient_t *cl = ent->client;
	if ( cl->dismembered || ( ent->flags & FL_DISINTEGRATED ) ) {
		char state[MAX_STRING_CHARS];		// a new body also takes the sabers from our cvars: keep what we had
		ent->health = 100;
		G_CoopFormatState( ent, qtrue, state, sizeof( state ) );
		G_ChangePlayerModel( ent, ent->NPC_type ? ent->NPC_type : "player" );
		G_CoopApplyState( ent, state );
		cl->dismembered = qfalse;
	}
	ent->flags &= ~( FL_DISINTEGRATED | FL_NO_KNOCKBACK );
	ent->health = cl->ps.stats[STAT_HEALTH] = cl->ps.stats[STAT_MAX_HEALTH];
	cl->ps.stats[STAT_ARMOR] = 0;
	cl->ps.pm_type = PM_NORMAL;
	cl->ps.pm_flags &= ~PMF_SLOW_MO_FALL;
	cl->ps.eFlags &= ~EF_NODRAW;
	cl->ps.friction = 6;
	cl->ps.forcePower = cl->ps.forcePowerMax;
	cl->ps.forcePowersActive = 0;
	cl->ps.forceGripEntityNum = cl->ps.forceDrainEntityNum = ENTITYNUM_NONE;
	cl->ps.saberLockEnemy = ENTITYNUM_NONE;
	ent->s.powerups = 0;
	memset( cl->ps.powerups, 0, sizeof( cl->ps.powerups ) );
	ent->enemy = NULL;
	ent->takedamage = qtrue;
	ent->contents = CONTENTS_BODY;
	ent->clipmask = MASK_PLAYERSOLID;
	ent->e_DieFunc = dieF_player_die;
	VectorCopy( playerMins, ent->mins );
	VectorCopy( playerMaxs, ent->maxs );
	if ( cl->ps.stats[STAT_WEAPONS] & ( 1 << WP_SABER ) ) {
		// the death dropped or freed the saber entity: a new one, as ClientSpawn makes it
		const int saberNum = cl->ps.saberEntityNum;
		if ( saberNum > 0 && saberNum < ENTITYNUM_WORLD && g_entities[saberNum].inuse && g_entities[saberNum].owner == ent ) {
			G_FreeEntity( &g_entities[saberNum] );
		}
		cl->ps.saberEntityNum = ENTITYNUM_NONE;
		cl->ps.saberInFlight = qfalse;
	}
	if ( cl->ps.weapon <= WP_NONE || cl->ps.weapon >= WP_NUM_WEAPONS || !( cl->ps.stats[STAT_WEAPONS] & ( 1 << cl->ps.weapon ) ) ) {
		for ( int w = WP_SABER; w < WP_NUM_WEAPONS; w++ ) {	// the dead hold none: the saber, else the first gun
			if ( cl->ps.stats[STAT_WEAPONS] & ( 1 << w ) ) {
				cl->ps.weapon = w;
				break;
			}
		}
	}
	ent->s.weapon = cl->ps.weapon;
	G_CoopWeaponModels( ent );
	cl->ps.legsAnimTimer = cl->ps.torsoAnimTimer = 0;
	NPC_SetAnim( ent, SETANIM_BOTH, BOTH_STAND2, SETANIM_FLAG_OVERRIDE );
	stop_icarus = qfalse;
	killPlayerTimer = 0;
	cg.missionStatusDeadTime = 0;
	if ( level.dmState == DM_DEATH ) {
		level.dmState = DM_AUTO;	// SP never leaves the death music, a death always reloads there
	}
	G_CoopMoveTo( ent, spot, partner );
	g_coopShieldUntil = level.time + COOP_RESPAWN_SHIELD_MS;
	g_coopDeathTime = 0;
	CG_CenterPrint( "", SCREEN_HEIGHT / 4 );
	gi.Printf( "COOP: respawned next to the partner\n" );
	G_CoopPrintState( "after the respawn", ent );
}

// force: don't wait for a free spot (a cutscene or a held level change needs us alive)
static qboolean G_CoopTryRevive( gentity_t *ent, qboolean force ) {
	gentity_t *partner = G_CoopPartner();
	// look with the standing box the revive gives us, not the corpse's
	vec3_t spot, mins, maxs;
	VectorCopy( ent->mins, mins );
	VectorCopy( ent->maxs, maxs );
	VectorCopy( playerMins, ent->mins );
	VectorCopy( playerMaxs, ent->maxs );
	const qboolean found = G_CoopFindSpot( ent, partner, spot );
	VectorCopy( mins, ent->mins );
	VectorCopy( maxs, ent->maxs );
	if ( !found ) {
		if ( !force && level.time - g_coopDeathTime < coop_respawnDelay->integer * 1000 + COOP_SPOT_WAIT_MS ) {
			return qfalse;
		}
		gi.Printf( "COOP: no free spot next to the partner, respawning onto it\n" );
		VectorCopy( partner->currentOrigin, spot );
	}
	G_CoopRevive( ent, spot, partner );
	return qtrue;
}

qboolean G_CoopRespawnThink( gentity_t *ent ) {
	if ( ent->s.number != 0 || g_coopMode == COOP_MODE_SOLO || !G_CoopPartnerInWorld() ) {
		g_coopDeathTime = 0;
		return qfalse;
	}
	const gentity_t *partner = G_CoopPartner();
	if ( !g_coopDeathTime ) {
		g_coopDeathTime = level.time;
		g_coopLastCountdown = -1;
		gi.Printf( "COOP: our player died, the partner %s (health %d)\n",
			G_CoopPartnerAlive() ? "lives" : partner ? "is dead" : "is coming in", partner ? partner->health : -1 );
	}
	if ( !partner ) {
		return qtrue;		// it is just coming in
	}
	if ( partner->health <= 0 ) {
		// both dead: the host reloads the last save, the guest follows its map
		if ( !g_coopBothDeadTime ) {
			g_coopBothDeadTime = level.time;
			gi.Printf( "COOP: both players are dead%s\n", g_coopMode == COOP_MODE_HOST ? ", reloading" : ", waiting for the host" );
			CG_CenterPrint( "Oba jste padli", SCREEN_HEIGHT / 4 );
		}
		if ( g_coopMode == COOP_MODE_HOST && !g_coopReloading && level.time - g_coopBothDeadTime > COOP_BOTH_DEAD_MS ) {
			g_coopReloading = qtrue;
			respawn( ent );
		}
		return qtrue;
	}
	g_coopBothDeadTime = 0;
	const int left = ( g_coopDeathTime + coop_respawnDelay->integer * 1000 - level.time + 999 ) / 1000;
	if ( left > 0 ) {
		if ( left != g_coopLastCountdown ) {
			g_coopLastCountdown = left;
			CG_CenterPrint( va( "Ozivis se za %d", left ), SCREEN_HEIGHT / 4 );
		}
		return qtrue;
	}
	if ( !G_CoopTryRevive( ent, qfalse ) && g_coopLastCountdown != -2 ) {
		g_coopLastCountdown = -2;
		CG_CenterPrint( "Ceka se na volne misto u partnera", SCREEN_HEIGHT / 4 );
		gi.Printf( "COOP: respawn waits: no free spot next to the partner\n" );
	}
	return qtrue;
}

// SP drops a level change asked while the player is dead; in coop it waits for the respawn
qboolean G_CoopHoldLevelChange( const char *mapname, const char *spawntarget, qboolean hub ) {
	if ( g_coopMode != COOP_MODE_HOST || !mapname || !G_CoopPartnerAlive() ) {
		return qfalse;
	}
	Q_strncpyz( g_coopHeldMap, mapname, sizeof( g_coopHeldMap ) );
	Q_strncpyz( g_coopHeldSpawn, spawntarget ? spawntarget : "", sizeof( g_coopHeldSpawn ) );
	g_coopHeldHub = hub;
	g_coopHeldChange = qtrue;
	gi.Printf( "COOP: level change to %s waits for our player's respawn\n", mapname );
	return qtrue;
}

// a level change carried our state while we were dead
void G_CoopSpawnedPlayer( gentity_t *ent ) {
	if ( g_coopMode == COOP_MODE_SOLO || ent->s.number != 0 || ent->health > 0 ) {
		return;
	}
	gi.Printf( "COOP: came into the level dead, alive again\n" );
	ent->health = ent->client->ps.stats[STAT_HEALTH] = ent->client->ps.stats[STAT_MAX_HEALTH];
}

// ---------------------------------------------------------------- saves

qboolean G_CoopSaveEnt( const gentity_t *ent ) {
	// not the partner's puppet, missiles, saber (solo: always qtrue); a map entity the partner only claimed is ours
	return (qboolean)( G_CoopOwnsEnt( ent ) || G_CoopClaimedByPartner( ent ) );
}

// the guest gets the open areaportals from our counts, which a loaded game does not have: note them
void G_CoopBeforeSave( void ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	char text[COOP_PORTAL_CHARS] = "";
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		if ( PInUse( i ) && G_CoopPortalCount( i ) ) {
			Q_strcat( text, sizeof( text ), va( "%d:%d ", i, G_CoopPortalCount( i ) ) );
		}
	}
	gi.cvar_set( COOP_PORTAL_CVAR, text );
}

void G_CoopAfterLoad( qboolean qbAutosave ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	G_CoopVehicleLoaded();
	// pointers to the partner's puppet, which is not in the save
	const gentity_t *puppet = &g_entities[1];
	int dropped = 0;
	for ( int i = 0; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !PInUse( i ) ) {
			continue;
		}
		gentity_t **refs[] = { &ent->enemy, &ent->lastEnemy, &ent->owner, &ent->activator };
		for ( size_t r = 0; r < ARRAY_LEN( refs ); r++ ) {
			if ( *refs[r] == puppet ) {
				*refs[r] = NULL;
				dropped++;
			}
		}
		if ( ent->client && ent->client->leader == puppet ) {
			ent->client->leader = NULL;
			dropped++;
		}
	}
	if ( !qbAutosave && g_coopMode == COOP_MODE_HOST ) {	// an autosave loads the map anew, as the engine's counts
		char text[COOP_PORTAL_CHARS];
		gi.Cvar_VariableStringBuffer( COOP_PORTAL_CVAR, text, sizeof( text ) );
		for ( const char *t = text; t && *t; ) {
			int num, count;
			if ( sscanf( t, "%d:%d", &num, &count ) == 2 && num >= MAX_CLIENTS && num < MAX_GENTITIES ) {
				G_CoopSetSavedPortalCount( num, count );
				gi.Printf( "COOP: areaportal count %d of entity %d from the save\n", count, num );
			}
			t = strchr( t, ' ' );
			t = t ? t + 1 : NULL;
		}
	}
	gi.Printf( "COOP: loaded a game (%d pointers to the partner dropped)\n", dropped );
}

// ---------------------------------------------------------------- the guest's state (the host keeps it)

static void G_CoopSendState( const char *cmd, const gentity_t *ent, qboolean ownSaber ) {
	char state[MAX_STRING_CHARS - 64];
	G_CoopFormatState( ent, ownSaber, state, sizeof( state ) );
	G_CoopSend( "%s \"%s\"", cmd, state );
}

static void G_CoopCmd_P2State( void ) {		// host
	if ( g_coopMode == COOP_MODE_HOST ) {
		gi.cvar_set( COOP_STATE_CVAR, gi.argv( 2 ) );
	}
}

static void G_CoopCmd_P2Need( void ) {		// host: the guest came in without its state
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	char state[MAX_STRING_CHARS];
	gi.Cvar_VariableStringBuffer( COOP_STATE_CVAR, state, sizeof( state ) );
	if ( state[0] ) {
		gi.Printf( "COOP: player 2 gets its saved state\n" );
		G_CoopSend( "p2restore \"%s\"", state );
	} else if ( g_entities[0].client && g_entities[0].health > 0 ) {
		gi.Printf( "COOP: player 2 gets a copy of our weapons and Force, with its own saber\n" );
		G_CoopSendState( "p2restore", &g_entities[0], qfalse );
	} else {
		gi.Printf( "COOP: no state for player 2, it keeps what it spawned with\n" );
		G_CoopSend( "p2restore \"\"" );
	}
}

static void G_CoopCmd_P2Restore( void ) {	// guest
	gentity_t *self = &g_entities[0];
	if ( g_coopMode != COOP_MODE_GUEST || !self->client ) {
		return;
	}
	g_coopNeedState = qfalse;
	const char *state = gi.argv( 2 );
	if ( state[0] && self->health > 0 && G_CoopApplyState( self, state ) ) {
		G_CoopPrintState( "state restored from the host", self );
	}
}

static void G_CoopCmd_Near( void ) {		// guest
	if ( g_coopMode == COOP_MODE_GUEST ) {
		g_coopNearPending = qtrue;
		g_coopNearUntil = 0;
	}
}

// guest: just came in, go stand next to the host once its world is here
static void G_CoopNearFrame( gentity_t *self ) {
	const gentity_t *partner = G_CoopPartner();
	if ( !gi.Coop_WorldSynced || !gi.Coop_WorldSynced() || !partner || self->health <= 0 ) {
		return;
	}
	if ( in_camera ) {
		return;
	}
	if ( !g_coopNearUntil ) {
		g_coopNearUntil = level.time + COOP_NEAR_RETRY_MS;
	}
	const float dist = Distance( self->currentOrigin, partner->currentOrigin );
	if ( dist >= 40 && dist <= 128 ) {
		g_coopNearPending = qfalse;
		gi.Printf( "COOP: already next to the partner (%.0f away)\n", dist );
		return;
	}
	vec3_t spot;
	if ( G_CoopFindSpot( self, partner, spot ) ) {
		g_coopNearPending = qfalse;
		G_CoopMoveTo( self, spot, partner );
	} else if ( level.time >= g_coopNearUntil && partner->health > 0 ) {
		g_coopNearPending = qfalse;
		gi.Printf( "COOP: no free spot next to the partner, onto it\n" );
		G_CoopMoveTo( self, partner->currentOrigin, partner );
	}
}

void G_CoopLifeFrame( void ) {
	gentity_t *self = &g_entities[0];
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	if ( !G_CoopPartnerInWorld() ) {
		g_coopArrived = qfalse;
		g_coopNeedSent = qfalse;
		g_coopNearPending = qfalse;
		g_coopBothDeadTime = 0;
		return;
	}
	if ( !self->inuse || !self->client ) {
		return;
	}
	// a cutscene returns from ClientThink before the dead branch: revive here, it needs us alive
	if ( self->health <= 0 && in_camera && G_CoopPartnerAlive() ) {
		if ( !g_coopDeathTime ) {
			g_coopDeathTime = level.time;
		}
		gi.Printf( "COOP: a cutscene holds our respawn, reviving now\n" );
		G_CoopTryRevive( self, qtrue );
	}
	if ( g_coopHeldChange && self->health > 0 && self->client->ps.pm_type != PM_DEAD && !killPlayerTimer ) {
		g_coopHeldChange = qfalse;
		gi.Printf( "COOP: we live, the held level change to %s goes on\n", g_coopHeldMap );
		G_ChangeMap( g_coopHeldMap, g_coopHeldSpawn, g_coopHeldHub );
	}
	if ( !g_coopArrived ) {
		g_coopArrived = qtrue;
		if ( g_coopMode == COOP_MODE_HOST ) {
			G_CoopSend( "near" );
		}
	}
	if ( g_coopMode != COOP_MODE_GUEST ) {
		return;
	}
	if ( g_coopNearPending ) {
		G_CoopNearFrame( self );
	}
	if ( g_coopNeedState ) {
		if ( !g_coopNeedSent ) {
			g_coopNeedSent = qtrue;
			g_coopNeedSentAt = level.time;
			gi.Printf( "COOP: came without a carried state, asking the host for it\n" );
			G_CoopSend( "p2need" );
		} else if ( level.time - g_coopNeedSentAt > COOP_STATE_WAIT_MS ) {
			g_coopNeedState = qfalse;
		}
		return;		// nothing of ours goes to the host before its copy is here
	}
	if ( level.time >= g_coopNextState && self->health > 0 ) {
		g_coopNextState = level.time + COOP_P2STATE_MS;
		G_CoopSendState( "p2state", self, qtrue );
	}
}

void G_CoopLifeCommand( const char *name ) {
	if ( !Q_stricmp( name, "p2state" ) ) {
		G_CoopCmd_P2State();
	} else if ( !Q_stricmp( name, "p2need" ) ) {
		G_CoopCmd_P2Need();
	} else if ( !Q_stricmp( name, "p2restore" ) ) {
		G_CoopCmd_P2Restore();
	} else if ( !Q_stricmp( name, "near" ) ) {
		G_CoopCmd_Near();
	} else {
		gi.Printf( "COOP: unknown game command %s\n", name );
	}
}

// console (testing): coop_state - our player's loadout in the log; coop_state exit - use the level's exit
void G_CoopState_f( void ) {
	gentity_t *self = &g_entities[0];
	if ( !Q_stricmp( gi.argv( 1 ), "exit" ) ) {
		gentity_t *exit = G_Find( NULL, FOFS( classname ), "target_level_change" );
		if ( exit ) {
			gi.Printf( "COOP: using the level's exit (%d)\n", exit->s.number );
			GEntity_UseFunc( exit, self, self );
		}
		return;
	}
	if ( self->client ) {
		G_CoopPrintState( "state", self );
		gi.Printf( "COOP: at %.0f %.0f %.0f\n", self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2] );
	}
	G_CoopTrackNow();	// the line a bug report takes (g_coop_track.cpp)
}
