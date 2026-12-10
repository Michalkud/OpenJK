#pragma once
// The guest's areaportals (sv_game.cpp SV_AdjustAreaPortalState). The partner's game says how often an entity opened
// its portal; which two areas that portal joins the guest's engine takes from where the entity stands. A door the
// guest first sees standing open (after a load, a join) is in its recess and spans no two areas: the engine let the
// open go, but not the close that came once the door was back in its frame, and its count went below zero: Com_Error.
// So the first pair an entity spanned is remembered (a fresh map links its doors where they open and close: shut in
// their frames), every open goes there wherever the door is drawn by then, and a close undoes exactly what that
// entity's open did. Pure module: no engine headers (unit tested).

#define COOP_PORTAL_ENTS	1024	// MAX_GENTITIES

// A map was loaded: every portal is shut, nothing is known.
void CoopPortal_Reset( void );
// Entity ent was linked; area, area2: the two areas it touches (-1: none).
void CoopPortal_Linked( int ent, int area, int area2 );
// Entity ent, now touching area and area2, opens or closes its portal. 1: the engine is to do it between pair[0] and
// pair[1]; 0: there is nothing to do.
int CoopPortal_Adjust( int ent, int area, int area2, int open, int pair[2] );
