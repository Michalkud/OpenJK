#pragma once
// g_coop_track.cpp: the progress record (coop_track) and the players' state in a bug report

void		G_CoopTrackInit( void );		// InitGame
void		G_CoopTrackFrame( void );		// G_RunFrame: a line every 2 s, on deaths and objectives, while coop_track is on
void		G_CoopTrackNow( void );			// console coop_state: a line for the engine's bug report (tracking off too)
