#pragma once
// coop: video cutscenes (.roq, SET_VIDEO_PLAY) of two players (issue #33). Pure module: no engine headers (unit
// tested), compiled into the engine; coop_cine.cpp feeds it and acts on its answers.
//
// A video plays on the machine that runs it and a key on that machine alone skips it: the host's script sends
// SET_VIDEO_PLAY to the guest as well (kset), and each machine stops its own picture. What this module decides:
//
//  * the game stands still while a video plays on either machine. In single player cl_paused stops the game under
//    a video; linked, SV_CheckPaused ignores cl_paused, so the host's script went on under its own video and the
//    next video or level change of the script cut the one on screen ("videos skip themselves"). The pause has a
//    time limit, so a video that never reports its end cannot freeze the game for good.
//  * the texts of a skip: the skipper hears the partner still watches, the watcher that the partner skipped.
//  * the start hold: a map-start cutscene or video waits until the guest is in the world, at most
//    coop_startHold seconds after the host's map was loaded. Without the hold the host's cutscene runs for the
//    seconds the guest still loads, and the video the script sent to a guest that is not in the world is lost.

// ---------------------------------------------------------------- the game stands still for a video

typedef struct {
	int		active;			// the game stands still
	int		since;			// when it began (Sys_Milliseconds)
	int		timedOut;		// ended by the time limit: stays off until no video plays
} coopCineStill_t;

typedef struct {
	int		local;			// a video plays on this machine
	int		peer;			// a video plays on the other machine
	int		now;
	int		maxMs;			// 0: no limit
} coopCineStillIn_t;

// 1: the game stands still now. 0: no video, or the limit ran out
int CoopCineStill_Step( coopCineStill_t *s, const coopCineStillIn_t *in );

// ---------------------------------------------------------------- the start hold

typedef struct {
	int		armed;			// a map was loaded with the link up and the guest is not in it yet
	int		since;			// when the map was loaded
	int		timedOut;		// the guest did not come in time (the host's text says so once: CoopCineHold_TakeTimeout)
} coopCineHold_t;

typedef struct {
	int		linked;			// we are the host and the link is up
	int		localReady;		// our own client is in the game (never hold before it: the load screen would hang)
	int		guestIn;		// the guest is in the world of this map
	int		trigger;		// a cutscene runs or a video waits to start
	int		now;
	int		maxMs;			// time after the map load; 0 or less: no hold at all
} coopCineHoldIn_t;

// the host's map was loaded with the link up (the hold may start again for this map)
void CoopCineHold_Arm( coopCineHold_t *h, int now, int maxMs );
// every frame: 1 = the host's game stands still for the guest. Ends for good for this map when the guest is in,
// the link went down or the time ran out.
int CoopCineHold_Step( coopCineHold_t *h, const coopCineHoldIn_t *in );
// 1 while the hold is armed and could still hold (a video that starts now waits): the hold has not ended
int CoopCineHold_Waiting( const coopCineHold_t *h, const coopCineHoldIn_t *in );
// 1, once, after the time ran out
int CoopCineHold_TakeTimeout( coopCineHold_t *h );

// ---------------------------------------------------------------- texts (Czech, no diacritics: the fonts lack them)

// the local player skipped a video with a key; peerWatching: the partner's video still plays. NULL: no text
const char *CoopCine_SkipperText( int peerWatching );
// the partner skipped; localWatching: our video still plays. NULL: no text
const char *CoopCine_WatcherText( int localWatching );
// the game stands still because the partner watches a video
const char *CoopCine_WaitText( void );
const char *CoopCine_HoldText( void );
const char *CoopCine_HoldTimeoutText( void );
