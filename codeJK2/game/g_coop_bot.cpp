#include "g_headers.h"
#include "g_local.h"
#include "g_functions.h"
#include "g_navigator.h"
#include "g_coop.h"
#include "objectives.h"
#include "../../code/coop/coop_door.h"
#include "g_coop_botlinks.h"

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
extern vec3_t	playerMins, playerMaxs;
extern CNavigator navigator;

static cvar_t	*bot_debugPlan, *bot_aim, *bot_navCosts, *bot_deadPress, *bot_enable, *bot_stateFile, *bot_stateMsec, *bot_cmdFile, *bot_fight, *bot_skipcin, *bot_fightRange;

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
	int			strafeUntil, strafeDir;
	int			faceMoveUntil;		// look where we walk even with an enemy in sight (pressing use on a door)
	int			blockNum;			// what is in our way, ENTITYNUM_NONE
	const char	*blockKind;			// "door", "wall", "ledge", "low ceiling", "gap", "client", "other"
	coopProbeKind_t	probeKind;		// what of the level's own the look-ahead saw (blockNum ENTITYNUM_WORLD)
	int			blockDoor;			// the door (team master) that closes every route to the goal, ENTITYNUM_NONE
	int			blockDoorVerdict;
	int			blockDoorTold;		// the door we last reported, so it is said once
	vec3_t		blockStop;			// the last waypoint before that door: where we wait
	int			nextProbe;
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
} botBadLinks[BOT_MAX_BADLINKS];
#define BOT_LINK_CLOSED_MS	60000		// a link at the top count is closed this long after it last held us (a locked door)
static int		botNumBadLinks;
static qboolean	botLinksLoaded;			// the supervisor has sent this map's memory (or said there is none)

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

static qboolean Bot_LinkClosed( int from, int to ) {
	const int i = Bot_BadLink( from, to, qfalse );
	return (qboolean)( i >= 0 && botBadLinks[i].count >= 10 && level.time - botBadLinks[i].stuckTime < BOT_LINK_CLOSED_MS );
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

void G_CoopBotInit( void ) {
	bot_enable = gi.cvar( "bot_enable", "0", 0 );
	bot_deadPress = gi.cvar( "bot_deadPress", "1", 0 );
	bot_navCosts = gi.cvar( "bot_navCosts", "1", 0 );
	bot_debugPlan = gi.cvar( "bot_debugPlan", "0", 0 );		// 1: say where each plan starts
	bot_aim = gi.cvar( "bot_aim", "1", 0 );		// 0: the first aim (eye to belt, fire within 5 degrees), to compare		// 0: links cost their length only (to compare)		// 0: a dead bot waits (no SP reload), for coop revive tests
	bot_stateFile = gi.cvar( "bot_stateFile", "", 0 );
	bot_stateMsec = gi.cvar( "bot_stateMsec", "250", 0 );
	bot_cmdFile = gi.cvar( "bot_cmdFile", "", 0 );
	bot_fight = gi.cvar( "bot_fight", "1", 0 );
	bot_fightRange = gi.cvar( "bot_fightRange", "1200", 0 );
	bot_skipcin = gi.cvar( "bot_skipcin", "1", 0 );
	memset( &bot, 0, sizeof( bot ) );
	bot.hopAt = -1;
	bot.enemy = ENTITYNUM_NONE;
	bot.blockDoor = bot.blockDoorTold = ENTITYNUM_NONE;
	bot.goalNode = NODE_NONE;
	bot.blockNum = ENTITYNUM_NONE;
	bot.fightEnemy = ENTITYNUM_NONE;
	botNumBadLinks = 0;
	botLinksLoaded = qfalse;
	memset( botHits, 0, sizeof( botHits ) );
}

static qboolean Bot_On( void ) {
	return (qboolean)( bot_enable && bot_enable->integer && g_entities[0].inuse && g_entities[0].client );
}

// ---------------------------------------------------------------- navigation
// The map's waypoint graph (the one NPCs use) is searched for a whole route once, when the goal is set
// or after we were pushed off it. The bot then walks it node by node and never asks "which hop next",
// so it cannot flip between two nodes. No route: the goal is reported unreachable at once.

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
		// a walk-in trigger next to the door that fires it (G_FindDoorTrigger accepts any trigger targeting it)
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

static qboolean Bot_ClearWalk( gentity_t *self, const vec3_t from, const vec3_t to ) {
	trace_t tr;
	vec3_t mins, a, b;
	VectorCopy( playerMins, mins );
	mins[2] += 18;		// steps
	VectorCopy( from, a );
	VectorCopy( to, b );
	gi.trace( &tr, a, mins, playerMaxs, b, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
	if ( bot_debugPlan && bot_debugPlan->integer > 1 ) {
		gi.Printf( "BOT: clearwalk %.0f %.0f %.0f -> %.0f %.0f %.0f: box %.2f%s\n", a[0], a[1], a[2], b[0], b[1], b[2], tr.fraction, tr.startsolid ? " startsolid" : "" );
	}
	if ( tr.fraction < 0.98f || tr.startsolid ) {
		return qfalse;
	}
	// and there is floor along the way: no walking off a ledge because the air is clear
	for ( int k = 1; k <= 3; k++ ) {
		vec3_t mid, down;
		VectorSubtract( b, a, mid );
		VectorMA( a, k / 4.0f, mid, mid );
		VectorCopy( mid, down );
		down[2] -= 96;
		gi.trace( &tr, mid, NULL, NULL, down, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
		if ( bot_debugPlan && bot_debugPlan->integer > 1 ) {
			gi.Printf( "BOT: clearwalk floor %d at %.0f %.0f %.0f: %.2f%s ent %d\n", k, mid[0], mid[1], mid[2], tr.fraction, tr.startsolid ? " startsolid" : "", tr.entityNum );
		}
		if ( tr.fraction >= 1.0f ) {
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

// A waypoint in harm's way: inside an active trigger_hurt, or where the world hurt our player lately.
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
		danger[n] = (byte)G_CoopNearDanger( pos );
		for ( int h = 0; h < numHurts && !danger[n]; h++ ) {
			const gentity_t *hurt = hurts[h];
			danger[n] = (byte)( pos[0] > hurt->absmin[0] - 16 && pos[0] < hurt->absmax[0] + 16
				&& pos[1] > hurt->absmin[1] - 16 && pos[1] < hurt->absmax[1] + 16
				&& pos[2] > hurt->absmin[2] - 64 && pos[2] < hurt->absmax[2] + 24 );
		}
	}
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
	if ( danger[to] ) {
		c += BOT_DANGER_COST;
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

// the door standing on an extra link's way (by its takeoff), -1: none
static int Bot_DoorOnExtraLink( const vec3_t a, const botLink_t *l, const vec3_t b ) {
	const int first = Bot_DoorOnLink( a, l->takeoff );
	if ( first >= 0 && !CoopDoor_Passable( botDoors[first].verdict ) ) {
		return first;
	}
	const int second = Bot_DoorOnLink( l->takeoff, b );
	return second >= 0 ? second : first;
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
	return qtrue;
}

// a route from where we stand to the goal; sets the goal's status
static void Bot_Plan( gentity_t *self ) {
	BotLinks_Build( self );				// once per level: the extra links between the graph's pieces
	bot.pathLen = bot.pathAt = 0;
	bot.nextPlan = level.time + 1500;
	if ( Bot_ClearWalk( self, self->currentOrigin, bot.goal ) ) {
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
	bot.blockDoor = ENTITYNUM_NONE;
	if ( start != NODE_NONE && bot.goalNode != NODE_NONE && !Bot_PlanPath( start, bot.goalNode, qfalse )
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
	} else if ( start != BOT_LINK_START && bot_debugPlan && bot_debugPlan->integer ) {
		Bot_Event( "plan from waypoint %d: %d waypoints, first %d", start, bot.pathLen, bot.pathLen ? bot.path[0] : -1 );
	}
	if ( bot.goalStatus == BOT_GOAL_BLOCKED && bot.pathLen ) {
		bot.goalStatus = BOT_GOAL_MOVING;			// the door opened: on we go
		bot.blockDoorTold = ENTITYNUM_NONE;
		Bot_Event( "the way is open again" );
	}
	if ( start == NODE_NONE || bot.goalNode == NODE_NONE || !bot.pathLen ) {
		bot.goalStatus = BOT_GOAL_NOPATH;
		Bot_Event( "no route over the waypoints from %.0f %.0f %.0f to %.0f %.0f %.0f (nodes %d -> %d)",
			self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2], bot.goal[0], bot.goal[1], bot.goal[2],
			start, bot.goalNode );
		return;
	}
	Q_strncpyz( bot.how, "nav", sizeof( bot.how ) );
}

static void Bot_SetGoal( const vec3_t point, float radius ) {
	gentity_t *self = &g_entities[0];
	VectorCopy( point, bot.goal );
	bot.goalRadius = radius > 8 ? radius : 48;
	bot.goalStatus = BOT_GOAL_MOVING;
	bot.goalSetTime = bot.progressTime = bot.stallSince = level.time;
	bot.stallStep = 0;
	VectorCopy( self->currentOrigin, bot.progressFrom );
	bot.hops = 0;
	bot.blockNum = ENTITYNUM_NONE;
	bot.blockDoor = bot.blockDoorTold = ENTITYNUM_NONE;
	Bot_Plan( self );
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

// the link hop to path index k is over: crossed (ok) or not (why)
static void Bot_HopDone( int k, qboolean ok, const char *why ) {
	botLink_t *l = Bot_PathLink( k );
	if ( !l ) {
		return;
	}
	char words[96];
	Bot_HopWords( k, words, sizeof( words ) );
	if ( bot.pathLink[k] != BOT_LINK_START ) {
		BotLinks_Note( l, ok );
	}
	if ( l->needForce ) {
		Q_strcat( words, sizeof( words ), va( " (Force jump %d)", l->needForce ) );
	}
	if ( ok ) {
		Bot_Event( "took a %s %s", CoopMove_LinkWords( (coopLinkKind_t)l->kind ), words );
	} else {
		Bot_Event( "the %s link %s failed (%s)", CoopMove_LinkWords( (coopLinkKind_t)l->kind ), words, why );
	}
	bot.hopAt = -1;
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
	while ( bot.pathAt < bot.pathLen ) {
		vec3_t pos;
		navigator.GetNodePosition( bot.path[bot.pathAt], pos );
		if ( Bot_Reached( self, bot.pathAt, pos ) ) {
			if ( Bot_PathLink( bot.pathAt ) ) {
				Bot_HopDone( bot.pathAt, qtrue, NULL );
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
			}
			if ( bot.hopPhase == 0 ) {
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
	if ( level.time - bot.hopStart > BOT_HOP_MS ) {
		Bot_HopDone( bot.hopAt, qfalse, "not there after 5 s" );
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

// Near a precise stop (a route's radius of 24 or less: a code wheel, a switch) the bot presses nothing by itself:
// the route's own use step presses there, and a stray press turns a wheel or a switch it did not mean to.
static qboolean Bot_NoAutoUse( const gentity_t *self ) {
	return (qboolean)( bot.goalStatus == BOT_GOAL_MOVING && bot.goalRadius <= 24
		&& DistanceSquared( self->currentOrigin, bot.goal ) < 96 * 96 );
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
		} else if ( ( ( level.time / 600 ) & 1 ) && !Bot_NoAutoUse( self ) ) {
			bot.tapButtons[3] = BUTTON_USE;
			bot.tapUntil[3] = level.time + 200;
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

static void Bot_Think( void ) {
	gentity_t *self = &g_entities[0];
	gclient_t *client = self->client;
	vec3_t eye, angles;
	Bot_EyePos( self, eye );
	VectorCopy( client->ps.viewangles, angles );
	angles[ROLL] = 0;
	int forward = 0, right = 0, up = 0, buttons = 0;
	qboolean aimed = qfalse;

	if ( in_camera ) {
		// a cutscene: a press of use (off, then on) asks to skip it
		if ( bot_skipcin->integer && ( level.time / 400 ) % 2 ) {
			buttons |= BUTTON_USE;
		}
		bot.stallSince = bot.progressTime = level.time;
	} else if ( self->health <= 0 ) {
		if ( bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen ) {
			Bot_HopDone( bot.hopAt, qfalse, "died on the way" );
		}
		if ( bot_deadPress->integer && ( level.time / 400 ) % 2 ) {
			buttons |= BUTTON_ATTACK;		// respawn / continue
		}
		bot.stallSince = bot.progressTime = level.time;
	} else {
		// who to fight
		float enemyDist = 0;
		bot.enemy = bot_fight->integer ? Bot_PickEnemy( self, &enemyDist ) : ENTITYNUM_NONE;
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
		const qboolean holdGround = (qboolean)( bot.enemy != ENTITYNUM_NONE && !saber && enemyDist < 900
			&& level.time - bot.fightSince < 7000 && !inHop );
		if ( holdGround && bot.hopAt >= 0 ) {
			bot.hopStart += level.time - bot.hopStart > 0 ? 50 : 0;		// fighting stops the hop's clock (frames are 50 ms)
		}

		// moving
		vec3_t moveDir = { 0, 0, 0 };
		qboolean moving = qfalse;
		if ( bot.goalStatus == BOT_GOAL_BLOCKED && level.time >= bot.nextPlan ) {
			Bot_Plan( self );			// has the door opened?
		}
		if ( bot.goalStatus == BOT_GOAL_MOVING && bot.blockDoor != ENTITYNUM_NONE && bot.pathAt >= bot.pathLen
			&& DistanceHorizontalSquared( self->currentOrigin, bot.blockStop ) < 48 * 48 ) {
			bot.goalStatus = BOT_GOAL_BLOCKED;		// at the door that closes the way: wait, do not push
			bot.stallSince = bot.progressTime = level.time;
		}
		if ( bot.goalStatus == BOT_GOAL_MOVING ) {
			const float flat = (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, bot.goal ) );
			const float dz = (float)fabs( self->currentOrigin[2] - bot.goal[2] );
			if ( flat <= bot.goalRadius && dz < 96 ) {
				bot.goalStatus = BOT_GOAL_ARRIVED;
				Bot_Event( "arrived at %.0f %.0f %.0f after %d ms (%d hops)", bot.goal[0], bot.goal[1], bot.goal[2],
					level.time - bot.goalSetTime, bot.hops );
			} else if ( holdGround ) {
				bot.stallSince = bot.progressTime = level.time;		// fighting is not being stuck
				VectorCopy( self->currentOrigin, bot.progressFrom );
			} else {
				vec3_t steer;
				Bot_SteerPoint( self, steer );
				VectorSubtract( steer, self->currentOrigin, moveDir );
				moveDir[2] = 0;
				VectorNormalize( moveDir );
				moving = qtrue;
				Bot_PerformHop( self );
				if ( level.time >= bot.nextProbe ) {
					bot.nextProbe = level.time + 200;
					Bot_ProbeAhead( self, moveDir );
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
								Bot_HopDone( bot.hopAt, qfalse, "stuck" );
							} else if ( bot.pathAt > 0 && bot.pathAt < bot.pathLen ) {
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
									Bot_HopDone( bot.hopAt, qfalse, "a gap ahead" );
								} else if ( bot.pathAt > 0 && bot.pathAt < bot.pathLen ) {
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
							bot.tapButtons[3] = Bot_NoAutoUse( self ) ? 0 : BUTTON_USE;
							bot.tapUntil[3] = level.time + 200;
						} else if ( bot.stallStep % 4 == 3 ) {
							bot.jumpUntil = level.time + 250;					// something low
						} else if ( level.time >= bot.nextPlan ) {
							if ( bot.hopAt >= 0 && bot.hopAt == bot.pathAt && bot.hopAt < bot.pathLen ) {
								Bot_HopDone( bot.hopAt, qfalse, "stalled" );		// the extra link counts its own failures
							} else if ( bot.pathAt > 0 && bot.pathAt < bot.pathLen ) {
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

		// looking: an enemy, else the look point, else where we walk
		if ( bot.enemy != ENTITYNUM_NONE && level.time >= bot.faceMoveUntil ) {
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
			forward = (int)( 127 * cos( rel ) );
			right = (int)( -127 * sin( rel ) );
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
		if ( !bot.weaponForced ) {
			bot.weapon = gun;
		}
	}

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
	for ( int i = 0; i < 3; i++ ) {
		viewangles[i] = AngleNormalize180( bot.cmdAngles[i] - SHORT2ANGLE( ps->delta_angles[i] ) );
	}
	cmd->forwardmove = (signed char)bot.cmdForward;
	cmd->rightmove = (signed char)bot.cmdRight;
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
	fprintf( f, ",\"goal\":{\"status\":\"%s\",\"point\":[%.0f,%.0f,%.0f],\"dist\":%.0f,\"how\":\"%s\",\"hops\":%d,\"age\":%d}",
		botGoalNames[bot.goalStatus], bot.goal[0], bot.goal[1], bot.goal[2],
		bot.goalStatus ? Distance( self->currentOrigin, bot.goal ) : 0.0f, bot.how, bot.hops,
		bot.goalStatus ? level.time - bot.goalSetTime : 0 );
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
	for ( int v = COOP_DOOR_OPEN; v <= COOP_DOOR_FIRED_ONLY; v++ ) {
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
	}
	BotLinks_Build( self );
	fprintf( f, ",\"links\":{\"count\":%d,\"pieces\":[%d,%d]}", BotLinks_Num(), BotLinks_Pieces( qfalse, 0 ),
		BotLinks_Pieces( qtrue, client->ps.forcePowerLevel[FP_LEVITATION] ) );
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
	static char text[8192];
	const size_t len = fread( text, 1, sizeof( text ) - 2, f );
	fclose( f );
	remove( bot_cmdFile->string );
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
void G_CoopBotStop_f( void ) {
	bot.goalStatus = BOT_GOAL_NONE;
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
