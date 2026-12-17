// Bug reports and the progress record (docs/superpowers/specs/2026-12-10-bug-report-design.md).
// "coop_report" (F8, the Esc menu) keeps the picture, the state and the log of that moment and opens the window;
// "coop_report_send" (its Send) writes them to bugreports/<id>/ and the guest's go to the host over the link too.
#include "coop_local.h"
#include "coop_bug.h"
#include "coop_feed.h"

#include "../client/client.h"
#include <deque>
#include <set>
#include <string>
#include <time.h>

extern qboolean SG_GameAllowedToSaveHere( qboolean inCamera );
extern void UI_SetActiveMenu( const char *menuname, const char *menuID );
extern byte *SCR_GetScreenshot( qboolean *qValid );
extern void _UI_MouseEvent( int dx, int dy );
#ifndef JK2_MODE
void SCR_PrecacheScreenshot();		// cl_scrn.cpp (client.h declares it for JK2 only)
bool CoopReport_JAMenu( void );		// coop_report_ja.cpp: the window's menu, loaded when it is not there
#endif

#define COOP_BUG_SEND_MS		50
#define COOP_BUG_FREE_SLOTS		96			// the game's own commands go first
#define COOP_BUG_PENDING		3			// every packet repeats what is not confirmed yet: a few parts at a time
#define COOP_BUG_OUTBOX			4
#define COOP_BUG_TAKEN			50			// host: a partner's reports in one run of the game
#define COOP_BUG_SENT			"sent.txt"	// in a report's folder on the guest: the host has it

struct coopBugReport_t {
	std::string	id;
	std::string	parts[COOP_BUG_PARTS];
};
static const char *const	coopBugFiles[COOP_BUG_PARTS] = { "shot.jpg", "track.jsonl", "log.txt", "report.json" };
static const char *const	coopBugKinds[] = { "other", "stuck", "mover", "npc", "player", "differ", "other" };

static cvar_t			*coop_track;
static coopTail_t		coopTrackTail, coopLogTail;
static fileHandle_t		coopTrackFile;
static coopBugReport_t	coopBug;			// what coop_report kept, until it is sent
static char				coopBugMap[MAX_QPATH], coopBugTime[20];
static std::deque<coopBugReport_t>	coopOutbox;		// guest: to the host
static int				coopTxPart, coopTxOff, coopTxNext, coopTxLastSeq;
static std::set<std::string>	coopSentIds;	// guest: the host has them
static std::set<std::string>	coopTakenIds;	// host: whose parts it took
static bool				coopOutboxLooked;	// guest: the reports on the disk were looked through, on this link
static coopBugRx_t		coopRx;

// Tracking on the guest (issue #14): its console log and progress record also go to the host, which stores them as
// progress/<session>-guest-<id>.log / .jsonl next to its own. Only while the guest's own coop_track is on; low
// priority (after the bug reports, a few packets at a time) and bounded: the oldest lines go when the buffer is full.
#define COOP_FEED_CAP			262144		// bytes of each stream waiting for the host
#define COOP_FEED_SEND_MS		100
#define COOP_FEED_PENDING		2
#define COOP_FEED_CHUNK			COOP_BUG_CHUNK
#define COOP_FEED_HOST_MAX		( 64 * 1024 * 1024 )	// host: what one stream may grow to
static coopFeed_t		coopFeed[2];		// 0 console log, 1 progress record
static long long		coopFeedEnd[2];		// the end of the last chunk of each, with the sequence that carries it
static int				coopFeedSeq[2];
static bool				coopFeedLineStart = true;
static char				coopFeedId[20];		// this run of the guest: names the host's files
static int				coopFeedTurn;
static int				coopFeedNext;
static coopFeedRx_t		coopFeedRx[2];		// host
static char				coopFeedRxId[2][41];
static fileHandle_t		coopFeedFile[2];
static int				coopFeedMark[2];
static char				coopTrackSession[20];	// host: the start of this run's records (both machines' files carry it)
static const char *const	coopFeedKind[2] = { "log", "jsonl" };

static void Coop_Stamp( char *out, int size, const char *format ) {
	const time_t now = time( NULL );
	strftime( out, size, format, localtime( &now ) );
}

static void Coop_ReportTell( const char *text ) {
	Com_Printf( "COOP: %s\n", text );
	if ( Coop_LocalMapReady() ) {
		SV_SendServerCommand( NULL, "cp \"%s\"", text );
	}
}

static const char *Coop_TrackSession( void ) {
	if ( !coopTrackSession[0] ) {
		Coop_Stamp( coopTrackSession, sizeof( coopTrackSession ), "%Y%m%d-%H%M%S" );
	}
	return coopTrackSession;
}

static void Coop_FeedAdd( int kind, const char *text ) {
	if ( coop.role != COOP_ROLE_GUEST || !coop_track || !coop_track->integer ) {
		return;
	}
	CoopFeed_Add( &coopFeed[kind], text, COOP_FEED_CAP );
}

// Com_Printf: everything the console shows
void Coop_LogLine( const char *text ) {
	CoopTail_Add( &coopLogTail, text );
	if ( coop.role == COOP_ROLE_GUEST && coop_track && coop_track->integer ) {
		char clock[12];
		Coop_Stamp( clock, sizeof( clock ), "%H:%M:%S" );		// the guest's own clock, to line the logs up
		std::string stamped;
		CoopFeed_StampLines( clock, text, &coopFeedLineStart, &stamped );
		Coop_FeedAdd( 0, stamped.c_str() );
	}
}

// game import: one line about the players, a JSON object without its opening brace. now: for a report, with tracking off too
void Coop_Track( const char *line, int now ) {
	const bool tracking = coop_track && coop_track->integer;
	if ( !tracking && !now ) {
		return;
	}
	char at[20];
	Coop_Stamp( at, sizeof( at ), "%Y-%m-%d %H:%M:%S" );
	const std::string text = std::string( "{\"at\":\"" ) + at + "\"," + line + "\n";
	CoopTail_Add( &coopTrackTail, text.c_str() );
	if ( !tracking ) {
		return;
	}
	Coop_FeedAdd( 1, text.c_str() );
	if ( !coopTrackFile ) {
		static qboolean tried;
		if ( tried ) {
			return;
		}
		tried = qtrue;
		coopTrackFile = FS_FOpenFileWrite( va( "progress/%s.jsonl", Coop_TrackSession() ) );
		if ( !coopTrackFile ) {
			Com_Printf( "COOP: the progress cannot be written to the disk\n" );
			return;
		}
		FS_ForceFlush( coopTrackFile );
	}
	FS_Write( text.c_str(), (int)text.size(), coopTrackFile );
}

// guest: the reports of an earlier time that never reached the host (it quit too soon, the link broke) go in the outbox
static void Coop_OutboxFromDisk( void ) {
	int count = 0;
	char **dirs = FS_ListFiles( "bugreports", "/", &count );
	for ( int i = 0; i < count && coopOutbox.size() < COOP_BUG_OUTBOX; i++ ) {
		const char *id = dirs[i];
		bool known = !CoopBug_GuestId( id ) || coopSentIds.count( id );
		for ( size_t k = 0; k < coopOutbox.size() && !known; k++ ) {
			known = coopOutbox[k].id == id;
		}
		if ( known || FS_ReadFile( va( "bugreports/%s/" COOP_BUG_SENT, id ), NULL ) > 0 ) {
			continue;
		}
		coopBugReport_t report;
		report.id = id;
		for ( int part = 0; part < COOP_BUG_PARTS; part++ ) {
			void *data = NULL;
			const int size = FS_ReadFile( va( "bugreports/%s/%s", id, coopBugFiles[part] ), &data );
			if ( data ) {
				if ( size > 0 && size <= COOP_BUG_MAX_PART ) {
					report.parts[part].assign( (const char *)data, size );
				}
				FS_FreeFile( data );
			}
		}
		if ( !report.parts[COOP_BUG_PARTS - 1].empty() ) {
			coopOutbox.push_back( report );
		}
	}
	if ( dirs ) {
		FS_FreeFileList( dirs );
	}
}

static bool Coop_WriteReportFile( const char *id, int part, const void *data, int size ) {
	fileHandle_t f = FS_FOpenFileWrite( va( "bugreports/%s/%s", id, coopBugFiles[part] ) );
	if ( !f ) {
		return false;
	}
	const int wrote = FS_Write( data, size, f );
	FS_FCloseFile( f );
	return wrote == size;
}

static std::string Coop_Picture( void ) {
	SCR_PrecacheScreenshot();		// behind a menu: nothing, the Esc menu took one when it opened
	qboolean valid = qfalse;
	const byte *raw = SCR_GetScreenshot( &valid );
	if ( !valid || !raw ) {
		return std::string();
	}
	const int size = SG_SCR_WIDTH * SG_SCR_HEIGHT * 3;
	byte *rgb = (byte *)Z_Malloc( size, TAG_TEMP_WORKSPACE, qfalse );
	byte *jpg = (byte *)Z_Malloc( size, TAG_TEMP_WORKSPACE, qfalse );
	for ( int y = 0; y < SG_SCR_HEIGHT; y++ ) {		// the menus' picture is bottom up, as GL reads it
		const byte *in = raw + y * SG_SCR_WIDTH * 4;
		byte *out = rgb + ( SG_SCR_HEIGHT - 1 - y ) * SG_SCR_WIDTH * 3;
		for ( int x = 0; x < SG_SCR_WIDTH; x++ ) {
			out[x * 3] = in[x * 4];
			out[x * 3 + 1] = in[x * 4 + 1];
			out[x * 3 + 2] = in[x * 4 + 2];
		}
	}
	const size_t len = re.SaveJPGToBuffer( jpg, size, 70, SG_SCR_WIDTH, SG_SCR_HEIGHT, rgb, 0, false );
	std::string out( (const char *)jpg, len <= COOP_BUG_MAX_PART ? len : 0 );
	Z_Free( jpg );
	Z_Free( rgb );
	return out;
}

static void Coop_ReportSend_f( void );

static void Coop_Report_f( void ) {
	if ( cls.state != CA_ACTIVE || !Coop_LocalMapRunning() ) {
		Com_Printf( "COOP: a bug can be reported only in a game\n" );
		return;
	}
	char id[COOP_BUG_ID];
	Coop_Stamp( id, sizeof( id ), coop.role == COOP_ROLE_GUEST ? "%Y%m%d-%H%M%S-guest" : "%Y%m%d-%H%M%S-host" );
	coopBug = coopBugReport_t();
	coopBug.id = id;
	Coop_Stamp( coopBugTime, sizeof( coopBugTime ), "%Y-%m-%d %H:%M:%S" );
	Q_strncpyz( coopBugMap, sv_mapname->string, sizeof( coopBugMap ) );
	coopBug.parts[0] = Coop_Picture();
	Cmd_ExecuteString( "coop_state" );		// the game: a Coop_Track line of right now
	coopBug.parts[1] = coopTrackTail.text;
	coopBug.parts[2] = coopLogTail.text;
	Cvar_Set( "ui_bugKind", "6" );
	Cvar_Set( "ui_bugText", "" );
	if ( !SG_GameAllowedToSaveHere( qtrue ) ) {		// no menus in a cutscene: what we have is the report
		Cvar_Set( "ui_bugText", "(F8 in a cutscene)" );
		Coop_ReportSend_f();
		return;
	}
#ifndef JK2_MODE
	if ( !CoopReport_JAMenu() ) {		// no window: what we have is the report
		Cvar_Set( "ui_bugText", "(no report window)" );
		Coop_ReportSend_f();
		return;
	}
#endif
	UI_SetActiveMenu( "ingame", "coopReportMenu" );
}

static void Coop_ReportSend_f( void ) {
	if ( coopBug.id.empty() ) {
		return;
	}
	int kind = Cvar_VariableIntegerValue( "ui_bugKind" );
	if ( kind < 1 || kind > 6 ) {
		kind = 6;
	}
	char text[1024], name[256], map[256];
	CoopBug_Json( Cvar_VariableString( "ui_bugText" ), text, sizeof( text ) );
	CoopBug_Json( Cvar_VariableString( "coop_name" ), name, sizeof( name ) );
	CoopBug_Json( coopBugMap, map, sizeof( map ) );
	const char *role = coop.role == COOP_ROLE_GUEST ? "guest" : coop.role == COOP_ROLE_HOST ? "host" : "solo";
	char json[2048];
	Com_sprintf( json, sizeof( json ),
		"{\"id\":\"%s\",\"at\":\"%s\",\"kind\":\"%s\",\"text\":\"%s\",\"map\":\"%s\",\"who\":\"%s\",\"role\":\"%s\",\"tracking\":%d}\n",
		coopBug.id.c_str(), coopBugTime, coopBugKinds[kind], text, map, name, role, coop_track->integer ? 1 : 0 );
	coopBug.parts[3] = json;
	bool ok = true;
	for ( int i = 0; i < COOP_BUG_PARTS; i++ ) {		// report.json last: with it the report is whole
		if ( !coopBug.parts[i].empty() ) {
			ok = Coop_WriteReportFile( coopBug.id.c_str(), i, coopBug.parts[i].data(), (int)coopBug.parts[i].size() ) && ok;
		}
	}
	const bool send = coop.role == COOP_ROLE_GUEST && coopOutbox.size() < COOP_BUG_OUTBOX;
	if ( send ) {
		coopOutbox.push_back( coopBug );
	}
	coopBug = coopBugReport_t();
	Coop_ReportTell( ok || send ? "Bug report saved" : "The bug report could not be saved" );
}

static void Coop_ReportCancel_f( void ) {
	coopBug = coopBugReport_t();
}

// console, testing the menus without a person: coop_press <key number> [x y] - the mouse goes to x y (640x480), the key
// is pressed; coop_type <text> (\q types a double quote)
static void Coop_Press_f( void ) {
	if ( Cmd_Argc() >= 4 ) {
		_UI_MouseEvent( -2000, -2000 );
		_UI_MouseEvent( atoi( Cmd_Argv( 2 ) ), atoi( Cmd_Argv( 3 ) ) );
	}
	const int key = atoi( Cmd_Argv( 1 ) );
	if ( key > 0 && key < MAX_KEYS ) {
		CL_KeyEvent( key, qtrue, Sys_Milliseconds() );
		CL_KeyEvent( key, qfalse, Sys_Milliseconds() );
	}
}

static void Coop_Type_f( void ) {
	const std::string text = Cmd_Args();
	for ( size_t i = 0; i < text.size(); i++ ) {
		if ( text[i] == '\\' && i + 1 < text.size() && text[i + 1] == 'q' ) {
			CL_CharEvent( '"' );	// \q: a double quote, which the console's tokenizer cannot pass
			i++;
			continue;
		}
		CL_CharEvent( (unsigned char)text[i] );
	}
}

// a co-op key on a key nothing else uses, unless the command already has a key (the player's own choice). Our
// binds are in the player's config from then on: default.cfg would not do, a saved config starts with unbindall.
static void Coop_BindDefault( const char *key, const char *command ) {
	for ( int i = 0; i < MAX_KEYS; i++ ) {
		const char *b = Key_GetBinding( i );
		if ( b && !Q_stricmp( b, command ) ) {
			return;
		}
	}
	char name[32];
	Q_strncpyz( name, key, sizeof( name ) );
	const int k = Key_StringToKeynum( name );		// as the bind command reads it
	if ( k < 0 ) {
		return;
	}
	const char *b = Key_GetBinding( k );
	if ( !b || !b[0] ) {
		Key_SetBinding( k, command );
		Com_Printf( "COOP: bound %s to %s\n", key, command );
	}
}

static void Coop_BindReportKey( void ) {
	static qboolean done;
	if ( done || cls.state != CA_ACTIVE ) {
		return;
	}
	done = qtrue;
	Coop_BindDefault( "F8", "coop_report" );
#ifdef JK2_MODE		// JA has no partner line, jump to the partner or navigation view
	Coop_BindDefault( "h", "coop_findpartner" );		// free in JK2's default.cfg (as are i j k n o t u y)
	Coop_BindDefault( "j", "coop_topartner" );
	Coop_BindDefault( "n", "coop_navview" );			// the navigation mesh view
#endif
}

// guest, every frame while linked and no bug report is on its way: the next chunk of each stream
static void Coop_FeedFrame( void ) {
	if ( !coop_track || !coop_track->integer ) {
		CoopFeed_Clear( &coopFeed[0] );		// tracking off: nothing is kept or sent
		CoopFeed_Clear( &coopFeed[1] );
		coopFeedSeq[0] = coopFeedSeq[1] = 0;
		return;
	}
	if ( !coopFeedId[0] ) {
		Coop_Stamp( coopFeedId, sizeof( coopFeedId ), "%Y%m%d-%H%M%S" );
	}
	for ( int k = 0; k < 2; k++ ) {
		if ( coopFeedSeq[k] && coop.rel.outAcknowledged >= coopFeedSeq[k] ) {
			CoopFeed_Ack( &coopFeed[k], coopFeedEnd[k] );		// the host has it all up to here
			coopFeedSeq[k] = 0;
		}
	}
	const int now = Sys_Milliseconds();
	if ( now < coopFeedNext || coop.localLoading || coop.peerLoading || Coop_ReliableFree() <= COOP_BUG_FREE_SLOTS
		|| CoopRel_PendingCount( &coop.rel ) >= COOP_FEED_PENDING ) {
		return;
	}
	for ( int i = 0; i < 2; i++ ) {
		const int k = ( coopFeedTurn + i ) & 1;		// the two streams take turns
		long long offset;
		std::string chunk;
		if ( !CoopFeed_Take( &coopFeed[k], COOP_FEED_CHUNK, &offset, &chunk ) ) {
			continue;
		}
		char hex[COOP_FEED_CHUNK * 2 + 1];
		CoopBug_Hex( (const unsigned char *)chunk.data(), (int)chunk.size(), hex );
		if ( Coop_AddReliable( va( "trkpart %c %s %d %s", k ? 'j' : 'l', coopFeedId, (int)offset, hex ) ) ) {
			coopFeedEnd[k] = offset + (long long)chunk.size();
			coopFeedSeq[k] = coop.rel.outSequence;
			coopFeedNext = now + COOP_FEED_SEND_MS;
			coopFeedTurn = k ^ 1;
		} else {
			coopFeed[k].sent = offset;				// no room: it goes again
		}
		return;
	}
}

static int Coop_Unhex( char c ) {
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

// host: the guest's "trkpart <l|j> <id> <offset> <hex>": its tracking, appended to progress/<session>-guest-<id>.<log|jsonl>
void Coop_FeedPart( void ) {
	if ( coop.role != COOP_ROLE_HOST || !CoopFeed_SafeName( Cmd_Argv( 2 ) ) ) {
		return;
	}
	const int k = Cmd_Argv( 1 )[0] == 'j' ? 1 : Cmd_Argv( 1 )[0] == 'l' ? 0 : -1;
	const char *hex = Cmd_Argv( 4 );
	const int hexLen = (int)strlen( hex );
	if ( k < 0 || ( hexLen & 1 ) || hexLen > COOP_FEED_CHUNK * 2 ) {
		return;
	}
	if ( Q_stricmp( coopFeedRxId[k], Cmd_Argv( 2 ) ) ) {		// another run of the guest: a new file
		if ( coopFeedFile[k] ) {
			FS_FCloseFile( coopFeedFile[k] );
			coopFeedFile[k] = 0;
		}
		Q_strncpyz( coopFeedRxId[k], Cmd_Argv( 2 ), sizeof( coopFeedRxId[k] ) );
		coopFeedRx[k] = coopFeedRx_t();
		coopFeedMark[k] = 0;
	}
	unsigned char data[COOP_FEED_CHUNK];
	const int len = hexLen / 2;
	for ( int i = 0; i < len; i++ ) {
		const int hi = Coop_Unhex( hex[i * 2] ), lo = Coop_Unhex( hex[i * 2 + 1] );
		if ( hi < 0 || lo < 0 ) {
			return;
		}
		data[i] = (unsigned char)( hi * 16 + lo );
	}
	int skip;
	long long gap;
	if ( !CoopFeedRx_Accept( &coopFeedRx[k], atoll( Cmd_Argv( 3 ) ), len, &skip, &gap ) ) {
		return;		// the guest sent it again after the link broke: stored already
	}
	if ( coopFeedRx[k].have > COOP_FEED_HOST_MAX ) {
		return;
	}
	if ( !coopFeedFile[k] ) {
		coopFeedFile[k] = FS_FOpenFileWrite( va( "progress/%s-guest-%s.%s", Coop_TrackSession(), coopFeedRxId[k], coopFeedKind[k] ) );
		if ( !coopFeedFile[k] ) {
			Com_Printf( "COOP: the guest's tracking cannot be written to the disk\n" );
			return;
		}
		FS_ForceFlush( coopFeedFile[k] );
		Com_Printf( "COOP: the guest's tracking (%s) is written to progress/%s-guest-%s.%s\n", coopFeedKind[k], Coop_TrackSession(),
			coopFeedRxId[k], coopFeedKind[k] );
	}
	char note[160];
	note[0] = 0;
	const int now = Sys_Milliseconds();
	if ( gap > 0 ) {		// the guest's buffer was full: lines before this one never came
		if ( k == 0 ) {
			Com_sprintf( note, sizeof( note ), "# %lld bytes of the guest's log were dropped (its buffer was full)\n", gap );
		} else {
			Com_sprintf( note, sizeof( note ), "{\"gap\":%lld}\n", gap );
		}
	} else if ( k == 0 && ( !coopFeedMark[k] || now - coopFeedMark[k] >= 5000 ) ) {
		char at[24];		// the host's clock beside the guest's per-line ones
		Coop_Stamp( at, sizeof( at ), "%Y-%m-%d %H:%M:%S" );
		Com_sprintf( note, sizeof( note ), "# host time %s\n", at );
	}
	if ( k == 0 && note[0] ) {
		coopFeedMark[k] = now;
	}
	if ( note[0] ) {
		FS_Write( note, (int)strlen( note ), coopFeedFile[k] );
	}
	FS_Write( data + skip, len - skip, coopFeedFile[k] );
}

void Coop_ReportFrame( void ) {		// every frame, linked or not
	Coop_BindReportKey();
	if ( coop.state != COOP_LINK_ACTIVE || coop.role != COOP_ROLE_GUEST ) {
		coopTxPart = coopTxOff = coopTxLastSeq = 0;		// what was on its way is lost: the whole report again
		coopOutboxLooked = false;
		CoopFeed_Rewind( &coopFeed[0] );		// the tracking that was not confirmed goes again on the next link
		CoopFeed_Rewind( &coopFeed[1] );
		coopFeedSeq[0] = coopFeedSeq[1] = 0;
		if ( coop.role != COOP_ROLE_GUEST || coop_track->integer == 0 ) {
			CoopFeed_Clear( &coopFeed[0] );
			CoopFeed_Clear( &coopFeed[1] );
		}
		return;
	}
	if ( !coopOutboxLooked && coopOutbox.empty() && !coop.localLoading && !coop.peerLoading && cls.state == CA_ACTIVE ) {
		coopOutboxLooked = true;
		Coop_OutboxFromDisk();
	}
	if ( coopOutbox.empty() ) {
		Coop_FeedFrame();
		return;
	}
	const coopBugReport_t &report = coopOutbox.front();
	if ( coopTxPart >= COOP_BUG_PARTS ) {
		if ( coop.rel.outAcknowledged >= coopTxLastSeq ) {
			Com_Printf( "COOP: bug report %s is with the host\n", report.id.c_str() );
			coopSentIds.insert( report.id );
			const fileHandle_t f = FS_FOpenFileWrite( va( "bugreports/%s/" COOP_BUG_SENT, report.id.c_str() ) );
			if ( f ) {
				FS_Write( "sent\n", 5, f );
				FS_FCloseFile( f );
			}
			Coop_ReportTell( "Your bug report is with the host" );
			coopOutbox.pop_front();
			coopOutboxLooked = false;		// one more that had no room in the outbox
			coopTxPart = coopTxOff = coopTxLastSeq = 0;
		}
		return;
	}
	const int now = Sys_Milliseconds();
	if ( now < coopTxNext || coop.localLoading || coop.peerLoading || Coop_ReliableFree() <= COOP_BUG_FREE_SLOTS
		|| CoopRel_PendingCount( &coop.rel ) >= COOP_BUG_PENDING ) {
		return;
	}
	const std::string &data = report.parts[coopTxPart];
	if ( coopTxOff >= (int)data.size() ) {
		coopTxPart++;
		coopTxOff = 0;
		return;
	}
	coopTxNext = now + COOP_BUG_SEND_MS;
	int len = (int)data.size() - coopTxOff;
	if ( len > COOP_BUG_CHUNK ) {
		len = COOP_BUG_CHUNK;
	}
	char hex[COOP_BUG_CHUNK * 2 + 1];
	CoopBug_Hex( (const unsigned char *)data.data() + coopTxOff, len, hex );
	if ( Coop_AddReliable( va( "bugpart %s %d %d %d %s", report.id.c_str(), coopTxPart, (int)data.size(), coopTxOff, hex ) ) ) {
		coopTxOff += len;
		coopTxLastSeq = coop.rel.outSequence;
	}
}

// the guest's "bugpart <id> <part> <size> <offset> <hex>"
void Coop_ReportPart( void ) {
	if ( coop.role != COOP_ROLE_HOST || !CoopBug_GuestId( Cmd_Argv( 1 ) ) ) {
		return;
	}
	if ( !coopTakenIds.count( Cmd_Argv( 1 ) ) ) {
		if ( coopTakenIds.size() >= COOP_BUG_TAKEN ) {
			return;
		}
		coopTakenIds.insert( Cmd_Argv( 1 ) );
	}
	if ( CoopBugRx_Part( &coopRx, Cmd_Argv( 1 ), atoi( Cmd_Argv( 2 ) ), atoi( Cmd_Argv( 3 ) ),
		atoi( Cmd_Argv( 4 ) ), Cmd_Argv( 5 ) ) != 2 ) {
		return;
	}
	if ( !Coop_WriteReportFile( coopRx.id, coopRx.part, coopRx.data, coopRx.size ) ) {
		Com_Printf( "COOP: the partner's bug report cannot be written\n" );
	} else if ( coopRx.part == COOP_BUG_PARTS - 1 ) {
		Coop_ReportTell( "Your partner reported a bug" );
	}
}

void Coop_ReportInit( void ) {
	coop_track = Cvar_Get( "coop_track", "0", CVAR_ARCHIVE );	// the menu's "Track game progress"
	Cvar_Get( "ui_bugKind", "6", 0 );
	Cvar_Get( "ui_bugText", "", 0 );
	Cmd_AddCommand( "coop_press", Coop_Press_f );
	Cmd_AddCommand( "coop_type", Coop_Type_f );
	Cmd_AddCommand( "coop_report", Coop_Report_f );
	Cmd_AddCommand( "coop_report_send", Coop_ReportSend_f );
	Cmd_AddCommand( "coop_report_cancel", Coop_ReportCancel_f );
}

