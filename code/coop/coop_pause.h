#pragma once
// coop: the game stands still for both players while either has the menu open (issue #11). Pure module: no engine
// headers (unit tested), compiled into the engine; coop_menu.cpp feeds it and acts on its answer.
//
// The host owns the clock, so the host decides: it pauses while its own menu or the guest's is open (the guest
// tells it with "coop_menu 1/0"), and tells the guest (coop_pause) so the guest stands still too. One player cannot
// freeze the other for good: after coop_pauseMax seconds the pause ends by itself, and `coop_resume` ends it at
// once; either stays ended until the menus have all been closed once.

typedef struct {
	int		active;			// the game stands still
	int		since;			// when it began (Sys_Milliseconds)
	int		timedOut;		// ended by the time limit or coop_resume: stays off until no menu is open
} coopPause_t;

typedef struct {
	int		localMenu;		// this machine's menu is open (host only: the guest's menu counts as partnerMenu)
	int		partnerMenu;	// the other machine's menu is open
	int		loading;		// either machine loads a map: no pause, as in single player
	int		now;
	int		maxMs;			// 0: no limit
	int		resume;			// coop_resume
} coopPauseIn_t;

// 1: the game stands still now
int CoopPause_Step( coopPause_t *s, const coopPauseIn_t *in );

// 1: this machine's own menu is open and it counts as a pause (issue #28). The Esc menu and its sub-menus do; the
// datapad (Tab, `dataPad` is the UI's flag, not a guess from clPaused) and an in-game cinematic's pause do not.
int CoopPause_MenuOpen( int clPaused, int uiCatcher, int dataPad, int cinematic );

// the text a player sees on the other one's menu (no diacritics: the fonts lack them)
const char *CoopPause_PartnerText( void );
const char *CoopPause_EndedText( void );
