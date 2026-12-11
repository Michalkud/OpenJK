#pragma once
// coop: which of the mission's NPCs of player 2's character (Jan / Luke) is the companion, and where the guest goes
// when a cutscene ends (g_coop_p2.cpp, g_coop_cam.cpp). Pure module: no engine headers (unit tested), compiled into
// the JK2 game DLL.
//
// The host keeps one such NPC as player 2's stand-in. The gameplay companion is the one the level's scripts call by
// the character's name (NPC_targetname "jan" / "luke": affect("jan"), NPC_targetname triggers), whatever its
// spawnflags (kejim_post's companion Jan has CINEMATIC, cairn_dock1's cinematic26_Luke has none). Every other one is
// a cutscene actor, cinematicNN_*, that only its own cutscene moves. While no companion is in the level an actor
// stands in, so the cutscene that plays the role still has someone to hide and show (cairn_bay: cinematic24_luke
// until luke spawns), but such an actor stays wherever the map put it: yavin_final's cinematic37_luke waits for the
// ending in a sealed room 6000 units from Desann's arena. Design 21 puts player 2 back where the script left the
// role; only the companion stands where the role is. After a cutscene with an actor standing in, or none at all,
// player 2 comes back next to Kyle.

// the NPC's script_targetname (NPC_targetname) names the companion of player 2's character p2Name ("jan" / "luke")
int CoopStandIn_IsCompanion( const char *scriptTargetname, const char *p2Name );

// a cutscene ends: 1 when the guest goes to the stand-in's spot (the role), 0 when it goes next to Kyle.
// haveStandIn: the host has a stand-in; its script_targetname as above
int CoopStandIn_CameraOffToRole( int haveStandIn, const char *scriptTargetname, const char *p2Name );

// A trigger only the companion sets off (NPC_targetname "jan") while the stand-in is hidden (player 2 plays the role).
// The hidden stand-in stands where player 2 is whenever no script has it, so its own touch, and a player's walk for it,
// would set the companion's triggers off wherever player 2 goes. In SP the companion only comes there while it follows
// Kyle or while a script takes it there: kejim_post's Jan waits at control_booth3 until Kyle has pressed the need_jan
// console and rescued her; join_jan at the console then started jan_open_doors before need_jan, need_jan's affect
// FLUSH cut the door scene off before its "camera off", and the cutscene never ended.
// scripted: a script has the stand-in and has moved it off player 2's spot since (a navgoal, SET_ORIGIN; on the first
// frame of an affect it still stands where player 2 is); followsPlayer: it
// follows a player (BS_FOLLOW_LEADER, leader Kyle or player 2). 1: the trigger may fire.
int CoopStandIn_OwnTriggerFires( int hidden, int scripted, int followsPlayer );

// a player walks into the hidden companion's trigger: 1 when it fires for the companion, as in SP, where the companion
// followed Kyle into it (kejim_post join_jan after the rescue)
int CoopStandIn_PlayerFiresForIt( int hidden, int followsPlayer );
