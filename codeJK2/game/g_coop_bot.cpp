// (the standard library first: the game headers define things it does not expect)
#include <queue>
#include <vector>
#include "g_headers.h"
#include "g_local.h"
#include "g_functions.h"
#include "g_navigator.h"
#include "g_coop.h"
#include "objectives.h"
#include "../../code/coop/coop_door.h"
#include "g_coop_botlinks.h"
#include "../../code/coop/coop_navmesh.h"
#include "../../code/coop/coop_jumpmodel.h"
#include "../../code/coop/coop_jumpmodel_eval.h"
#include "../../code/coop/coop_jumpsim.h"

// The coop test bot's body. It drives this machine's own player (entity 0) in place of a human, on the
// host and on the guest alike: walk to a point, look, fight what it sees, tap buttons, skip cutscenes.
// It decides nothing about where to go: an outside supervisor (tools/bot) reads the state file this
// writes, and sends console commands back through the command file.
//
//   bot_enable 1        the bot owns the player's input (default 0: nothing here runs)
//   bot_stateFile <f>   JSON state of this machine, rewritten every bot_stateMsec
//   bot_cmdFile <f>     when the file appears its text runs as console commands, then it is removed
//   bot_fight 1         shoot visible enemies in range
//   bot_skipcin 1       press use through cutscenes
//
// The usercmd is applied in the client (CL_CreateCmd -> game export Bot_UserCmd), so the view on screen
// follows the bot's aim.

extern bool		in_camera;
extern cvar_t	*g_skippingcin;
extern vec3_t	playerMins, playerMaxs;
extern CNavigator navigator;

static cvar_t	*bot_straightTrace;	// 1: bot_straight prints its legs frame by frame (STRACE)
static cvar_t	*bot_pitGuard;		// test only: 0 lets the bot walk into pits (to test what a fall does)
static cvar_t	*bot_mesh;			// 0: no route over the navigation mesh when the waypoints have none; 2: the mesh's only (a test)
static cvar_t	*bot_aim, *bot_navCosts, *bot_deadPress, *bot_enable, *bot_stateFile, *bot_stateMsec, *bot_cmdFile, *bot_fight, *bot_skipcin, *bot_fightRange, *bot_crusherAway;

#define BOT_GOAL_NONE		0
#define BOT_GOAL_MOVING		1
#define BOT_GOAL_ARRIVED	2
#define BOT_GOAL_STUCK		3
#define BOT_GOAL_NOPATH		4		// the waypoints do not connect us to the goal: no point in pushing at a wall
#define BOT_GOAL_BLOCKED	5		// a door we cannot open closes every route: we wait in front of it
#define BOT_MAX_PATH		256
#define BOT_LINK_START		-2		// pathLink: the first hop, measured from where the bot stood off the graph
#define BOT_MAX_STARTS		8
#define BOT_HOP_MS			5000	// a link not crossed in this long has failed
static const char *botGoalNames[] = { "none", "moving", "arrived", "stuck", "unreachable", "blocked" };

static struct {
	// goal
	int			goalStatus;
	vec3_t		goal;
	float		goalRadius;
	int			goalNode;			// nearest waypoint to the goal, NODE_NONE: go straight
	int			goalSetTime;
	vec3_t		progressFrom;		// where we were at progressTime (stuck detection)
	int			progressTime;
	int			hops;				// waypoints passed on the way
	char		how[16];			// "direct" / "nav": how the current step is steered
	int			path[BOT_MAX_PATH];	// waypoints from here to the goal, in order
	int			pathLink[BOT_MAX_PATH];	// the extra link (g_coop_botlinks) that reaches path[k]; -1 a graph link
	int			pathLen, pathAt;
	botLink_t	startLink;			// BOT_LINK_START: the hop measured from where we stood
	int			hopAt;				// the path index of the link hop under way, -1: none
	int			hopStart;			// when it began (the hop's clock: BOT_HOP_MS)
	int			hopPhase;			// 0 on the way to the takeoff, 1 past it (jump pressed), 2 off the ground
	float		hopStartZ;			// where it began (a drop is under way once we are lower)
	int			nextLookahead;
	int			nextPlan;			// no replanning before this time
	int			stallSince;			// when we last made real progress (unstick ladder)
	int			stallStep;
	qboolean	replan;				// plan again once alive: we died (the path is from the corpse) or got a goal while dead
	int			teleportBit;		// our EF_TELEPORT_BIT when last alive: a change is a teleport (setviewpos, a script)
	qboolean	deadSeen;			// this death was looked at (a pit fall)
	vec3_t		fallGoal;			// the goal we fell into a pit on the way to
	int			fallCount;			// how often in a row: BOT_FALLS_UNREACHABLE and the goal counts as unreachable
	int			fallTime;			// level.time of the last of them
	qboolean	fallExpired;		// the unreachable they made ran out and the goal was planned again
	vec3_t		lastOrigin;			// where we were last frame alive (a teleport moves us at once)
	vec3_t		lastGround;			// where we last stood (a pit fall went over the edge there)
	int			strafeUntil, strafeDir;
	int			faceMoveUntil;		// look where we walk even with an enemy in sight (pressing use on a door)
	int			blockNum;			// what is in our way, ENTITYNUM_NONE
	const char	*blockKind;			// "door", "wall", "ledge", "low ceiling", "gap", "client", "other"
	coopProbeKind_t	probeKind;		// what of the level's own the look-ahead saw (blockNum ENTITYNUM_WORLD)
	qboolean	pathPit;			// a pit on the path's next stretch (Bot_PitAlong): no walking on
	vec3_t		steerDir;			// the way the path goes from here: a move this way is checked along the path
	int			pitSince;			// the pit guard has held the bot since (0: it does not)
	int			pitReplans;			// planned again for a pit, this goal
	int			pitToldAt, pitJumpToldAt;
	float		groundZ;			// the floor under the bot when it last stood (where a fall is measured from)
	qboolean	hopEnemy;			// an enemy was about during the hop under way: its failure is not the link's
	int			lastEnemyTime;		// when the bot last had an enemy
	int			autoUseUntil;		// the bot's own use press (a door in its way), made only on what it may press
	int			blockDoor;			// the door (team master) that closes every route to the goal, ENTITYNUM_NONE
	int			blockDoorVerdict;
	int			blockDoorTold;		// the door we last reported, so it is said once
	vec3_t		blockStop;			// the last waypoint before that door: where we wait
	int			nextProbe;
	int			nextCrusherCheck;	// the route's next waypoints in an awake crusher's reach: plan again (not before)
	int			crusherTold, crusherToldAt;	// the crusher we last said we keep away from, and when (said once in 5 s)
	int			yieldFrom, yieldOffUntil;	// turning away from a crusher in our way since; not again before (no way round)
	int			fightSince, fightEnemy;	// how long we have stood fighting this one
	// look
	qboolean	lookSet;
	vec3_t		look;
	// taps: button held until time
	int			tapButtons[4];
	int			tapUntil[4];
	int			jumpUntil;
	int			crouchUntil;
	int			weapon;				// 0: leave it
	qboolean	weaponForced;		// bot_weapon chose it, the bot does not pick
	// fight
	int			enemy;				// entity we shoot at, ENTITYNUM_NONE
	int			shots;
	// the command the client picks up
	qboolean	cmdValid;
	vec3_t		cmdAngles;			// world view angles
	int			cmdForward, cmdRight, cmdUp, cmdButtons;
	// files
	int			nextStateTime, nextCmdTime;
	int			seq;
	char		lastEvent[256];		// a stuck event naming a door runs to ~160 characters
} bot;

// Links of the waypoint graph this bot got stuck on: each count makes the link dearer for the planner, a
// walk across it lowers the count again. The supervisor keeps them per map (bot_badlink) between runs.
#define BOT_MAX_BADLINKS	128
#define BOT_BADLINK_COST	400.0f		// per count, a count stops at 10
static struct {
	short		from, to;
	byte		count;
	int			stuckTime;			// level.time the bot last got stuck on it
	int			fallUntil;			// we fell into a pit on it: closed until then, this session only (never saved)
} botBadLinks[BOT_MAX_BADLINKS];
#define BOT_LINK_CLOSED_MS	60000		// a link at the top count is closed this long after it last held us (a locked door)
static int		botNumBadLinks;
static qboolean	botLinksLoaded;			// the supervisor has sent this map's memory (or said there is none)
static qboolean	botMoveLinksLoaded;		// the same for the extra links' memory (bot_link); "moveLinksLoaded" in the state

// learning walks: from the last waypoint reached to the next, what the bot did on the way
static struct {
	int			from;			// the last waypoint reached, -1: none (start, teleport, death)
	int			since;
	float		maxMove;		// the largest single-frame move
	float		fromZ, minZ;
	qboolean	crouched, jumped, died, rode;
	vec3_t		last;
	int			teleportBit;
} botWalk;

#define BOT_SWITCH_RETRY_MS		60000		// a failed try's wait; each further failure doubles it (up to 8 minutes)
#define BOT_SWITCH_START		192.0f		// the press starts when the door on the path is this close
#define BOT_SWITCH_AT_DOOR		32.0f		// no spot to press from: a failure only this close to the door (from
											// farther, looked for again on the way)
#define BOT_SWITCH_LOOK_MS		500			// a lookup that found no switch or no spot: not made again before
#define BOT_SWITCH_WALK_MS		8000		// to get into the switch's box
#define BOT_SWITCH_SPOTS		64
#define BOT_SWITCH_CANDS		8
#define BOT_SWITCH_AT_SPOT		8.0f		// pressing starts this close to the spot looked at
#define BOT_SWITCH_TAP_MS		100
#define BOT_SWITCH_OPENS		3			// a door opened this often for one goal is not pressed again for it: a
											// wait-0 trigger may fire again and send a toggle door back
static int		botSwitchFailedAt[MAX_GENTITIES];	// by door (team master): level.time + 1 of a try that left it shut
static byte		botSwitchFails[MAX_GENTITIES];		// tries that left it shut, this level
static byte		botSwitchOpens[MAX_GENTITIES];		// opens by its switch for this goal
static struct { int door, at; } botSwitchLook;		// the last lookup that found nothing to press from, and when
static struct {
	qboolean	active;
	int			door, trig;
	int			phase;				// 0 walking into the switch's box, 1 pressing
	int			since, nextPress, giveUpAt;
	int			goneAt;				// its trigger went (a trigger_once fired) or was switched off: when
	int			pressMs;			// how long to press before giving up: the trigger's own wait, and 2 s
	vec3_t		spot, look;
} botSwitch;

// the press is over (a new goal or route, a stop, a death): and its use tap with it
static void Bot_SwitchDrop( void ) {
	if ( botSwitch.active && bot.tapButtons[3] == BUTTON_USE ) {
		bot.tapUntil[3] = 0;
	}
	botSwitch.active = qfalse;
}

static int Bot_BadLink( int from, int to, qboolean add ) {
	for ( int i = 0; i < botNumBadLinks; i++ ) {
		if ( botBadLinks[i].from == from && botBadLinks[i].to == to ) {
			return i;
		}
	}
	if ( !add || botNumBadLinks >= BOT_MAX_BADLINKS ) {
		return -1;
	}
	botBadLinks[botNumBadLinks].from = (short)from;
	botBadLinks[botNumBadLinks].to = (short)to;
	botBadLinks[botNumBadLinks].count = 0;
	botBadLinks[botNumBadLinks].stuckTime = -BOT_LINK_CLOSED_MS;
	botBadLinks[botNumBadLinks].fallUntil = 0;
	return botNumBadLinks++;
}

static void Bot_NoteLink( int from, int to, int delta ) {
	if ( from < 0 || to < 0 || from == to ) {
		return;
	}
	const int i = Bot_BadLink( from, to, (qboolean)( delta > 0 ) );
	if ( i < 0 ) {
		return;
	}
	int count = botBadLinks[i].count + delta;
	botBadLinks[i].count = (byte)( count < 0 ? 0 : count > 10 ? 10 : count );
	if ( delta > 0 ) {
		botBadLinks[i].stuckTime = level.time;
	}
}

static qboolean	botFallOpen;			// Bot_Plan: the links we fell off count as open (they were the only way on)

static qboolean Bot_LinkClosed( int from, int to ) {
	const int i = Bot_BadLink( from, to, qfalse );
	return (qboolean)( i >= 0 && ( ( botBadLinks[i].count >= 10 && level.time - botBadLinks[i].stuckTime < BOT_LINK_CLOSED_MS )
		|| ( !botFallOpen && botBadLinks[i].fallUntil && level.time < botBadLinks[i].fallUntil ) ) );
}

static qboolean Bot_AnyFallClosed( void ) {
	for ( int i = 0; i < botNumBadLinks; i++ ) {
		if ( botBadLinks[i].fallUntil && level.time < botBadLinks[i].fallUntil ) {
			return qtrue;
		}
	}
	return qfalse;
}

// where our hits land on the target's body (0 feet .. 1 top of its box), per weapon: measuring the aim
static int botHits[WP_NUM_WEAPONS][4];		// legs (< .45), body, head (> .8), shots fired

void G_CoopBotNoteShot( const gentity_t *ent ) {
	if ( bot_enable && bot_enable->integer && ent == &g_entities[0] && ent->client
		&& ent->client->ps.weapon >= 0 && ent->client->ps.weapon < WP_NUM_WEAPONS ) {
		botHits[ent->client->ps.weapon][3]++;
	}
}

void G_CoopBotNoteHit( const gentity_t *targ, const gentity_t *attacker, const vec3_t point ) {
	if ( !bot_enable || !bot_enable->integer || attacker != &g_entities[0] || !targ || !targ->client || targ == attacker || !point ) {
		return;
	}
	const float height = targ->absmax[2] - targ->absmin[2];
	if ( height < 8 ) {
		return;
	}
	const float at = ( point[2] - targ->absmin[2] ) / height;
	const int weapon = attacker->client ? attacker->client->ps.weapon : 0;
	if ( weapon >= 0 && weapon < WP_NUM_WEAPONS ) {
		botHits[weapon][at < 0.45f ? 0 : at > 0.8f ? 2 : 1]++;
	}
}

static void Bot_Event( const char *fmt, ... ) {
	va_list ap;
	va_start( ap, fmt );
	Q_vsnprintf( bot.lastEvent, sizeof( bot.lastEvent ), fmt, ap );
	va_end( ap );
	gi.Printf( "BOT: %s\n", bot.lastEvent );
}

static void Bot_RideClear( void );
static void Bot_StraightClear( void );

// ---------------------------------------------------------------- the navigation mesh
// Where the waypoints have no route (none on the level, pieces they do not join), the way over the level's
// navigation mesh (g_coop_nav.cpp: Recast & Detour, doors open, the player's box off the walls): its corners walked
// one by one, a later one taken at once when a walk gets there. Walks only (and crouches): no drops, jumps or lifts.
#define BOT_MESH_MAX		512			// corners (every crossing into another polygon is one)
#define BOT_MESH_LOOK		8			// corners ahead a walk is tried to
#define BOT_MESH_REACHED	32.0f
static struct {
	int				num, at;
	vec3_t			pts[BOT_MESH_MAX];	// origins (the mesh is at the feet)
	unsigned char	area[BOT_MESH_MAX];	// COOPNAV_AREA_* of the stretch from each corner on
	qboolean		more;				// cut short (too long for once): planned again at its end
	qboolean		waitBuild;			// no route while the mesh was building: planned again once it is ready
	int				nextLook;
	vec3_t			toldGoal;			// the goal the last plan went over the mesh to (said once, not on each plan)
} botMesh;

static void Bot_MeshClear( void ) {
	botMesh.num = botMesh.at = 0;
	botMesh.more = qfalse;
	botMesh.waitBuild = qfalse;
	botMesh.nextLook = 0;
}

static void Bot_JumpsInit( void );

void G_CoopBotInit( void ) {
	bot_enable = gi.cvar( "bot_enable", "0", 0 );
	bot_deadPress = gi.cvar( "bot_deadPress", "1", 0 );
	bot_navCosts = gi.cvar( "bot_navCosts", "1", 0 );
	bot_crusherAway = gi.cvar( "bot_crusherAway", "1", 0 );
	bot_aim = gi.cvar( "bot_aim", "1", 0 );		// 0: the first aim (eye to belt, fire within 5 degrees), to compare
	bot_stateFile = gi.cvar( "bot_stateFile", "", 0 );
	bot_stateMsec = gi.cvar( "bot_stateMsec", "250", 0 );
	bot_cmdFile = gi.cvar( "bot_cmdFile", "", 0 );
	bot_fight = gi.cvar( "bot_fight", "1", 0 );
	bot_fightRange = gi.cvar( "bot_fightRange", "1200", 0 );
	bot_skipcin = gi.cvar( "bot_skipcin", "1", 0 );
	bot_pitGuard = gi.cvar( "bot_pitGuard", "1", 0 );
	bot_straightTrace = gi.cvar( "bot_straightTrace", "0", 0 );
	bot_mesh = gi.cvar( "bot_mesh", "1", 0 );
	Bot_JumpsInit();
	memset( &bot, 0, sizeof( bot ) );
	Bot_MeshClear();
	Bot_RideClear();
	Bot_StraightClear();
	bot.hopAt = -1;
	bot.enemy = ENTITYNUM_NONE;
	bot.blockDoor = bot.blockDoorTold = ENTITYNUM_NONE;
	bot.goalNode = NODE_NONE;
	bot.blockNum = ENTITYNUM_NONE;
	bot.fightEnemy = ENTITYNUM_NONE;
	botNumBadLinks = 0;
	botLinksLoaded = qfalse;
	botMoveLinksLoaded = qfalse;
	botWalk.from = -1;
	memset( botHits, 0, sizeof( botHits ) );
	memset( &botSwitch, 0, sizeof( botSwitch ) );
	memset( botSwitchFailedAt, 0, sizeof( botSwitchFailedAt ) );		// level.time starts again on each level
	memset( botSwitchFails, 0, sizeof( botSwitchFails ) );
	memset( botSwitchOpens, 0, sizeof( botSwitchOpens ) );
	botSwitchLook.door = ENTITYNUM_NONE;
}

static qboolean Bot_On( void ) {
	return (qboolean)( bot_enable && bot_enable->integer && g_entities[0].inuse && g_entities[0].client );
}

qboolean G_CoopBotOn( void ) {
	return Bot_On();
}

// ---------------------------------------------------------------- navigation
// The map's waypoint graph (the one NPCs use) is searched for a whole route once, when the goal is set
// or after we were pushed off it. The bot then walks it node by node and never asks "which hop next",
// so it cannot flip between two nodes. No route: the way over the navigation mesh (Bot_PlanMesh), and with none
// there either the goal is reported unreachable at once.

// ---------------------------------------------------------------- doors
// Every door (team master, both halves in one box) with what this player can do about it now. Rebuilt on every
// plan and state write, never kept: a door a script or the partner opens must reopen its links at once.
#define BOT_MAX_DOORS		128
#define BOT_DOOR_MOVING_COST	200.0f
static struct {
	int			num;
	vec3_t		mins, maxs;
	int			moverState;		// from where it stands: 0 at pos1, 1 at pos2, 2 between (the guest's moverState is not sent)
	coopDoorVerdict_t verdict;
} botDoors[BOT_MAX_DOORS];
static int		botNumDoors;

// the gap between two boxes (0: they touch or overlap)
static float Bot_BoxGap( const vec3_t aMins, const vec3_t aMaxs, const vec3_t bMins, const vec3_t bMaxs ) {
	float sq = 0;
	for ( int k = 0; k < 3; k++ ) {
		const float d = aMins[k] > bMaxs[k] ? aMins[k] - bMaxs[k] : bMins[k] > aMaxs[k] ? bMins[k] - aMaxs[k] : 0;
		sq += d * d;
	}
	return (float)sqrt( sq );
}

static qboolean Bot_HasDoorTrigger( const gentity_t *master, const vec3_t mins, const vec3_t maxs ) {
	for ( int i = 0; i < globals.num_entities; i++ ) {
		const gentity_t *t = &g_entities[i];
		if ( !t->inuse || !t->classname ) {
			continue;
		}
		if ( t->owner == master && !Q_stricmp( t->classname, "trigger_door" ) ) {
			return qtrue;
		}
		// a walk-in trigger next to the door that fires it (G_FindDoorTrigger accepts any trigger targeting it); a
		// use-button one is a switch (Bot_FindDoorSwitch), never a walk-in one
		if ( master->targetname && ( t->contents & CONTENTS_TRIGGER )
			&& ( !Q_stricmp( t->classname, "trigger_multiple" ) || !Q_stricmp( t->classname, "trigger_once" ) )
			&& ( ( t->target && !Q_stricmp( t->target, master->targetname ) ) || ( t->target2 && !Q_stricmp( t->target2, master->targetname ) ) )
			&& CoopDoor_WalkInTrigger( t->spawnflags, ( t->svFlags & SVF_INACTIVE ) ? 1 : 0, Bot_BoxGap( t->absmin, t->absmax, mins, maxs ) ) ) {
			return qtrue;
		}
	}
	// the rule SP_func_door spawns the trigger by (a replica may not have spawned its own)
	return (qboolean)( ( master->spawnflags & COOP_MOVER_LOCKED ) || !( master->targetname || master->health
		|| ( master->spawnflags & ( COOP_MOVER_PLAYER_USE | COOP_MOVER_FORCE_ACTIVATE ) ) ) );
}

// ---------------------------------------------------------------- door switches
// A door only something elsewhere opens, with a use switch by it (CoopDoor_PickSwitch): the bot walks into the
// switch's box, faces it, presses use and goes on once the door moves. A try that leaves the door shut is not made
// again for a minute: the door is then fired-only as before.
// the triggers whose use press fires the door (target or target2 names it, or a target_relay that does), the ones
// to try first first (CoopDoor_RankSwitches); relay: the relay's name, or NULL. Returns how many (at most max; out
// NULL: all of them, none written).
static int Bot_FindDoorSwitches( const gentity_t *master, const vec3_t mins, const vec3_t maxs, int *out, const char **relay, int max ) {
	if ( !master->targetname || !master->targetname[0] ) {
		return 0;
	}
	static coopDoorSwitch_t cand[32];
	static int candNum[32];
	static const char *candRelay[32];
	int n = 0;
	for ( int i = MAX_CLIENTS; i < globals.num_entities && n < 32; i++ ) {
		const gentity_t *t = &g_entities[i];
		if ( !t->inuse || !t->classname || ( Q_stricmp( t->classname, "trigger_multiple" ) && Q_stricmp( t->classname, "trigger_once" ) )
			|| !( t->spawnflags & 4 ) ) {
			continue;
		}
		if ( t->NPC_targetname && t->NPC_targetname[0] && !( t->spawnflags & 1 ) ) {
			continue;			// fires for one NPC only
		}
		if ( t->noDamageTeam && t->noDamageTeam != TEAM_PLAYER ) {
			continue;			// fires for another team only (Touch_Multi)
		}
		int direct = 0;
		const char *via = NULL;
		const char *names[2] = { t->target, t->target2 };
		for ( int k = 0; k < 2; k++ ) {
			if ( !names[k] || !names[k][0] ) {
				continue;
			}
			if ( !Q_stricmp( names[k], master->targetname ) ) {
				direct = 1;
				continue;
			}
			for ( gentity_t *r = G_Find( NULL, FOFS( targetname ), names[k] ); r; r = G_Find( r, FOFS( targetname ), names[k] ) ) {
				if ( r->classname && !Q_stricmp( r->classname, "target_relay" ) && r->target && !Q_stricmp( r->target, master->targetname ) ) {
					via = r->targetname;
				}
			}
		}
		if ( !direct && !via ) {
			continue;
		}
		VectorCopy( t->absmin, cand[n].mins );
		VectorCopy( t->absmax, cand[n].maxs );
		cand[n].spawnflags = t->spawnflags;
		cand[n].inactive = ( ( t->svFlags & SVF_INACTIVE ) || !( t->contents & CONTENTS_TRIGGER )
			|| ( ( t->spawnflags & 2 ) && VectorLength( t->movedir ) < 0.5f ) ) ? 1 : 0;	// FACING with no angle: never fires
		cand[n].viaRelay = direct ? 0 : 1;
		candNum[n] = i;
		candRelay[n] = direct ? NULL : via;
		n++;
	}
	int order[32];
	const int m = CoopDoor_RankSwitches( mins, maxs, cand, n, order );
	if ( !out ) {
		return m;				// how many only
	}
	int k = 0;
	for ( ; k < m && k < max; k++ ) {
		out[k] = candNum[order[k]];
		if ( relay ) {
			relay[k] = candRelay[order[k]];
		}
	}
	return k;
}

static int Bot_SwitchRetryMs( int door ) {
	const int extra = botSwitchFails[door] > 1 ? botSwitchFails[door] - 1 : 0;
	return BOT_SWITCH_RETRY_MS << ( extra < 3 ? extra : 3 );
}

static qboolean Bot_SwitchMayTry( int door ) {
	if ( botSwitchOpens[door] >= BOT_SWITCH_OPENS ) {
		return qfalse;
	}
	return (qboolean)( !botSwitchFailedAt[door] || level.time - ( botSwitchFailedAt[door] - 1 ) >= Bot_SwitchRetryMs( door )
		|| level.time < botSwitchFailedAt[door] - 1 );
}

static void Bot_ScanDoors( gentity_t *self ) {
	botNumDoors = 0;
	for ( int i = MAX_CLIENTS; i < globals.num_entities && botNumDoors < BOT_MAX_DOORS; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || ( ent->flags & FL_TEAMSLAVE ) || !ent->classname || Q_stricmp( ent->classname, "func_door" ) ) {
			continue;
		}
		VectorCopy( ent->absmin, botDoors[botNumDoors].mins );
		VectorCopy( ent->absmax, botDoors[botNumDoors].maxs );
		for ( gentity_t *part = ent->teamchain; part; part = part->teamchain ) {
			AddPointToBounds( part->absmin, botDoors[botNumDoors].mins, botDoors[botNumDoors].maxs );
			AddPointToBounds( part->absmax, botDoors[botNumDoors].mins, botDoors[botNumDoors].maxs );
		}
		coopDoorInput_t in = {};
		in.spawnflags = ent->spawnflags;
		in.svFlags = ent->svFlags;
		in.moverState = Distance( ent->currentOrigin, ent->pos1 ) < 1 ? 0 : Distance( ent->currentOrigin, ent->pos2 ) < 1 ? 1 : 2;
		in.startOpen = ent->spawnflags & 1;
		in.hasTouchTrigger = Bot_HasDoorTrigger( ent, botDoors[botNumDoors].mins, botDoors[botNumDoors].maxs );
		in.health = ent->takedamage ? ent->health : 0;
		in.hasGoodieKey = self->client->ps.inventory[INV_GOODIE_KEY] > 0;
		in.canForcePush = 0;		// the bot uses no Force yet (plan 4): a Force door is one it cannot open
		botDoors[botNumDoors].num = i;
		botDoors[botNumDoors].moverState = in.moverState;
		botDoors[botNumDoors].verdict = CoopDoor_Verdict( &in );
		if ( botDoors[botNumDoors].verdict == COOP_DOOR_FIRED_ONLY
			&& ( ( botSwitch.active && botSwitch.door == i ) || ( Bot_SwitchMayTry( i )
				&& Bot_FindDoorSwitches( ent, botDoors[botNumDoors].mins, botDoors[botNumDoors].maxs, NULL, NULL, 0 ) > 0 ) ) ) {
			in.hasSwitch = 1;
			botDoors[botNumDoors].verdict = CoopDoor_Verdict( &in );
		}
		botNumDoors++;
	}
}

// the segment a->b passes through the box (slab test)
static qboolean Bot_SegmentHitsBox( const vec3_t a, const vec3_t b, const vec3_t mins, const vec3_t maxs ) {
	float t0 = 0, t1 = 1;
	for ( int k = 0; k < 3; k++ ) {
		const float d = b[k] - a[k];
		if ( fabs( d ) < 0.001f ) {
			if ( a[k] < mins[k] || a[k] > maxs[k] ) {
				return qfalse;
			}
			continue;
		}
		float lo = ( mins[k] - a[k] ) / d, hi = ( maxs[k] - a[k] ) / d;
		if ( lo > hi ) {
			const float t = lo; lo = hi; hi = t;
		}
		t0 = lo > t0 ? lo : t0;
		t1 = hi < t1 ? hi : t1;
		if ( t0 > t1 ) {
			return qfalse;
		}
	}
	return qtrue;
}

// the door (index into botDoors) standing on the link a->b, -1: none; with several (an airlock) one we cannot
// open comes first. Only a hair of margin: a node next to a door is not behind it.
static int Bot_DoorOnLink( const vec3_t a, const vec3_t b ) {
	int found = -1;
	for ( int d = 0; d < botNumDoors; d++ ) {
		vec3_t mins, maxs;
		VectorSet( mins, botDoors[d].mins[0] - 2, botDoors[d].mins[1] - 2, botDoors[d].mins[2] - 2 );
		VectorSet( maxs, botDoors[d].maxs[0] + 2, botDoors[d].maxs[1] + 2, botDoors[d].maxs[2] + 2 );
		if ( Bot_SegmentHitsBox( a, b, mins, maxs ) ) {
			if ( !CoopDoor_Passable( botDoors[d].verdict ) ) {
				return d;
			}
			if ( found < 0 ) {
				found = d;
			}
		}
	}
	return found;
}

// (mask: what blocks the walk; MASK_PLAYERSOLID & ~CONTENTS_BODY looks past the partner standing in the way)
static qboolean Bot_ClearWalk( gentity_t *self, const vec3_t from, const vec3_t to, int mask = MASK_PLAYERSOLID ) {
	trace_t tr;
	vec3_t mins, a, b;
	VectorCopy( playerMins, mins );
	mins[2] += 18;		// steps
	VectorCopy( from, a );
	VectorCopy( to, b );
	gi.trace( &tr, a, mins, playerMaxs, b, self->s.number, mask, G2_NOCOLLIDE, 0 );
	if ( tr.fraction < 0.98f || tr.startsolid ) {
		return qfalse;
	}
	// and floor all along the way, every 16 units at most and at the end: no walk or corner cut over a drop because the
	// air is clear (three samples missed kejim_post's core pit). The floor is looked for under a footprint a little
	// smaller than the player's box: where it finds some, the player stands.
	const float flat = (float)sqrt( DistanceHorizontalSquared( a, b ) );
	int n = (int)ceil( flat / 16 );
	n = n < 1 ? 1 : n > 128 ? 128 : n;
	const vec3_t fmins = { -12, -12, 0 }, fmaxs = { 12, 12, 1 };
	for ( int k = 1; k <= n; k++ ) {
		vec3_t at, down;
		VectorSubtract( b, a, at );
		VectorMA( a, (float)k / n, at, at );
		VectorCopy( at, down );
		down[2] -= 96;
		gi.trace( &tr, at, fmins, fmaxs, down, self->s.number, MASK_PLAYERSOLID | MASK_WATER, G2_NOCOLLIDE, 0 );
		if ( tr.fraction >= 1.0f && !tr.startsolid ) {
			return qfalse;
		}
	}
	return qtrue;
}

// ---------------------------------------------------------------- the pit guard
// A walk never goes over a pit (no floor within a hurting fall), only a planned drop or jump does. kejim_post's core
// pit: a walk ran over it, then a jump at its edge and a fight's sidestep did. The guard looks along the path (round
// its bends), stops a move on the ground toward a pit and a jump that lands in one, and in the air pulls back.
#define BOT_PIT_SPACING		8.0f
#define BOT_PIT_WITHIN		48.0f			// a pit this near stops the move
#define BOT_PIT_LOOK		( BOT_PIT_WITHIN + COOP_MOVE_RUN_GAP + 16 )	// and the far side of a gap a run clears
#define BOT_PIT_SAMPLES		16

// floor under a footprint at `at` (an origin's height) within a hurting fall; water is floor
static qboolean Bot_FloorUnder( gentity_t *self, const vec3_t at, float *z ) {
	const vec3_t fmins = { -12, -12, 0 }, fmaxs = { 12, 12, 1 };
	vec3_t down;
	VectorCopy( at, down );
	down[2] -= COOP_MOVE_HURT_DROP + 64 - playerMins[2];
	trace_t tr;
	gi.trace( &tr, at, fmins, fmaxs, down, self->s.number, MASK_PLAYERSOLID | MASK_WATER, G2_NOCOLLIDE, 0 );
	*z = tr.startsolid ? at[2] + playerMins[2] : tr.endpos[2];
	return (qboolean)( tr.startsolid || tr.fraction < 1.0f );
}

// a pit along the way from the bot through way[0..ways-1] (CoopMove_PitAhead), walked at the floor's height: the
// way's points give the direction only (a steer point may be a lift's top far above). A wall or a railing on the way
// ends the look there: a walk does not get past it.
static qboolean Bot_PitAlong( gentity_t *self, const vec3_t *way, int ways ) {
	int has[BOT_PIT_SAMPLES];
	float z[BOT_PIT_SAMPLES];
	int n = 0;
	has[n] = Bot_FloorUnder( self, self->currentOrigin, &z[n] );
	float floor = has[n] ? z[n] : self->currentOrigin[2] + playerMins[2];
	n++;
	vec3_t from, mins;
	VectorCopy( self->currentOrigin, from );
	VectorCopy( playerMins, mins );
	mins[2] += COOP_MOVE_STEP;
	float walked = 0;
	for ( int w = 0; w < ways && n < BOT_PIT_SAMPLES && walked < BOT_PIT_LOOK; w++ ) {
		vec3_t to;
		VectorSet( to, way[w][0], way[w][1], from[2] );
		const float len = (float)sqrt( DistanceHorizontalSquared( from, to ) );
		if ( len < 1 ) {
			continue;
		}
		trace_t tr;
		gi.trace( &tr, from, mins, playerMaxs, to, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
		const float reach = tr.startsolid ? 0 : tr.fraction * len;
		while ( n < BOT_PIT_SAMPLES && n * BOT_PIT_SPACING - walked <= reach && n * BOT_PIT_SPACING <= BOT_PIT_LOOK ) {
			vec3_t at;
			VectorSubtract( to, from, at );
			VectorMA( from, ( n * BOT_PIT_SPACING - walked ) / len, at, at );
			at[2] = floor - playerMins[2] + COOP_MOVE_STEP;		// a step above the last floor: stairs up and down
			has[n] = Bot_FloorUnder( self, at, &z[n] );
			if ( has[n] ) {
				floor = z[n];
			}
			n++;
		}
		if ( reach < len - 1 ) {
			break;						// a wall or a railing: no further
		}
		walked += len;
		VectorCopy( to, from );
	}
	return (qboolean)CoopMove_PitAhead( has, z, n, BOT_PIT_SPACING, BOT_PIT_WITHIN );
}

static qboolean Bot_PitStraight( gentity_t *self, const vec3_t dir ) {
	vec3_t to;
	VectorMA( self->currentOrigin, BOT_PIT_LOOK, dir, to );
	return Bot_PitAlong( self, &to, 1 );
}

// where a body at the bot's place flying at vel comes down (the bot's box, gravity; a wall stops it sideways):
// qtrue when it falls a hurting fall below fromZ (a floor) - a pit
static qboolean Bot_LandsInPit( gentity_t *self, const vec3_t vel, float fromZ ) {
	vec3_t p, v;
	VectorCopy( self->currentOrigin, p );
	VectorCopy( vel, v );
	const float dt = 0.05f;
	for ( int i = 0; i < 40; i++ ) {
		v[2] -= COOP_MOVE_GRAVITY * dt;
		vec3_t np;
		VectorMA( p, dt, v, np );
		trace_t tr;
		gi.trace( &tr, p, playerMins, playerMaxs, np, self->s.number, MASK_PLAYERSOLID | MASK_WATER, G2_NOCOLLIDE, 0 );
		if ( tr.startsolid ) {
			return qfalse;				// cannot tell
		}
		VectorCopy( tr.endpos, p );
		if ( tr.fraction < 1.0f ) {
			if ( tr.plane.normal[2] > 0.7f || ( tr.contents & MASK_WATER ) ) {
				return (qboolean)( fromZ - ( p[2] + playerMins[2] ) > COOP_MOVE_HURT_DROP );
			}
			if ( tr.plane.normal[2] < -0.7f ) {
				v[2] = 0;				// a ceiling
			} else {
				v[0] = v[1] = 0;		// a wall: down along it
			}
		}
		if ( fromZ - ( p[2] + playerMins[2] ) > COOP_MOVE_HURT_DROP + 64 ) {
			return qtrue;
		}
	}
	return qfalse;
}

// ---------------------------------------------------------------- pressing use by itself
// What a use press fires here may be pressed by the bot itself (CoopMove_AutoUseOk): a door, or a thing that opens
// doors only or nothing. A route's use step presses anything. kejim_post's code wheels are use triggers firing
// func_usables: a stray press while passing turned one and the code was wrong.
static qboolean Bot_UseOk( const gentity_t *ent ) {
	const qboolean isDoor = (qboolean)( ent->classname && !Q_stricmp( ent->classname, "func_door" ) );
	const char *names[2] = { ent->target, ent->target2 };		// both fire on a use (G_UseTargets, trigger_cleared_fire)
	const qboolean hasTarget = (qboolean)( ( names[0] && names[0][0] ) || ( names[1] && names[1][0] ) );
	const qboolean hasScript = (qboolean)( ent->behaviorSet[BSET_USE] && ent->behaviorSet[BSET_USE][0] );
	qboolean onlyDoors = qfalse;
	if ( hasTarget ) {
		onlyDoors = qtrue;
		qboolean any = qfalse;
		for ( int k = 0; k < 2; k++ ) {
			if ( !names[k] || !names[k][0] ) {
				continue;
			}
			for ( gentity_t *t = G_Find( NULL, FOFS( targetname ), names[k] ); t; t = G_Find( t, FOFS( targetname ), names[k] ) ) {
				any = qtrue;
				if ( !t->classname || Q_stricmp( t->classname, "func_door" ) ) {
					onlyDoors = qfalse;
				}
			}
		}
		onlyDoors = (qboolean)( onlyDoors && any );
	}
	return (qboolean)CoopMove_AutoUseOk( isDoor, hasTarget, hasScript, onlyDoors );
}

// what a press of use with these view angles fires: the thing TryUse's trace meets (g_utils.cpp: the eye, 64 along
// the view) and every use-button trigger the bot stands in (Touch_Multi fires those on a held use)
static void Bot_EyePos( gentity_t *self, vec3_t eye );
static qboolean Bot_MayAutoUse( gentity_t *self, const vec3_t viewAngles ) {
	vec3_t eye, fwd, end;
	trace_t tr;
	Bot_EyePos( self, eye );
	AngleVectors( viewAngles, fwd, NULL, NULL );
	VectorMA( eye, 64, fwd, end );
	gi.trace( &tr, eye, vec3_origin, vec3_origin, end, self->s.number,
		MASK_OPAQUE | CONTENTS_SOLID | CONTENTS_BODY | CONTENTS_ITEM | CONTENTS_CORPSE, G2_NOCOLLIDE, 0 );
	if ( tr.fraction < 1.0f && tr.entityNum > 0 && tr.entityNum < ENTITYNUM_WORLD && !Bot_UseOk( &g_entities[tr.entityNum] ) ) {
		return qfalse;
	}
	gentity_t *touch[128];
	const int n = gi.EntitiesInBox( self->absmin, self->absmax, touch, 128 );
	for ( int i = 0; i < n; i++ ) {
		const gentity_t *e = touch[i];
		if ( e->classname && ( !Q_stricmp( e->classname, "trigger_multiple" ) || !Q_stricmp( e->classname, "trigger_once" ) )
			&& ( e->spawnflags & 4 ) && !Bot_UseOk( e ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

static int Bot_NearestNode( gentity_t *self, const vec3_t point, qboolean needClear ) {
	const int count = navigator.GetNumNodes();
	int best = NODE_NONE, bestAny = NODE_NONE;
	float bestDist = 1e12f, bestAnyDist = 1e12f;
	for ( int i = 0; i < count; i++ ) {
		vec3_t pos;
		navigator.GetNodePosition( i, pos );
		float d = DistanceSquared( pos, point );
		d += 9.0f * ( pos[2] - point[2] ) * ( pos[2] - point[2] );	// a node on another floor is not near
		if ( d < bestAnyDist ) {
			bestAnyDist = d;
			bestAny = i;
		}
		if ( d < bestDist && d < 900.0f * 900.0f && Bot_ClearWalk( self, point, pos ) ) {
			bestDist = d;
			best = i;
		}
	}
	return ( best != NODE_NONE || needClear ) ? best : bestAny;
}

// A waypoint in harm's way: inside an active trigger_hurt, where the world hurt our player lately, or in the reach of
// an awake hostile crusher (the AT-ST, Galak's mech: it steps onto a player in its way and crushes him; the one the
// revive keeps away from, g_coop_life.cpp)
#define BOT_DANGER_COST		1500.0f
#define BOT_FAILED_COST		800.0f		// a link the game marked as failed for its NPCs
static void Bot_MarkDanger( byte *danger, int count ) {
	gentity_t *hurts[64];
	int numHurts = 0;
	for ( int i = MAX_CLIENTS; i < globals.num_entities && numHurts < 64; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( ent->inuse && ent->classname && !Q_stricmp( ent->classname, "trigger_hurt" ) && ent->contents
			&& ent->damage > 0 && !( ent->NPC_targetname && ent->NPC_targetname[0] ) ) {
			hurts[numHurts++] = ent;		// as G_CoopSpotFree: on, hurts players
		}
	}
	for ( int n = 0; n < count; n++ ) {
		vec3_t pos;
		navigator.GetNodePosition( n, pos );
		danger[n] = (byte)( G_CoopNearDanger( pos ) || ( bot_crusherAway->integer && G_CoopNearCrusher( pos ) ) );
		for ( int h = 0; h < numHurts && !danger[n]; h++ ) {
			const gentity_t *hurt = hurts[h];
			danger[n] = (byte)( pos[0] > hurt->absmin[0] - 16 && pos[0] < hurt->absmax[0] + 16
				&& pos[1] > hurt->absmin[1] - 16 && pos[1] < hurt->absmax[1] + 16
				&& pos[2] > hurt->absmin[2] - 64 && pos[2] < hurt->absmax[2] + 24 );
		}
	}
}

// the awake crusher whose reach a walk from a to b passes through (looked at every 64 units), NULL none
static const gentity_t *Bot_CrusherOnWay( const vec3_t a, const vec3_t b ) {
	static int seenAt = -1;
	static qboolean any;
	if ( !bot_crusherAway->integer ) {
		return NULL;
	}
	if ( seenAt != level.time ) {		// a plan looks at every link: once a frame whether there is any crusher to look for
		seenAt = level.time;
		any = G_CoopAnyCrusherAwake();
	}
	if ( !any ) {
		return NULL;
	}
	const float len = Distance( a, b );
	const int steps = (int)( len / 64.0f ) + 1;
	for ( int k = 0; k <= steps; k++ ) {
		vec3_t p;
		const float f = (float)k / steps;
		for ( int i = 0; i < 3; i++ ) {
			p[i] = a[i] + f * ( b[i] - a[i] );
		}
		const gentity_t *c = G_CoopCrusherReaching( p );
		if ( c ) {
			return c;
		}
	}
	return NULL;
}

// What a link costs: its length, more for climbing and long drops, harm's way, links the game or our own
// memory knows to fail. Every extra is positive, so the search stays exact over these costs.
static float Bot_LinkCost( int from, int to, const vec3_t a, const vec3_t b, const byte *danger ) {
	float c = Distance( a, b );
	if ( !bot_navCosts->integer ) {
		return c;
	}
	const float rise = b[2] - a[2];
	if ( rise > 18 ) {
		c += 2.0f * rise;				// stairs and ramps are slow, ledges may need a jump
	} else if ( rise < -200 ) {
		c += 3.0f * ( -rise - 200 );	// a long drop hurts, and there is no way back
	}
	if ( danger[to] || Bot_CrusherOnWay( a, b ) ) {
		c += BOT_DANGER_COST;		// into harm's way, or past an awake crusher on the way (its ends out of its reach)
	}
	if ( navigator.EdgeFailed( from, to ) != -1 ) {
		c += BOT_FAILED_COST;
	}
	const int bad = Bot_BadLink( from, to, qfalse );
	if ( bad >= 0 ) {
		c += BOT_BADLINK_COST * botBadLinks[bad].count;
	}
	return c;
}

static int Bot_ForceLevel( const gentity_t *self ) {
	return self->client ? self->client->ps.forcePowerLevel[FP_LEVITATION] : 0;
}

static botLink_t *Bot_PathLink( int k ) {
	if ( k < 0 || k >= bot.pathLen ) {
		return NULL;
	}
	if ( bot.pathLink[k] == BOT_LINK_START ) {
		return &bot.startLink;
	}
	return bot.pathLink[k] >= 0 ? BotLinks_At( bot.pathLink[k] ) : NULL;
}

// the door standing on an extra link's way (by its takeoff), -1: none. A ride's own lift (a func_door) is no door.
static int Bot_DoorOnExtraLink( const vec3_t a, const botLink_t *l, const vec3_t b ) {
	int first = Bot_DoorOnLink( a, l->takeoff );
	int second = Bot_DoorOnLink( l->takeoff, b );
	if ( l->kind == COOP_LINK_RIDE ) {
		first = first >= 0 && botDoors[first].num == l->mover ? -1 : first;
		second = second >= 0 && botDoors[second].num == l->mover ? -1 : second;
	}
	if ( first >= 0 && !CoopDoor_Passable( botDoors[first].verdict ) ) {
		return first;
	}
	return second >= 0 ? second : first;
}

// ---------------------------------------------------------------- riding lifts
// A RIDE link hop, or bot_ride: wait at our stop until the lift rests there, get on its top, stand still while it
// moves, and once it has moved 32 and stood 500 ms, walk off. On the guest the lift is the host's replica: only its
// position is read (its moverState is not sent).
// What sets the lift off (its controls): a trigger wired to it (aiming at it, or at a target_scriptrunner whose script
// or parms name it, a hop or two on), else a use-button trigger by it (a call panel). A control is set off where the
// player stands: from the lift's top when it rests at our stop and has not gone (a script lift waits for its walk-in
// trigger or button: kejim_base's cell elevator), from beside it to call it back when it rests at the other stop.
// A control a script switched off is the lift's cycle still running: it comes back on when the lift may go again.
#define BOT_RIDE_CONTROLS	6
typedef struct {
	int			num;
	qboolean	use;			// USE_BUTTON: press use in it
	qboolean	facing;			// FACING: look along dir in it
	vec3_t		dir;
	int			misses;			// pressed and the lift did not go (cleared as it moves); BOT_RIDE_MISSES: left alone
} botRideControl_t;
#define BOT_RIDE_MISSES		3
#define BOT_RIDE_MAX_MS		90000	// a ride (a RIDE hop too) that has not ended by then fails
#define BOT_RIDE_CONTACTS	2000	// brush contact tests one look for a press spot may make

static struct {
	qboolean	active;
	qboolean	hop;			// a RIDE link (else bot_ride)
	int			mover;
	int			phase;			// 0 waiting for it, 1 getting on, 2 riding, 3 getting off
	int			phaseSince;
	int			boardStop;		// a link: 0 pos1, 1 pos2; bot_ride -1: any stop it rests at by our feet
	float		boardZ;			// the lift's z when we got on
	vec3_t		wait;			// where to stand before it comes
	vec3_t		off;			// where to walk once it stops
	vec3_t		lastOrigin;
	int			stillSince;		// the lift has not moved since
	int			nextUse;
	qboolean	still;			// this frame: stand still (waiting at the stop, riding)
	qboolean	usePress;		// the lift goes on use, or on a trigger aiming at it: press use by it
	int			speed;			// this frame: at most this move (0..127), 0 full
	botRideControl_t control[BOT_RIDE_CONTROLS];
	int			numControls;
	qboolean	wired;			// the controls are wired to the lift (else use-button triggers by it)
	int			press;			// the control being set off this frame, -1: none
	vec3_t		pressAt;		// where to stand for it
	coopRidePress_t pressState;	// its clock (CoopMove_RidePressStep)
	qboolean	pressOnLift;	// set off from the lift's top (a walk-in one: out of it again at once, the lift goes)
	int			pressUntil;		// after a press: leave the controls alone until then (the lift is on its way)
	int			comeSince;		// waiting for the lift since it last moved or a control came back on
	int			partnerAtSince;	// the partner stands at the lift resting at our stop since (0: not)
	qboolean	stepOffSet;		// we wait off the lift here (got off it for the partner's trip)
	vec3_t		stepOff;
	int			nextLevelLook;	// next look whether a walk gets to `off` from where we are
	int			rideSince;		// the ride began (BOT_RIDE_MAX_MS)
	qboolean	pickFailed;		// the last look found no control to set off from here (a use lift: use on it then)
	int			nextStepOffLook;	// no place off the lift was found: look again then
	qboolean	noStepOffTold;
} botRide;

static void Bot_RideClear( void ) {
	memset( &botRide, 0, sizeof( botRide ) );
	botRide.press = -1;
}

// the control to press (-1: none); its clock starts over
static void Bot_RideSetPress( int k, qboolean onLift ) {
	botRide.press = k;
	botRide.pressOnLift = onLift;
	CoopMove_RidePressBegin( &botRide.pressState, k >= 0 );
}

// ---------------------------------------------------------------- bot_straight
// One leg of the supervisor's walk map, straight from where the bot stands (the takeoff) to a landing point, off the
// waypoint graph and with no pit guard (a drop off a ledge too tall for a walk, a jump up, a run and a jump across a
// gap, a crouch through a vent). CoopMove_Straight* says when it jumps and when it ends; the partner in the line holds
// it (no pushing them off a ledge).
static struct {
	qboolean		active;
	int				mode;			// COOP_STRAIGHT_MODE_*
	vec3_t			target;			// the landing
	vec3_t			start;			// the takeoff
	vec3_t			runup;			// gap: back here first
	qboolean		hasRunup;		// gap: a run-up point given
	qboolean		toRunup;		// gap: on the way back to the run-up point
	qboolean		backForPartner;	// gap: that way back is for the partner in the line (their wait goes on)
	int				lastJump;		// level.time of the last jump (0: none)
	float			nearest;		// pressing on and getting no nearer across (jump mode: against the ledge): the
	int				movedAt;		// nearest it has been across since it last got 2 nearer, and when that was
	qboolean		waitTold;
	int				speed;			// this frame's move (0..127)
	coopStraight_t	s;
} botStraight;

static void Bot_StraightClear( void ) {
	memset( &botStraight, 0, sizeof( botStraight ) );
}

// Bot_ScriptNames answers, kept for the ride being set up (Bot_RideStart reads each script once)
#define BOT_SCRIPT_CACHE	32
static struct {
	char		script[MAX_QPATH];
	char		name[64];
	qboolean	found;
} botScriptCache[BOT_SCRIPT_CACHE];
static int botScriptCached;
static const char *botRideWords[] = { "waiting", "getting on", "riding", "getting off" };

// does the script name the entity (ICARUS keeps names as strings, each ending in a 0)
static qboolean Bot_ScriptNames( const char *script, const char *name ) {
	if ( !script || !script[0] || !name || !name[0] ) {
		return qfalse;
	}
	for ( int c = 0; c < botScriptCached; c++ ) {
		if ( !Q_stricmp( botScriptCache[c].script, script ) && !Q_stricmp( botScriptCache[c].name, name ) ) {
			return botScriptCache[c].found;
		}
	}
	char *buf = NULL;
	const long len = gi.FS_ReadFile( va( "scripts/%s.IBI", script ), (void **)&buf );
	const int n = (int)strlen( name );
	qboolean found = qfalse;
	for ( long i = 0; buf && i + n < len && !found; i++ ) {
		const char before = i ? buf[i - 1] : 0;
		found = (qboolean)( buf[i + n] == 0 && !Q_stricmpn( buf + i, name, n ) && !isalnum( (unsigned char)before ) && before != '_' );
	}
	if ( buf ) {
		gi.FS_FreeFile( buf );
	}
	if ( botScriptCached < BOT_SCRIPT_CACHE ) {
		Q_strncpyz( botScriptCache[botScriptCached].script, script, sizeof( botScriptCache[0].script ) );
		Q_strncpyz( botScriptCache[botScriptCached].name, name, sizeof( botScriptCache[0].name ) );
		botScriptCache[botScriptCached++].found = found;
	}
	return found;
}

// using `target` moves the lift: the lift by name, a target_scriptrunner whose parms or script name it, or something
// that uses on what does (depth hops)
static qboolean Bot_TargetMovesLift( const char *target, const gentity_t *m, int depth ) {
	if ( !target || !target[0] || depth <= 0 ) {
		return qfalse;
	}
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *t = &g_entities[i];
		if ( !t->inuse || !t->targetname || Q_stricmp( t->targetname, target ) ) {
			continue;
		}
		if ( t == m ) {
			return qtrue;
		}
		if ( t->classname && !Q_stricmp( t->classname, "target_scriptrunner" ) ) {
			const char *names[2] = { m->targetname, m->script_targetname };
			for ( int k = 0; k < 2; k++ ) {
				if ( !names[k] || !names[k][0] ) {
					continue;
				}
				if ( t->parms ) {
					for ( int p = 0; p < MAX_PARMS; p++ ) {
						if ( !Q_stricmp( t->parms->parm[p], names[k] ) ) {
							return qtrue;
						}
					}
				}
				if ( Bot_ScriptNames( t->behaviorSet[BSET_USE], names[k] ) ) {
					return qtrue;
				}
			}
		}
		if ( t != m && t->target && Bot_TargetMovesLift( t->target, m, depth - 1 ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static void Bot_RideStart( int mover, const vec3_t wait, const vec3_t off, int boardStop, qboolean hop ) {
	Bot_RideClear();
	botScriptCached = 0;
	botStraight.active = qfalse;
	Bot_SwitchDrop();
	botRide.active = qtrue;
	botRide.hop = hop;
	botRide.mover = mover;
	botRide.boardStop = boardStop;
	botRide.phaseSince = botRide.comeSince = botRide.rideSince = level.time;
	VectorCopy( wait, botRide.wait );
	VectorCopy( off, botRide.off );
	const gentity_t *m = &g_entities[mover];
	VectorCopy( m->currentOrigin, botRide.lastOrigin );
	botRide.stillSince = level.time;
	// PLAYER_USE, or a trigger that fires it (its own touch trigger when it has no name, else a trigger_* aiming at it)
	botRide.usePress = (qboolean)( ( m->spawnflags & COOP_MOVER_PLAYER_USE ) || !m->targetname );
	for ( int i = MAX_CLIENTS; i < globals.num_entities && !botRide.usePress && m->targetname; i++ ) {
		const gentity_t *t = &g_entities[i];
		if ( t->inuse && t->classname && t->target && !Q_stricmpn( t->classname, "trigger_", 8 ) && !Q_stricmp( t->target, m->targetname ) ) {
			botRide.usePress = qtrue;
		}
	}
	// its controls: the triggers wired to it (switched off ones too: a script switches them off while the lift runs);
	// none: the use-button triggers by where we wait or by the lift's top (a call panel whose script we cannot follow)
	vec3_t top;
	VectorSet( top, ( m->absmin[0] + m->absmax[0] ) * 0.5f, ( m->absmin[1] + m->absmax[1] ) * 0.5f, m->absmax[2] + 24 );
	if ( boardStop >= 0 ) {
		BotLinks_MoverTop( m, boardStop, top );
	}
	int more = 0;			// wired past BOT_RIDE_CONTROLS
	for ( int pass = 0; pass < 2 && !botRide.numControls; pass++ ) {
		for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
			const gentity_t *t = &g_entities[i];
			if ( !t->inuse || !t->classname || ( Q_stricmp( t->classname, "trigger_multiple" ) && Q_stricmp( t->classname, "trigger_once" ) )
				|| ( t->spawnflags & ( 8 | 16 ) ) ) {
				continue;		// (FIRE_BUTTON, NPCONLY: not ours)
			}
			if ( pass == 0 ) {
				if ( !Bot_TargetMovesLift( t->target, m, 4 ) ) {
					continue;
				}
			} else {
				vec3_t c;
				VectorAdd( t->absmin, t->absmax, c );
				VectorScale( c, 0.5f, c );
				// (a call panel: switched on, wired to something; one that does not answer is left alone after
				// BOT_RIDE_MISSES presses, and a use lift is then used itself)
				if ( !( t->spawnflags & 4 ) || ( t->svFlags & SVF_INACTIVE ) || !t->target || !t->target[0]
					|| ( ( DistanceHorizontalSquared( c, wait ) >= 160 * 160 || fabs( c[2] - wait[2] ) >= 96 )
					&& ( DistanceHorizontalSquared( c, top ) >= 160 * 160 || fabs( c[2] - top[2] ) >= 96 ) ) ) {
					continue;
				}
			}
			if ( botRide.numControls >= BOT_RIDE_CONTROLS ) {
				more++;
				continue;
			}
			botRideControl_t *c = &botRide.control[botRide.numControls++];
			c->num = i;
			c->use = (qboolean)( ( t->spawnflags & 4 ) != 0 );
			c->facing = (qboolean)( ( t->spawnflags & 2 ) != 0 && VectorLengthSquared( t->movedir ) > 0.5f );
			VectorCopy( t->movedir, c->dir );
			c->dir[2] = 0;
			VectorNormalize( c->dir );
			botRide.wired = (qboolean)( pass == 0 );
		}
	}
	if ( more ) {
		Bot_Event( "the lift %d has %d more controls than the %d kept: the first ones are used", mover, more, BOT_RIDE_CONTROLS );
	}
}

// where the planner may start when the bot stands off the graph (Bot_Plan fills them)
static botLink_t	botStarts[BOT_MAX_STARTS];
static int			botNumStarts;

// cheapest route over the waypoint graph and the extra links (Dijkstra, the graphs have a few hundred nodes).
// from BOT_LINK_START: from the measured botStarts. qfalse: none
static qboolean Bot_PlanPath( int from, int to, qboolean ignoreDoors ) {
	static float cost[1024];
	static short prev[1024];
	static short prevLink[1024];		// the extra link that reached the node, -1: a graph link, -10 - s: botStarts[s]
	static byte done[1024];
	static byte danger[1024];
	const int count = navigator.GetNumNodes();
	bot.pathLen = bot.pathAt = 0;
	if ( ( from < 0 && from != BOT_LINK_START ) || to < 0 || from >= count || to >= count || count > 1024 ) {
		return qfalse;
	}
	const int force = Bot_ForceLevel( &g_entities[0] );
	Bot_MarkDanger( danger, count );
	for ( int i = 0; i < count; i++ ) {
		cost[i] = 1e12f;
		prev[i] = -1;
		prevLink[i] = -1;
		done[i] = 0;
	}
	if ( from == BOT_LINK_START ) {
		for ( int s = 0; s < botNumStarts; s++ ) {
			const int n = botStarts[s].to;
			const float c = botStarts[s].cost + ( danger[n] ? BOT_DANGER_COST : 0 );
			if ( n >= 0 && n < count && c < cost[n] ) {
				cost[n] = c;
				prevLink[n] = (short)( -10 - s );
			}
		}
	} else {
		cost[from] = 0;
	}
	for ( ;; ) {
		int cur = -1;
		for ( int i = 0; i < count; i++ ) {
			if ( !done[i] && cost[i] < 1e11f && ( cur < 0 || cost[i] < cost[cur] ) ) {
				cur = i;
			}
		}
		if ( cur < 0 || cur == to ) {
			break;
		}
		done[cur] = 1;
		vec3_t a;
		navigator.GetNodePosition( cur, a );
		const int edges = navigator.GetNodeNumEdges( cur );
		for ( int e = 0; e < edges; e++ ) {
			const int other = navigator.GetNodeEdge( cur, e );
			if ( other < 0 || other >= count || done[other] || ( bot_navCosts->integer && Bot_LinkClosed( cur, other ) ) ) {
				continue;
			}
			vec3_t b;
			navigator.GetNodePosition( other, b );
			float c = cost[cur] + Bot_LinkCost( cur, other, a, b, danger );
			if ( !ignoreDoors ) {
				const int door = Bot_DoorOnLink( a, b );
				if ( door >= 0 && !CoopDoor_Passable( botDoors[door].verdict ) ) {
					continue;			// a door this player cannot open now
				}
				if ( door >= 0 && botDoors[door].verdict == COOP_DOOR_MOVING ) {
					c += BOT_DOOR_MOVING_COST;	// on its way: worth a short wait, not a detour
				}
			}
			if ( c < cost[other] ) {
				cost[other] = c;
				prev[other] = (short)cur;
				prevLink[other] = -1;
			}
		}
		// the extra links leaving this waypoint: crouch, drop, jump, ride; those this player can do and not given up
		int out[64];
		const int links = BotLinks_From( cur, out, 64 );
		for ( int k = 0; k < links; k++ ) {
			const botLink_t *l = BotLinks_At( out[k] );
			const int other = l->to;
			if ( other < 0 || other >= count || done[other] || !CoopMove_LinkUsable( l->needForce, force, l->ok, l->fail ) ) {
				continue;
			}
			vec3_t b;
			navigator.GetNodePosition( other, b );
			float c = cost[cur] + l->cost + ( danger[other] ? BOT_DANGER_COST : 0 );
			if ( !ignoreDoors ) {
				const int door = Bot_DoorOnExtraLink( a, l, b );
				if ( door >= 0 && !CoopDoor_Passable( botDoors[door].verdict ) ) {
					continue;
				}
				if ( door >= 0 && botDoors[door].verdict == COOP_DOOR_MOVING ) {
					c += BOT_DOOR_MOVING_COST;
				}
			}
			if ( c < cost[other] ) {
				cost[other] = c;
				prev[other] = (short)cur;
				prevLink[other] = (short)out[k];
			}
		}
	}
	if ( cost[to] >= 1e11f ) {
		return qfalse;
	}
	int length = 0;
	for ( int n = to; n >= 0; n = prev[n] ) {
		length++;
	}
	if ( length > BOT_MAX_PATH ) {
		return qfalse;
	}
	bot.pathLen = length;
	for ( int n = to, k = length - 1; n >= 0; n = prev[n], k-- ) {
		bot.path[k] = n;
		bot.pathLink[k] = prevLink[n] >= 0 ? prevLink[n] : -1;
		if ( prevLink[n] <= -10 ) {
			bot.pathLink[k] = BOT_LINK_START;
			bot.startLink = botStarts[-10 - prevLink[n]];
		}
	}
	bot.hopAt = -1;
	if ( botRide.hop ) {
		botRide.active = qfalse;		// a new route: the ride it was on is over
	}
	return qtrue;
}

// ---------------------------------------------------------------- precomputed jumps (bot_jumps)
// A list of jumps across the gaps between the navigation mesh's pieces (proposed by the jump network, verified by the
// Python jump simulator; one per line, see the format below), loaded at map start. Where the mesh's way to the goal
// stops at a gap (its pieces do not join), the plan goes over the pieces with the jumps as one-way edges: walk the mesh
// to the first jump's run-up start, run up, jump as planned, plan again from where it landed.
//
//   J <L> <run xyz> <to xyz> <land xyz> <yawDeg> <speed> <holdMs> <turnMs> <aim xyz> <apexZ> <fromPiece> <toPiece>
//
// feet positions; L the Force jump level needed; run the run-up start, to the takeoff, land the verified landing; yaw
// the facing at takeoff; speed 0..250 (stick round(127*speed/250)); holdMs the jump held; turnMs 0 none, else from then
// on face the aim point; apexZ the highest feet z. The piece ids are the list maker's (logs only).
//
//   bot_jumps <file>     the list (a game path, or an absolute one); "" none; "model": no list, the jump model is
//                        asked in the game (below)
//   bot_jumpForce <n>    the Force jump level the planner assumes (-1: the player's own)
//   bot_jumpSetForce 1   test only: the player's Force jump level is set to each jump's own L while it runs (the jumps
//                        were verified at that level; the hold flies differently at another), put back after
#define BOT_MAX_JUMPS		4096
#define BOT_JUMP_FAILS		2			// failures that disable a jump
typedef struct {
	int			L;
	vec3_t		run, to, land, aim;		// feet
	float		yaw, speed, apexZ;
	int			holdMs, turnMs;
	int			fromPiece, toPiece;		// the file's own (logs only)
	int			line;
	int			runComp, landComp;		// the mesh's pieces at the run-up start and the landing (-1: off the mesh)
	vec3_t		runMesh;				// the mesh's point nearest the run-up start (feet)
	int			fails, oks;
	qboolean	disabled;
	qboolean	model;					// proposed in the game (the jump model, or maths): must land on landComp
	qboolean	math;					// bot_jumps search: proposed from the reach and rise tables (the simulator finds how)
	qboolean	simOk;					// the simulator found it lands (no movers about): no search next time
} botJumpDef_t;
static botJumpDef_t	botJumps[BOT_MAX_JUMPS];
static int			botNumJumps;
static qboolean		botJumpsLoaded;		// tried this level
static int			botJumpsMeshVersion;	// the mesh their pieces were looked up on
static cvar_t		*bot_jumps, *bot_jumpForce, *bot_jumpSetForce, *bot_jumpSim, *bot_jumpSimMs, *bot_showPlan, *bot_smoothTurn;
static std::vector< std::vector<int> > botJumpsByComp;	// by the run-up start's mesh piece

#define BOTJ_NONE		0
#define BOTJ_LEG		1		// walking the mesh to the run-up start (the usual walk)
#define BOTJ_APPROACH	2		// straight to the run-up start, slowing down
#define BOTJ_SETTLE		3		// standing there, facing the jump's way
#define BOTJ_RUNUP		4
#define BOTJ_AIR		5		// pressed: holding, then off the button, until it lands
static const char *botJumpPhaseNames[] = { "none", "leg", "approach", "settle", "runup", "air" };
#define BOTSIM_NONE		0		// not searched yet
#define BOTSIM_SEARCH	1		// searching (a few ms a frame)
#define BOTSIM_FOUND	2		// botJump.simRes: the jump as it will go
#define BOTSIM_OFF		3		// bot_jumpSim 0: run as planned, unchecked
static struct {
	int			phase;
	int			idx;				// botJumps
	int			since;				// when the phase began
	int			retries;			// back to the run-up start for a slow run-up
	int			pressTime;
	qboolean	released, leftGround, pressSeen;
	vec3_t		pressPos;			// feet, at the first usercmd with the press
	float		pressSpeed, apex;
	int			chain;				// jumps in the plan it heads
	qboolean	forceSet;			// bot_jumpSetForce: the level to put back
	int			savedLevel, savedKnown;
	// bot_jumpSim: the search at the run-up start (Bot_JumpSimSearch)
	int			simState;			// BOTSIM_*
	int			simNext, simStage, simRuns, simMs, simMovers, simTries;
	int			simBest;			// the variant that came down nearest the target (the window search uses it)
	float		simBestOff;
	int			goTime;				// the run-up starts then (a moving thing's window)
	int			simDelay, simPlan;
	qboolean	simLegWait;
	coopJumpResult_t	simRes;		// what the simulator says the bot's jump does
} botJump;

static void Bot_JumpForceRestore( void ) {
	if ( botJump.forceSet && g_entities[0].client ) {
		playerState_t *ps = &g_entities[0].client->ps;
		ps->forcePowerLevel[FP_LEVITATION] = botJump.savedLevel;
		ps->forcePowersKnown = ( ps->forcePowersKnown & ~( 1 << FP_LEVITATION ) ) | ( botJump.savedKnown & ( 1 << FP_LEVITATION ) );
	}
	botJump.forceSet = qfalse;
}

static void Bot_JumpClear( void ) {
	Bot_JumpForceRestore();
	botJump.phase = BOTJ_NONE;
	botJump.idx = -1;
}

static int Bot_JumpForce( const gentity_t *self ) {
	return bot_jumpForce->integer >= 0 ? bot_jumpForce->integer : Bot_ForceLevel( self );
}

static void Bot_JumpFeet( const gentity_t *self, vec3_t feet ) {
	VectorCopy( self->currentOrigin, feet );
	feet[2] += playerMins[2];
}

// the speed reached on a run of this length from a stand (sim.speed_after: ground accel and friction, 8 ms frames)
static float Bot_JumpSpeedAfter( float runup ) {
	const float dt = 0.008f;
	float v = 0, d = 0;
	while ( d < runup && v < 250 - 0.01f ) {
		v -= ( v > 100 ? v : 100 ) * 6 * dt;
		v = v < 0 ? 0 : v;
		v = v + 12 * dt * 250 > 250 ? 250 : v + 12 * dt * 250;
		d += v * dt;
	}
	return v;
}

static int Bot_JumpStick( float speed ) {
	const int f = (int)floor( 127.0f * speed / 250.0f + 0.5f );
	return f < 0 ? 0 : f > 127 ? 127 : f;
}

// where the run-up starts (feet): the list's, but a running jump at least 32 back from the takeoff along its facing
// (the bot stops within 10 of it: a shorter run-up starts inside the press window, standing)
static void Bot_JumpRunSpot( const botJumpDef_t *j, vec3_t out ) {
	if ( j->speed < 10 ) {
		VectorCopy( j->to, out );
		return;
	}
	VectorCopy( j->run, out );
	if ( DistanceHorizontalSquared( j->run, j->to ) < 32 * 32 ) {
		// back only as far as the player's box fits (a takeoff by a wall: the list's own run-up is all there is)
		const float yr = DEG2RAD( j->yaw );
		vec3_t a = { j->to[0], j->to[1], j->to[2] - playerMins[2] + 1 };
		vec3_t b = { j->to[0] - (float)cos( yr ) * 32, j->to[1] - (float)sin( yr ) * 32, a[2] };
		trace_t tr;
		gi.trace( &tr, a, playerMins, playerMaxs, b, ENTITYNUM_NONE, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
		if ( tr.startsolid || tr.allsolid ) {
			return;
		}
		const float back = 32 * tr.fraction - 2;
		if ( back * back <= DistanceHorizontalSquared( j->run, j->to ) ) {
			return;							// no further back than the list's own
		}
		VectorSet( out, j->to[0] - (float)cos( yr ) * back, j->to[1] - (float)sin( yr ) * back, j->to[2] );
	}
}

int G_CoopNavVersion( void );

// the mesh's pieces at a jump's ends
static void Bot_JumpPieces( coopNavMesh_t *mesh, botJumpDef_t *j ) {
	// the mesh is eroded (the player's box off the walls): a takeoff by an edge is off it, so wide
	j->runComp = CoopNav_PieceAt( mesh, j->run, 64, 64, j->runMesh );
	if ( j->runComp < 0 ) {
		j->runComp = CoopNav_PieceAt( mesh, j->to, 64, 64, j->runMesh );
	}
	j->landComp = CoopNav_PieceAt( mesh, j->land, 48, 48, NULL );
}

static void Bot_JumpsBucket( coopNavMesh_t *mesh ) {
	botJumpsMeshVersion = G_CoopNavVersion();
	botJumpsByComp.assign( CoopNav_MeshComponents( mesh ) > 0 ? CoopNav_MeshComponents( mesh ) : 0, std::vector<int>() );
	for ( int i = 0; i < botNumJumps; i++ ) {
		const botJumpDef_t *j = &botJumps[i];
		if ( j->runComp >= 0 && j->runComp < (int)botJumpsByComp.size() && j->landComp >= 0 && j->landComp != j->runComp ) {
			botJumpsByComp[j->runComp].push_back( i );
		}
	}
}

static void Bot_ModelStart( gentity_t *self, coopNavMesh_t *mesh, qboolean math );

// the list, once the mesh is ready: only the jumps that join two of its pieces are kept (the others never help a
// plan), the lower Force levels first when more than BOT_MAX_JUMPS do
static void Bot_JumpsLoad( gentity_t *self, coopNavMesh_t *mesh ) {
	botJumpsLoaded = qtrue;
	botNumJumps = 0;
	botJumpsByComp.clear();
	const char *name = bot_jumps->string;
	if ( !name[0] ) {
		return;
	}
	if ( !Q_stricmp( name, "model" ) || !Q_stricmp( name, "search" ) ) {
		Bot_ModelStart( self, mesh, (qboolean)!Q_stricmp( name, "search" ) );
		return;
	}
	char *text = NULL;
	if ( name[0] == '/' ) {
		FILE *f = fopen( name, "rb" );
		if ( f ) {
			fseek( f, 0, SEEK_END );
			const long len = ftell( f );
			fseek( f, 0, SEEK_SET );
			text = (char *)malloc( len + 1 );
			text[fread( text, 1, len, f )] = 0;
			fclose( f );
		}
	} else {
		void *fsBuf = NULL;
		const long len = gi.FS_ReadFile( name, &fsBuf );
		if ( len > 0 && fsBuf ) {
			text = (char *)malloc( len + 1 );
			memcpy( text, fsBuf, len );
			text[len] = 0;
		}
		if ( fsBuf ) {
			gi.FS_FreeFile( fsBuf );
		}
	}
	if ( !text ) {
		gi.Printf( "COOP: bot jumps: cannot read %s\n", name );
		return;
	}
	std::vector<botJumpDef_t> all;
	int lines = 0, bad = 0, same = 0, off = 0, lineNo = 0;
	for ( char *p = text; p && *p; ) {
		char *e = strchr( p, '\n' );
		if ( e ) {
			*e = 0;
		}
		lineNo++;
		if ( p[0] == 'J' && p[1] == ' ' ) {
			botJumpDef_t j;
			memset( &j, 0, sizeof( j ) );
			lines++;
			if ( sscanf( p + 2, "%d %f %f %f %f %f %f %f %f %f %f %f %d %d %f %f %f %f %d %d", &j.L,
				&j.run[0], &j.run[1], &j.run[2], &j.to[0], &j.to[1], &j.to[2], &j.land[0], &j.land[1], &j.land[2],
				&j.yaw, &j.speed, &j.holdMs, &j.turnMs, &j.aim[0], &j.aim[1], &j.aim[2], &j.apexZ, &j.fromPiece, &j.toPiece ) != 20
				|| j.L < 0 || j.L > 3 ) {
				bad++;
			} else {
				j.line = lineNo;
				Bot_JumpPieces( mesh, &j );
				if ( j.runComp < 0 || j.landComp < 0 ) {
					off++;
				} else if ( j.runComp == j.landComp ) {
					same++;
				} else {
					all.push_back( j );
				}
			}
		}
		p = e ? e + 1 : NULL;
	}
	free( text );
	for ( int L = 0; L <= 3; L++ ) {
		for ( size_t i = 0; i < all.size() && botNumJumps < BOT_MAX_JUMPS; i++ ) {
			if ( all[i].L == L ) {
				botJumps[botNumJumps++] = all[i];
			}
		}
	}
	Bot_JumpsBucket( mesh );
	gi.Printf( "COOP: bot jumps: %d loaded from %s (%d lines: %d join two of the mesh's %d pieces, %d within one, %d off the mesh, "
		"%d over the %d cap, %d bad); the bot's Force jump level %d, bot_jumpForce %d\n", botNumJumps, name, lines, (int)all.size(),
		CoopNav_MeshComponents( mesh ), same, off, (int)all.size() - botNumJumps, BOT_MAX_JUMPS, bad, Bot_ForceLevel( self ),
		bot_jumpForce->integer );
}

// the mesh was built again: its pieces again
static void Bot_JumpsOnMesh( coopNavMesh_t *mesh ) {
	if ( botJumpsMeshVersion == G_CoopNavVersion() ) {
		return;
	}
	for ( int i = 0; i < botNumJumps; i++ ) {
		Bot_JumpPieces( mesh, &botJumps[i] );
	}
	Bot_JumpsBucket( mesh );
}

static qboolean Bot_JumpUsable( const botJumpDef_t *j, int force ) {
	return (qboolean)( !j->disabled && j->L <= force && j->runComp >= 0 && j->landComp >= 0 && j->runComp != j->landComp );
}

// Dijkstra over the jumps (a node: "just landed from jump j"): the first jump of the cheapest chain from the bot's
// piece to the goal's, -1 none. cost: the straight line to the run-up start + 100 + 300 a Force level.
static int Bot_JumpRoute( const vec3_t from, int fromComp, const vec3_t goal, int goalComp, int force, int *chain ) {
	static float dist[BOT_MAX_JUMPS];
	static int first[BOT_MAX_JUMPS], hops[BOT_MAX_JUMPS];
	static qboolean done[BOT_MAX_JUMPS];
	std::priority_queue< std::pair<float, int>, std::vector< std::pair<float, int> >, std::greater< std::pair<float, int> > > open;
	for ( int i = 0; i < botNumJumps; i++ ) {
		dist[i] = 1e30f;
		done[i] = qfalse;
	}
	if ( fromComp < 0 || fromComp >= (int)botJumpsByComp.size() ) {
		return -1;
	}
	for ( size_t n = 0; n < botJumpsByComp[fromComp].size(); n++ ) {
		const int i = botJumpsByComp[fromComp][n];
		const botJumpDef_t *j = &botJumps[i];
		if ( Bot_JumpUsable( j, force ) ) {
			dist[i] = Distance( from, j->run ) + 100 + 300.0f * j->L;
			first[i] = i;
			hops[i] = 1;
			open.push( std::make_pair( dist[i], i ) );
		}
	}
	float best = 1e30f;
	int bestFirst = -1;
	while ( !open.empty() ) {
		const std::pair<float, int> top = open.top();
		open.pop();
		const int i = top.second;
		if ( done[i] || top.first > dist[i] ) {
			continue;
		}
		if ( dist[i] >= best ) {
			break;
		}
		done[i] = qtrue;
		const botJumpDef_t *ji = &botJumps[i];
		if ( ji->landComp == goalComp ) {
			const float total = dist[i] + Distance( ji->land, goal );
			if ( total < best ) {
				best = total;
				bestFirst = first[i];
				*chain = hops[i];
			}
		}
		const std::vector<int> &next = botJumpsByComp[ji->landComp];
		for ( size_t n = 0; n < next.size(); n++ ) {
			const int k = next[n];
			const botJumpDef_t *jk = &botJumps[k];
			if ( done[k] || !Bot_JumpUsable( jk, force ) ) {
				continue;
			}
			const float d = dist[i] + Distance( ji->land, jk->run ) + 100 + 300.0f * jk->L;
			if ( d < dist[k] ) {
				dist[k] = d;
				first[k] = first[i];
				hops[k] = hops[i] + 1;
				open.push( std::make_pair( d, k ) );
			}
		}
	}
	return bestFirst;
}

// ---------------------------------------------------------------- jumps proposed by the jump model (bot_jumps model)
// No list: candidates from the mesh's outer edges (a ledge with another piece in front, within 600), the network's
// raw features measured on the level (gi.trace: floor probes every 4 units, the obstacle and ceiling profiles), the
// lowest Force level it says yes to is the jump. NOT verified by a simulator (none in C++ yet): a jump counts as done
// only when it comes down on the target piece; two failures disable it like a list jump.
#define BOT_MODEL_REACH		600.0f
#define BOT_MODEL_STEP		64.0f		// edge spots this far apart
#define BOT_MODEL_PER_PAIR	4			// proposals kept per (piece, piece)
#define BOT_MODEL_PER_FRAME	6			// candidates asked per server frame
#define BOT_MODEL_SPOTS_FRAME	96		// edge spots looked at per server frame (most are walls: one trace)
static struct {
	qboolean			on, done;
	qboolean			math;			// bot_jumps search: the tables propose, the simulator finds how (no network)
	std::vector<float>	spots;			// CoopNav_EdgeSpots, nearest the bot first
	int					next, count, asked, proposed, walls;
	std::vector<int>	pairs;			// (from << 16 | to) of each proposal, for the per-pair cap
	int					startMs;
	int					plannedWith;	// botNumJumps when the bot last planned (more since: plan again)
} botModel;

// the floor under a spot: a thin trace down from `from` z; qfalse none within `depth`
static qboolean Bot_ModelFloor( gentity_t *self, float x, float y, float fromZ, float depth, float *z ) {
	const vec3_t mins = { -1, -1, 0 }, maxs = { 1, 1, 1 };
	vec3_t a = { x, y, fromZ }, b = { x, y, fromZ - depth };
	trace_t tr;
	gi.trace( &tr, a, mins, maxs, b, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.allsolid || tr.fraction >= 1.0f ) {
		return qfalse;
	}
	*z = tr.endpos[2];
	return qtrue;
}

// how far along dir from p the floor stays at its height (steps of at most 18), in 4-unit steps, up to max
static float Bot_ModelStay( gentity_t *self, const vec3_t p, float dx, float dy, float z, float max ) {
	float d = 0, at = z;
	while ( d < max ) {
		float fz;
		if ( !Bot_ModelFloor( self, p[0] + dx * ( d + 4 ), p[1] + dy * ( d + 4 ), at + 24, 48, &fz ) || fabs( fz - at ) > 18 ) {
			break;
		}
		at = fz;
		d += 4;
	}
	return d;
}

// the network's 20 raw features (one-hot not included) for a jump from `to` (feet) toward `aim` (feet, on the
// target): qfalse when there is no gap and target along the line
static qboolean Bot_ModelFeatures( gentity_t *self, const vec3_t to, const vec3_t aim, float *raw, float *dzOut ) {
	float z0;
	if ( !Bot_ModelFloor( self, to[0], to[1], to[2] + 24, 64, &z0 ) ) {
		return qfalse;
	}
	float dx = aim[0] - to[0], dy = aim[1] - to[1];
	const float len = (float)sqrt( dx * dx + dy * dy );
	if ( len < 8 ) {
		return qfalse;
	}
	dx /= len;
	dy /= len;
	float tz;
	if ( !Bot_ModelFloor( self, aim[0], aim[1], aim[2] + 24, 64, &tz ) ) {
		return qfalse;
	}
	// the takeoff piece's end along the line, then where the target's floor begins
	vec3_t base = { to[0], to[1], z0 };
	const float edge = Bot_ModelStay( self, base, dx, dy, z0, len );
	float entry = -1;
	for ( float d = edge + 4; d <= len + 4; d += 4 ) {
		float fz;
		if ( Bot_ModelFloor( self, to[0] + dx * d, to[1] + dy * d, ( tz > z0 ? tz : z0 ) + 24, 700, &fz ) && fabs( fz - tz ) <= 18 ) {
			entry = d;
			break;
		}
	}
	if ( entry < 0 ) {
		return qfalse;
	}
	const vec3_t onTarget = { to[0] + dx * entry, to[1] + dy * entry, tz };
	const float depth = Bot_ModelStay( self, onTarget, dx, dy, tz, 400 );
	const float runup = Bot_ModelStay( self, base, -dx, -dy, z0, 400 );
	raw[0] = ( entry - 4 > 0 ? entry - 4 : 0 ) / 256.0f;
	raw[1] = ( tz - z0 ) / 256.0f;
	raw[2] = ( depth < 400 ? depth : 400 ) / 256.0f;
	raw[3] = ( runup < 400 ? runup : 400 ) / 256.0f;
	const vec3_t bmins = { -16, -16, 0 }, bmaxs = { 16, 16, 1 };
	for ( int k = 0; k < 8; k++ ) {
		const float t = ( k + 0.5f ) / 8;
		const float x = to[0] + ( aim[0] - to[0] ) * t, y = to[1] + ( aim[1] - to[1] ) * t;
		trace_t tr;
		// obstacles: the highest top of a solid starting below 72 (one whose top is 600 or more is not seen)
		float obs = -256;
		vec3_t a = { x, y, z0 + 71 }, b = { x, y, z0 - 256 };
		gi.trace( &tr, a, bmins, bmaxs, b, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
		if ( tr.startsolid ) {
			vec3_t hi = { x, y, z0 + 599 };
			gi.trace( &tr, hi, bmins, bmaxs, a, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
			obs = tr.startsolid ? -256 : tr.endpos[2] - z0;
		} else if ( tr.fraction < 1.0f ) {
			obs = tr.endpos[2] - z0;
		}
		obs = obs < -256 ? -256 : obs > 600 ? 600 : obs;
		raw[4 + k] = obs / 256.0f;
		// ceilings: the lowest bottom above 8
		float ceil = 512;
		const float from = z0 + ( obs + 1 > 9 ? obs + 1 : 9 );
		if ( from < z0 + 511 ) {
			vec3_t c = { x, y, from }, d = { x, y, z0 + 512 };
			gi.trace( &tr, c, bmins, bmaxs, d, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
			if ( !tr.startsolid && tr.fraction < 1.0f ) {
				ceil = tr.endpos[2] + 1 - z0;
			}
		}
		raw[12 + k] = ( ceil > 512 ? 512 : ceil ) / 256.0f;
	}
	*dzOut = tz - z0;
	return qtrue;
}

// the network's proposal (train.propose): the lowest Force level up to maxL it says yes to; -1 none
static int Bot_ModelPropose( const float *raw20, int maxL, float *out ) {
	for ( int L = 0; L <= maxL && L <= 3; L++ ) {
		float raw[COOPJUMP_MODEL_FEATURES];
		memcpy( raw, raw20, 20 * sizeof( float ) );
		for ( int k = 0; k < 4; k++ ) {
			raw[20 + k] = k == L ? 1.0f : 0.0f;
		}
		CoopJump_ModelEval( raw, out );
		if ( out[0] > 0 ) {				// sigmoid(out0) > 0.5
			return L;
		}
	}
	return -1;
}

// a proposal as a jump of the list's kind (run-up start: back along the facing as far as the speed needs)
static qboolean Bot_ModelJump( gentity_t *self, coopNavMesh_t *mesh, const vec3_t to, const vec3_t aim, int fromComp, int toComp,
	int maxL, botJumpDef_t *j ) {
	float raw[20], dz, out[COOPJUMP_MODEL_OUTPUTS];
	if ( !Bot_ModelFeatures( self, to, aim, raw, &dz ) ) {
		return qfalse;
	}
	botModel.asked++;
	int L = -1;
	if ( botModel.math ) {
		// the lowest level whose full hold rises over the landing and reaches it (the 20 inside the floor: slack);
		// the simulator finds the run-up, hold and facing at the run-up start
		const float dist = (float)sqrt( DistanceHorizontalSquared( to, aim ) );
		for ( int l = 0; l <= maxL && L < 0; l++ ) {
			if ( coopJumpRise[l] >= dz + 4 && coopJumpReach[l] >= dist - 40 ) {
				L = l;
			}
		}
		memset( out, 0, sizeof( out ) );
		out[1] = 2.0f;					// hold: as long as it helps (the search shortens it)
		out[2] = Bot_JumpSpeedAfter( raw[3] * 256 ) / 250.0f;	// as fast as the floor behind allows
		out[3] = 1.0f;					// straight
	} else {
		L = Bot_ModelPropose( raw, maxL, out );
	}
	if ( L < 0 ) {
		return qfalse;
	}
	static const float fallH[4] = { 228, 228, 292, 484 };	// max(128, H[L]) + 100: fall damage below the takeoff
	if ( dz < -fallH[L] ) {
		return qfalse;
	}
	memset( j, 0, sizeof( *j ) );
	j->model = qtrue;
	j->math = botModel.math;
	j->L = L;
	VectorCopy( to, j->to );
	VectorCopy( aim, j->aim );
	VectorCopy( aim, j->land );
	j->land[2] = to[2] + dz;
	int hold = (int)floor( ( out[1] > 0 ? out[1] : 0 ) * 1000 / 50 + 0.5f ) * 50;
	j->holdMs = hold < 50 ? 50 : hold;
	j->speed = out[2] * 250 < 0 ? 0 : out[2] * 250 > 250 ? 250 : out[2] * 250;
	j->speed = 250.0f * Bot_JumpStick( j->speed ) / 127.0f;	// what the stick really runs at
	int yc = 0, tc = out[9] > out[8] ? 1 : 0;
	for ( int k = 1; k < 5; k++ ) {
		if ( out[3 + k] > out[3 + yc] ) {
			yc = k;
		}
	}
	const float aimYaw = RAD2DEG( (float)atan2( aim[1] - to[1], aim[0] - to[0] ) );
	j->yaw = AngleNormalize180( aimYaw + kJumpYaws[yc] );
	j->turnMs = yc ? (int)kJumpTurns[tc] : 0;
	// the run-up: as long as it takes to reach the speed (and no longer than the floor behind allows)
	float need = 0;
	while ( need < raw[3] * 256 && Bot_JumpSpeedAfter( need ) < j->speed - 1 ) {
		need += 4;
	}
	if ( j->speed >= 10 ) {
		// at least 32 (a few units reach a slow speed, but the run-up must line the bot up), as the floor behind allows
		need = need > 32 ? need : raw[3] * 256 < 32 ? raw[3] * 256 : 32;
		if ( Bot_JumpSpeedAfter( need ) < j->speed * 0.85f - 15 ) {
			return qfalse;			// no floor behind for the speed it wants
		}
	}
	const float yr = DEG2RAD( j->yaw );
	VectorSet( j->run, to[0] - (float)cos( yr ) * need, to[1] - (float)sin( yr ) * need, to[2] );
	j->runComp = fromComp;
	j->landComp = toComp;
	if ( CoopNav_PieceAt( mesh, j->run, 64, 64, j->runMesh ) != fromComp ) {
		VectorCopy( to, j->runMesh );
	}
	j->fromPiece = fromComp;
	j->toPiece = toComp;
	j->line = -1;
	return qtrue;
}

static void Bot_ModelStart( gentity_t *self, coopNavMesh_t *mesh, qboolean math ) {
	botModel.on = qtrue;
	botModel.math = math;
	botModel.done = qfalse;
	botModel.next = botModel.asked = botModel.proposed = botModel.walls = 0;
	botModel.pairs.clear();
	botModel.startMs = gi.Milliseconds();
	std::vector<float> all;
	CoopNav_EdgeSpots( mesh, BOT_MODEL_STEP, all );
	// nearest the bot first: its own piece's ways out are asked first
	std::vector<std::pair<float, int> > order;
	for ( size_t i = 0; i + 5 < all.size(); i += 6 ) {
		const float dx = all[i] - self->currentOrigin[0], dy = all[i + 1] - self->currentOrigin[1];
		order.push_back( std::make_pair( dx * dx + dy * dy, (int)i ) );
	}
	std::sort( order.begin(), order.end() );
	botModel.spots.clear();
	for ( size_t k = 0; k < order.size(); k++ ) {
		botModel.spots.insert( botModel.spots.end(), &all[order[k].second], &all[order[k].second] + 6 );
	}
	botModel.count = (int)( botModel.spots.size() / 6 );
	botNumJumps = 0;
	botJumpsLoaded = qtrue;
	gi.Printf( "COOP: bot jumps: %s asks at %d edge spots of the mesh's %d pieces; the bot's Force jump level %d, bot_jumpForce %d\n",
		botModel.math ? "the reach and rise tables (bot_jumps search)" : va( "the jump model (coop_jumpmodel.h, hash %llx)",
		(unsigned long long)COOPJUMP_MODEL_HASH ), botModel.count, CoopNav_MeshComponents( mesh ), Bot_ForceLevel( self ),
		bot_jumpForce->integer );
}

// a few edge spots a frame: their proposals go into botJumps
static void Bot_ModelStep( gentity_t *self, coopNavMesh_t *mesh ) {
	if ( !botModel.on || botModel.done ) {
		return;
	}
	const int maxL = 3;				// every level is asked; the planner keeps to the bot's
	const int before = botNumJumps, asked = botModel.asked;
	for ( int n = 0; n < BOT_MODEL_SPOTS_FRAME && botModel.asked - asked < BOT_MODEL_PER_FRAME && botModel.next < botModel.count;
		n++, botModel.next++ ) {
		const float *s6 = &botModel.spots[botModel.next * 6];
		const int fromComp = (int)s6[5];
		vec3_t to = { s6[0], s6[1], s6[2] };
		// a ledge, not a wall: the way out is clear at the waist and the floor drops beyond the edge
		vec3_t a = { to[0], to[1], to[2] + 24 }, b = { to[0] + s6[3] * 40, to[1] + s6[4] * 40, to[2] + 24 };
		const vec3_t wmins = { -15, -15, -6 }, wmaxs = { 15, 15, 32 };
		trace_t tr;
		gi.trace( &tr, a, wmins, wmaxs, b, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
		float fz;
		if ( tr.startsolid || tr.fraction < 1.0f ) {
			botModel.walls++;
			continue;
		}
		if ( Bot_ModelFloor( self, b[0], b[1], to[2] + 24, 42, &fz ) && fz > to[2] - 18 ) {
			continue;			// the floor goes on (an edge of the mesh, not of the floor)
		}
		std::vector<float> hits;
		const float dir[2] = { s6[3], s6[4] };
		const int nh = CoopNav_PiecesAhead( mesh, to, dir, BOT_MODEL_REACH, 484, 420, 0.5f, fromComp, 3, hits );
		for ( int h = 0; h < nh && botNumJumps < BOT_MAX_JUMPS; h++ ) {
			const int toComp = (int)hits[h * 4 + 3];
			const int pair = fromComp << 16 | toComp;
			int have = 0;
			for ( size_t q = 0; q < botModel.pairs.size(); q++ ) {
				have += botModel.pairs[q] == pair;
			}
			if ( have >= BOT_MODEL_PER_PAIR ) {
				continue;
			}
			// the aim: 20 past the mesh's nearest point (the mesh keeps 20 off the edges: 40 inside the floor)
			vec3_t aim = { hits[h * 4], hits[h * 4 + 1], hits[h * 4 + 2] };
			float ax = aim[0] - to[0], ay = aim[1] - to[1];
			const float al = (float)sqrt( ax * ax + ay * ay );
			if ( al > 1 ) {
				aim[0] += ax / al * 20;
				aim[1] += ay / al * 20;
			}
			botJumpDef_t j;
			if ( Bot_ModelJump( self, mesh, to, aim, fromComp, toComp, maxL, &j ) ) {
				botJumps[botNumJumps++] = j;
				botModel.pairs.push_back( pair );
				botModel.proposed++;
			}
		}
	}
	if ( botNumJumps != before ) {
		Bot_JumpsBucket( mesh );
	}
	if ( botModel.next >= botModel.count ) {
		botModel.done = qtrue;
		gi.Printf( "COOP: bot jumps: the %s proposed %d jumps (%d candidates asked, %d edge spots, %d walls) in %d ms\n",
			botModel.math ? "tables" : "jump model", botModel.proposed, botModel.asked, botModel.count, botModel.walls, gi.Milliseconds() - botModel.startMs );
	}
}

static void Bot_JumpsInit( void ) {
	bot_jumps = gi.cvar( "bot_jumps", "", 0 );
	bot_jumpForce = gi.cvar( "bot_jumpForce", "-1", 0 );
	bot_jumpSetForce = gi.cvar( "bot_jumpSetForce", "0", 0 );
	bot_jumpSim = gi.cvar( "bot_jumpSim", "1", 0 );
	bot_jumpSimMs = gi.cvar( "bot_jumpSimMs", "4", 0 );
	bot_showPlan = gi.cvar( "bot_showPlan", "0", 0 );
	bot_smoothTurn = gi.cvar( "bot_smoothTurn", "1", 0 );
	botJump.forceSet = qfalse;
	botJump.simState = BOTSIM_NONE;
	botJumpsLoaded = qfalse;
	botNumJumps = 0;
	botJumpsByComp.clear();
	Bot_JumpClear();
	botModel.on = botModel.done = botModel.math = qfalse;
	botModel.spots.clear();
	botModel.pairs.clear();
	botModel.plannedWith = 0;
}

// a jump under way that ends for no fault of its own (a new goal, a cutscene): not counted
static void Bot_JumpAbort( const char *why ) {
	if ( botJump.phase >= BOTJ_APPROACH ) {
		gi.Printf( "COOP: bot jump %d L%d: aborted (%s) in %s\n", botJump.idx, botJumps[botJump.idx].L, why,
			botJumpPhaseNames[botJump.phase] );
	}
	Bot_JumpClear();
}

// the mesh's way to the goal stops at a gap: the jumps' way over the pieces. Its first leg (the walk to the first
// jump's run-up start) goes into botMesh; way is Bot_PlanMesh's buffer.
static qboolean Bot_PlanJumpLeg( gentity_t *self, coopNavMesh_t *mesh, const coopNavPathInfo_t *info, float ( *way )[3],
	char *why, size_t whySize ) {
	why[0] = 0;
	if ( !botJumpsLoaded ) {
		Bot_JumpsLoad( self, mesh );
	}
	if ( !botNumJumps || info->startComp < 0 || info->goalComp < 0 || info->startComp == info->goalComp ) {
		return qfalse;
	}
	Bot_JumpsOnMesh( mesh );
	vec3_t feet, goalFeet;
	Bot_JumpFeet( self, feet );
	VectorCopy( bot.goal, goalFeet );
	goalFeet[2] += playerMins[2];
	int chain = 0;
	botModel.plannedWith = botNumJumps;
	const int force = Bot_JumpForce( self );
	const int ji = Bot_JumpRoute( feet, info->startComp, goalFeet, info->goalComp, force, &chain );
	if ( ji < 0 ) {
		Com_sprintf( why, whySize, "navigation mesh: pieces %d -> %d do not join, no jump joins them at Force %d", info->startComp,
			info->goalComp, force );
		return qfalse;
	}
	const botJumpDef_t *j = &botJumps[ji];
	botJump.phase = BOTJ_LEG;
	botJump.idx = ji;
	botJump.since = level.time;
	botJump.retries = 0;
	botJump.chain = chain;
	botJump.simState = BOTSIM_NONE;
	botJump.simTries = botJump.simRuns = botJump.simMs = botJump.simMovers = 0;
	botJump.goTime = 0;
	coopNavPathInfo_t li;
	const int n = CoopNav_FindPath( mesh, feet, j->runMesh, way, botMesh.area, BOT_MESH_MAX, &li );
	const qboolean walk = (qboolean)( n >= 1 && ( li.status == COOPNAV_PATH_FULL
		|| ( li.status == COOPNAV_PATH_PARTIAL && li.startComp == li.goalComp ) ) );
	if ( walk && DistanceHorizontalSquared( feet, j->run ) > 48 * 48 ) {
		for ( int i = 0; i < n; i++ ) {
			VectorCopy( way[i], botMesh.pts[i] );
			botMesh.pts[i][2] -= playerMins[2];
		}
		botMesh.num = n;
		botMesh.more = (qboolean)( li.status != COOPNAV_PATH_FULL || n >= BOT_MESH_MAX );
	} else {
		botJump.phase = BOTJ_APPROACH;		// by its run-up start already (or no walk there: straight at it)
	}
	Com_sprintf( why, whySize, "jump %d L%d (line %d, %d of a chain to piece %d), run-up %.0f %.0f %.0f, %d corners", ji, j->L,
		j->line, chain, info->goalComp, j->run[0], j->run[1], j->run[2], botMesh.num );
	Bot_Event( "jump route: pieces %d -> %d over %s", info->startComp, info->goalComp, why );
	return qtrue;
}

// the jump's run-up start as an origin (for the walk there)
static void Bot_JumpRunOrigin( vec3_t out ) {
	Bot_JumpRunSpot( &botJumps[botJump.idx], out );
	out[2] -= playerMins[2];
}

static const char *botMeshStatusWords[] = { "", "found", "its pieces do not join", "no mesh under us", "no mesh under the goal", "failed" };

static const char *Bot_MeshStatusWords( int status ) {
	return status == COOPNAV_PATH_FULL ? botMeshStatusWords[1] : status == COOPNAV_PATH_PARTIAL ? botMeshStatusWords[2]
		: status == COOPNAV_PATH_NOSTART ? botMeshStatusWords[3] : status == COOPNAV_PATH_NOGOAL ? botMeshStatusWords[4] : botMeshStatusWords[5];
}

// the way to the goal over the mesh into botMesh; qfalse and why (for the no-route event) when there is none
static qboolean Bot_PlanMesh( gentity_t *self, char *why, size_t whySize ) {
	Bot_MeshClear();
	if ( botJump.phase == BOTJ_LEG ) {
		Bot_JumpClear();				// planned again (the jump's walk was cut short, or a replan)
	}
	if ( !bot_mesh->integer ) {
		Q_strncpyz( why, "bot_mesh 0", whySize );
		return qfalse;
	}
	int state;
	coopNavMesh_t *mesh = G_CoopNavMesh( &state );
	if ( !mesh ) {
		botMesh.waitBuild = (qboolean)( state == 0 || state == 1 );		// (none yet, building)
		Com_sprintf( why, whySize, "navigation mesh %s", G_CoopNavStateName() );
		return qfalse;
	}
	static float way[BOT_MESH_MAX][3];
	vec3_t a, b;
	VectorCopy( self->currentOrigin, a );
	VectorCopy( bot.goal, b );
	a[2] += playerMins[2];
	b[2] += playerMins[2];
	coopNavPathInfo_t info;
	const int n = CoopNav_FindPath( mesh, a, b, way, botMesh.area, BOT_MESH_MAX, &info );
	// a partial way within one connected piece was cut short (the search's own limit): walked, then planned again
	const qboolean cut = (qboolean)( info.status == COOPNAV_PATH_PARTIAL && info.startComp >= 0 && info.startComp == info.goalComp );
	if ( ( info.status != COOPNAV_PATH_FULL && !cut ) || n < 1 ) {
		if ( info.status == COOPNAV_PATH_PARTIAL && Bot_PlanJumpLeg( self, mesh, &info, way, why, whySize ) ) {
			return qtrue;				// over a gap: walk to the first jump's run-up (bot_jumps)
		}
		if ( info.status == COOPNAV_PATH_PARTIAL && strstr( why, "no jump joins" ) ) {
			return qfalse;
		}
		Com_sprintf( why, whySize, "navigation mesh: %s", Bot_MeshStatusWords( info.status ) );
		return qfalse;
	}
	for ( int i = 0; i < n; i++ ) {
		VectorCopy( way[i], botMesh.pts[i] );
		botMesh.pts[i][2] -= playerMins[2];
	}
	const qboolean more = (qboolean)( cut || n >= BOT_MESH_MAX );
	if ( !more && ( DistanceHorizontalSquared( botMesh.pts[n - 1], bot.goal ) > bot.goalRadius * bot.goalRadius
		|| fabs( botMesh.pts[n - 1][2] - bot.goal[2] ) >= 96 ) ) {
		// the way's end is not where the goal counts as reached (the goal is off the mesh: a ledge, a crate's top)
		Com_sprintf( why, whySize, "navigation mesh: its way ends %.0f from the goal", Distance( botMesh.pts[n - 1], bot.goal ) );
		return qfalse;
	}
	botMesh.num = n;
	botMesh.more = more;
	Com_sprintf( why, whySize, "%d corners, %d polygons%s, the goal %.0f off the mesh", n, info.polys, botMesh.more ? ", cut short" : "",
		info.goalOff );
	return qtrue;
}

// a walk from one spot to another with no rise a step does not take: Bot_ClearWalk's slanted box goes over a ledge or
// a slope too steep to walk (yavin_trial, on the way to 555 372 90), so the floor is looked for every 8 units: it may
// rise 18 at a time and must be flat enough to stand on
static qboolean Bot_StepWalk( gentity_t *self, const vec3_t from, const vec3_t to ) {
	if ( !Bot_ClearWalk( self, from, to ) ) {
		return qfalse;
	}
	const float flat = (float)sqrt( DistanceHorizontalSquared( from, to ) );
	int n = (int)ceil( flat / 8 );
	n = n < 1 ? 1 : n > 256 ? 256 : n;
	const vec3_t fmins = { -12, -12, 0 }, fmaxs = { 12, 12, 1 };
	float last = 0;
	for ( int k = 0; k <= n; k++ ) {
		vec3_t at, down;
		VectorSubtract( to, from, at );
		VectorMA( from, (float)k / n, at, at );
		VectorCopy( at, down );
		down[2] -= 96;
		trace_t tr;
		gi.trace( &tr, at, fmins, fmaxs, down, self->s.number, MASK_PLAYERSOLID | MASK_WATER, G2_NOCOLLIDE, 0 );
		if ( tr.startsolid || tr.fraction >= 1.0f || tr.plane.normal[2] < MIN_WALK_NORMAL ) {
			return qfalse;			// (too steep to stand on: a slope the player slides down)
		}
		if ( k && tr.endpos[2] - last > STEPSIZE ) {
			return qfalse;
		}
		last = tr.endpos[2];
	}
	return qtrue;
}

static qboolean Bot_MeshReached( gentity_t *self, const vec3_t p ) {
	return (qboolean)( DistanceHorizontalSquared( self->currentOrigin, p ) < BOT_MESH_REACHED * BOT_MESH_REACHED
		&& fabs( self->currentOrigin[2] - p[2] ) < 64 );
}

// where to steer on the mesh's way (out stays the goal once its corners are behind us)
static void Bot_MeshSteer( gentity_t *self, vec3_t out ) {
	while ( botMesh.at < botMesh.num && Bot_MeshReached( self, botMesh.pts[botMesh.at] ) ) {
		botMesh.at++;
		bot.hops++;
	}
	if ( level.time >= botMesh.nextLook && botMesh.at < botMesh.num ) {
		// cut corners: the goal itself or the farthest of the next corners a walk gets to
		botMesh.nextLook = level.time + 250;
		vec3_t target;
		VectorCopy( bot.goal, target );
		if ( botJump.phase == BOTJ_LEG ) {
			Bot_JumpRunOrigin( target );		// the walk ends at the jump's run-up start, not at the goal
		}
		if ( !botMesh.more && bot.blockDoor == ENTITYNUM_NONE && Bot_StepWalk( self, self->currentOrigin, target ) ) {
			bot.hops += botMesh.num - botMesh.at;
			botMesh.at = botMesh.num;
		} else {
			const int last = botMesh.at + BOT_MESH_LOOK < botMesh.num - 1 ? botMesh.at + BOT_MESH_LOOK : botMesh.num - 1;
			for ( int k = last; k > botMesh.at; k-- ) {
				if ( Bot_StepWalk( self, self->currentOrigin, botMesh.pts[k] ) ) {
					bot.hops += k - botMesh.at;
					botMesh.at = k;
					break;
				}
			}
		}
	}
	if ( botMesh.at >= botMesh.num && botMesh.more ) {
		char why[96];
		if ( !Bot_PlanMesh( self, why, sizeof( why ) ) ) {
			Bot_Event( "the navigation mesh's way ends here: %s", why );
		}
	}
	if ( botJump.phase == BOTJ_LEG && botMesh.at >= botMesh.num && !botMesh.more ) {
		botJump.phase = BOTJ_APPROACH;			// at the run-up: the jump takes over (Bot_JumpStep)
		botJump.since = level.time;
		Bot_JumpRunOrigin( out );
	}
	if ( botMesh.at < botMesh.num ) {
		VectorCopy( botMesh.pts[botMesh.at], out );
		// a stretch lower than a standing player: crouched, from a little before it
		const int on = botMesh.at > 0 ? botMesh.at - 1 : 0;
		if ( botMesh.area[on] == COOPNAV_AREA_CROUCH || ( botMesh.area[botMesh.at] == COOPNAV_AREA_CROUCH
			&& DistanceHorizontalSquared( self->currentOrigin, out ) < 64 * 64 ) ) {
			bot.crouchUntil = level.time + 100;
		}
	}
}

// the doors on the mesh's way (Bot_Plan has scanned them; the mesh goes through every door): the way ends before the
// first one this player cannot open now and the bot waits there, as on a waypoint route. A door its switch opens
// counts as shut here: the bot goes and presses a switch on waypoint routes only.
static void Bot_MeshDoors( void ) {
	const qboolean wasBlocked = (qboolean)( bot.goalStatus == BOT_GOAL_BLOCKED );
	bot.goalStatus = BOT_GOAL_MOVING;			// (blocked again by Bot_Think at the door: pushed off, we walk back)
	for ( int i = 1; i < botMesh.num; i++ ) {
		const int d = Bot_DoorOnLink( botMesh.pts[i - 1], botMesh.pts[i] );
		if ( d < 0 || ( CoopDoor_Passable( botDoors[d].verdict ) && botDoors[d].verdict != COOP_DOOR_SWITCH ) ) {
			continue;
		}
		bot.blockDoor = botDoors[d].num;
		bot.blockDoorVerdict = botDoors[d].verdict;
		VectorCopy( botMesh.pts[i - 1], bot.blockStop );
		botMesh.num = i;
		botMesh.more = qfalse;
		if ( bot.blockDoorTold != bot.blockDoor ) {
			bot.blockDoorTold = bot.blockDoor;
			const gentity_t *door = &g_entities[bot.blockDoor];
			Bot_Event( "blocked by door %d %s (%s)", bot.blockDoor, door->targetname ? door->targetname : "",
				CoopDoor_Words( (coopDoorVerdict_t)bot.blockDoorVerdict ) );
		}
		return;
	}
	if ( wasBlocked ) {
		bot.blockDoorTold = ENTITYNUM_NONE;
		Bot_Event( "the way is open again" );
	}
}

// a route from where we stand to the goal; sets the goal's status
static void Bot_Plan( gentity_t *self ) {
	if ( botJump.phase >= BOTJ_APPROACH ) {
		return;							// a jump under way plans again once it is over
	}
	BotLinks_Build( self );				// once per level: the extra links between the graph's pieces
	bot.pathLen = bot.pathAt = 0;
	Bot_MeshClear();
	bot.nextPlan = level.time + 1500;
	const qboolean clearWalk = Bot_ClearWalk( self, self->currentOrigin, bot.goal );	// straight there, unless by a crusher
	if ( clearWalk && !Bot_CrusherOnWay( self->currentOrigin, bot.goal ) ) {
		Q_strncpyz( bot.how, "direct", sizeof( bot.how ) );
		if ( bot.blockDoor != ENTITYNUM_NONE ) {
			bot.blockDoor = bot.blockDoorTold = ENTITYNUM_NONE;
			if ( bot.goalStatus == BOT_GOAL_BLOCKED ) {
				bot.goalStatus = BOT_GOAL_MOVING;
				Bot_Event( "the way is open again" );
			}
		}
		return;
	}
	int start = Bot_NearestNode( self, self->currentOrigin, qtrue );
	if ( start == NODE_NONE ) {
		// off the graph (no clear walk to a waypoint): what can a player do from here to the nearest ones
		botNumStarts = BotLinks_FromPoint( self, self->currentOrigin, Bot_ForceLevel( self ), botStarts, BOT_MAX_STARTS );
		start = botNumStarts ? BOT_LINK_START
			: ( self->waypoint != WAYPOINT_NONE && self->waypoint >= 0 ) ? self->waypoint : Bot_NearestNode( self, self->currentOrigin, qfalse );
	}
	bot.goalNode = Bot_NearestNode( self, bot.goal, qfalse );
	Bot_ScanDoors( self );
	const int wasBlock = bot.blockDoor;
	bot.blockDoor = ENTITYNUM_NONE;
	if ( bot_mesh->integer != 2 && start != NODE_NONE && bot.goalNode != NODE_NONE && !Bot_PlanPath( start, bot.goalNode, qfalse )
		&& Bot_PlanPath( start, bot.goalNode, qtrue ) ) {
		// only doors close the way: walk up to the first one we cannot open and wait there, saying which
		for ( int k = 1; k < bot.pathLen; k++ ) {
			vec3_t a, b;
			navigator.GetNodePosition( bot.path[k - 1], a );
			navigator.GetNodePosition( bot.path[k], b );
			const int door = Bot_DoorOnLink( a, b );
			if ( door >= 0 && !CoopDoor_Passable( botDoors[door].verdict ) ) {
				bot.blockDoor = botDoors[door].num;
				bot.blockDoorVerdict = botDoors[door].verdict;
				VectorCopy( a, bot.blockStop );
				bot.pathLen = k;
				break;
			}
		}
		if ( bot.blockDoor != ENTITYNUM_NONE ) {
			if ( bot.blockDoorTold != bot.blockDoor ) {
				bot.blockDoorTold = bot.blockDoor;
				const gentity_t *door = &g_entities[bot.blockDoor];
				Bot_Event( "blocked by door %d %s (%s)", bot.blockDoor, door->targetname ? door->targetname : "",
					CoopDoor_Words( (coopDoorVerdict_t)bot.blockDoorVerdict ) );
			}
			if ( bot.goalStatus == BOT_GOAL_BLOCKED ) {
				bot.goalStatus = BOT_GOAL_MOVING;	// walk back to the door if we were pushed off
			}
			Q_strncpyz( bot.how, "nav", sizeof( bot.how ) );
			return;
		}
	}
	if ( start == BOT_LINK_START && bot.pathLen && bot.pathLink[0] == BOT_LINK_START ) {
		Bot_Event( "off the waypoints: a %s from here by %.0f %.0f %.0f to waypoint %d first (%d ways measured)",
			CoopMove_LinkWords( (coopLinkKind_t)bot.startLink.kind ), bot.startLink.takeoff[0], bot.startLink.takeoff[1],
			bot.startLink.takeoff[2], bot.path[0], botNumStarts );
	}
	if ( bot.goalStatus == BOT_GOAL_BLOCKED && bot.pathLen ) {
		bot.goalStatus = BOT_GOAL_MOVING;			// the door opened: on we go
		bot.blockDoorTold = ENTITYNUM_NONE;
		const char *again = NULL;					// or it is still shut, and its switch may be tried again
		for ( int d = 0; d < botNumDoors && wasBlock != ENTITYNUM_NONE; d++ ) {
			if ( botDoors[d].num == wasBlock && botDoors[d].verdict == COOP_DOOR_SWITCH ) {
				again = g_entities[wasBlock].targetname ? g_entities[wasBlock].targetname : "";
			}
		}
		if ( again ) {
			Bot_Event( "door %d %s: still shut; its switch is tried again", wasBlock, again );
		} else {
			Bot_Event( "the way is open again" );
		}
	}
	if ( start != NODE_NONE && bot.goalNode != NODE_NONE && !bot.pathLen && !botFallOpen && bot_navCosts->integer
		&& Bot_AnyFallClosed() ) {
		// the links we fell off close every way on: walk one again (a knockback, not the link, may have thrown us)
		botFallOpen = qtrue;
		Bot_Plan( self );
		botFallOpen = qfalse;
		if ( bot.pathLen || !Q_stricmp( bot.how, "direct" ) ) {
			Bot_Event( "the only way on is over a link we fell off: walking it again" );
		}
		return;
	}
	if ( ( start == NODE_NONE || bot.goalNode == NODE_NONE || !bot.pathLen ) && clearWalk ) {
		bot.pathLen = bot.pathAt = 0;
		Q_strncpyz( bot.how, "direct", sizeof( bot.how ) );		// past the crusher after all: no other way
		return;
	}
	if ( start == NODE_NONE || bot.goalNode == NODE_NONE || !bot.pathLen ) {
		// the waypoints have no route: over the navigation mesh, if it has one
		bot.pathLen = bot.pathAt = 0;
		char why[96];
		if ( Bot_PlanMesh( self, why, sizeof( why ) ) ) {
			const qboolean again = (qboolean)( !Q_stricmp( bot.how, "mesh" ) && VectorCompare( botMesh.toldGoal, bot.goal ) );
			Q_strncpyz( bot.how, "mesh", sizeof( bot.how ) );
			VectorCopy( bot.goal, botMesh.toldGoal );
			if ( !again ) {
				Bot_Event( "over the navigation mesh (%s): %s (nodes %d -> %d)", why,
					bot_mesh->integer == 2 ? "bot_mesh 2, the waypoints not asked" : "the waypoints have no route", start, bot.goalNode );
			}
			Bot_MeshDoors();
			return;
		}
		bot.goalStatus = BOT_GOAL_NOPATH;
		Bot_Event( "no route over the waypoints from %.0f %.0f %.0f to %.0f %.0f %.0f (nodes %d -> %d), none over the mesh (%s)",
			self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2], bot.goal[0], bot.goal[1], bot.goal[2],
			start, bot.goalNode, why );
		return;
	}
	Q_strncpyz( bot.how, "nav", sizeof( bot.how ) );
}

static qboolean Bot_GoalFellTooOften( void );
static void Bot_DeathSeen( gentity_t *self );
static int Bot_GoalFalls( void );

static void Bot_SetGoal( const vec3_t point, float radius ) {
	gentity_t *self = &g_entities[0];
	if ( self->health <= 0 && !bot.deadSeen ) {
		Bot_DeathSeen( self );			// a goto between the death and our first dead frame: the fall was the old goal's
	}
	botRide.active = qfalse;			// a new goal ends any ride
	botStraight.active = qfalse;		// and a straight run
	Bot_JumpAbort( "a new goal" );		// and a jump
	Bot_SwitchDrop();					// and any switch press
	memset( botSwitchOpens, 0, sizeof( botSwitchOpens ) );
	VectorCopy( point, bot.goal );
	bot.goalRadius = CoopMove_ArriveRadius( radius );		// the route's own (at least 8; none given: 48)
	bot.goalStatus = BOT_GOAL_MOVING;
	bot.goalSetTime = bot.progressTime = bot.stallSince = level.time;
	bot.stallStep = 0;
	VectorCopy( self->currentOrigin, bot.progressFrom );
	bot.hops = 0;
	bot.blockNum = ENTITYNUM_NONE;
	bot.blockDoor = bot.blockDoorTold = ENTITYNUM_NONE;
	bot.pitSince = bot.pitReplans = 0;
	if ( Bot_GoalFellTooOften() ) {
		bot.goalStatus = BOT_GOAL_NOPATH;		// the same goal again, lately: still over the drop
		bot.pathLen = bot.pathAt = 0;
		Bot_MeshClear();
		Bot_Event( "still unreachable: fell into a pit %d times on the way here lately", bot.fallCount );
		return;
	}
	if ( !Bot_GoalFalls() ) {
		bot.fallCount = 0;
	}
	if ( self->health <= 0 ) {
		bot.pathLen = bot.pathAt = 0;
		Bot_MeshClear();
		bot.replan = qtrue;		// a plan from a pit's bottom is no plan: once revived
		return;
	}
	Bot_Plan( self );
}

// we died in a pit walking our goal. The pit guard stops walks over drops it sees; this covers what it cannot (a
// knockback, a slide, a stretch the waypoints cross): the link we were on is blamed a little, and a goal we keep
// falling short of is unreachable for a while
#define BOT_FALLS_UNREACHABLE	2
#define BOT_FALL_LINK_COUNT		3			// the saved cost of a fall on a graph link (10 closes it for good runs)
#define BOT_FALL_MS				60000		// a goal fallen short of, a link fallen off: given up this long
static qboolean Bot_GoalFellTooOften( void ) {
	return (qboolean)( bot.fallCount >= BOT_FALLS_UNREACHABLE && DistanceSquared( bot.fallGoal, bot.goal ) < 1.0f
		&& level.time - bot.fallTime < BOT_FALL_MS );
}

static qboolean Bot_EnemyLately( void );
static void Bot_HopDone( int k, coopHopVerdict_t verdict, const char *why );
static coopHopVerdict_t Bot_HopFailure( qboolean died );

// the goal's falls, kept until the goal changes or we arrive (the supervisor names them as the reason it gave up)
static int Bot_GoalFalls( void ) {
	return DistanceSquared( bot.fallGoal, bot.goal ) < 1.0f ? bot.fallCount : 0;
}

// how far p lies from the stretch a-b, sideways (2D)
static float Bot_OffStretch( const vec3_t p, const vec3_t a, const vec3_t b ) {
	const float dx = b[0] - a[0], dy = b[1] - a[1];
	const float len2 = dx * dx + dy * dy;
	float t = len2 > 0 ? ( ( p[0] - a[0] ) * dx + ( p[1] - a[1] ) * dy ) / len2 : 0;
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	const float ex = p[0] - ( a[0] + t * dx ), ey = p[1] - ( a[1] + t * dy );
	return (float)sqrt( ex * ex + ey * ey );
}

#define BOT_FALL_ON_LINK		48.0f		// we went over the edge this near the stretch: the stretch is to blame

static void Bot_NoteFall( void ) {
	if ( !G_CoopDiedFalling() || bot.goalStatus != BOT_GOAL_MOVING ) {
		return;
	}
	const qboolean onPath = (qboolean)( bot.pathAt < bot.pathLen );
	const int link = onPath ? bot.pathLink[bot.pathAt] : -1;
	if ( onPath && link >= 0 ) {
		Bot_Event( "fell into a pit on an extra link to waypoint %d: the hop's verdict is its own", bot.path[bot.pathAt] );
	} else if ( onPath && link == -1 && bot.pathAt > 0 ) {
		const int from = bot.path[bot.pathAt - 1], to = bot.path[bot.pathAt];
		vec3_t a, b;
		navigator.GetNodePosition( from, a );
		navigator.GetNodePosition( to, b );
		const float off = Bot_OffStretch( bot.lastGround, a, b );
		if ( Bot_EnemyLately() ) {
			Bot_Event( "fell into a pit between waypoints %d and %d with an enemy about: the link is not blamed", from, to );
		} else if ( off > BOT_FALL_ON_LINK ) {
			Bot_Event( "fell into a pit %.0f off the link between waypoints %d and %d (a corner cut): not blamed", off, from, to );
		} else {
			Bot_NoteLink( from, to, BOT_FALL_LINK_COUNT );
			const int i = Bot_BadLink( from, to, qfalse );
			if ( i >= 0 ) {
				botBadLinks[i].fallUntil = level.time + BOT_FALL_MS;
			}
			Bot_Event( "fell into a pit between waypoints %d and %d: that link is closed for %d s", from, to, BOT_FALL_MS / 1000 );
		}
	} else {
		Bot_Event( "fell into a pit (%s, waypoint %d of %d): no link to blame", bot.how, bot.pathAt, bot.pathLen );
	}
	if ( Bot_GoalFalls() ) {
		bot.fallCount++;				// the same goal: counted until it changes or we get there
	} else {
		VectorCopy( bot.goal, bot.fallGoal );
		bot.fallCount = 1;
	}
	bot.fallTime = level.time;
	bot.fallExpired = qfalse;
	if ( Bot_GoalFellTooOften() ) {
		// the way we know ends over a drop (the last stretch from the nearest waypoint, a ramp not out): the goal
		// stays, but we stop walking into the pit for it for a while, or until a teleport puts us elsewhere
		bot.goalStatus = BOT_GOAL_NOPATH;
		bot.pathLen = bot.pathAt = 0;
		Bot_MeshClear();
		Bot_Event( "fell into a pit %d times on the way to %.0f %.0f %.0f: unreachable from here for %d s", bot.fallCount,
			bot.goal[0], bot.goal[1], bot.goal[2], BOT_FALL_MS / 1000 );
	}
}

// our first frame dead (or a goto before it): the hop under way and a pit fall are judged once
static void Bot_DeathSeen( gentity_t *self ) {
	bot.deadSeen = qtrue;
	if ( bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen ) {
		// a death in a pit's falling trigger with no enemy about is the hop's own failure (a jump that lands in a
		// pit); any other death says nothing about the link
		const qboolean fell = (qboolean)( G_CoopDiedFalling() && !Bot_EnemyLately() );
		Bot_HopDone( bot.hopAt, Bot_HopFailure( (qboolean)!fell ), fell ? "fell into a pit" : "died on the way" );
	}
	Bot_NoteFall();
}

// a goal we gave up for its falls: once BOT_FALL_MS have gone by, the world may have changed (a ramp out)
static void Bot_FallsExpired( gentity_t *self ) {
	if ( bot.goalStatus != BOT_GOAL_NOPATH || bot.fallExpired || Bot_GoalFalls() < BOT_FALLS_UNREACHABLE
		|| Bot_GoalFellTooOften() ) {
		return;
	}
	bot.fallExpired = qtrue;
	bot.goalStatus = BOT_GOAL_MOVING;
	VectorCopy( self->currentOrigin, bot.progressFrom );
	bot.progressTime = bot.stallSince = level.time;
	bot.stallStep = 0;
	bot.pitSince = bot.pitReplans = 0;
	Bot_Plan( self );
	Bot_Event( "the falls on the way to %.0f %.0f %.0f are %d s old: planned again", bot.goal[0], bot.goal[1], bot.goal[2],
		BOT_FALL_MS / 1000 );
}

// alive again (a revive) or put somewhere else (a teleport: setviewpos, a script): the path still starts where we were
#define BOT_TELEPORT_MOVE		48.0f		// a frame's move this far sideways (or twice that up or down) with the bit's
										// change is a teleport; the bit also flips on a duck in the air, in place
static void Bot_ReplanIfMoved( gentity_t *self, qboolean revived ) {
	const int bit = self->client->ps.eFlags & EF_TELEPORT_BIT;
	const qboolean jumped = (qboolean)( DistanceHorizontalSquared( self->currentOrigin, bot.lastOrigin ) > BOT_TELEPORT_MOVE * BOT_TELEPORT_MOVE
		|| fabs( self->currentOrigin[2] - bot.lastOrigin[2] ) > 2 * BOT_TELEPORT_MOVE );
	const qboolean teleported = (qboolean)( bit != bot.teleportBit && jumped && !revived );	// the revive's own move is not one
	bot.teleportBit = bit;
	VectorCopy( self->currentOrigin, bot.lastOrigin );
	if ( teleported && bot.fallCount ) {
		bot.fallCount = 0;			// somewhere else now: the falls said nothing about the way from here
	}
	if ( !bot.replan && !teleported ) {
		return;
	}
	bot.replan = qfalse;
	if ( ( botRide.active && !botRide.hop ) || botStraight.active ) {
		return;		// a route's ride carries us, or a straight run: its own steps say where to go
	}
	if ( ( bot.goalStatus != BOT_GOAL_MOVING && bot.goalStatus != BOT_GOAL_BLOCKED && bot.goalStatus != BOT_GOAL_NOPATH )
		|| Bot_GoalFellTooOften() ) {
		return;		// no goal, or arrived / stuck, or one we keep falling to our death for: as it was
	}
	bot.goalStatus = BOT_GOAL_MOVING;	// the same goal, from here (not a new one: the walk it belongs to goes on)
	VectorCopy( self->currentOrigin, bot.progressFrom );
	bot.progressTime = bot.stallSince = level.time;
	bot.stallStep = 0;
	bot.pitSince = bot.pitReplans = 0;
	if ( botRide.hop ) {
		botRide.active = qfalse;	// a ride link's hop is over: Bot_Plan's direct walk would leave it standing
	}
	Bot_SwitchDrop();				// a press from where we were (the plan starts one again if the door is still ahead)
	Bot_Plan( self );
	Bot_Event( "planned again from %.0f %.0f %.0f (%s)", self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2],
		revived ? "alive again" : "moved" );
}

// the waypoint at path index k is reached: near it for a graph link; for an extra link also on the ground at its
// floor (a bot under a ledge it failed to jump onto is not there)
static qboolean Bot_Reached( gentity_t *self, int k, const vec3_t pos ) {
	if ( DistanceHorizontalSquared( self->currentOrigin, pos ) >= 40 * 40 ) {
		return qfalse;
	}
	if ( !Bot_PathLink( k ) ) {
		return (qboolean)( fabs( self->currentOrigin[2] - pos[2] ) < 72 );
	}
	if ( self->client->ps.groundEntityNum == ENTITYNUM_NONE ) {
		return qfalse;
	}
	vec3_t top, bottom;
	const vec3_t mins = { -8, -8, 0 }, maxs = { 8, 8, 1 };
	VectorSet( top, pos[0], pos[1], pos[2] + 8 );
	VectorSet( bottom, pos[0], pos[1], pos[2] - 200 );
	trace_t tr;
	gi.trace( &tr, top, mins, maxs, bottom, self->s.number, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
	const float floor = tr.fraction < 1.0f && !tr.startsolid ? tr.endpos[2] : pos[2] - 24;
	return (qboolean)( fabs( self->currentOrigin[2] + self->mins[2] - floor ) < 16 );
}

static void Bot_HopWords( int k, char *out, size_t size ) {
	if ( bot.pathLink[k] == BOT_LINK_START ) {
		Com_sprintf( out, size, "from where it stood to waypoint %d", bot.path[k] );
	} else {
		Com_sprintf( out, size, "from waypoint %d to %d", k > 0 ? bot.path[k - 1] : -1, bot.path[k] );
	}
}

// the link hop to path index k is over: crossed, failed (why), or over uncounted (why: a death, an enemy on the way)
static void Bot_HopDone( int k, coopHopVerdict_t verdict, const char *why ) {
	botLink_t *l = Bot_PathLink( k );
	if ( !l ) {
		return;
	}
	char words[96];
	Bot_HopWords( k, words, sizeof( words ) );
	if ( bot.pathLink[k] != BOT_LINK_START && ( verdict == COOP_HOP_CROSSED || verdict == COOP_HOP_FAILED ) ) {
		BotLinks_Note( l, (qboolean)( verdict == COOP_HOP_CROSSED ) );
	}
	if ( l->needForce ) {
		Q_strcat( words, sizeof( words ), va( " (Force jump %d)", l->needForce ) );
	}
	if ( verdict == COOP_HOP_CROSSED ) {
		Bot_Event( "took a %s %s", CoopMove_LinkWords( (coopLinkKind_t)l->kind ), words );
	} else if ( verdict == COOP_HOP_FAILED ) {
		Bot_Event( "the %s link %s failed (%s)", CoopMove_LinkWords( (coopLinkKind_t)l->kind ), words, why );
	} else {
		Bot_Event( "the %s link %s was not crossed, not counted (%s%s)", CoopMove_LinkWords( (coopLinkKind_t)l->kind ), words,
			why, bot.hopEnemy ? ", an enemy about" : "" );
	}
	bot.hopAt = -1;
}

// a hop that did not get across: the link's failure, unless the bot died or met an enemy on the way
static coopHopVerdict_t Bot_HopFailure( qboolean died ) {
	return CoopMove_HopVerdict( 0, 1, died, bot.hopEnemy );
}

// an enemy about lately: a stall then is the fight's, not the way's
static qboolean Bot_EnemyLately( void ) {
	return (qboolean)( bot.enemy != ENTITYNUM_NONE || level.time - bot.lastEnemyTime < 3000 );
}

static qboolean Bot_OnMover( const gentity_t *self, int mover ) {
	const int ground = self->client->ps.groundEntityNum;
	if ( ground == mover ) {
		return qtrue;
	}
	return (qboolean)( ground >= 0 && ground < ENTITYNUM_WORLD && g_entities[ground].teammaster == &g_entities[mover] );
}

static void Bot_RideFailed( gentity_t *self, const char *why ) {
	if ( botRide.hop && bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen ) {
		botRide.active = qfalse;
		Bot_HopDone( bot.hopAt, Bot_HopFailure( qfalse ), why );
		Bot_Plan( self );
		return;
	}
	botRide.active = qfalse;
	bot.goalStatus = BOT_GOAL_STUCK;
	Bot_Event( "the ride on %d failed (%s)", botRide.mover, why );
}

// a player's box over the lift's top by 4 or more, its feet on the top give or take a step
static qboolean Bot_Aboard( const gentity_t *p, const gentity_t *m ) {
	if ( !p || !p->client || p->health <= 0 ) {
		return qfalse;
	}
	for ( int i = 0; i < 2; i++ ) {
		if ( p->currentOrigin[i] + p->maxs[i] < m->absmin[i] + 1 + 4 || p->currentOrigin[i] + p->mins[i] > m->absmax[i] - 1 - 4 ) {
			return qfalse;
		}
	}
	return (qboolean)( fabs( p->currentOrigin[2] + p->mins[2] - ( m->absmax[2] - 1 ) ) < 20 );
}

// a player standing at p would be in one of the lift's walk-in controls (it would set the lift off)
// (its brushes, as G_TouchTriggers tests them. A switched-off one counts: its script switches it back on 2 s into the
// cell elevator's 8 s trip, and a bot waiting in it then starts the trip over. A trigger_once that went off does not)
static qboolean Bot_InWalkInControl( const vec3_t p ) {
	vec3_t mins, maxs;
	VectorAdd( p, playerMins, mins );
	VectorAdd( p, playerMaxs, maxs );
	for ( int k = 0; k < botRide.numControls; k++ ) {
		const gentity_t *t = &g_entities[botRide.control[k].num];
		if ( botRide.control[k].use || !t->inuse || !( t->contents & CONTENTS_TRIGGER ) ) {
			continue;
		}
		if ( gi.EntityContact( mins, maxs, t ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

// where to wait off the lift (for the partner's trip, or out from under it): our wait point when that is off the lift
// and in none of its walk-in triggers, else the nearest place a walk reaches beside it (28 or 64 out from an edge)
static void Bot_RideStepOffSpot( gentity_t *self, const gentity_t *m ) {
	botRide.stepOffSet = qtrue;
	VectorCopy( botRide.wait, botRide.stepOff );
	const qboolean waitOver = (qboolean)( botRide.wait[0] + playerMaxs[0] > m->absmin[0] && botRide.wait[0] + playerMins[0] < m->absmax[0]
		&& botRide.wait[1] + playerMaxs[1] > m->absmin[1] && botRide.wait[1] + playerMins[1] < m->absmax[1] );
	if ( !waitOver && !Bot_InWalkInControl( botRide.wait ) ) {
		return;
	}
	float best = -1;
	for ( int side = 0; side < 4; side++ ) {
		for ( int far = 0; far < 2; far++ ) {
			const int axis = side >> 1;
			const float out = far ? 64.0f : 28.0f;
			vec3_t p;
			VectorCopy( self->currentOrigin, p );
			p[axis] = ( side & 1 ) ? m->absmax[axis] + out : m->absmin[axis] - out;
			if ( Bot_InWalkInControl( p ) || !Bot_ClearWalk( self, self->currentOrigin, p, MASK_PLAYERSOLID & ~CONTENTS_BODY ) ) {
				continue;
			}
			const float d = DistanceHorizontalSquared( self->currentOrigin, p );
			if ( best < 0 || d < best ) {
				best = d;
				VectorCopy( p, botRide.stepOff );
			}
		}
	}
	if ( best < 0 ) {
		botRide.stepOffSet = qfalse;					// look again in a while (the partner may stand in the way)
		botRide.nextStepOffLook = level.time + 1000;
		if ( !botRide.noStepOffTold ) {
			botRide.noStepOffTold = qtrue;
			Bot_Event( "no place off the lift %d to wait at: waiting where the ride began", botRide.mover );
		}
		return;
	}
	Bot_Event( "off the lift %d to wait: at %.0f %.0f %.0f", botRide.mover, botRide.stepOff[0], botRide.stepOff[1], botRide.stepOff[2] );
}

// a player standing at x y (feet on `feet`) meets the trigger's brushes, as G_TouchTriggers tests it. The box is 5
// narrower each side: Bot_RidePress stops within 4 of the spot
static qboolean Bot_SpotTouches( const gentity_t *t, float x, float y, float feet ) {
	const vec3_t mins = { x + playerMins[0] + 5, y + playerMins[1] + 5, feet + 1 };
	const vec3_t maxs = { x + playerMaxs[0] - 5, y + playerMaxs[1] - 5, feet - playerMins[2] + playerMaxs[2] - 1 };
	return gi.EntityContact( mins, maxs, t );
}

// the control to set off from here (onLift: standing on the lift's top, else beside it), standing on feet, and where:
// the switched-on one whose spot is nearest prefer. -1: none (*switchedOff: one is there, but a script switched it off)
static int Bot_RidePickControl( gentity_t *self, const gentity_t *m, float feet, qboolean onLift, const vec3_t prefer, vec3_t at,
	qboolean *switchedOff ) {
	const float lmin[2] = { m->absmin[0] + 1, m->absmin[1] + 1 }, lmax[2] = { m->absmax[0] - 1, m->absmax[1] - 1 };
	int best = -1;
	float bestD = 0;
	int contacts = 0;
	qboolean capTold = qfalse;
	for ( int k = 0; k < botRide.numControls; k++ ) {
		const gentity_t *t = &g_entities[botRide.control[k].num];
		if ( !t->inuse || !( t->contents & CONTENTS_TRIGGER ) || botRide.control[k].misses >= BOT_RIDE_MISSES ) {
			continue;		// (a trigger_once that went off; one that did not answer)
		}
		const float tmin[3] = { t->absmin[0] + 1, t->absmin[1] + 1, t->absmin[2] + 1 };
		const float tmax[3] = { t->absmax[0] - 1, t->absmax[1] - 1, t->absmax[2] - 1 };
		float spot[2];
		if ( !CoopMove_RidePressSpot( lmin, lmax, tmin, tmax, feet, onLift, prefer, spot ) ) {
			continue;
		}
		if ( t->svFlags & SVF_INACTIVE ) {
			*switchedOff = qtrue;
			continue;
		}
		contacts++;
		if ( !Bot_SpotTouches( t, spot[0], spot[1], feet ) ) {
			// its brushes fill only part of its box (kejim_base's coolant elevator: trigger 130 covers the landing in
			// front of the lift, not the lift's top): the nearest point of the region, on a grid, that meets them
			const float grow = COOP_RIDE_HALF - COOP_RIDE_IN_TRIGGER;
			qboolean found = qfalse;
			float foundD = 0;
			// from the side nearest the bot (where the cap stops it, the nearer points are done)
			const float x0 = tmin[0] - grow, x1 = tmax[0] + grow, y0 = tmin[1] - grow, y1 = tmax[1] + grow;
			const qboolean xDown = (qboolean)( fabs( self->currentOrigin[0] - x1 ) < fabs( self->currentOrigin[0] - x0 ) );
			const qboolean yDown = (qboolean)( fabs( self->currentOrigin[1] - y1 ) < fabs( self->currentOrigin[1] - y0 ) );
			const int nx = (int)( ( x1 - x0 ) / 4 ), ny = (int)( ( y1 - y0 ) / 4 );
			for ( int ix = 0; ix <= nx && contacts < BOT_RIDE_CONTACTS; ix++ ) {
				const float x = xDown ? x1 - ix * 4 : x0 + ix * 4;
				for ( int iy = 0; iy <= ny && contacts < BOT_RIDE_CONTACTS; iy++ ) {
					const float y = yDown ? y1 - iy * 4 : y0 + iy * 4;
					const float p[2] = { x, y };
					if ( !CoopMove_RideSpotOk( lmin, lmax, tmin, tmax, feet, onLift, p ) ) {
						continue;
					}
					contacts++;
					if ( !Bot_SpotTouches( t, x, y, feet ) ) {
						continue;
					}
					const float d = ( x - prefer[0] ) * ( x - prefer[0] ) + ( y - prefer[1] ) * ( y - prefer[1] );
					if ( !found || d < foundD ) {
						found = qtrue;
						foundD = d;
						spot[0] = x;
						spot[1] = y;
					}
				}
			}
			if ( contacts >= BOT_RIDE_CONTACTS && !capTold ) {
				capTold = qtrue;
				Bot_Event( "the search for a place to set off trigger %d stopped at %d brush tests%s", t->s.number, BOT_RIDE_CONTACTS,
					found ? "" : ": none found" );
			}
			if ( !found ) {
				continue;
			}
		}
		// a walk gets there (on floor all the way: not across the open shaft of a lift resting at the other stop)
		const vec3_t to = { spot[0], spot[1], feet - playerMins[2] };
		if ( !Bot_ClearWalk( self, self->currentOrigin, to, MASK_PLAYERSOLID & ~CONTENTS_BODY ) ) {
			continue;
		}
		const float d = ( spot[0] - prefer[0] ) * ( spot[0] - prefer[0] ) + ( spot[1] - prefer[1] ) * ( spot[1] - prefer[1] );
		if ( best < 0 || d < bestD ) {
			best = k;
			bestD = d;
			VectorSet( at, spot[0], spot[1], feet - playerMins[2] );
		}
	}
	return best;
}

// to the control's spot and set it off there: a use-button one wants use (looking its way, Bot_Think aims), a walk-in
// one goes off as we stand in it. qtrue: out is where to walk. Gives it up after 4 s there with the lift still
static qboolean Bot_RidePress( gentity_t *self, vec3_t out ) {
	botRideControl_t *c = &botRide.control[botRide.press];
	const gentity_t *t = &g_entities[c->num];
	if ( !t->inuse || !( t->contents & CONTENTS_TRIGGER ) ) {
		Bot_RideSetPress( -1, qfalse );				// gone (a trigger_once that went off)
		botRide.pressUntil = level.time + 500;
		return qfalse;
	}
	const float dist = (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, botRide.pressAt ) );
	const qboolean onLift = botRide.pressOnLift;
	switch ( CoopMove_RidePressStep( &botRide.pressState, level.time, dist <= 4, c->use, ( t->svFlags & SVF_INACTIVE ) != 0, onLift,
		t->delay, level.time >= botRide.nextUse ) ) {
	case COOP_PRESS_WALK:
		VectorCopy( botRide.pressAt, out );
		out[2] = self->currentOrigin[2];
		botRide.speed = CoopMove_ApproachSpeed( dist, 2 );
		return qtrue;
	case COOP_PRESS_TAP:
		botRide.nextUse = level.time + 800;
		bot.tapButtons[3] = BUTTON_USE;
		bot.tapUntil[3] = level.time + 250;
		return qfalse;
	case COOP_PRESS_OUT:
		c->misses++;							// (cleared when the lift moves)
		// fall through
	case COOP_PRESS_WENT:
		// a walk-in trigger went off (its script switched it off), or had its chance: out of it again. Standing on in it
		// sets the script off again and again, and each new run starts the lift's trip over: kejim_base's cell elevator
		// stayed up while the guest waited in its walk-in trigger (it comes back on 2 s into the 8 s trip). On the lift
		// we stand at its edge for it (the coolant elevator's trigger 130 is the landing in front of it): back to the
		// middle before the lift goes (130 sets it off 1 s after the touch), and once more if it did not go.
		// A use one switched off: it went
		botRide.pressUntil = level.time + ( c->use ? 3000 : onLift ? 2500 + t->delay : 10000 );
		Bot_RideSetPress( -1, qfalse );
		return qfalse;
	case COOP_PRESS_GIVE_UP:
		Bot_Event( "the lift %d did not answer trigger %d", botRide.mover, c->num );
		c->misses++;
		botRide.pressUntil = level.time + 3000;
		Bot_RideSetPress( -1, qfalse );
		return qfalse;
	default:
		return qfalse;
	}
}

// where to go on a ride; qfalse: stand still. Ends the ride when it fails or (bot_ride) when we are off.
static qboolean Bot_RideSteer( gentity_t *self, vec3_t out ) {
	gentity_t *m = &g_entities[botRide.mover];
	if ( !m->inuse ) {
		Bot_RideFailed( self, "the lift is gone" );
		return qfalse;
	}
	if ( level.time - botRide.rideSince > BOT_RIDE_MAX_MS ) {
		Bot_RideFailed( self, va( "no ride in %d s, %s", BOT_RIDE_MAX_MS / 1000, botRideWords[botRide.phase & 3] ) );
		return qfalse;
	}
	if ( Distance( m->currentOrigin, botRide.lastOrigin ) > 0.5f ) {
		botRide.stillSince = botRide.comeSince = level.time;
		VectorCopy( m->currentOrigin, botRide.lastOrigin );
		for ( int k = 0; k < botRide.numControls; k++ ) {
			botRide.control[k].misses = 0;			// it goes: its controls answer
		}
	}
	const qboolean resting = (qboolean)( level.time - botRide.stillSince >= 500 );
	vec3_t top;
	VectorSet( top, ( m->absmin[0] + m->absmax[0] ) * 0.5f, ( m->absmin[1] + m->absmax[1] ) * 0.5f, m->absmax[2] + 24 );
	const float feet = self->currentOrigin[2] + playerMins[2];
	const qboolean atStop = botRide.boardStop >= 0
		? (qboolean)( Distance( m->currentOrigin, botRide.boardStop ? m->pos2 : m->pos1 ) < 2 )
		: (qboolean)( fabs( m->absmax[2] - feet ) < 40 );
	// One rider at a time (two on a lift are pushed as one stuck body and it reverses on them; side by side on a small
	// lift the guest's box met the shaft's top frame). CoopMove_RideYield says who waits: never both.
	const gentity_t *partner = G_PlayerNum( 1 );
	const qboolean meAboard = (qboolean)( Bot_OnMover( self, botRide.mover ) || Bot_Aboard( self, m ) );
	const qboolean partnerAboard = Bot_Aboard( partner, m );
	qboolean partnerAt = qfalse;		// at the lift resting at our stop, about to get on
	if ( partner && partner->health > 0 && !partnerAboard && atStop && resting
		&& fabs( partner->currentOrigin[2] + partner->mins[2] - feet ) < 48 ) {
		float dx = (float)fabs( partner->currentOrigin[0] - top[0] ) - ( m->absmax[0] - m->absmin[0] ) * 0.5f;
		float dy = (float)fabs( partner->currentOrigin[1] - top[1] ) - ( m->absmax[1] - m->absmin[1] ) * 0.5f;
		dx = dx > 0 ? dx : 0;
		dy = dy > 0 ? dy : 0;
		partnerAt = (qboolean)( dx * dx + dy * dy < 64 * 64 );
	}
	if ( !partnerAt ) {
		botRide.partnerAtSince = 0;
	} else if ( !botRide.partnerAtSince ) {
		botRide.partnerAtSince = level.time;
	}
	const qboolean yield = (qboolean)CoopMove_RideYield( g_coopMode != COOP_MODE_GUEST, meAboard, partnerAboard, partnerAt,
		partnerAt ? level.time - botRide.partnerAtSince : 0 );
	const int in = level.time - botRide.phaseSince;
	botRide.still = qfalse;
	botRide.speed = 0;
	if ( botRide.phase < 3 ) {
		bot.stallSince = bot.progressTime = level.time;		// waiting and riding is not being stuck
		VectorCopy( self->currentOrigin, bot.progressFrom );
		bot.strafeUntil = 0;
	}
	if ( botRide.press >= 0 && !resting ) {
		Bot_RideSetPress( -1, qfalse );					// it goes: the control did it
		botRide.pressUntil = level.time + 3000;
	}
	// a lift that goes on use: use by it, when it has no controls or none we can set off from here (all switched off,
	// out of reach, not answering)
	if ( botRide.usePress && ( !botRide.numControls || botRide.pickFailed ) && botRide.press < 0 && botRide.phase != 3 && !yield
		&& level.time >= botRide.nextUse
		&& DistanceSquared( self->currentOrigin, top ) < 160 * 160 ) {
		botRide.nextUse = level.time + 1500;			// a lift that goes on use
		bot.tapButtons[3] = BUTTON_USE;
		bot.tapUntil[3] = level.time + 200;
	}
	// at the level we ride to already (carried there with the partner, or the lift rests there) and a walk gets us
	// to `off`: off we go
	if ( !botRide.hop && ( botRide.phase < 2 || ( botRide.phase == 2 && fabs( m->currentOrigin[2] - botRide.boardZ ) < 32 ) )
		&& resting && level.time >= botRide.nextLevelLook && fabs( self->currentOrigin[2] - botRide.off[2] ) < 32 ) {
		botRide.nextLevelLook = level.time + 500;
		if ( Bot_ClearWalk( self, self->currentOrigin, botRide.off, MASK_PLAYERSOLID & ~CONTENTS_BODY ) ) {
			Bot_Event( "at the level of %.0f %.0f %.0f already: walking there", botRide.off[0], botRide.off[1], botRide.off[2] );
			botRide.phase = 3;
			botRide.phaseSince = level.time;
			Bot_RideSetPress( -1, qfalse );
		}
	}
	switch ( botRide.phase ) {
	case 0: {
		// off the lift while the partner rides it (both were on it: the guest gets off), and out from under it
		const qboolean under = (qboolean)( !atStop && m->absmin[2] > feet + 8
			&& self->currentOrigin[0] + playerMaxs[0] > m->absmin[0] && self->currentOrigin[0] + playerMins[0] < m->absmax[0]
			&& self->currentOrigin[1] + playerMaxs[1] > m->absmin[1] && self->currentOrigin[1] + playerMins[1] < m->absmax[1] );
		// and out of a walk-in trigger of it (it would send the lift off as it comes, or start its trip over)
		// (only off a lift at rest: a step off one that moves lands in the shaft)
		if ( botRide.stepOffSet && botRide.press < 0 && level.time >= botRide.nextStepOffLook && Bot_InWalkInControl( botRide.stepOff ) ) {
			botRide.stepOffSet = qfalse;				// our place to wait is in a walk-in trigger of it: another one
			botRide.nextStepOffLook = level.time + 1000;
		}
		if ( ( ( yield && meAboard && resting ) || under || ( botRide.press < 0 && Bot_InWalkInControl( self->currentOrigin ) ) )
			&& !botRide.stepOffSet && level.time >= botRide.nextStepOffLook ) {
			Bot_RideStepOffSpot( self, m );
		}
		if ( atStop && resting && !yield ) {
			botRide.phase = 1;
			botRide.phaseSince = level.time;
			Bot_RideSetPress( -1, qfalse );
			return qfalse;
		}
		if ( yield ? in > 40000 : level.time - botRide.comeSince > 20000 ) {
			Bot_RideFailed( self, yield ? "the partner held the lift for 40 s" : "the lift did not come in 20 s" );
			return qfalse;
		}
		// call it back: it rests at the other stop with nobody on it; set off a control beside it at our floor
		// (after 6 s: a lift's script mostly brings it back by itself, and a new run started early starts its trip over)
		if ( !yield && !atStop && !partnerAboard && level.time - botRide.stillSince >= 6000 && level.time >= botRide.pressUntil
			&& botRide.numControls ) {
			if ( botRide.press < 0 ) {
				qboolean switchedOff = qfalse;
				Bot_RideSetPress( Bot_RidePickControl( self, m, feet, qfalse, self->currentOrigin, botRide.pressAt, &switchedOff ), qfalse );
				botRide.pickFailed = (qboolean)( botRide.press < 0 );
				if ( switchedOff ) {
					botRide.comeSince = level.time;		// its script still runs: it comes when it is done (BOT_RIDE_MAX_MS)
				}
				if ( botRide.press < 0 ) {
					botRide.pressUntil = level.time + 500;	// none to press from here: look again in a while
				} else {
					Bot_Event( "calling the lift %d back with trigger %d from %.0f %.0f", botRide.mover,
						botRide.control[botRide.press].num, botRide.pressAt[0], botRide.pressAt[1] );
				}
			}
			if ( botRide.press >= 0 ) {
				return Bot_RidePress( self, out );
			}
		} else if ( botRide.press >= 0 && ( yield || atStop ) ) {
			Bot_RideSetPress( -1, qfalse );
		}
		if ( meAboard && !resting ) {
			return qfalse;								// it moves: on it until it stops
		}
		const float *stand = botRide.stepOffSet ? botRide.stepOff : botRide.wait;
		if ( DistanceHorizontalSquared( self->currentOrigin, stand ) > ( botRide.stepOffSet ? 12 * 12 : 32 * 32 ) ) {
			VectorCopy( stand, out );
			out[2] = self->currentOrigin[2];
			return qtrue;
		}
		return qfalse;
	}
	case 1:
		if ( yield ) {
			botRide.phase = 0;						// the partner's turn (CoopMove_RideYield)
			botRide.phaseSince = level.time;
			return qfalse;
		}
		if ( Bot_OnMover( self, botRide.mover ) && DistanceHorizontalSquared( self->currentOrigin, top ) < 16 * 16 ) {
			botRide.phase = 2;
			botRide.phaseSince = level.time;
			botRide.boardZ = m->currentOrigin[2];
			botRide.stepOffSet = qfalse;
			return qfalse;
		}
		if ( !resting && !meAboard && in > 300 ) {
			botRide.phase = 0;						// it left without us: wait for it again
			botRide.phaseSince = botRide.comeSince = level.time;
		} else if ( in > 10000 ) {
			Bot_RideFailed( self, "could not get on the lift" );
			return qfalse;
		}
		VectorCopy( top, out );
		if ( Bot_OnMover( self, botRide.mover ) ) {
			botRide.speed = CoopMove_ApproachSpeed( (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, top ) ), 8 );
		}
		return qtrue;
	case 2: {
		const float moved = (float)fabs( m->currentOrigin[2] - botRide.boardZ );
		if ( moved >= 32 && resting ) {
			botRide.phase = 3;
			botRide.phaseSince = level.time;
			Bot_RideSetPress( -1, qfalse );
			if ( !botRide.hop ) {
				Bot_Event( "rode the lift %d %+.0f, off to %.0f %.0f %.0f", botRide.mover, m->currentOrigin[2] - botRide.boardZ,
					botRide.off[0], botRide.off[1], botRide.off[2] );
			}
		} else if ( moved < 32 && !meAboard && in > 1000 ) {
			botRide.phase = 1;						// slid off before it went
			botRide.phaseSince = level.time;
			Bot_RideSetPress( -1, qfalse );
			return qfalse;
		} else if ( moved < 32 && yield && resting ) {
			botRide.phase = 0;						// both on it: the partner's trip first, we get off
			botRide.phaseSince = level.time;
			Bot_RideSetPress( -1, qfalse );
			return qfalse;
		} else if ( in > ( botRide.numControls ? 45000 : 25000 ) ) {
			Bot_RideFailed( self, "the lift did not move" );
			return qfalse;
		}
		// it has not gone: set off its control from its top (a walk-in trigger at its edge, a button on it or by it).
		// A control a script switched off is the lift's last trip still running: it comes back on
		if ( moved < 8 && resting && in > 600 && botRide.numControls && level.time >= botRide.pressUntil ) {
			if ( botRide.press < 0 ) {
				qboolean switchedOff = qfalse;
				Bot_RideSetPress( Bot_RidePickControl( self, m, m->absmax[2] - 1, qtrue, top, botRide.pressAt, &switchedOff ), qtrue );
				botRide.pickFailed = (qboolean)( botRide.press < 0 );
				if ( botRide.press < 0 ) {
					botRide.pressUntil = level.time + 500;
				} else {
					Bot_Event( "on the lift %d: setting it off with trigger %d (%s) at %.0f %.0f", botRide.mover,
						botRide.control[botRide.press].num, botRide.control[botRide.press].use ? "use" : "walk in",
						botRide.pressAt[0], botRide.pressAt[1] );
				}
			}
			if ( botRide.press >= 0 ) {
				return Bot_RidePress( self, out );
			}
		}
		if ( DistanceHorizontalSquared( self->currentOrigin, top ) > 14 * 14 && meAboard ) {
			VectorCopy( top, out );				// keep to the middle (from its edge too, where the floor beside holds us)
			botRide.speed = 60;
			return qtrue;
		}
		return qfalse;
	}
	default: {
		vec3_t to;
		VectorCopy( botRide.off, to );
		const qboolean partnerThere = (qboolean)( partner && partner->health > 0 && !Bot_OnMover( partner, botRide.mover )
			&& DistanceHorizontalSquared( partner->currentOrigin, botRide.off ) < 40 * 40 );
		if ( partnerThere ) {
			// the partner stands where we get off: beside it (our side first, then the other, then on past it),
			// or the lift takes us back down with it
			vec3_t dir = { botRide.off[0] - top[0], botRide.off[1] - top[1], 0 };
			VectorNormalize( dir );
			const float s = g_coopMode == COOP_MODE_GUEST ? 1.0f : -1.0f;
			const vec3_t tries[3] = {
				{ botRide.off[0] - dir[1] * 36 * s, botRide.off[1] + dir[0] * 36 * s, botRide.off[2] },
				{ botRide.off[0] + dir[1] * 36 * s, botRide.off[1] - dir[0] * 36 * s, botRide.off[2] },
				{ botRide.off[0] + dir[0] * 36, botRide.off[1] + dir[1] * 36, botRide.off[2] } };
			for ( int t = 0; t < 3; t++ ) {
				if ( Bot_ClearWalk( self, self->currentOrigin, tries[t] ) ) {
					VectorCopy( tries[t], to );
					break;
				}
			}
		}
		if ( !botRide.hop ) {
			// bot_ride: straight off to `off` (the waypoints may all be below); there, or beside the partner standing on it
			const float dist = (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, botRide.off ) );
			const qboolean taken = (qboolean)( partnerThere && dist < 72 );
			if ( fabs( self->currentOrigin[2] - botRide.off[2] ) < 48 && !Bot_OnMover( self, botRide.mover )
				&& ( dist <= 24 || taken ) ) {
				botRide.active = qfalse;
				bot.goalStatus = BOT_GOAL_ARRIVED;
				Bot_Event( "arrived at %.0f %.0f %.0f after %d ms (off the lift%s)", botRide.off[0], botRide.off[1], botRide.off[2],
					level.time - bot.goalSetTime, taken && dist > 24 ? ", beside the partner" : "" );
				return qfalse;
			}
		}
		if ( in > 8000 ) {
			Bot_RideFailed( self, "not off the lift after 8 s" );
			return qfalse;
		}
		VectorCopy( to, out );
		return qtrue;
	}
	}
}

// is there an extra link among path[from..to]? Corner cutting never skips one.
static qboolean Bot_LinkAhead( int from, int to ) {
	for ( int k = from; k <= to && k < bot.pathLen; k++ ) {
		if ( bot.pathLink[k] != -1 ) {
			return qtrue;
		}
	}
	return qfalse;
}

// where to steer right now
static void Bot_SteerPoint( gentity_t *self, vec3_t out ) {
	VectorCopy( bot.blockDoor != ENTITYNUM_NONE ? bot.blockStop : bot.goal, out );
	if ( botRide.active && !botRide.hop ) {
		if ( !Bot_RideSteer( self, out ) ) {
			botRide.still = qtrue;
		}
		return;
	}
	if ( botMesh.num && bot.pathAt >= bot.pathLen ) {
		Bot_MeshSteer( self, out );		// no waypoint route: the mesh's (to a door that blocks it: out stays its stop)
		return;
	}
	while ( bot.pathAt < bot.pathLen ) {
		vec3_t pos;
		navigator.GetNodePosition( bot.path[bot.pathAt], pos );
		if ( Bot_Reached( self, bot.pathAt, pos ) ) {
			if ( Bot_PathLink( bot.pathAt ) ) {
				if ( botRide.hop ) {
					botRide.active = qfalse;
				}
				Bot_HopDone( bot.pathAt, COOP_HOP_CROSSED, NULL );		// (Bot_Reached: on the ground)
			} else if ( bot.pathAt > 0 ) {
				Bot_NoteLink( bot.path[bot.pathAt - 1], bot.path[bot.pathAt], -1 );	// it can be walked after all
			}
			bot.pathAt++;		// reached this node
			bot.hops++;
			continue;
		}
		VectorCopy( pos, out );
		const botLink_t *l = Bot_PathLink( bot.pathAt );
		if ( l ) {
			if ( bot.hopAt != bot.pathAt ) {
				bot.hopAt = bot.pathAt;		// a link hop begins: its clock runs
				bot.hopStart = level.time;
				bot.hopStartZ = self->currentOrigin[2];
				bot.hopPhase = 0;
				bot.hopEnemy = (qboolean)( bot.enemy != ENTITYNUM_NONE );
				if ( l->kind == COOP_LINK_RIDE && l->mover > 0 && l->mover < ENTITYNUM_WORLD ) {
					vec3_t from, top0, top1;
					if ( bot.pathAt > 0 ) {
						navigator.GetNodePosition( bot.path[bot.pathAt - 1], from );
					} else {
						VectorCopy( self->currentOrigin, from );
					}
					BotLinks_MoverTop( &g_entities[l->mover], 0, top0 );
					BotLinks_MoverTop( &g_entities[l->mover], 1, top1 );
					Bot_RideStart( l->mover, from, pos, fabs( top1[2] - from[2] ) < fabs( top0[2] - from[2] ) ? 1 : 0, qtrue );
				}
			}
			if ( l->kind == COOP_LINK_RIDE ) {
				if ( !botRide.active ) {
					break;					// the ride failed: planned again
				}
				if ( !Bot_RideSteer( self, out ) ) {
					botRide.still = qtrue;
				}
				bot.hopPhase = 1;
			} else if ( bot.hopPhase == 0 ) {
				// first to the takeoff: the edge to jump from, or the point beside the line a crouch or walk goes through
				vec3_t from;
				if ( bot.pathLink[bot.pathAt] == BOT_LINK_START || bot.pathAt == 0 ) {
					VectorCopy( self->currentOrigin, from );
				} else {
					navigator.GetNodePosition( bot.path[bot.pathAt - 1], from );
				}
				// (a drop's takeoff: the edge, or where a drop beside us lands)
				const qboolean hasTakeoff = (qboolean)( l->kind == COOP_LINK_JUMP || DistanceHorizontalSquared( l->takeoff, from ) > 8 * 8 );
				const float near = l->kind == COOP_LINK_DROP ? 8 : 24;		// a drop: on to its spot until we fall
				if ( !hasTakeoff || DistanceHorizontalSquared( self->currentOrigin, l->takeoff ) < near * near
					|| ( l->kind == COOP_LINK_DROP && self->currentOrigin[2] < bot.hopStartZ - COOP_MOVE_STEP - 4 ) ) {
					bot.hopPhase = 1;
				} else {
					VectorCopy( l->takeoff, out );
				}
			}
		}
		break;
	}
	if ( bot.pathAt < bot.pathLen && level.time >= bot.nextLookahead ) {
		// cut corners: whatever later node (or the goal itself) we can already walk to, never past an extra link
		bot.nextLookahead = level.time + 250;
		if ( bot.blockDoor == ENTITYNUM_NONE && !Bot_LinkAhead( bot.pathAt, bot.pathLen - 1 ) && Bot_ClearWalk( self, self->currentOrigin, bot.goal ) ) {
			bot.pathAt = bot.pathLen;
			VectorCopy( bot.goal, out );
		} else {
			int last = bot.pathAt + 3 < bot.pathLen - 1 ? bot.pathAt + 3 : bot.pathLen - 1;
			while ( last > bot.pathAt && Bot_LinkAhead( bot.pathAt, last ) ) {
				last--;
			}
			for ( int k = last; k > bot.pathAt; k-- ) {
				vec3_t pos;
				navigator.GetNodePosition( bot.path[k], pos );
				if ( Bot_ClearWalk( self, self->currentOrigin, pos ) ) {
					bot.hops += k - bot.pathAt;
					bot.pathAt = k;
					VectorCopy( pos, out );
					break;
				}
			}
		}
	}
}

// Doing the link hop under way: crouch through, jump at the takeoff (Force jump held until the rise is covered),
// drop straight on. A hop not done in BOT_HOP_MS has failed: its count goes up and the route is planned again.
static void Bot_PerformHop( gentity_t *self ) {
	const qboolean active = (qboolean)( bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen );
	const botLink_t *hop = active ? Bot_PathLink( bot.hopAt ) : NULL;
	if ( !hop ) {
		// crouch from 64 units before a crouch link begins
		const botLink_t *next = Bot_PathLink( bot.pathAt + 1 );
		if ( next && next->kind == COOP_LINK_CROUCH && bot.pathAt < bot.pathLen ) {
			vec3_t pos;
			navigator.GetNodePosition( bot.path[bot.pathAt], pos );
			if ( DistanceHorizontalSquared( self->currentOrigin, pos ) < 64 * 64 ) {
				bot.crouchUntil = level.time + 100;
			}
		}
		return;
	}
	if ( hop->kind == COOP_LINK_RIDE ) {
		bot.strafeUntil = 0;
		return;									// a ride keeps its own clocks
	}
	if ( level.time - bot.hopStart > BOT_HOP_MS ) {
		Bot_HopDone( bot.hopAt, Bot_HopFailure( qfalse ), "not there after 5 s" );
		Bot_Plan( self );
		return;
	}
	bot.strafeUntil = 0;						// no sliding off the edge or out of the low door
	if ( hop->kind != COOP_LINK_WALK ) {
		bot.faceMoveUntil = level.time + 300;	// look where we go: the jump goes the way we run
	}
	switch ( hop->kind ) {
	case COOP_LINK_CROUCH:
		bot.crouchUntil = level.time + 100;
		break;
	case COOP_LINK_JUMP:
		if ( bot.hopPhase == 1 && self->client->ps.groundEntityNum != ENTITYNUM_NONE ) {
			bot.jumpUntil = level.time + ( hop->needForce ? 1500 : 200 );
			bot.hopPhase = 2;
		} else if ( bot.hopPhase == 2 && hop->needForce ) {
			vec3_t far;
			navigator.GetNodePosition( bot.path[bot.hopAt], far );
			if ( self->currentOrigin[2] >= far[2] + 8 || ( self->client->ps.velocity[2] < 0 && level.time > bot.jumpUntil - 1300 ) ) {
				bot.jumpUntil = 0;				// high enough, or on the way down: let go
			}
		}
		break;
	default:
		break;
	}
}

// what stands in the way two steps ahead; presses use on doors and switches-in-the-way
static void Bot_ProbeAhead( gentity_t *self, const vec3_t moveDir ) {
	// three short boxes 56 ahead, at the knee (a step up to 34 over the feet), the waist (to the crouch height) and
	// the head (crouch height to standing height), and a look for floor 40 ahead
	static const float bands[3][2] = {
		{ DEFAULT_MINS_2 + STEPSIZE, DEFAULT_MINS_2 + 34 },
		{ DEFAULT_MINS_2 + 34, CROUCH_MAXS_2 },
		{ CROUCH_MAXS_2, DEFAULT_MAXS_2 } };
	vec3_t start, end;
	trace_t tr, hitTr;
	int hits[3] = { 0, 0, 0 }, entity = ENTITYNUM_NONE;
	vec3_t wallNormal = { 0, 0, 0 };
	VectorCopy( self->currentOrigin, start );
	VectorMA( start, 56, moveDir, end );
	for ( int b = 0; b < 3; b++ ) {
		const vec3_t mins = { -12, -12, bands[b][0] }, maxs = { 12, 12, bands[b][1] };
		gi.trace( &tr, start, mins, maxs, end, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
		if ( tr.fraction >= 1.0f || tr.startsolid || tr.entityNum > ENTITYNUM_WORLD ) {
			continue;
		}
		if ( tr.entityNum != ENTITYNUM_WORLD ) {
			if ( entity == ENTITYNUM_NONE ) {
				entity = tr.entityNum;
				hitTr = tr;
			}
			continue;
		}
		if ( tr.plane.normal[2] > 0.7f ) {
			continue;			// a slope we can walk up
		}
		hits[b] = 1;
		if ( b < 2 && VectorLengthSquared( wallNormal ) == 0 ) {
			VectorCopy( tr.plane.normal, wallNormal );
		}
	}
	vec3_t ahead, below;
	VectorMA( start, 40, moveDir, ahead );
	VectorCopy( ahead, below );
	below[2] -= 96;
	const vec3_t fmins = { -4, -4, 0 }, fmaxs = { 4, 4, 1 };
	gi.trace( &tr, ahead, fmins, fmaxs, below, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
	const int floorAhead = tr.fraction < 1.0f || tr.startsolid;
	bot.blockNum = ENTITYNUM_NONE;
	bot.blockKind = NULL;
	bot.probeKind = COOP_PROBE_NONE;
	if ( entity == ENTITYNUM_NONE ) {
		bot.probeKind = CoopMove_ProbeKind( hits[0], hits[1], hits[2], floorAhead );
		if ( bot.probeKind == COOP_PROBE_NONE ) {
			return;
		}
		bot.blockNum = ENTITYNUM_WORLD;
		bot.blockKind = bot.probeKind == COOP_PROBE_WALL ? "wall" : bot.probeKind == COOP_PROBE_LEDGE ? "ledge"
			: bot.probeKind == COOP_PROBE_LOW_CEILING ? "low ceiling" : "gap";
		if ( bot.probeKind == COOP_PROBE_WALL ) {
			// slide along it, on the side that keeps closer to where we steer
			vec3_t along, right, up = { 0, 0, 1 };
			VectorMA( moveDir, -DotProduct( moveDir, wallNormal ), wallNormal, along );
			CrossProduct( moveDir, up, right );
			if ( level.time > bot.strafeUntil && VectorLength( along ) > 0.1f ) {
				bot.strafeDir = DotProduct( along, right ) >= 0 ? 1 : -1;
				bot.strafeUntil = level.time + 400;
			}
		}
		return;
	}
	tr = hitTr;
	gentity_t *hit = &g_entities[tr.entityNum];
	bot.blockNum = tr.entityNum;
	bot.blockKind = hit->client ? "client" : ( hit->classname && !Q_stricmp( hit->classname, "func_door" ) ) ? "door" : "other";
	if ( hit->client ) {
		// the partner or an NPC: step around it
		if ( level.time > bot.strafeUntil ) {
			bot.strafeDir = ( ( level.time / 1000 + self->s.number ) & 1 ) ? 1 : -1;
			bot.strafeUntil = level.time + 500;
		}
		return;
	}
	if ( hit->classname && ( !Q_stricmp( hit->classname, "func_door" ) || !Q_stricmp( hit->classname, "func_usable" )
		|| !Q_stricmp( hit->classname, "func_button" ) || !Q_stricmp( hit->classname, "func_breakable" ) ) ) {
		bot.faceMoveUntil = level.time + 500;
		if ( !Q_stricmp( hit->classname, "func_breakable" ) || ( !Q_stricmp( hit->classname, "func_door" ) && hit->takedamage && hit->health > 0 ) ) {
			bot.tapButtons[2] = BUTTON_ATTACK;		// shoot what breaks
			bot.tapUntil[2] = level.time + 400;
		} else if ( ( level.time / 600 ) & 1 ) {
			bot.autoUseUntil = level.time + 200;		// (Bot_MayAutoUse: only on what it may press)
		}
	}
}

// ---------------------------------------------------------------- fighting

static qboolean Bot_IsEnemy( gentity_t *self, gentity_t *ent ) {
	if ( !ent->inuse || !ent->client || ent == self || ent->health <= 0 || ent->s.number < 2 ) {
		return qfalse;
	}
	if ( ent->svFlags & SVF_NOCLIENT ) {
		return qfalse;
	}
	if ( ent->s.eFlags & EF_NODRAW ) {
		return qfalse;
	}
	return (qboolean)( ent->client->playerTeam == TEAM_ENEMY || ent->client->playerTeam == self->client->enemyTeam );
}

static void Bot_EyePos( gentity_t *self, vec3_t eye ) {
	VectorCopy( self->currentOrigin, eye );
	eye[2] += self->client->ps.viewheight;
}

static int Bot_PickEnemy( gentity_t *self, float *distOut ) {
	vec3_t eye;
	Bot_EyePos( self, eye );
	int best = ENTITYNUM_NONE;
	float bestDist = bot_fightRange->value * bot_fightRange->value;
	for ( int i = 2; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !Bot_IsEnemy( self, ent ) ) {
			continue;
		}
		const float d = DistanceSquared( ent->currentOrigin, self->currentOrigin );
		if ( d >= bestDist ) {
			continue;
		}
		vec3_t chest;
		VectorCopy( ent->currentOrigin, chest );
		chest[2] += 16;
		trace_t tr;
		gi.trace( &tr, eye, vec3_origin, vec3_origin, chest, self->s.number, MASK_SHOT, G2_NOCOLLIDE, 0 );
		if ( tr.fraction < 1.0f && tr.entityNum != i ) {
			continue;
		}
		bestDist = d;
		best = i;
	}
	if ( distOut ) {
		*distOut = (float)sqrt( bestDist );
	}
	return best;
}

// ---------------------------------------------------------------- the frame

extern void CalcMuzzlePoint( gentity_t *const ent, vec3_t forward, vec3_t right, vec3_t up, vec3_t muzzlePoint, float lead_in );

// How fast this weapon's main shot flies (0: instant or melee): to lead a moving target
static float Bot_ShotSpeed( int weapon ) {
	switch ( weapon ) {
	case WP_BRYAR_PISTOL:	return BRYAR_PISTOL_VEL;
	case WP_BLASTER:		return BLASTER_VELOCITY;
	case WP_SABER:
	case WP_DISRUPTOR:		return 0;
	default:				return 2000;
	}
}

// Where to put the shot: the upper chest (72% up its box, so a crouching enemy too), ahead of a moving enemy by
// the shot's flight time
static void Bot_AimPoint( gentity_t *self, gentity_t *enemy, vec3_t point ) {
	VectorCopy( enemy->currentOrigin, point );
	point[2] = enemy->absmin[2] + 0.72f * ( enemy->absmax[2] - enemy->absmin[2] );
	const float speed = Bot_ShotSpeed( self->client->ps.weapon );
	if ( speed > 0 && enemy->client ) {
		const float flight = Distance( self->currentOrigin, point ) / speed;
		VectorMA( point, flight, enemy->client->ps.velocity, point );
	}
}

static void Bot_AnglesTo( const vec3_t from, const vec3_t to, vec3_t angles ) {
	vec3_t dir;
	VectorSubtract( to, from, dir );
	vectoangles( dir, angles );
	angles[PITCH] = AngleNormalize180( angles[PITCH] );
	if ( angles[PITCH] > 85 ) angles[PITCH] = 85;
	if ( angles[PITCH] < -85 ) angles[PITCH] = -85;
	angles[ROLL] = 0;
}

// the best gun we hold that has ammo; 0: keep what is in hand
static int Bot_BestWeapon( const gclient_t *client ) {
	static const int order[] = { WP_REPEATER, WP_BOWCASTER, WP_BLASTER, WP_FLECHETTE, WP_BRYAR_PISTOL };
	for ( size_t i = 0; i < sizeof( order ) / sizeof( order[0] ); i++ ) {
		const int w = order[i];
		if ( ( client->ps.stats[STAT_WEAPONS] & ( 1 << w ) ) && client->ps.ammo[weaponData[w].ammoIndex] > 5 ) {
			return w;
		}
	}
	return ( client->ps.stats[STAT_WEAPONS] & ( 1 << WP_SABER ) ) ? WP_SABER : 0;
}

// Learning a walk: the bot reaches waypoint B (within 40) after A, with no graph edge and no link A -> B, in a walk
// CoopMove_WalkLearnable allows (not too long, no teleport-sized frame, no death): a link (source 1) of the kind
// it did. A ride is not learnt (the lift is a RIDE link or a route's ride step).
static void Bot_WalkReset( const gentity_t *self, int from ) {
	botWalk.from = from;
	botWalk.since = level.time;
	botWalk.maxMove = 0;
	botWalk.fromZ = botWalk.minZ = self->currentOrigin[2];
	botWalk.crouched = botWalk.jumped = botWalk.died = botWalk.rode = qfalse;
	VectorCopy( self->currentOrigin, botWalk.last );
}

static void Bot_LearnWalk( gentity_t *self ) {
	const int bit = self->client->ps.eFlags & EF_TELEPORT_BIT;
	if ( bit != botWalk.teleportBit ) {
		botWalk.teleportBit = bit;
		botWalk.from = -1;				// a teleport (a route's jump, a respawn): no walk to learn from
	}
	if ( self->health <= 0 ) {
		botWalk.died = qtrue;
		botWalk.from = -1;
		return;
	}
	const float move = Distance( self->currentOrigin, botWalk.last );
	VectorCopy( self->currentOrigin, botWalk.last );
	if ( move > botWalk.maxMove ) {
		botWalk.maxMove = move;
	}
	if ( self->currentOrigin[2] < botWalk.minZ ) {
		botWalk.minZ = self->currentOrigin[2];
	}
	if ( self->client->ps.pm_flags & PMF_DUCKED ) {
		botWalk.crouched = qtrue;
	}
	const int ground = self->client->ps.groundEntityNum;
	if ( self->client->usercmd.upmove > 0 && ground == ENTITYNUM_NONE ) {
		botWalk.jumped = qtrue;
	}
	if ( botRide.active || ( ground > 0 && ground < ENTITYNUM_WORLD && g_entities[ground].s.eType == ET_MOVER ) ) {
		botWalk.rode = qtrue;
	}
	// the waypoint we are at, if any
	const int count = navigator.GetNumNodes();
	int at = -1;
	float best = 40 * 40;
	for ( int n = 0; n < count; n++ ) {
		vec3_t pos;
		navigator.GetNodePosition( n, pos );
		const float d = DistanceHorizontalSquared( pos, self->currentOrigin );
		if ( d <= best && fabs( pos[2] - self->currentOrigin[2] ) < 48 ) {
			best = d;
			at = n;
		}
	}
	if ( at < 0 || at == botWalk.from || ground == ENTITYNUM_NONE ) {
		return;
	}
	const int from = botWalk.from;
	if ( from >= 0 && !botWalk.rode && CoopMove_WalkLearnable( level.time - botWalk.since, botWalk.maxMove, botWalk.died ) ) {
		// known: a link, a graph edge, or two edges through a waypoint the bot passed more than 40 away (a cut
		// corner is no new way)
		qboolean known = (qboolean)( BotLinks_Find( from, at ) != NULL );
		for ( int e = 0, edges = navigator.GetNodeNumEdges( from ); e < edges && !known; e++ ) {
			const int mid = navigator.GetNodeEdge( from, e );
			known = (qboolean)( mid == at );
			for ( int f = 0, edges2 = mid >= 0 ? navigator.GetNodeNumEdges( mid ) : 0; f < edges2 && !known; f++ ) {
				known = (qboolean)( navigator.GetNodeEdge( mid, f ) == at );
			}
		}
		if ( !known ) {
			vec3_t a, b;
			navigator.GetNodePosition( from, a );
			navigator.GetNodePosition( at, b );
			coopLinkKind_t kind = COOP_LINK_WALK;
			int need = 0;
			if ( botWalk.jumped ) {
				kind = COOP_LINK_JUMP;
				need = Bot_ForceLevel( self );
			} else if ( botWalk.minZ < botWalk.fromZ - COOP_MOVE_STEP && b[2] < a[2] - COOP_MOVE_STEP ) {
				kind = COOP_LINK_DROP;
			} else if ( botWalk.crouched ) {
				kind = COOP_LINK_CROUCH;
			}
			const float flat = (float)sqrt( DistanceHorizontalSquared( a, b ) );
			botLink_t *l = BotLinks_Add( from, at, kind, need, -1, CoopMove_Cost( kind, flat, b[2] - a[2], need ) + flat, a, 1 );
			if ( l ) {
				l->ok = l->ok ? l->ok : 1;
				Bot_Event( "learnt a %s from waypoint %d to %d", CoopMove_LinkWords( kind ), from, at );
			}
		}
	}
	Bot_WalkReset( self, at );
}

// a planned drop or jump under way: it goes over an edge on purpose (the pit guard lets it)
static qboolean Bot_Leaping( void ) {
	const botLink_t *hop = bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen ? Bot_PathLink( bot.hopAt ) : NULL;
	return (qboolean)( ( hop && ( hop->kind == COOP_LINK_DROP || hop->kind == COOP_LINK_JUMP ) ) || botJump.phase >= BOTJ_APPROACH );
}

// the point the path goes to after the steer point (qfalse: the steer point is the goal)
static qboolean Bot_PointAfter( const vec3_t steer, vec3_t out ) {
	if ( botMesh.num && bot.pathAt >= bot.pathLen && botMesh.at < botMesh.num ) {
		VectorCopy( botMesh.at + 1 < botMesh.num ? botMesh.pts[botMesh.at + 1] : bot.goal, out );		// the mesh's way
		return qtrue;
	}
	if ( bot.pathAt >= bot.pathLen ) {
		return qfalse;
	}
	navigator.GetNodePosition( bot.path[bot.pathAt], out );
	if ( DistanceSquared( out, steer ) > 1 ) {
		return qtrue;						// steering at a takeoff: its waypoint is next
	}
	if ( bot.pathAt + 1 < bot.pathLen ) {
		navigator.GetNodePosition( bot.path[bot.pathAt + 1], out );
	} else {
		VectorCopy( bot.goal, out );
	}
	return qtrue;
}

// the move a command makes on the ground, as a world direction (yaw: the view's)
static void Bot_WishDir( float yaw, int forward, int right, vec3_t out ) {
	vec3_t f, r;
	const vec3_t flat = { 0, yaw, 0 };
	AngleVectors( flat, f, r, NULL );
	VectorScale( f, (float)forward, out );
	VectorMA( out, (float)right, r, out );
	out[2] = 0;
	VectorNormalize( out );
}

// the pit guard held a path's walk at an edge for a second: plan again round it (the stretch counts as bad), and
// after two plans, or with nothing to mark, say stuck - no standing at the edge until the supervisor's teleport
static void Bot_PitHeld( gentity_t *self ) {
	if ( !bot.pitSince ) {
		bot.pitSince = level.time;
	}
	if ( level.time - bot.pitToldAt > 5000 ) {
		bot.pitToldAt = level.time;
		Bot_Event( "a pit ahead at %.0f %.0f %.0f: not walking on (%s)", self->currentOrigin[0], self->currentOrigin[1],
			self->currentOrigin[2], bot.how );
	}
	if ( level.time - bot.pitSince < 1000 || bot.goalStatus != BOT_GOAL_MOVING ) {
		return;
	}
	bot.pitSince = level.time;
	const qboolean hop = (qboolean)( bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen );
	const qboolean edge = (qboolean)( bot.pathAt > 0 && bot.pathAt < bot.pathLen );
	if ( bot.pitReplans >= 2 || ( !hop && !edge ) ) {
		bot.goalStatus = BOT_GOAL_STUCK;
		Bot_Event( "stuck at %.0f %.0f %.0f on the way to %.0f %.0f %.0f (%s, %.0f left, in the way: a gap (a pit ahead))",
			self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2], bot.goal[0], bot.goal[1], bot.goal[2],
			bot.how, (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, bot.goal ) ) );
		return;
	}
	bot.pitReplans++;
	if ( hop ) {
		Bot_HopDone( bot.hopAt, Bot_HopFailure( qfalse ), "a pit ahead" );
	} else {
		Bot_NoteLink( bot.path[bot.pathAt - 1], bot.path[bot.pathAt], 1 );
	}
	Bot_Plan( self );
}

// the floor falls away by the next frame: no floor within 24 below the feet under the player box where it will be
// (next frame's speed, this one's less the floor's friction plus the run's push, 50 ms on, and 3). This frame is the
// last ground contact: a jump goes now. (kejim_base's gap leg starts at the edge: a probe at this frame's speed, 4 on,
// still saw the floor from a stand, and the first step went off it.)
static qboolean Bot_StraightEdge( gentity_t *self, const vec3_t dir ) {
	float speed = (float)sqrt( self->client->ps.velocity[0] * self->client->ps.velocity[0]
		+ self->client->ps.velocity[1] * self->client->ps.velocity[1] ) * 0.7f + 125;
	if ( speed > 250 ) {
		speed = 250;
	}
	vec3_t ahead, down;
	VectorMA( self->currentOrigin, speed * 0.05f + 3, dir, ahead );
	VectorCopy( ahead, down );
	down[2] += playerMins[2] - 24;
	const vec3_t fmins = { playerMins[0], playerMins[1], 0 }, fmaxs = { playerMaxs[0], playerMaxs[1], 1 };
	trace_t tr;
	gi.trace( &tr, ahead, fmins, fmaxs, down, self->s.number, MASK_PLAYERSOLID | MASK_WATER, G2_NOCOLLIDE, 0 );
	return (qboolean)( !tr.startsolid && !tr.allsolid && tr.fraction >= 1.0f );
}

// bot_straight's frame: qtrue and moveDir to run along, qfalse to stand (waiting for the partner, or over)
static qboolean Bot_StraightSteer( gentity_t *self, qboolean onGround, vec3_t moveDir ) {
	const float flat = (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, botStraight.target ) );
	const float dz = self->currentOrigin[2] - botStraight.target[2];
	// gap: back to the run-up point first (within 4), then the run through the takeoff
	if ( botStraight.toRunup && DistanceHorizontalSquared( self->currentOrigin, botStraight.runup ) < 4 * 4 ) {
		botStraight.toRunup = qfalse;
		CoopMove_StraightHeadFor( &botStraight.s, level.time, Distance( self->currentOrigin, botStraight.target ) );
		botStraight.nearest = 1e6f;
		botStraight.movedAt = level.time;
	}
	const float *headFor = botStraight.toRunup ? botStraight.runup : botStraight.target;
	const float dist = Distance( self->currentOrigin, headFor );
	const gentity_t *partner = G_PlayerNum( 1 );
	const qboolean inWay = (qboolean)( partner && partner->health > 0 && partner != self
		&& CoopMove_StraightInWay( self->currentOrigin, headFor, partner->currentOrigin ) );	// (the way back to the run-up too)
	bot.stallSince = bot.progressTime = level.time;		// (its own clocks: CoopMove_StraightStep)
	VectorCopy( self->currentOrigin, bot.progressFrom );
	const float hspeed = (float)sqrt( self->client->ps.velocity[0] * self->client->ps.velocity[0]
		+ self->client->ps.velocity[1] * self->client->ps.velocity[1] );
	botStraight.s.keepWait = botStraight.toRunup && botStraight.backForPartner;	// (the walk back keeps the 3 s clock)
	if ( !botStraight.toRunup ) {
		botStraight.backForPartner = qfalse;
	}
	const int verdict = CoopMove_StraightStep( &botStraight.s, level.time, flat, dz, dist, onGround, inWay, hspeed );
	if ( verdict == COOP_STRAIGHT_REACHED && !botStraight.toRunup ) {
		botStraight.active = qfalse;
		bot.goalStatus = BOT_GOAL_ARRIVED;
		Bot_Event( "straight reached %.0f %.0f %.0f after %d ms (%s, at %.0f %.0f %.0f)", botStraight.target[0], botStraight.target[1],
			botStraight.target[2], level.time - botStraight.s.start, CoopMove_StraightModeWord( botStraight.mode ),
			self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2] );
		return qfalse;
	}
	if ( verdict != COOP_STRAIGHT_GO && verdict != COOP_STRAIGHT_WAIT && verdict != COOP_STRAIGHT_REACHED ) {
		botStraight.active = qfalse;
		bot.goalStatus = BOT_GOAL_STUCK;
		// where along the leg it gave up, for the walk map: how far along the line (takeoff to landing) of how long, and
		// for a stall what kind: held at the takeoff (something in the line the walk map does not see: a brush the box
		// only touches, an entity), or a drop whose point the floor goes on under (the hole is beside it)
		vec3_t along;
		VectorSubtract( botStraight.target, botStraight.start, along );
		along[2] = 0;
		const float len = VectorNormalize( along );
		const float went = ( self->currentOrigin[0] - botStraight.start[0] ) * along[0] + ( self->currentOrigin[1] - botStraight.start[1] ) * along[1];
		const char *kind = "";
		if ( verdict == COOP_STRAIGHT_STALLED ) {
			if ( botStraight.mode == COOP_STRAIGHT_MODE_DROP && onGround && dz > COOP_STRAIGHT_REACH_Z && went >= len - 2 ) {
				kind = ", the floor goes on under the drop point";
			} else if ( went < 16 && !botStraight.lastJump ) {
				kind = ", held within 16 of the takeoff";
			}
		}
		Bot_Event( "straight failed (%s, %s, at %.0f %.0f %.0f, %.0f along the line of %.0f%s)", CoopMove_StraightWords( verdict ),
			CoopMove_StraightModeWord( botStraight.mode ), self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2], went, len,
			kind );
		return qfalse;
	}
	if ( botStraight.mode == COOP_STRAIGHT_MODE_CROUCH ) {
		bot.crouchUntil = level.time + 100;				// held all the leg, frame by frame
	}
	if ( verdict == COOP_STRAIGHT_WAIT ) {
		if ( !botStraight.waitTold ) {
			botStraight.waitTold = qtrue;
			Bot_Event( "straight: waiting for the partner at %.0f %.0f %.0f to get out of the way", partner->currentOrigin[0],
				partner->currentOrigin[1], partner->currentOrigin[2] );
		}
		botStraight.movedAt = level.time;
		if ( botStraight.mode == COOP_STRAIGHT_MODE_GAP && !botStraight.lastJump && botStraight.hasRunup && !botStraight.toRunup
			&& DistanceHorizontalSquared( self->currentOrigin, botStraight.runup ) > 8 * 8 ) {	// (at it: stand there)
			// a gap's run stopped for the partner: back to the run-up point (away from the edge, braking), and the run
			// again from there once the way is clear (from a stand at the edge the jump falls short)
			botStraight.toRunup = qtrue;
			botStraight.backForPartner = qtrue;
			CoopMove_StraightHeadFor( &botStraight.s, level.time, Distance( self->currentOrigin, botStraight.runup ) );
			Bot_Event( "straight: back to the run-up point %.0f %.0f %.0f till the partner is out of the way", botStraight.runup[0],
				botStraight.runup[1], botStraight.runup[2] );
		}
		const float hs = (float)sqrt( self->client->ps.velocity[0] * self->client->ps.velocity[0]
			+ self->client->ps.velocity[1] * self->client->ps.velocity[1] );
		const int brake = onGround && hs > 1 ? CoopMove_StraightBrake( hs ) : 0;
		if ( bot_straightTrace->integer ) {
			gi.Printf( "STRACE %d %.0f %.0f %.0f vel %.0f %.0f %.0f %s flat %.0f dz %.0f wait brake %d\n", level.time - botStraight.s.start,
				self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2], self->client->ps.velocity[0],
				self->client->ps.velocity[1], self->client->ps.velocity[2], onGround ? "ground" : "air", flat, dz, brake );
		}
		if ( brake > 0 ) {
			// still running: brake against the run, sized to stop it and not turn it round (CoopMove_StraightBrake),
			// not coast on toward the edge on the floor's friction alone
			VectorSet( moveDir, -self->client->ps.velocity[0] / hs, -self->client->ps.velocity[1] / hs, 0 );
			botStraight.speed = brake;
			return qtrue;
		}
		return qfalse;
	}
	VectorSubtract( headFor, self->currentOrigin, moveDir );
	moveDir[2] = 0;
	float toGo = VectorNormalize( moveDir );
	if ( !onGround && !botStraight.toRunup ) {
		// in the air: steer the flight to come to rest at the landing (CoopMove_StraightAirSteer)
		const float toPoint[2] = { botStraight.target[0] - self->currentOrigin[0], botStraight.target[1] - self->currentOrigin[1] };
		const float vel[2] = { self->client->ps.velocity[0], self->client->ps.velocity[1] };
		float dir[2];
		botStraight.speed = CoopMove_StraightAirSteer( toPoint, vel, dir );
		VectorSet( moveDir, dir[0], dir[1], 0 );
		if ( bot_straightTrace->integer ) {
			gi.Printf( "STRACE %d %.0f %.0f %.0f vel %.0f %.0f %.0f air flat %.0f dz %.0f push %d\n", level.time - botStraight.s.start,
				self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2], vel[0], vel[1], self->client->ps.velocity[2],
				flat, dz, botStraight.speed );
		}
		return (qboolean)( botStraight.speed > 0 );
	}
	// still up on the takeoff's floor, above the landing: on along the line, takeoff to landing, not at the point (a
	// drop's landing is often within the box's half width of the edge: at the point the box still stands on the
	// ledge; kejim_base's coolant drop lands 16 out and the bot stood at the edge, 9 from it, until its stall)
	vec3_t line;
	VectorSubtract( botStraight.target, botStraight.start, line );
	line[2] = 0;
	const float lineLen = VectorNormalize( line );
	const float past = ( self->currentOrigin[0] - botStraight.start[0] ) * line[0] + ( self->currentOrigin[1] - botStraight.start[1] ) * line[1];
	const qboolean offTheEdge = (qboolean)( !botStraight.toRunup && CoopMove_StraightOverEdge( onGround, dz, flat, lineLen, past ) );
	if ( offTheEdge ) {
		VectorCopy( line, moveDir );
		toGo = 1;
	} else if ( toGo < 0.5f ) {
		return qfalse;									// right above it: down we come
	}
	if ( bot_straightTrace->integer ) {					// (a developer's trace of the leg, frame by frame)
		gi.Printf( "STRACE %d %.0f %.0f %.0f vel %.0f %.0f %.0f %s flat %.0f dz %.0f past %.0f%s\n", level.time - botStraight.s.start,
			self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2], self->client->ps.velocity[0],
			self->client->ps.velocity[1], self->client->ps.velocity[2], onGround ? "ground" : "air", flat, dz, past,
			offTheEdge ? " off-the-edge" : "" );
	}
	// how fast: jump and gap run; walk, crouch and drop slow near the landing (a drop is a step off its edge: at a run
	// the bot flew 95 past kejim_base leg 177-73's drop point, 18 out and 148 down); the way back to a run-up point
	// slows near it
	botStraight.speed = botStraight.toRunup ? CoopMove_ApproachSpeed( toGo, 4 )
		: CoopMove_StraightSpeed( botStraight.lastJump && onGround ? COOP_STRAIGHT_MODE_WALK : botStraight.mode, onGround,
			offTheEdge ? 0 : flat );		// (down again after its jump: as a walk, braking at the landing)
	if ( botStraight.toRunup ) {
		return qtrue;
	}
	// pressing on and getting no nearer across (against a ledge): for how long. (Not "not moving": at kejim_post leg
	// 176-200's first jump up the bot slid to and fro along the ledge's foot, 8 to 15 from the point, for 1.5 s.)
	if ( !onGround || flat < botStraight.nearest - 2 ) {
		botStraight.nearest = flat;
		botStraight.movedAt = level.time;
	}
	if ( botStraight.mode == COOP_STRAIGHT_MODE_JUMP || botStraight.mode == COOP_STRAIGHT_MODE_GAP ) {
		const qboolean edge = (qboolean)( onGround && Bot_StraightEdge( self, moveDir ) );
		const int since = botStraight.lastJump ? level.time - botStraight.lastJump : -1;
		const int stuck = level.time - botStraight.movedAt;
		if ( CoopMove_StraightJump( botStraight.mode, onGround, edge, stuck, hspeed, since, past ) ) {
			botStraight.lastJump = level.time;
			bot.jumpUntil = level.time + ( botStraight.mode == COOP_STRAIGHT_MODE_JUMP ? 400 : 200 );	// (held: a Force jump goes higher)
			botStraight.nearest = 1e6f;
			botStraight.movedAt = level.time;
			Bot_Event( "straight: jump at %.0f %.0f %.0f (%s, %.0f past the takeoff, %.0f to go, %.0f up, speed %.0f)",
				self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2],
				edge ? "the edge" : stuck >= COOP_STRAIGHT_STUCK_MS ? "against the ledge" : "no edge seen",
				past, flat, botStraight.target[2] - self->currentOrigin[2], hspeed );
		}
	}
	return qtrue;
}

// ---------------------------------------------------------------- pressing a door's switch
// shut and not on its way (a door just set moving is still within a unit of where it was)
static qboolean Bot_DoorAtClosed( const gentity_t *door ) {
	return (qboolean)( Distance( door->currentOrigin, ( door->spawnflags & 1 ) ? door->pos2 : door->pos1 ) < 1
		&& door->moverState != MOVER_1TO2 && door->moverState != MOVER_2TO1 );
}

static void Bot_SwitchEnd( gentity_t *self, qboolean opened, const char *why ) {
	const int d = botSwitch.door;
	const gentity_t *door = &g_entities[d];
	const char *name = door->targetname ? door->targetname : g_entities[botSwitch.trig].target ? g_entities[botSwitch.trig].target : "";
	Bot_SwitchDrop();
	if ( opened ) {
		botSwitchOpens[d] = (byte)( botSwitchOpens[d] < 255 ? botSwitchOpens[d] + 1 : 255 );
		Bot_Event( "door %d %s: its switch %s it after %d ms%s", d, name, why, level.time - botSwitch.since,
			botSwitchOpens[d] >= BOT_SWITCH_OPENS ? va( " (%d times for this goal: not pressed again for it)", botSwitchOpens[d] ) : "" );
	} else {
		botSwitchFailedAt[d] = level.time + 1;
		botSwitchFails[d] = (byte)( botSwitchFails[d] < 255 ? botSwitchFails[d] + 1 : 255 );
		Bot_Event( "door %d %s: %s; its switch is not tried again for %d s", d, name, why, Bot_SwitchRetryMs( d ) / 1000 );
	}
	Bot_Plan( self );						// through the door now, or round it (fired-only or locked again)
}

// a use press with the bot's box at mins..maxs fires t (its brushes take the box in; still there and on) and no
// other use trigger the bot may not press by itself (Bot_UseOk: kejim_post's code wheels); a sound-only one
// (cairn_bay t541, "door locked") is fine
static qboolean Bot_SwitchPressOk( const gentity_t *t, const vec3_t mins, const vec3_t maxs ) {
	if ( !t->inuse || !( t->contents & CONTENTS_TRIGGER ) || ( t->svFlags & SVF_INACTIVE ) || !gi.EntityContact( mins, maxs, t ) ) {
		return qfalse;
	}
	gentity_t *touch[64];
	const int nt = gi.EntitiesInBox( mins, maxs, touch, 64 );
	for ( int k = 0; k < nt; k++ ) {
		const gentity_t *o = touch[k];
		if ( o != t && o->classname && ( o->spawnflags & 4 ) && ( o->contents & CONTENTS_TRIGGER ) && !( o->svFlags & SVF_INACTIVE )
			&& ( !Q_stricmp( o->classname, "trigger_multiple" ) || !Q_stricmp( o->classname, "trigger_once" ) )
			&& !( o->target && t->target && !Q_stricmp( o->target, t->target ) )		// the same switch's other half
			&& gi.EntityContact( mins, maxs, o ) && !Bot_UseOk( o ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

// a spot in trigger t to press from (spot: a point of CoopDoor_PressSpots at the bot's height): a floor under it
// within COOP_DOOR_SWITCH_CLIMB of the bot's (as CoopDoor_RankSwitches takes switches in), a player fits there, a
// press there is fine (Bot_SwitchPressOk) and the bot walks there from here. out: the player's origin there.
// partnerFree: not where the partner stands.
static qboolean Bot_SwitchSpot( gentity_t *self, const gentity_t *t, const float *spot, qboolean partnerFree, vec3_t out ) {
	// a footprint dropped from COOP_DOOR_SWITCH_CLIMB above the bot's feet (from the feet under a ceiling there) to
	// as far below them; the level's own floor (not the partner standing there: the second pass takes its spot)
	const float feet = self->currentOrigin[2] + playerMins[2];
	const vec3_t fmins = { -12, -12, 0 }, fmaxs = { 12, 12, 1 };
	const int floorMask = ( MASK_PLAYERSOLID & ~CONTENTS_BODY ) | MASK_WATER;
	vec3_t p, down;
	VectorSet( p, spot[0], spot[1], feet + COOP_DOOR_SWITCH_CLIMB );
	VectorSet( down, spot[0], spot[1], feet - COOP_DOOR_SWITCH_CLIMB );
	trace_t tr;
	gi.trace( &tr, p, fmins, fmaxs, down, self->s.number, floorMask, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid ) {
		p[2] = feet + 1;
		gi.trace( &tr, p, fmins, fmaxs, down, self->s.number, floorMask, G2_NOCOLLIDE, 0 );
	}
	if ( tr.startsolid || tr.allsolid || tr.fraction >= 1.0f ) {
		return qfalse;
	}
	p[2] = tr.endpos[2] - playerMins[2] + 1;
	vec3_t pMins, pMaxs;
	VectorAdd( p, playerMins, pMins );
	VectorAdd( p, playerMaxs, pMaxs );
	const gentity_t *partner = G_PlayerNum( 1 );
	if ( partnerFree && partner && partner->inuse && partner->health > 0 && Bot_BoxGap( partner->absmin, partner->absmax, pMins, pMaxs ) < 2 ) {
		return qfalse;						// the partner stands there (pressing it too): another spot
	}
	if ( !Bot_SwitchPressOk( t, pMins, pMaxs ) ) {
		return qfalse;
	}
	// the partner or someone else standing there, or on the way, moves: only the level's own solids count
	const int mask = MASK_PLAYERSOLID & ~CONTENTS_BODY;
	gi.trace( &tr, p, playerMins, playerMaxs, p, self->s.number, mask, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.allsolid || !Bot_ClearWalk( self, self->currentOrigin, p, mask ) ) {
		return qfalse;
	}
	VectorCopy( p, out );
	return qtrue;
}

// the switch's face: the func_usable in or by the trigger's box (its panel) nearest the spot the bot presses from,
// else the box's middle
static void Bot_SwitchPanel( const gentity_t *t, const vec3_t spot, vec3_t out ) {
	VectorAdd( t->absmin, t->absmax, out );
	VectorScale( out, 0.5f, out );
	float best = 1e12f;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *u = &g_entities[i];
		if ( !u->inuse || !u->classname || Q_stricmp( u->classname, "func_usable" ) ) {
			continue;
		}
		vec3_t lo, hi, c;
		VectorSet( lo, t->absmin[0] - 24, t->absmin[1] - 24, t->absmin[2] - 24 );
		VectorSet( hi, t->absmax[0] + 24, t->absmax[1] + 24, t->absmax[2] + 24 );
		if ( Bot_BoxGap( u->absmin, u->absmax, lo, hi ) > 0 ) {
			continue;
		}
		VectorAdd( u->absmin, u->absmax, c );
		VectorScale( c, 0.5f, c );
		const float d = DistanceSquared( c, spot );
		if ( d < best ) {
			best = d;
			VectorCopy( c, out );
		}
	}
}

// the door on the path's link under way is one with a switch, closed, and close: start the press. qtrue: a press
// is under way. (A door further on that closes the way, bot.blockDoor, does not keep the bot from opening this one.)
static qboolean Bot_SwitchCheck( gentity_t *self ) {
	if ( botSwitch.active ) {
		return qtrue;
	}
	if ( bot.pathAt >= bot.pathLen || botRide.active ) {
		return qfalse;
	}
	vec3_t a, b;
	if ( bot.pathAt > 0 ) {
		navigator.GetNodePosition( bot.path[bot.pathAt - 1], a );
	} else {
		VectorCopy( self->currentOrigin, a );
	}
	navigator.GetNodePosition( bot.path[bot.pathAt], b );
	const botLink_t *link = Bot_PathLink( bot.pathAt );
	const int d = link ? Bot_DoorOnExtraLink( a, link, b ) : Bot_DoorOnLink( a, b );	// (a ride's own lift is no door)
	if ( d < 0 || botDoors[d].verdict != COOP_DOOR_SWITCH ) {
		return qfalse;
	}
	const float gap = Bot_BoxGap( self->absmin, self->absmax, botDoors[d].mins, botDoors[d].maxs );
	if ( gap > BOT_SWITCH_START ) {
		return qfalse;
	}
	gentity_t *door = &g_entities[botDoors[d].num];
	if ( !Bot_DoorAtClosed( door ) ) {
		return qfalse;					// on its way already (the partner pressed it)
	}
	if ( botSwitchLook.door == door->s.number && level.time >= botSwitchLook.at && level.time - botSwitchLook.at < BOT_SWITCH_LOOK_MS ) {
		return qfalse;					// looked a moment ago and found nothing to press from
	}
	int cands[BOT_SWITCH_CANDS];
	const char *relays[BOT_SWITCH_CANDS];
	const int nc = Bot_FindDoorSwitches( door, botDoors[d].mins, botDoors[d].maxs, cands, relays, BOT_SWITCH_CANDS );
	if ( !nc ) {
		botSwitchLook.door = door->s.number;
		botSwitchLook.at = level.time;
		return qfalse;
	}
	// where to stand: inside a switch's box (nearest switch first, then nearest spot), where a player fits on a floor
	// and walks to from here; first a spot the partner does not stand on, else one it does (it is pressing the switch:
	// wait by it)
	static float spots[BOT_SWITCH_SPOTS][3];
	int pick = -1;
	vec3_t spot;
	for ( int pass = 0; pass < 2 && pick < 0; pass++ ) {
		for ( int c = 0; c < nc && pick < 0; c++ ) {
			const gentity_t *t = &g_entities[cands[c]];
			const int n = CoopDoor_PressSpots( t->absmin, t->absmax, self->currentOrigin, spots, BOT_SWITCH_SPOTS );
			for ( int i = 0; i < n && pick < 0; i++ ) {
				if ( Bot_SwitchSpot( self, t, spots[i], (qboolean)!pass, spot ) ) {
					pick = c;
				}
			}
		}
	}
	for ( int c = 0; c < nc && pick < 0; c++ ) {
		if ( Bot_SwitchPressOk( &g_entities[cands[c]], self->absmin, self->absmax ) ) {
			VectorCopy( self->currentOrigin, spot );		// in it already, where a press is fine
			pick = c;
		}
	}
	if ( pick < 0 ) {
		if ( gap > BOT_SWITCH_AT_DOOR ) {
			botSwitchLook.door = door->s.number;			// from nearer the door, maybe
			botSwitchLook.at = level.time;
			return qfalse;
		}
		memset( &botSwitch, 0, sizeof( botSwitch ) );
		botSwitch.door = door->s.number;
		botSwitch.trig = cands[0];
		botSwitch.since = level.time;
		Bot_SwitchEnd( self, qfalse, va( "no spot in its switch (trigger %d%s) a walk from %.0f %.0f %.0f reaches",
			cands[0], nc > 1 ? va( " and %d more", nc - 1 ) : "", self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2] ) );
		return qfalse;
	}
	memset( &botSwitch, 0, sizeof( botSwitch ) );
	botSwitch.door = door->s.number;
	botSwitch.trig = cands[pick];
	botSwitch.since = level.time;
	botSwitch.active = qtrue;
	botSwitch.phase = 0;
	VectorCopy( spot, botSwitch.spot );
	const gentity_t *t = &g_entities[botSwitch.trig];
	Bot_SwitchPanel( t, botSwitch.spot, botSwitch.look );
	const float wait = t->wait > 0 ? t->wait * 1000 : 0;
	botSwitch.pressMs = (int)( wait + 2000 < 3000 ? 3000 : wait + 2000 > 12000 ? 12000 : wait + 2000 );
	Bot_Event( "door %d %s: pressing its switch at %.0f %.0f %.0f (trigger %d %s: target %s, target2 %s, use script %s, relay %s)",
		botSwitch.door, door->targetname ? door->targetname : "", botSwitch.spot[0], botSwitch.spot[1], botSwitch.spot[2],
		botSwitch.trig, t->targetname ? t->targetname : "-", t->target ? t->target : "-", t->target2 ? t->target2 : "-",
		t->behaviorSet[BSET_USE] ? t->behaviorSet[BSET_USE] : "-", relays[pick] ? relays[pick] : "-" );
	return qtrue;
}

// one frame of the press; qtrue: it steers this frame (moveDir, moving set)
static qboolean Bot_SwitchStep( gentity_t *self, vec3_t moveDir, qboolean *moving ) {
	if ( !botSwitch.active ) {
		return qfalse;
	}
	const gentity_t *door = &g_entities[botSwitch.door];
	const gentity_t *t = &g_entities[botSwitch.trig];
	if ( !door->inuse ) {
		Bot_SwitchDrop();
		return qfalse;
	}
	if ( !Bot_DoorAtClosed( door ) ) {
		Bot_SwitchEnd( self, qtrue, "opened" );
		return qfalse;
	}
	bot.stallSince = bot.progressTime = level.time;		// walking to a switch and pressing it is not being stuck
	VectorCopy( self->currentOrigin, bot.progressFrom );
	if ( !t->inuse || !( t->contents & CONTENTS_TRIGGER ) || ( t->svFlags & SVF_INACTIVE ) ) {
		// the trigger went (a trigger_once fired: ours or the partner's press) or was switched off: no more presses;
		// the door may yet move (a delay, a relay's), so wait for it a while before calling it a failure
		if ( !botSwitch.goneAt ) {
			botSwitch.goneAt = level.time;
		}
		if ( bot.tapButtons[3] == BUTTON_USE ) {
			bot.tapUntil[3] = 0;
		}
		*moving = qfalse;
		if ( level.time > ( botSwitch.giveUpAt > botSwitch.goneAt + 2000 ? botSwitch.giveUpAt : botSwitch.goneAt + 2000 ) ) {
			Bot_SwitchEnd( self, qfalse, va( "its switch (trigger %d) went or was switched off %d ms ago, and the door is still shut",
				botSwitch.trig, level.time - botSwitch.goneAt ) );
			return qfalse;
		}
		return qtrue;
	}
	const float offSpot = (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, botSwitch.spot ) );
	if ( botSwitch.phase == 0 ) {
		// a press where the bot stands is fine (its own box: Bot_SwitchPressOk), and it is at the spot looked at, or
		// well inside the trigger (the partner on the next spot may keep it off its own)
		vec3_t inMins, inMaxs;
		VectorSet( inMins, self->absmin[0] + 4, self->absmin[1] + 4, self->absmin[2] );
		VectorSet( inMaxs, self->absmax[0] - 4, self->absmax[1] - 4, self->absmax[2] );
		const qboolean atSpot = (qboolean)( ( offSpot < BOT_SWITCH_AT_SPOT || gi.EntityContact( inMins, inMaxs, t ) )
			&& Bot_SwitchPressOk( t, self->absmin, self->absmax ) );
		const gentity_t *partner = G_PlayerNum( 1 );
		const qboolean partnerIn = (qboolean)( partner && partner->inuse && partner->health > 0
			&& gi.EntityContact( partner->absmin, partner->absmax, t ) );
		if ( atSpot ) {
			botSwitch.phase = 1;
			if ( !botSwitch.giveUpAt ) {
				botSwitch.giveUpAt = level.time + botSwitch.pressMs;		// (kept if pushed off and back)
			}
			botSwitch.nextPress = level.time + 300;		// turned to it first
		} else if ( partnerIn && level.time - botSwitch.since < BOT_SWITCH_WALK_MS + botSwitch.pressMs ) {
			*moving = qfalse;							// the partner is at the switch: its press opens the door
			return qtrue;
		} else if ( level.time - botSwitch.since > BOT_SWITCH_WALK_MS + ( botSwitch.giveUpAt ? botSwitch.pressMs : 0 ) ) {
			Bot_SwitchEnd( self, qfalse, va( "could not walk to its switch's spot (%.0f units off it)", offSpot ) );
			return qfalse;
		} else {
			VectorSubtract( botSwitch.spot, self->currentOrigin, moveDir );
			moveDir[2] = 0;
			VectorNormalize( moveDir );
			*moving = qtrue;
			VectorCopy( moveDir, bot.steerDir );
			bot.pathPit = qfalse;
			if ( self->client->ps.groundEntityNum != ENTITYNUM_NONE ) {
				vec3_t way[1];
				VectorCopy( botSwitch.spot, way[0] );
				bot.pathPit = Bot_PitAlong( self, way, 1 );
			}
			return qtrue;
		}
	}
	// pressing: face it, use every second (a multiple trigger waits out its own `wait`) until the door goes; each tap
	// only where the bot stands now passes the spot's press test again
	if ( !Bot_SwitchPressOk( t, self->absmin, self->absmax ) ) {
		botSwitch.phase = 0;							// pushed out of it, or onto a stray trigger: back to the spot
		if ( bot.tapButtons[3] == BUTTON_USE ) {
			bot.tapUntil[3] = 0;
		}
		return Bot_SwitchStep( self, moveDir, moving );
	}
	*moving = qfalse;
	bot.faceMoveUntil = level.time + 200;
	if ( level.time >= botSwitch.nextPress ) {
		botSwitch.nextPress = level.time + 1000;
		bot.tapButtons[3] = BUTTON_USE;
		bot.tapUntil[3] = level.time + BOT_SWITCH_TAP_MS;
	}
	if ( level.time > botSwitch.giveUpAt ) {
		Bot_SwitchEnd( self, qfalse, va( "pressing its switch did not open it (at %.0f %.0f %.0f, in its trigger %d, "
			"trigger waits %d ms more, door state %d)", self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2],
			gi.EntityContact( self->absmin, self->absmax, t ) ? 1 : 0, t->nextthink > level.time ? t->nextthink - level.time : 0,
			door->moverState ) );
		return qfalse;
	}
	return qtrue;
}

// where the bot looks while pressing: a FACING trigger along its direction, else at the panel
static void Bot_SwitchLook( const vec3_t eye, vec3_t out ) {
	const gentity_t *t = &g_entities[botSwitch.trig];
	if ( ( t->spawnflags & 2 ) && VectorLength( t->movedir ) > 0.5f ) {
		VectorMA( eye, 64, t->movedir, out );
	} else {
		VectorCopy( botSwitch.look, out );
	}
}

// ---------------------------------------------------------------- the jump simulator in the game (bot_jumpSim)
// Before the bot runs a jump it is simulated (coop_jumpsim: the game's movement rules in 8 ms steps, the executor's own
// 50 ms decisions) from the run-up start, against the world as gi.trace sees it, with the moving brush entities near
// the jump (lifts, trains, doors on their way) moved to where their trajectories put them at each server frame. When
// the plan does not land, other plans are tried: Force level (lowest first), hold (shortest first: the first frame, or
// let go once the feet are 12, 40 or 90 over the landing, or the whole rise), facing (straight first, then 25 and 50
// off with a turn to the aim at 150 or 350 ms), run-up speed (slowest first). The first that lands on the target, unhurt,
// is the jump. With movers about and nothing found, later starts are tried (the bot waits for its window). A few ms a
// server frame (bot_jumpSimMs); the bot stands at the run-up start meanwhile. Nothing here is the bot's own: the
// player, the Force level and the trace's pass entity are parameters (the guide line can ask the same).
//   bot_jumpSim 1      on (0: the jump runs as planned, unchecked)
//   bot_jumpSimMs 4    the search's budget a server frame
#define BOT_SIM_MASK		( MASK_PLAYERSOLID & ~CONTENTS_BODY )	// people move: they do not block a plan
#define BOT_SIM_MAX_MOVERS	32
#define BOT_SIM_MAX_DELAY	4000		// the longest wait for a window
#define BOT_SIM_DELAY_STEP	100
extern void EvaluateTrajectory( const trajectory_t *tr, int atTime, vec3_t result );
static struct {
	int			passEnt, t0, bucket, n;
	gentity_t	*ents[BOT_SIM_MAX_MOVERS];
	vec3_t		saved[BOT_SIM_MAX_MOVERS];
	int			legEnd;				// the earliest end of a gathered mover's current leg (0: none ends)
	qboolean	touched;			// the simulated jump touched a gathered mover
} botSim;

// the moving brush entities whose sweep (now to the end of their current leg) comes near the box
static int G_CoopSimMovers( const vec3_t mins, const vec3_t maxs ) {
	botSim.n = 0;
	botSim.legEnd = 0;
	for ( int i = 0; i < globals.num_entities && botSim.n < BOT_SIM_MAX_MOVERS; i++ ) {
		gentity_t *e = &g_entities[i];
		if ( !e->inuse || e->s.eType != ET_MOVER || !( e->contents & ( CONTENTS_SOLID | CONTENTS_PLAYERCLIP ) )
			|| e->s.pos.trType == TR_STATIONARY ) {
			continue;
		}
		const int endTime = e->s.pos.trDuration ? e->s.pos.trTime + e->s.pos.trDuration : level.time + BOT_SIM_MAX_DELAY + 6000;
		vec3_t end;
		EvaluateTrajectory( &e->s.pos, endTime, end );
		qboolean near = qtrue;
		for ( int k = 0; k < 3; k++ ) {
			float d = end[k] - e->currentOrigin[k];
			if ( e->s.pos.trType == TR_SINE ) {
				d = (float)fabs( e->s.pos.trDelta[k] ) * 2;
			}
			const float lo = e->absmin[k] + ( d < 0 ? d : 0 ) - ( e->s.pos.trType == TR_SINE ? d : 0 );
			const float hi = e->absmax[k] + ( d > 0 ? d : 0 );
			if ( hi < mins[k] || lo > maxs[k] ) {
				near = qfalse;
			}
		}
		if ( !near ) {
			continue;
		}
		botSim.ents[botSim.n] = e;
		VectorCopy( e->currentOrigin, botSim.saved[botSim.n++] );
		if ( e->s.pos.trDuration && ( !botSim.legEnd || endTime < botSim.legEnd ) ) {
			botSim.legEnd = endTime;
		}
	}
	return botSim.n;
}

// movers advance once a server frame: placed for the frame the simulated time falls in
static void G_CoopSimPlace( int bucket ) {
	for ( int i = 0; i < botSim.n; i++ ) {
		gentity_t *e = botSim.ents[i];
		EvaluateTrajectory( &e->s.pos, botSim.t0 + bucket * 50, e->currentOrigin );
		gi.linkentity( e );
	}
}

static void G_CoopSimRestore( void ) {
	for ( int i = 0; i < botSim.n; i++ ) {
		VectorCopy( botSim.saved[i], botSim.ents[i]->currentOrigin );
		gi.linkentity( botSim.ents[i] );
	}
}

static void G_CoopSimTrace( void *, const float start[3], const float mins[3], const float maxs[3], const float end[3], int timeMs,
	coopSimTrace_t *out ) {
	if ( botSim.n && timeMs / 50 != botSim.bucket ) {
		botSim.bucket = timeMs / 50;
		G_CoopSimPlace( botSim.bucket );
	}
	trace_t tr;
	gi.trace( &tr, start, mins, maxs, end, botSim.passEnt, BOT_SIM_MASK, G2_NOCOLLIDE, 0 );
	for ( int i = 0; i < botSim.n && tr.fraction < 1.0f; i++ ) {
		if ( botSim.ents[i]->s.number == tr.entityNum ) {
			botSim.touched = qtrue;
		}
	}
	out->fraction = tr.fraction;
	VectorCopy( tr.endpos, out->endpos );
	VectorCopy( tr.plane.normal, out->normal );
	out->startSolid = tr.startsolid;
	out->allSolid = tr.allsolid;
}

// one simulated jump of player `who` from feet (standing), now; movers as G_CoopSimMovers gathered them
static int G_CoopSimJump( const gentity_t *who, const coopJumpPlan_t *plan, const vec3_t feet, coopJumpResult_t *out ) {
	coopSimWorld_t w;
	CoopJumpSim_DefaultWorld( &w );
	w.trace = G_CoopSimTrace;
	w.gravity = who->client && who->client->ps.gravity > 0 ? (float)who->client->ps.gravity : g_gravity->value;
	VectorCopy( playerMins, w.mins );
	VectorCopy( playerMaxs, w.maxs );
	botSim.passEnt = who->s.number;
	botSim.t0 = level.time;
	botSim.bucket = -1;
	botSim.touched = qfalse;
	const float still[3] = { 0, 0, 0 };
	const int r = CoopJumpSim_Run( &w, plan, feet, still, out );
	if ( botSim.n ) {
		G_CoopSimRestore();
	}
	return r;
}

// a landing on the jump's target: on its piece, as the planner will see it
static qboolean Bot_JumpLandOk( const botJumpDef_t *j, const vec3_t feet, char *why, size_t whySize ) {
	const float off = (float)sqrt( DistanceHorizontalSquared( feet, j->land ) ), dz = feet[2] - j->land[2];
	// the piece the next plan starts from (a landing the planner puts back on the piece it jumped from is a loop)
	const int comp = CoopNav_StartPiece( G_CoopNavMesh( NULL ), feet );
	const qboolean ok = (qboolean)( comp == j->landComp );
	if ( why ) {
		Com_sprintf( why, whySize, "off %.0f dz %.0f piece %d of %d", off, dz, comp, j->landComp );
	}
	return ok;
}

// the run-up start for a facing and speed: back from the takeoff as far as the speed needs (at least 32), on the floor
static qboolean Bot_SimSpot( const gentity_t *self, const vec3_t to, float yaw, float speed, vec3_t out ) {
	float need = 0;
	if ( speed >= 10 ) {
		need = 32;
		while ( need < 400 && CoopJumpSim_SpeedAfter( need, 8 ) < speed - 1 ) {
			need += 4;
		}
	}
	const float yr = DEG2RAD( yaw );
	vec3_t a = { to[0] - (float)cos( yr ) * need, to[1] - (float)sin( yr ) * need, to[2] - playerMins[2] + 18 }, b;
	VectorCopy( a, b );
	b[2] -= 18 + 36;
	trace_t tr;
	gi.trace( &tr, a, playerMins, playerMaxs, b, self->s.number, BOT_SIM_MASK, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.allsolid || tr.fraction >= 1.0f || tr.plane.normal[2] < 0.7f ) {
		return qfalse;
	}
	VectorCopy( tr.endpos, out );
	out[2] += playerMins[2];
	return qtrue;
}

#define BOT_SIM_HOLDS		5
#define BOT_SIM_FACINGS		9
#define BOT_SIM_SPEEDS		3
#define BOT_SIM_PER_LEVEL	( BOT_SIM_HOLDS * BOT_SIM_FACINGS * BOT_SIM_SPEEDS )
static const float kSimRelease[BOT_SIM_HOLDS] = { -1, 12, 40, 90, 0 };	// -1 the first frame, 0 the whole rise, else over the landing
static const float kSimFacing[BOT_SIM_FACINGS][2] = { { 0, 0 }, { -25, 150 }, { 25, 150 }, { -25, 350 }, { 25, 350 },
	{ -50, 150 }, { 50, 150 }, { -50, 350 }, { 50, 350 } };
static const float kSimSpeed[BOT_SIM_SPEEDS] = { 120, 180, 250 };

// plan k of a jump: 0 its own, then the search's (qfalse: no such plan, or one the tables rule out)
static qboolean Bot_SimPlan( const gentity_t *self, const botJumpDef_t *j, int k, int Lmin, int Lmax, coopJumpPlan_t *p,
	vec3_t spot ) {
	memset( p, 0, sizeof( *p ) );
	VectorCopy( j->to, p->to );
	VectorCopy( j->aim, p->aim );
	p->forcePoints = self->client->ps.forcePower;
	p->failBelowZ = ( j->to[2] < j->land[2] ? j->to[2] : j->land[2] ) - 400;
	const float aimYaw = RAD2DEG( (float)atan2( j->aim[1] - j->to[1], j->aim[0] - j->to[0] ) );
	if ( k == 0 ) {
		p->L = Lmin > j->L ? Lmin : j->L;
		p->L = p->L > Lmax ? Lmax : p->L;
		p->yaw = j->yaw;
		p->speed = j->speed;
		p->holdMs = j->holdMs;
		p->turnMs = j->turnMs;
		Bot_JumpRunSpot( j, spot );
		vec3_t floorSpot;
		if ( Bot_SimSpot( self, spot, 0, 0, floorSpot ) ) {
			VectorCopy( floorSpot, spot );		// the list's run-up start, on the floor
		}
		return qtrue;
	}
	k--;
	const int L = Lmin + k / BOT_SIM_PER_LEVEL;
	if ( L > Lmax ) {
		return qfalse;
	}
	k %= BOT_SIM_PER_LEVEL;
	const int hold = k / ( BOT_SIM_FACINGS * BOT_SIM_SPEEDS ), facing = k / BOT_SIM_SPEEDS % BOT_SIM_FACINGS, speed = k % BOT_SIM_SPEEDS;
	const float dz = j->land[2] - j->to[2], dist = (float)sqrt( DistanceHorizontalSquared( j->to, j->land ) );
	if ( coopJumpRise[L] < dz - 2 || dist > coopJumpReach[L] + 64 ) {
		return qfalse;							// out of this level's reach
	}
	if ( kSimRelease[hold] > 0 && dz + kSimRelease[hold] > coopJumpRise[L] ) {
		return qfalse;							// never that high: the whole rise is another plan
	}
	p->L = L;
	p->yaw = AngleNormalize180( aimYaw + kSimFacing[facing][0] );
	p->turnMs = (int)kSimFacing[facing][1];
	p->speed = 250.0f * CoopJumpSim_Stick( kSimSpeed[speed] ) / 127.0f;
	if ( kSimRelease[hold] < 0 ) {
		p->holdMs = 50;
	} else if ( kSimRelease[hold] == 0 ) {
		p->holdMs = 2000;
	} else {
		p->holdMs = 2000;
		p->useReleaseZ = 1;
		p->releaseZ = j->land[2] + kSimRelease[hold];
	}
	return Bot_SimSpot( self, j->to, p->yaw, p->speed, spot );
}

#define BOT_SIM_WAITLEG		-2

// the search, a few ms a frame: 1 found (the jump takes the plan; botJump.simRes, goTime), 0 not yet, -1 none lands,
// BOT_SIM_WAITLEG: only a mover's next leg can tell (botJump.goTime: search again then)
static int Bot_JumpSimSearch( gentity_t *self, botJumpDef_t *j ) {
	// the hold flies by the player's real level (bot_jumpSetForce: from the jump's own up to the planner's)
	const int Lmin = bot_jumpSetForce->integer ? j->L : Bot_ForceLevel( self );
	const int Lmax = bot_jumpSetForce->integer ? Bot_JumpForce( self ) : Lmin;
	vec3_t mins, maxs, spot;
	Bot_JumpRunSpot( j, spot );
	for ( int k = 0; k < 3; k++ ) {
		mins[k] = Q_min( Q_min( spot[k], j->to[k] ), j->land[k] ) - 400;
		maxs[k] = Q_max( Q_max( spot[k], j->to[k] ), j->land[k] ) + 400;
	}
	maxs[2] += 100;
	botJump.simMovers = G_CoopSimMovers( mins, maxs );		// every frame: they moved since
	if ( botJump.simState != BOTSIM_SEARCH ) {
		botJump.simState = BOTSIM_SEARCH;
		botJump.simNext = botJump.simStage = botJump.simRuns = 0;
		botJump.simBest = 0;
		botJump.simBestOff = 1e9f;
		botJump.simLegWait = qfalse;
	}
	const int t0 = gi.Milliseconds(), budget = bot_jumpSimMs->integer > 0 ? bot_jumpSimMs->integer : 1;
	const int plans = 1 + ( Lmax - Lmin + 1 ) * BOT_SIM_PER_LEVEL;
	vec3_t feet;
	Bot_JumpFeet( self, feet );
	for ( int runs = 0; !runs || gi.Milliseconds() - t0 < budget; ) {
		int k, delay = 0;
		if ( botJump.simStage == 0 ) {
			k = botJump.simNext++;
			if ( k >= plans ) {
				if ( !botJump.simMovers ) {
					return -1;
				}
				botJump.simStage = 1;			// a later start: the plan, and the one that came nearest
				botJump.simNext = 0;
				continue;
			}
		} else {
			const int n = botJump.simNext++;
			delay = ( n / 2 + 1 ) * BOT_SIM_DELAY_STEP;
			k = n % 2 ? botJump.simBest : 0;
			if ( delay > BOT_SIM_MAX_DELAY ) {
				if ( botJump.simLegWait && botSim.legEnd > level.time ) {
					botJump.goTime = botSim.legEnd + 100;
					botJump.simState = BOTSIM_NONE;
					return BOT_SIM_WAITLEG;
				}
				return -1;
			}
			if ( n % 2 && !botJump.simBest ) {
				continue;
			}
		}
		coopJumpPlan_t p;
		if ( !Bot_SimPlan( self, j, k, Lmin, Lmax, &p, spot ) ) {
			continue;
		}
		if ( DistanceHorizontalSquared( feet, spot ) < 16 * 16 && fabs( feet[2] - spot[2] ) < 18 ) {
			VectorCopy( feet, spot );			// it stands there: from where it really is
		}
		p.startDelayMs = delay + 50;			// the run-up's first stick goes out a frame after the go
		coopJumpResult_t r;
		G_CoopSimJump( self, &p, spot, &r );
		botJump.simRuns++;
		runs++;
		if ( r.result != COOPSIM_LANDED || r.hurt ) {
			continue;
		}
		if ( !Bot_JumpLandOk( j, r.land, NULL, 0 ) ) {
			const float off = (float)sqrt( DistanceHorizontalSquared( r.land, j->land ) );
			if ( off < botJump.simBestOff ) {
				botJump.simBestOff = off;
				botJump.simBest = k;
			}
			continue;
		}
		if ( botSim.touched && botSim.legEnd && level.time + r.landMs > botSim.legEnd ) {
			botJump.simLegWait = qtrue;			// it comes down on a mover after its leg ends: where it is then is unknown
			continue;
		}
		// the jump: the plan that lands
		const int held = ( r.heldMs + 49 ) / 50 * 50;
		j->L = p.L;
		j->yaw = p.yaw;
		j->speed = p.speed;
		j->turnMs = p.turnMs;
		j->holdMs = k == 0 ? j->holdMs : held < 50 ? 50 : held;
		j->apexZ = r.apexZ;
		if ( k != 0 ) {
			VectorCopy( spot, j->run );
		}
		j->simOk = (qboolean)!botSim.touched;
		botJump.simRes = r;
		botJump.simDelay = delay;
		botJump.goTime = level.time + delay;
		botJump.simPlan = k;
		botJump.simState = BOTSIM_FOUND;
		return 1;
	}
	return 0;
}

// ---------------------------------------------------------------- the plan as a line (bot_showPlan)
// The guide line (g_coop_path.cpp, the H key's line, drawn by cgame) shows the bot's plan instead of the way to the
// partner: from its feet along the walk's corners to the run-up start, the run-up, the jump's arc (the simulator's when
// it has one), then jump after jump (the planner's chain) on to the goal. Built again four times a second.
//   bot_showPlan 1     on (0: the line is the partner's again)
#define BOT_PLAN_MAX		768
static struct {
	float	pts[BOT_PLAN_MAX][3];
	int		num, seq, next;
} botPlanLine;

static void Bot_PlanLineAdd( const vec3_t feet ) {
	if ( botPlanLine.num >= BOT_PLAN_MAX ) {
		return;
	}
	float *p = botPlanLine.pts[botPlanLine.num];
	if ( botPlanLine.num && Distance( botPlanLine.pts[botPlanLine.num - 1], feet ) < 2 ) {
		return;
	}
	VectorSet( p, feet[0], feet[1], feet[2] + 4 );		// just over the floor, as the guide line is
	botPlanLine.num++;
}

// a jump: its run-up and its arc (a parabola through the apex when there is no simulated one)
static void Bot_PlanLineJump( const botJumpDef_t *j, const coopJumpResult_t *sim ) {
	vec3_t spot;
	Bot_JumpRunSpot( j, spot );
	Bot_PlanLineAdd( spot );
	Bot_PlanLineAdd( j->to );
	if ( sim ) {
		for ( int i = 0; i < sim->numArc; i++ ) {
			Bot_PlanLineAdd( sim->arc[i] );
		}
		Bot_PlanLineAdd( sim->land );
		return;
	}
	const float top = j->apexZ > ( j->to[2] > j->land[2] ? j->to[2] : j->land[2] ) ? j->apexZ : ( j->to[2] > j->land[2] ? j->to[2] : j->land[2] ) + 16;
	for ( int i = 1; i <= 12; i++ ) {
		const float t = i / 12.0f;
		vec3_t p;
		p[0] = j->to[0] + ( j->land[0] - j->to[0] ) * t;
		p[1] = j->to[1] + ( j->land[1] - j->to[1] ) * t;
		// through to (t 0), the top (t 0.5) and land (t 1)
		const float a = j->to[2], c = j->land[2], b = top;
		p[2] = a * ( 1 - t ) * ( 1 - 2 * t ) + b * 4 * t * ( 1 - t ) + c * t * ( 2 * t - 1 );
		Bot_PlanLineAdd( p );
	}
}

static void Bot_PlanLineWalk( coopNavMesh_t *mesh, const vec3_t from, const vec3_t to ) {
	static float way[BOT_MESH_MAX][3];
	static unsigned char area[BOT_MESH_MAX];
	coopNavPathInfo_t info;
	const int n = CoopNav_FindPath( mesh, from, to, way, area, BOT_MESH_MAX, &info );
	for ( int i = 0; i < n; i++ ) {
		Bot_PlanLineAdd( way[i] );
	}
}

static void Bot_PlanLineBuild( gentity_t *self ) {
	botPlanLine.num = 0;
	botPlanLine.seq++;
	coopNavMesh_t *mesh = G_CoopNavMesh( NULL );
	if ( !mesh || bot.goalStatus != BOT_GOAL_MOVING || self->health <= 0 ) {
		return;
	}
	vec3_t feet, goalFeet;
	Bot_JumpFeet( self, feet );
	VectorCopy( bot.goal, goalFeet );
	goalFeet[2] += playerMins[2];
	Bot_PlanLineAdd( feet );
	if ( botJump.phase == BOTJ_NONE && bot.pathAt < bot.pathLen ) {
		// over the level's waypoints: each on its floor, then the goal
		for ( int k = bot.pathAt; k < bot.pathLen; k++ ) {
			vec3_t p, down;
			navigator.GetNodePosition( bot.path[k], p );
			VectorCopy( p, down );
			down[2] -= 128;
			p[2] += 8;
			trace_t tr;
			gi.trace( &tr, p, NULL, NULL, down, ENTITYNUM_NONE, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
			if ( !tr.startsolid && tr.fraction < 1.0f ) {
				VectorCopy( tr.endpos, p );
			} else {
				p[2] -= 8;
			}
			Bot_PlanLineAdd( p );
		}
		Bot_PlanLineAdd( goalFeet );
		return;
	}
	if ( botJump.phase < BOTJ_APPROACH ) {
		for ( int i = botMesh.at; i < botMesh.num; i++ ) {
			vec3_t p;
			VectorCopy( botMesh.pts[i], p );
			p[2] += playerMins[2];
			Bot_PlanLineAdd( p );
		}
	}
	if ( botJump.phase == BOTJ_NONE || botJump.idx < 0 ) {
		if ( botMesh.num ) {
			Bot_PlanLineAdd( goalFeet );
		}
		return;
	}
	// the jump under way, then the planner's chain from its landing to the goal
	const botJumpDef_t *j = &botJumps[botJump.idx];
	if ( botJump.phase < BOTJ_AIR ) {
		Bot_PlanLineJump( j, botJump.simState == BOTSIM_FOUND ? &botJump.simRes : NULL );
	} else {
		Bot_PlanLineAdd( j->land );
	}
	const int goalComp = CoopNav_StartPiece( mesh, goalFeet );
	vec3_t from;
	VectorCopy( j->land, from );
	int comp = j->landComp;
	for ( int hop = 0; hop < 12 && comp >= 0 && goalComp >= 0; hop++ ) {
		if ( comp == goalComp ) {
			Bot_PlanLineWalk( mesh, from, goalFeet );
			return;
		}
		int chain = 0;
		const int ji = Bot_JumpRoute( from, comp, goalFeet, goalComp, Bot_JumpForce( self ), &chain );
		if ( ji < 0 ) {
			return;
		}
		const botJumpDef_t *n = &botJumps[ji];
		Bot_PlanLineWalk( mesh, from, n->runMesh );
		Bot_PlanLineJump( n, NULL );
		VectorCopy( n->land, from );
		comp = n->landComp;
	}
}

// g_coop_path.cpp: the plan's floor points for the guide line; -1 when the line is not the bot's
int G_CoopBotPlanPoints( const float ( **pts )[3], int *seq ) {
	if ( !bot_showPlan || !bot_showPlan->integer || !G_CoopBotOn() ) {
		return -1;
	}
	gentity_t *self = &g_entities[0];
	if ( level.time >= botPlanLine.next || level.time < botPlanLine.next - 1000 ) {
		botPlanLine.next = level.time + 250;
		Bot_PlanLineBuild( self );
	}
	*pts = (const float ( * )[3])botPlanLine.pts;
	*seq = botPlanLine.seq;
	return botPlanLine.num;
}

// ---------------------------------------------------------------- the jump itself (bot_jumps)
// From the approach on it owns the bot's input (Bot_Think steps aside: no fight, pit guard, strafe or replan), once a
// server frame (50 ms), as the jump list's labels were made: run up at the jump's yaw and stick, press at the takeoff,
// hold holdMs counted from the press, never press again, turn to the aim point from turnMs, then judge the landing.
// what the simulator said, for the jump's log line
static const char *Bot_JumpSimText( void ) {
	const coopJumpResult_t *r = &botJump.simRes;
	if ( botJump.simState == BOTSIM_FOUND ) {
		return va( "sim found plan %d after %d runs %d ms: press(%.0f %.0f %.0f) speed %.0f apex %.0f land(%.0f %.0f %.0f) air %d ms "
			"held %d wait %d movers %d", botJump.simPlan, botJump.simRuns, botJump.simMs, r->pressPos[0], r->pressPos[1], r->pressPos[2],
			r->pressSpeed, r->apexZ, r->land[0], r->land[1], r->land[2], r->landMs - r->pressMs, r->heldMs, botJump.simDelay,
			botJump.simMovers );
	}
	return va( "sim %s runs %d ms %d", botJump.simState == BOTSIM_OFF ? "off" : botJump.simState == BOTSIM_SEARCH ? "searching"
		: "not run", botJump.simRuns, botJump.simMs );
}

static void Bot_JumpEnd( gentity_t *self, qboolean ok, const char *result, qboolean counted ) {
	botJumpDef_t *j = &botJumps[botJump.idx];
	vec3_t feet;
	Bot_JumpFeet( self, feet );
	const qboolean pressed = (qboolean)( botJump.phase == BOTJ_AIR );
	gi.Printf( "COOP: bot jump %d L%d: planned to(%.0f %.0f %.0f) land(%.0f %.0f %.0f) apex %.0f | actual press(%.0f %.0f %.0f) "
		"speed %.0f apex %.0f land(%.0f %.0f %.0f) result %s msec %d | line %d yaw %.1f speed %.0f hold %d turn %d force %d "
		"pieces %d->%d phase %s src %s%s | %s\n", botJump.idx, j->L, j->to[0], j->to[1], j->to[2], j->land[0], j->land[1], j->land[2], j->apexZ,
		pressed ? botJump.pressPos[0] : 0, pressed ? botJump.pressPos[1] : 0, pressed ? botJump.pressPos[2] : 0,
		pressed ? botJump.pressSpeed : 0, pressed ? botJump.apex : 0, feet[0], feet[1], feet[2], result,
		pressed ? level.time - botJump.pressTime : level.time - botJump.since, j->line, j->yaw, j->speed, j->holdMs, j->turnMs,
		Bot_ForceLevel( self ), j->fromPiece, j->toPiece, botJumpPhaseNames[botJump.phase], j->math ? "math" : j->model ? "model" : "list",
		counted ? "" : " (not counted)", Bot_JumpSimText() );
	if ( counted ) {
		if ( ok ) {
			j->oks++;
		} else if ( ++j->fails >= BOT_JUMP_FAILS && !j->disabled ) {
			j->disabled = qtrue;
			gi.Printf( "COOP: bot jump %d disabled (%d failures)\n", botJump.idx, j->fails );
		}
	}
	Bot_JumpClear();
	bot.stallSince = bot.progressTime = level.time;
	bot.stallStep = 0;
	VectorCopy( self->currentOrigin, bot.progressFrom );
	bot.faceMoveUntil = 0;
	Q_strncpyz( bot.how, "mesh", sizeof( bot.how ) );
	if ( counted && self->health > 0 && bot.goalStatus == BOT_GOAL_MOVING ) {
		Bot_Plan( self );			// on from where it came down
	}
}

static void Bot_JumpStep( gentity_t *self, qboolean onGround, vec3_t angles, int *forward, int *right, int *up ) {
	botJumpDef_t *j = &botJumps[botJump.idx];
	const playerState_t *ps = &self->client->ps;
	vec3_t feet;
	Bot_JumpFeet( self, feet );
	const float hspeed = (float)sqrt( ps->velocity[0] * ps->velocity[0] + ps->velocity[1] * ps->velocity[1] );
	const int f = Bot_JumpStick( j->speed );
	const qboolean standing = (qboolean)( j->speed < 10 );
	vec3_t spot;
	Bot_JumpRunSpot( j, spot );							// a standing jump stands at its takeoff
	const vec3_t fwd = { (float)cos( DEG2RAD( j->yaw ) ), (float)sin( DEG2RAD( j->yaw ) ), 0 };
	bot.faceMoveUntil = level.time + 1000;				// no enemy turns the view
	bot.jumpUntil = bot.crouchUntil = bot.strafeUntil = bot.autoUseUntil = 0;
	bot.stallSince = bot.progressTime = level.time;
	VectorCopy( self->currentOrigin, bot.progressFrom );
	Q_strncpyz( bot.how, "jump", sizeof( bot.how ) );
	angles[PITCH] = angles[ROLL] = 0;
	*forward = *right = *up = 0;
	const float d = (float)sqrt( DistanceHorizontalSquared( feet, spot ) );
	switch ( botJump.phase ) {
	case BOTJ_APPROACH: {
		if ( level.time - botJump.since > 8000 ) {
			Bot_JumpEnd( self, qfalse, "fail(approach timed out)", qtrue );
			return;
		}
		if ( d <= 10 ) {
			botJump.phase = BOTJ_SETTLE;
			botJump.since = level.time;
			angles[YAW] = j->yaw;
			return;
		}
		angles[YAW] = RAD2DEG( (float)atan2( spot[1] - feet[1], spot[0] - feet[0] ) );
		*forward = CoopMove_ApproachSpeed( d, 8 );
		return;
	}
	case BOTJ_SETTLE:
		angles[YAW] = j->yaw;
		if ( d > 20 ) {
			botJump.phase = BOTJ_APPROACH;			// slid off the spot
			botJump.since = level.time;
		} else if ( hspeed < 15 && onGround && level.time - botJump.since >= 150 ) {
			if ( botJump.simState == BOTSIM_FOUND && botJump.simMovers && level.time > botJump.goTime + 50 ) {
				botJump.simState = BOTSIM_NONE;			// its window went by (back from a retry): look again
			}
			if ( botJump.simState != BOTSIM_FOUND && botJump.simState != BOTSIM_OFF ) {
				if ( !bot_jumpSim->integer ) {
					botJump.simState = BOTSIM_OFF;
				} else if ( level.time < botJump.goTime ) {
					return;								// a mover's next leg
				} else {
					if ( botJump.simState == BOTSIM_NONE && !botJump.simTries++ ) {
						botJump.simMs = 0;
					}
					const int t = gi.Milliseconds();
					const int r = Bot_JumpSimSearch( self, j );
					botJump.simMs += gi.Milliseconds() - t;
					if ( r == 0 ) {
						return;
					}
					if ( r == BOT_SIM_WAITLEG && botJump.simTries < 4 ) {
						Bot_Event( "jump %d: it lands on a mover after its leg ends: waiting %d ms for the next", botJump.idx,
							botJump.goTime - level.time );
						return;
					}
					if ( r < 0 ) {
						char why[96];
						Com_sprintf( why, sizeof( why ), "fail(sim: none of %d plans lands)", botJump.simRuns );
						j->fails = j->fails > BOT_JUMP_FAILS - 1 ? j->fails : BOT_JUMP_FAILS - 1;	// no use trying again
						Bot_JumpEnd( self, qfalse, why, qtrue );
						return;
					}
					Bot_Event( "jump %d: simulated plan %d after %d runs (%d ms): L%d speed %.0f yaw %.1f hold %d turn %d, down at "
						"%.0f %.0f %.0f, wait %d ms, %d movers", botJump.idx, botJump.simPlan, botJump.simRuns, botJump.simMs, j->L,
						j->speed, j->yaw, j->holdMs, j->turnMs, botJump.simRes.land[0], botJump.simRes.land[1],
						botJump.simRes.land[2], botJump.simDelay, botJump.simMovers );
					vec3_t nspot;
					Bot_JumpRunSpot( j, nspot );
					if ( DistanceHorizontalSquared( feet, nspot ) > 12 * 12 ) {
						botJump.phase = BOTJ_APPROACH;	// another run-up start
						botJump.since = level.time;
						if ( botJump.simMovers ) {
							botJump.simState = BOTSIM_NONE;	// timed from there
						}
						return;
					}
				}
			}
			if ( botJump.simState == BOTSIM_FOUND && level.time < botJump.goTime ) {
				return;									// its window
			}
			botJump.phase = BOTJ_RUNUP;
			botJump.since = level.time;
			if ( bot_jumpSetForce->integer && !botJump.forceSet ) {
				playerState_t *wps = &self->client->ps;
				botJump.forceSet = qtrue;
				botJump.savedLevel = wps->forcePowerLevel[FP_LEVITATION];
				botJump.savedKnown = wps->forcePowersKnown;
				wps->forcePowerLevel[FP_LEVITATION] = j->L;
				if ( j->L > 0 ) {
					wps->forcePowersKnown |= 1 << FP_LEVITATION;
				} else {
					wps->forcePowersKnown &= ~( 1 << FP_LEVITATION );
				}
			}
		} else if ( level.time - botJump.since > 3000 ) {
			Bot_JumpEnd( self, qfalse, "fail(could not stand still at the run-up start)", qtrue );
		}
		return;
	case BOTJ_RUNUP: {
		angles[YAW] = j->yaw;
		const float along = ( j->to[0] - feet[0] ) * fwd[0] + ( j->to[1] - feet[1] ) * fwd[1];
		// the run-up's own length limits the speed at the takeoff (the list's speed is the stick's); a run-up start on
		// the takeoff is a standing start with that stick: no speed to check
		const float runLen = (float)sqrt( DistanceHorizontalSquared( spot, j->to ) );
		float expect = runLen < 8 ? 0 : Bot_JumpSpeedAfter( runLen ) < j->speed ? Bot_JumpSpeedAfter( runLen ) : j->speed;
		if ( botJump.simState == BOTSIM_FOUND ) {
			expect = botJump.simRes.pressSpeed;		// the simulator ran this run-up on this floor (water, slopes)
		}
		if ( onGround && along <= ( standing || runLen < 8 ? 12 : 8 ) ) {
			if ( hspeed < expect * 0.85f - 15 ) {
				if ( !botJump.retries ) {
					botJump.retries++;
					botJump.phase = BOTJ_APPROACH;
					botJump.since = level.time;
					Bot_Event( "jump %d: run-up too slow at the takeoff (%.0f of %.0f): back to its start", botJump.idx, hspeed, expect );
					return;
				}
				char why[64];
				Com_sprintf( why, sizeof( why ), "fail(run-up too slow: %.0f of %.0f)", hspeed, expect );
				Bot_JumpEnd( self, qfalse, why, qtrue );
				return;
			}
			// the press: forwardmove >= 0, rightmove 0, upmove 127 (upmove was 0 the frame before)
			*forward = f;
			*up = 127;
			botJump.phase = BOTJ_AIR;
			botJump.since = botJump.pressTime = level.time;
			botJump.released = botJump.leftGround = botJump.pressSeen = qfalse;
			VectorCopy( feet, botJump.pressPos );			// the usercmd that carries the press puts the real one
			botJump.pressSpeed = hspeed;
			botJump.apex = feet[2];
			return;
		}
		if ( along < -16 ) {
			Bot_JumpEnd( self, qfalse, "fail(past the takeoff without a press)", qtrue );
			return;
		}
		if ( level.time - botJump.since > 5000 ) {
			Bot_JumpEnd( self, qfalse, "fail(run-up timed out)", qtrue );
			return;
		}
		*forward = f;
		return;
	}
	case BOTJ_AIR: {
		const int elapsed = level.time - botJump.pressTime;
		if ( !onGround ) {
			botJump.leftGround = qtrue;
		}
		if ( feet[2] > botJump.apex ) {
			botJump.apex = feet[2];
		}
		if ( onGround && botJump.leftGround ) {
			// on the piece it was for (a landing near the spot on another piece, a ledge above, sends the bot round
			// again); a list jump may come down just off the eroded mesh, a model jump must be on the target piece
			char how[64], why[80];
			const qboolean ok = Bot_JumpLandOk( j, feet, how, sizeof( how ) );
			Com_sprintf( why, sizeof( why ), "%s(%s)", ok ? "ok" : "fail", how );
			Bot_JumpEnd( self, ok, why, qtrue );
			return;
		}
		if ( onGround && elapsed >= 300 ) {
			Bot_JumpEnd( self, qfalse, "fail(never left the ground)", qtrue );
			return;
		}
		if ( elapsed > j->holdMs + 3000 ) {
			Bot_JumpEnd( self, qfalse, "fail(timed out in the air)", qtrue );
			return;
		}
		if ( !botJump.released && elapsed < j->holdMs ) {
			*up = 127;
		} else {
			botJump.released = qtrue;					// never pressed again in the air
		}
		*forward = f;
		angles[YAW] = j->yaw;
		if ( j->turnMs > 0 && elapsed >= j->turnMs ) {
			angles[YAW] = RAD2DEG( (float)atan2( j->aim[1] - feet[1], j->aim[0] - feet[0] ) );
		}
		return;
	}
	default:
		Bot_JumpClear();
		return;
	}
}

static void Bot_Think( void ) {
	gentity_t *self = &g_entities[0];
	gclient_t *client = self->client;
	vec3_t eye, angles;
	Bot_EyePos( self, eye );
	VectorCopy( client->ps.viewangles, angles );
	angles[ROLL] = 0;
	int forward = 0, right = 0, up = 0, buttons = 0;
	qboolean aimed = qfalse;

	if ( !in_camera ) {
		Bot_LearnWalk( self );
	} else {
		botWalk.from = -1;
	}
	if ( in_camera && botJump.phase >= BOTJ_APPROACH ) {
		Bot_JumpAbort( "a cutscene" );
	}
	if ( in_camera ) {
		// a cutscene: a press of use (off, then on) asks to skip it. Once the skip runs, no more presses: the game
		// takes the next press as "stop skipping".
		if ( bot_skipcin->integer && !g_skippingcin->integer && ( level.time / 400 ) % 2 ) {
			buttons |= BUTTON_USE;
		}
		bot.stallSince = bot.progressTime = level.time;
	} else if ( self->health <= 0 ) {
		if ( botJump.phase >= BOTJ_APPROACH ) {
			Bot_JumpEnd( self, qfalse, "fail(died)", qtrue );
		}
		Bot_JumpClear();
		Bot_SwitchDrop();
		if ( !bot.deadSeen ) {
			Bot_DeathSeen( self );
		}
		if ( botStraight.active ) {
			botStraight.active = qfalse;
			bot.goalStatus = BOT_GOAL_STUCK;
			Bot_Event( "straight failed (died at %.0f %.0f %.0f)", self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2] );
		}
		if ( bot_deadPress->integer && ( level.time / 400 ) % 2 ) {
			buttons |= BUTTON_ATTACK;		// respawn / continue
		}
		bot.stallSince = bot.progressTime = level.time;
		bot.replan = qtrue;
	} else {
		const qboolean revived = bot.deadSeen;
		bot.deadSeen = qfalse;
		Bot_ReplanIfMoved( self, revived );
		Bot_FallsExpired( self );
		// who to fight
		float enemyDist = 0;
		bot.enemy = bot_fight->integer ? Bot_PickEnemy( self, &enemyDist ) : ENTITYNUM_NONE;
		if ( bot.enemy != ENTITYNUM_NONE ) {
			bot.lastEnemyTime = level.time;
			if ( bot.hopAt >= 0 ) {
				bot.hopEnemy = qtrue;
			}
		}
		const qboolean onGround = (qboolean)( client->ps.groundEntityNum != ENTITYNUM_NONE );
		if ( onGround ) {
			VectorCopy( self->currentOrigin, bot.lastGround );
			bot.groundZ = self->currentOrigin[2] + playerMins[2];
		}
		if ( !botJumpsLoaded && bot_jumps->string[0] ) {
			coopNavMesh_t *mesh = G_CoopNavMesh( NULL );
			if ( mesh ) {
				Bot_JumpsLoad( self, mesh );	// map start (once the mesh is ready): the list and the bot's Force level
			}
		}
		if ( botModel.on && !botModel.done ) {
			coopNavMesh_t *mesh = G_CoopNavMesh( NULL );
			if ( mesh ) {
				Bot_ModelStep( self, mesh );	// the jump model asked at a few more edge spots
			}
			if ( bot.goalStatus == BOT_GOAL_NOPATH && botNumJumps > botModel.plannedWith && level.time >= bot.nextPlan
				&& botJump.phase == BOTJ_NONE ) {
				bot.goalStatus = BOT_GOAL_MOVING;	// new jumps since the plan found none: plan again
				VectorCopy( self->currentOrigin, bot.progressFrom );
				bot.progressTime = bot.stallSince = level.time;
				Bot_Plan( self );
			}
		}
		if ( botJump.phase >= BOTJ_APPROACH && !botStraight.active ) {
			Bot_JumpStep( self, onGround, angles, &forward, &right, &up );
			goto botCmd;					// the jump owns the input: no fight, strafe, pit guard or replan
		}
		if ( bot.enemy != bot.fightEnemy ) {
			bot.fightEnemy = bot.enemy;
			bot.fightSince = level.time;
		}
		const int gun = Bot_BestWeapon( client );
		const qboolean saber = (qboolean)( gun == WP_SABER || client->ps.weapon == WP_SABER );
		// Stand and fight for a while (walking spoils the aim), then press on while shooting: an enemy we
		// cannot kill from here must not hold the bot forever. With the saber we close in instead.
		// a link hop under way (at the takeoff, in the air, dropping) is not stopped for a fight
		const qboolean inHop = (qboolean)( bot.goalStatus == BOT_GOAL_MOVING && bot.hopAt >= 0 && bot.hopAt == bot.pathAt
			&& bot.hopPhase >= 1 );
		// an awake crusher (the AT-ST) whose reach we stand in: no standing to fight, it steps onto us
		const gentity_t *crusher = bot_crusherAway->integer ? G_CoopCrusherReaching( self->currentOrigin ) : NULL;
		const qboolean holdGround = (qboolean)( bot.enemy != ENTITYNUM_NONE && !saber && enemyDist < 900
			&& level.time - bot.fightSince < 7000 && !inHop && !crusher );
		if ( holdGround && bot.hopAt >= 0 ) {
			bot.hopStart += level.time - bot.hopStart > 0 ? 50 : 0;		// fighting stops the hop's clock (frames are 50 ms)
		}

		// moving
		vec3_t moveDir = { 0, 0, 0 };
		qboolean moving = qfalse;
		const qboolean straight = botStraight.active;
		if ( bot.goalStatus == BOT_GOAL_BLOCKED && level.time >= bot.nextPlan && !straight ) {
			Bot_Plan( self );			// has the door opened?
		}
		if ( bot.goalStatus == BOT_GOAL_NOPATH && botMesh.waitBuild && !straight && G_CoopNavMesh( NULL ) ) {
			bot.goalStatus = BOT_GOAL_MOVING;	// no route while the mesh was building: now it is here
			VectorCopy( self->currentOrigin, bot.progressFrom );
			bot.progressTime = bot.stallSince = level.time;
			bot.stallStep = 0;
			Bot_Event( "the navigation mesh is ready: planned again" );
			Bot_Plan( self );
		}
		if ( bot.goalStatus == BOT_GOAL_MOVING && !straight && bot.blockDoor != ENTITYNUM_NONE && bot.pathAt >= bot.pathLen
			&& DistanceHorizontalSquared( self->currentOrigin, bot.blockStop ) < 48 * 48 ) {
			bot.goalStatus = BOT_GOAL_BLOCKED;		// at the door that closes the way: wait, do not push
			bot.stallSince = bot.progressTime = level.time;
		}
		// the route's next waypoints (or the straight walk) come into an awake crusher's reach: another way, if any
		if ( bot_crusherAway->integer && bot.goalStatus == BOT_GOAL_MOVING && !straight && !inHop && !botRide.active
			&& ( level.time >= bot.nextCrusherCheck || bot.nextCrusherCheck - level.time > 3000 ) && level.time >= bot.nextPlan ) {
			bot.nextCrusherCheck = level.time + 1000;
			const gentity_t *ahead = NULL;
			vec3_t prevPos;
			VectorCopy( self->currentOrigin, prevPos );
			for ( int k = bot.pathAt; k < bot.pathLen && k < bot.pathAt + 2 && !ahead; k++ ) {
				vec3_t pos;
				navigator.GetNodePosition( bot.path[k], pos );
				ahead = G_CoopCrusherReaching( pos );
				if ( !ahead && ( k > bot.pathAt || !crusher ) ) {
					ahead = Bot_CrusherOnWay( prevPos, pos );		// the way there passes it (from in its reach: the turn below)
				}
				VectorCopy( pos, prevPos );
			}
			if ( !ahead && bot.pathAt >= bot.pathLen ) {
				// (the mesh's way: to its next corner)
				ahead = Bot_CrusherOnWay( self->currentOrigin, botMesh.at < botMesh.num ? botMesh.pts[botMesh.at] : bot.goal );
			}
			if ( ahead || ( crusher && bot.pathAt >= bot.pathLen ) ) {
				const gentity_t *c = ahead ? ahead : crusher;
				if ( c && ( c->s.number != bot.crusherTold || level.time - bot.crusherToldAt >= 5000 || level.time < bot.crusherToldAt ) ) {
					bot.crusherTold = c->s.number;
					bot.crusherToldAt = level.time;
					Bot_Event( "keeping away from %s %d at %.0f %.0f %.0f", c->NPC_type ? c->NPC_type : "crusher", c->s.number,
						c->currentOrigin[0], c->currentOrigin[1], c->currentOrigin[2] );
				}
				Bot_SwitchDrop();
				Bot_Plan( self );
				bot.nextCrusherCheck = level.time + 3000;	// no other way: on along this one for a while
			}
		}
		if ( straight ) {
			moving = Bot_StraightSteer( self, onGround, moveDir );
		} else if ( bot.goalStatus == BOT_GOAL_MOVING ) {
			const float flat = (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, bot.goal ) );
			const float dz = (float)fabs( self->currentOrigin[2] - bot.goal[2] );
			const qboolean riding = (qboolean)( botRide.active && !botRide.hop );
			const qboolean hopOn = (qboolean)( bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen
				&& Bot_PathLink( bot.hopAt ) );
			if ( flat <= bot.goalRadius && dz < 96 && !riding && hopOn && CoopMove_HopVerdict( 1, onGround, 0, 0 ) == COOP_HOP_WAIT ) {
				// the goal is by the hop's far waypoint and the bot is in the air (stepping off a lift's top): the hop
				// and the goal are done once it lands
				bot.stallSince = bot.progressTime = level.time;
				VectorCopy( self->currentOrigin, bot.progressFrom );
			} else if ( flat <= bot.goalRadius && dz < 96 && !riding ) {
				if ( hopOn ) {
					if ( botRide.hop ) {
						botRide.active = qfalse;
					}
					Bot_HopDone( bot.hopAt, COOP_HOP_CROSSED, NULL );
				}
				bot.goalStatus = BOT_GOAL_ARRIVED;
				bot.fallCount = 0;
				Bot_SwitchDrop();				// the goal is done: so is any press on the way
				Bot_Event( "arrived at %.0f %.0f %.0f after %d ms (%d hops)", bot.goal[0], bot.goal[1], bot.goal[2],
					level.time - bot.goalSetTime, bot.hops );
			} else if ( holdGround ) {
				bot.stallSince = bot.progressTime = level.time;		// fighting is not being stuck
				VectorCopy( self->currentOrigin, bot.progressFrom );
				if ( botSwitch.active ) {
					botSwitch.since += 50;							// nor does it count against a switch press
					botSwitch.giveUpAt += botSwitch.phase ? 50 : 0;
				}
			} else if ( Bot_SwitchCheck( self ) && Bot_SwitchStep( self, moveDir, &moving ) ) {
				// walking into a door's switch, or pressing it (Bot_SwitchStep steers)
			} else if ( bot.goalStatus != BOT_GOAL_MOVING ) {
				// the switch press ended and its plan stopped the walk (the door stays shut: blocked)
			} else {
				vec3_t steer;
				Bot_SteerPoint( self, steer );
				VectorSubtract( steer, self->currentOrigin, moveDir );
				moveDir[2] = 0;
				VectorNormalize( moveDir );
				moving = qtrue;
				Bot_PerformHop( self );
				if ( botRide.active && botRide.still ) {
					moving = qfalse;					// on the lift, or waiting for it
					bot.stallSince = bot.progressTime = level.time;
					VectorCopy( self->currentOrigin, bot.progressFrom );
				}
				if ( level.time >= bot.nextProbe ) {
					bot.nextProbe = level.time + 200;
					Bot_ProbeAhead( self, moveDir );
				}
				// the pit guard's look along the path: to the steer point and on past it (round a catwalk's bend)
				VectorCopy( moveDir, bot.steerDir );
				bot.pathPit = qfalse;
				if ( onGround && !Bot_Leaping() && !botRide.active ) {
					vec3_t way[2];
					VectorCopy( steer, way[0] );
					bot.pathPit = Bot_PitAlong( self, way, Bot_PointAfter( steer, way[1] ) ? 2 : 1 );
				}
				// progress: 40 units in the last second, else the unstick ladder climbs a rung
				if ( level.time - bot.progressTime > 1000 ) {
					if ( Distance( self->currentOrigin, bot.progressFrom ) >= 40 ) {
						bot.stallSince = level.time;
						bot.stallStep = 0;
					} else {
						const int stalled = level.time - bot.stallSince;
						bot.stallStep++;
						if ( stalled > 9000 ) {
							if ( bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen ) {
								Bot_HopDone( bot.hopAt, Bot_HopFailure( qfalse ), "stuck" );
							} else if ( bot.pathAt > 0 && bot.pathAt < bot.pathLen && !Bot_EnemyLately() ) {
								Bot_NoteLink( bot.path[bot.pathAt - 1], bot.path[bot.pathAt], 2 );
							}
							bot.goalStatus = BOT_GOAL_STUCK;
							moving = qfalse;
							const gentity_t *block = bot.blockNum != ENTITYNUM_NONE && bot.blockNum != ENTITYNUM_WORLD ? &g_entities[bot.blockNum] : NULL;
							char why[96] = "";
							if ( block && block->classname && !Q_stricmp( block->classname, "func_door" ) ) {
								Bot_ScanDoors( self );
								const gentity_t *master = block->teammaster && ( block->flags & FL_TEAMSLAVE ) ? block->teammaster : block;
								for ( int d = 0; d < botNumDoors; d++ ) {
									if ( botDoors[d].num == master->s.number ) {
										Com_sprintf( why, sizeof( why ), " (door %d: %s)", master->s.number, CoopDoor_Words( botDoors[d].verdict ) );
									}
								}
							}
							Bot_Event( "stuck at %.0f %.0f %.0f on the way to %.0f %.0f %.0f (%s, %.0f left, in the way: %s %s%s)",
								self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2],
								bot.goal[0], bot.goal[1], bot.goal[2], bot.how, flat,
								bot.blockNum == ENTITYNUM_WORLD ? CoopMove_ProbeWords( bot.probeKind ) : block && block->classname ? block->classname : "nothing seen",
								block && block->targetname ? block->targetname : "", why );
						} else if ( bot.blockNum == ENTITYNUM_WORLD && bot.probeKind == COOP_PROBE_LEDGE ) {
							bot.jumpUntil = level.time + 250;					// a ledge at the knee: jump onto it
						} else if ( bot.blockNum == ENTITYNUM_WORLD && bot.probeKind == COOP_PROBE_LOW_CEILING ) {
							bot.crouchUntil = level.time + 1000;				// a low ceiling: crouch under it
						} else if ( bot.blockNum == ENTITYNUM_WORLD && bot.probeKind == COOP_PROBE_GAP ) {
							if ( level.time >= bot.nextPlan ) {					// no floor ahead: another way, not on into the hole
								if ( bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen ) {
									Bot_HopDone( bot.hopAt, Bot_HopFailure( qfalse ), "a gap ahead" );
								} else if ( bot.pathAt > 0 && bot.pathAt < bot.pathLen && !Bot_EnemyLately() ) {
									Bot_NoteLink( bot.path[bot.pathAt - 1], bot.path[bot.pathAt], 1 );
								}
								Bot_Plan( self );
								if ( bot.goalStatus != BOT_GOAL_MOVING ) {
									moving = qfalse;
								}
							}
						} else if ( bot.stallStep % 4 == 1 ) {
							bot.strafeDir = ( bot.stallStep & 4 ) ? -1 : 1;		// slide along what holds us
							bot.strafeUntil = level.time + 600;
						} else if ( bot.stallStep % 4 == 2 ) {
							bot.faceMoveUntil = level.time + 500;				// a door or a switch in the way
							bot.autoUseUntil = level.time + 200;
						} else if ( bot.stallStep % 4 == 3 ) {
							bot.jumpUntil = level.time + 250;					// something low
						} else if ( level.time >= bot.nextPlan ) {
							if ( bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen ) {
								Bot_HopDone( bot.hopAt, Bot_HopFailure( qfalse ), "stalled" );	// the extra link counts its own failures
							} else if ( bot.pathAt > 0 && bot.pathAt < bot.pathLen && !Bot_EnemyLately() ) {
								Bot_NoteLink( bot.path[bot.pathAt - 1], bot.path[bot.pathAt], 1 );	// a full ladder did not get us across
							}
							Bot_Plan( self );									// we were pushed off the route
							if ( bot.goalStatus != BOT_GOAL_MOVING ) {
								moving = qfalse;
							}
						}
					}
					bot.progressTime = level.time;
					VectorCopy( self->currentOrigin, bot.progressFrom );
				}
			}
		}

		// walking in an awake crusher's reach towards it, to a goal out of its reach: turn away first (a route round it
		// follows); at most 3 s, then on along the route for 6 s (no way round)
		qboolean yielding = qfalse;
		if ( crusher && moving && !inHop && !botRide.active && !straight && bot.goalStatus == BOT_GOAL_MOVING && !G_CoopNearCrusher( bot.goal ) ) {
			vec3_t toward;
			VectorSubtract( crusher->currentOrigin, self->currentOrigin, toward );
			toward[2] = 0;
			VectorNormalize( toward );
			if ( DotProduct( moveDir, toward ) > 0.3f && level.time >= bot.yieldOffUntil ) {
				if ( !bot.yieldFrom || level.time < bot.yieldFrom ) {
					bot.yieldFrom = level.time;
				}
				if ( level.time - bot.yieldFrom > 3000 ) {
					bot.yieldFrom = 0;
					bot.yieldOffUntil = level.time + 6000;
				} else {
					yielding = qtrue;
					moving = qfalse;		// the step-out below picks the way
					bot.nextCrusherCheck = 0;
				}
			} else if ( DotProduct( moveDir, toward ) <= 0.3f ) {
				bot.yieldFrom = 0;
			}
		}
		// standing (arrived, waiting, stuck) in an awake crusher's reach: step out of it, away from it or to a side. Not
		// from a goal we arrived at in its reach: the supervisor would see us pushed off it and send us back
		if ( crusher && !moving && !inHop && !botRide.active && !straight
			&& !( bot.goalStatus == BOT_GOAL_ARRIVED && G_CoopNearCrusher( bot.goal ) ) ) {
			vec3_t away;
			VectorSubtract( self->currentOrigin, crusher->currentOrigin, away );
			away[2] = 0;
			if ( VectorNormalize( away ) < 1.0f ) {
				VectorSet( away, 1, 0, 0 );
			}
			const vec3_t tries[3] = { { away[0], away[1], 0 }, { -away[1], away[0], 0 }, { away[1], -away[0], 0 } };
			for ( int t = 0; t < 3 && !moving; t++ ) {
				vec3_t to;
				VectorMA( self->currentOrigin, 96.0f, tries[t], to );
				if ( Bot_ClearWalk( self, self->currentOrigin, to ) ) {
					VectorCopy( tries[t], moveDir );
					VectorCopy( moveDir, bot.steerDir );
					moving = qtrue;
				}
			}
			if ( moving && ( crusher->s.number != bot.crusherTold || level.time - bot.crusherToldAt >= 5000 || level.time < bot.crusherToldAt ) ) {
				bot.crusherTold = crusher->s.number;
				bot.crusherToldAt = level.time;
				Bot_Event( "%s %s %d", yielding ? "turning away from" : "stepping out of the reach of",
					crusher->NPC_type ? crusher->NPC_type : "crusher", crusher->s.number );
			}
			if ( yielding && !moving ) {
				moving = qtrue;			// no clear way out: on along the route
				vec3_t steer;
				Bot_SteerPoint( self, steer );
				VectorSubtract( steer, self->currentOrigin, moveDir );
				moveDir[2] = 0;
				VectorNormalize( moveDir );
			}
		}

		// looking: a straight run's point, else an enemy, else the look point, else where we walk
		if ( botStraight.active ) {
			Bot_AnglesTo( eye, botStraight.target, angles );
			aimed = qtrue;
		} else if ( bot.enemy != ENTITYNUM_NONE && level.time >= bot.faceMoveUntil ) {
			gentity_t *enemy = &g_entities[bot.enemy];
			vec3_t chest;
			qboolean onTarget;
			if ( bot_aim->integer ) {
				// The shot leaves the gun, below and beside the eye, along the view: aim from the muzzle so the
				// shot's own line goes through the chest, and fire only when that line meets the enemy.
				vec3_t fwd, right, up, muzzle, end;
				trace_t tr;
				Bot_AimPoint( self, enemy, chest );
				AngleVectors( client->ps.viewangles, fwd, right, up );
				CalcMuzzlePoint( self, fwd, right, up, muzzle, 0 );
				Bot_AnglesTo( muzzle, chest, angles );
				VectorMA( muzzle, enemyDist + 64, fwd, end );
				const vec3_t box = { -3, -3, -3 }, boxMax = { 3, 3, 3 };
				gi.trace( &tr, muzzle, box, boxMax, end, self->s.number, MASK_SHOT, G2_NOCOLLIDE, 0 );
				onTarget = (qboolean)( tr.entityNum == bot.enemy || ( saber && enemyDist < 90 ) );
			} else {
				VectorCopy( enemy->currentOrigin, chest );
				chest[2] += 12;
				Bot_AnglesTo( eye, chest, angles );
				const float yawOff = (float)fabs( AngleNormalize180( angles[YAW] - client->ps.viewangles[YAW] ) );
				const float pitchOff = (float)fabs( AngleNormalize180( angles[PITCH] - client->ps.viewangles[PITCH] ) );
				onTarget = (qboolean)( yawOff < 5 && pitchOff < 5 );
			}
			if ( onTarget && ( !saber || enemyDist < 90 ) ) {
				// only when the shot would land on it, not on the partner or an ally standing between
				vec3_t fwd, end;
				trace_t tr;
				AngleVectors( client->ps.viewangles, fwd, NULL, NULL );
				VectorMA( eye, enemyDist + 64, fwd, end );
				gi.trace( &tr, eye, NULL, NULL, end, self->s.number, MASK_SHOT, G2_NOCOLLIDE, 0 );
				if ( tr.entityNum == bot.enemy || tr.fraction >= 1.0f || !g_entities[tr.entityNum].client ) {
					buttons |= BUTTON_ATTACK;
					bot.shots++;
				}
			}
			aimed = qtrue;
			if ( holdGround ) {
				// do not stand still to be shot: sidestep, changing side every second, never off a ledge
				const int side = ( ( level.time / 1000 + self->s.number ) & 1 ) ? 1 : -1;
				vec3_t rightDir, to;
				AngleVectors( angles, NULL, rightDir, NULL );
				rightDir[2] = 0;
				VectorNormalize( rightDir );
				VectorMA( self->currentOrigin, side * 56.0f, rightDir, to );
				if ( Bot_ClearWalk( self, self->currentOrigin, to ) ) {
					right = side * 100;
				}
			} else if ( saber && !moving && enemyDist > 60 ) {
				vec3_t to;
				VectorSubtract( enemy->currentOrigin, self->currentOrigin, to );
				to[2] = 0;
				VectorNormalize( to );
				VectorCopy( to, moveDir );
				moving = qtrue;
			}
		} else if ( bot.lookSet && level.time >= bot.faceMoveUntil ) {
			Bot_AnglesTo( eye, bot.look, angles );
			aimed = qtrue;
		} else if ( botSwitch.active && botSwitch.phase == 1 ) {
			vec3_t at;
			Bot_SwitchLook( eye, at );
			Bot_AnglesTo( eye, at, angles );		// at the switch while pressing it
			aimed = qtrue;
		} else if ( botRide.active && botRide.press >= 0 && botRide.pressState.since && !moving
			&& g_entities[botRide.control[botRide.press].num].inuse ) {
			// in a lift's control: a FACING one wants the view its way (level), else face its middle
			const botRideControl_t *c = &botRide.control[botRide.press];
			const gentity_t *t = &g_entities[c->num];
			vec3_t at;
			if ( c->facing ) {
				VectorMA( eye, 64, c->dir, at );
			} else {
				VectorAdd( t->absmin, t->absmax, at );
				VectorScale( at, 0.5f, at );
				at[2] = eye[2];
			}
			Bot_AnglesTo( eye, at, angles );
			aimed = qtrue;
		}
		if ( moving ) {
			vec3_t moveAngles;
			vectoangles( moveDir, moveAngles );
			if ( !aimed ) {
				angles[YAW] = moveAngles[YAW];
				angles[PITCH] = 0;
			}
			// the move in the view's frame
			const float rel = DEG2RAD( AngleNormalize180( moveAngles[YAW] - angles[YAW] ) );
			// a lift's top, and the last stretch to a goal: slowly, so the bot stops where the route asks
			float speed = 127.0f;
			if ( botRide.active && botRide.speed > 0 ) {
				speed = (float)botRide.speed;
			} else if ( botStraight.active && botStraight.speed > 0 ) {
				speed = (float)botStraight.speed;
			} else if ( botSwitch.active && botSwitch.phase == 0 && !botStraight.active ) {
				speed = (float)CoopMove_ApproachSpeed( (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, botSwitch.spot ) ),
					BOT_SWITCH_AT_SPOT );		// to stop at the switch's spot
			} else if ( bot.goalStatus == BOT_GOAL_MOVING && bot.pathAt >= bot.pathLen && bot.blockDoor == ENTITYNUM_NONE && !botRide.active
				&& bot.enemy == ENTITYNUM_NONE && !botStraight.active ) {
				speed = (float)CoopMove_ApproachSpeed( (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, bot.goal ) ), bot.goalRadius );
			}
			forward = (int)( speed * cos( rel ) );
			right = (int)( -speed * sin( rel ) );
			if ( level.time < bot.strafeUntil ) {
				vec3_t sideDir, to;
				VectorSet( sideDir, moveDir[1] * bot.strafeDir, -moveDir[0] * bot.strafeDir, 0 );
				VectorMA( self->currentOrigin, 56.0f, sideDir, to );
				if ( !Bot_ClearWalk( self, self->currentOrigin, to ) ) {
					bot.strafeUntil = 0;		// no floor (or a wall) on that side: no slide
				}
			}
			if ( level.time < bot.strafeUntil ) {
				// around an obstacle: sideways to the walk, still a little forward
				const float side = rel - bot.strafeDir * ( M_PI / 2 );
				forward = (int)( 127 * cos( side ) * 0.8f + forward * 0.3f );
				right = (int)( -127 * sin( side ) * 0.8f + right * 0.3f );
				if ( forward > 127 ) forward = 127;
				if ( forward < -127 ) forward = -127;
				if ( right > 127 ) right = 127;
				if ( right < -127 ) right = -127;
			}
		}
		// the pit guard: last, on the move as it goes out (a walk, a strafe, the fight's sidestep, the saber's chase)
		// (not on a straight run: it is asked to go off the ledge)
		const qboolean guarded = (qboolean)( bot_pitGuard->integer && !Bot_Leaping() && !botRide.active && !botStraight.active );
		vec3_t wish = { 0, 0, 0 };
		if ( forward || right ) {
			Bot_WishDir( angles[YAW], forward, right, wish );
		}
		if ( guarded && onGround && ( forward || right ) ) {
			const qboolean along = (qboolean)( moving && DotProduct( wish, bot.steerDir ) > 0.9f );
			if ( along ? bot.pathPit : Bot_PitStraight( self, wish ) ) {
				forward = right = 0;
				if ( along ) {
					Bot_PitHeld( self );
				}
			} else {
				bot.pitSince = 0;
			}
		} else if ( guarded && !onGround ) {
			// in the air: where it comes down. Into a pit: pull back against the flight; else no pressing on into one.
			vec3_t vel;
			VectorCopy( client->ps.velocity, vel );
			if ( Bot_LandsInPit( self, vel, bot.groundZ ) ) {
				const float back = (float)atan2( -vel[1], -vel[0] ) - DEG2RAD( angles[YAW] );
				forward = (int)( 127 * cos( back ) );
				right = (int)( -127 * sin( back ) );
			} else if ( forward || right ) {
				VectorMA( vel, 80, wish, vel );
				if ( Bot_LandsInPit( self, vel, bot.groundZ ) ) {
					forward = right = 0;
				}
			}
		}
		if ( level.time < bot.jumpUntil && guarded && onGround ) {
			// a jump the bot did not plan (a ledge, the stall ladder, the supervisor's tap): not one that lands in a pit
			vec3_t vel;
			VectorCopy( client->ps.velocity, vel );
			vel[2] = 0;
			VectorMA( vel, 100, wish, vel );
			vel[2] = JUMP_VELOCITY;
			if ( Bot_LandsInPit( self, vel, bot.groundZ ) ) {
				bot.jumpUntil = 0;
				if ( level.time - bot.pitJumpToldAt > 5000 ) {
					bot.pitJumpToldAt = level.time;
					Bot_Event( "not jumping at %.0f %.0f %.0f: it lands in a pit", self->currentOrigin[0], self->currentOrigin[1],
						self->currentOrigin[2] );
				}
			}
		}
		if ( level.time < bot.jumpUntil ) {
			up = 127;
		} else if ( level.time < bot.crouchUntil ) {
			up = -127;
		}
		for ( int i = 0; i < 4; i++ ) {
			if ( level.time < bot.tapUntil[i] ) {
				buttons |= bot.tapButtons[i];
			}
		}
		if ( level.time < bot.autoUseUntil && Bot_MayAutoUse( self, angles ) ) {
			buttons |= BUTTON_USE;
		}
		if ( !bot.weaponForced ) {
			bot.weapon = gun;
		}
	}

botCmd:
	VectorCopy( angles, bot.cmdAngles );
	bot.cmdForward = forward;
	bot.cmdRight = right;
	bot.cmdUp = up;
	bot.cmdButtons = buttons;
	bot.cmdValid = qtrue;
}

// game export, called by the client while it builds this frame's usercmd. viewangles are the client's
// (relative to delta_angles). qtrue: the bot filled the command.
qboolean G_Coop_BotUserCmd( usercmd_t *cmd, float *viewangles ) {
	if ( !Bot_On() || !bot.cmdValid ) {
		return qfalse;
	}
	const playerState_t *ps = &g_entities[0].client->ps;
	if ( botJump.phase == BOTJ_AIR ) {
		// the press as it goes out (the server frame that asked for it may be a few units before), and the apex per usercmd
		const float z = ps->origin[2] + playerMins[2];
		if ( !botJump.pressSeen && bot.cmdUp > 0 ) {
			botJump.pressSeen = qtrue;
			VectorCopy( ps->origin, botJump.pressPos );
			botJump.pressPos[2] = z;
			botJump.pressSpeed = (float)sqrt( ps->velocity[0] * ps->velocity[0] + ps->velocity[1] * ps->velocity[1] );
		}
		if ( z > botJump.apex ) {
			botJump.apex = z;
		}
	}
	// the view turns smoothly (eased over each 8 ms usercmd, not in 50 ms steps), the stick turned with it so the
	// bot walks the planned way at full speed; exact for a jump's run-up and flight and while shooting
	static float smooth[2];
	static int smoothTime = -100000;
	float want[2] = { bot.cmdAngles[PITCH], bot.cmdAngles[YAW] };
	int forward = bot.cmdForward, right = bot.cmdRight;
	const int dt = cmd->serverTime - smoothTime;
	const qboolean exact = (qboolean)( !bot_smoothTurn->integer || botJump.phase >= BOTJ_RUNUP || ( bot.cmdButtons & BUTTON_ATTACK )
		|| dt <= 0 || dt > 250 || ps->pm_type != PM_NORMAL );
	smoothTime = cmd->serverTime;
	if ( exact ) {
		smooth[0] = want[0];
		smooth[1] = want[1];
	} else {
		const float k = 1.0f - (float)exp( -dt / 70.0f ), maxStep = 720.0f * dt / 1000.0f;
		for ( int i = 0; i < 2; i++ ) {
			float step = AngleNormalize180( want[i] - smooth[i] ) * k;
			step = step > maxStep ? maxStep : step < -maxStep ? -maxStep : step;
			smooth[i] = AngleNormalize180( smooth[i] + step );
		}
		if ( forward || right ) {
			// the same move in the turned view: the direction kept, the larger stick at the move's full size
			const float mag = (float)sqrt( (float)( forward * forward + right * right ) );
			const float rel = (float)atan2( (float)-right, (float)forward ) + DEG2RAD( AngleNormalize180( want[1] - smooth[1] ) );
			const float c = (float)cos( rel ), sn = (float)sin( rel );
			const float big = fabs( c ) > fabs( sn ) ? (float)fabs( c ) : (float)fabs( sn );
			const float m = ( mag > 127 ? 127 : mag ) / ( big > 0.01f ? big : 1 );
			forward = (int)floor( m * c + 0.5f );
			right = (int)floor( -m * sn + 0.5f );
			forward = forward > 127 ? 127 : forward < -127 ? -127 : forward;
			right = right > 127 ? 127 : right < -127 ? -127 : right;
		}
	}
	const float sent[3] = { smooth[0], smooth[1], bot.cmdAngles[ROLL] };
	for ( int i = 0; i < 3; i++ ) {
		viewangles[i] = AngleNormalize180( sent[i] - SHORT2ANGLE( ps->delta_angles[i] ) );
	}
	cmd->forwardmove = (signed char)forward;
	cmd->rightmove = (signed char)right;
	cmd->upmove = (signed char)bot.cmdUp;
	cmd->buttons = bot.cmdButtons;
	if ( bot.weapon > 0 ) {
		cmd->weapon = (byte)bot.weapon;
	}
	return qtrue;
}

// ---------------------------------------------------------------- state and command files

static void Bot_JsonString( FILE *f, const char *s ) {
	fputc( '"', f );
	for ( ; s && *s; s++ ) {
		if ( *s == '"' || *s == '\\' ) {
			fputc( '\\', f );
			fputc( *s, f );
		} else if ( (unsigned char)*s >= 32 ) {
			fputc( *s, f );
		}
	}
	fputc( '"', f );
}

static unsigned Bot_Mix( unsigned h, int v ) {
	h ^= (unsigned)v + 0x9e3779b9u + ( h << 6 ) + ( h >> 2 );
	return h;
}

static void Bot_WriteState( void ) {
	gentity_t *self = &g_entities[0];
	gclient_t *client = self->client;
	char tmp[MAX_OSPATH];
	Com_sprintf( tmp, sizeof( tmp ), "%s.tmp", bot_stateFile->string );
	FILE *f = fopen( tmp, "wb" );
	if ( !f ) {
		return;
	}
	fprintf( f, "{\"seq\":%d,\"time\":%d,\"map\":", ++bot.seq, level.time );
	Bot_JsonString( f, level.mapname );
	fprintf( f, ",\"mode\":%d,\"partnerInWorld\":%d,\"inCamera\":%d", g_coopMode, G_CoopPartnerInWorld() ? 1 : 0, in_camera ? 1 : 0 );
	fprintf( f, ",\"origin\":[%.0f,%.0f,%.0f],\"angles\":[%.0f,%.0f],\"health\":%d,\"armor\":%d,\"weapon\":%d,\"waypoint\":%d,\"noclip\":%d",
		self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2],
		client->ps.viewangles[PITCH], client->ps.viewangles[YAW],
		self->health, client->ps.stats[STAT_ARMOR], client->ps.weapon, self->waypoint, client->noclip ? 1 : 0 );
	fprintf( f, ",\"weapons\":%d,\"ammo\":[", client->ps.stats[STAT_WEAPONS] );		// what we carry (coop_testLoadout checks)
	for ( int i = 0; i < AMMO_MAX; i++ ) {
		fprintf( f, "%s%d", i ? "," : "", client->ps.ammo[i] );
	}
	fprintf( f, "],\"force\":[" );
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		fprintf( f, "%s%d", i ? "," : "", client->ps.forcePowerLevel[i] );
	}
	// forcePower: the points left (a power that fired spends some); forceActive: FP_* bits of the powers running now
	fprintf( f, "],\"forcePower\":%d,\"forceActive\":%d", client->ps.forcePower, client->ps.forcePowersActive );
	fprintf( f, ",\"saberStyle\":%d", client->ps.saberAnimLevel );
	fprintf( f, ",\"goal\":{\"status\":\"%s\",\"point\":[%.0f,%.0f,%.0f],\"dist\":%.0f,\"how\":\"%s\",\"hops\":%d,\"age\":%d,\"falls\":%d,\"fellAgo\":%d}",
		botGoalNames[bot.goalStatus], bot.goal[0], bot.goal[1], bot.goal[2],
		bot.goalStatus ? Distance( self->currentOrigin, bot.goal ) : 0.0f, bot.how, bot.hops,
		bot.goalStatus ? level.time - bot.goalSetTime : 0, Bot_GoalFalls(), Bot_GoalFalls() ? level.time - bot.fallTime : -1 );
	fprintf( f, ",\"blockedBy\":" );
	if ( bot.blockNum == ENTITYNUM_WORLD ) {
		fprintf( f, "{\"num\":%d,\"classname\":\"worldspawn\",\"targetname\":\"\",\"kind\":\"%s\"}", ENTITYNUM_WORLD, bot.blockKind ? bot.blockKind : "wall" );
	} else if ( bot.blockNum != ENTITYNUM_NONE && g_entities[bot.blockNum].inuse ) {
		fprintf( f, "{\"num\":%d,\"classname\":", bot.blockNum );
		Bot_JsonString( f, g_entities[bot.blockNum].classname );
		fprintf( f, ",\"targetname\":" );
		Bot_JsonString( f, g_entities[bot.blockNum].targetname );
		fprintf( f, ",\"kind\":" );
		Bot_JsonString( f, bot.blockKind ? bot.blockKind : "other" );
		fprintf( f, "}" );
	} else {
		fprintf( f, "null" );
	}
	fprintf( f, ",\"blockDoor\":" );
	if ( bot.blockDoor != ENTITYNUM_NONE ) {
		fprintf( f, "{\"num\":%d,\"verdict\":%d,\"words\":", bot.blockDoor, bot.blockDoorVerdict );
		Bot_JsonString( f, CoopDoor_Words( (coopDoorVerdict_t)bot.blockDoorVerdict ) );
		fprintf( f, ",\"targetname\":" );
		Bot_JsonString( f, g_entities[bot.blockDoor].targetname );
		fprintf( f, "}" );
	} else {
		fprintf( f, "null" );
	}
	Bot_ScanDoors( self );
	fprintf( f, ",\"doors\":[" );
	for ( int d = 0; d < botNumDoors; d++ ) {
		fprintf( f, "%s[%d,%d,%d,%d]", d ? "," : "", botDoors[d].num, botDoors[d].verdict, botDoors[d].moverState,
			( g_entities[botDoors[d].num].spawnflags & COOP_MOVER_LOCKED ) ? 1 : 0 );
	}
	fprintf( f, "],\"doorWords\":[" );
	for ( int v = COOP_DOOR_OPEN; v <= COOP_DOOR_LAST_VERDICT; v++ ) {
		fprintf( f, "%s", v ? "," : "" );
		Bot_JsonString( f, CoopDoor_Words( (coopDoorVerdict_t)v ) );
	}
	fprintf( f, "]" );
	fprintf( f, ",\"enemy\":%d,\"shots\":%d,\"lastEvent\":", bot.enemy == ENTITYNUM_NONE ? -1 : bot.enemy, bot.shots );
	Bot_JsonString( f, bot.lastEvent );

	// the partner as this machine sees it
	gentity_t *partner = G_PlayerNum( 1 );
	if ( partner ) {
		fprintf( f, ",\"partner\":{\"origin\":[%.0f,%.0f,%.0f],\"health\":%d}",
			partner->currentOrigin[0], partner->currentOrigin[1], partner->currentOrigin[2], partner->health );
	}

	// enemies near us, nearest first is not needed: the supervisor sorts
	fprintf( f, ",\"enemies\":[" );
	int listed = 0, npcAlive = 0, enemyAlive = 0;
	unsigned npcHash = 0, moverHash = 0;
	int movers = 0;
	for ( int i = 2; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse ) {
			continue;
		}
		if ( ent->s.eType == ET_MOVER ) {
			// a digest both machines can compare: where every mover is, whatever its entity number
			unsigned h = 17;
			h = Bot_Mix( h, (int)floor( ent->currentOrigin[0] / 16 + 0.5f ) );
			h = Bot_Mix( h, (int)floor( ent->currentOrigin[1] / 16 + 0.5f ) );
			h = Bot_Mix( h, (int)floor( ent->currentOrigin[2] / 16 + 0.5f ) );
			h = Bot_Mix( h, (int)floor( ent->absmin[0] / 16 + 0.5f ) );
			h = Bot_Mix( h, (int)floor( ent->absmin[1] / 16 + 0.5f ) );
			moverHash += h;
			movers++;
			continue;
		}
		if ( !ent->client || ent->health <= 0 || !ent->NPC ) {
			continue;
		}
		npcAlive++;
		npcHash += Bot_Mix( 23, ent->client->playerTeam ) * 31u + (unsigned)( ent->NPC_type ? ent->NPC_type[0] : 0 );
		if ( !Bot_IsEnemy( self, ent ) ) {
			continue;
		}
		enemyAlive++;
		const float d = Distance( ent->currentOrigin, self->currentOrigin );
		if ( d < 1500 && listed < 12 ) {
			fprintf( f, "%s{\"num\":%d,\"type\":", listed ? "," : "", i );
			Bot_JsonString( f, ent->NPC_type ? ent->NPC_type : ent->classname );
			fprintf( f, ",\"dist\":%.0f,\"health\":%d,\"origin\":[%.0f,%.0f,%.0f]}", d, ent->health,
				ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2] );
			listed++;
		}
	}
	fprintf( f, "]" );

	// objectives shown to the player
	unsigned objHash = 0;
	fprintf( f, ",\"objectives\":[" );
	int shown = 0;
	for ( int i = 0; i < MAX_MISSION_OBJ; i++ ) {
		const objectives_t *obj = &level.clients[0].sess.mission_objectives[i];
		if ( !obj->display ) {
			continue;
		}
		fprintf( f, "%s{\"id\":%d,\"status\":%d}", shown++ ? "," : "", i, obj->status );
		objHash = Bot_Mix( objHash, i * 4 + obj->status );
	}
	fprintf( f, "]" );
	fprintf( f, ",\"hits\":{" );
	for ( int w = 0, n = 0; w < WP_NUM_WEAPONS; w++ ) {
		if ( botHits[w][0] + botHits[w][1] + botHits[w][2] + botHits[w][3] ) {
			fprintf( f, "%s\"%d\":[%d,%d,%d,%d]", n++ ? "," : "", w, botHits[w][0], botHits[w][1], botHits[w][2], botHits[w][3] );
		}
	}
	fprintf( f, "}" );
	{
		const botLink_t *hop = bot.goalStatus == BOT_GOAL_MOVING && bot.hopAt >= 0 && bot.hopAt == bot.pathAt ? Bot_PathLink( bot.hopAt ) : NULL;
		if ( hop && hop->kind != COOP_LINK_WALK ) {
			fprintf( f, ",\"hop\":{\"kind\":\"%s\",\"from\":%d,\"to\":%d}", CoopMove_LinkWords( (coopLinkKind_t)hop->kind ),
				bot.pathLink[bot.hopAt] == BOT_LINK_START || bot.hopAt == 0 ? -1 : bot.path[bot.hopAt - 1], bot.path[bot.hopAt] );
		}
		if ( botRide.active ) {
			fprintf( f, ",\"ride\":{\"mover\":%d,\"phase\":\"%s\"}", botRide.mover, botRideWords[botRide.phase & 3] );
		}
	}
	BotLinks_Build( self );
	fprintf( f, ",\"links\":{\"count\":%d,\"pieces\":[%d,%d]}", BotLinks_Num(), BotLinks_Pieces( qfalse, 0 ),
		BotLinks_Pieces( qtrue, client->ps.forcePowerLevel[FP_LEVITATION] ) );
	fprintf( f, ",\"moveLinksLoaded\":%d,\"linkStats\":[", botMoveLinksLoaded ? 1 : 0 );
	// the links with something to keep (learnt, or walked across or failed), learnt ones first: the memory is made
	// from this list (a link left off it is not lost, only not updated)
	for ( int pass = 0, n = 0; pass < 2; pass++ ) {
		for ( int i = 0; i < BotLinks_Num() && n < 256; i++ ) {
			const botLink_t *l = BotLinks_At( i );
			if ( pass == 0 ? l->source == 1 : ( l->source != 1 && ( l->ok || l->fail ) ) ) {
				fprintf( f, "%s[%d,%d,%d,%d,%d,%d,%d]", n++ ? "," : "", l->from, l->to, l->kind, l->needForce, l->ok, l->fail, l->source );
			}
		}
	}
	fprintf( f, "]" );
	fprintf( f, ",\"linksLoaded\":%d,\"badLinks\":[", botLinksLoaded ? 1 : 0 );
	for ( int i = 0, n = 0; i < botNumBadLinks; i++ ) {
		if ( botBadLinks[i].count ) {
			fprintf( f, "%s[%d,%d,%d]", n++ ? "," : "", botBadLinks[i].from, botBadLinks[i].to, botBadLinks[i].count );
		}
	}
	fprintf( f, "]" );
	fprintf( f, ",\"digest\":{\"npcAlive\":%d,\"enemyAlive\":%d,\"npcHash\":%u,\"movers\":%d,\"moverHash\":%u,\"objHash\":%u}",
		npcAlive, enemyAlive, npcHash, movers, moverHash, objHash );
	fprintf( f, "}\n" );
	fclose( f );
	rename( tmp, bot_stateFile->string );
}

static void Bot_ReadCommands( void ) {
	FILE *f = fopen( bot_cmdFile->string, "rb" );
	if ( !f ) {
		return;
	}
	static char text[65536];			// the command buffer holds 128 KB (cmd.cpp MAX_CMD_BUFFER)
	size_t len = fread( text, 1, sizeof( text ) - 2, f );
	const qboolean more = (qboolean)( fgetc( f ) != EOF );
	fclose( f );
	remove( bot_cmdFile->string );
	if ( more ) {
		while ( len && text[len - 1] != '\n' ) {
			len--;							// no half a command
		}
		gi.Printf( "BOT: the command file was over %d bytes: the rest of it is lost\n", (int)sizeof( text ) - 2 );
	}
	if ( !len ) {
		return;
	}
	text[len] = '\n';
	text[len + 1] = 0;
	gi.SendConsoleCommand( text );
}

void G_CoopBotFrame( void ) {
	if ( !bot_enable ) {
		return;
	}
	if ( bot_cmdFile->string[0] && level.time >= bot.nextCmdTime ) {
		bot.nextCmdTime = level.time + 50;
		Bot_ReadCommands();
	}
	if ( !Bot_On() ) {
		bot.cmdValid = qfalse;
		return;
	}
	Bot_Think();
	// the state file is on real time: the level's clock stops in places, the supervisor must still see us alive
	const int now = gi.Milliseconds();
	if ( bot_stateFile->string[0] && now >= bot.nextStateTime ) {
		bot.nextStateTime = now + ( bot_stateMsec->integer > 20 ? bot_stateMsec->integer : 20 );
		Bot_WriteState();
	}
}

// ---------------------------------------------------------------- console

// bot_goto <x> <y> <z> [radius]
void G_CoopBotGoto_f( void ) {
	if ( gi.argc() < 4 ) {
		gi.Printf( "usage: bot_goto <x> <y> <z> [radius]\n" );
		return;
	}
	vec3_t point = { (float)atof( gi.argv( 1 ) ), (float)atof( gi.argv( 2 ) ), (float)atof( gi.argv( 3 ) ) };
	Bot_SetGoal( point, gi.argc() > 4 ? (float)atof( gi.argv( 4 ) ) : 48 );
	Bot_Event( "goto %.0f %.0f %.0f radius %.0f (goal node %d)", point[0], point[1], point[2], bot.goalRadius, bot.goalNode );
}

// bot_straight <x> <y> <z> [walk|crouch|drop|jump|gap [seconds] [<runup x> <y> <z>]]: one walk-map leg, straight
// from here (the takeoff) to the landing x y z; ends "straight reached" or "straight failed (why)". A gap goes back
// to the run-up point first. Words CoopMove_StraightParse refuses: "straight failed (refused: why)", and nothing else
// changes (a ride or a leg already running goes on).
void G_CoopBotStraight_f( void ) {
	gentity_t *self = &g_entities[0];
	const char *words[16];
	const int count = gi.argc() - 1 < 16 ? gi.argc() - 1 : 16;
	for ( int i = 0; i < count; i++ ) {
		words[i] = gi.argv( i + 1 );
	}
	coopStraightArgs_t args;
	const char *refused = gi.argc() - 1 > 16 ? "too many words" : CoopMove_StraightParse( count, words, self->currentOrigin, &args );
	if ( refused ) {
		// only said: the goal running (a ride, a walk, a leg) goes on as it was
		Bot_Event( "straight failed (refused: %s)", refused );
		gi.Printf( "usage: bot_straight <x> <y> <z> [walk|crouch|drop|jump|gap [seconds] [<runup x> <y> <z>]]\n" );
		return;
	}
	const int mode = args.mode, timeMs = args.timeMs;
	const float *point = args.target;
	botRide.active = qfalse;
	Bot_SwitchDrop();					// and any switch press
	Bot_StraightClear();
	botStraight.active = qtrue;
	botStraight.mode = mode;
	VectorCopy( point, botStraight.target );
	VectorCopy( self->currentOrigin, botStraight.start );
	if ( args.hasRunup ) {
		VectorCopy( args.runup, botStraight.runup );
		botStraight.hasRunup = qtrue;
		botStraight.toRunup = (qboolean)( DistanceHorizontalSquared( self->currentOrigin, botStraight.runup ) >= 4 * 4 );
	}
	botStraight.nearest = 1e6f;
	botStraight.movedAt = level.time;
	CoopMove_StraightBegin( &botStraight.s, level.time, Distance( self->currentOrigin, botStraight.toRunup ? botStraight.runup : point ),
		self->currentOrigin[2] - point[2], timeMs );
	VectorCopy( point, bot.goal );
	bot.goalRadius = COOP_STRAIGHT_REACH;
	bot.goalStatus = BOT_GOAL_MOVING;
	bot.goalSetTime = bot.progressTime = bot.stallSince = level.time;
	bot.stallStep = 0;
	bot.strafeUntil = 0;
	bot.pathLen = bot.pathAt = 0;
	Bot_MeshClear();
	bot.hopAt = -1;
	bot.hops = 0;
	bot.blockNum = ENTITYNUM_NONE;
	bot.blockDoor = bot.blockDoorTold = ENTITYNUM_NONE;
	bot.fallCount = 0;					// a new leg, as a ride is a new walk
	Q_strncpyz( bot.how, "straight", sizeof( bot.how ) );
	Bot_Event( "straight %s to %.0f %.0f %.0f from %.0f %.0f %.0f within %.1f s%s", CoopMove_StraightModeWord( mode ), point[0], point[1],
		point[2], self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2], botStraight.s.timeMs / 1000.0f,
		botStraight.toRunup ? va( ", back to %.0f %.0f %.0f first", botStraight.runup[0], botStraight.runup[1], botStraight.runup[2] ) : "" );
}

// bot_link <from> <to> <kind> <need> <ok> <fail>: an extra link the fleet remembers for this level (source 2), or
// the walks across a measured one; bot_link none: nothing remembered
void G_CoopBotLink_f( void ) {
	botMoveLinksLoaded = qtrue;
	if ( gi.argc() < 7 ) {
		return;
	}
	gentity_t *self = &g_entities[0];
	BotLinks_Build( self );			// first the measured table: a later build would drop what we add here
	const int from = atoi( gi.argv( 1 ) ), to = atoi( gi.argv( 2 ) ), kind = atoi( gi.argv( 3 ) ), need = atoi( gi.argv( 4 ) );
	const int count = navigator.GetNumNodes();
	if ( from < 0 || to < 0 || from >= count || to >= count || kind <= COOP_LINK_NONE || kind > COOP_LINK_RIDE ) {
		return;
	}
	botLink_t *l = BotLinks_Find( from, to );
	if ( !l ) {
		if ( kind == COOP_LINK_RIDE ) {
			return;					// a lift's link comes from its mover, never from memory alone
		}
		vec3_t a, b;
		navigator.GetNodePosition( from, a );
		navigator.GetNodePosition( to, b );
		const float flat = (float)sqrt( DistanceHorizontalSquared( a, b ) );
		l = BotLinks_Add( from, to, (coopLinkKind_t)kind, need, -1, CoopMove_Cost( (coopLinkKind_t)kind, flat, b[2] - a[2], need ) + flat, a, 2 );
	}
	if ( l ) {
		l->ok = atoi( gi.argv( 5 ) );
		l->fail = atoi( gi.argv( 6 ) );
	}
}

// bot_ride <entity number or targetname> <x> <y> <z>: wait for the lift by where it stands, ride it, and once it has
// moved 32 and stopped, walk off to x y z. Any mover (a script-moved func_static too).
void G_CoopBotRide_f( void ) {
	if ( gi.argc() < 5 ) {
		gi.Printf( "usage: bot_ride <entity|targetname> <x> <y> <z>\n" );
		return;
	}
	const char *name = gi.argv( 1 );
	int mover = -1;
	if ( name[0] >= '0' && name[0] <= '9' ) {
		mover = atoi( name );
	} else {
		for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
			const gentity_t *e = &g_entities[i];
			if ( e->inuse && e->targetname && !Q_stricmp( e->targetname, name ) && e->s.solid && !( e->flags & FL_TEAMSLAVE ) ) {
				mover = i;
				break;
			}
		}
	}
	if ( mover < MAX_CLIENTS || mover >= ENTITYNUM_WORLD || !g_entities[mover].inuse ) {
		Bot_Event( "the ride on %s failed (no such mover)", name );
		bot.goalStatus = BOT_GOAL_STUCK;
		return;
	}
	gentity_t *self = &g_entities[0];
	const vec3_t off = { (float)atof( gi.argv( 2 ) ), (float)atof( gi.argv( 3 ) ), (float)atof( gi.argv( 4 ) ) };
	VectorCopy( off, bot.goal );
	bot.fallCount = 0;					// a ride is a new walk
	bot.goalRadius = 24;
	bot.goalStatus = BOT_GOAL_MOVING;
	bot.goalSetTime = bot.progressTime = bot.stallSince = level.time;
	bot.stallStep = 0;
	bot.pathLen = bot.pathAt = 0;
	Bot_MeshClear();
	bot.hopAt = -1;
	bot.blockNum = ENTITYNUM_NONE;
	bot.blockDoor = bot.blockDoorTold = ENTITYNUM_NONE;
	Q_strncpyz( bot.how, "ride", sizeof( bot.how ) );
	Bot_RideStart( mover, self->currentOrigin, off, -1, qfalse );
	Bot_Event( "ride %d (%s) to %.0f %.0f %.0f, %d control%s%s", mover, g_entities[mover].classname ? g_entities[mover].classname : "?",
		off[0], off[1], off[2], botRide.numControls, botRide.numControls == 1 ? "" : "s",
		botRide.numControls ? ( botRide.wired ? " wired to it" : " by it" ) : "" );
	// a ride waits by the lift where the bot stands: far from it, nothing comes (a route walks the bot there first)
	// (to the nearer of its stops, where it rests now or may come: pos1/pos2, and the ref_tags named after it that its
	// script moves it to, cairn_bay's main_el2_up/_down; a tall shaft's far stop is no measure)
	const gentity_t *m = &g_entities[mover];
	vec3_t stops[8];
	int numStops = 0;
	VectorCopy( m->currentOrigin, stops[numStops++] );
	VectorCopy( m->pos1, stops[numStops++] );
	VectorCopy( m->pos2, stops[numStops++] );
	const char *liftNames[2] = { m->script_targetname, m->targetname };
	static const char *stopWords[] = { "up", "down", "top", "bottom", "dn" };
	for ( int k = 0; k < 2; k++ ) {
		for ( int w = 0; w < 5 && liftNames[k] && liftNames[k][0] && numStops < 8; w++ ) {
			if ( TAG_GetOrigin( NULL, va( "%s_%s", liftNames[k], stopWords[w] ), stops[numStops] ) ) {
				numStops++;
			}
		}
	}
	float nearest = -1;
	for ( int k = 0; k < numStops; k++ ) {
		const float shiftX = stops[k][0] - m->currentOrigin[0], shiftY = stops[k][1] - m->currentOrigin[1];
		float dx = (float)fabs( self->currentOrigin[0] - ( m->absmin[0] + m->absmax[0] ) * 0.5f - shiftX ) - ( m->absmax[0] - m->absmin[0] ) * 0.5f;
		float dy = (float)fabs( self->currentOrigin[1] - ( m->absmin[1] + m->absmax[1] ) * 0.5f - shiftY ) - ( m->absmax[1] - m->absmin[1] ) * 0.5f;
		dx = dx > 0 ? dx : 0;
		dy = dy > 0 ? dy : 0;
		const float d = (float)sqrt( dx * dx + dy * dy );
		if ( nearest < 0 || d < nearest ) {
			nearest = d;
		}
	}
	if ( nearest > 640 ) {
		Bot_RideFailed( self, va( "the bot is %.0f units from the lift's nearest stop: a route walks it there first", nearest ) );
	}
}

// bot_badlink <from> <to> <count>: what an earlier run learnt about a link; bot_badlink none: nothing learnt
void G_CoopBotBadLink_f( void ) {
	botLinksLoaded = qtrue;
	if ( gi.argc() < 4 ) {
		return;
	}
	const int i = Bot_BadLink( atoi( gi.argv( 1 ) ), atoi( gi.argv( 2 ) ), qtrue );
	if ( i >= 0 ) {
		const int count = atoi( gi.argv( 3 ) );
		botBadLinks[i].count = (byte)( count < 0 ? 0 : count > 10 ? 10 : count );
	}
}

// bot_look <x> <y> <z>, bot_look off
void G_CoopBotLook_f( void ) {
	if ( gi.argc() < 4 ) {
		bot.lookSet = qfalse;
		return;
	}
	VectorSet( bot.look, (float)atof( gi.argv( 1 ) ), (float)atof( gi.argv( 2 ) ), (float)atof( gi.argv( 3 ) ) );
	bot.lookSet = qtrue;
}

// bot_tap <use|attack|alt|force|jump|crouch> [msec]
void G_CoopBotTap_f( void ) {
	const char *what = gi.argv( 1 );
	const int msec = gi.argc() > 2 ? atoi( gi.argv( 2 ) ) : 150;
	int button = 0;
	if ( !Q_stricmp( what, "use" ) ) button = BUTTON_USE;
	else if ( !Q_stricmp( what, "attack" ) ) button = BUTTON_ATTACK;
	else if ( !Q_stricmp( what, "alt" ) ) button = BUTTON_ALT_ATTACK;
	else if ( !Q_stricmp( what, "force" ) ) button = BUTTON_USE_FORCE;
	else if ( !Q_stricmp( what, "jump" ) ) { bot.jumpUntil = level.time + msec; return; }
	else if ( !Q_stricmp( what, "crouch" ) ) { bot.crouchUntil = level.time + msec; return; }
	else {
		gi.Printf( "usage: bot_tap <use|attack|alt|force|jump|crouch> [msec]\n" );
		return;
	}
	int slot = 0;
	for ( int i = 0; i < 4; i++ ) {
		if ( level.time >= bot.tapUntil[i] ) {
			slot = i;
			break;
		}
	}
	bot.tapButtons[slot] = button;
	bot.tapUntil[slot] = level.time + msec;
}

// bot_stop: no goal, no look point
// bot_jumpcheck [n] [first]: the jump model asked at n loaded list jumps (takeoff, aim) with the game's features: its
// lowest level, hold, speed and yaw next to the list's (a test of the features: the list was made by the same network)
void G_CoopBotJumpCheck_f( void ) {
	gentity_t *self = &g_entities[0];
	const int n = gi.argc() > 1 ? atoi( gi.argv( 1 ) ) : 50, first = gi.argc() > 2 ? atoi( gi.argv( 2 ) ) : 0;
	int same = 0, asked = 0;
	for ( int i = first; i < botNumJumps && i < first + n; i++ ) {
		const botJumpDef_t *j = &botJumps[i];
		float raw[20], dz, out[COOPJUMP_MODEL_OUTPUTS];
		if ( !Bot_ModelFeatures( self, j->to, j->aim, raw, &dz ) ) {
			gi.Printf( "COOP: jumpcheck %d line %d: no features (no gap and target on the line)\n", i, j->line );
			continue;
		}
		asked++;
		const int L = Bot_ModelPropose( raw, 3, out );
		const float aimYaw = RAD2DEG( (float)atan2( j->aim[1] - j->to[1], j->aim[0] - j->to[0] ) );
		int yc = 0;
		for ( int k = 1; k < 5; k++ ) {
			if ( out[3 + k] > out[3 + yc] ) {
				yc = k;
			}
		}
		same += L == j->L;
		gi.Printf( "COOP: jumpcheck %d line %d: list L%d hold %d speed %.0f yaw %+.0f | model L%d hold %.0f speed %.0f yaw %+.0f | "
			"feat dist %.0f dz %.0f depth %.0f runup %.0f obs %.0f %.0f %.0f %.0f ceil %.0f %.0f\n", i, j->line, j->L, j->holdMs,
			j->speed, AngleNormalize180( j->yaw - aimYaw ), L, out[1] * 1000, out[2] * 250, L >= 0 ? kJumpYaws[yc] : 0,
			raw[0] * 256, raw[1] * 256, raw[2] * 256, raw[3] * 256, raw[4] * 256, raw[6] * 256, raw[8] * 256, raw[11] * 256,
			raw[12] * 256, raw[16] * 256 );
	}
	gi.Printf( "COOP: jumpcheck: %d asked, %d with the list's Force level\n", asked, same );
}

void G_CoopBotStop_f( void ) {
	botStraight.active = qfalse;
	Bot_JumpAbort( "bot_stop" );
	bot.goalStatus = BOT_GOAL_NONE;
	Bot_SwitchDrop();
	bot.lookSet = qfalse;
}

// bot_weapon <n> (0: leave it)
void G_CoopBotWeapon_f( void ) {
	bot.weapon = atoi( gi.argv( 1 ) );
	bot.weaponForced = (qboolean)( bot.weapon > 0 );
}

// bot_links <file>: the extra links between the waypoint graph's pieces as JSON lines
void G_CoopBotLinks_f( void ) {
	if ( gi.argc() < 2 ) {
		gi.Printf( "usage: bot_links <file>\n" );
		return;
	}
	BotLinks_Build( &g_entities[0] );
	FILE *f = fopen( gi.argv( 1 ), "wb" );
	if ( !f ) {
		gi.Printf( "bot_links: cannot write %s\n", gi.argv( 1 ) );
		return;
	}
	BotLinks_Write( f );
	fclose( f );
	if ( gi.argc() > 3 ) {
		// bot_links <file> <a> <b>; <a> "here": from where this player stands
		BotLinks_Probe( &g_entities[0], Q_stricmp( gi.argv( 2 ), "here" ) ? atoi( gi.argv( 2 ) ) : -1, atoi( gi.argv( 3 ) ) );
	}
	gi.Printf( "BOT: wrote %d links to %s\n", BotLinks_Num(), gi.argv( 1 ) );
}

// bot_dump <file>: every entity of this machine as JSON lines (route authoring, comparing the two machines)
void G_CoopBotDump_f( void ) {
	if ( gi.argc() < 2 ) {
		gi.Printf( "usage: bot_dump <file>\n" );
		return;
	}
	FILE *f = fopen( gi.argv( 1 ), "wb" );
	if ( !f ) {
		gi.Printf( "bot_dump: cannot write %s\n", gi.argv( 1 ) );
		return;
	}
	int count = 0;
	for ( int i = 0; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse ) {
			continue;
		}
		vec3_t center;
		VectorAdd( ent->absmin, ent->absmax, center );
		VectorScale( center, 0.5f, center );
		fprintf( f, "{\"num\":%d,\"owner\":%d,\"classname\":", i, G_CoopOwner( ent ) );
		Bot_JsonString( f, ent->classname );
		fprintf( f, ",\"targetname\":" );
		Bot_JsonString( f, ent->targetname );
		fprintf( f, ",\"scriptName\":" );	// scripted movers (flying cars, ships) have only this name
		Bot_JsonString( f, ent->script_targetname );
		fprintf( f, ",\"target\":" );
		Bot_JsonString( f, ent->target );
		fprintf( f, ",\"target2\":" );
		Bot_JsonString( f, ent->target2 );
		fprintf( f, ",\"message\":" );
		Bot_JsonString( f, ent->message );
		fprintf( f, ",\"npcType\":" );
		Bot_JsonString( f, ent->NPC_type );
		fprintf( f, ",\"model\":" );
		Bot_JsonString( f, ent->model );
		fprintf( f, ",\"moverState\":%d", ent->moverState );
		fprintf( f, ",\"origin\":[%.0f,%.0f,%.0f],\"center\":[%.0f,%.0f,%.0f],\"size\":[%.0f,%.0f,%.0f]",
			ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2], center[0], center[1], center[2],
			ent->absmax[0] - ent->absmin[0], ent->absmax[1] - ent->absmin[1], ent->absmax[2] - ent->absmin[2] );
		// the move it is on: a moving entity is compared at the same time on both machines (time, pos)
		const trajectory_t *tr = &ent->s.pos;
		fprintf( f, ",\"time\":%d,\"pos\":{\"type\":%d,\"time\":%d,\"duration\":%d,\"base\":[%.1f,%.1f,%.1f],\"delta\":[%.1f,%.1f,%.1f]}",
			level.time, tr->trType, tr->trTime, tr->trDuration, tr->trBase[0], tr->trBase[1], tr->trBase[2],
			tr->trDelta[0], tr->trDelta[1], tr->trDelta[2] );
		fprintf( f, ",\"eType\":%d,\"health\":%d,\"spawnflags\":%d,\"svFlags\":%d,\"contents\":%d,\"isClient\":%d,\"team\":%d}\n",
			ent->s.eType, ent->health, ent->spawnflags, ent->svFlags, ent->contents, ent->client ? 1 : 0,
			ent->client ? ent->client->playerTeam : -1 );
		count++;
	}
	const int nodes = navigator.GetNumNodes();
	for ( int i = 0; i < nodes; i++ ) {
		vec3_t pos;
		navigator.GetNodePosition( i, pos );
		fprintf( f, "{\"node\":%d,\"origin\":[%.0f,%.0f,%.0f],\"edges\":[", i, pos[0], pos[1], pos[2] );
		const int edges = navigator.GetNodeNumEdges( i );
		for ( int e = 0; e < edges; e++ ) {
			fprintf( f, "%s%d", e ? "," : "", navigator.GetNodeEdge( i, e ) );
		}
		fprintf( f, "]}\n" );
	}
	fclose( f );
	gi.Printf( "BOT: dumped %d entities and %d waypoints to %s\n", count, nodes, gi.argv( 1 ) );
}
