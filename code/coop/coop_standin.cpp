#include "coop_standin.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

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

// ICARUS block ids (codeJK2/icarus/interpreter.h: ID_AFFECT = NUM_USER_TOKENS, then the list in order)
enum {
	IBI_AFFECT = 19, IBI_BLOCK_END = 25, IBI_SET = 26, IBI_LOOP = 27, IBI_LOOPEND = 28, IBI_IF = 38, IBI_ELSE = 39,
	IBI_TASK = 41
};
#define IBI_MAX_DEPTH	64

static int CoopStandIn_ReadInt( const unsigned char *p ) {
	return (int)( (unsigned)p[0] | ( (unsigned)p[1] << 8 ) | ( (unsigned)p[2] << 16 ) | ( (unsigned)p[3] << 24 ) );
}

// a member's data as a string: NUL-terminated inside its size, else NULL (a float, a vector, a marker)
static const char *CoopStandIn_MemberString( const unsigned char *data, int size ) {
	return ( size > 0 && memchr( data, 0, (size_t)size ) ) ? (const char *)data : NULL;
}

static int CoopStandIn_SameName( const char *a, const char *b ) {
	for ( ; *a && *b; a++, b++ ) {
		if ( tolower( (unsigned char)*a ) != tolower( (unsigned char)*b ) ) {
			return 0;
		}
	}
	return !*a && !*b;
}

int CoopStandIn_ScriptLeavesCompanion( const unsigned char *ibi, int len, const char *name ) {
	if ( !ibi || !name || !name[0] || len < 8 || memcmp( ibi, "IBI", 4 ) ) {
		return 0;
	}
	int affects[IBI_MAX_DEPTH];		// per open block: 1 when it is an affect on the companion
	int depth = 0, inAffect = 0;
	for ( int pos = 8; pos + 9 <= len; ) {
		const int id = CoopStandIn_ReadInt( ibi + pos ), count = CoopStandIn_ReadInt( ibi + pos + 4 );
		pos += 9;		// id, member count, flags byte
		const char *first = NULL, *second = NULL;
		for ( int m = 0; m < count; m++ ) {
			if ( pos + 8 > len ) {
				return 0;
			}
			const int size = CoopStandIn_ReadInt( ibi + pos + 4 );
			pos += 8;
			if ( size < 0 || size > len - pos ) {
				return 0;		// truncated or not an IBI
			}
			if ( m == 0 ) {
				first = CoopStandIn_MemberString( ibi + pos, size );
			} else if ( m == 1 ) {
				second = CoopStandIn_MemberString( ibi + pos, size );
			}
			pos += size;
		}
		if ( id == IBI_BLOCK_END || id == IBI_LOOPEND ) {
			if ( depth > 0 ) {
				inAffect -= affects[--depth];
			}
		} else if ( id == IBI_AFFECT || id == IBI_LOOP || id == IBI_IF || id == IBI_ELSE || id == IBI_TASK ) {
			if ( depth == IBI_MAX_DEPTH ) {
				return 0;
			}
			affects[depth] = ( id == IBI_AFFECT && first && CoopStandIn_SameName( first, name ) ) ? 1 : 0;
			inAffect += affects[depth++];
		} else if ( id == IBI_SET && inAffect > 0 && first && second && CoopStandIn_SameName( first, "SET_LEADER" )
			&& ( CoopStandIn_SameName( second, "NULL" ) || CoopStandIn_SameName( second, "NONE" ) ) ) {
			return 1;
		}
	}
	return 0;
}

int CoopStandIn_Player2SetsOff( int hidden, int leavesCompanion ) {
	return !( hidden && leavesCompanion );
}

int CoopStandIn_WaitHint( int hidden, int followsPlayer, int followsNobody, int placedAway ) {
	if ( !hidden || followsPlayer ) {
		return COOP_STANDIN_HINT_NONE;
	}
	if ( followsNobody ) {
		return COOP_STANDIN_HINT_LEFT;
	}
	return placedAway ? COOP_STANDIN_HINT_AWAY : COOP_STANDIN_HINT_NONE;
}

const char *CoopStandIn_Compass( float dx, float dy ) {
	static const char *const names[8] = { "vychode", "severovychode", "severu", "severozapade", "zapade", "jihozapade",
		"jihu", "jihovychode" };
	if ( dx == 0.0f && dy == 0.0f ) {
		return names[2];
	}
	double deg = atan2( (double)dy, (double)dx ) * 180.0 / 3.14159265358979323846;	// 0: east, 90: north
	if ( deg < 0 ) {
		deg += 360.0;
	}
	return names[(int)( ( deg + 22.5 ) / 45.0 ) % 8];
}
