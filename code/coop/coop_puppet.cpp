#include "coop_puppet.h"
#include <math.h>
#include <string.h>

static float CoopPuppet_Angle180( float a ) {
	a = fmodf( a + 180.0f, 360.0f );
	if ( a < 0.0f ) {
		a += 360.0f;
	}
	return a - 180.0f;
}

void CoopPuppet_Reset( coopPuppetDraw_t *d ) {
	memset( d, 0, sizeof( *d ) );
	d->drawnTime = -1;
}

void CoopPuppet_Extrapolate( const coopPuppetState_t *s, int now, coopPuppetClip_t clip, float out[3] ) {
	for ( int i = 0; i < 3; i++ ) {
		out[i] = s->origin[i];
	}
	if ( s->noExtrap ) {
		return;
	}
	int ms = now - s->time;
	if ( ms <= 0 ) {
		return;
	}
	if ( ms > COOP_PUPPET_EXTRAP_MS ) {
		ms = COOP_PUPPET_EXTRAP_MS;		// the next state is late (a lost packet): wait for it where the partner would be
	}
	const float t = ms * 0.001f;
	for ( int i = 0; i < 3; i++ ) {
		out[i] += s->velocity[i] * t;
	}
	out[2] -= 0.5f * s->gravity * t * t;
	if ( clip ) {
		clip( s->origin, out, s->gravity == 0.0f );		// stopping at a wall or landing would put the body into it until the next state
	}
}

void CoopPuppet_Take( coopPuppetDraw_t *d, const coopPuppetState_t *s, int now ) {
	// the body is not drawn from the new state at once: it would jump by what the extrapolation got wrong (the new
	// state is 50 ms of the partner's time on, but came 33 or 66 ms after the last). Where it is drawn now stays,
	// and that difference shrinks to nothing over COOP_PUPPET_BLEND_MS.
	const int blend = d->valid && d->drawnTime >= 0 && now - d->drawnTime <= COOP_PUPPET_STALE_MS
		&& now >= d->drawnTime && d->state.teleportBit == s->teleportBit;
	float oldOrigin[3], oldAngles[3];
	if ( blend ) {
		CoopPuppet_Draw( d, now, oldOrigin, oldAngles );
	}
	d->state = *s;
	d->valid = 1;
	d->cached = 0;
	d->errTime = now;
	memset( d->posErr, 0, sizeof( d->posErr ) );
	memset( d->angErr, 0, sizeof( d->angErr ) );
	if ( !blend ) {
		return;
	}
	float newOrigin[3];
	CoopPuppet_Extrapolate( s, now, d->clip, newOrigin );
	float dist2 = 0.0f;
	for ( int i = 0; i < 3; i++ ) {
		d->posErr[i] = oldOrigin[i] - newOrigin[i];
		dist2 += d->posErr[i] * d->posErr[i];
	}
	if ( dist2 > COOP_PUPPET_SNAP_DIST * COOP_PUPPET_SNAP_DIST ) {
		memset( d->posErr, 0, sizeof( d->posErr ) );	// a teleport, a respawn: no slide across the map
		return;
	}
	for ( int i = 0; i < 3; i++ ) {
		d->angErr[i] = CoopPuppet_Angle180( oldAngles[i] - s->angles[i] );
	}
}

void CoopPuppet_Draw( coopPuppetDraw_t *d, int now, float origin[3], float angles[3] ) {
	if ( !d->cached || d->drawnTime != now ) {
		CoopPuppet_Extrapolate( &d->state, now, d->clip, d->drawnOrigin );
		const int age = now - d->errTime;
		const float w = age <= 0 ? 1.0f : age >= COOP_PUPPET_BLEND_MS ? 0.0f : 1.0f - (float)age / COOP_PUPPET_BLEND_MS;
		for ( int i = 0; i < 3; i++ ) {
			d->drawnOrigin[i] += d->posErr[i] * w;
			d->drawnAngles[i] = d->state.angles[i] + d->angErr[i] * w;
		}
		d->drawnTime = now;
		d->cached = 1;
	}
	for ( int i = 0; i < 3; i++ ) {
		origin[i] = d->drawnOrigin[i];
		angles[i] = d->drawnAngles[i];
	}
}

int CoopAnim_Restarted( int oldAnim, int newAnim, int oldTimer, int newTimer, int elapsedMs ) {
	if ( oldAnim != newAnim || newTimer <= 0 || oldTimer < 0 ) {
		return 0;	// another animation is set anyway; -1 holds one for good (death)
	}
	if ( elapsedMs < 0 || elapsedMs > 1000 ) {
		elapsedMs = 0;	// unknown (a load, a long pause): only a timer that went up counts
	}
	int expected = oldTimer - elapsedMs;
	if ( expected < 0 ) {
		expected = 0;
	}
	return newTimer > expected + COOP_ANIM_RESTART_MS;
}
