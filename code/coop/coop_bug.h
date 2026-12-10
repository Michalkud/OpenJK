#pragma once
// The bug reports' parts without the engine (tests/coop/test_bug.cpp); coop_report.cpp uses them.

#define COOP_BUG_PARTS			4			// shot.jpg, track.jsonl, log.txt, report.json
#define COOP_BUG_MAX_PART		262144		// bytes of one part
#define COOP_BUG_CHUNK			440			// bytes of a part in one reliable command, sent as hex
#define COOP_BUG_ID				41

// the newest text of a long stream, whole lines only
struct coopTail_t {
	char	text[32768];
	int		len;
};
void	CoopTail_Add( coopTail_t *t, const char *s );

bool	CoopBug_GuestId( const char *id );							// what a guest's report is called: YYYYMMDD-HHMMSS-guest
bool	CoopBug_SafeId( const char *id );							// a report's id names a folder: letters, digits, dashes
int		CoopBug_Json( const char *in, char *out, int size );		// the inside of a JSON string; returns its length
void	CoopBug_Hex( const unsigned char *in, int len, char *out );	// out: 2 * len + 1

// host: a part of a report that comes in pieces
struct coopBugRx_t {
	char			id[COOP_BUG_ID];
	int				part, size, got;
	unsigned char	data[COOP_BUG_MAX_PART];
};
int		CoopBugRx_Part( coopBugRx_t *rx, const char *id, int part, int size, int off, const char *hex );	// 0 refused, 1 taken, 2 the part is complete
