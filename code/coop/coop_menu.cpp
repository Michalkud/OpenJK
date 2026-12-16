// coop: the game stands still for both players while either has the menu open (issue #11, coop_pause.h).
//
// The host owns the clock. Its SV_CheckPaused asks Coop_MenuPause: while its own menu or the guest's is open (the
// guest says so with "coop_menu 1/0") the server does not run, and the guest is told ("coop_pause 1/0") so its
// server stands still too (Coop_GuestPaused). Both clients then freeze their picture like single player does
// (cl_paused 1: the menu sets it itself, a pause for the partner's menu is held here). The link keeps running: a
// paused loop still sends and answers packets, so nobody times out. The console does not pause (as in single
// player, it opens over a running game, and so does the datapad, #28). Loading screens are not paused.
#include "coop_local.h"
#include "coop_pause.h"
#include "coop_cine.h"
#include "coop_flow.h"

extern int		Key_GetCatcher( void );
extern qboolean	CL_IsRunningInGameCinematic( void );
extern qboolean	uiDataPadOpen;		// ui_atoms.cpp: the datapad is the open menu

static coopPause_t	pauseState;
static qboolean		sentMenu;		// guest: the menu state we told the host
static qboolean		peerMenu;		// host: the guest's menu is open
static qboolean		hostPaused;		// guest: the host says the game stands still
static qboolean		toldPaused;		// host: what we last told the guest
static qboolean		clientHeld;		// we set cl_paused 1 for the partner's menu (not the menu itself)
static qboolean		resumeNow;
static cvar_t		*coop_pauseMax;

void CoopSnapshot_ClockResync( void );	// coop_snapshot.cpp

static void CoopMenu_Hint( const char *text ) {
	if ( com_sv_running && com_sv_running->integer ) {
		Cmd_ExecuteString( va( "coop_hint \"%s\"", text ) );	// the game's console command: a center print on this machine
	}
}

// this machine's own menu is open (an in-game cinematic's pause is not a menu, nor is the datapad: it opens over a
// running game like the console, issue #28)
static qboolean CoopMenu_LocalMenu( void ) {
	return (qboolean)CoopPause_MenuOpen( cl_paused && cl_paused->integer, Key_GetCatcher() & KEYCATCH_UI, uiDataPadOpen, CL_IsRunningInGameCinematic() );
}

// the picture stands still while the partner's menu pauses us; our own menu does it itself
static void CoopMenu_ApplyClient( qboolean want ) {
	if ( want ) {
		if ( !cl_paused->integer ) {
			Cvar_Set( "cl_paused", "1" );
		}
		clientHeld = qtrue;
	} else if ( clientHeld ) {
		clientHeld = qfalse;
		if ( !CoopMenu_LocalMenu() && !CL_IsRunningInGameCinematic() ) {	// a video holds cl_paused itself until it ends
			Cvar_Set( "cl_paused", "0" );
		}
	}
}

static void CoopMenu_Reset( void ) {
	if ( clientHeld ) {
		CoopMenu_ApplyClient( qfalse );
	}
	memset( &pauseState, 0, sizeof( pauseState ) );
	sentMenu = peerMenu = hostPaused = toldPaused = resumeNow = qfalse;
}

// host, SV_CheckPaused every frame: qtrue = the game stands still for the menu of either player
qboolean Coop_MenuPause( void ) {
#ifndef JK2_MODE
	if ( coop.role == COOP_ROLE_GUEST && coop.state == COOP_LINK_ACTIVE ) {
		return qfalse;	// SV_CheckPaused asks on the guest too: resetting here would forget what we told the host
	}				// (our menu would stay "open" for it, and its pause of us would not hold)
#endif
	if ( coop.role != COOP_ROLE_HOST || coop.state != COOP_LINK_ACTIVE ) {
		if ( pauseState.active || clientHeld || peerMenu || toldPaused ) {
			CoopMenu_Reset();
		}
		return qfalse;
	}
	coopPauseIn_t in;
	memset( &in, 0, sizeof( in ) );
	in.localMenu = CoopMenu_LocalMenu();
	in.partnerMenu = peerMenu;
	in.loading = ( coop.localLoading || coop.peerLoading ) ? 1 : 0;
	in.now = Sys_Milliseconds();
	in.maxMs = coop_pauseMax && coop_pauseMax->value > 0 ? (int)( coop_pauseMax->value * 1000.0f ) : 0;
	in.resume = resumeNow;
#ifndef JK2_MODE
	if ( CoopFlow_HostStory() ) {
		in.maxMs = 0;	// the level is over and its story menus are open: nothing runs behind them
	}
#endif
	resumeNow = qfalse;
	const qboolean wasTimedOut = (qboolean)pauseState.timedOut;
	const qboolean menuPaused = (qboolean)CoopPause_Step( &pauseState, &in );
	// issue #33: a video on either machine stands the game still as well (coop_video.cpp); who watches goes with
	// the message: 0 the host's menu, 1 the guest's menu, 2 the host's video, 3 the guest's video
	qboolean hostVideo = qfalse;
	const qboolean videoPaused = Coop_CineVideoPause( &hostVideo );
	const qboolean paused = (qboolean)( menuPaused || videoPaused );
	if ( paused != toldPaused ) {
		toldPaused = paused;
		const qboolean ended = (qboolean)( !paused && pauseState.timedOut && !wasTimedOut );
		const int reason = menuPaused ? ( in.localMenu ? 0 : 1 ) : ( hostVideo ? 2 : 3 );
		Coop_AddReliable( va( "coop_pause %d %d %d", paused ? 1 : 0, reason, ended ? 1 : 0 ) );
		Com_Printf( "COOP: the game %s (%s menu open)\n", paused ? "stands still" : ended ? "goes on, the pause ran out" : "goes on",
			in.localMenu ? "the host's" : peerMenu ? "the guest's" : "no" );
		if ( ended ) {
			CoopMenu_Hint( CoopPause_EndedText() );
		}
	}
	// the host's map start waits for the guest (coop_video.cpp): the host stands still, the guest is still loading
	// and is not told
	const qboolean startHold = Coop_CineStartHold();
	CoopMenu_ApplyClient( (qboolean)( ( paused && !in.localMenu ) || startHold ) );
	return (qboolean)( paused || startHold );
}

#ifndef JK2_MODE
qboolean Coop_PeerMenuOpen( void ) {
	return peerMenu;
}
#endif

// guest, SV_CheckPaused every frame: the host's game stands still, so does ours
qboolean Coop_GuestPaused( void ) {
	if ( coop.role != COOP_ROLE_GUEST || coop.state != COOP_LINK_ACTIVE ) {
		if ( hostPaused || clientHeld ) {
			CoopMenu_Reset();
		}
		return qfalse;
	}
	CoopMenu_ApplyClient( (qboolean)( hostPaused && !CoopMenu_LocalMenu() ) );
	return hostPaused;
}

// Coop_Frame: the guest tells the host when its menu opens and closes
void Coop_MenuFrame( void ) {
	if ( coop.role != COOP_ROLE_GUEST ) {
		return;
	}
	if ( coop.state != COOP_LINK_ACTIVE ) {
		if ( sentMenu || hostPaused || clientHeld ) {
			CoopMenu_Reset();
		}
		return;
	}
	const qboolean menu = CoopMenu_LocalMenu();
	if ( menu != sentMenu && Coop_AddReliable( va( "coop_menu %d", menu ? 1 : 0 ) ) ) {
		sentMenu = menu;
	}
}

// the reliable commands of this module (Coop_ExecuteReliableCmd); the command is tokenized
qboolean Coop_MenuCommand( const char *c ) {
	if ( !Q_stricmp( c, "coop_menu" ) ) {			// host: the guest's menu opened or closed
		if ( coop.role == COOP_ROLE_HOST ) {
			const qboolean open = (qboolean)( atoi( Cmd_Argv( 1 ) ) != 0 );
			if ( open != peerMenu ) {
				peerMenu = open;
				Com_Printf( "COOP: the guest's menu %s\n", open ? "opened" : "closed" );
				if ( open ) {
					CoopMenu_Hint( CoopPause_PartnerText() );
				}
			}
		}
		return qtrue;
	}
	if ( !Q_stricmp( c, "coop_pause" ) ) {			// guest: the host's game stands still / goes on
		if ( coop.role == COOP_ROLE_GUEST ) {
			const qboolean paused = (qboolean)( atoi( Cmd_Argv( 1 ) ) != 0 );
			const qboolean byHost = (qboolean)( atoi( Cmd_Argv( 2 ) ) == 0 );
			const qboolean ended = (qboolean)( atoi( Cmd_Argv( 3 ) ) != 0 );
			if ( paused != hostPaused ) {
				hostPaused = paused;
				Com_Printf( "COOP: the host's game %s\n", paused ? "stands still" : "goes on" );
				if ( paused && byHost ) {
					CoopMenu_Hint( CoopPause_PartnerText() );
				}
				if ( paused && atoi( Cmd_Argv( 2 ) ) == 2 ) {		// the host watches a video (issue #33)
					CoopMenu_Hint( CoopCine_WaitText() );
				}
				if ( !paused ) {
					CoopSnapshot_ClockResync();		// the host's clock stood still: no catch-up, no slow-mo guess
					if ( ended ) {
						CoopMenu_Hint( CoopPause_EndedText() );
					}
				}
			}
		}
		return qtrue;
	}
	return qfalse;
}

static void CoopMenu_Resume_f( void ) {
	if ( coop.role == COOP_ROLE_HOST && pauseState.active ) {
		resumeNow = qtrue;
		Com_Printf( "COOP: coop_resume: the pause ends\n" );
	} else {
		Com_Printf( "COOP: coop_resume: nothing is paused (the host can end a pause)\n" );
	}
}

void Coop_MenuInit( void ) {
	coop_pauseMax = Cvar_Get( "coop_pauseMax", "120", CVAR_ARCHIVE );	// seconds a menu can pause the partner's game, 0 = no limit
	Cmd_AddCommand( "coop_resume", CoopMenu_Resume_f );
}

void Coop_MenuLinkDown( void ) {
	CoopMenu_Reset();
}
