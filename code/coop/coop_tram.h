#pragma once
// coop: cairn_reactor's tram ride that ends in a crash (issue #27, g_coop_life.cpp G_CoopTramFrame). Pure module: no
// engine headers (unit tested), compiled into the JK2 game DLL.
//
// The tram (func_static "tram") rides to the far side while the troopers' rockets shoot its track; the scripts bring it
// down and the two trigger_once that started them are used up. A player who dies in the ride is revived next to the
// partner, so with the partner still on the start side (or falling with the tram) nobody can cross any more. SP never
// has the case: a death reloads. Then the level is reloaded as for two dead players (the scripts, the triggers, the
// shooters and the tram all start over); a partner on the far side keeps SP's behaviour (a revive next to it).

#define COOP_TRAM_GRACE_MS	5000	// the stuck state holds this long first: a jump to the far side may be in the air

// the tram's way is over: its entity is gone, or it dropped below the rails (they run at z 132-136, the crash goes
// down from 80)
int CoopTram_Crashed( int tramFound, const float tramOrg[3] );

// org (a player box's origin) is on the start side of the crash: the hall the tram runs through, or the pit under the
// broken track. The far side (past y 3000, above z 0), the rooms behind it and the rest of the level are not
int CoopTram_OnStartSide( const float org[3] );

// qtrue (1) while the ride cannot be finished any more: map is cairn_reactor, the tram crashed, a player is dead and
// every living player is on the start side. living: the origins of the players alive (none: both dead, the reload of
// two dead players takes it)
int CoopTram_Stuck( const char *map, int tramFound, const float tramOrg[3], int anyDead, int numLiving, const float living[][3] );
