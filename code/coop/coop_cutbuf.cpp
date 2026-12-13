#include "coop_cutbuf.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

int CoopCutBuf_HoldHostMs( int delayRealMs, double hostRate ) {
	if ( delayRealMs <= 0 ) {
		return 0;
	}
	const double rate = hostRate < 0.05 ? 0.05 : hostRate > 1.0 ? 1.0 : hostRate;
	return (int)( delayRealMs * rate + 0.5 );
}

int CoopCutBuf_Stamp( const char *cmd, int hostTime, char *out, int outSize ) {
	if ( !cmd || !out || outSize <= 0 ) {
		return -1;
	}
	const int len = std::snprintf( out, (size_t)outSize, "@%d %s", hostTime, cmd );
	if ( len < 0 || len >= outSize ) {
		out[0] = 0;
		return -1;
	}
	return len;
}

const char *CoopCutBuf_Unstamp( const char *s, int *hostTime ) {
	*hostTime = -1;
	if ( !s || s[0] != '@' ) {
		return s;
	}
	char *end = NULL;
	const long t = std::strtol( s + 1, &end, 10 );
	if ( end == s + 1 || *end != ' ' || t < 0 ) {
		return s;	// not a stamp: leave it to the command parser
	}
	*hostTime = (int)t;
	return end + 1;
}

bool CoopCutBuf_CommandDue( int stamp, int guestTime, bool buffered, int heldRealMs, int maxHoldRealMs ) {
	return stamp < 0 || !buffered || guestTime >= stamp || heldRealMs >= maxHoldRealMs;
}

int CoopCutBuf_PickFrame( const int *times, int count, int guestTime ) {
	int pick = -1;
	for ( int i = 0; i < count && times[i] <= guestTime; i++ ) {
		pick = i;
	}
	return pick;
}

float CoopCutBuf_GapFraction( int appliedTime, int nextTime, int guestTime, int frameMs ) {
	if ( guestTime - appliedTime < frameMs * 3 / 2 || nextTime <= guestTime || nextTime <= appliedTime ) {
		return -1.0f;
	}
	return (float)( guestTime - appliedTime ) / (float)( nextTime - appliedTime );
}
