// Coop (2 players), Jedi Academy: the story menus between missions (coop_flow.cpp)
#pragma once
#include "../qcommon/q_shared.h"

#ifndef JK2_MODE
void		CoopFlow_Init( void );
void		CoopFlow_Frame( void );
void		CoopFlow_Reset( void );								// host: a map finished loading; both: the link went down
void		CoopFlow_GuestLoad( qboolean transition );			// guest: the host's map comes now
qboolean	CoopFlow_Command( const char *c );					// reliable command; tokenized
qboolean	CoopFlow_MenuOpened( const char *name );			// UI: qfalse = the menu must not open
qboolean	CoopFlow_BlockTransition( void );					// SV_MapTransition_f: qtrue = no map change now
const char	*CoopFlow_HeldText( void );							// drawn over the host's menu, or NULL
qboolean	CoopFlow_HostStory( void );							// host: a story menu was opened in this map
qboolean	Coop_PeerMenuOpen( void );							// host: the guest's menu is open (coop_menu.cpp)
#endif // !JK2_MODE
