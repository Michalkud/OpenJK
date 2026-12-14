// coop: the guest's tracking records go to the host (coop_feed.h)
#include "coop_feed.h"

#include <cstring>

void CoopFeed_Add( coopFeed_t *f, const char *text, size_t cap ) {
	if ( !text || !text[0] ) {
		return;
	}
	f->buf += text;
	if ( f->buf.size() <= cap ) {
		return;
	}
	// cut down to three quarters, to a line start, so a full buffer is not cut for every line
	size_t cut = f->buf.size() - cap + cap / 4;
	if ( cut > f->buf.size() ) {
		cut = f->buf.size();
	}
	const size_t nl = f->buf.find( '\n', cut > 0 ? cut - 1 : 0 );
	cut = nl == std::string::npos ? f->buf.size() : nl + 1;
	f->buf.erase( 0, cut );
	f->base += (long long)cut;
	f->dropped += (long long)cut;
	if ( f->sent < f->base ) {
		f->sent = f->base;
	}
}

int CoopFeed_Take( coopFeed_t *f, int maxChunk, long long *offset, std::string *chunk ) {
	const long long end = f->base + (long long)f->buf.size();
	if ( f->sent >= end || maxChunk <= 0 ) {
		return 0;
	}
	long long len = end - f->sent;
	if ( len > maxChunk ) {
		len = maxChunk;
	}
	*offset = f->sent;
	chunk->assign( f->buf, (size_t)( f->sent - f->base ), (size_t)len );
	f->sent += len;
	return (int)len;
}

void CoopFeed_Ack( coopFeed_t *f, long long upTo ) {
	if ( upTo > f->sent ) {
		upTo = f->sent;		// never more than was handed out
	}
	if ( upTo <= f->base ) {
		return;
	}
	f->buf.erase( 0, (size_t)( upTo - f->base ) );
	f->base = upTo;
}

void CoopFeed_Rewind( coopFeed_t *f ) {
	f->sent = f->base;
}

void CoopFeed_Clear( coopFeed_t *f ) {
	f->base += (long long)f->buf.size();
	f->sent = f->base;
	f->buf.clear();
}

int CoopFeedRx_Accept( coopFeedRx_t *rx, long long off, int len, int *skip, long long *gap ) {
	*skip = 0;
	*gap = 0;
	if ( len <= 0 || off < 0 || off + len <= rx->have ) {
		return 0;
	}
	if ( off > rx->have ) {
		*gap = off - rx->have;
	} else {
		*skip = (int)( rx->have - off );
	}
	rx->have = off + len;
	return 1;
}

bool CoopFeed_SafeName( const char *s ) {
	if ( !s || !s[0] || strlen( s ) > 40 ) {
		return false;
	}
	for ( ; *s; s++ ) {
		const char c = *s;
		if ( !( ( c >= '0' && c <= '9' ) || ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || c == '-' ) ) {
			return false;
		}
	}
	return true;
}

void CoopFeed_StampLines( const char *clock, const char *text, bool *atLineStart, std::string *out ) {
	for ( ; *text; text++ ) {
		if ( *atLineStart ) {
			*out += '[';
			*out += clock;
			*out += "] ";
			*atLineStart = false;
		}
		*out += *text;
		if ( *text == '\n' ) {
			*atLineStart = true;
		}
	}
}
