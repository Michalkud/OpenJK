#include "coop_version.h"

#include <string.h>

int CoopVersion_Parse( const char *arg ) {
	if ( !arg || !*arg ) {
		return 0;
	}
	long value = 0;
	for ( const char *p = arg; *p; p++ ) {
		if ( *p < '0' || *p > '9' ) {
			return 0;	// e.g. an October build's id string ("Oct 13 2026 ...") in this slot
		}
		value = value * 10 + ( *p - '0' );
		if ( value > 1000000 ) {
			return 0;
		}
	}
	return (int)value;
}

const char *CoopVersion_Refusal( int hostVersion, int guestVersion ) {
	if ( hostVersion == guestVersion ) {
		return NULL;
	}
	// "host" is the guest in Czech, "hostitel" the host
	return guestVersion < hostVersion
		? "Hra hosta je starsi nez hra hostitele - aktualizujte obe hry"
		: "Hra hostitele je starsi nez hra hosta - aktualizujte obe hry";
}

void CoopVersion_SafeArg( const char *in, char *out, int outSize ) {
	if ( outSize <= 0 ) {
		return;
	}
	int n = 0;
	for ( const char *p = in ? in : ""; *p && n < outSize - 1; p++ ) {
		const unsigned char ch = (unsigned char)*p;
		out[n++] = ch == '"' ? '\'' : ( ch < ' ' || ch == 127 ) ? ' ' : (char)ch;
	}
	out[n] = 0;
}

void CoopVersion_ScreenText( const char *reason, char *out, int outSize ) {
	if ( outSize <= 0 ) {
		return;
	}
	int n = 0;
	for ( const char *p = reason; *p && n < outSize - 1; ) {
		if ( !strncmp( p, " - ", 3 ) ) {
			out[n++] = '\n';
			p += 3;
		} else {
			out[n++] = *p++;
		}
	}
	out[n] = 0;
}
