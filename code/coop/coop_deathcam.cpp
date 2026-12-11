#include "coop_deathcam.h"
#include <math.h>
#include <stdio.h>

coopDeathCamMode_t CoopDeathCam_Mode( int coop, int enabled, int dead, int deadMs, int partnerAlive, int inCamera,
	int otherView ) {
	if ( !coop || !enabled || !dead ) {
		return COOP_DEATHCAM_OFF;
	}
	if ( inCamera ) {
		return COOP_DEATHCAM_CUTSCENE;		// the cutscene camera wins
	}
	if ( otherView || !partnerAlive || deadMs < COOP_DEATHCAM_HOLD_MS ) {
		return COOP_DEATHCAM_DEATH;			// deadMs -1 (a load while dead): the hold starts over
	}
	return COOP_DEATHCAM_FOLLOW;
}

const char *CoopDeathCam_ModeName( coopDeathCamMode_t mode ) {
	switch ( mode ) {
	case COOP_DEATHCAM_OFF:			return "off";
	case COOP_DEATHCAM_DEATH:		return "death";
	case COOP_DEATHCAM_FOLLOW:		return "follow";
	case COOP_DEATHCAM_CUTSCENE:	return "cutscene";
	}
	return "?";
}

static const float DEG2RAD_F = 3.14159265358979f / 180.0f;

void CoopDeathCam_Ideal( const float partnerOrigin[3], const float partnerAngles[3], float focus[3], float eye[3],
	float angles[3] ) {
	float pitch = partnerAngles[0];
	while ( pitch > 180.0f ) {
		pitch -= 360.0f;
	}
	while ( pitch < -180.0f ) {
		pitch += 360.0f;
	}
	pitch = pitch < COOP_DEATHCAM_PITCH_MIN ? COOP_DEATHCAM_PITCH_MIN : pitch > COOP_DEATHCAM_PITCH_MAX ? COOP_DEATHCAM_PITCH_MAX : pitch;
	const float yaw = partnerAngles[1];
	// AngleVectors' forward: pitch down is positive
	const float cp = cosf( pitch * DEG2RAD_F ), sp = sinf( pitch * DEG2RAD_F );
	const float cy = cosf( yaw * DEG2RAD_F ), sy = sinf( yaw * DEG2RAD_F );
	const float fwd[3] = { cp * cy, cp * sy, -sp };
	focus[0] = partnerOrigin[0];
	focus[1] = partnerOrigin[1];
	focus[2] = partnerOrigin[2] + COOP_DEATHCAM_FOCUS_Z;
	for ( int i = 0; i < 3; i++ ) {
		eye[i] = focus[i] - fwd[i] * COOP_DEATHCAM_RANGE;
	}
	eye[2] += COOP_DEATHCAM_LIFT;
	angles[0] = pitch;
	angles[1] = yaw;
	angles[2] = 0.0f;
}

// the share of the way to go this frame
static float CoopDeathCam_Follow( int frameMs, float tauMs ) {
	if ( frameMs <= 0 ) {
		return 0.0f;		// a paused game: the camera stands
	}
	if ( tauMs <= 0.0f ) {
		return 1.0f;
	}
	return 1.0f - expf( -(float)frameMs / tauMs );
}

void CoopDeathCam_Smooth( float cur[3], const float ideal[3], int frameMs, float tauMs, int snap ) {
	const float dx = ideal[0] - cur[0], dy = ideal[1] - cur[1], dz = ideal[2] - cur[2];
	if ( snap || dx * dx + dy * dy + dz * dz > COOP_DEATHCAM_SNAP_DIST * COOP_DEATHCAM_SNAP_DIST ) {
		cur[0] = ideal[0];
		cur[1] = ideal[1];
		cur[2] = ideal[2];
		return;
	}
	const float f = CoopDeathCam_Follow( frameMs, tauMs );
	cur[0] += dx * f;
	cur[1] += dy * f;
	cur[2] += dz * f;
}

static float CoopDeathCam_AngleDelta( float to, float from ) {
	float d = fmodf( to - from, 360.0f );
	if ( d > 180.0f ) {
		d -= 360.0f;
	} else if ( d < -180.0f ) {
		d += 360.0f;
	}
	return d;
}

void CoopDeathCam_SmoothAngles( float cur[3], const float ideal[3], int frameMs, float tauMs, int snap ) {
	const float f = snap ? 1.0f : CoopDeathCam_Follow( frameMs, tauMs );
	for ( int i = 0; i < 3; i++ ) {
		cur[i] += CoopDeathCam_AngleDelta( ideal[i], cur[i] ) * f;	// the short way round
		cur[i] = fmodf( cur[i], 360.0f );
		if ( cur[i] < 0.0f ) {
			cur[i] += 360.0f;
		}
	}
}

// ASCII only: the fonts lack the Czech letters (g_coop.h G_CoopCenterPrint)
const char *CoopDeathCam_Text( coopDeathCamMode_t mode, int secondsLeft, char *buf, int size ) {
	if ( !buf || size <= 0 ) {
		return "";
	}
	buf[0] = 0;
	if ( mode == COOP_DEATHCAM_FOLLOW ) {
		if ( secondsLeft > 0 ) {
			snprintf( buf, size, "Sledujes partnera - respawn za %d s", secondsLeft );
		} else {
			snprintf( buf, size, "Sledujes partnera" );	// waiting for a free spot: the center print says why
		}
	} else if ( mode == COOP_DEATHCAM_DEATH && secondsLeft > 0 ) {
		snprintf( buf, size, "Respawn za %d s", secondsLeft );
	}
	return buf;
}
