#include "g_headers.h"
#include "g_local.h"
#include "g_navigator.h"
#include "g_coop_botlinks.h"

// Extra links for the coop test bot (g_coop_bot.cpp): the level's waypoint graph was made for NPCs and falls apart
// into pieces even with every door open. Once per level the geometry between nearby waypoints of different pieces
// is measured with traces (floors along the way, the edge, gaps, room for a standing and a crouching player), and
// what a player can do there (coop_move.h CoopMove_Classify) becomes a directed link. Walks the bot learns and the
// supervisor's memory add more (sources 1 and 2).

extern CNavigator navigator;

static botLink_t	botLinks[BOT_MAX_LINKS];
static int			botNumLinks;
static char			botLinksMap[MAX_QPATH];
static int			botLinksNodes = -1;
static int			botLinksVersion;

// a lazy index: links leaving each waypoint
#define LINK_MAX_NODES	1024
static short		linkFirst[LINK_MAX_NODES], linkNext[BOT_MAX_LINKS];
static int			linkIndexVersion = -1;

int BotLinks_Num( void ) {
	return botNumLinks;
}

botLink_t *BotLinks_At( int i ) {
	return ( i >= 0 && i < botNumLinks ) ? &botLinks[i] : NULL;
}

int BotLinks_Version( void ) {
	return botLinksVersion;
}

static void Links_Index( void ) {
	if ( linkIndexVersion == botLinksVersion ) {
		return;
	}
	linkIndexVersion = botLinksVersion;
	for ( int n = 0; n < LINK_MAX_NODES; n++ ) {
		linkFirst[n] = -1;
	}
	for ( int i = botNumLinks - 1; i >= 0; i-- ) {
		const int from = botLinks[i].from;
		if ( from >= 0 && from < LINK_MAX_NODES ) {
			linkNext[i] = linkFirst[from];
			linkFirst[from] = (short)i;
		}
	}
}

int BotLinks_From( int node, int *out, int max ) {
	if ( node < 0 || node >= LINK_MAX_NODES ) {
		return 0;
	}
	Links_Index();
	int n = 0;
	for ( int i = linkFirst[node]; i >= 0 && n < max; i = linkNext[i] ) {
		out[n++] = i;
	}
	return n;
}

botLink_t *BotLinks_Find( int from, int to ) {
	int out[64];
	const int n = BotLinks_From( from, out, 64 );
	for ( int k = 0; k < n; k++ ) {
		if ( botLinks[out[k]].to == to ) {
			return &botLinks[out[k]];
		}
	}
	return NULL;
}

botLink_t *BotLinks_Add( int from, int to, coopLinkKind_t kind, int needForce, int mover, float cost, const vec3_t takeoff, int source ) {
	if ( from < 0 || to < 0 || from == to || from >= LINK_MAX_NODES || to >= LINK_MAX_NODES || kind == COOP_LINK_NONE ) {
		return NULL;
	}
	botLink_t *link = BotLinks_Find( from, to );
	if ( !link ) {
		if ( botNumLinks >= BOT_MAX_LINKS ) {
			return NULL;
		}
		link = &botLinks[botNumLinks++];
		memset( link, 0, sizeof( *link ) );
		link->from = (short)from;
		link->to = (short)to;
		link->source = (byte)source;
	} else if ( source == 0 && link->source != 0 ) {
		link->source = 0;		// measured now: the geometry says how
	}
	link->kind = (byte)kind;
	link->needForce = (byte)( needForce < 0 ? 0 : needForce );
	link->mover = (short)mover;
	link->cost = cost;
	if ( takeoff ) {
		VectorCopy( takeoff, link->takeoff );
	} else {
		navigator.GetNodePosition( from, link->takeoff );
	}
	botLinksVersion++;
	return link;
}

void BotLinks_Note( botLink_t *link, qboolean ok ) {
	if ( !link ) {
		return;
	}
	if ( ok ) {
		link->ok++;
	} else {
		link->fail++;
	}
	botLinksVersion++;
}

// ---------------------------------------------------------------- pieces

static short	pieceOf[LINK_MAX_NODES];

static int Links_Root( int n ) {
	while ( pieceOf[n] != n ) {
		pieceOf[n] = pieceOf[pieceOf[n]];
		n = pieceOf[n];
	}
	return n;
}

static void Links_Join( int a, int b ) {
	a = Links_Root( a );
	b = Links_Root( b );
	if ( a != b ) {
		pieceOf[a] = (short)b;
	}
}

// pieces of the graph, a link joining the two it connects (either way: a drop puts the two pieces in one walk).
// Fills pieceOf with each waypoint's root.
static int Links_Pieces( qboolean withLinks, int forceLevel ) {
	const int count = navigator.GetNumNodes() < LINK_MAX_NODES ? navigator.GetNumNodes() : LINK_MAX_NODES;
	for ( int n = 0; n < count; n++ ) {
		pieceOf[n] = (short)n;
	}
	for ( int n = 0; n < count; n++ ) {
		const int edges = navigator.GetNodeNumEdges( n );
		for ( int e = 0; e < edges; e++ ) {
			const int other = navigator.GetNodeEdge( n, e );
			if ( other >= 0 && other < count ) {
				Links_Join( n, other );
			}
		}
	}
	if ( withLinks ) {
		for ( int i = 0; i < botNumLinks; i++ ) {
			const botLink_t *l = &botLinks[i];
			if ( l->from < count && l->to < count && CoopMove_LinkUsable( l->needForce, forceLevel, l->ok, l->fail ) ) {
				Links_Join( l->from, l->to );
			}
		}
	}
	int pieces = 0;
	for ( int n = 0; n < count; n++ ) {
		if ( Links_Root( n ) == n ) {
			pieces++;
		}
	}
	return pieces;
}

int BotLinks_Pieces( qboolean withLinks, int forceLevel ) {
	return Links_Pieces( withLinks, forceLevel );
}

// ---------------------------------------------------------------- measuring

#define LINK_SAMPLE			8.0f
#define LINK_MAX_FLAT		460.0f
#define LINK_MAX_RISE		400.0f
#define LINK_NEAREST		6
#define LINK_MAX_SAMPLES	64
#define LINK_MASK			( MASK_PLAYERSOLID & ~CONTENTS_BODY )	// never players or NPCs (and every entity is out while measuring)
#define LINK_ORIGIN_UP		24.0f		// a standing player's origin above the floor (DEFAULT_MINS_2)

static int		linkPass;
static int		linkTraces;
static qboolean	linkDebug;		// BotLinks_Probe: print what the measuring sees

// the floor under a point: 1 found (*floor), 0 none down to bottom, -1 the start is inside something.
// width: the half width of the box that looks (12 under a waypoint, 4 along the way: a thin wall is not floor)
static int Links_Floor( const vec3_t pos, float top, float bottom, float *floor, float width ) {
	const vec3_t mins = { -width, -width, 0 }, maxs = { width, width, 1 };
	vec3_t a, b;
	VectorSet( a, pos[0], pos[1], top );
	VectorSet( b, pos[0], pos[1], bottom );
	trace_t tr;
	gi.trace( &tr, a, mins, maxs, b, linkPass, LINK_MASK, G2_NOCOLLIDE, 0 );
	linkTraces++;
	if ( tr.startsolid || tr.allsolid ) {
		*floor = top;
		return -1;
	}
	if ( tr.fraction >= 1.0f ) {
		return 0;
	}
	*floor = tr.endpos[2];
	return 1;
}

// a player's box (the bottom a step up, as Bot_ClearWalk) gets from a to b; top: 40 standing, 16 crouching
static qboolean Links_Clear( const vec3_t a, const vec3_t b, float top ) {
	const vec3_t mins = { -15, -15, -LINK_ORIGIN_UP + COOP_MOVE_STEP };
	vec3_t maxs = { 15, 15, 0 };
	maxs[2] = top;
	trace_t tr;
	gi.trace( &tr, a, mins, maxs, b, linkPass, LINK_MASK, G2_NOCOLLIDE, 0 );
	linkTraces++;
	return (qboolean)( !tr.startsolid && !tr.allsolid && tr.fraction >= 1.0f );
}

static qboolean Links_ClearPath( vec3_t *points, int count, float top ) {
	for ( int k = 1; k < count; k++ ) {
		if ( !Links_Clear( points[k - 1], points[k], top ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

// a floor all along a -> b (origins), no step higher than a stair
static qboolean Links_WalkFloor( const vec3_t a, const vec3_t b ) {
	const float flat = (float)sqrt( ( b[0] - a[0] ) * ( b[0] - a[0] ) + ( b[1] - a[1] ) * ( b[1] - a[1] ) );
	const int n = (int)ceil( flat / 16 );
	const float high = ( a[2] > b[2] ? a[2] : b[2] ) - LINK_ORIGIN_UP, low = ( a[2] < b[2] ? a[2] : b[2] ) - LINK_ORIGIN_UP;
	float last = a[2] - LINK_ORIGIN_UP;
	for ( int i = 1; i < n; i++ ) {
		vec3_t at;
		VectorSet( at, a[0] + ( b[0] - a[0] ) * i / n, a[1] + ( b[1] - a[1] ) * i / n, 0 );
		float f;
		if ( Links_Floor( at, high + COOP_MOVE_STEP + 2, low - 8, &f, 4 ) != 1 || fabs( f - last ) > COOP_MOVE_STEP ) {
			return qfalse;
		}
		last = f;
	}
	return (qboolean)( fabs( b[2] - LINK_ORIGIN_UP - last ) <= COOP_MOVE_STEP );
}

typedef struct {
	coopMoveProbe_t	probe;			// a -> b; b -> a is the same with the rise turned round
	vec3_t			takeoffA;		// leaving a: the last floor before the edge
	vec3_t			takeoffB;		// leaving b
	float			lead;			// walking a -> takeoffA
	float			tail;			// walking from the landing to b
	qboolean		edge;			// one edge or gap on the way (else a walk)
} linkMeasure_t;

// What lies between waypoints a and b. qfalse: nothing a player can use (no floor under a waypoint, or more than
// one edge on the way).
static qboolean Links_Measure( const vec3_t a, const vec3_t b, linkMeasure_t *m ) {
	memset( m, 0, sizeof( *m ) );
	float fa, fb;
	if ( Links_Floor( a, a[2] + 8, a[2] - 200, &fa, 12 ) != 1 || Links_Floor( b, b[2] + 8, b[2] - 200, &fb, 12 ) != 1 ) {
		return qfalse;
	}
	const float flat = (float)sqrt( ( b[0] - a[0] ) * ( b[0] - a[0] ) + ( b[1] - a[1] ) * ( b[1] - a[1] ) );
	int n = (int)ceil( flat / LINK_SAMPLE );
	if ( n < 1 ) {
		n = 1;
	}
	if ( n > LINK_MAX_SAMPLES - 1 ) {
		n = LINK_MAX_SAMPLES - 1;
	}
	const float step = flat / n;
	const float high = fa > fb ? fa : fb, low = fa < fb ? fa : fb;
	float f[LINK_MAX_SAMPLES];
	int has[LINK_MAX_SAMPLES];
	vec3_t at[LINK_MAX_SAMPLES];
	for ( int i = 0; i <= n; i++ ) {
		const float t = (float)i / n;
		VectorSet( at[i], a[0] + ( b[0] - a[0] ) * t, a[1] + ( b[1] - a[1] ) * t, 0 );
		if ( i == 0 || i == n ) {
			f[i] = i ? fb : fa;
			has[i] = 1;
			continue;
		}
		has[i] = Links_Floor( at[i], high + COOP_MOVE_STEP + 2, low - 8, &f[i], 4 ) != 0;		// inside a wall: a floor up there
	}
	// the edges: a gap (samples with no floor) or a change of more than a step between two floors
	int events = 0, t = 0, l = n, last = 0;
	float gap = 0;
	for ( int i = 1; i <= n; i++ ) {
		if ( !has[i] ) {
			continue;
		}
		if ( i - last > 1 || fabs( f[i] - f[last] ) > COOP_MOVE_STEP ) {
			events++;
			t = last;
			l = i;
			gap = i - last > 1 ? ( i - last ) * step : 0;
		}
		last = i;
	}
	if ( linkDebug ) {
		char text[1024];
		int len = 0;
		for ( int i = 0; i <= n && len < (int)sizeof( text ) - 16; i++ ) {
			len += Com_sprintf( text + len, sizeof( text ) - len, has[i] ? " %.0f" : " -", f[i] );
		}
		gi.Printf( "BOT: probe: floors %.0f -> %.0f, %d samples of %.1f, %d edges (t %d, l %d, gap %.0f):%s\n", fa, fb, n, step,
			events, t, l, gap, text );
	}
	if ( events > 1 ) {
		return qfalse;			// two edges on one line: a link between waypoints nearer to them would say it
	}
	// the way a player goes, as origins (LINK_ORIGIN_UP above the floor)
	vec3_t path[6];
	int points = 0;
	VectorSet( path[points], a[0], a[1], fa + LINK_ORIGIN_UP ); points++;
	if ( !events ) {
		m->probe.rise = 0;		// no step higher than a stair on the way: level for the rules, whatever the ramp
		m->probe.flat = flat;
		m->probe.gap = 0;
		VectorCopy( path[0], m->takeoffA );
		VectorSet( m->takeoffB, b[0], b[1], fb + LINK_ORIGIN_UP );
	} else {
		m->edge = qtrue;
		m->probe.rise = f[l] - f[t];
		m->probe.flat = ( l - t ) * step;
		m->probe.gap = gap;
		VectorSet( m->takeoffA, at[t][0], at[t][1], f[t] + LINK_ORIGIN_UP );
		VectorSet( m->takeoffB, at[l][0], at[l][1], f[l] + LINK_ORIGIN_UP );
		m->lead = t * step;
		m->tail = ( n - l ) * step;
		// two steps back from the edge on either side (the box is 15 wide), up or down over the lower side
		const int pre = t - 2 > 0 ? t - 2 : 0, post = l + 2 < n ? l + 2 : n;
		const float hi = f[t] > f[l] ? f[t] : f[l];
		VectorSet( path[points], at[pre][0], at[pre][1], f[t] + LINK_ORIGIN_UP ); points++;
		if ( f[l] >= f[t] ) {		// up (or level over a gap): rise on this side, then across at the top
			VectorSet( path[points], at[pre][0], at[pre][1], hi + LINK_ORIGIN_UP ); points++;
			VectorSet( path[points], at[post][0], at[post][1], f[l] + LINK_ORIGIN_UP ); points++;
		} else {					// down: across at the top, then down on the far side
			VectorSet( path[points], at[post][0], at[post][1], hi + LINK_ORIGIN_UP ); points++;
			VectorSet( path[points], at[post][0], at[post][1], f[l] + LINK_ORIGIN_UP ); points++;
		}
	}
	VectorSet( path[points], b[0], b[1], fb + LINK_ORIGIN_UP ); points++;
	m->probe.standClear = Links_ClearPath( path, points, DEFAULT_MAXS_2 ) ? 1 : 0;
	m->probe.crouchClear = m->probe.standClear ? 1 : Links_ClearPath( path, points, CROUCH_MAXS_2 ) ? 1 : 0;
	if ( !events && !m->probe.crouchClear ) {
		// The straight line grazes a door frame or a pillar: try a dogleg through a point beside one of the two
		// waypoints (the way passes a doorway off the line between them). The bot walks to that point first.
		vec3_t side = { -( b[1] - a[1] ) / flat, ( b[0] - a[0] ) / flat, 0 };
		static const float offsets[] = { 16, -16, 32, -32, 48, -48 };
		for ( int end = 0; end < 2 && !m->probe.crouchClear; end++ ) {
			for ( size_t o = 0; o < sizeof( offsets ) / sizeof( offsets[0] ) && !m->probe.crouchClear; o++ ) {
				vec3_t via;
				VectorMA( end ? path[1] : path[0], offsets[o], side, via );
				float fv;
				if ( Links_Floor( via, via[2] - LINK_ORIGIN_UP + COOP_MOVE_STEP + 2, via[2] - LINK_ORIGIN_UP - COOP_MOVE_STEP - 8, &fv, 12 ) != 1 ) {
					continue;
				}
				via[2] = fv + LINK_ORIGIN_UP;
				vec3_t dog[3];
				VectorCopy( path[0], dog[0] );
				VectorCopy( via, dog[1] );
				VectorCopy( path[1], dog[2] );
				const int stand = Links_ClearPath( dog, 3, DEFAULT_MAXS_2 ) ? 1 : 0;
				if ( !stand && !Links_ClearPath( dog, 3, CROUCH_MAXS_2 ) ) {
					continue;
				}
				if ( !Links_WalkFloor( dog[0], dog[1] ) || !Links_WalkFloor( dog[1], dog[2] ) ) {
					continue;
				}
				m->probe.standClear = stand;
				m->probe.crouchClear = 1;
				VectorCopy( via, m->takeoffA );
				VectorCopy( via, m->takeoffB );
				m->probe.flat = Distance( dog[0], dog[1] ) + Distance( dog[1], dog[2] );
				if ( linkDebug ) {
					gi.Printf( "BOT: probe: through %.0f %.0f %.0f beside %s: stand %d\n", via[0], via[1], via[2], end ? "b" : "a", stand );
				}
			}
		}
	}
	if ( linkDebug ) {
		for ( int k = 1; k < points; k++ ) {
			gi.Printf( "BOT: probe: leg %d %.0f %.0f %.0f -> %.0f %.0f %.0f: stand %d crouch %d\n", k, path[k - 1][0], path[k - 1][1],
				path[k - 1][2], path[k][0], path[k][1], path[k][2], Links_Clear( path[k - 1], path[k], DEFAULT_MAXS_2 ),
				Links_Clear( path[k - 1], path[k], CROUCH_MAXS_2 ) );
		}
	}
	return qtrue;
}

// one direction of a measured pair: kind (COOP_LINK_NONE: no link), Force level, cost and takeoff
static coopLinkKind_t Links_Judge( const linkMeasure_t *m, qboolean reverse, int *need, float *cost, vec3_t takeoff ) {
	coopMoveProbe_t probe = m->probe;
	if ( reverse ) {
		probe.rise = -probe.rise;
	}
	*need = 0;
	const coopLinkKind_t kind = CoopMove_Classify( &probe, need );
	if ( kind == COOP_LINK_NONE ) {
		return kind;
	}
	if ( kind == COOP_LINK_JUMP || kind == COOP_LINK_DROP ) {
		*cost = m->lead + m->tail + CoopMove_Cost( kind, probe.flat, probe.rise, *need );
	} else {
		*cost = CoopMove_Cost( kind, m->edge ? m->lead + m->tail + probe.flat : probe.flat, probe.rise, *need );
	}
	// JUMP/DROP: the edge; WALK/CROUCH: the from waypoint, or the point beside the line to walk through
	VectorCopy( reverse ? m->takeoffB : m->takeoffA, takeoff );
	return kind;
}

static int Links_AddMeasured( int from, int to, const linkMeasure_t *m, qboolean reverse ) {
	int need;
	float cost;
	vec3_t takeoff;
	const coopLinkKind_t kind = Links_Judge( m, reverse, &need, &cost, takeoff );
	if ( kind == COOP_LINK_NONE ) {
		return 0;
	}
	return BotLinks_Add( from, to, kind, need, -1, cost, takeoff, 0 ) ? 1 : 0;
}

static byte		pairSeen[LINK_MAX_NODES * LINK_MAX_NODES / 8];

// Only the level's own brushes are measured: every solid entity is out of the world for the moment. Doors: whether
// one lets a player through is the planner's question for every link (plan 1's door rule), asked again on every
// plan. Lifts are ridden (RIDE links). And host and guest measure at different moments, while a guest's replica,
// a train or a cutscene prop may stand elsewhere than on the host: the two tables must be the same.
// qfalse: put them back.
#define LINK_MAX_OUT	1024
static gentity_t	*linkDoors[LINK_MAX_OUT];
static int			linkNumDoors;

static void Links_DoorsOut( qboolean out ) {
	if ( out ) {
		linkNumDoors = 0;
		for ( int i = MAX_CLIENTS; i < globals.num_entities && linkNumDoors < LINK_MAX_OUT; i++ ) {
			gentity_t *ent = &g_entities[i];
			if ( ent->inuse && ent->linked && !ent->client && ( ent->contents & LINK_MASK ) ) {
				gi.unlinkentity( ent );
				linkDoors[linkNumDoors++] = ent;
			}
		}
		return;
	}
	for ( int i = 0; i < linkNumDoors; i++ ) {
		gi.linkentity( linkDoors[i] );
	}
	linkNumDoors = 0;
}

// A lift's top at one of its stops (0 pos1, 1 pos2): the centre, at a standing player's origin height
void BotLinks_MoverTop( const gentity_t *ent, int stop, vec3_t top ) {
	const float *pos = stop ? ent->pos2 : ent->pos1;
	top[0] = ( ent->absmin[0] + ent->absmax[0] ) * 0.5f + pos[0] - ent->currentOrigin[0];
	top[1] = ( ent->absmin[1] + ent->absmax[1] ) * 0.5f + pos[1] - ent->currentOrigin[1];
	top[2] = ent->absmax[2] + pos[2] - ent->currentOrigin[2] + LINK_ORIGIN_UP;
}

// RIDE links: func_door and func_plat lifts (the two stops more than 48 apart in height and less than 16 across:
// a door that slides up has no waypoint on its top), between the nearest waypoint at each stop's top, both ways
static int Links_AddRides( int count, vec3_t *pos ) {
	int made = 0;
	for ( int i = MAX_CLIENTS; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !ent->inuse || !ent->classname || ( ent->flags & FL_TEAMSLAVE )
			|| ( Q_stricmp( ent->classname, "func_door" ) && Q_stricmp( ent->classname, "func_plat" ) ) ) {
			continue;
		}
		const float across = (float)sqrt( ( ent->pos2[0] - ent->pos1[0] ) * ( ent->pos2[0] - ent->pos1[0] )
			+ ( ent->pos2[1] - ent->pos1[1] ) * ( ent->pos2[1] - ent->pos1[1] ) );
		if ( fabs( ent->pos2[2] - ent->pos1[2] ) <= 48 || across >= 16 ) {
			continue;
		}
		int node[2] = { -1, -1 };
		vec3_t top[2];
		for ( int s = 0; s < 2; s++ ) {
			BotLinks_MoverTop( ent, s, top[s] );
			// within 96 of the top's area (a big lift has its waypoints off its centre), at that stop's height +-48
			const float hx = ( ent->absmax[0] - ent->absmin[0] ) * 0.5f, hy = ( ent->absmax[1] - ent->absmin[1] ) * 0.5f;
			float best = 96 * 96;
			for ( int n = 0; n < count; n++ ) {
				const float dx = (float)fabs( pos[n][0] - top[s][0] ) - hx, dy = (float)fabs( pos[n][1] - top[s][1] ) - hy;
				const float d = ( dx > 0 ? dx * dx : 0 ) + ( dy > 0 ? dy * dy : 0 );
				if ( d <= best && fabs( pos[n][2] - top[s][2] ) <= 48 ) {
					best = d;
					node[s] = n;
				}
			}
		}
		if ( node[0] < 0 || node[1] < 0 || node[0] == node[1] ) {
			continue;
		}
		const float flat = (float)sqrt( DistanceHorizontalSquared( pos[node[0]], pos[node[1]] ) ) + fabs( top[1][2] - top[0][2] );
		const float cost = CoopMove_Cost( COOP_LINK_RIDE, flat, top[1][2] - top[0][2], 0 );
		made += BotLinks_Add( node[0], node[1], COOP_LINK_RIDE, 0, i, cost, top[0], 0 ) ? 1 : 0;
		made += BotLinks_Add( node[1], node[0], COOP_LINK_RIDE, 0, i, cost, top[1], 0 ) ? 1 : 0;
	}
	return made;
}

void BotLinks_Build( gentity_t *self ) {
	const int count = navigator.GetNumNodes();
	if ( count == botLinksNodes && !Q_stricmp( botLinksMap, level.mapname ) ) {
		return;
	}
	Q_strncpyz( botLinksMap, level.mapname, sizeof( botLinksMap ) );
	botLinksNodes = count;
	botNumLinks = 0;
	botLinksVersion++;
	if ( count <= 1 || count > LINK_MAX_NODES ) {
		if ( count > LINK_MAX_NODES ) {
			gi.Printf( "BOT: links: %d waypoints, more than the %d measured\n", count, LINK_MAX_NODES );
		}
		return;
	}
	const int start = gi.Milliseconds();
	linkPass = self ? self->s.number : ENTITYNUM_NONE;
	linkTraces = 0;
	const int pieces = Links_Pieces( qfalse, 0 );
	static short piece[LINK_MAX_NODES];
	static vec3_t pos[LINK_MAX_NODES];
	for ( int n = 0; n < count; n++ ) {
		piece[n] = (short)Links_Root( n );
		navigator.GetNodePosition( n, pos[n] );
	}
	memset( pairSeen, 0, sizeof( pairSeen ) );
	Links_DoorsOut( qtrue );
	// candidates: per waypoint, the nearest few of every other piece within reach
	static int near[LINK_MAX_NODES];
	static float nearDist[LINK_MAX_NODES];
	static byte perPiece[LINK_MAX_NODES];
	int pairs = 0, made = 0;
	for ( int i = 0; i < count; i++ ) {
		int found = 0;
		for ( int j = 0; j < count; j++ ) {
			if ( piece[j] == piece[i] || fabs( pos[j][2] - pos[i][2] ) > LINK_MAX_RISE ) {
				continue;
			}
			const float d = DistanceHorizontalSquared( pos[i], pos[j] );
			if ( d > LINK_MAX_FLAT * LINK_MAX_FLAT ) {
				continue;
			}
			// insertion by distance
			int k = found++;
			while ( k > 0 && nearDist[k - 1] > d ) {
				near[k] = near[k - 1];
				nearDist[k] = nearDist[k - 1];
				k--;
			}
			near[k] = j;
			nearDist[k] = d;
		}
		for ( int k = 0; k < found; k++ ) {
			perPiece[piece[near[k]]] = 0;
		}
		for ( int k = 0; k < found; k++ ) {
			const int j = near[k];
			if ( perPiece[piece[j]] >= LINK_NEAREST ) {
				continue;
			}
			perPiece[piece[j]]++;
			const int lo = i < j ? i : j, hi = i < j ? j : i;
			const int bit = lo * LINK_MAX_NODES + hi;
			if ( pairSeen[bit >> 3] & ( 1 << ( bit & 7 ) ) ) {
				continue;
			}
			pairSeen[bit >> 3] |= (byte)( 1 << ( bit & 7 ) );
			pairs++;
			linkMeasure_t m;
			if ( !Links_Measure( pos[lo], pos[hi], &m ) ) {
				continue;
			}
			made += Links_AddMeasured( lo, hi, &m, qfalse );
			made += Links_AddMeasured( hi, lo, &m, qtrue );
		}
	}
	Links_DoorsOut( qfalse );
	const int rides = Links_AddRides( count, pos );
	made += rides;
	const int ms = gi.Milliseconds() - start;
	gi.Printf( "BOT: links: %d measured in %d ms; graph pieces %d, with links %d (no Force) (%d waypoint pairs, %d traces, %d rides)\n",
		made, ms, pieces, Links_Pieces( qtrue, 0 ), pairs, linkTraces, rides );
}

// A player standing off the graph (no clear walk to any waypoint: on a ledge, a deck the NPCs never walk):
// measured now from where it stands to the nearest waypoints within reach. Fills links (from -1) usable at
// forceLevel, nearest first; returns how many.
int BotLinks_FromPoint( gentity_t *self, const vec3_t point, int forceLevel, botLink_t *out, int max ) {
	const int count = navigator.GetNumNodes();
	int near[16];
	float nearDist[16];
	int found = 0;
	for ( int j = 0; j < count; j++ ) {
		vec3_t pos;
		navigator.GetNodePosition( j, pos );
		const float d = DistanceHorizontalSquared( point, pos );
		if ( d > LINK_MAX_FLAT * LINK_MAX_FLAT || fabs( pos[2] - point[2] ) > LINK_MAX_RISE ) {
			continue;
		}
		int k = found < 16 ? found++ : 16;
		if ( k == 16 && nearDist[15] <= d ) {
			continue;
		}
		if ( k == 16 ) {
			k = 15;
		}
		while ( k > 0 && nearDist[k - 1] > d ) {
			near[k] = near[k - 1];
			nearDist[k] = nearDist[k - 1];
			k--;
		}
		near[k] = j;
		nearDist[k] = d;
	}
	linkPass = self ? self->s.number : ENTITYNUM_NONE;
	int made = 0;		// measured against the world as it stands now (lifts where they are): the bot acts on it now
	for ( int k = 0; k < found && made < max; k++ ) {
		vec3_t pos;
		navigator.GetNodePosition( near[k], pos );
		linkMeasure_t m;
		if ( !Links_Measure( point, pos, &m ) ) {
			continue;
		}
		botLink_t *l = &out[made];
		memset( l, 0, sizeof( *l ) );
		int need;
		const coopLinkKind_t kind = Links_Judge( &m, qfalse, &need, &l->cost, l->takeoff );
		if ( kind == COOP_LINK_NONE || !CoopMove_LinkUsable( need, forceLevel, 0, 0 ) ) {
			continue;
		}
		l->from = -1;
		l->to = (short)near[k];
		l->kind = (byte)kind;
		l->needForce = (byte)need;
		l->mover = -1;
		made++;
	}
	// A drop right beside where we stand (into a shaft, off a ledge) and a walk from where we land to a waypoint:
	// the straight line to a waypoint often runs through the wall the drop goes round. Nearest drop per direction.
	float here;
	if ( Links_Floor( point, point[2] + 8, point[2] - 200, &here, 12 ) != 1 ) {
		return made;
	}
	for ( int dir = 0; dir < 16; dir++ ) {
		const float yaw = dir * ( 2 * M_PI / 16 );
		for ( float r = 48; r <= 160; r += 32 ) {
			vec3_t spot, land;
			VectorSet( spot, point[0] + r * cos( yaw ), point[1] + r * sin( yaw ), 0 );
			float f;
			if ( Links_Floor( spot, here + COOP_MOVE_STEP + 2, here - COOP_MOVE_HURT_DROP - 8, &f, 12 ) != 1 || f > here - COOP_MOVE_STEP ) {
				continue;
			}
			VectorSet( land, spot[0], spot[1], f + LINK_ORIGIN_UP );
			linkMeasure_t m;
			int need;
			float dropCost;
			vec3_t edge;
			if ( !Links_Measure( point, land, &m ) ) {
				break;
			}
			const coopLinkKind_t kind = Links_Judge( &m, qfalse, &need, &dropCost, edge );
			if ( kind != COOP_LINK_DROP ) {
				break;			// the nearest lower floor this way is no drop: none further either
			}
			// the nearest waypoint a walk from the landing reaches
			for ( int k = 0; k < found; k++ ) {
				vec3_t pos;
				navigator.GetNodePosition( near[k], pos );
				linkMeasure_t w;
				int wneed;
				float walkCost;
				vec3_t via;
				if ( fabs( pos[2] - land[2] ) > 64 || !Links_Measure( land, pos, &w ) ) {
					continue;
				}
				const coopLinkKind_t walk = Links_Judge( &w, qfalse, &wneed, &walkCost, via );
				if ( walk != COOP_LINK_WALK && walk != COOP_LINK_CROUCH ) {
					continue;
				}
				const float cost = dropCost + walkCost;
				int slot = -1;
				for ( int s = 0; s < made; s++ ) {
					if ( out[s].to == near[k] ) {
						slot = s;
					}
				}
				if ( slot >= 0 && out[slot].cost <= cost ) {
					break;
				}
				if ( slot < 0 ) {
					if ( made >= max ) {
						break;
					}
					slot = made++;
				}
				botLink_t *l = &out[slot];
				memset( l, 0, sizeof( *l ) );
				l->from = -1;
				l->to = (short)near[k];
				l->kind = COOP_LINK_DROP;
				l->mover = -1;
				l->cost = cost;
				VectorCopy( land, l->takeoff );		// a drop from here: first to where we land, then on
				break;
			}
			break;
		}
	}
	return made;
}

// prints what the measuring sees between two waypoints (bot_links <file> <a> <b>)
// (a -1: from where self stands)
void BotLinks_Probe( gentity_t *self, int a, int b ) {
	if ( a < -1 || b < 0 || a >= navigator.GetNumNodes() || b >= navigator.GetNumNodes() || ( a < 0 && !self ) ) {
		return;
	}
	vec3_t pa, pb;
	if ( a < 0 ) {
		VectorCopy( self->currentOrigin, pa );
	} else {
		navigator.GetNodePosition( a, pa );
	}
	navigator.GetNodePosition( b, pb );
	linkPass = self ? self->s.number : ENTITYNUM_NONE;
	linkDebug = qtrue;
	linkMeasure_t m;
	Links_DoorsOut( qtrue );
	const qboolean ok = Links_Measure( pa, pb, &m );
	Links_DoorsOut( qfalse );
	linkDebug = qfalse;
	if ( !ok ) {
		gi.Printf( "BOT: probe %d -> %d: nothing usable\n", a, b );
		return;
	}
	for ( int dir = 0; dir < 2; dir++ ) {
		coopMoveProbe_t p = m.probe;
		if ( dir ) {
			p.rise = -p.rise;
		}
		int need = 0;
		const coopLinkKind_t kind = CoopMove_Classify( &p, &need );
		gi.Printf( "BOT: probe %d -> %d: rise %.0f flat %.0f gap %.0f stand %d crouch %d: %s (Force %d)\n", dir ? b : a, dir ? a : b,
			p.rise, p.flat, p.gap, p.standClear, p.crouchClear, CoopMove_LinkWords( kind ), need );
	}
}

// ---------------------------------------------------------------- the table as JSON lines

void BotLinks_Write( FILE *f ) {
	for ( int i = 0; i < botNumLinks; i++ ) {
		const botLink_t *l = &botLinks[i];
		vec3_t a, b;
		navigator.GetNodePosition( l->from, a );
		navigator.GetNodePosition( l->to, b );
		fprintf( f, "{\"from\":%d,\"to\":%d,\"kind\":\"%s\",\"need\":%d,\"source\":%d,\"mover\":%d,\"cost\":%.0f,"
			"\"takeoff\":[%.0f,%.0f,%.0f],\"ok\":%d,\"fail\":%d,\"a\":[%.0f,%.0f,%.0f],\"b\":[%.0f,%.0f,%.0f]}\n",
			l->from, l->to, CoopMove_LinkWords( (coopLinkKind_t)l->kind ), l->needForce, l->source, l->mover, l->cost,
			l->takeoff[0], l->takeoff[1], l->takeoff[2], l->ok, l->fail, a[0], a[1], a[2], b[0], b[1], b[2] );
	}
}
