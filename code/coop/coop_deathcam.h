#pragma once
// The death camera (cg_view.cpp): while our player lies dead and the partner lives, our view follows the partner
// from behind and above until the respawn puts us next to it. Local only, no network: the partner's body
// (entity 1) is drawn here anyway. Pure module: no engine headers (unit tested), compiled into the JK2 game DLL.

#define COOP_DEATHCAM_HOLD_MS		1500	// the SP death view this long first, so the death reads
#define COOP_DEATHCAM_RANGE			100.0f	// behind the partner's focus point, along its view
#define COOP_DEATHCAM_FOCUS_Z		36.0f	// the focus over the partner's origin (head height)
#define COOP_DEATHCAM_LIFT			14.0f	// the camera this much higher still: the partner sits a bit low on screen
#define COOP_DEATHCAM_PITCH_MIN		-40.0f	// the partner looking up or down tilts the camera only this far
#define COOP_DEATHCAM_PITCH_MAX		55.0f
#define COOP_DEATHCAM_POS_TAU_MS	60.0f	// smoothing: the camera covers 63% of the way to where it should be in this
#define COOP_DEATHCAM_ANG_TAU_MS	90.0f
#define COOP_DEATHCAM_SNAP_DIST		256.0f	// the partner jumped this far (a teleport, a respawn): no smoothing

typedef enum {
	COOP_DEATHCAM_OFF,		// alive, single player, or turned off: the normal view
	COOP_DEATHCAM_DEATH,	// the SP death view (the hold after the death, or no living partner to follow)
	COOP_DEATHCAM_FOLLOW,	// following the partner
	COOP_DEATHCAM_CUTSCENE	// dead, but a cutscene camera has the view
} coopDeathCamMode_t;

// coop: a coop game; enabled: the cvar; dead: our player; deadMs: since the death (-1 unknown); partnerAlive: in the
// world, alive and drawn here; inCamera: a cutscene; otherView: a camera entity, an intermission (not ours to move)
coopDeathCamMode_t CoopDeathCam_Mode( int coop, int enabled, int dead, int deadMs, int partnerAlive, int inCamera,
	int otherView );

const char *CoopDeathCam_ModeName( coopDeathCamMode_t mode );

// where the camera should be: behind the partner's focus point along its (clamped) view, and the view's angles
void CoopDeathCam_Ideal( const float partnerOrigin[3], const float partnerAngles[3], float focus[3], float eye[3],
	float angles[3] );

// one frame of smoothing, frame-time independent; snap: take the ideal as it is
void CoopDeathCam_Smooth( float cur[3], const float ideal[3], int frameMs, float tauMs, int snap );
void CoopDeathCam_SmoothAngles( float cur[3], const float ideal[3], int frameMs, float tauMs, int snap );

// the HUD line while dead; secondsLeft: the respawn's countdown (> 0), 0 while it waits for a free spot, -1 none
const char *CoopDeathCam_Text( coopDeathCamMode_t mode, int secondsLeft, char *buf, int size );
