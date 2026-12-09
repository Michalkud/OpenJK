#include "coop_leave.h"

#include <string.h>

static int CoopLeave_StartsWith( const char *s, const char *prefix ) {
	return s && !strncmp( s, prefix, strlen( prefix ) );
}

const char *CoopLeave_Reason( const char *finalmsg, int creditsSeen ) {
	if ( CoopLeave_StartsWith( finalmsg, "Server quit" ) ) {
		return NULL;			// Com_Quit_f: Coop_Shutdown closes the link with "quit" right after
	}
	if ( creditsSeen ) {
		return "game finished";
	}
	if ( CoopLeave_StartsWith( finalmsg, "Server crashed" ) || CoopLeave_StartsWith( finalmsg, "Server fatal crashed" ) ) {
		return "host game stopped by an engine fault";
	}
	return "host left the game";
}
