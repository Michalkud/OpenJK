#include "coop_local.h"
#include "coop_leave.h"
#include "coop_version.h"
#include "coop_cutbuf.h"
#include "../ui/ui_shared.h"
#include "../client/client.h"

extern void UI_SetActiveMenu( const char *menuname, const char *menuID );


coopLink_t	coop;
cvar_t		*coop_port, *coop_name, *coop_timeout, *coop_debug, *coop_autotest;
cvar_t		*coop_inCutscene, *coop_cutsceneDelay;
static cvar_t *coop_role;
static cvar_t *coop_simLoss, *coop_simLatency, *coop_simJitter, *coop_autotestCount;
static cvar_t *coop_onlink;
static cvar_t *coop_password;
static cvar_t *coop_simProtocol;
static cvar_t *coop_simBackground;

coopRole_t	Coop_Role( void )		{ return coop.role; }
qboolean	Coop_IsLinked( void )	{ return (qboolean)( coop.state == COOP_LINK_ACTIVE ); }

static void Coop_Reset( coopRole_t role, coopLinkState_t state ) {
	memset( &coop, 0, sizeof( coop ) );
	CoopRel_Init( &coop.rel );
	CoopInQ_Init( &coop.inQueue );
	coop.role = role;
	coop.state = state;
	Cvar_Set( "coop_role", va( "%i", (int)role ) );
}

static void Coop_CloseLink( const char *reason, qboolean notifyPeer ) {
	if ( coop.state == COOP_LINK_ACTIVE ) {
		if ( notifyPeer ) {
			NET_OutOfBandPrint( NS_SERVER, coop.peer, "coopDisconnect \"%s\"", reason );
		}
		Coop_OnLinkDown( reason );
	}
	Com_Printf( "COOP: link closed: %s\n", reason );
	if ( coop.role == COOP_ROLE_HOST ) {
		Coop_Reset( COOP_ROLE_HOST, COOP_LINK_LISTENING );	// keep the port open for a reconnect
	} else {
		NET_IP_Close();
		Coop_Reset( COOP_ROLE_NONE, COOP_LINK_IDLE );
	}
}

// ---------------------------------------------------------------- protocol version (coop_version.h)

// coop_simProtocol (testing): 0 our COOP_PROTOCOL, >0 pretend to run that version, -1 act like a build from before
// the check (send no version, check none)
static qboolean Coop_VersionChecked( void ) {
	return (qboolean)( coop_simProtocol->integer != -1 );
}

static int Coop_OwnProtocol( void ) {
	return coop_simProtocol->integer > 0 ? coop_simProtocol->integer : COOP_PROTOCOL;
}

// " <version>", appended to coopConnect, coopAccept and coopInfo (older builds read none of their arguments past the
// ones they knew), or "" when acting like a build from before the check
static const char *Coop_VersionArg( void ) {
	static char arg[16];
	if ( !Coop_VersionChecked() ) {
		return "";
	}
	Com_sprintf( arg, sizeof( arg ), " %d", Coop_OwnProtocol() );
	return arg;
}

// Why a join failed, for the player at this machine and not only the log. Kept until Coop_TellFrame can show it:
// packet handlers can run inside a nested Com_EventLoop, where the menus must not be touched, and the host may be
// loading, in its menus or in a video (kejim_post's opening crawl).
#define COOP_TELL_KEEP_MS	60000
static char	coopTellPending[MAX_STRING_CHARS];
static int	coopTellSince;
static char	coopTellLast[MAX_STRING_CHARS];
static int	coopTellLastTime;

static void Coop_TellRefusal( const char *text ) {
	if ( coop.state == COOP_LINK_ACTIVE ) {
		return;	// a stray sender must not put a center print on a host in the middle of a game
	}
	const int now = Sys_Milliseconds();
	const qboolean repeat = (qboolean)( coop.role == COOP_ROLE_HOST && !strcmp( text, coopTellLast )
		&& now - coopTellLastTime < 3000 );
	coopTellLastTime = now;	// sliding: the guest sends coopConnect again every second until it hears back
	if ( repeat ) {
		return;
	}
	Q_strncpyz( coopTellLast, text, sizeof( coopTellLast ) );
	Q_strncpyz( coopTellPending, text, sizeof( coopTellPending ) );
	coopTellSince = now;
}

// a new session (link up, coop_host, coop_connect, coop_disconnect): an old refusal must not show in it
static void Coop_TellCancel( void ) {
	coopTellPending[0] = 0;
	coopTellLast[0] = 0;
}

// coop_name / coop_password for a quoted wire argument (CoopVersion_SafeArg); one buffer each, both go in one line
static const char *Coop_SafeName( void ) {
	static char buf[MAX_STRING_CHARS];
	CoopVersion_SafeArg( coop_name->string, buf, sizeof( buf ) );
	return buf;
}

static const char *Coop_SafePassword( void ) {
	static char buf[MAX_STRING_CHARS];
	CoopVersion_SafeArg( coop_password->string, buf, sizeof( buf ) );
	return buf;
}

static void Coop_TellFrame( void ) {
	if ( !coopTellPending[0] ) {
		return;
	}
	if ( Sys_Milliseconds() - coopTellSince > COOP_TELL_KEEP_MS ) {
		Com_Printf( "COOP: no screen to show the refusal on for %d s, dropped\n", COOP_TELL_KEEP_MS / 1000 );
		coopTellPending[0] = 0;
		return;
	}
	if ( Coop_LocalMapReady() && cls.state == CA_ACTIVE && !CL_IsRunningInGameCinematic() ) {
		char screen[MAX_STRING_CHARS];
		CoopVersion_ScreenText( coopTellPending, screen, sizeof( screen ) );	// a center print does not wrap
		coopTellPending[0] = 0;
		SV_SendServerCommand( NULL, "cp \"%s\"", screen );
		Com_Printf( "COOP: sent to the screen as a center print\n" );
	} else if ( !Coop_LocalMapRunning() && coop.role != COOP_ROLE_HOST && cls.state == CA_DISCONNECTED ) {
		// the guest joins from the menus ("Pripojit" closes them, the main menu comes back): the main menu's error
		// popup shows com_errorMessage, but only when the menu is activated (UI_MainMenu)
		Cvar_Set( "com_errorMessage", coopTellPending );
		coopTellPending[0] = 0;
		UI_SetActiveMenu( "mainMenu", NULL );
		const menuDef_t *focus = Menu_GetFocused();
		Com_Printf( "COOP: on screen: menu \"%s\" open, com_errorMessage \"%s\"\n", focus ? focus->window.name : "none",
			Cvar_VariableString( "com_errorMessage" ) );
	}
}

qboolean Coop_AddReliable( const char *cmd ) {
	if ( coop.state != COOP_LINK_ACTIVE ) {
		return qfalse;
	}
	// the host in a cutscene stamps its game's commands with its time: the guest runs each when its buffered
	// world gets there (coop_cutbuf.h). Session commands (map, loading...) stay as they are.
	static char stamped[COOP_MAX_RELIABLE_LEN];
	if ( coop.role == COOP_ROLE_HOST && coop_inCutscene->integer
		&& ( !Q_strncmp( cmd, "g ", 2 ) || !Q_strncmp( cmd, "svcmd ", 6 ) )
		&& CoopCutBuf_Stamp( cmd, sv.time, stamped, sizeof( stamped ) ) > 0 && (int)strlen( stamped ) <= COOP_MAX_WIRE_CMD_LEN ) {
		cmd = stamped;
	}
	if ( (int)strlen( cmd ) > COOP_MAX_WIRE_CMD_LEN ) {
		Com_Printf( "COOP: reliable command too long (%d chars), dropped\n", (int)strlen( cmd ) );
		return qfalse;
	}
	if ( !CoopRel_Add( &coop.rel, cmd ) ) {
		Coop_CloseLink( "reliable command overflow", qtrue );
		return qfalse;
	}
	return qtrue;
}

int Coop_ReliableFree( void ) {
	return coop.state == COOP_LINK_ACTIVE ? CoopRel_FreeSlots( &coop.rel ) : 0;
}

// ---------------------------------------------------------------- fragmentation self-test

#define COOP_TEST_MAX_BYTES		( COOP_MAX_MSGLEN - 1024 )

static int Coop_TestClamp( int bytes ) {
	return bytes < 1 ? 1 : ( bytes > COOP_TEST_MAX_BYTES ? COOP_TEST_MAX_BYTES : bytes );
}

static byte Coop_TestByte( int i ) {
	return (byte)( ( i * 31 + 7 ) & 0xff );
}

static unsigned Coop_TestMix( unsigned sum, byte b ) {
	return sum * 33 + b;
}

// coop_test: long length, long checksum, length bytes of a fixed pattern
static void Coop_WriteTest( msg_t *msg ) {
	const int length = coop.testPending;
	if ( !length || Coop_MsgRoom( msg ) < 9 + length ) {
		return;	// nothing to send, or no room next to the reliables: try the next packet
	}
	unsigned sum = 5381;
	for ( int i = 0; i < length; i++ ) {
		sum = Coop_TestMix( sum, Coop_TestByte( i ) );
	}
	MSG_WriteByte( msg, coop_test );
	MSG_WriteLong( msg, length );
	MSG_WriteLong( msg, (int)sum );
	byte *data = (byte *)MSG_GetSpace( msg, length );
	for ( int i = 0; i < length; i++ ) {
		data[i] = Coop_TestByte( i );
	}
	if ( --coop.testRepeats <= 0 ) {
		coop.testPending = 0;	// otherwise the same payload goes out again in the next packet (loss test)
	}
	Com_Printf( "COOP: test payload %d bytes sent\n", length );
}

// returns qfalse if the rest of the packet cannot be parsed
static qboolean Coop_ReadTest( msg_t *msg ) {
	const int length = MSG_ReadLong( msg );
	const unsigned checksum = (unsigned)MSG_ReadLong( msg );
	if ( length < 0 || length > msg->cursize - msg->readcount ) {
		Com_Printf( "COOP: test payload corrupt (%d bytes)\n", length );
		return qfalse;
	}
	const byte *data = msg->data + msg->readcount;
	msg->readcount += length;
	unsigned sum = 5381;
	qboolean ok = qtrue;
	for ( int i = 0; i < length; i++ ) {
		if ( data[i] != Coop_TestByte( i ) ) {
			ok = qfalse;
		}
		sum = Coop_TestMix( sum, data[i] );
	}
	if ( ok && sum == checksum ) {
		Com_Printf( "COOP: test payload %d bytes ok\n", length );
	} else {
		Com_Printf( "COOP: test payload corrupt (%d bytes)\n", length );
	}
	return qtrue;
}

qboolean Coop_LocalMapRunning( void ) {
	return (qboolean)( com_sv_running && com_sv_running->integer && sv.state == SS_GAME );
}

qboolean Coop_LocalMapReady( void ) {
	return (qboolean)( Coop_LocalMapRunning() && svs.clients && svs.clients[0].state == CS_ACTIVE );
}

static void Coop_LinkUp( netadr_t from ) {
	Coop_TellCancel();
	Cvar_Set( "coop_peername", coop.peerName );	// cgame shows it over the partner (design 27)
	CoopNetchan_Setup( coop.role == COOP_ROLE_HOST ? NS_SERVER : NS_CLIENT, &coop.chan, from );
	coop.peer = from;
	coop.state = COOP_LINK_ACTIVE;
	coop.lastReceived = Sys_Milliseconds();
	coop.lastSent = 0;
	Com_Printf( "COOP: link up (%s, peer \"%s\")\n", NET_AdrToString( from ), coop.peerName );
	Coop_AddReliable( va( "hello \"%s\"", Coop_SafeName() ) );
	if ( coop_autotest->integer > 0 ) {
		coop.testPending = Coop_TestClamp( coop_autotest->integer );
		coop.testRepeats = coop_autotestCount->integer < 1 ? 1 : coop_autotestCount->integer;
	}
	if ( coop.localLoading ) {
		Coop_AddReliable( "loading" );	// the peer must not time us out while our client finishes loading
	}
	coop.onLinkPending = (qboolean)( coop_onlink->string[0] != 0 );
	Coop_OnLinkUp();
}

// ---------------------------------------------------------------- commands

static void Coop_ReloadMap_f( void ) {
	if ( !Coop_LocalMapRunning() ) {
		Com_Printf( "COOP: no map is running\n" );
		return;
	}
	Cbuf_AddText( va( "%s %s\n", Cvar_VariableIntegerValue( "helpUsObi" ) ? "devmap" : "map", sv_mapname->string ) );
}

static void Coop_Host_f( void ) {
	if ( coop.state != COOP_LINK_IDLE ) {
		Com_Printf( "COOP: already active, use coop_disconnect first\n" );
		return;
	}
	if ( coop_port->integer < 1 || coop_port->integer > 65535 ) {
		Com_Printf( "COOP: invalid coop_port %d (use 1..65535)\n", coop_port->integer );
		return;
	}
	if ( !NET_IP_Open( coop_port->integer ) ) {
		Com_Printf( "COOP: cannot open UDP port %d\n", coop_port->integer );
		return;
	}
	Coop_Reset( COOP_ROLE_HOST, COOP_LINK_LISTENING );
	Coop_TellCancel();
	Com_Printf( "COOP: hosting on UDP port %d\n", NET_IP_LocalPort() );
}

// LAN discovery (design 28): coop_find broadcasts "coopDiscover", hosts answer "coopInfo"; the first
// host found becomes coop_connectaddr (the Coop menu's address field)
#define COOP_FIND_MS	1500
static int	coopFindUntil;
static int	coopFound;
static qboolean	coopFoundSameVersion;	// coop_connectaddr holds a host with our version

static void Coop_Find_f( void ) {
	if ( coop.state != COOP_LINK_IDLE ) {
		Com_Printf( "COOP: already active, use coop_disconnect first\n" );
		return;
	}
	if ( !coopFindUntil && !NET_IP_Open( PORT_ANY ) ) {
		Com_Printf( "COOP: cannot open a UDP socket\n" );
		return;
	}
	netadr_t adr;
	memset( &adr, 0, sizeof( adr ) );
	adr.type = NA_IP;
	adr.ip[0] = adr.ip[1] = adr.ip[2] = adr.ip[3] = 255;
	adr.port = BigShort( (short)( coop_port->integer > 0 ? coop_port->integer : COOP_DEFAULT_PORT ) );
	NET_OutOfBandPrint( NS_CLIENT, adr, "coopDiscover" );
	coopFindUntil = Sys_Milliseconds() + COOP_FIND_MS;
	coopFound = 0;
	coopFoundSameVersion = qfalse;
	Com_Printf( "COOP: looking for games on the LAN...\n" );
}

static void Coop_FindFrame( int now ) {
	if ( !coopFindUntil || now < coopFindUntil ) {
		return;
	}
	coopFindUntil = 0;
	Com_Printf( "COOP: %d game(s) found\n", coopFound );
	if ( coop.state == COOP_LINK_IDLE ) {
		NET_IP_Close();
	}
}

static void Coop_Connect_f( void ) {
	// no argument: the address typed in the Coop menu (coop_connectaddr)
	const char *target = Cmd_Argc() == 2 ? Cmd_Argv( 1 ) : Cvar_VariableString( "coop_connectaddr" );
	if ( Cmd_Argc() > 2 || !target[0] ) {
		Com_Printf( "usage: coop_connect <address[:port]>\n" );
		return;
	}
	char targetBuf[MAX_QPATH];
	Q_strncpyz( targetBuf, target, sizeof( targetBuf ) );
	Cvar_Set( "coop_connectaddr", targetBuf );	// remembered for the menu
	Cmd_TokenizeString( va( "coop_connect %s", targetBuf ) );
	if ( coop.state != COOP_LINK_IDLE ) {
		Com_Printf( "COOP: already active, use coop_disconnect first\n" );
		return;
	}
	netadr_t adr;
	if ( !NET_StringToAdr( Cmd_Argv( 1 ), &adr ) || adr.type != NA_IP ) {
		Com_Printf( "COOP: bad address \"%s\" (use an IP, not localhost)\n", Cmd_Argv( 1 ) );
		return;
	}
	if ( !adr.port ) {
		if ( coop_port->integer < 1 || coop_port->integer > 65535 ) {
			Com_Printf( "COOP: invalid coop_port %d (use 1..65535)\n", coop_port->integer );
			return;
		}
		adr.port = BigShort( (short)coop_port->integer );
	}
	if ( !NET_IP_Open( PORT_ANY ) ) {
		Com_Printf( "COOP: cannot open a UDP socket\n" );
		return;
	}
	Coop_Reset( COOP_ROLE_GUEST, COOP_LINK_CONNECTING );
	Coop_TellCancel();
	coop.peer = adr;
	coop.challenge = ( ( rand() << 16 ) ^ rand() ^ Sys_Milliseconds() ) & 0x7fffffff;
	coop.connectStart = Sys_Milliseconds();
	Com_Printf( "COOP: connecting to %s\n", NET_AdrToString( adr ) );
}

static void Coop_Disconnect_f( void ) {
	Coop_TellCancel();
	if ( coop.state == COOP_LINK_IDLE ) {
		return;
	}
	if ( coop.state == COOP_LINK_ACTIVE ) {
		Coop_CloseLink( "user disconnected", qtrue );
	}
	NET_IP_Close();
	Coop_Reset( COOP_ROLE_NONE, COOP_LINK_IDLE );
	Com_Printf( "COOP: stopped\n" );
}

// bandwidth for coop_status: bytes over the last full second
static int	coopBytesOut, coopBytesIn, coopRateStart, coopKbpsOut, coopKbpsIn;

static void Coop_CountBytes( int out, int in ) {
	const int now = Sys_Milliseconds();
	coopBytesOut += out;
	coopBytesIn += in;
	if ( now - coopRateStart >= 1000 ) {
		coopKbpsOut = coopBytesOut * 8 / ( now - coopRateStart );
		coopKbpsIn = coopBytesIn * 8 / ( now - coopRateStart );
		coopBytesOut = coopBytesIn = 0;
		coopRateStart = now;
	}
}

static void Coop_Status_f( void ) {
	static const char *states[] = { "idle", "listening", "connecting", "active" };
	Com_Printf( "role %d, state %s, port %d\n", coop.role, states[coop.state], NET_IP_LocalPort() );
	if ( coop.state == COOP_LINK_ACTIVE ) {
		Com_Printf( "peer %s \"%s\", last packet %d ms ago, reliable out %d pending, in %d\n",
			NET_AdrToString( coop.peer ), coop.peerName, Sys_Milliseconds() - coop.lastReceived,
			CoopRel_PendingCount( &coop.rel ), coop.rel.inSequence );
		Com_Printf( "bandwidth out %d kbit/s, in %d kbit/s\n", coopKbpsOut, coopKbpsIn );
	}
}

static void Coop_Say_f( void ) {
	if ( coop.state != COOP_LINK_ACTIVE ) {
		Com_Printf( "COOP: not connected\n" );
		return;
	}
	Coop_AddReliable( va( "say \"%s\"", Cmd_Args() ) );
}

static void Coop_SendTest_f( void ) {
	if ( Cmd_Argc() != 2 ) {
		Com_Printf( "usage: coop_sendtest <bytes>\n" );
		return;
	}
	if ( coop.state != COOP_LINK_ACTIVE ) {
		Com_Printf( "COOP: not connected\n" );
		return;
	}
	coop.testPending = Coop_TestClamp( atoi( Cmd_Argv( 1 ) ) );
	coop.testRepeats = 1;
}

// ---------------------------------------------------------------- packets

static void Coop_ConnectionlessPacket( netadr_t from, msg_t *msg ) {
	MSG_BeginReading( msg );
	MSG_ReadLong( msg );	// -1
	Cmd_TokenizeString( MSG_ReadStringLine( msg ) );
	const char *c = Cmd_Argv( 0 );

	if ( coop.role == COOP_ROLE_HOST && !Q_stricmp( c, "coopDiscover" ) ) {
		NET_OutOfBandPrint( NS_SERVER, from, "coopInfo \"%s\" \"%s\" %d%s", Coop_SafeName(),
			sv_mapname ? sv_mapname->string : "", coop.state == COOP_LINK_ACTIVE ? 1 : 0, Coop_VersionArg() );
		return;
	}
	if ( coopFindUntil && coop.state == COOP_LINK_IDLE && !Q_stricmp( c, "coopInfo" ) ) {
		const char *adr = NET_AdrToString( from );
		const int version = CoopVersion_Parse( Cmd_Argv( 4 ) );	// none from builds before the check
		const qboolean same = (qboolean)( !Coop_VersionChecked() || !CoopVersion_Refusal( version, Coop_OwnProtocol() ) );
		Com_Printf( "COOP: found \"%s\" at %s, map %s%s%s\n", Cmd_Argv( 1 ), adr, Cmd_Argv( 2 ),
			atoi( Cmd_Argv( 3 ) ) ? ", full" : "",
			same ? "" : va( ", different version (coop protocol %d, ours %d) - update both games", version, Coop_OwnProtocol() ) );
		if ( !coopFound++ || ( same && !coopFoundSameVersion ) ) {
			Cvar_Set( "coop_connectaddr", adr );	// the first host, or the first one that can play with us
			coopFoundSameVersion = same;
		}
		return;
	}
	if ( coop.role == COOP_ROLE_HOST && !Q_stricmp( c, "coopConnect" ) ) {
		// coopConnect <challenge> "name" "password" <version>. No build id or game data checks: the players build on
		// different platforms. The explicit protocol version (coop_version.h) says whether the builds can talk.
		const int challenge = atoi( Cmd_Argv( 1 ) );
		if ( Coop_VersionChecked() ) {
			const int guestVersion = CoopVersion_Parse( Cmd_Argv( 4 ) );	// none from builds before the check
			const char *why = CoopVersion_Refusal( Coop_OwnProtocol(), guestVersion );
			if ( why ) {
				NET_OutOfBandPrint( NS_SERVER, from, "coopReject \"%s\"", why );
				Com_Printf( "COOP: refused \"%s\" at %s: %s (coop protocol %d, ours %d)\n", Cmd_Argv( 2 ),
					NET_AdrToString( from ), why, guestVersion, Coop_OwnProtocol() );
				Coop_TellRefusal( why );
				return;
			}
		}
		if ( coop_password->string[0] && strcmp( Cmd_Argv( 3 ), Coop_SafePassword() ) ) {	// the guest sends it made safe too
			NET_OutOfBandPrint( NS_SERVER, from, "coopReject \"Spatne heslo\"" );
			return;
		}
		if ( coop.state == COOP_LINK_ACTIVE ) {
			if ( NET_CompareAdr( from, coop.peer ) && challenge == coop.challenge ) {
				NET_OutOfBandPrint( NS_SERVER, from, "coopAccept %d \"%s\"%s", challenge, Coop_SafeName(),
					Coop_VersionArg() );	// our accept was lost
			} else {
				NET_OutOfBandPrint( NS_SERVER, from, "coopReject \"Hra je plna - partner uz je pripojen\"" );
			}
			return;
		}
		coop.challenge = challenge;
		CoopVersion_SafeArg( Cmd_Argv( 2 ), coop.peerName, sizeof( coop.peerName ) );
		NET_OutOfBandPrint( NS_SERVER, from, "coopAccept %d \"%s\"%s", challenge, Coop_SafeName(), Coop_VersionArg() );
		Coop_LinkUp( from );
		return;
	}

	if ( !NET_CompareAdr( from, coop.peer ) ) {
		return;
	}
	if ( coop.state == COOP_LINK_CONNECTING ) {
		if ( !Q_stricmp( c, "coopAccept" ) && atoi( Cmd_Argv( 1 ) ) == coop.challenge ) {
			// coopAccept <challenge> "name" <version>
			const int hostVersion = CoopVersion_Parse( Cmd_Argv( 3 ) );	// none from builds before the check
			const char *why = Coop_VersionChecked() ? CoopVersion_Refusal( hostVersion, Coop_OwnProtocol() ) : NULL;
			if ( why ) {
				// a host from before the check linked up when it accepted: tell it now, so it does not wait out its
				// timeout on a dead link (it closes on coopDisconnect from its peer); twice, one may be lost
				char reason[MAX_STRING_CHARS];
				Q_strncpyz( reason, why, sizeof( reason ) );
				NET_OutOfBandPrint( NS_CLIENT, from, "coopDisconnect \"%s\"", reason );
				NET_OutOfBandPrint( NS_CLIENT, from, "coopDisconnect \"%s\"", reason );
				Com_Printf( "COOP: left host \"%s\" at %s: %s (coop protocol %d, ours %d)\n", Cmd_Argv( 2 ),
					NET_AdrToString( from ), reason, hostVersion, Coop_OwnProtocol() );
				NET_IP_Close();
				Coop_Reset( COOP_ROLE_NONE, COOP_LINK_IDLE );
				Coop_TellRefusal( reason );
				return;
			}
			CoopVersion_SafeArg( Cmd_Argv( 2 ), coop.peerName, sizeof( coop.peerName ) );
			Coop_LinkUp( from );
		} else if ( !Q_stricmp( c, "coopReject" ) ) {
			char reason[MAX_STRING_CHARS];
			Q_strncpyz( reason, Cmd_Argv( 1 ), sizeof( reason ) );
			Com_Printf( "COOP: rejected: %s\n", reason );
			NET_IP_Close();
			Coop_Reset( COOP_ROLE_NONE, COOP_LINK_IDLE );
			Coop_TellRefusal( reason );
		}
		return;
	}
	if ( coop.state == COOP_LINK_ACTIVE && !Q_stricmp( c, "coopDisconnect" ) ) {
		Coop_CloseLink( va( "peer left (%s)", Cmd_Argv( 1 ) ), qfalse );
	}
}

static void Coop_ExecuteReliable( const char *s ) {
	if ( coop_debug->integer ) {
		Com_Printf( "COOP: <- %s\n", s );
	}
	Cmd_TokenizeString( s );
	const char *c = Cmd_Argv( 0 );
	if ( !Q_stricmp( c, "hello" ) ) {
		Com_Printf( "COOP: hello from %s\n", Cmd_Argv( 1 ) );
	} else if ( !Q_stricmp( c, "say" ) ) {
		Com_Printf( "COOP %s: %s\n", coop.peerName, Cmd_Argv( 1 ) );
	} else if ( !Q_stricmp( c, "loading" ) ) {
		coop.peerLoading = qtrue;
		coop.peerLoadingSince = Sys_Milliseconds();
		Com_Printf( "COOP: peer is loading a map\n" );
	} else if ( !Q_stricmp( c, "loaded" ) ) {
		coop.peerLoading = qfalse;
		Com_Printf( "COOP: peer finished loading\n" );
	} else if ( !Q_stricmp( c, "bugpart" ) ) {
		Coop_ReportPart();
	} else if ( !Q_stricmp( c, "trkpart" ) ) {
		Coop_FeedPart();
	} else if ( !Coop_ExecuteReliableCmd( s ) && coop_debug->integer ) {
		Com_Printf( "COOP: unknown reliable command \"%s\"\n", c );
	}
}

static void Coop_ParsePacket( msg_t *msg ) {
	CoopRel_Ack( &coop.rel, MSG_ReadLong( msg ) );
	while ( coop.state == COOP_LINK_ACTIVE ) {
		const int cmd = MSG_ReadByte( msg );
		if ( cmd == coop_eof ) {
			return;
		}
		if ( cmd == coop_reliable ) {
			const int seq = MSG_ReadLong( msg );
			char text[COOP_MAX_RELIABLE_LEN];
			Q_strncpyz( text, MSG_ReadString( msg ), sizeof( text ) );
			// never run handlers here (we may be inside a nested Com_EventLoop): Coop_Frame runs them.
			// A full queue leaves the command unacknowledged, so the peer sends it again.
			if ( !CoopInQ_Full( &coop.inQueue ) && CoopRel_Accept( &coop.rel, seq ) ) {
				CoopInQ_Push( &coop.inQueue, text );
				int stamp;
				CoopCutBuf_Unstamp( text, &stamp );
				if ( stamp >= 0 && coop.role == COOP_ROLE_GUEST ) {
					CoopSnapshot_StampArrived( stamp );
				}
			}
		} else if ( cmd == coop_test ) {
			if ( !Coop_ReadTest( msg ) ) {
				return;
			}
		} else if ( !Coop_ParsePayload( cmd, msg ) ) {
			Coop_CloseLink( va( "bad packet command %d", cmd ), qtrue );
			return;
		}
	}
}

// in order; a command the host stamped in a cutscene waits until our buffered clock gets to its time, and
// everything behind it waits with it
static void Coop_RunInbound( void ) {
	static int heldSince = -1;
	const char *queued;
	while ( coop.state == COOP_LINK_ACTIVE && ( queued = CoopInQ_Front( &coop.inQueue ) ) != nullptr ) {
		int stamp;
		const char *cmd = CoopCutBuf_Unstamp( queued, &stamp );
		if ( stamp >= 0 && coop.role == COOP_ROLE_GUEST ) {
			const int now = Sys_Milliseconds();
			if ( heldSince < 0 ) {
				heldSince = now;
			}
			if ( !CoopCutBuf_CommandDue( stamp, sv.time, CoopSnapshot_Buffered() == qtrue, now - heldSince,
					CoopCutBuf_ClampDelay( coop_cutsceneDelay->integer ) + COOP_CUTBUF_MAX_EXTRA_MS ) ) {
				break;
			}
		}
		heldSince = -1;
		char text[COOP_MAX_RELIABLE_LEN];
		Q_strncpyz( text, cmd, sizeof( text ) );
		CoopInQ_Pop( &coop.inQueue );
		if ( stamp >= 0 && coop.role == COOP_ROLE_GUEST ) {
			CoopSnapshot_CommandRan( stamp );
		}
		Coop_ExecuteReliable( text );
	}
}

static void Coop_PacketEvent( netadr_t from, msg_t *msg ) {
	if ( msg->cursize >= 4 && *(int *)msg->data == -1 ) {
		Coop_ConnectionlessPacket( from, msg );
		return;
	}
	if ( coop.state != COOP_LINK_ACTIVE || !NET_CompareAdr( from, coop.peer ) ) {
		return;
	}
	if ( !CoopNetchan_Process( &coop.chan, msg ) ) {
		return;	// out of order, duplicated or a fragment
	}
	coop.lastReceived = Sys_Milliseconds();
	Coop_CountBytes( 0, msg->cursize );
	Coop_ParsePacket( msg );
}

// sets the flag for its lifetime and clears it also when Com_Error unwinds through the parser
struct CoopReceiveGuard {
	qboolean &flag;
	explicit CoopReceiveGuard( qboolean &f ) : flag( f ) { flag = qtrue; }
	~CoopReceiveGuard() { flag = qfalse; }
};

// called from Com_EventLoop; reassembled messages can exceed the engine's MAX_MSGLEN event buffer
void Coop_ReceivePackets( void ) {
	static byte		buf[COOP_MAX_MSGLEN];
	static qboolean	receiving;
	if ( receiving ) {
		return;	// a nested Com_EventLoop (cgame loading screen, cl_cgame.cpp:863) must not overwrite buf mid-parse
	}
	CoopReceiveGuard guard( receiving );
	NET_IP_FlushSimulated();
	netadr_t	from;
	msg_t		msg;
	MSG_Init( &msg, buf, sizeof( buf ) );
	while ( NET_IP_GetPacket( &from, &msg ) ) {
		Coop_PacketEvent( from, &msg );
	}
}

static void Coop_SendPacket( qboolean reliableOnly ) {
	static byte buf[COOP_MAX_MSGLEN];
	msg_t msg;
	MSG_Init( &msg, buf, COOP_MAX_PAYLOAD );	// the largest message the coop netchan can deliver
	msg.allowoverflow = qtrue;					// an overflow sets msg.overflowed instead of ERR_FATAL (msg.cpp:74-84)
	MSG_WriteLong( &msg, coop.rel.inSequence );
	const int pending = CoopRel_PendingCount( &coop.rel );
	for ( int i = 0; i < pending; i++ ) {
		int seq;
		const char *cmd = CoopRel_Pending( &coop.rel, i, &seq );
		if ( msg.cursize + (int)strlen( cmd ) + 16 > msg.maxsize / 2 ) {
			break;	// the rest goes in a later packet; the peer needs them in order anyway
		}
		MSG_WriteByte( &msg, coop_reliable );
		MSG_WriteLong( &msg, seq );
		MSG_WriteString( &msg, cmd );
	}
	if ( !reliableOnly ) {
		Coop_WriteTest( &msg );
		Coop_WritePayload( &msg );	// writers stay within Coop_MsgRoom, leaving COOP_MSG_TAIL bytes
	}
	MSG_WriteByte( &msg, coop_eof );
	coop.lastSent = Sys_Milliseconds();
	if ( msg.overflowed ) {
		Com_Printf( "COOP: outgoing packet overflowed (%d bytes), dropped\n", msg.cursize );
		return;
	}
	CoopNetchan_Transmit( &coop.chan, msg.cursize, msg.data );
	Coop_CountBytes( msg.cursize, 0 );
}

void Coop_FlushNow( void ) {
	if ( coop.state != COOP_LINK_ACTIVE ) {
		return;
	}
	Coop_SendPacket( qtrue );
	Coop_SendPacket( qtrue );	// twice: one lost packet must not cost the link
}

void Coop_MapLoadStarting( void ) {
	coop.localLoading = qtrue;
	Coop_SessionMapLoading();
	if ( coop.state != COOP_LINK_ACTIVE ) {
		return;
	}
	Coop_AddReliable( "loading" );
	Coop_FlushNow();
	Com_Printf( "COOP: map load started, peer notified\n" );
}

void Coop_MapLoadFinished( void ) {
	coop.lastReceived = Sys_Milliseconds();	// nothing could be received during the synchronous load
	Coop_SessionMapLoaded();
}

// Issue #10: a window in the background (alt+tab, minimized) must not stall the co-op link. The host runs the server,
// so a host loop slowed by the background frame caps (com_maxfpsMinimized 50, com_maxfpsUnfocused) or blocked in
// the swap of a window nobody sees leaves the guest without snapshots; the guest's loop stands in for its link's
// timeout. While the link is up Com_Frame therefore ignores those caps (common.cpp), and the renderers skip
// drawing a minimized window. coop_simBackground makes one machine act as if its window was in the background (1:
// without focus, 2: minimized) so this can be tried without a second screen.
int Coop_SimBackground( void ) {
	return coop_simBackground ? coop_simBackground->integer : 0;
}

int Coop_Background( void ) {
	const int sim = Coop_SimBackground();
	if ( sim >= 2 || ( com_minimized && com_minimized->integer ) ) {
		return 2;
	}
	if ( sim == 1 || ( com_unfocused && com_unfocused->integer ) ) {
		return 1;
	}
	return 0;
}

// every few seconds while the window is in the background and the link is up: how often this machine's loop ran and
// when the partner was last heard
static void Coop_BackgroundReport( int now ) {
	static int since, frames, lastKind;
	const int kind = coop.state == COOP_LINK_ACTIVE ? Coop_Background() : 0;
	if ( kind != lastKind ) {
		if ( kind ) {
			Com_Printf( "COOP: window %s%s, the %s keeps its full frame rate while the link is up\n",
				kind == 2 ? "minimized" : "without focus", Coop_SimBackground() ? " (coop_simBackground)" : "",
				coop.role == COOP_ROLE_HOST ? "server" : "game" );
		} else if ( lastKind ) {
			Com_Printf( "COOP: window back in the foreground\n" );
		}
		lastKind = kind;
		since = now;
		frames = 0;
	}
	if ( !kind ) {
		return;
	}
	frames++;
	if ( now - since >= 5000 ) {
		Com_Printf( "COOP: in the background: %d frames in %d ms (%d fps), the partner was last heard %d ms ago\n",
			frames, now - since, frames * 1000 / ( now - since ), now - coop.lastReceived );
		since = now;
		frames = 0;
	}
}

void Coop_Frame( void ) {
	NET_IP_SetSimulation( coop_simLoss->integer, coop_simLatency->integer, coop_simJitter->integer );
	NET_IP_FlushSimulated();
	const int now = Sys_Milliseconds();
	static int lastFrame;
	if ( coop.state == COOP_LINK_ACTIVE && lastFrame && now - lastFrame > COOP_HITCH_MS && !coop.localLoading ) {
		Com_Printf( "COOP: hitch, a frame took %d ms\n", now - lastFrame );	// stutter reports: this machine stood still
	}
	lastFrame = now;
	Coop_BackgroundReport( now );
	Coop_MenuFrame();
	Coop_CineFrame();
	Coop_ReportFrame();
	Coop_FindFrame( now );
	Coop_TellFrame();
	if ( coop.localLoading && Coop_LocalMapReady() ) {
		coop.localLoading = qfalse;
		if ( coop.state == COOP_LINK_ACTIVE ) {
			Coop_AddReliable( "loaded" );
			Com_Printf( "COOP: map loaded, peer notified\n" );
		}
	}
	if ( coop.state == COOP_LINK_CONNECTING ) {
		if ( now - coop.connectStart > COOP_CONNECT_TIMEOUT_MS ) {
			Com_Printf( "COOP: connection to %s timed out\n", NET_AdrToString( coop.peer ) );
			NET_IP_Close();
			Coop_Reset( COOP_ROLE_NONE, COOP_LINK_IDLE );
		} else if ( now - coop.lastSent >= COOP_CONNECT_RESEND_MS ) {
			NET_OutOfBandPrint( NS_CLIENT, coop.peer, "coopConnect %d \"%s\" \"%s\"%s",
				coop.challenge, Coop_SafeName(), Coop_SafePassword(), Coop_VersionArg() );
			coop.lastSent = now;
		}
		return;
	}
	if ( coop.state != COOP_LINK_ACTIVE ) {
		return;
	}
	Coop_RunInbound();
	if ( coop.state != COOP_LINK_ACTIVE ) {
		return;	// a command closed the link
	}
	if ( coop.onLinkPending ) {
		coop.onLinkPending = qfalse;
		Cbuf_AddText( va( "%s\n", coop_onlink->string ) );
	}
	const qboolean wasBuffered = CoopSnapshot_Buffered();
	Coop_SessionFrame();
	if ( wasBuffered && !CoopSnapshot_Buffered() && coop.state == COOP_LINK_ACTIVE ) {
		Coop_RunInbound();	// the cutscene ended here: the commands it held run before this frame is drawn
	}
	int timeoutMs = ( coop_timeout->integer < COOP_MIN_TIMEOUT_SEC ? COOP_MIN_TIMEOUT_SEC : coop_timeout->integer ) * 1000;
	if ( coop.localLoading || ( coop.peerLoading && now - coop.peerLoadingSince < COOP_LOAD_TIMEOUT_MS ) ) {
		timeoutMs = COOP_LOAD_TIMEOUT_MS;
	}
	if ( now - coop.lastReceived > timeoutMs ) {
		Coop_CloseLink( "timed out", qtrue );
		return;
	}
	if ( now - coop.lastSent >= COOP_PACKET_INTERVAL_MS ) {
		Coop_SendPacket( qfalse );
	}
}

void Coop_Init( void ) {
	coop_port		= Cvar_Get( "coop_port", va( "%d", COOP_DEFAULT_PORT ), CVAR_ARCHIVE );
	coop_name		= Cvar_Get( "coop_name", "Padawan", CVAR_ARCHIVE );
	coop_timeout	= Cvar_Get( "coop_timeout", "20", 0 );
	coop_debug		= Cvar_Get( "coop_debug", "0", 0 );
	coop_password	= Cvar_Get( "coop_password", "", 0 );
	Coop_MenuInit();
	Coop_CineInit();
	coop_simBackground	= Cvar_Get( "coop_simBackground", "0", 0 );	// testing: 1 = act as if this window lost focus, 2 = as if it was minimized
	coop_simProtocol	= Cvar_Get( "coop_simProtocol", "0", 0 );	// testing: >0 pretend to run that coop protocol, -1 one from before the version check
	Cvar_Get( "coop_connectaddr", "", CVAR_ARCHIVE );		// the Coop menu's host address	// host: required from the guest; guest: sent to the host
	coop_autotest	= Cvar_Get( "coop_autotest", "0", 0 );	// >0: send a coop_test payload of that size on link up
	coop_autotestCount	= Cvar_Get( "coop_autotestCount", "1", 0 );	// packets in a row that carry the coop_autotest payload
	coop_simLoss		= Cvar_Get( "coop_simLoss", "0", 0 );		// % of outgoing coop UDP packets dropped (testing)
	coop_simLatency		= Cvar_Get( "coop_simLatency", "0", 0 );	// ms added to outgoing coop UDP packets (testing)
	coop_simJitter		= Cvar_Get( "coop_simJitter", "0", 0 );	// up to this many more ms, random per packet; they still leave in order (testing)
	coop_inCutscene	= Cvar_Get( "coop_inCutscene", "0", CVAR_ROM );	// the host's game: a cutscene runs (frames are flagged, commands stamped)
	coop_cutsceneDelay	= Cvar_Get( "coop_cutsceneDelay", "100", CVAR_ARCHIVE );	// guest: real ms its cutscene runs behind the host's (0: no buffer)
	coop_onlink		= Cvar_Get( "coop_onlink", "", 0 );	// console commands run once after each link up (testing)
	coop_role		= Cvar_Get( "coop_role", "0", CVAR_ROM );
	Cmd_AddCommand( "coop_host", Coop_Host_f );
	Cmd_AddCommand( "coop_connect", Coop_Connect_f );
	Cmd_AddCommand( "coop_disconnect", Coop_Disconnect_f );
	Cmd_AddCommand( "coop_status", Coop_Status_f );
	Cmd_AddCommand( "coop_find", Coop_Find_f );
	Cmd_AddCommand( "coop_say", Coop_Say_f );
	Cmd_AddCommand( "coop_sendtest", Coop_SendTest_f );
	Cmd_AddCommand( "coop_reloadmap", Coop_ReloadMap_f );
	Coop_ReportInit();
	Coop_SessionInit();
	CoopSnapshot_Init();
	Coop_Reset( COOP_ROLE_NONE, COOP_LINK_IDLE );
}

void Coop_Shutdown( void ) {
	if ( coop.state == COOP_LINK_ACTIVE ) {
		Coop_CloseLink( "quit", qtrue );
	}
	NET_IP_Close();
}

// SV_Shutdown, before the game goes: the host's game stops (end of the game, the menu, an ERR_DROP). The guest's world
// runs on the host's snapshots, so it is told as on a quit and leaves too (coop_leave.h). The host keeps listening.
void Coop_ServerShutdown( const char *finalmsg ) {
	if ( coop.role != COOP_ROLE_HOST || coop.state != COOP_LINK_ACTIVE ) {
		return;		// the guest's own shutdown, or no partner
	}
	const char *reason = CoopLeave_Reason( finalmsg, Coop_SessionCreditsSeen() );
	if ( reason ) {
		Coop_CloseLink( reason, qtrue );
	}
}
