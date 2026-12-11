#include "coop_standin.h"

#include <ctype.h>

int CoopStandIn_IsCompanion( const char *scriptTargetname, const char *p2Name ) {
	if ( !scriptTargetname || !p2Name || !p2Name[0] ) {
		return 0;
	}
	for ( ; *scriptTargetname && *p2Name; scriptTargetname++, p2Name++ ) {
		if ( tolower( (unsigned char)*scriptTargetname ) != tolower( (unsigned char)*p2Name ) ) {
			return 0;
		}
	}
	return !*scriptTargetname && !*p2Name;		// the whole name: cinematic37_luke, janx are not the companion
}

int CoopStandIn_CameraOffToRole( int haveStandIn, const char *scriptTargetname, const char *p2Name ) {
	return haveStandIn && CoopStandIn_IsCompanion( scriptTargetname, p2Name );
}

int CoopStandIn_OwnTriggerFires( int hidden, int scripted, int followsPlayer ) {
	return !hidden || scripted || followsPlayer;
}

int CoopStandIn_PlayerFiresForIt( int hidden, int followsPlayer ) {
	return hidden && followsPlayer;
}
