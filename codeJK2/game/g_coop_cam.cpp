#include "g_headers.h"
#include "g_local.h"
#include "g_functions.h"
#include "g_coop.h"
#include "g_icarus.h"
#include "../icarus/interface.h"
#include "../cgame/cg_local.h"
#include "g_roff.h"
#include "Q3_Interface.h"
#include "../../code/coop/coop_skip.h"
#include "../../code/coop/coop_standin.h"
#include <stddef.h>
#include <string.h>

extern cvar_t	*g_skippingcin;

// Cutscenes (design 14, 21): the host's scripts drive the camera; every camera call also goes to the
// guest, whose cgame plays it in step (its clock follows the host's). Both players are locked like the
// SP player (in_camera); the host pulls every NPC home for the cutscene. Skipping needs both players'
// use key, or the host pressing it twice.
// A camera call only reaches a guest that is in the world, and most levels start with a cutscene the
// host's first frames turn on while the guest is still loading. So the host sends "cam enable" when the
// guest arrives in a running cutscene, and once the guest has the host's world (replicas in place) it
// asks with "cam req" for the whole camera and the entities' camera groups.

extern bool		in_camera;
extern camera_t	client_camera;
extern void		G_StartCinematicSkip( void );

#define COOP_SKIP_WINDOW_MS		10000
#define COOP_SKIP_DOUBLE_MS		1500
#define COOP_FAR_FROM_KYLE		1024.0f

static void G_CoopCamSend( const char *fmt, ... ) {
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

// ---------------------------------------------------------------- ICARUS camera calls (host)

static void G_CoopCamEnable( void ) {
	CGCam_Enable();
	G_CoopPullAllToHost( qtrue );
	if ( g_coopMode == COOP_MODE_HOST ) {
		gi.Printf( "COOP: camera on (guest %s)\n", G_CoopPartnerInWorld() ? "in the world" : "not in yet" );
	}
	G_CoopCamSend( "enable" );
}

static void G_CoopCamDisable( void ) {
	CGCam_Disable();
	if ( g_coopMode == COOP_MODE_HOST ) {
		gi.Printf( "COOP: camera off\n" );
	}
	G_CoopPullAllToHost( qfalse );
	// design 21: player 2 comes back where the script left its role (the companion standing in), or next to Kyle.
	// A cutscene actor standing in (cinematicNN_*) is no such spot: it stays where the map put it for its own
	// cutscene (yavin_final: cinematic37_luke in the ending's sealed room while cinematic34 plays in Desann's arena)
	const gentity_t *standIn = G_CoopStandIn();
	const qboolean role = (qboolean)CoopStandIn_CameraOffToRole( standIn != NULL, standIn ? standIn->script_targetname : NULL, G_CoopP2Name() );
	const gentity_t *spot = role ? standIn : &g_entities[0];
	if ( g_coopMode == COOP_MODE_HOST && standIn && !role && G_CoopPartnerInWorld() ) {
		gi.Printf( "COOP: player 2 comes back next to Kyle, not at %s (%d): a cutscene actor, not the companion\n",
			standIn->script_targetname ? standIn->script_targetname : standIn->NPC_type, standIn->s.number );
	}
	G_CoopCamSend( "disable %.0f %.0f %.0f %d", spot->currentOrigin[0], spot->currentOrigin[1], spot->currentOrigin[2], role ? 1 : 0 );
}

static void G_CoopCamZoom( float fov, float duration ) {
	CGCam_Zoom( fov, duration );
	G_CoopCamSend( "zoom %g %g", fov, duration );
}

static void G_CoopCamMove( vec3_t dest, float duration ) {
	CGCam_Move( dest, duration );
	G_CoopCamSend( "move %g %g %g %g", dest[0], dest[1], dest[2], duration );
}

static void G_CoopCamPan( vec3_t dest, vec3_t dir, float duration ) {
	CGCam_Pan( dest, dir, duration );
	G_CoopCamSend( "pan %g %g %g %g %g %g %g", dest[0], dest[1], dest[2], dir[0], dir[1], dir[2], duration );
}

static void G_CoopCamRoll( float angle, float duration ) {
	CGCam_Roll( angle, duration );
	G_CoopCamSend( "roll %g %g", angle, duration );
}

static void G_CoopCamFollow( const char *name, float speed, float initLerp ) {
	CGCam_Follow( name, speed, initLerp );
	G_CoopCamSend( "follow \"%s\" %g %g", name ? name : "", speed, initLerp );
}

static void G_CoopCamTrack( const char *name, float speed, float initLerp ) {
	CGCam_Track( name, speed, initLerp );
	G_CoopCamSend( "track \"%s\" %g %g", name ? name : "", speed, initLerp );
}

static void G_CoopCamDistance( float dist, float initLerp ) {
	CGCam_Distance( dist, initLerp );
	G_CoopCamSend( "distance %g %g", dist, initLerp );
}

static void G_CoopCamFade( float sr, float sg, float sb, float sa, float dr, float dg, float db, float da, float duration ) {
	vec4_t src = { sr, sg, sb, sa }, dst = { dr, dg, db, da };
	CGCam_Fade( src, dst, duration );
	G_CoopCamSend( "fade %g %g %g %g %g %g %g %g %g", sr, sg, sb, sa, dr, dg, db, da, duration );
}

static void G_CoopCamPath( const char *name ) {
	CGCam_StartRoff( G_NewString( name ) );
	G_CoopCamSend( "path \"%s\"", name );
}

static void G_CoopCamShake( float intensity, int duration ) {
	CGCam_Shake( intensity, duration );
	G_CoopCamSend( "shake %g %d", intensity, duration );
}

void G_CoopHookCamera( interface_export_t *pe ) {
	pe->I_CameraEnable = G_CoopCamEnable;
	pe->I_CameraDisable = G_CoopCamDisable;
	pe->I_CameraZoom = G_CoopCamZoom;
	pe->I_CameraMove = G_CoopCamMove;
	pe->I_CameraPan = G_CoopCamPan;
	pe->I_CameraRoll = G_CoopCamRoll;
	pe->I_CameraTrack = G_CoopCamTrack;
	pe->I_CameraFollow = G_CoopCamFollow;
	pe->I_CameraDistance = G_CoopCamDistance;
	pe->I_CameraShake = G_CoopCamShake;
	pe->I_CameraFade = G_CoopCamFade;
	pe->I_CameraPath = G_CoopCamPath;
}

// camera groups live on entities the guest only has as replicas (Q3_SetCameraGroup and friends)
void G_CoopCamGroup( const gentity_t *ent, const char *group ) {
	if ( g_coopMode == COOP_MODE_HOST ) {
		G_CoopSend( "cam group %d \"%s\"", G_CoopWireNum( ent->s.number ), group ? group : "" );
	}
}

void G_CoopCamGroupSettings( void ) {
	G_CoopCamSend( "groupset %g \"%s\"", client_camera.cameraGroupZOfs, client_camera.cameraGroupTag );
}

// ---------------------------------------------------------------- the whole camera, for a guest that comes late
// Every field of camera_t, by name, so a camera half way through a move, pan, zoom, fade, follow, track or
// roff goes on from the same point. Times go as "ms from now" (each side's cg.time), the track entity in
// the partner's numbering.

typedef enum {
	CCF_FLOAT,		// float
	CCF_INT,		// int / qboolean
	CCF_BOOL,		// bool
	CCF_FTIME,		// float, a cg.time
	CCF_ITIME,		// int, a cg.time
	CCF_ENT,		// int, an entity number
	CCF_STR			// char[MAX_QPATH]
} coopCamFieldType_t;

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

#define COOP_CAM_FIELDS		( (int)( sizeof( coopCamFields ) / sizeof( coopCamFields[0] ) ) )
#define COOP_CAM_CHUNK		700		// one "cam set" command stays well under the 1022-byte wire limit

// host: "cam set <first field> <values...>" commands, then "cam setdone <field count>"
static void G_CoopCamSendState( void ) {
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
				vlen += Com_sprintf( val + vlen, sizeof( val ) - vlen, " %d", num >= 0 && num < ENTITYNUM_WORLD ? G_CoopWireNum( num ) : num );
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
static void G_CoopCamSetFields( void ) {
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
			case CCF_ENT: {
				const int num = atoi( s );
				*(int *)p = num;		// the host sent it translated (the sender translates, as every cam command)
				break;
			}
			case CCF_STR:	Q_strncpyz( (char *)p, s, MAX_QPATH ); break;
			}
		}
	}
}

// host: the guest has our world now; give it the camera groups and, in a cutscene, the camera
static void G_CoopCmd_CamRequest( void ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	int groups = 0;
	for ( int i = 0; i < ENTITYNUM_WORLD; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->cameraGroup && ent->cameraGroup[0] ) {
			G_CoopCamGroup( ent, ent->cameraGroup );
			groups++;
		}
	}
	gi.Printf( "COOP: the guest asked for the camera (in a cutscene %d, %d camera groups)\n", in_camera ? 1 : 0, groups );
	if ( in_camera ) {
		G_CoopCamSend( "enable" );
		G_CoopCamSendState();
	}
}

static qboolean g_coopCamArrived, g_coopCamAsked;

void G_CoopCamFrame( void ) {
	// the engine flags the host's snapshots and stamps its commands while a cutscene runs (the guest's buffer)
	static int inCutscene = -1;
	const int now = ( g_coopMode == COOP_MODE_HOST && in_camera ) ? 1 : 0;
	if ( now != inCutscene ) {
		inCutscene = now;
		gi.cvar_set( "coop_inCutscene", now ? "1" : "0" );
	}
	if ( !G_CoopPartnerInWorld() ) {
		g_coopCamArrived = g_coopCamAsked = qfalse;
		return;
	}
	if ( g_coopMode == COOP_MODE_HOST && !g_coopCamArrived ) {
		g_coopCamArrived = qtrue;
		if ( in_camera ) {		// before "near": the guest waits for the cutscene's end to place it (design 21)
			gi.Printf( "COOP: the guest came in during a cutscene\n" );
			G_CoopCamSend( "enable" );
		}
	}
	if ( g_coopMode == COOP_MODE_GUEST && !g_coopCamAsked && gi.Coop_WorldSynced && gi.Coop_WorldSynced() ) {
		g_coopCamAsked = qtrue;
		G_CoopSend( "cam req" );
	}
}

// ---------------------------------------------------------------- guest: play the host's camera

static float G_CoopArgF( int i ) {
	return atof( gi.argv( i ) );
}

static void G_CoopCmd_Cam( void ) {
	const char *op = gi.argv( 2 );
	if ( !Q_stricmp( op, "req" ) ) {
		G_CoopCmd_CamRequest();
		return;
	}
	if ( g_coopMode != COOP_MODE_GUEST ) {
		return;
	}
	if ( !Q_stricmp( op, "enable" ) ) {
		if ( !in_camera ) {
			gi.Printf( "COOP: camera on\n" );
		}
		CGCam_Enable();
	} else if ( !Q_stricmp( op, "set" ) ) {
		G_CoopCamSetFields();
	} else if ( !Q_stricmp( op, "setdone" ) ) {
		if ( atoi( gi.argv( 3 ) ) != COOP_CAM_FIELDS ) {
			gi.Printf( "COOP: the host's camera has %s fields, ours %d\n", gi.argv( 3 ), COOP_CAM_FIELDS );
		}
		if ( ( client_camera.info_state & CAMERA_ROFFING ) && !G_LoadRoff( client_camera.sRoff ) ) {
			client_camera.info_state &= ~CAMERA_ROFFING;
		}
		gi.Printf( "COOP: joined the host's cutscene (camera at %.0f %.0f %.0f, state 0x%x%s%s)\n",
			client_camera.origin[0], client_camera.origin[1], client_camera.origin[2], client_camera.info_state,
			client_camera.cameraGroup[0] ? ", following " : "", client_camera.cameraGroup );
	} else if ( !Q_stricmp( op, "disable" ) ) {
		if ( in_camera ) {
			gi.Printf( "COOP: camera off\n" );
		}
		CGCam_Disable();
		const vec3_t spot = { G_CoopArgF( 3 ), G_CoopArgF( 4 ), G_CoopArgF( 5 ) };
		const qboolean role = (qboolean)( atoi( gi.argv( 6 ) ) != 0 );
		gentity_t *self = &g_entities[0];
		const float away = self->client ? Distance( self->currentOrigin, spot ) : 0;
		if ( self->client && ( role || away > COOP_FAR_FROM_KYLE || away < 48 ) ) {
			G_CoopTeleportNear( self, spot );	// design 21: where the role ended, back next to Kyle, or off his spot
		}
	} else if ( !Q_stricmp( op, "zoom" ) ) {
		CGCam_Zoom( G_CoopArgF( 3 ), G_CoopArgF( 4 ) );
	} else if ( !Q_stricmp( op, "move" ) ) {
		vec3_t dest = { G_CoopArgF( 3 ), G_CoopArgF( 4 ), G_CoopArgF( 5 ) };
		CGCam_Move( dest, G_CoopArgF( 6 ) );
	} else if ( !Q_stricmp( op, "pan" ) ) {
		vec3_t dest = { G_CoopArgF( 3 ), G_CoopArgF( 4 ), G_CoopArgF( 5 ) };
		vec3_t dir = { G_CoopArgF( 6 ), G_CoopArgF( 7 ), G_CoopArgF( 8 ) };
		CGCam_Pan( dest, dir, G_CoopArgF( 9 ) );
	} else if ( !Q_stricmp( op, "roll" ) ) {
		CGCam_Roll( G_CoopArgF( 3 ), G_CoopArgF( 4 ) );
	} else if ( !Q_stricmp( op, "follow" ) ) {
		CGCam_Follow( G_NewString( gi.argv( 3 ) ), G_CoopArgF( 4 ), G_CoopArgF( 5 ) );
	} else if ( !Q_stricmp( op, "track" ) ) {
		CGCam_Track( G_NewString( gi.argv( 3 ) ), G_CoopArgF( 4 ), G_CoopArgF( 5 ) );
	} else if ( !Q_stricmp( op, "distance" ) ) {
		CGCam_Distance( G_CoopArgF( 3 ), G_CoopArgF( 4 ) );
	} else if ( !Q_stricmp( op, "fade" ) ) {
		vec4_t src = { G_CoopArgF( 3 ), G_CoopArgF( 4 ), G_CoopArgF( 5 ), G_CoopArgF( 6 ) };
		vec4_t dst = { G_CoopArgF( 7 ), G_CoopArgF( 8 ), G_CoopArgF( 9 ), G_CoopArgF( 10 ) };
		CGCam_Fade( src, dst, G_CoopArgF( 11 ) );
	} else if ( !Q_stricmp( op, "path" ) ) {
		CGCam_StartRoff( G_NewString( gi.argv( 3 ) ) );
	} else if ( !Q_stricmp( op, "shake" ) ) {
		CGCam_Shake( G_CoopArgF( 3 ), atoi( gi.argv( 4 ) ) );
	} else if ( !Q_stricmp( op, "group" ) ) {
		const int num = atoi( gi.argv( 3 ) );
		if ( num >= 0 && num < ENTITYNUM_WORLD && g_entities[num].inuse ) {
			g_entities[num].cameraGroup = gi.argv( 4 )[0] ? G_NewString( gi.argv( 4 ) ) : NULL;
		}
	} else if ( !Q_stricmp( op, "groupset" ) ) {
		client_camera.cameraGroupZOfs = G_CoopArgF( 3 );
		Q_strncpyz( client_camera.cameraGroupTag, gi.argv( 4 ), sizeof( client_camera.cameraGroupTag ) );
	}
}

// ---------------------------------------------------------------- skipping (design 21)

static int g_coopSkipHost, g_coopSkipGuest;
static coopSkip_t g_coopSkip;		// a skip that began before the cutscene named its skip script (coop_skip.h)

// G_StartCinematicSkip (host): a skip begins; hasScript: the cutscene's skip script is already named
void G_CoopSkipBegin( qboolean hasScript ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	CoopSkip_Begin( &g_coopSkip, hasScript );
	if ( !hasScript ) {
		gi.Printf( "COOP: cutscene skip began before the cutscene named its skip script: fast-forward until it does\n" );
	}
}

// G_StopCinematicSkip, and the skip's end when the camera goes off
void G_CoopSkipEnd( void ) {
	CoopSkip_End( &g_coopSkip );
}

// Q3_SetCinematicSkipScript (host): the cutscene named its skip script (script: "" when it cleared it)
void G_CoopSkipScriptNamed( const char *script ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	CoopSkip_ScriptNamed( &g_coopSkip, g_skippingcin->integer, in_camera, script );
}

// G_RunFrame (host): the skip that began without a script runs the one the cutscene has named since, as a press
// would have run it then (G_StartCinematicSkip). Outside the script command that named it: a frame later.
void G_CoopSkipFrame( void ) {
	if ( g_coopMode != COOP_MODE_HOST || !CoopSkip_TakeDue( &g_coopSkip, g_skippingcin->integer, in_camera )
		|| !cinematicSkipScript[0] ) {
		return;
	}
	gi.Printf( "COOP: cutscene skip runs %s, named after the skip began\n", cinematicSkipScript );
	ICARUS_RunScript( &g_entities[0], va( "%s/%s", Q3_SCRIPT_DIR, cinematicSkipScript ) );
	memset( cinematicSkipScript, 0, sizeof( cinematicSkipScript ) );
}

static void G_CoopSkipNow( void ) {
	g_coopSkipHost = g_coopSkipGuest = 0;
	G_StartCinematicSkip();
}

// the local player pressed use in a cutscene: qtrue = skip now (solo, or both want it)
qboolean G_CoopCinematicSkipPressed( void ) {
	if ( !G_CoopPartnerInWorld() ) {
		return qtrue;
	}
	if ( g_coopMode == COOP_MODE_GUEST ) {
		G_CoopSend( "skipreq" );
		G_CoopCenterPrint( "Preskoceni pozadano, ceka se na partnera" );
		return qfalse;
	}
	const qboolean doublePress = (qboolean)( g_coopSkipHost && level.time - g_coopSkipHost < COOP_SKIP_DOUBLE_MS );
	const qboolean guestWants = (qboolean)( g_coopSkipGuest && level.time - g_coopSkipGuest < COOP_SKIP_WINDOW_MS );
	g_coopSkipHost = level.time;
	if ( doublePress || guestWants ) {
		g_coopSkipHost = g_coopSkipGuest = 0;
		return qtrue;
	}
	G_CoopCenterPrint( "Ceka se na partnera (dalsi stisk preskoci)" );
	return qfalse;
}

static void G_CoopCmd_SkipRequest( void ) {
	if ( g_coopMode != COOP_MODE_HOST || !in_camera || g_skippingcin->integer ) {	// already skipping: nothing to ask
		return;
	}
	g_coopSkipGuest = level.time;
	if ( g_coopSkipHost && level.time - g_coopSkipHost < COOP_SKIP_WINDOW_MS ) {
		G_CoopSkipNow();
		return;
	}
	G_CoopCenterPrint( "Partner chce preskocit cutscenu" );
}

void G_CoopCamCommand( const char *name ) {
	if ( !Q_stricmp( name, "cam" ) ) {
		G_CoopCmd_Cam();
	} else if ( !Q_stricmp( name, "skipreq" ) ) {
		G_CoopCmd_SkipRequest();
	}
}
