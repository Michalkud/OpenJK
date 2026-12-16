#pragma once
// Coop, Jedi Academy: cutscenes (ICARUS camera), their dialogue and skip, the sets scripts do on the player,
// objectives and mission failure for two players (g_coop_cine.cpp; JK2: g_coop_cam.cpp, g_coop_act.cpp).

void		G_CoopCineInit( void );									// InitGame
void		G_CoopCineFrame( void );								// G_RunFrame, both machines
qboolean	G_CoopCineCommand( const char *name );					// G_Coop_GameCommand: qtrue = ours
void		G_CoopCineHint_f( void );								// console (the engine runs it): coop_hint "text"
void		G_CoopCineTestGuest_f( void );							// console (testing, developer 1): coop_testguest

// camera (host's scripts, Q3_Interface.cpp): the guest's cgame plays the same calls
void		G_CoopCineCam( const char *fmt, ... );					// "<op> <args>"
void		G_CoopCineCamEnable( void );							// after CGCam_Enable
void		G_CoopCineCamDisable( void );							// after CGCam_Disable
void		G_CoopCineCamGroup( const gentity_t *ent, const char *group );
void		G_CoopCineCamGroupSettings( void );

// dialogue
void		G_CoopCineVoice( const gentity_t *ent, int channel, const char *soundPath );	// Q3_PlaySound
qboolean	G_CoopCinePartnerHears( const vec3_t org, float range );	// host: the guest is near enough for the subtitle

// skip: both press use, or the host presses twice
qboolean	G_CoopCineSkipPressed( void );							// qtrue: skip (or stop skipping) now
void		G_CoopCineSkipBegin( qboolean hasScript );				// G_StartCinematicSkip
void		G_CoopCineSkipEnd( void );								// G_StopCinematicSkip, camera off
void		G_CoopCineSkipScriptNamed( const char *script );		// SET_CINEMATIC_SKIPSCRIPT

// sets on the player and on shared mission state (Q3_Interface.cpp)
void		G_CoopCineNoteSet( int taskID, int entID, const char *type_name, const char *data );
void		Q3_CoopMirrorSet( const char *type_name, const char *data );	// guest (Q3_Interface.cpp)
int			Q3_CoopSetKind( const char *type_name );				// COOP_SET_* (Q3_Interface.cpp)
#define COOP_SET_NONE		0
#define COOP_SET_PLAYER		1		// a set on the player: the guest's player gets it too
#define COOP_SET_GLOBAL		2		// objectives, videos, mission state: whoever it is set on

// the guest's puppet is a player too (triggers for players only, scripts run on their activator)
qboolean	G_CoopIsPartnerPlayer( const gentity_t *ent );
void		G_CoopCineMissionFailed( int statusText );				// host: a failure the game code (no script) raised
qboolean	G_CoopCineHidden( int entNum );							// cgame: not drawn during a cutscene
