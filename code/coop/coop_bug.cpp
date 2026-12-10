#include "coop_bug.h"

#include <stdio.h>
#include <string.h>

void CoopTail_Add( coopTail_t *t, const char *s ) {
	const int room = (int)sizeof( t->text ) - 1;
	int add = (int)strlen( s );
	if ( add > room ) {
		s += add - room;
		add = room;
	}
	if ( t->len + add > room ) {
		// an eighth more than needed goes, so a full buffer is not moved for every line
		int cut = t->len + add - room + room / 8;
		if ( cut > t->len ) {
			cut = t->len;
		}
		while ( cut < t->len && t->text[cut - 1] != '\n' ) {
			cut++;
		}
		memmove( t->text, t->text + cut, t->len - cut );
		t->len -= cut;
	}
	memcpy( t->text + t->len, s, add );
	t->len += add;
	t->text[t->len] = 0;
}

static bool CoopBug_Alnum( char c ) {
	return ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' );
}

bool CoopBug_SafeId( const char *id ) {
	int n = 0;
	for ( ; id[n]; n++ ) {
		if ( n >= COOP_BUG_ID - 1 || ( !CoopBug_Alnum( id[n] ) && id[n] != '-' ) ) {
			return false;
		}
	}
	return n > 0;
}

bool CoopBug_GuestId( const char *id ) {
	const char *shape = "00000000-000000-guest";
	int n = 0;
	for ( ; id[n] && shape[n]; n++ ) {
		if ( shape[n] == '0' ? ( id[n] < '0' || id[n] > '9' ) : id[n] != shape[n] ) {
			return false;
		}
	}
	return !id[n] && !shape[n];
}

int CoopBug_Json( const char *in, char *out, int size ) {
	int n = 0;
	for ( ; *in; in++ ) {
		const unsigned char c = (unsigned char)*in;
		if ( n + 7 > size ) {
			break;
		}
		if ( c == '"' || c == '\\' ) {
			out[n++] = '\\';
			out[n++] = (char)c;
		} else if ( c < 32 || c > 126 ) {
			n += snprintf( out + n, size - n, "\\u%04x", c );
		} else {
			out[n++] = (char)c;
		}
	}
	out[n] = 0;
	return n;
}

void CoopBug_Hex( const unsigned char *in, int len, char *out ) {
	static const char digits[] = "0123456789abcdef";
	for ( int i = 0; i < len; i++ ) {
		*out++ = digits[in[i] >> 4];
		*out++ = digits[in[i] & 15];
	}
	*out = 0;
}

static int CoopBug_Digit( char c ) {
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

int CoopBugRx_Part( coopBugRx_t *rx, const char *id, int part, int size, int off, const char *hex ) {
	const int len = (int)strlen( hex );
	if ( !CoopBug_SafeId( id ) || part < 0 || part >= COOP_BUG_PARTS || size <= 0 || size > COOP_BUG_MAX_PART
		|| len == 0 || ( len & 1 ) || off < 0 || off > size || len / 2 > size - off ) {
		return 0;
	}
	if ( off == 0 ) {		// a new part, or this one again: the link broke
		strcpy( rx->id, id );
		rx->part = part;
		rx->size = size;
		rx->got = 0;
	} else if ( strcmp( rx->id, id ) || rx->part != part || rx->size != size || rx->got != off ) {
		return 0;
	}
	for ( int i = 0; i < len; i += 2 ) {
		const int hi = CoopBug_Digit( hex[i] ), lo = CoopBug_Digit( hex[i + 1] );
		if ( hi < 0 || lo < 0 ) {
			return 0;
		}
		rx->data[off + i / 2] = (unsigned char)( hi << 4 | lo );
	}
	rx->got = off + len / 2;
	return rx->got == size ? 2 : 1;
}
