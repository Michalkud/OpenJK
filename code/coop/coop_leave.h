#pragma once
// coop: what the host's server shutdown tells the guest (coop_link.cpp Coop_ServerShutdown). Pure module: no engine
// headers (unit tested), compiled into the engine.
//
// The link used to close only on quit (Coop_Shutdown), coop_disconnect or a timeout. Every other way the host's game
// stops runs SV_Shutdown and left the link up: the end of the game (yavin_final's credits run "set nextmap disconnect ;
// cinematic outcast", the main menu then sets sv_killserver), "Leave" in the menu, a target_level_change to
// "disconnect", an ERR_DROP. The host in its menu kept sending packets without snapshots, so the guest never timed
// out: its time stood still in the last frame for good (run 20261209-121207-87649, 90 s until the supervisor gave up).
// Now the host closes the link as a quit does, and the guest leaves for its menu (Coop_OnLinkDown).

// finalmsg: SV_Shutdown's message; creditsSeen: the end credits ran in this map (cg_endcredits was set on the host).
// The reason the link closes with, or NULL to keep it: a quit closes it itself afterwards (Coop_Shutdown, "quit").
const char *CoopLeave_Reason( const char *finalmsg, int creditsSeen );
