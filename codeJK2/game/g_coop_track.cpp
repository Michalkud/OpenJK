// The progress record (coop_track, the menu's "Track game progress") and the state in a bug report: one JSON line
// about the two players for the engine (gi.Coop_Track), which writes it. Solo too.
#include "g_local.h"
#include "g_coop.h"
#include "objectives.h"

#define COOP_TRACK_MS	2000

extern SavedGameJustLoaded_e g_eSavedGameJustLoaded;
extern bool in_camera;
extern cvar_t *g_timescale;

static const char	*g_coopTrackEvent;		// a level has just started: what its first line says
static int			g_coopTrackNext;
static int			g_coopTrackAlive[2];	// 1 alive, 0 dead, -1 not there
static unsigned		g_coopTrackObj;

static unsigned G_CoopTrackObjectives( char *out, int size ) {
	unsigned hash = 0;
	int n = 0;
	out[0] = 0;
	for ( int i = 0; i < MAX_MISSION_OBJ; i++ ) {
		const objectives_t *obj = &level.clients[0].sess.mission_objectives[i];
		if ( obj->display && n < size - 16 ) {
			n += Com_sprintf( out + n, size - n, "%s[%d,%d]", n ? "," : "", i, obj->status );
			hash = hash * 31 + i * 4 + obj->status + 1;
		}
	}
	return hash;
}

static void G_CoopTrackPlayer( const gentity_t *ent, char *out, int size ) {
	if ( !ent->inuse || !ent->client ) {
		Q_strncpyz( out, "null", size );
		return;
	}
	Com_sprintf( out, size, "{\"o\":[%d,%d,%d],\"h\":%d,\"a\":%d,\"w\":%d}", (int)ent->currentOrigin[0],
		(int)ent->currentOrigin[1], (int)ent->currentOrigin[2], ent->health, ent->client->ps.stats[STAT_ARMOR], ent->client->ps.weapon );
}

static void G_CoopTrackLine( const char *event, qboolean now ) {
	char me[128], pa[128], obj[512], line[1100];
	G_CoopTrackPlayer( &g_entities[0], me, sizeof( me ) );
	if ( g_coopMode != COOP_MODE_SOLO && G_CoopPartnerInWorld() ) {
		G_CoopTrackPlayer( &g_entities[1], pa, sizeof( pa ) );
	} else {
		Q_strncpyz( pa, "null", sizeof( pa ) );
	}
	G_CoopTrackObjectives( obj, sizeof( obj ) );
	// ts: the clock's timescale on this machine; fs: Force Speed level of each player while it is on (0 = off), for
	// the slow-mo reports (issue #5)
	const int fsMe = ( g_entities[0].client && ( g_entities[0].client->ps.forcePowersActive & ( 1 << FP_SPEED ) ) ) ? g_entities[0].client->ps.forcePowerLevel[FP_SPEED] : 0;
	const int fsPa = ( g_coopMode != COOP_MODE_SOLO && G_CoopPartnerInWorld() && g_entities[1].client
		&& ( g_entities[1].client->ps.forcePowersActive & ( 1 << FP_SPEED ) ) ) ? g_entities[1].client->ps.forcePowerLevel[FP_SPEED] : 0;
	Com_sprintf( line, sizeof( line ), "\"ev\":\"%s\",\"t\":%d,\"map\":\"%s\",\"me\":%s,\"pa\":%s,\"cam\":%d,\"ts\":%.2f,\"fs\":[%d,%d],\"obj\":[%s]}",
		event, level.time, level.mapname, me, pa, in_camera ? 1 : 0, g_timescale->value, fsMe, fsPa, obj );
	gi.Coop_Track( line, now );
}

static qboolean G_CoopTracking( void ) {
	static const cvar_t *track;
	if ( !track ) {
		track = gi.cvar( "coop_track", "0", CVAR_ARCHIVE );
	}
	return (qboolean)( track->integer != 0 );
}

void G_CoopTrackInit( void ) {
	g_coopTrackEvent = g_eSavedGameJustLoaded == eNO ? "start" : "load";
	g_coopTrackNext = 0;
	g_coopTrackAlive[0] = g_coopTrackAlive[1] = -1;
	g_coopTrackObj = 0;
}

void G_CoopTrackEvent( const char *event ) {
	if ( G_CoopTracking() && level.clients ) {
		G_CoopTrackLine( event, qfalse );
	}
}

void G_CoopTrackFrame( void ) {
	if ( !G_CoopTracking() || !g_entities[0].inuse || !g_entities[0].client ) {
		return;
	}
	static const char *const said[2][2] = { { "died", "alive" }, { "partner died", "partner alive" } };
	for ( int i = 0; i < 2; i++ ) {
		const gentity_t *ent = &g_entities[i];
		const qboolean there = (qboolean)( ent->inuse && ent->client && ( i == 0 || ( g_coopMode != COOP_MODE_SOLO && G_CoopPartnerInWorld() ) ) );
		const int alive = !there ? -1 : ent->health > 0;
		if ( alive >= 0 && g_coopTrackAlive[i] >= 0 && alive != g_coopTrackAlive[i] ) {
			G_CoopTrackLine( said[i][alive], qfalse );
		}
		g_coopTrackAlive[i] = alive;
	}
	char obj[512];
	const unsigned hash = G_CoopTrackObjectives( obj, sizeof( obj ) );
	if ( g_coopTrackEvent ) {
		G_CoopTrackLine( g_coopTrackEvent, qfalse );
		g_coopTrackEvent = NULL;
		g_coopTrackNext = level.time + COOP_TRACK_MS;
	} else if ( hash != g_coopTrackObj ) {
		G_CoopTrackLine( "objectives", qfalse );
	} else if ( level.time >= g_coopTrackNext || g_coopTrackNext > level.time + COOP_TRACK_MS ) {
		G_CoopTrackLine( "", qfalse );
		g_coopTrackNext = level.time + COOP_TRACK_MS;
	}
	g_coopTrackObj = hash;
}

void G_CoopState_f( void ) {		// "coop_state": the engine, for a report
	if ( g_entities[0].inuse && g_entities[0].client ) {
		G_CoopTrackLine( "now", qtrue );
	}
}
