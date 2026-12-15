// coop: video cutscenes of two players (issue #33, coop_cine.h).
//
// Every machine plays its own video and a key stops only that one (cl_keys.cpp, cl_cin.cpp). This file tells the
// partner when a video plays or is skipped ("coop_vid 1/0", "coop_vidskip"), makes the host's game stand still while a
// video plays on either machine, and holds the start of a map-start cutscene or video until the guest is in the world.
#include "coop_local.h"
#include "coop_cine.h"
#include "../client/client.h"

extern qboolean	CL_IsRunningInGameCinematic( void );
extern qboolean	CL_InGameCinematicOnStandBy( void );

#define COOP_CINE_DEFERRED_MAX	4

static cvar_t			*coop_videoMax;		// seconds a video of one player stands the game still, 0 = no limit
static cvar_t			*coop_startHold;	// seconds the host's map start waits for the guest, 0 = no hold
static coopCineStill_t	still;
static coopCineHold_t	hold;
static qboolean			sentLocal;			// the video state we last told the partner
static qboolean			peerVideo;			// the partner's video plays
static qboolean			toldStill;			// host: the video pause we last announced
static qboolean			holdAnnounced;
static char				deferred[COOP_CINE_DEFERRED_MAX][MAX_QPATH];	// host: videos whose start waited for the guest
static int				deferredCount;

static void CoopCine_Hint( const char *text ) {
	if ( text && com_sv_running && com_sv_running->integer ) {
		Cmd_ExecuteString( va( "coop_hint \"%s\"", text ) );	// the game's console command: a center print on this machine
	}
}

// the name without directory and extension: scripts say "jk0101_sw", the engine plays "video/jk0101_sw.roq"
static void CoopCine_Base( const char *path, char *out, int size ) {
	const char *slash = strrchr( path, '/' );
	const char *back = strrchr( path, '\\' );
	if ( back && ( !slash || back > slash ) ) {
		slash = back;
	}
	Q_strncpyz( out, slash ? slash + 1 : path, size );
	char *dot = strrchr( out, '.' );
	if ( dot ) {
		*dot = 0;
	}
}

static qboolean CoopCine_HostLinked( void ) {
	return (qboolean)( coop.role == COOP_ROLE_HOST && coop.state == COOP_LINK_ACTIVE );
}

static void CoopCine_HoldInput( coopCineHoldIn_t *in ) {
	memset( in, 0, sizeof( *in ) );
	in->linked = CoopCine_HostLinked();
	in->localReady = ( Coop_LocalMapReady() && cls.state == CA_ACTIVE ) ? 1 : 0;
	in->guestIn = Coop_HostGuestInWorld() ? 1 : 0;
	in->trigger = ( ( coop_inCutscene && coop_inCutscene->integer ) || CL_InGameCinematicOnStandBy() ) ? 1 : 0;
	in->now = Sys_Milliseconds();
	in->maxMs = coop_startHold && coop_startHold->value > 0 ? (int)( coop_startHold->value * 1000.0f ) : 0;
}

// Coop_SessionMapLoaded: the host loaded a map with the link up; the guest is told to load it as well
void Coop_CineMapLoaded( void ) {
	const int ms = coop_startHold && coop_startHold->value > 0 ? (int)( coop_startHold->value * 1000.0f ) : 0;
	memset( deferred, 0, sizeof( deferred ) );
	deferredCount = 0;
	holdAnnounced = qfalse;
	peerVideo = qfalse;		// a video of the old map ended with its load, but the partner can only say so after its own load
	if ( CoopCine_HostLinked() ) {
		CoopCineHold_Arm( &hold, Sys_Milliseconds(), ms );
	} else {
		CoopCineHold_Arm( &hold, 0, 0 );
	}
}

// host, Coop_MenuPause every frame: qtrue = the start of a cutscene or video waits for the guest, the game stands still
qboolean Coop_CineStartHold( void ) {
	if ( !hold.armed && !hold.timedOut ) {
		return qfalse;
	}
	coopCineHoldIn_t in;
	CoopCine_HoldInput( &in );
	const qboolean stand = (qboolean)CoopCineHold_Step( &hold, &in );
	if ( stand && !holdAnnounced ) {
		holdAnnounced = qtrue;
		Com_Printf( "COOP: the cutscene waits for the guest to come into the world (at most %d s)\n", in.maxMs / 1000 );
		CoopCine_Hint( CoopCine_HoldText() );
	}
	if ( CoopCineHold_TakeTimeout( &hold ) ) {
		Com_Printf( "COOP: the guest did not come in %d s, the cutscene starts without it\n", in.maxMs / 1000 );
		CoopCine_Hint( CoopCine_HoldTimeoutText() );
	}
	return stand;
}

// CL_PlayInGameCinematic_f, SCR_DrawCinematic: qtrue = a video must not start yet, the guest is not in the world
qboolean Coop_CineVideoWaits( void ) {
	if ( !hold.armed ) {
		return qfalse;
	}
	coopCineHoldIn_t in;
	CoopCine_HoldInput( &in );
	return (qboolean)CoopCineHold_Waiting( &hold, &in );
}

// CL_PlayInGameCinematic_f (host): the script asked for a video. While the guest is not in the world its copy of the
// script's SET_VIDEO_PLAY was dropped, so the host passes it on when it starts the video (Coop_CineVideoStarted)
void Coop_CineVideoRequested( const char *name ) {
	if ( !Coop_CineVideoWaits() || !name || !name[0] || deferredCount >= COOP_CINE_DEFERRED_MAX ) {
		return;
	}
	Q_strncpyz( deferred[deferredCount++], name, sizeof( deferred[0] ) );
}

// PlayCinematic (an in-game video really starts): the guest plays the ones whose copy was lost
void Coop_CineVideoStarted( const char *path ) {
	char base[MAX_QPATH], other[MAX_QPATH];
	CoopCine_Base( path, base, sizeof( base ) );
	for ( int i = 0; i < deferredCount; i++ ) {
		CoopCine_Base( deferred[i], other, sizeof( other ) );
		if ( Q_stricmp( base, other ) ) {
			continue;
		}
		const qboolean send = (qboolean)( CoopCine_HostLinked() && Coop_HostGuestInWorld() && !strchr( deferred[i], '"' ) );
		if ( send ) {
			Com_Printf( "COOP: the guest plays %s as well (its start waited for it)\n", deferred[i] );
			Coop_SendGameCommand( va( "kset \"SET_VIDEO_PLAY\" \"%s\"", deferred[i] ) );
		}
		memmove( deferred[i], deferred[i + 1], sizeof( deferred[0] ) * ( deferredCount - i - 1 ) );
		deferredCount--;
		break;
	}
}

// host, Coop_MenuPause every frame: qtrue = a video plays on either machine, the game stands still (what single
// player does with cl_paused, which SV_CheckPaused ignores while linked)
qboolean Coop_CineVideoPause( qboolean *byHostVideo ) {
	coopCineStillIn_t in;
	memset( &in, 0, sizeof( in ) );
	in.local = CL_IsRunningInGameCinematic() ? 1 : 0;
	in.peer = peerVideo ? 1 : 0;
	in.now = Sys_Milliseconds();
	in.maxMs = coop_videoMax && coop_videoMax->value > 0 ? (int)( coop_videoMax->value * 1000.0f ) : 0;
	const qboolean stand = (qboolean)CoopCineStill_Step( &still, &in );
	if ( byHostVideo ) {
		*byHostVideo = (qboolean)in.local;
	}
	if ( stand != toldStill ) {
		toldStill = stand;
		Com_Printf( "COOP: the game %s (video: host %d, guest %d)\n", stand ? "stands still" : "goes on", in.local, in.peer );
		if ( stand && !in.local ) {
			CoopCine_Hint( CoopCine_WaitText() );
		}
	}
	return stand;
}

// SCR_StopCinematic: a key on this machine stopped our in-game video
void Coop_CineLocalSkipped( void ) {
	if ( coop.state != COOP_LINK_ACTIVE ) {
		return;
	}
	Coop_AddReliable( "coop_vidskip" );
	CoopCine_Hint( CoopCine_SkipperText( peerVideo ) );
	Com_Printf( "COOP: our video was skipped (the partner's %s)\n", peerVideo ? "still plays" : "does not play" );
}

// Coop_Frame: tell the partner when our video starts or ends
void Coop_CineFrame( void ) {
	if ( coop.state != COOP_LINK_ACTIVE ) {
		return;
	}
	const qboolean local = CL_IsRunningInGameCinematic();
	if ( local != sentLocal && Coop_AddReliable( va( "coop_vid %d", local ? 1 : 0 ) ) ) {
		sentLocal = local;
	}
}

void Coop_CineLinkDown( void ) {
	memset( &still, 0, sizeof( still ) );
	memset( &hold, 0, sizeof( hold ) );
	sentLocal = peerVideo = toldStill = holdAnnounced = qfalse;
	memset( deferred, 0, sizeof( deferred ) );
	deferredCount = 0;
}

// the reliable commands of this module (Coop_ExecuteReliableCmd); the command is tokenized
qboolean Coop_CineCommand( const char *c ) {
	if ( !Q_stricmp( c, "coop_vid" ) ) {			// the partner's video starts (1) or ends (0)
		peerVideo = (qboolean)( atoi( Cmd_Argv( 1 ) ) != 0 );
		return qtrue;
	}
	if ( !Q_stricmp( c, "coop_vidskip" ) ) {		// the partner skipped its video with a key
		CoopCine_Hint( CoopCine_WatcherText( CL_IsRunningInGameCinematic() ) );
		return qtrue;
	}
	return qfalse;
}

void Coop_CineInit( void ) {
	coop_videoMax = Cvar_Get( "coop_videoMax", "300", CVAR_ARCHIVE );	// seconds a video of one player can stand the partner's game still, 0 = no limit
	coop_startHold = Cvar_Get( "coop_startHold", "30", CVAR_ARCHIVE );	// seconds the host's map-start cutscene or video waits for the guest, 0 = no wait
}
