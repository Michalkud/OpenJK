// coop: traps that shut the way behind the players fire once both are past them (coop_seal.h)
#include "coop_seal.h"
#include "coop_door.h"

#include <cstring>

int CoopSeal_Shape( const float mins[3], const float maxs[3], int *axis ) {
	const float sx = maxs[0] - mins[0], sy = maxs[1] - mins[1], sz = maxs[2] - mins[2];
	const int a = sx <= sy ? 0 : 1;
	const float thin = a == 0 ? sx : sy, span = a == 0 ? sy : sx;
	if ( axis ) {
		*axis = a;
	}
	return thin <= COOP_SEAL_THIN && thin * 2.0f <= span && span >= COOP_SEAL_SPAN && sz >= COOP_SEAL_SPAN;
}

int CoopSeal_Near( const float trigMins[3], const float trigMaxs[3], const float mins[3], const float maxs[3] ) {
	return CoopDoor_BoxGap( trigMins, trigMaxs, mins, maxs ) <= COOP_SEAL_REACH;
}

int CoopSeal_Side( const float mins[3], const float maxs[3], int axis, const float p[3] ) {
	if ( p[axis] < mins[axis] - COOP_SEAL_CLEAR ) {
		return -1;
	}
	if ( p[axis] > maxs[axis] + COOP_SEAL_CLEAR ) {
		return 1;
	}
	return 0;
}

int CoopSeal_Forward( const float mins[3], const float maxs[3], int axis, const float firstAt[3],
	const float trigMins[3], const float trigMaxs[3] ) {
	const int side = CoopSeal_Side( mins, maxs, axis, firstAt );
	if ( side ) {
		return side;
	}
	float mid[3];
	for ( int i = 0; i < 3; i++ ) {
		mid[i] = ( trigMins[i] + trigMaxs[i] ) * 0.5f;
	}
	return CoopSeal_Side( mins, maxs, axis, mid );
}

coopSealVerdict_t CoopSeal_Decide( const coopSealInput_t *in ) {
	if ( in->override ) {
		return COOP_SEAL_FIRE_OVERRIDE;
	}
	if ( !in->partnerHere ) {
		return COOP_SEAL_FIRE_ALONE;
	}
	if ( in->cutscene ) {
		return COOP_SEAL_FIRE_CUTSCENE;
	}
	for ( int i = 0; i < in->numSeals; i++ ) {
		const coopSeal_t *s = &in->seals[i];
		const int p = CoopSeal_Side( s->mins, s->maxs, s->axis, in->partner );
		const int f = CoopSeal_Side( s->mins, s->maxs, s->axis, in->first );
		const int past = s->forward ? ( p == s->forward && f == s->forward ) : ( in->partnerTouched && p && f );
		if ( !past ) {
			return in->waitMs > 0 && in->heldMs >= in->waitMs ? COOP_SEAL_FIRE_TIMEOUT : COOP_SEAL_HOLD;
		}
	}
	return COOP_SEAL_FIRE_PAST;
}

int CoopSeal_Fires( coopSealVerdict_t v ) {
	return v != COOP_SEAL_HOLD;
}

const char *CoopSeal_Words( coopSealVerdict_t v ) {
	switch ( v ) {
	case COOP_SEAL_HOLD:			return "held: the partner is not past it yet";
	case COOP_SEAL_FIRE_PAST:		return "both players are past it";
	case COOP_SEAL_FIRE_ALONE:		return "the partner is dead or not in the level";
	case COOP_SEAL_FIRE_CUTSCENE:	return "a cutscene plays";
	case COOP_SEAL_FIRE_TIMEOUT:	return "waited coop_bothCrossWait";
	case COOP_SEAL_FIRE_OVERRIDE:	return "coop_crossnow";
	}
	return "?";
}

int CoopSeal_HintDue( int now, int lastHint ) {
	return lastHint < 0 || now - lastHint >= COOP_SEAL_HINT_MS;
}

// ---------------------------------------------------------------- compiled ICARUS scripts

static int CoopSeal_Int( const unsigned char *p ) {
	return (int)( (unsigned)p[0] | ( (unsigned)p[1] << 8 ) | ( (unsigned)p[2] << 16 ) | ( (unsigned)p[3] << 24 ) );
}

int CoopSeal_ScanScript( const unsigned char *data, int len, int *camera,
	void ( *fn )( void *ctx, int command, const char *name ), void *ctx ) {
	if ( camera ) {
		*camera = 0;
	}
	if ( !data || len < 8 || memcmp( data, "IBI\0", 4 ) ) {
		return 0;
	}
	int pos = 8;	// the id and a version float
	while ( pos < len ) {
		if ( len - pos < 9 ) {
			return 0;
		}
		const int id = CoopSeal_Int( data + pos ), count = CoopSeal_Int( data + pos + 4 );
		pos += 9;	// id, member count, a flags byte
		if ( count < 0 ) {
			return 0;
		}
		if ( id == COOP_SEAL_IBI_CAMERA && camera ) {
			*camera = 1;
		}
		for ( int m = 0; m < count; m++ ) {
			if ( len - pos < 8 ) {
				return 0;
			}
			const int size = CoopSeal_Int( data + pos + 4 );
			pos += 8;
			if ( size < 0 || size > len - pos ) {
				return 0;
			}
			const unsigned char *value = data + pos;
			pos += size;
			// the first value, when it is text (a get or a random leaves its markers first: not a name)
			if ( m == 0 && ( id == COOP_SEAL_IBI_USE || id == COOP_SEAL_IBI_RUN ) && size > 1 && !value[size - 1]
				&& memchr( value, 0, size ) == value + size - 1 && fn ) {
				fn( ctx, id, (const char *)value );
			}
		}
	}
	return 1;
}

// ---------------------------------------------------------------- hand-checked traps

typedef struct {
	const char	*map;
	const char	*target;
	int			hold;
} coopSealListed_t;

// kejim_base "trap": the trigger_once past the emplaced gun room's door turns trap_field (redfield1, 8 x 64 x 128)
// on behind it (issue #7). The rule finds it as well; listed so a change to the rule cannot lose the case it is for.
// kejim_base "gunfield": the switch in the gun room (1000 units from trap_field) toggles trap_field. With the "trap"
// trigger held (one player in, the other outside) the field is off and the switch would turn it ON, shutting the
// partner out: held with the shape rule but without the distance rule (2).
static const coopSealListed_t coopSealList[] = {
	{ "kejim_base", "trap", 1 },
	{ "kejim_base", "gunfield", 2 },
};

static int CoopSeal_Same( const char *a, const char *b ) {
	for ( ;; a++, b++ ) {
		int ca = (unsigned char)*a, cb = (unsigned char)*b;
		if ( ca >= 'A' && ca <= 'Z' ) ca += 'a' - 'A';
		if ( cb >= 'A' && cb <= 'Z' ) cb += 'a' - 'A';
		if ( ca != cb ) {
			return 0;
		}
		if ( !ca ) {
			return 1;
		}
	}
}

int CoopSeal_Listed( const char *map, const char *target ) {
	if ( !map || !target ) {
		return 0;
	}
	for ( size_t i = 0; i < sizeof( coopSealList ) / sizeof( coopSealList[0] ); i++ ) {
		if ( CoopSeal_Same( map, coopSealList[i].map ) && CoopSeal_Same( target, coopSealList[i].target ) ) {
			return coopSealList[i].hold;
		}
	}
	return 0;
}
