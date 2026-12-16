// Coop, Jedi Academy: cutscenes of two players (the port of codeJK2/game/g_coop_cam.cpp and the script parts of
// g_coop_act.cpp / Q3_Interface.cpp).
// The host runs the scripts. Every camera call also goes to the guest, whose cgame plays it in step; both players
// are locked like the SP player (in_camera) and not drawn. Voice lines, sets on the player, objectives and mission
// failure go to the guest too. Skipping needs both players' use key, or the host pressing it twice.
#include "g_local.h"
#include "b_local.h"
#include "g_functions.h"
#include "../cgame/cg_local.h"
#include "../cgame/cg_camera.h"
#include "Q3_Interface.h"
#include "g_roff.h"
#include "g_coop.h"
#include "g_coop_cine.h"
#include "objectives.h"
#include "../coop/coop_skip.h"
#include <stddef.h>

extern bool		in_camera;
extern cvar_t	*g_skippingcin;
extern cvar_t	*g_timescale;
extern char		cinematicSkipScript[64];
extern qboolean	missionInfo_Updated;
extern int		statusTextIndex;
extern vec3_t	playerMins, playerMaxs;
extern void		G_StartCinematicSkip( void );
extern void		G_PlayerGuiltDeath( void );
extern void		CG_TryPlayCustomSound( vec3_t origin, int entityNum, soundChannel_t channel, const char *soundName, int customSoundSet );

#define COOP_SKIP_WINDOW_MS		10000
#define COOP_SKIP_DOUBLE_MS		1500
#define COOP_SKIP_DEBOUNCE_MS	300		// one key press can reach us twice (button and exitview)
#define COOP_CINE_FAR			768.0f	// after a cutscene the guest this far from the host is brought to it
#define COOP_CINE_MAX_PENDING	48

static qboolean g_coopCineArrived, g_coopCineAsked;
static int		g_coopCineInCutscene = -1;
static int		g_coopSkipHost, g_coopSkipGuest, g_coopSkipPress;
static coopSkip_t g_coopSkip;

// sets the host's scripts did on the player before the guest was in the world (a map's start script)
typedef struct {
	char	type[64];
	char	data[128];
} coopPendingSet_t;
static coopPendingSet_t g_coopPending[COOP_CINE_MAX_PENDING];
static int				g_coopPendingCount;

void G_CoopCineInit( void ) {
	g_coopCineArrived = g_coopCineAsked = qfalse;
	g_coopCineInCutscene = -1;
	g_coopSkipHost = g_coopSkipGuest = g_coopSkipPress = 0;
	CoopSkip_End( &g_coopSkip );
	g_coopPendingCount = 0;
}

static void G_CoopCineCenterPrint( const char *text ) {
	CG_CenterPrint( text, SCREEN_HEIGHT * 0.25 );
}

void G_CoopCineHint_f( void ) {
	G_CoopCineCenterPrint( gi.argv( 1 ) );
}

// our numbers in the partner's numbering (the two players swap)
static int G_CoopCineWireNum( int num ) {
	return num == 0 ? 1 : num == 1 ? 0 : num;
}

qboolean G_CoopIsPartnerPlayer( const gentity_t *ent ) {
	return (qboolean)( g_coopMode == COOP_MODE_HOST && ent && ent->s.number == 1 && ent->client );
}

qboolean G_CoopCineHidden( int entNum ) {
	// our own player (0) is not drawn in a cutscene anyway; the partner's is not an actor of it either
	return (qboolean)( g_coopMode != COOP_MODE_SOLO && in_camera && entNum == 1 );
}

// ---------------------------------------------------------------- where the guest comes back

static qboolean G_CoopCineFits( const gentity_t *ent, const vec3_t org ) {
	trace_t tr;
	gi.trace( &tr, org, playerMins, playerMaxs, org, ent->s.number, MASK_PLAYERSOLID, (EG2_Collision)0, 0 );
	return (qboolean)( !tr.startsolid && !tr.allsolid );
}

// a free spot on the floor next to org, reachable from it in a straight line
static qboolean G_CoopCineFindSpot( const gentity_t *ent, const vec3_t org, vec3_t out ) {
	static const float radius[] = { 56, 88, 128, 184 };
	for ( int r = 0; r < 4; r++ ) {
		for ( int a = 0; a < 8; a++ ) {
			const float yaw = DEG2RAD( a * 45.0f + 180.0f );
			vec3_t spot, down;
			VectorCopy( org, spot );
			spot[0] += cos( yaw ) * radius[r];
			spot[1] += sin( yaw ) * radius[r];
			spot[2] += 4;
			trace_t tr;
			gi.trace( &tr, org, playerMins, playerMaxs, spot, ent->s.number, MASK_SOLID, (EG2_Collision)0, 0 );
			if ( tr.fraction < 1.0f || tr.startsolid ) {
				continue;
			}
			VectorCopy( spot, down );
			down[2] -= 128;
			gi.trace( &tr, spot, playerMins, playerMaxs, down, ent->s.number, MASK_PLAYERSOLID, (EG2_Collision)0, 0 );
			if ( tr.startsolid || tr.fraction >= 1.0f ) {
				continue;	// taken, or no floor
			}
			VectorCopy( tr.endpos, out );
			return qtrue;
		}
	}
	return qfalse;
}

static void G_CoopCinePlace( const vec3_t org ) {
	gentity_t *self = &g_entities[0];
	if ( !self->inuse || !self->client ) {
		return;
	}
	vec3_t spot;
	const qboolean found = G_CoopCineFindSpot( self, org, spot );
	if ( !found ) {
		VectorCopy( org, spot );	// the partner's own ground: the bodies part by themselves
	}
	G_SetOrigin( self, spot );
	VectorCopy( spot, self->client->ps.origin );
	VectorClear( self->client->ps.velocity );
	self->client->ps.eFlags ^= EF_TELEPORT_BIT;
	gi.linkentity( self );
	gi.Printf( "COOP: we come back at %.0f %.0f %.0f (%s the host at %.0f %.0f %.0f)\n", spot[0], spot[1], spot[2],
		found ? "next to" : "no free spot, onto", org[0], org[1], org[2] );
}

// ---------------------------------------------------------------- camera (host)

void G_CoopCineCam( const char *fmt, ... ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	va_list	argptr;
	char	text[1024];
	va_start( argptr, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );
	G_CoopSend( "cam %s", text );
}

// the engine flags the host's snapshots, stamps its commands and holds the start for a guest still loading.
// The camera's end goes to the guest from here: not only a script turns it off (the mission failed screen does too)
static void G_CoopCineFlag( void ) {
	const int now = ( g_coopMode == COOP_MODE_HOST && in_camera ) ? 1 : 0;
	if ( now != g_coopCineInCutscene ) {
		if ( !now && g_coopCineInCutscene == 1 ) {
			gi.Printf( "COOP: camera off\n" );
			const gentity_t *host = &g_entities[0];
			G_CoopCineCam( "disable %.0f %.0f %.0f", host->currentOrigin[0], host->currentOrigin[1], host->currentOrigin[2] );
			CoopSkip_End( &g_coopSkip );
			g_coopSkipHost = g_coopSkipGuest = 0;
		}
		g_coopCineInCutscene = now;
		gi.cvar_set( "coop_inCutscene", now ? "1" : "0" );
	}
}

void G_CoopCineCamEnable( void ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	gi.Printf( "COOP: camera on (guest %s)\n", G_CoopPartnerInWorld() ? "in the world" : "not in yet" );
	G_CoopCineFlag();
	G_CoopCineCam( "enable" );
}

void G_CoopCineCamDisable( void ) {
	if ( g_coopMode == COOP_MODE_HOST ) {
		G_CoopCineFlag();
	}
}

void G_CoopCineCamGroup( const gentity_t *ent, const char *group ) {
	if ( g_coopMode == COOP_MODE_HOST && ent ) {
		G_CoopSend( "cam group %d \"%s\"", G_CoopCineWireNum( ent->s.number ), group ? group : "" );
	}
}

void G_CoopCineCamGroupSettings( void ) {
	G_CoopCineCam( "groupset %g \"%s\"", client_camera.cameraGroupZOfs, client_camera.cameraGroupTag );
}

// ---------------------------------------------------------------- the whole camera, for a guest that comes late
// Every field of camera_t by name, so a camera half way through a move goes on from the same point. Times go as
// "ms from now" (each side's cg.time), the track entity in the partner's numbering.

typedef enum { CCF_FLOAT, CCF_INT, CCF_BOOL, CCF_FTIME, CCF_ITIME, CCF_ENT, CCF_STR } coopCamFieldType_t;

typedef struct {
	size_t				ofs;
	coopCamFieldType_t	type;
	int					count;
} coopCamField_t;

#define CCF( f, t, n )	{ offsetof( camera_t, f ), t, n }

static const coopCamField_t coopCamFields[] = {
	CCF( origin, CCF_FLOAT, 3 ),			CCF( angles, CCF_FLOAT, 3 ),
	CCF( origin2, CCF_FLOAT, 3 ),			CCF( angles2, CCF_FLOAT, 3 ),
	CCF( move_duration, CCF_FLOAT, 1 ),		CCF( move_time, CCF_FTIME, 1 ),			CCF( move_type, CCF_INT, 1 ),
	CCF( FOV, CCF_FLOAT, 1 ),				CCF( FOV2, CCF_FLOAT, 1 ),
	CCF( FOV_duration, CCF_FLOAT, 1 ),		CCF( FOV_time, CCF_FTIME, 1 ),
	CCF( FOV_vel, CCF_FLOAT, 1 ),			CCF( FOV_acc, CCF_FLOAT, 1 ),
	CCF( pan_time, CCF_FTIME, 1 ),			CCF( pan_duration, CCF_FLOAT, 1 ),
	CCF( cameraGroup, CCF_STR, 1 ),			CCF( cameraGroupZOfs, CCF_FLOAT, 1 ),	CCF( cameraGroupTag, CCF_STR, 1 ),
	CCF( subjectPos, CCF_FLOAT, 3 ),		CCF( subjectSpeed, CCF_FLOAT, 1 ),		CCF( followSpeed, CCF_FLOAT, 1 ),
	CCF( followInitLerp, CCF_INT, 1 ),		CCF( distance, CCF_FLOAT, 1 ),			CCF( distanceInitLerp, CCF_INT, 1 ),
	CCF( trackEntNum, CCF_ENT, 1 ),			CCF( trackToOrg, CCF_FLOAT, 3 ),		CCF( moveDir, CCF_FLOAT, 3 ),
	CCF( speed, CCF_FLOAT, 1 ),				CCF( initSpeed, CCF_FLOAT, 1 ),			CCF( trackInitLerp, CCF_FLOAT, 1 ),
	CCF( nextTrackEntUpdateTime, CCF_ITIME, 1 ),
	CCF( bar_alpha, CCF_FLOAT, 1 ),			CCF( bar_alpha_source, CCF_FLOAT, 1 ),	CCF( bar_alpha_dest, CCF_FLOAT, 1 ),
	CCF( bar_time, CCF_FTIME, 1 ),			CCF( bar_height_source, CCF_FLOAT, 1 ),	CCF( bar_height_dest, CCF_FLOAT, 1 ),
	CCF( bar_height, CCF_FLOAT, 1 ),
	CCF( fade_color, CCF_FLOAT, 4 ),		CCF( fade_source, CCF_FLOAT, 4 ),		CCF( fade_dest, CCF_FLOAT, 4 ),
	CCF( fade_time, CCF_FTIME, 1 ),			CCF( fade_duration, CCF_FLOAT, 1 ),
	CCF( info_state, CCF_INT, 1 ),
	CCF( shake_intensity, CCF_FLOAT, 1 ),	CCF( shake_duration, CCF_INT, 1 ),		CCF( shake_start, CCF_ITIME, 1 ),
	CCF( smooth_intensity, CCF_FLOAT, 1 ),	CCF( smooth_duration, CCF_INT, 1 ),		CCF( smooth_start, CCF_ITIME, 1 ),
	CCF( smooth_origin, CCF_FLOAT, 3 ),		CCF( smooth_active, CCF_BOOL, 1 ),
	CCF( sRoff, CCF_STR, 1 ),				CCF( roff_frame, CCF_INT, 1 ),			CCF( next_roff_time, CCF_ITIME, 1 ),
};

#define COOP_CAM_FIELDS		( (int)ARRAY_LEN( coopCamFields ) )
#define COOP_CAM_CHUNK		700		// one "cam set" command stays well under the 1022-byte wire limit

// host: "cam set <first field> <values...>" commands, then "cam setdone <field count>"
static void G_CoopCineSendState( void ) {
	const byte	*base = (const byte *)&client_camera;
	char		text[1024];
	int			len = 0;
	for ( int i = 0; i < COOP_CAM_FIELDS; i++ ) {
		const coopCamField_t *f = &coopCamFields[i];
		char	val[MAX_QPATH * 2 + 64];
		int		vlen = 0;
		for ( int k = 0; k < f->count; k++ ) {
			const byte *p = base + f->ofs;
			switch ( f->type ) {
			case CCF_FLOAT:	vlen += Com_sprintf( val + vlen, sizeof( val ) - vlen, " %g", ( (const float *)p )[k] ); break;
			case CCF_INT:	vlen += Com_sprintf( val + vlen, sizeof( val ) - vlen, " %d", ( (const int *)p )[k] ); break;
			case CCF_BOOL:	vlen += Com_sprintf( val + vlen, sizeof( val ) - vlen, " %d", *(const bool *)p ? 1 : 0 ); break;
			case CCF_FTIME:	vlen += Com_sprintf( val + vlen, sizeof( val ) - vlen, " %g", *(const float *)p - (float)cg.time ); break;
			case CCF_ITIME:	vlen += Com_sprintf( val + vlen, sizeof( val ) - vlen, " %d", *(const int *)p - cg.time ); break;
			case CCF_ENT: {
				const int num = *(const int *)p;
				vlen += Com_sprintf( val + vlen, sizeof( val ) - vlen, " %d", num >= 0 && num < ENTITYNUM_WORLD ? G_CoopCineWireNum( num ) : num );
				break;
			}
			case CCF_STR:	vlen += Com_sprintf( val + vlen, sizeof( val ) - vlen, " \"%s\"", (const char *)p ); break;
			}
		}
		if ( len && len + vlen > COOP_CAM_CHUNK ) {
			G_CoopSend( "%s", text );
			len = 0;
		}
		if ( !len ) {
			len = Com_sprintf( text, sizeof( text ), "cam set %d", i );
		}
		Q_strncpyz( text + len, val, sizeof( text ) - len );
		len += vlen;
	}
	if ( len ) {
		G_CoopSend( "%s", text );
	}
	G_CoopSend( "cam setdone %d", COOP_CAM_FIELDS );
}

// guest: one "cam set": argv(3) is the first field, its values follow
static void G_CoopCineSetFields( void ) {
	byte	*base = (byte *)&client_camera;
	int		arg = 4;
	const int argc = gi.argc();
	for ( int i = atoi( gi.argv( 3 ) ); i >= 0 && i < COOP_CAM_FIELDS && arg < argc; i++ ) {
		const coopCamField_t *f = &coopCamFields[i];
		if ( arg + f->count > argc ) {
			break;
		}
		for ( int k = 0; k < f->count; k++, arg++ ) {
			byte *p = base + f->ofs;
			const char *s = gi.argv( arg );
			switch ( f->type ) {
			case CCF_FLOAT:	( (float *)p )[k] = atof( s ); break;
			case CCF_INT:	( (int *)p )[k] = atoi( s ); break;
			case CCF_BOOL:	*(bool *)p = atoi( s ) != 0; break;
			case CCF_FTIME:	*(float *)p = (float)cg.time + atof( s ); break;
			case CCF_ITIME:	*(int *)p = cg.time + atoi( s ); break;
			case CCF_ENT:	*(int *)p = atoi( s ); break;		// already in our numbering
			case CCF_STR:	Q_strncpyz( (char *)p, s, MAX_QPATH ); break;
			}
		}
	}
}

// host: the guest has our world now; give it the camera groups and, in a cutscene, the camera
static void G_CoopCineCmd_CamRequest( void ) {
	int groups = 0;
	for ( int i = 0; i < ENTITYNUM_WORLD; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( PInUse( i ) && ent->cameraGroup && ent->cameraGroup[0] ) {
			G_CoopCineCamGroup( ent, ent->cameraGroup );
			groups++;
		}
	}
	gi.Printf( "COOP: the guest asked for the camera (in a cutscene %d, %d camera groups)\n", in_camera ? 1 : 0, groups );
	if ( in_camera ) {
		G_CoopCineCam( "enable" );
		G_CoopCineSendState();
	}
}

// ---------------------------------------------------------------- guest: play the host's camera

static float ArgF( int i ) {
	return atof( gi.argv( i ) );
}

static void G_CoopCineCmd_Cam( void ) {
	const char *op = gi.argv( 2 );
	if ( !Q_stricmp( op, "req" ) ) {
		if ( g_coopMode == COOP_MODE_HOST ) {
			G_CoopCineCmd_CamRequest();
		}
		return;
	}
	if ( g_coopMode != COOP_MODE_GUEST ) {
		return;
	}
	if ( !Q_stricmp( op, "enable" ) ) {
		if ( !in_camera ) {
			gi.Printf( "COOP: camera on\n" );
			CGCam_Enable();
		}
	} else if ( !Q_stricmp( op, "set" ) ) {
		G_CoopCineSetFields();
	} else if ( !Q_stricmp( op, "setdone" ) ) {
		if ( atoi( gi.argv( 3 ) ) != COOP_CAM_FIELDS ) {
			gi.Printf( "COOP: the host's camera has %s fields, ours %d\n", gi.argv( 3 ), COOP_CAM_FIELDS );
		}
		if ( ( client_camera.info_state & CAMERA_ROFFING ) && !G_LoadRoff( client_camera.sRoff ) ) {
			client_camera.info_state &= ~CAMERA_ROFFING;
		}
		gi.Printf( "COOP: joined the host's cutscene (camera at %.0f %.0f %.0f, state 0x%x)\n",
			client_camera.origin[0], client_camera.origin[1], client_camera.origin[2], client_camera.info_state );
	} else if ( !Q_stricmp( op, "disable" ) ) {
		if ( in_camera ) {
			gi.Printf( "COOP: camera off\n" );
			CGCam_Disable();
		}
		const vec3_t host = { ArgF( 3 ), ArgF( 4 ), ArgF( 5 ) };
		gentity_t *self = &g_entities[0];
		if ( !self->client || self->health <= 0 ) {
			return;
		}
		// back next to the host when we are far from it, in something (a door the cutscene shut), on top of it,
		// or cut off from it
		const float away = Distance( self->currentOrigin, host );
		trace_t tr;
		gi.trace( &tr, self->currentOrigin, NULL, NULL, host, self->s.number, MASK_SOLID, (EG2_Collision)0, 0 );
		if ( away > COOP_CINE_FAR || away < 32 || !G_CoopCineFits( self, self->currentOrigin )
			|| ( away > 192 && tr.fraction < 1.0f ) ) {
			G_CoopCinePlace( host );
		} else {
			gi.Printf( "COOP: after the cutscene we stay where we are (%.0f from the host)\n", away );
		}
	} else if ( !Q_stricmp( op, "zoom" ) ) {
		CGCam_Zoom( ArgF( 3 ), ArgF( 4 ) );
	} else if ( !Q_stricmp( op, "move" ) ) {
		vec3_t dest = { ArgF( 3 ), ArgF( 4 ), ArgF( 5 ) };
		CGCam_Move( dest, ArgF( 6 ) );
	} else if ( !Q_stricmp( op, "pan" ) ) {
		vec3_t dest = { ArgF( 3 ), ArgF( 4 ), ArgF( 5 ) };
		vec3_t dir = { ArgF( 6 ), ArgF( 7 ), ArgF( 8 ) };
		CGCam_Pan( dest, dir, ArgF( 9 ) );
	} else if ( !Q_stricmp( op, "roll" ) ) {
		CGCam_Roll( ArgF( 3 ), ArgF( 4 ) );
	} else if ( !Q_stricmp( op, "follow" ) ) {
		CGCam_Follow( G_NewString( gi.argv( 3 ) ), ArgF( 4 ), ArgF( 5 ) );
	} else if ( !Q_stricmp( op, "track" ) ) {
		CGCam_Track( G_NewString( gi.argv( 3 ) ), ArgF( 4 ), ArgF( 5 ) );
	} else if ( !Q_stricmp( op, "distance" ) ) {
		CGCam_Distance( ArgF( 3 ), ArgF( 4 ) );
	} else if ( !Q_stricmp( op, "fade" ) ) {
		vec4_t src = { ArgF( 3 ), ArgF( 4 ), ArgF( 5 ), ArgF( 6 ) };
		vec4_t dst = { ArgF( 7 ), ArgF( 8 ), ArgF( 9 ), ArgF( 10 ) };
		CGCam_Fade( src, dst, ArgF( 11 ) );
	} else if ( !Q_stricmp( op, "path" ) ) {
		CGCam_StartRoff( G_NewString( gi.argv( 3 ) ) );
	} else if ( !Q_stricmp( op, "shake" ) ) {
		CGCam_Shake( ArgF( 3 ), atoi( gi.argv( 4 ) ) );
	} else if ( !Q_stricmp( op, "group" ) ) {
		const int num = atoi( gi.argv( 3 ) );
		if ( num >= 0 && num < ENTITYNUM_WORLD && PInUse( num ) ) {
			g_entities[num].cameraGroup = gi.argv( 4 )[0] ? G_NewString( gi.argv( 4 ) ) : NULL;
		}
	} else if ( !Q_stricmp( op, "groupset" ) ) {
		client_camera.cameraGroupZOfs = ArgF( 3 );
		Q_strncpyz( client_camera.cameraGroupTag, gi.argv( 4 ), sizeof( client_camera.cameraGroupTag ) );
	}
}

// ---------------------------------------------------------------- dialogue

qboolean G_CoopCinePartnerHears( const vec3_t org, float range ) {
	if ( g_coopMode != COOP_MODE_HOST || !G_CoopPartnerInWorld() || !PInUse( 1 ) ) {
		return qfalse;
	}
	return (qboolean)( DistanceSquared( org, g_entities[1].currentOrigin ) < range * range );
}

// a script's voice line is a straight cgi_S_StartSound on the host, not an event: the guest plays it itself
void G_CoopCineVoice( const gentity_t *ent, int channel, const char *soundPath ) {
	if ( g_coopMode != COOP_MODE_HOST || !ent || !soundPath || !soundPath[0] || strchr( soundPath, '"' ) || !G_CoopPartnerInWorld() ) {
		return;
	}
	gi.Printf( "COOP: voice line to the guest: %s on %d\n", soundPath, ent->s.number );
	G_CoopSend( "voice %d %d \"%s\"", G_CoopCineWireNum( ent->s.number ), channel, soundPath );
}

static void G_CoopCineCmd_Voice( void ) {
	if ( g_coopMode != COOP_MODE_GUEST || gi.argc() != 5 ) {
		return;
	}
	const int entNum = atoi( gi.argv( 2 ) );
	const int channel = atoi( gi.argv( 3 ) );
	const char *name = gi.argv( 4 );
	if ( entNum < 0 || entNum >= ENTITYNUM_WORLD || !name[0] || strlen( name ) >= MAX_QPATH || strstr( name, ".." )
		|| ( channel != CHAN_VOICE && channel != CHAN_VOICE_ATTEN && channel != CHAN_VOICE_GLOBAL ) ) {
		return;
	}
	const gentity_t *ent = &g_entities[entNum];
	int playChannel = channel;
	if ( PInUse( entNum ) ) {
		cgi_S_UpdateEntityPosition( entNum, ent->currentOrigin );
	} else {
		playChannel = CHAN_VOICE_GLOBAL;	// no place for it yet: heard anyway
	}
	if ( entNum == 1 ) {
		playChannel = CHAN_VOICE_GLOBAL;	// the host's own lines it heard at full volume wherever it stood
	}
	// not G_SoundOnEnt: a sound configstring made here would be ours only
	if ( name[0] == '*' ) {
		CG_TryPlayCustomSound( NULL, entNum, (soundChannel_t)playChannel, name, -1 );
	} else {
		const sfxHandle_t sound = cgi_S_RegisterSound( name );
		if ( sound ) {
			cgi_S_StartSound( NULL, entNum, (soundChannel_t)playChannel, sound );
		}
	}
	gi.Printf( "COOP: the host's voice line %s on entity %d (channel %d)\n", name, entNum, playChannel );
}

// ---------------------------------------------------------------- skipping

void G_CoopCineSkipBegin( qboolean hasScript ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	gi.Printf( "COOP: cutscene skip begins (skip script %s)\n", hasScript ? cinematicSkipScript : "not named yet" );
	CoopSkip_Begin( &g_coopSkip, hasScript );
}

void G_CoopCineSkipEnd( void ) {
	CoopSkip_End( &g_coopSkip );
}

void G_CoopCineSkipScriptNamed( const char *script ) {
	if ( g_coopMode == COOP_MODE_HOST ) {
		CoopSkip_ScriptNamed( &g_coopSkip, g_skippingcin->integer, in_camera, script );
	}
}

// the skip that began without a script runs the one the cutscene has named since (coop_skip.h)
static void G_CoopCineSkipFrame( void ) {
	if ( g_coopMode != COOP_MODE_HOST || !CoopSkip_TakeDue( &g_coopSkip, g_skippingcin->integer, in_camera )
		|| !cinematicSkipScript[0] ) {
		return;
	}
	gi.Printf( "COOP: cutscene skip runs %s, named after the skip began\n", cinematicSkipScript );
	Quake3Game()->RunScript( &g_entities[0], cinematicSkipScript );
	cinematicSkipScript[0] = 0;
}

// the local player pressed use in a cutscene: qtrue = skip now (solo, or both want it)
qboolean G_CoopCineSkipPressed( void ) {
	if ( g_coopMode == COOP_MODE_SOLO || ( g_coopMode == COOP_MODE_HOST && !G_CoopPartnerInWorld() ) ) {
		return qtrue;
	}
	const int now = cg.time;
	if ( g_coopSkipPress && now >= g_coopSkipPress && now - g_coopSkipPress < COOP_SKIP_DEBOUNCE_MS ) {
		return qfalse;
	}
	g_coopSkipPress = now;
	if ( g_coopMode == COOP_MODE_GUEST ) {
		gi.Printf( "COOP: we ask to skip the cutscene\n" );
		G_CoopSend( "skipreq" );
		G_CoopCineCenterPrint( "Preskoceni pozadano, ceka se na partnera" );
		return qfalse;
	}
	if ( g_skippingcin->integer ) {
		return qtrue;
	}
	const qboolean doublePress = (qboolean)( g_coopSkipHost && level.time - g_coopSkipHost < COOP_SKIP_DOUBLE_MS );
	const qboolean guestWants = (qboolean)( g_coopSkipGuest && level.time - g_coopSkipGuest < COOP_SKIP_WINDOW_MS );
	g_coopSkipHost = level.time;
	if ( doublePress || guestWants ) {
		gi.Printf( "COOP: cutscene skipped (%s)\n", guestWants ? "both want it" : "the host pressed twice" );
		g_coopSkipHost = g_coopSkipGuest = 0;
		return qtrue;
	}
	gi.Printf( "COOP: the host wants to skip, waiting for the guest\n" );
	G_CoopCineCenterPrint( "Ceka se na partnera (dalsi stisk preskoci)" );
	return qfalse;
}

static void G_CoopCineCmd_SkipRequest( void ) {
	if ( g_coopMode != COOP_MODE_HOST || !in_camera || g_skippingcin->integer ) {
		return;
	}
	g_coopSkipGuest = level.time;
	if ( g_coopSkipHost && level.time - g_coopSkipHost < COOP_SKIP_WINDOW_MS ) {
		gi.Printf( "COOP: cutscene skipped (both want it)\n" );
		g_coopSkipHost = g_coopSkipGuest = 0;
		G_StartCinematicSkip();
		return;
	}
	gi.Printf( "COOP: the guest wants to skip, waiting for the host\n" );
	G_CoopCineCenterPrint( "Partner chce preskocit cutscenu" );
}

// ---------------------------------------------------------------- sets on the player and mission state

void G_CoopCineNoteSet( int taskID, int entID, const char *type_name, const char *data ) {
	if ( g_coopMode != COOP_MODE_HOST || taskID < 0 ) {
		return;
	}
	const int kind = Q3_CoopSetKind( type_name );
	if ( kind != COOP_SET_GLOBAL && !( kind == COOP_SET_PLAYER && entID == 0 ) ) {
		if ( entID == 0 ) {
			gi.Printf( "COOP: set on the player, the host's only: %s %s\n", type_name, data );
		}
		return;
	}
	if ( strchr( data, '"' ) || strlen( data ) > 700 ) {
		return;
	}
	if ( G_CoopPartnerInWorld() ) {
		gi.Printf( "COOP: kset %s %s\n", type_name, data );
		G_CoopSend( "kset \"%s\" \"%s\"", type_name, data );
		return;
	}
	// the guest is not in yet: keep it for its arrival. Objectives go as the whole table, videos are the engine's,
	// and a move is stale by then (the guest arrives next to the host)
	if ( !Q_stricmpn( type_name, "SET_OBJECTIVE", 13 ) || !Q_stricmpn( type_name, "SET_VIDEO", 9 )
		|| !Q_stricmp( type_name, "SET_ORIGIN" ) || !Q_stricmp( type_name, "SET_TELEPORT_DEST" )
		|| !Q_stricmp( type_name, "SET_MISSIONFAILED" ) || strlen( data ) >= sizeof( g_coopPending[0].data ) ) {
		return;
	}
	int i;
	const qboolean additive = (qboolean)( !Q_stricmp( type_name, "SET_WEAPON" ) || !Q_stricmp( type_name, "SET_ITEM" )
		|| !Q_stricmp( type_name, "SET_SECURITY_KEY" ) );
	for ( i = 0; i < g_coopPendingCount; i++ ) {
		if ( !Q_stricmp( g_coopPending[i].type, type_name ) && ( !additive || !Q_stricmp( g_coopPending[i].data, data ) ) ) {
			break;
		}
	}
	if ( i == COOP_CINE_MAX_PENDING ) {
		return;
	}
	if ( i == g_coopPendingCount ) {
		g_coopPendingCount++;
	}
	Q_strncpyz( g_coopPending[i].type, type_name, sizeof( g_coopPending[i].type ) );
	Q_strncpyz( g_coopPending[i].data, data, sizeof( g_coopPending[i].data ) );
}

static void G_CoopCineCmd_KSet( void ) {
	if ( g_coopMode != COOP_MODE_GUEST ) {
		return;
	}
	char type[64], data[1024];
	Q_strncpyz( type, gi.argv( 2 ), sizeof( type ) );
	Q_strncpyz( data, gi.argv( 3 ), sizeof( data ) );
	gi.Printf( "COOP: the host's script set %s %s\n", type, data );
	if ( !Q_stricmp( type, "SET_ORIGIN" ) || !Q_stricmp( type, "SET_TELEPORT_DEST" ) ) {
		vec3_t org;	// the host's player was moved: we go next to it
		if ( sscanf( data, "%f %f %f", &org[0], &org[1], &org[2] ) == 3 ) {
			G_CoopCinePlace( org );
		}
		return;
	}
	Q3_CoopMirrorSet( type, data );
}

// a kset only reaches a partner in the world: the whole table goes once the guest has arrived
static void G_CoopCineSendObjectives( void ) {
	char text[MAX_MISSION_OBJ + 1];
	const gclient_t *client = &level.clients[0];
	for ( int i = 0; i < MAX_MISSION_OBJ; i++ ) {
		const objectives_t *obj = &client->sess.mission_objectives[i];
		text[i] = (char)( 'a' + ( obj->display ? 4 : 0 ) + ( obj->status & 3 ) );
	}
	text[MAX_MISSION_OBJ] = 0;
	G_CoopSend( "objs %s", text );
}

static void G_CoopCineCmd_Objectives( void ) {
	const char *text = gi.argv( 2 );
	if ( g_coopMode != COOP_MODE_GUEST || (int)strlen( text ) != MAX_MISSION_OBJ ) {
		return;
	}
	gclient_t *client = &level.clients[0];
	int shown = 0;
	qboolean changed = qfalse;
	for ( int i = 0; i < MAX_MISSION_OBJ; i++ ) {
		const int v = text[i] - 'a';
		if ( v < 0 || v > 7 ) {
			continue;
		}
		objectives_t *obj = &client->sess.mission_objectives[i];
		const int display = ( v & 4 ) ? OBJECTIVE_SHOW : OBJECTIVE_HIDE;
		if ( display && ( obj->display != display || obj->status != ( v & 3 ) ) ) {
			changed = qtrue;
		}
		obj->display = (qboolean)( display != OBJECTIVE_HIDE );
		obj->status = v & 3;
		shown += ( v & 4 ) ? 1 : 0;
	}
	if ( changed ) {
		missionInfo_Updated = qtrue;			// the datapad flashes, as for a kset
		gi.cvar_set( "cg_updatedDataPadObjective", "1" );
	}
	gi.Printf( "COOP: objectives from the host (%d shown)\n", shown );
}

// ---------------------------------------------------------------- mission failed without a script

void G_CoopCineMissionFailed( int statusText ) {
	if ( g_coopMode == COOP_MODE_HOST ) {
		gi.Printf( "COOP: mission failed (%d), the guest too\n", statusText );
		G_CoopSend( "missionfail %d", statusText );
	}
}

static void G_CoopCineCmd_MissionFail( void ) {
	gentity_t *self = &g_entities[0];
	if ( g_coopMode != COOP_MODE_GUEST || !self->client ) {
		return;
	}
	gi.Printf( "COOP: mission failed by the host (%s)\n", gi.argv( 2 ) );
	G_PlayerGuiltDeath();
	self->health = 0;
	statusTextIndex = atoi( gi.argv( 2 ) );
	cg.missionStatusShow = qtrue;
	self->client->respawnTime = level.time + 2000;
}

// ---------------------------------------------------------------- testing (developer 1 only)
// A headless guest cannot time its own input (a cfg with waits holds back the map load the host asks for), so
// the host's console has the guest do it: coop_testguest use | attack | exitview | hurt <ent> <dmg> | touse <ent> | goto <x> <y> <z>

void G_CoopCineTestGuest_f( void ) {
	if ( g_coopMode == COOP_MODE_HOST && gi.Cvar_VariableIntegerValue( "developer" ) && gi.argc() > 1 ) {
		int first = atoi( gi.argv( 2 ) );
		if ( isalpha( (unsigned char)gi.argv( 2 )[0] ) ) {	// an NPC by its type: numbers change from run to run
			for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
				if ( PInUse( i ) && g_entities[i].client && g_entities[i].NPC_type && !Q_stricmp( g_entities[i].NPC_type, gi.argv( 2 ) ) ) {
					first = i;
					break;
				}
			}
		}
		G_CoopSend( "test %s %d %d %d", gi.argv( 1 ), first, atoi( gi.argv( 3 ) ), atoi( gi.argv( 4 ) ) );
	}
}

static void G_CoopCineCmd_Test( void ) {
	if ( g_coopMode != COOP_MODE_GUEST || !gi.Cvar_VariableIntegerValue( "developer" ) ) {
		return;
	}
	const char *what = gi.argv( 2 );
	const int a = atoi( gi.argv( 3 ) ), b = atoi( gi.argv( 4 ) );
	const int c = atoi( gi.argv( 5 ) );
	gi.Printf( "COOP: test on the guest: %s %d %d %d\n", what, a, b, c );
	if ( !Q_stricmp( what, "attack" ) ) {
		gi.SendConsoleCommand( "+attack; wait 20; -attack\n" );
	} else if ( !Q_stricmp( what, "use" ) ) {
		gi.SendConsoleCommand( "+use; wait 20; -use\n" );
	} else if ( !Q_stricmp( what, "exitview" ) ) {
		gi.SendConsoleCommand( "exitview\n" );
	} else if ( !Q_stricmp( what, "hurt" ) ) {
		gi.SendConsoleCommand( va( "coop_hurt %d %d\n", a, b ) );
	} else if ( !Q_stricmp( what, "touse" ) ) {
		gi.SendConsoleCommand( va( "coop_use %d\n", a ) );
	} else if ( !Q_stricmp( what, "goto" ) ) {
		gi.SendConsoleCommand( va( "setviewpos %d %d %d 0\n", a, b, c ) );
	}
}

// ---------------------------------------------------------------- frame and commands

void G_CoopCineFrame( void ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	G_CoopCineFlag();
	G_CoopCineSkipFrame();
	if ( !G_CoopPartnerInWorld() ) {
		g_coopCineArrived = g_coopCineAsked = qfalse;
		return;
	}
	if ( g_coopMode == COOP_MODE_HOST && !g_coopCineArrived ) {
		g_coopCineArrived = qtrue;
		if ( in_camera ) {
			gi.Printf( "COOP: the guest came in during a cutscene\n" );
			G_CoopCineCam( "enable" );
		}
		G_CoopCineSendObjectives();
		for ( int i = 0; i < g_coopPendingCount; i++ ) {
			gi.Printf( "COOP: kset %s %s (set before the guest came)\n", g_coopPending[i].type, g_coopPending[i].data );
			G_CoopSend( "kset \"%s\" \"%s\"", g_coopPending[i].type, g_coopPending[i].data );
		}
		g_coopPendingCount = 0;
	}
	if ( g_coopMode == COOP_MODE_GUEST && !g_coopCineAsked && gi.Coop_WorldSynced && gi.Coop_WorldSynced() ) {
		g_coopCineAsked = qtrue;
		G_CoopSend( "cam req" );
	}
}

qboolean G_CoopCineCommand( const char *name ) {
	static const struct { const char *name; void ( *fn )( void ); } cmds[] = {
		{ "cam",			G_CoopCineCmd_Cam },
		{ "voice",			G_CoopCineCmd_Voice },
		{ "skipreq",		G_CoopCineCmd_SkipRequest },
		{ "kset",			G_CoopCineCmd_KSet },
		{ "objs",			G_CoopCineCmd_Objectives },
		{ "missionfail",	G_CoopCineCmd_MissionFail },
		{ "test",			G_CoopCineCmd_Test },
	};
	for ( size_t i = 0; i < ARRAY_LEN( cmds ); i++ ) {
		if ( !Q_stricmp( name, cmds[i].name ) ) {
			cmds[i].fn();
			return qtrue;
		}
	}
	return qfalse;
}
