#pragma once
// coop: a cutscene skip that began before the cutscene named its skip script (g_coop_cam.cpp). Pure module: no
// engine headers (unit tested), compiled into the JK2 game DLL.
//
// A skip runs the cutscene's skip script (SET_CINEMATIC_SKIPSCRIPT), which ends it at once. With none named yet,
// the stock skip only fast-forwards (timescale 100), and a voice line then takes no time at all ("Skip the damn
// sound!", Q3_PlaySound). Most cutscenes name the script a moment after the camera comes on (cinematic22_start:
// camera on, wait 400, then cinematic22 names cinematic22_skip as its second command), and in co-op the skip starts
// as soon as both players have pressed, the bots at once. Fast-forwarded, bespin_platform's cin22 hands Tavion her
// next navgoal before she has reached the last one; her straight walk to it crosses the pit, she drops in, never
// reaches it, and the cutscene never ends (bug bespin_platform-cutscene-stuck). So a skip that began without a
// script runs the script once the cutscene names it, while the skip and the camera still go on: as if the
// players had pressed a moment later. A skip that began with a script, single player and a skip already stopped
// are left as they were.

typedef struct {
	int	bare;		// the skip going on began with no skip script named
	int	due;		// the cutscene has named one since: run it (the next frame)
} coopSkip_t;

// a skip begins now; hasScript: the cutscene had named its skip script (the stock skip runs it)
void CoopSkip_Begin( coopSkip_t *s, int hasScript );
// the skip is over (stopped by a press, or the camera went off)
void CoopSkip_End( coopSkip_t *s );
// the cutscene has set its skip script; script: what it holds now ("" for none / NULL)
void CoopSkip_ScriptNamed( coopSkip_t *s, int skipping, int inCamera, const char *script );
// 1, once: run the named skip script now. A due script is dropped when the skip or the camera ended meanwhile.
int CoopSkip_TakeDue( coopSkip_t *s, int skipping, int inCamera );
