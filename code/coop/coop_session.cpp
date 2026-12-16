#include "coop_local.h"
#include "coop_flow.h"

// Shared map (design 2, 22): the host tells the guest which map runs (coop_map), the guest loads it
// with the same cheat state and answers coop_ready. Map generations tell a reload of the same map
// apart. Like every reliable handler, these run from Coop_Frame, never inside Com_EventLoop.

typedef struct {
	int			mapGen;					// guest: generation from the last coop_map
	char		mapName[MAX_QPATH];		// guest: the host's map
	int			cheats;					// guest: the host runs it with devmap
	qboolean	loadPending;			// guest: coop_map received, map command not issued yet
	qboolean	readySent;				// guest: coop_ready sent for mapGen
	int			guestReadyGen;			// host: generation the guest confirmed, 0 = none
	qboolean	onWorldPending;			// coop_onworld must run
	qboolean	transition;				// guest: the host changed levels, carry our player over (design 22)
	char		spawnTarget[MAX_QPATH];	// guest: the host's spawn target for that transition
	int			skill;					// guest: the host's g_spskill for that map, -1 unknown
	qboolean	skillReloaded;			// guest: this map generation was already loaded again for it
	qboolean	creditsSeen;			// host: cg_endcredits was set in this map (the game's end, yavin_final)
} coopSession_t;

static int				coopHostMapGen;	// bumped by every finished map load on this machine (the host uses it)
static coopSession_t	sess;
static cvar_t			*coop_onworld;

// The difficulty (g_spskill) decides which map entities spawn at all (g_spawn.cpp
// SpawnForCurrentDifficultySetting frees the others while spawning), and with that every later entity
// number. Entity numbers are the coop's names for entities (snapshots, trig, use, replicas), so the
// guest plays on the host's difficulty: it comes with every coop_map and the guest sets it before
// loading. The guest's own setting comes back when the link goes down (g_spskill is archived).
static int				coopSpawnSkill = -1;	// g_spskill when this machine's map finished spawning
static int				coopGuestOwnSkill = -1;	// guest: its own g_spskill before the host's replaced it

static int Coop_Skill( void ) {
	return Cvar_VariableIntegerValue( "g_spskill" );
}

static void Coop_GuestRestoreSkill( void ) {
	if ( coopGuestOwnSkill >= 0 ) {
		Com_Printf( "COOP: difficulty back to our own (%d)\n", coopGuestOwnSkill );
		Cvar_SetValue( "g_spskill", coopGuestOwnSkill );
		coopGuestOwnSkill = -1;
	}
}

void SV_GameSendServerCommand( int clientNum, const char *fmt, ... );	// sv_game.cpp:96

static char				coopCpTest[MAX_STRING_CHARS];	// coop_cptest: centerprint sent once the guest is in the world

static qboolean Coop_ForwardedCommand( const char *cmd ) {
	static const char *forwarded[] = { "cp", "ct", "cts", "st" };	// shared by both players (cg_servercmds.cpp:265-273)
	char name[16];
	int i = 0;
	while ( cmd[i] && cmd[i] != ' ' && i < (int)sizeof( name ) - 1 ) {
		name[i] = cmd[i];
		i++;
	}
	name[i] = 0;
	for ( size_t k = 0; k < ARRAY_LEN( forwarded ); k++ ) {
		if ( !Q_stricmp( name, forwarded[k] ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

void Coop_ForwardServerCommand( int clientNum, const char *cmd ) {
	if ( ( clientNum != -1 && clientNum != 0 ) || !Coop_HostGuestInWorld() || !Coop_ForwardedCommand( cmd ) ) {
		return;
	}
	if ( (int)strlen( cmd ) + 6 > COOP_MAX_WIRE_CMD_LEN || Coop_ReliableFree() < 8 ) {
		Com_Printf( "COOP: server command dropped (reliable queue full): %s\n", cmd );
		return;
	}
	Coop_AddReliable( va( "svcmd %s", cmd ) );
}

static void Coop_CpTest_f( void ) {
	Q_strncpyz( coopCpTest, Cmd_Args(), sizeof( coopCpTest ) );
}

void Coop_SessionInit( void ) {
	coop_onworld = Cvar_Get( "coop_onworld", "", 0 );	// console commands run once when the guest is in the host's map (testing)
	Cmd_AddCommand( "coop_cptest", Coop_CpTest_f );
#ifndef JK2_MODE
	CoopFlow_Init();
#endif
	memset( &sess, 0, sizeof( sess ) );
}

int Coop_MapGen( void ) {
	return coop.role == COOP_ROLE_HOST ? coopHostMapGen : sess.mapGen;
}

qboolean Coop_GuestInWorld( void ) {
	return (qboolean)( coop.role == COOP_ROLE_GUEST && coop.state == COOP_LINK_ACTIVE && sess.readySent
		&& Coop_LocalMapReady() && !Q_stricmp( sv_mapname->string, sess.mapName ) );
}

qboolean Coop_GuestSaveRequest( const char *name ) {
	if ( coop.role != COOP_ROLE_GUEST || coop.state != COOP_LINK_ACTIVE ) {
		return qfalse;
	}
	if ( !strchr( name, '"' ) && !strchr( name, ';' ) ) {
		Coop_AddReliable( va( "coop_savereq \"%s\"", name ) );
	}
	Com_Printf( "COOP: only the host saves, asked it to save as %s\n", name );
	return qtrue;
}

qboolean Coop_GuestLoadBlocked( void ) {
	if ( coop.role != COOP_ROLE_GUEST || coop.state != COOP_LINK_ACTIVE ) {
		return qfalse;
	}
	Com_Printf( "COOP: only the host loads saved games, the guest follows its map\n" );
	return qtrue;
}

int Coop_PartnerInWorld( void ) {
	return coop.role == COOP_ROLE_HOST ? Coop_HostGuestInWorld() : Coop_GuestInWorld();
}

int Coop_SendGameCommand( const char *text ) {
	if ( !Coop_PartnerInWorld() ) {
		return 0;
	}
	if ( (int)strlen( text ) + 2 > COOP_MAX_WIRE_CMD_LEN || Coop_ReliableFree() < 4 ) {
		Com_Printf( "COOP: game command dropped (%s): %s\n", Coop_ReliableFree() < 4 ? "queue full" : "too long", text );
		return 0;
	}
	Coop_AddReliable( va( "g %s", text ) );
	return 1;
}

qboolean Coop_HostGuestInWorld( void ) {
	return (qboolean)( coop.role == COOP_ROLE_HOST && coop.state == COOP_LINK_ACTIVE && sess.guestReadyGen != 0
		&& sess.guestReadyGen == coopHostMapGen && Coop_LocalMapRunning() );
}

static int				coopTransitionGen;	// host: the map generation a level change (maptransition) started
static char				coopTransitionTarget[MAX_QPATH];

// host: SV_MapTransition_f - the next map is a level change, not a fresh start
void Coop_NoteTransition( const char *spawnTarget ) {
	coopTransitionGen = coopHostMapGen + 1;
	Q_strncpyz( coopTransitionTarget, spawnTarget ? spawnTarget : "", sizeof( coopTransitionTarget ) );
}

static void Coop_SendMap( void ) {
	sess.guestReadyGen = 0;
	const qboolean transition = (qboolean)( coopTransitionGen == coopHostMapGen );
	// the difficulty the map spawned with (a loaded save restored its own before the spawn)
	const int skill = coopSpawnSkill >= 0 ? coopSpawnSkill : Coop_Skill();
	Coop_AddReliable( va( "coop_map %d %s %d %d \"%s\" %d", coopHostMapGen, sv_mapname->string,
		Cvar_VariableIntegerValue( "helpUsObi" ) ? 1 : 0, transition ? 1 : 0, transition ? coopTransitionTarget : "", skill ) );
	Com_Printf( "COOP: sent map %s to the guest (difficulty %d)\n", sv_mapname->string, skill );
}

void Coop_OnLinkUp( void ) {
	memset( &sess, 0, sizeof( sess ) );
	CoopCS_LinkReset();
	CoopSnapshot_LinkReset();
	if ( coop.role == COOP_ROLE_HOST && Coop_LocalMapRunning() ) {
		Coop_SendMap();
	}
}

void Coop_OnLinkDown( const char *reason ) {
	if ( coop.role == COOP_ROLE_GUEST ) {
		Coop_GuestRestoreSkill();
	}
	if ( coop.role == COOP_ROLE_GUEST && sess.mapGen ) {
		// design 23: without the host the guest's world stops; leave instead of playing on with frozen replicas
		Com_Printf( "COOP: host left (%s), leaving the game\n", reason );
		Cvar_Set( "com_errorMessage", va( "Coop: hostitel opustil hru (%s)", reason ) );	// the main menu shows it
		Cbuf_AddText( "disconnect\n" );
	}
	CoopCS_LinkReset();
	CoopSnapshot_LinkReset();
	Coop_MenuLinkDown();
	Coop_CineLinkDown();
#ifndef JK2_MODE
	CoopFlow_Reset();
	CoopFlow_GuestLoad( qfalse );
#endif
	memset( &sess, 0, sizeof( sess ) );
}

void Coop_SessionMapLoading( void ) {
	CoopCS_MapLoading();
}

qboolean Coop_SessionCreditsSeen( void ) {
	return sess.creditsSeen;
}

void Coop_SessionMapLoaded( void ) {
	sess.creditsSeen = qfalse;
#ifndef JK2_MODE
	CoopFlow_Reset();
#endif
	coopSpawnSkill = Coop_Skill();
	coopHostMapGen++;
	Coop_CineMapLoaded();	// before the map is sent: the guest cannot be in the new map yet
	if ( coop.role == COOP_ROLE_HOST && coop.state == COOP_LINK_ACTIVE ) {
		Coop_SendMap();
	}
}

void Coop_SessionFrame( void ) {
	if ( coop.role == COOP_ROLE_HOST && !sess.creditsSeen && Coop_LocalMapRunning()
		&& Cvar_VariableIntegerValue( "cg_endcredits" ) ) {
		// SET_CLOSINGCREDITS (Q3_Interface.cpp); cgame sets it back to 0 before the menu stops the game
		sess.creditsSeen = qtrue;
		Com_Printf( "COOP: the end credits run, the game is over\n" );
	}
	if ( coopCpTest[0] && Coop_HostGuestInWorld() ) {
		SV_GameSendServerCommand( -1, "cp \"%s\"", coopCpTest );
		coopCpTest[0] = 0;
	}
	if ( coop.role == COOP_ROLE_GUEST ) {
		if ( sess.loadPending ) {
			sess.loadPending = qfalse;
			if ( sess.skill >= 0 && Coop_Skill() != sess.skill ) {
				if ( coopGuestOwnSkill < 0 ) {
					coopGuestOwnSkill = Coop_Skill();
				}
				Com_Printf( "COOP: difficulty set to the host's (%d, ours was %d)\n", sess.skill, Coop_Skill() );
				Cvar_SetValue( "g_spskill", sess.skill );
			}
			Com_Printf( "COOP: loading %s from host\n", sess.mapName );
#ifndef JK2_MODE
			CoopFlow_GuestLoad( sess.transition );
#endif
			if ( sess.transition ) {
				// like the host's target_level_change: our weapons, ammo and health come along
				Cbuf_AddText( va( "maptransition %s %s\n", sess.mapName, sess.spawnTarget ) );
			} else {
				Cbuf_AddText( va( "%s %s\n", sess.cheats ? "devmap" : "map", sess.mapName ) );
			}
			return;
		}
		if ( sess.mapGen && !sess.readySent && Coop_LocalMapReady() && !Q_stricmp( sv_mapname->string, sess.mapName )
			&& sess.skill >= 0 && coopSpawnSkill != sess.skill && !sess.skillReloaded ) {
			// our map spawned on another difficulty (g_spskill changed while it loaded): its entity
			// numbers are not the host's. Load it once more before telling the host we are in
			Com_Printf( "COOP: %s spawned on difficulty %d, the host's is %d: loading it again\n", sess.mapName, coopSpawnSkill, sess.skill );
			sess.skillReloaded = qtrue;
			sess.loadPending = qtrue;
			return;
		}
		if ( sess.mapGen && !sess.readySent && Coop_LocalMapReady() && !Q_stricmp( sv_mapname->string, sess.mapName ) ) {
			sess.readySent = qtrue;
			sess.onWorldPending = qtrue;
			Coop_AddReliable( va( "coop_ready %d", sess.mapGen ) );
			Com_Printf( "COOP: in %s, waiting for the host's world\n", sess.mapName );
		}
	}
	if ( sess.onWorldPending ) {
		sess.onWorldPending = qfalse;
		if ( coop_onworld->string[0] ) {
			Cbuf_AddText( va( "%s\n", coop_onworld->string ) );
		}
	}
#ifndef JK2_MODE
	CoopFlow_Frame();
#endif
	CoopCS_Frame();
	CoopSnapshot_Frame();
}

qboolean Coop_ExecuteReliableCmd( const char *cmd ) {
	const char *c = Cmd_Argv( 0 );	// Coop_ExecuteReliable tokenized cmd
	if ( Coop_MenuCommand( c ) || Coop_CineCommand( c ) ) {
		return qtrue;
	}
#ifndef JK2_MODE
	if ( CoopFlow_Command( c ) ) {
		return qtrue;
	}
#endif
	if ( !Q_stricmp( c, "coop_map" ) ) {
		if ( coop.role != COOP_ROLE_GUEST ) {
			return qtrue;
		}
		const int gen = atoi( Cmd_Argv( 1 ) );
		const char *map = Cmd_Argv( 2 );
		coop.peerLoading = qfalse;	// the host is in its map again
		if ( gen <= 0 || !map[0] || gen == sess.mapGen ) {
			return qtrue;			// malformed, or the map we already load / run
		}
		sess.mapGen = gen;
		Q_strncpyz( sess.mapName, map, sizeof( sess.mapName ) );
		sess.cheats = atoi( Cmd_Argv( 3 ) );
		sess.transition = (qboolean)( atoi( Cmd_Argv( 4 ) ) != 0 && Coop_LocalMapRunning() );
		Q_strncpyz( sess.spawnTarget, Cmd_Argv( 5 ), sizeof( sess.spawnTarget ) );
		sess.skill = Cmd_Argc() > 6 ? atoi( Cmd_Argv( 6 ) ) : -1;
		sess.skillReloaded = qfalse;
		sess.loadPending = qtrue;
		sess.readySent = qfalse;
		CoopCS_NewMap();
		CoopSnapshot_NewMap();
		return qtrue;
	}
	if ( !Q_stricmp( c, "coop_ready" ) ) {
		if ( coop.role != COOP_ROLE_HOST ) {
			return qtrue;
		}
		coop.peerLoading = qfalse;
		if ( !Coop_LocalMapRunning() ) {
			return qtrue;			// we are loading ourselves: Coop_SessionMapLoaded sends the new map
		}
		if ( atoi( Cmd_Argv( 1 ) ) != coopHostMapGen ) {
			Coop_SendMap();			// the guest is in an old map
			return qtrue;
		}
		sess.guestReadyGen = coopHostMapGen;
		CoopCS_GuestReady();
		CoopSnapshot_GuestReady();
		sess.onWorldPending = qtrue;
		Com_Printf( "COOP: guest entered %s\n", sv_mapname->string );
		return qtrue;
	}
	if ( !Q_stricmp( c, "svcmd" ) ) {
		if ( coop.role == COOP_ROLE_GUEST && Coop_GuestInWorld() ) {
			const char *text = cmd + 6;		// raw text after "svcmd ": quotes stay as the host wrote them
			Com_Printf( "COOP: server command from host: %s\n", text );
			SV_SendServerCommand( NULL, "%s", text );
		}
		return qtrue;
	}
	if ( !Q_stricmp( c, "coop_savereq" ) ) {
		const char *name = Cmd_Argv( 1 );
		if ( coop.role == COOP_ROLE_HOST && Coop_HostGuestInWorld() && name[0] && !strchr( name, ';' ) && !strchr( name, '"' ) ) {
			Com_Printf( "COOP: the guest asked for a save (%s)\n", name );
			Cbuf_AddText( va( "save %s\n", name ) );
		} else {
			Com_Printf( "COOP: save request ignored (role %d, in world %d, name %s)\n", coop.role, Coop_HostGuestInWorld(), name );
		}
		return qtrue;
	}
	if ( !Q_stricmp( c, "g" ) ) {
		// a game command from the partner's game (Coop_SendGameCommand); argv(0) is "g"
#ifdef COOP_GAME
		if ( Coop_PartnerInWorld() && ge && ge->Coop_GameCommand ) {
			ge->Coop_GameCommand();
		}
#endif
		return qtrue;
	}
	return qfalse;	// Coop_ExecuteReliable logs unknown commands with coop_debug 1
}

// payloads: configstrings (Task 8), snapshots from Task 11
void Coop_WritePayload( msg_t *msg ) {
	CoopCS_Write( msg );		// configstrings first: snapshots refer to their indices
	CoopView_Write( msg );		// 17 bytes, before the snapshot takes the rest of the budget
	CoopSnapshot_Write( msg );
}

qboolean Coop_ParsePayload( int cmd, msg_t *msg ) {
	switch ( cmd ) {
	case coop_cs:		return CoopCS_Parse( msg );
	case coop_csack:	return CoopCS_ParseAck( msg );
	case coop_snapshot:	return CoopSnapshot_Parse( msg );
	case coop_snapack:	return CoopSnapshot_ParseAck( msg );
	case coop_view:		return CoopView_Parse( msg );
	default:			return qfalse;	// unknown payload: the link closes
	}
}
