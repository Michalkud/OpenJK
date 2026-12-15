#pragma once
#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"

typedef enum { COOP_ROLE_NONE, COOP_ROLE_HOST, COOP_ROLE_GUEST } coopRole_t;

void		Coop_Init( void );
void		Coop_Shutdown( void );
void		Coop_ServerShutdown( const char *finalmsg );	// SV_Shutdown: a host whose game stops closes the link
void		Coop_Frame( void );								// call once per frame after SV_Frame
void		Coop_ReceivePackets( void );					// drains the coop UDP socket, called from Com_EventLoop
qboolean	Coop_IsLinked( void );							// ACTIVE
int			Coop_Background( void );						// 0 foreground, 1 window without focus, 2 minimized (the real state, or coop_simBackground)
int			Coop_SimBackground( void );						// coop_simBackground: 0, 1 = act as unfocused, 2 = act as minimized (testing, issue #10)
coopRole_t	Coop_Role( void );
qboolean	Coop_MenuPause( void );							// host, SV_CheckPaused: a menu of either player stands the game still (issue #11)
qboolean	Coop_GuestPaused( void );						// guest, SV_CheckPaused: the host's game stands still, so does ours
qboolean	Coop_AddReliable( const char *cmd );			// qfalse: not linked, too long (dropped) or the queue overflowed (link closed)
int			Coop_ReliableFree( void );						// free slots in the outgoing reliable queue, 0 when not linked
void		Coop_MapLoadStarting( void );					// SV_SpawnServer start: tell the peer, the load blocks all packets
void		Coop_MapLoadFinished( void );					// SV_SpawnServer end
void		Coop_ConfigstringChanged( int index );			// SV_SetConfigstring: index got a new value
int			Coop_FrameMsec( int frameMsec );				// SV_Frame: the server frame while the shared clock is slowed (issue #24)
qboolean	Coop_GuestAdvanceTime( int frameMsec );			// SV_Frame: guest time follows the host's snapshots; qfalse = vanilla
void		Coop_ForwardServerCommand( int clientNum, const char *cmd );	// SV_GameSendServerCommand: host -> guest too
qboolean	Coop_PeerViewOrigin( vec3_t org );				// SV_BuildClientSnapshot: the partner's eyes (design 8)
int			Coop_SendGameCommand( const char *text );		// game import: reliable "g <text>" to the partner's game
int			Coop_PartnerInWorld( void );					// game import: the partner plays in our map
int			Coop_WorldSynced( void );						// game import: a complete partner snapshot was applied in this map
void		Coop_NoteTransition( const char *spawnTarget );		// SV_MapTransition_f: the next map is a level change
qboolean	Coop_GuestSaveRequest( const char *name );		// SV_SaveGame_f: qtrue = the guest asked the host instead
void		Coop_LogLine( const char *text );				// Com_Printf: the console text a bug report takes
void		Coop_Track( const char *line, int now );		// game import: a line of the progress record (coop_report.cpp)
qboolean	Coop_GuestLoadBlocked( void );					// SV_LoadGame_f: qtrue = the guest may not load
// issue #33, video cutscenes of two players (coop_video.cpp)
qboolean	Coop_CineVideoWaits( void );					// client: a map-start video must not start, the guest is not in the world yet
void		Coop_CineVideoRequested( const char *name );	// client: the script asked for a video (host: remembers one that waits)
void		Coop_CineVideoStarted( const char *path );		// client: an in-game video really starts (host: the guest plays the ones it missed)
void		Coop_CineLocalSkipped( void );					// client: a key on this machine skipped its in-game video
