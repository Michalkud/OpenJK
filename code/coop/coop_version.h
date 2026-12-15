#pragma once
// coop: the co-op protocol version both games compare when the guest joins (coop_link.cpp). Pure module: no engine
// headers (unit tested), compiled into the engine.
//
// The host runs a Mac build and the guest a Windows (mingw) build, so a build id cannot be compared: this explicit
// number is what tells "these two builds can talk to each other".
//
// BUMP COOP_PROTOCOL whenever a co-op network or snapshot format changes: a coop packet command or reliable command,
// the handshake, coopEntExtra_t (code/game/coop_shared.h, static_assert'd to its size), coopNpcState_t
// (codeJK2/game/g_coop_npc.cpp), the replicated entityState_t / playerState_t, the configstring or game command
// formats. Two builds with the same number must understand each other's packets.
//
// History: 1..10 were the October 2026 COOP_PROTOCOL_VERSION (sent first in coopConnect, removed in 850de099).
// The builds from 850de099 up to this check send no version at all ("missing" below). 11: the check itself; it
// came with snapshot format changes. Never go back below 11. 12: the "voice" game command (a script's voice line
// played on the guest too, issue #12). 13: the "sealwait" game command (a trap waits until both players are past
// it), the "coop_menu" and "coop_pause" reliable commands (a menu of either player stands the game still for both),
// "trkpart" (the guest's tracking goes to the host). 14: coopEntExtra_t carries the NPC's Ghoul2 surface overrides
// (Galak's mech was an empty suit of armour on the guest, issue #32).
// 15: the "coop_vid" and "coop_vidskip" reliable commands and a new reason (2, 3) in "coop_pause" (a video on either machine stands the game still, issue #33).
#define COOP_PROTOCOL	15

// a version argument off the wire: 0 when it is missing or not a positive whole number
int CoopVersion_Parse( const char *arg );

// mine, theirs: versions (theirs 0 = the other game sent none, a build from before the check).
// NULL when the two games can play together, otherwise the reason, in Czech without diacritics (the fonts lack them),
// one line: it travels in a coopReject / coopDisconnect and both players see it. It says which side is older.
const char *CoopVersion_Refusal( int hostVersion, int guestVersion );

// a player's text (coop_name, coop_password) made safe inside a quoted argument of an out-of-band line: a '"' would
// end the quotes early and shift every later argument (the version too), a control character could end the line.
// '"' becomes '\'', control characters a space.
void CoopVersion_SafeArg( const char *in, char *out, int outSize );

// the reason split for a center print, which does not wrap: " - " becomes a new line
void CoopVersion_ScreenText( const char *reason, char *out, int outSize );
