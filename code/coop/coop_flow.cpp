// Coop (2 players), Jedi Academy: the story menus between missions.
//
// The host drives the campaign (mission select, "begin mission"). When the host's game opens a screen where a
// player spends a force point or picks weapons, a saber style or a saber, the guest gets the same screen and
// chooses for its own player (the menus write to this machine's player). The guest never starts a map itself:
// its "begin mission" only closes the screen; the map comes from the host (coop_session.cpp). While the guest
// still chooses, the host's "begin mission" waits (a second click, or a minute, goes on without it).
#ifndef JK2_MODE
#include "coop_local.h"
#include "coop_flow.h"

extern int		Key_GetCatcher( void );
extern void		Key_SetCatcher( int catcher );
extern void		Key_ClearStates( void );
extern void		Menus_CloseAll( void );				// ui_shared.cpp
extern void		UI_CoopRunScript( const char *line );	// ui_main.cpp
extern qboolean	UI_CoopRunItem( const char *menuName, const char *itemName );	// ui_main.cpp

#define COOP_FLOW_HOLD_MS		60000
#define COOP_FLOW_RETRY_MS		500
#define COOP_FLOW_CLOSED_MS		1500	// the guest is done when its menu stays closed this long

// the screens both players choose on; the order is the bit in guestSeen
static const char *flowScreens[] = { "ingameForceSelect", "ingameWpnSelect", "saberstyleMenu", "saberMenu" };
#define FLOW_FORCE	0
#define FLOW_WPN	1

static qboolean	hostStory;			// host: a story menu of the level's end was opened in this map
static qboolean	hostSent;			// host: the guest was given a screen to choose on
static int		hostHeldAt;			// host: since when "begin mission" waits for the guest, 0 = not
static char		hostHeld[MAX_STRING_CHARS];
static qboolean	hostRelease;
static qboolean	hostSync;			// host: coop_sync is due (next frame)
static int		hostScreen = -1;	// host: the screen to tell the guest about (once it is in the world)
static int		hostClosedAt;		// host, holding: since when the guest has no menu open, 0 = it has one
static qboolean	guestCloseAgain;	// guest: a blocked menu's opener may set the key catcher after us
static int		guestSeen;			// guest: screens opened in this map
static int		guestCurrent = -1;	// guest: the screen it chooses on now
static char		guestPending[64];	// guest: screen to open
static int		guestPendingAt;
static qboolean	guestOwnLoad;		// guest: the next maptransition is the session's own

#define COOP_AFTER_MAX	32
static struct { int at; char cmd[128]; } after[COOP_AFTER_MAX];	// coop_after (testing)

static void CoopFlow_Hint( const char *text ) {
	Com_Printf( "COOP: %s\n", text );
	if ( com_sv_running && com_sv_running->integer ) {
		Cmd_ExecuteString( va( "coop_hint \"%s\"", text ) );
	}
}

static int CoopFlow_Screen( const char *name ) {
	for ( int i = 0; i < (int)ARRAY_LEN( flowScreens ); i++ ) {
		if ( !Q_stricmp( name, flowScreens[i] ) ) {
			return i;
		}
	}
	return -1;
}

static qboolean CoopFlow_StoryMenu( const char *name ) {
	return (qboolean)( !Q_stricmpn( name, "ingameMissionSelect", 19 ) || !Q_stricmp( name, "ingameGotoTier" ) );
}

static void CoopFlow_CloseMenus( void ) {
	guestCurrent = -1;
	Menus_CloseAll();
	Key_SetCatcher( Key_GetCatcher() & ~KEYCATCH_UI );
	Key_ClearStates();
	Cvar_Set( "cl_paused", "0" );
}

// ui_shared.cpp, Menus_ActivateByName: qfalse = the menu must not open
qboolean CoopFlow_MenuOpened( const char *name ) {
	const int screen = CoopFlow_Screen( name );
	const qboolean story = CoopFlow_StoryMenu( name );
	if ( screen < 0 && !story ) {
		return qtrue;
	}
	// the host notes its screens also with no guest yet: one that is still joining gets them when it is in
	if ( coop.state != COOP_LINK_ACTIVE && coop.role != COOP_ROLE_HOST ) {
		return qtrue;
	}
	if ( coop.role == COOP_ROLE_GUEST ) {
		if ( story ) {
			// only the host picks the mission. "Back" from the force screen: it may be opened again
			if ( guestCurrent == FLOW_FORCE ) {
				guestSeen &= ~( 1 << FLOW_FORCE );
			}
			CoopFlow_CloseMenus();
			guestCloseAgain = qtrue;
			CoopFlow_Hint( "Dalsi misi vybira hostitel" );
			return qfalse;
		}
		if ( guestCurrent != screen ) {
			Com_Printf( "COOP: choosing on %s\n", flowScreens[screen] );
		}
		guestSeen |= 1 << screen;
		guestCurrent = screen;
		if ( !Q_stricmp( guestPending, name ) ) {
			guestPending[0] = 0;
		}
		return qtrue;
	}
	if ( coop.role == COOP_ROLE_HOST ) {
		// no console command from here: the menu name may point into the command tokenizer's buffer (uimenu).
		// CoopFlow_Frame does it: first the progression, before anybody chooses, then the screen
		if ( !hostStory ) {
			hostSync = qtrue;
		}
		hostStory = qtrue;
		// the force screen leads on to the weapon one by itself: a guest that is late starts at the first
		if ( screen >= 0 && ( hostScreen < 0 || Coop_PartnerInWorld() ) ) {
			hostScreen = screen;
		}
	}
	return qtrue;
}

static void CoopFlow_HostFrame( void ) {
	if ( !Coop_PartnerInWorld() ) {
		return;		// what is due waits for the guest (a map load forgets it)
	}
	if ( hostSync ) {
		hostSync = qfalse;
		Cmd_ExecuteString( "coop_sync" );
	}
	if ( hostScreen >= 0 ) {
		const int screen = hostScreen;
		hostScreen = -1;
		char storyhead[64];
		Cvar_VariableStringBuffer( "storyhead", storyhead, sizeof( storyhead ) );
		Coop_AddReliable( va( "coop_screen %s %d %d %d \"%s\"", flowScreens[screen],
			Cvar_VariableIntegerValue( "tier_storyinfo" ), Cvar_VariableIntegerValue( "weapon_menu" ),
			Cvar_VariableIntegerValue( "saber_menu" ), storyhead ) );
		hostSent = qtrue;
		Com_Printf( "COOP: the guest chooses on %s too\n", flowScreens[screen] );
	}
}

// SV_MapTransition_f: qtrue = no map change now
qboolean CoopFlow_BlockTransition( void ) {
	if ( coop.state != COOP_LINK_ACTIVE ) {
		return qfalse;
	}
	if ( coop.role == COOP_ROLE_GUEST ) {
		if ( guestOwnLoad ) {
			guestOwnLoad = qfalse;
			return qfalse;
		}
		if ( guestCurrent == FLOW_WPN ) {
			Cvar_Set( "coop_flowWeapons", "1" );	// the game keeps our choice (g_coop_flow.cpp)
		}
		CoopFlow_CloseMenus();
		CoopFlow_Hint( "Hotovo - cekam na hostitele" );
		return qtrue;
	}
	if ( coop.role != COOP_ROLE_HOST ) {
		return qfalse;
	}
	if ( !hostStory && Coop_PartnerInWorld() ) {
		// a plain exit: the last script's changes still go. It tokenizes: our arguments are put back after
		char line[MAX_STRING_CHARS];
		Com_sprintf( line, sizeof( line ), "maptransition %s", Cmd_Args() );
		Cmd_ExecuteString( "coop_sync" );
		Cmd_TokenizeString( line );
	}
	if ( hostRelease || !hostSent || !Coop_PeerMenuOpen() || hostHeldAt ) {
		hostRelease = qfalse;	// no screen for the guest, it is done, or the host asked twice
		hostHeldAt = 0;
		return qfalse;
	}
	Com_sprintf( hostHeld, sizeof( hostHeld ), "maptransition %s", Cmd_Args() );
	hostHeldAt = Sys_Milliseconds();
	hostClosedAt = 0;
	Com_Printf( "COOP: the mission waits for the guest's choice (begin it again to go on without it)\n" );
	CoopFlow_Hint( "Hostitel ceka, az si hrac 2 vybere" );	// a centre print: the guest gets it too
	return qtrue;
}

void CoopFlow_Frame( void ) {
	for ( int i = 0; i < COOP_AFTER_MAX; i++ ) {
		if ( after[i].at && Sys_Milliseconds() >= after[i].at ) {
			after[i].at = 0;
			Cbuf_AddText( va( "%s\n", after[i].cmd ) );
		}
	}
	if ( coop.state != COOP_LINK_ACTIVE ) {
		if ( hostHeldAt ) {		// the guest left: go on
			hostHeldAt = 0;
			hostRelease = qtrue;
			Cbuf_AddText( va( "%s\n", hostHeld ) );
		}
		return;
	}
	if ( coop.role == COOP_ROLE_HOST ) {
		CoopFlow_HostFrame();
	}
	if ( coop.role == COOP_ROLE_HOST && hostHeldAt ) {
		const int now = Sys_Milliseconds();
		hostClosedAt = Coop_PeerMenuOpen() ? 0 : hostClosedAt ? hostClosedAt : now;
		const qboolean done = (qboolean)( hostClosedAt && now - hostClosedAt > COOP_FLOW_CLOSED_MS );
		if ( done || now - hostHeldAt > COOP_FLOW_HOLD_MS ) {
			Com_Printf( "COOP: %s, the mission begins\n", done ? "the guest is done" : "the guest took too long" );
			hostHeldAt = 0;
			hostRelease = qtrue;
			Cbuf_AddText( va( "%s\n", hostHeld ) );
		}
	}
	if ( guestCloseAgain ) {
		guestCloseAgain = qfalse;
		CoopFlow_CloseMenus();
	}
	// the guest opens the host's screen once its own is finished
	if ( coop.role == COOP_ROLE_GUEST && guestPending[0] && !( Key_GetCatcher() & KEYCATCH_UI )
		&& Sys_Milliseconds() - guestPendingAt > COOP_FLOW_RETRY_MS ) {
		guestPendingAt = Sys_Milliseconds();
		guestCurrent = -1;
		Cbuf_AddText( va( "uimenu %s\n", guestPending ) );
	}
}

// guest, coop_session.cpp: the host's map comes now
void CoopFlow_GuestLoad( qboolean transition ) {
	if ( guestCurrent >= 0 ) {
		CoopFlow_CloseMenus();
	}
	guestPending[0] = 0;
	guestSeen = 0;
	guestOwnLoad = transition;
	guestCloseAgain = qfalse;
}

// host: a map finished loading; both: the link went down
void CoopFlow_Reset( void ) {
	hostStory = hostSent = hostRelease = hostSync = qfalse;
	hostScreen = -1;
	hostHeldAt = 0;
}

// the host pressed begin while the guest still chooses: its own menu covers the center print
const char *CoopFlow_HeldText( void ) {
	return coop.role == COOP_ROLE_HOST && hostHeldAt ? "Hostitel ceka, az si hrac 2 vybere" : NULL;
}

qboolean CoopFlow_HostStory( void ) {
	return (qboolean)( coop.role == COOP_ROLE_HOST && hostStory );
}

qboolean CoopFlow_Command( const char *c ) {
	if ( Q_stricmp( c, "coop_screen" ) ) {
		return qfalse;
	}
	if ( coop.role != COOP_ROLE_GUEST ) {
		return qtrue;
	}
	char name[64];
	Q_strncpyz( name, Cmd_Argv( 1 ), sizeof( name ) );
	const int screen = CoopFlow_Screen( name );
	if ( screen < 0 ) {
		return qtrue;
	}
	Cvar_Set( "tier_storyinfo", Cmd_Argv( 2 ) );
	Cvar_Set( "weapon_menu", Cmd_Argv( 3 ) );
	Cvar_Set( "saber_menu", Cmd_Argv( 4 ) );
	Cvar_Set( "storyhead", Cmd_Argv( 5 ) );
	// the weapon screen's "begin" runs vstr tier_mapname, set only by mission select: it must reach us
	Cvar_Set( "tier_mapname", "maptransition coop_wait" );
	// a screen still waiting stays: the force screen leads on to the weapon one by itself
	if ( !( guestSeen & ( 1 << screen ) ) && !guestPending[0] ) {
		Q_strncpyz( guestPending, flowScreens[screen], sizeof( guestPending ) );
		guestPendingAt = 0;
	}
	return qtrue;
}

// console (testing): coop_ui <menu uiScript> [args] - what a menu button runs
static void CoopFlow_UI_f( void ) {
	UI_CoopRunScript( Cmd_Args() );
}

// console (testing): coop_menuitem <menu> <item> - click a menu button (its action script)
static void CoopFlow_MenuItem_f( void ) {
	if ( Cmd_Argc() != 3 || !UI_CoopRunItem( Cmd_Argv( 1 ), Cmd_Argv( 2 ) ) ) {
		Com_Printf( "coop_menuitem: no menu item \"%s\" \"%s\" with an action\n", Cmd_Argv( 1 ), Cmd_Argv( 2 ) );
		return;
	}
	Com_Printf( "COOP: menu item %s %s run\n", Cmd_Argv( 1 ), Cmd_Argv( 2 ) );
}

// console (testing): coop_after <ms> <command> [args] - run it later without blocking the command buffer (as wait does)
static void CoopFlow_After_f( void ) {
	for ( int i = 0; i < COOP_AFTER_MAX && Cmd_Argc() > 2; i++ ) {
		if ( !after[i].at ) {
			after[i].at = Sys_Milliseconds() + atoi( Cmd_Argv( 1 ) );
			Q_strncpyz( after[i].cmd, Cmd_ArgsFrom( 2 ), sizeof( after[i].cmd ) );
			return;
		}
	}
}

void CoopFlow_Init( void ) {
	Cvar_Get( "coop_flowWeapons", "0", CVAR_TEMP );
	Cmd_AddCommand( "coop_ui", CoopFlow_UI_f );
	Cmd_AddCommand( "coop_menuitem", CoopFlow_MenuItem_f );
	Cmd_AddCommand( "coop_after", CoopFlow_After_f );
}
#endif // !JK2_MODE
