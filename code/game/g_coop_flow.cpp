// Coop (2 players), Jedi Academy: campaign progression.
//
// The guest's own engine carries its player over level changes (maptransition). What the story gives only the
// host's player (scripts set force levels on "player"), or what the guest did not choose on its own screen,
// comes from the host: once the guest is in the map, and again when the host's changes.
//   core powers (jump, speed, push, pull, sense, the saber ones): the host's levels, the story sets them
//   chosen powers (heal ... drain) and saber styles: the guest's own choice; if it has fewer than the host, the
//     host's are added until the counts match
//   weapons: the host's are added at the start of a map, unless the guest chose its own on the weapon screen
//   tier_storyinfo, tiers_complete (missions done), storyhead: the host's
#include "g_local.h"
#include "g_functions.h"
#include "g_coop.h"

#define COOP_PROGRESS_DELAY_MS	2000	// the map's start scripts run first
#define COOP_PROGRESS_MS		500

extern void target_level_change_use( gentity_t *self, gentity_t *other, gentity_t *activator );
extern weaponData_t	weaponData[];
extern ammoData_t	ammoData[];

static int	g_coopInWorldAt;		// level.time the guest came into the world, 0 = not there
static int	g_coopProgressAt;
static char	g_coopProgressSent[512];

void G_CoopFlowInit( void ) {
	g_coopInWorldAt = g_coopProgressAt = 0;
	g_coopProgressSent[0] = 0;
}

static qboolean G_CoopChosenPower( int f ) {
	return (qboolean)( f == FP_HEAL || f == FP_TELEPATHY || f == FP_GRIP || f == FP_LIGHTNING
		|| f == FP_RAGE || f == FP_PROTECT || f == FP_ABSORB || f == FP_DRAIN );
}

// "<styles> <levels...> <tier> "<tiers done>" "<storyhead>"": what counts as a change
static void G_CoopFormatProgress( const playerState_t *ps, char *out, int size ) {
	char tiers[MAX_STRING_CHARS / 4], head[64];
	gi.Cvar_VariableStringBuffer( "tiers_complete", tiers, sizeof( tiers ) );
	gi.Cvar_VariableStringBuffer( "storyhead", head, sizeof( head ) );
	int len = Com_sprintf( out, size, "%d", ps->saberStylesKnown );
	for ( int f = 0; f < NUM_FORCE_POWERS; f++ ) {
		len += Com_sprintf( out + len, size - len, " %d", ps->forcePowerLevel[f] );
	}
	Com_sprintf( out + len, size - len, " %d \"%s\" \"%s\"", gi.Cvar_VariableIntegerValue( "tier_storyinfo" ), tiers, head );
}

// host: tell the guest, if anything changed since the last time
static void G_CoopSendProgress( void ) {
	const gentity_t *host = &g_entities[0];
	if ( g_coopMode != COOP_MODE_HOST || !G_CoopPartnerInWorld() || !host->client || host->health <= 0 ) {
		return;
	}
	char now[sizeof( g_coopProgressSent )];
	G_CoopFormatProgress( &host->client->ps, now, sizeof( now ) );
	if ( !strcmp( now, g_coopProgressSent ) ) {
		return;
	}
	G_CoopSend( "progress %d %d %s", g_coopProgressSent[0] ? 0 : 1, host->client->ps.stats[STAT_WEAPONS], now );
	Q_strncpyz( g_coopProgressSent, now, sizeof( g_coopProgressSent ) );
}

void G_CoopFlowFrame( void ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	if ( !G_CoopPartnerInWorld() ) {
		G_CoopFlowInit();	// a rejoin gets it all again
		return;
	}
	if ( !g_coopInWorldAt ) {
		g_coopInWorldAt = level.time;
	}
	if ( level.time - g_coopInWorldAt < COOP_PROGRESS_DELAY_MS || level.time - g_coopProgressAt < COOP_PROGRESS_MS ) {
		return;
	}
	g_coopProgressAt = level.time;
	G_CoopSendProgress();
}

// console (the engine, coop_flow.cpp): the level ends; what the last scripts gave goes to the guest before its
// menus open (no game frame runs behind the host's menus)
void G_CoopSync_f( void ) {
	G_CoopSendProgress();
}

static int G_CoopCountStyles( int styles ) {
	return ( ( styles >> SS_FAST ) & 1 ) + ( ( styles >> SS_MEDIUM ) & 1 ) + ( ( styles >> SS_STRONG ) & 1 );
}

static void G_CoopPrintProgress( const char *what ) {
	const gentity_t *ent = &g_entities[0];
	if ( !ent->client ) {
		return;
	}
	const playerState_t *ps = &ent->client->ps;
	char levels[128], tiers[256], saber[64], type[64];
	int len = 0;
	levels[0] = 0;
	for ( int f = 0; f < NUM_FORCE_POWERS; f++ ) {
		len += Com_sprintf( levels + len, sizeof( levels ) - len, "%d", ps->forcePowerLevel[f] );
	}
	gi.Cvar_VariableStringBuffer( "tiers_complete", tiers, sizeof( tiers ) );
	gi.Cvar_VariableStringBuffer( "g_saber", saber, sizeof( saber ) );
	gi.Cvar_VariableStringBuffer( "g_saber_type", type, sizeof( type ) );
	gi.Printf( "COOP: %s %s force %s styles %d weapons %d saber %s/%s tier %d done \"%s\"\n", what, level.mapname, levels,
		ps->saberStylesKnown, ps->stats[STAT_WEAPONS], saber, type, gi.Cvar_VariableIntegerValue( "tier_storyinfo" ), tiers );
}

void G_CoopProgress_f( void ) {
	G_CoopPrintProgress( "progress" );
}

// guest: argv = g progress <first> <weapons> <styles> <level x NUM_FORCE_POWERS> <tier> <tiers done> <storyhead>
void G_CoopCmd_Progress( void ) {
	gentity_t *ent = &g_entities[0];
	if ( g_coopMode != COOP_MODE_GUEST || !ent->client || gi.argc() < 8 + NUM_FORCE_POWERS ) {
		return;
	}
	playerState_t *ps = &ent->client->ps;
	const int first = atoi( gi.argv( 2 ) );
	const int weapons = atoi( gi.argv( 3 ) );
	const int styles = atoi( gi.argv( 4 ) );
	int host[NUM_FORCE_POWERS], mine = 0, theirs = 0;
	for ( int f = 0; f < NUM_FORCE_POWERS; f++ ) {
		host[f] = atoi( gi.argv( 5 + f ) );
		if ( host[f] < 0 || host[f] > 5 ) {
			return;
		}
		if ( !G_CoopChosenPower( f ) ) {
			ps->forcePowerLevel[f] = host[f];
		} else {
			mine += ps->forcePowerLevel[f];
			theirs += host[f];
		}
	}
	for ( qboolean raised = qtrue; raised && mine < theirs; ) {
		raised = qfalse;
		for ( int f = 0; f < NUM_FORCE_POWERS && mine < theirs; f++ ) {
			if ( G_CoopChosenPower( f ) && ps->forcePowerLevel[f] < host[f] ) {
				ps->forcePowerLevel[f]++;
				mine++;
				raised = qtrue;
			}
		}
	}
	for ( int f = 0; f < NUM_FORCE_POWERS; f++ ) {
		if ( G_CoopChosenPower( f ) && !theirs ) {
			ps->forcePowerLevel[f] = 0;		// the story has none yet (yavin1)
		}
		if ( ps->forcePowerLevel[f] > 0 ) {
			ps->forcePowersKnown |= ( 1 << f );
		} else {
			ps->forcePowersKnown &= ~( 1 << f );
		}
	}
	for ( int s = SS_FAST; s <= SS_STRONG && G_CoopCountStyles( ps->saberStylesKnown ) < G_CoopCountStyles( styles ); s++ ) {
		if ( styles & ( 1 << s ) ) {
			ps->saberStylesKnown |= ( 1 << s );
		}
	}
	if ( first ) {
		if ( !gi.Cvar_VariableIntegerValue( "coop_flowWeapons" ) ) {
			for ( int w = WP_SABER; w <= WP_CONCUSSION; w++ ) {
				if ( ( weapons & ( 1 << w ) ) && !( ps->stats[STAT_WEAPONS] & ( 1 << w ) ) ) {
					ps->stats[STAT_WEAPONS] |= ( 1 << w );
					const int ammo = weaponData[w].ammoIndex;
					if ( !ps->ammo[ammo] ) {
						ps->ammo[ammo] = ammoData[ammo].max;
					}
					RegisterItem( FindItemForWeapon( (weapon_t)w ) );
				}
			}
		}
		gi.cvar_set( "coop_flowWeapons", "0" );
	}
	const int n = 5 + NUM_FORCE_POWERS;
	gi.cvar_set( "tier_storyinfo", gi.argv( n ) );
	gi.cvar_set( "tiers_complete", gi.argv( n + 1 ) );
	gi.cvar_set( "storyhead", gi.argv( n + 2 ) );
	G_CoopPrintProgress( "progress from the host" );
}

// console: coop_skiplevel - leave through this map's own target_level_change (the guest asks the host)
void G_CoopSkipLevel_f( void ) {
	if ( g_coopMode == COOP_MODE_GUEST ) {
		G_CoopSend( "skiplevel" );
		gi.Printf( "COOP: asked the host to skip this level\n" );
		return;
	}
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !PInUse( i ) || !ent->classname || Q_stricmp( ent->classname, "target_level_change" ) || !ent->message
			|| !Q_stricmp( ent->message, "disconnect" ) ) {
			continue;
		}
		gi.Printf( "COOP: skipping %s -> %s\n", level.mapname, ent->message );
		target_level_change_use( ent, &g_entities[0], &g_entities[0] );
		return;
	}
	gi.Printf( "COOP: %s has no level change to skip through\n", level.mapname );
}

void G_CoopHint_f( void ) {
	gi.SendServerCommand( 0, "cp \"%s\"", gi.argv( 1 ) );
}

void G_CoopCmd_SkipLevel( void ) {
	if ( g_coopMode == COOP_MODE_HOST ) {
		gi.Printf( "COOP: the guest asks to skip this level\n" );
		gi.SendServerCommand( 0, "cp \"Partner chce preskocit level (coop_skiplevel)\"" );
	}
}
