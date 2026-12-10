#include "coop_move.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const float jumpStrength[COOP_MOVE_MAX_FORCE + 1] = { 225, 420, 590, 840 };	// wp_saber.cpp forceJumpStrength
static const float jumpHeight[COOP_MOVE_MAX_FORCE + 1] = { 32, 96, 192, 384 };		// wp_saber.cpp forceJumpHeight

static int ClampLevel( int level ) {
	return level < 0 ? 0 : level > COOP_MOVE_MAX_FORCE ? COOP_MOVE_MAX_FORCE : level;
}

float CoopMove_JumpRise( int forceLevel ) {
	return jumpHeight[ClampLevel( forceLevel )] + COOP_MOVE_STEP - 6;
}

float CoopMove_JumpReach( int forceLevel ) {
	// time in the air (up and down to the same height) at full run speed, with a margin for the run-up
	return 0.85f * COOP_MOVE_RUN_SPEED * 2 * jumpStrength[ClampLevel( forceLevel )] / COOP_MOVE_GRAVITY;
}

coopLinkKind_t CoopMove_Classify( const coopMoveProbe_t *p, int *needForce ) {
	if ( needForce ) {
		*needForce = 0;
	}
	if ( !p->standClear && !p->crouchClear ) {
		return COOP_LINK_NONE;
	}
	if ( -p->rise > COOP_MOVE_HURT_DROP ) {
		return COOP_LINK_NONE;			// a landing this deep hurts badly whatever the way down
	}
	const float rise = p->rise;
	if ( rise <= COOP_MOVE_STEP && rise >= -COOP_MOVE_STEP && p->gap <= 0 ) {
		return p->standClear ? COOP_LINK_WALK : COOP_LINK_CROUCH;
	}
	if ( !p->standClear ) {
		return COOP_LINK_NONE;			// no dropping or jumping through a passage only a crouching player fits
	}
	if ( rise < -COOP_MOVE_STEP && p->gap <= 0 ) {
		return COOP_LINK_DROP;
	}
	const float across = rise > COOP_MOVE_STEP && p->flat > p->gap ? p->flat : p->gap;
	for ( int level = 0; level <= COOP_MOVE_MAX_FORCE; level++ ) {
		if ( rise <= CoopMove_JumpRise( level ) && across <= CoopMove_JumpReach( level ) ) {
			if ( needForce ) {
				*needForce = level;
			}
			return COOP_LINK_JUMP;
		}
	}
	return COOP_LINK_NONE;
}

float CoopMove_Cost( coopLinkKind_t kind, float flat, float rise, int needForce ) {
	switch ( kind ) {
	case COOP_LINK_WALK:	return flat;
	case COOP_LINK_CROUCH:	return 2 * flat;
	case COOP_LINK_DROP:	return flat + 50 + ( -rise > COOP_MOVE_SAFE_DROP ? 400 : 0 );
	case COOP_LINK_JUMP:	return flat + 100 + 300.0f * needForce;
	case COOP_LINK_RIDE:	return flat + 300;
	default:				return 1e9f;
	}
}

int CoopMove_LinkDropped( int ok, int fail ) {
	return fail >= 3 && fail > 2 * ok;
}

int CoopMove_LinkUsable( int needForce, int playerLevel, int ok, int fail ) {
	return playerLevel >= needForce && !CoopMove_LinkDropped( ok, fail );
}

int CoopMove_WalkLearnable( int elapsedMs, float maxFrameMove, int died ) {
	return elapsedMs >= 0 && elapsedMs <= 6000 && maxFrameMove < 300 && !died;
}

float CoopMove_ArriveRadius( float requested ) {
	if ( requested <= 0 ) {
		return 48;
	}
	return requested < 8 ? 8 : requested;
}

int CoopMove_ApproachSpeed( float dist, float radius ) {
	const float full = 96;
	if ( dist >= full || radius >= full ) {
		return 127;
	}
	// at the radius: the speed that slides on about the radius (the inverse of CoopMove_SlideDistance)
	const float r = radius < 1 ? 1 : radius;
	const float edge = r <= 100.0f * 100.0f / 1200.0f ? (float)sqrt( 1200.0f * r ) : 100 + 6 * ( r - 100.0f * 100.0f / 1200.0f );
	float low = 127.0f * edge / COOP_MOVE_RUN_SPEED;
	low = low < 40 ? 40 : low > 127 ? 127 : low;
	if ( dist <= radius ) {
		return (int)low;
	}
	const float speed = low + ( 127 - low ) * ( dist - radius ) / ( full - radius );
	return speed < low ? (int)low : speed > 127 ? 127 : (int)speed;
}

float CoopMove_SlideDistance( float speed ) {
	// PM_Friction: the speed drops by max( speed, 100 ) * 6 per second
	if ( speed <= 0 ) {
		return 0;
	}
	if ( speed <= 100 ) {
		return speed * speed / 1200.0f;
	}
	return ( speed - 100 ) / 6.0f + 100.0f * 100.0f / 1200.0f;
}

int CoopMove_PitAhead( const int *has, const float *z, int n, float spacing, float within ) {
	float before = 0;
	int haveBefore = 0;
	for ( int i = 0; i < n; i++ ) {
		if ( has[i] ) {
			before = z[i];
			haveBefore = 1;
			continue;
		}
		if ( i * spacing > within ) {
			return 0;					// the first stretch with no floor begins further on: not yet
		}
		int j = i;
		while ( j < n && !has[j] ) {
			j++;
		}
		if ( j >= n || ( j - i ) * spacing > COOP_MOVE_RUN_GAP || ( haveBefore && z[j] < before - COOP_MOVE_STEP ) ) {
			return 1;
		}
		before = z[j];					// a gap a run clears: on past it
		haveBefore = 1;
		i = j;
	}
	return 0;
}

int CoopMove_AutoUseOk( int isDoor, int hasTarget, int hasScript, int targetsOnlyDoors ) {
	if ( isDoor ) {
		return 1;
	}
	if ( hasScript ) {
		return 0;
	}
	return !hasTarget || targetsOnlyDoors;
}

coopHopVerdict_t CoopMove_HopVerdict( int crossed, int onGround, int died, int enemyMet ) {
	if ( crossed ) {
		return onGround ? COOP_HOP_CROSSED : COOP_HOP_WAIT;
	}
	return died || enemyMet ? COOP_HOP_UNCOUNTED : COOP_HOP_FAILED;
}

coopProbeKind_t CoopMove_ProbeKind( int kneeHit, int waistHit, int headHit, int floorAhead ) {
	if ( !floorAhead ) {
		return COOP_PROBE_GAP;
	}
	if ( kneeHit && !waistHit && !headHit ) {
		return COOP_PROBE_LEDGE;
	}
	if ( headHit && !kneeHit && !waistHit ) {
		return COOP_PROBE_LOW_CEILING;
	}
	if ( kneeHit || waistHit ) {
		return COOP_PROBE_WALL;
	}
	return COOP_PROBE_NONE;
}

const char *CoopMove_ProbeWords( coopProbeKind_t k ) {
	switch ( k ) {
	case COOP_PROBE_WALL:			return "a wall";
	case COOP_PROBE_LEDGE:			return "a ledge";
	case COOP_PROBE_LOW_CEILING:	return "a low ceiling";
	case COOP_PROBE_GAP:			return "a gap";
	default:						return "nothing seen";
	}
}

const char *CoopMove_LinkWords( coopLinkKind_t k ) {
	switch ( k ) {
	case COOP_LINK_WALK:	return "walk";
	case COOP_LINK_CROUCH:	return "crouch";
	case COOP_LINK_DROP:	return "drop";
	case COOP_LINK_JUMP:	return "jump";
	case COOP_LINK_RIDE:	return "ride";
	default:				return "no link";
	}
}

float CoopMove_BoxOverlap( const float amins[3], const float amaxs[3], const float bmins[3], const float bmaxs[3], int axis ) {
	const float hi = amaxs[axis] < bmaxs[axis] ? amaxs[axis] : bmaxs[axis];
	const float lo = amins[axis] > bmins[axis] ? amins[axis] : bmins[axis];
	return hi - lo;
}

int CoopMove_BoxDepthAxis( const float amins[3], const float amaxs[3], const float bmins[3], const float bmaxs[3] ) {
	int axis = 0;
	for ( int i = 1; i < 3; i++ ) {
		if ( CoopMove_BoxOverlap( amins, amaxs, bmins, bmaxs, i ) < CoopMove_BoxOverlap( amins, amaxs, bmins, bmaxs, axis ) ) {
			axis = i;
		}
	}
	return axis;
}

float CoopMove_BoxDepth( const float amins[3], const float amaxs[3], const float bmins[3], const float bmaxs[3] ) {
	return CoopMove_BoxOverlap( amins, amaxs, bmins, bmaxs, CoopMove_BoxDepthAxis( amins, amaxs, bmins, bmaxs ) );
}

int CoopMove_UnstickFrom( float depth ) {
	return depth > COOP_UNSTICK_INSIDE;
}

int CoopMove_UnstickNudge( float depth ) {
	return depth > COOP_UNSTICK_INSIDE && depth <= COOP_UNSTICK_NUDGE;
}

int CoopMove_UnstickStandsOn( int axis, float ourMiddleZ, float itsMiddleZ, float depth ) {
	return axis == 2 && ourMiddleZ > itsMiddleZ && depth < 0;
}

int CoopMove_UnstickDeeper( int axis, float before, float after ) {
	if ( before < 0 ) {
		before = 0;
	}
	const float allowed = axis == 2 && before < COOP_UNSTICK_UNDER ? COOP_UNSTICK_UNDER : before;
	return after > allowed + COOP_UNSTICK_SLACK;
}

int CoopMove_RideYield( int isHost, int meAboard, int partnerAboard, int partnerAtLift, int atLiftMs ) {
	if ( isHost ) {
		return partnerAboard && !meAboard;
	}
	return partnerAboard || ( !meAboard && partnerAtLift && atLiftMs < COOP_RIDE_AT_LIFT_MS );
}

static float Clampf( float v, float lo, float hi ) {
	return v < lo ? lo : v > hi ? hi : v;
}

int CoopMove_RidePressSpot( const float liftMins[2], const float liftMaxs[2], const float trigMins[3], const float trigMaxs[3],
	float feet, int onLift, const float prefer[2], float out[2] ) {
	// the player's box (feet .. feet + 64) and the trigger's must overlap in height too
	if ( trigMins[2] > feet + 64 - COOP_RIDE_IN_TRIGGER || trigMaxs[2] < feet + COOP_RIDE_IN_TRIGGER ) {
		return 0;
	}
	// where the player's middle may be: inside the trigger's box grown by a half box (less the overlap asked)
	const float grow = COOP_RIDE_HALF - COOP_RIDE_IN_TRIGGER;
	float lo[2], hi[2];
	for ( int i = 0; i < 2; i++ ) {
		lo[i] = trigMins[i] - grow;
		hi[i] = trigMaxs[i] + grow;
	}
	if ( onLift ) {
		for ( int i = 0; i < 2; i++ ) {
			lo[i] = lo[i] > liftMins[i] + COOP_RIDE_ON_EDGE ? lo[i] : liftMins[i] + COOP_RIDE_ON_EDGE;
			hi[i] = hi[i] < liftMaxs[i] - COOP_RIDE_ON_EDGE ? hi[i] : liftMaxs[i] - COOP_RIDE_ON_EDGE;
			if ( lo[i] > hi[i] ) {
				return 0;
			}
		}
		out[0] = Clampf( prefer[0], lo[0], hi[0] );
		out[1] = Clampf( prefer[1], lo[1], hi[1] );
		return 1;
	}
	// beside: out of the footprint grown by a half box and the gap, on one of its four sides
	const float away = COOP_RIDE_HALF + COOP_RIDE_OFF_GAP;
	float best = -1;
	for ( int side = 0; side < 4; side++ ) {
		const int axis = side >> 1;
		float slo[2] = { lo[0], lo[1] }, shi[2] = { hi[0], hi[1] };
		if ( side & 1 ) {
			slo[axis] = slo[axis] > liftMaxs[axis] + away ? slo[axis] : liftMaxs[axis] + away;
		} else {
			shi[axis] = shi[axis] < liftMins[axis] - away ? shi[axis] : liftMins[axis] - away;
		}
		if ( slo[0] > shi[0] || slo[1] > shi[1] ) {
			continue;
		}
		const float p[2] = { Clampf( prefer[0], slo[0], shi[0] ), Clampf( prefer[1], slo[1], shi[1] ) };
		const float d = ( p[0] - prefer[0] ) * ( p[0] - prefer[0] ) + ( p[1] - prefer[1] ) * ( p[1] - prefer[1] );
		if ( best < 0 || d < best ) {
			best = d;
			out[0] = p[0];
			out[1] = p[1];
		}
	}
	return best >= 0;
}

int CoopMove_RideSpotOk( const float liftMins[2], const float liftMaxs[2], const float trigMins[3], const float trigMaxs[3],
	float feet, int onLift, const float p[2] ) {
	if ( trigMins[2] > feet + 64 - COOP_RIDE_IN_TRIGGER || trigMaxs[2] < feet + COOP_RIDE_IN_TRIGGER ) {
		return 0;
	}
	const float grow = COOP_RIDE_HALF - COOP_RIDE_IN_TRIGGER;
	for ( int i = 0; i < 2; i++ ) {
		if ( p[i] < trigMins[i] - grow || p[i] > trigMaxs[i] + grow ) {
			return 0;
		}
	}
	if ( onLift ) {
		for ( int i = 0; i < 2; i++ ) {
			if ( p[i] < liftMins[i] + COOP_RIDE_ON_EDGE || p[i] > liftMaxs[i] - COOP_RIDE_ON_EDGE ) {
				return 0;
			}
		}
		return 1;
	}
	const float away = COOP_RIDE_HALF + COOP_RIDE_OFF_GAP;
	return p[0] <= liftMins[0] - away || p[0] >= liftMaxs[0] + away || p[1] <= liftMins[1] - away || p[1] >= liftMaxs[1] + away;
}

void CoopMove_RidePressBegin( coopRidePress_t *p, int pressing ) {
	p->pressing = pressing ? 1 : 0;
	p->since = 0;
}

int CoopMove_RidePressStep( coopRidePress_t *p, int now, int atSpot, int use, int inactive, int onLift, int delayMs, int useDue ) {
	if ( !p->pressing ) {
		return COOP_PRESS_IDLE;
	}
	if ( !atSpot ) {
		p->since = 0;
		return COOP_PRESS_WALK;
	}
	if ( !p->since ) {
		p->since = now ? now : 1;
	}
	const int in = now - p->since;
	int r = COOP_PRESS_WAIT;
	if ( inactive ) {
		r = COOP_PRESS_WENT;
	} else if ( !use && in > ( onLift ? COOP_PRESS_ON_LIFT_MS : COOP_PRESS_WALK_IN_MS + delayMs ) ) {
		r = COOP_PRESS_OUT;
	} else if ( in > COOP_PRESS_GIVE_UP_MS ) {
		r = COOP_PRESS_GIVE_UP;
	} else if ( use && in >= COOP_PRESS_TAP_AFTER && useDue ) {
		r = COOP_PRESS_TAP;
	}
	if ( r == COOP_PRESS_WENT || r == COOP_PRESS_OUT || r == COOP_PRESS_GIVE_UP ) {
		CoopMove_RidePressBegin( p, 0 );
	}
	return r;
}

static const char *coopStraightModes[] = { "walk", "crouch", "drop", "jump", "gap" };

const char *CoopMove_StraightModeWord( int mode ) {
	return mode >= 0 && mode < 5 ? coopStraightModes[mode] : "?";
}

int CoopMove_StraightMode( const char *word ) {
	for ( int m = 0; m < 5; m++ ) {
		const char *a = word, *b = coopStraightModes[m];
		while ( *a && *b && ( *a | 32 ) == *b ) {
			a++;
			b++;
		}
		if ( !*a && !*b ) {
			return m;
		}
	}
	return -1;
}

// a whole word that is a finite number
static int CoopMove_Number( const char *word, float *out ) {
	char *end;
	const double v = strtod( word, &end );
	if ( end == word || *end || !( v == v ) || v > 1e9 || v < -1e9 ) {
		return 0;
	}
	*out = (float)v;
	return 1;
}

const char *CoopMove_StraightParse( int count, const char *const *words, const float here[3], coopStraightArgs_t *out ) {
	static char why[96];
	out->mode = COOP_STRAIGHT_MODE_WALK;
	out->timeMs = COOP_STRAIGHT_TIME_MS;
	out->hasRunup = 0;
	if ( count < 3 ) {
		return "no landing point";
	}
	for ( int i = 0; i < 3; i++ ) {
		if ( !CoopMove_Number( words[i], &out->target[i] ) ) {
			return "the landing point is not three numbers";
		}
	}
	int at = 3;
	if ( at < count ) {
		out->mode = CoopMove_StraightMode( words[at] );
		if ( out->mode < 0 ) {
			out->mode = COOP_STRAIGHT_MODE_WALK;
			float ignored;
			if ( CoopMove_Number( words[at], &ignored ) ) {
				return "a number where the mode goes (walk, crouch, drop, jump or gap)";
			}
			why[0] = 0;
			strncat( why, "not a mode: ", sizeof( why ) - 1 );
			strncat( why, words[at], sizeof( why ) - 1 - strlen( why ) );
			return why;
		}
		at++;
	}
	float n[4];
	const int left = count - at;
	if ( left == 2 || left > 4 ) {
		return "after the mode: seconds, a run-up point, or both";
	}
	for ( int i = 0; i < left; i++ ) {
		if ( !CoopMove_Number( words[at + i], &n[i] ) ) {
			return "after the mode: numbers only";
		}
	}
	if ( left == 1 || left == 4 ) {
		if ( n[0] <= 0 ) {
			return "the seconds are not above 0";
		}
		out->timeMs = (int)( ( n[0] > COOP_STRAIGHT_MAX_SECONDS ? COOP_STRAIGHT_MAX_SECONDS : n[0] ) * 1000 );
	}
	if ( left >= 3 ) {
		if ( out->mode != COOP_STRAIGHT_MODE_GAP ) {
			return "a run-up point is for a gap only";
		}
		out->hasRunup = 1;
		for ( int i = 0; i < 3; i++ ) {
			out->runup[i] = n[left - 3 + i];
		}
	}
	if ( out->hasRunup ) {
		const float rx = out->runup[0] - here[0], ry = out->runup[1] - here[1], rz = out->runup[2] - here[2];
		if ( rx * rx + ry * ry + rz * rz > COOP_STRAIGHT_MAX_RUNUP * COOP_STRAIGHT_MAX_RUNUP ) {
			return "the run-up point is more than 200 from the bot";
		}
	}
	const float dx = out->target[0] - here[0], dy = out->target[1] - here[1], dz = out->target[2] - here[2];
	if ( dx * dx + dy * dy + dz * dz > COOP_STRAIGHT_MAX_REACH * COOP_STRAIGHT_MAX_REACH ) {
		return "the landing is more than 400 from the bot";
	}
	return 0;
}

void CoopMove_StraightBegin( coopStraight_t *s, int now, float dist, float startDz, int timeMs ) {
	s->start = s->bestAt = now;
	s->startDz = startDz;
	s->timeMs = timeMs > 0 ? timeMs : COOP_STRAIGHT_TIME_MS;
	s->best = dist;
	s->waitSince = 0;
	s->keepWait = 0;
}

void CoopMove_StraightHeadFor( coopStraight_t *s, int now, float dist ) {
	s->best = dist;
	s->bestAt = now;
}

int CoopMove_StraightStep( coopStraight_t *s, int now, float flat, float dz, float dist, int onGround, int partnerInWay, float speed ) {
	if ( onGround && flat <= COOP_STRAIGHT_REACH && dz <= COOP_STRAIGHT_REACH_Z && dz >= -COOP_STRAIGHT_REACH_Z
		&& speed < COOP_STRAIGHT_SETTLED ) {
		return COOP_STRAIGHT_REACHED;
	}
	if ( dz < -COOP_STRAIGHT_FALL && dz < s->startDz - 18 ) {		// (a jump up of 48 starts that far below)
		return COOP_STRAIGHT_FELL;
	}
	if ( now - s->start > s->timeMs ) {
		return COOP_STRAIGHT_TIMEOUT;
	}
	if ( partnerInWay && onGround ) {
		if ( !s->waitSince ) {
			s->waitSince = now;
		}
		s->bestAt = now;						// waiting is not stalling
		return now - s->waitSince > COOP_STRAIGHT_PARTNER_MS ? COOP_STRAIGHT_BLOCKED : COOP_STRAIGHT_WAIT;
	}
	if ( !s->keepWait ) {
		s->waitSince = 0;
	} else if ( s->waitSince && now - s->waitSince > COOP_STRAIGHT_PARTNER_MS ) {
		return COOP_STRAIGHT_BLOCKED;
	}
	if ( dist < s->best - COOP_STRAIGHT_GAIN ) {
		s->best = dist;
		s->bestAt = now;
	} else if ( now - s->bestAt > COOP_STRAIGHT_STALL_MS ) {
		return COOP_STRAIGHT_STALLED;
	}
	return COOP_STRAIGHT_GO;
}

int CoopMove_StraightJump( int mode, int onGround, int edgeAhead, int stuckMs, float speed, int sinceJump, float pastTakeoff ) {
	if ( !onGround ) {
		return 0;
	}
	if ( mode == COOP_STRAIGHT_MODE_GAP ) {
		return sinceJump < 0 && ( edgeAhead || pastTakeoff >= COOP_STRAIGHT_PAST_TAKEOFF );
	}
	if ( mode == COOP_STRAIGHT_MODE_JUMP ) {
		return ( sinceJump < 0 || sinceJump >= COOP_STRAIGHT_JUMP_AGAIN )
			&& ( edgeAhead || ( stuckMs >= COOP_STRAIGHT_STUCK_MS && speed < COOP_STRAIGHT_PRESSED ) );
	}
	return 0;
}

int CoopMove_StraightSpeed( int mode, int onGround, float flat ) {
	if ( mode == COOP_STRAIGHT_MODE_GAP || !onGround || flat >= 96 ) {
		return 127;
	}
	if ( mode == COOP_STRAIGHT_MODE_JUMP ) {
		return flat >= 48 ? 127 : flat <= COOP_STRAIGHT_REACH ? 64 : (int)( 64 + 63 * ( flat - COOP_STRAIGHT_REACH ) / ( 48 - COOP_STRAIGHT_REACH ) );
	}
	const float f = flat <= COOP_STRAIGHT_REACH ? 0 : ( flat - COOP_STRAIGHT_REACH ) / ( 96 - COOP_STRAIGHT_REACH );
	return (int)( COOP_STRAIGHT_SLOW + ( 127 - COOP_STRAIGHT_SLOW ) * f );
}

int CoopMove_StraightBrake( float speed ) {
	const float left = speed - 0.3f * ( speed > 100 ? speed : 100 );		// after the floor's friction this frame
	if ( left <= 0 ) {
		return 0;
	}
	const float push = left / 0.6f * 127 / 250;
	return push >= 127 ? 127 : (int)push;
}

int CoopMove_StraightAirSteer( const float toPoint[2], const float vel[2], float dir[2] ) {
	float want[2] = { toPoint[0] * 4, toPoint[1] * 4 };
	const float len = (float)sqrt( want[0] * want[0] + want[1] * want[1] );
	if ( len > 250 ) {
		want[0] *= 250 / len;
		want[1] *= 250 / len;
	}
	const float wx = want[0] - vel[0], wy = want[1] - vel[1];
	const float miss = (float)sqrt( wx * wx + wy * wy );
	if ( miss < 1 ) {
		dir[0] = dir[1] = 0;
		return 0;
	}
	dir[0] = wx / miss;
	dir[1] = wy / miss;
	// the game's air move adds at most (the push's speed less the velocity along it), and 4 x the push's speed a
	// second (about a fifth of it in a 50 ms frame): a speed of the wanted one along it, and at least 5 x the miss
	float speed = want[0] * dir[0] + want[1] * dir[1];
	if ( speed < miss * 5 ) {
		speed = miss * 5;
	}
	if ( speed > 250 ) {
		speed = 250;
	}
	const int push = (int)( speed * 127 / 250 + 0.5f );
	return push < 1 ? 1 : push;
}

int CoopMove_StraightOverEdge( int onGround, float dz, float flat, float lineLen, float past ) {
	return onGround && dz > COOP_STRAIGHT_REACH_Z && lineLen > 1 && ( flat < 2 || past >= lineLen - 2 )
		&& past < lineLen + COOP_STRAIGHT_OVER_EDGE;
}

int CoopMove_StraightInWay( const float from[3], const float to[3], const float p[3] ) {
	float dx = to[0] - from[0], dy = to[1] - from[1];
	const float len = (float)sqrt( dx * dx + dy * dy );
	if ( len < 1 ) {
		return 0;
	}
	dx /= len;
	dy /= len;
	const float along = ( p[0] - from[0] ) * dx + ( p[1] - from[1] ) * dy;
	const float across = (float)fabs( ( p[0] - from[0] ) * -dy + ( p[1] - from[1] ) * dx );
	const float ahead = len + 32 < COOP_STRAIGHT_WAY_AHEAD ? len + 32 : COOP_STRAIGHT_WAY_AHEAD;
	const float lo = ( from[2] < to[2] ? from[2] : to[2] ) - 64, hi = ( from[2] > to[2] ? from[2] : to[2] ) + 64;
	return along > 0 && along <= ahead && across < COOP_STRAIGHT_WAY_SIDE && p[2] >= lo && p[2] <= hi;
}

const char *CoopMove_StraightWords( int verdict ) {
	switch ( verdict ) {
	case COOP_STRAIGHT_STALLED:	return "no nearer in 1.5 s";
	case COOP_STRAIGHT_FELL:	return "more than 48 below the landing";
	case COOP_STRAIGHT_TIMEOUT:	return "out of time";
	case COOP_STRAIGHT_BLOCKED:	return "the partner stayed in the way for 3 s";
	default:					return "";
	}
}
