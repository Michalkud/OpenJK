#include "g_headers.h"
#include "g_local.h"
#include "g_navigator.h"
#include "g_coop.h"
#include "g_coop_botlinks.h"
#include "../../code/coop/coop_path.h"
#include "../../code/coop/coop_navmesh.h"
#include <vector>

// Reaching the partner (coop): a guide line on the floor to it, and a jump to its side.
//
//   coop_findpartner           the line on/off (default key H). Each machine finds and draws its own, again twice a
//                              second, dropped onto the floor; cgame draws it (cg_view.cpp CG_CoopPathDraw). Nothing
//                              goes over the network. The way it takes, the first that works of:
//                              - the level's navigation mesh (g_coop_nav.cpp: Recast & Detour over the collision
//                                world, the player's box kept off the walls, doors open): the real walkable way;
//                              - the old route over the waypoints (the NPCs' navigator plus the bot's links: drops,
//                                jumps, lifts) when every piece of it is a walk or such a link (a lift, a jump the
//                                mesh does not have), or while the mesh is still being built;
//                              - as far as the mesh gets toward the partner, marked (another colour, a cross at its
//                                end): the partner is somewhere the mesh does not reach from here;
//                              - the old route anyway when the mesh has nothing under one of us (on a lift, in the air);
//                              - straight at the partner only when a walk gets there, else a short stub toward it
//                                to the first wall. Never a line through a wall.
//   coop_findpartnerDebug 1    a log line per route (where it came from, mesh and waypoint details, the pieces)
//   coop_findpartnerCheck      the route checked: old (waypoints) and new, each cut into 64-unit pieces walked with
//                              the player's box; [<x y z> <x y z> | sample <pairs> [seed]] (see the function)
//   coop_topartner             our player next to the partner (default key J), placed as a respawn places it
//                              (G_CoopTeleportNear: a free spot, never onto it, nobody telefragged)

extern CNavigator	navigator;
extern vec3_t		playerMins, playerMaxs;
extern bool			in_camera;
extern qboolean		G_EntIsDoor( int entityNum );
extern qboolean		NAV_PathsPending( void );
extern qboolean		player_locked;

#define PATH_REFRESH_MS		500			// twice a second
#define PATH_NEAR_DIST		128.0f		// the partner this near (and about level with us): no line
#define PATH_NEAR_HEIGHT	64.0f
#define PATH_END_NODES		8			// waypoints tried at each end
#define PATH_END_RANGE		1024.0f		// ...this near at most
#define PATH_MAX_NODES		512			// waypoints on a route
#define PATH_MAX_DRAW		768			// floor points drawn
#define PATH_FLOOR_STEP		24.0f		// a floor point every this far (more on a very long route)
#define PATH_FLOOR_ABOVE	4.0f		// the line this far over the floor
#define PATH_PULL_LOOK		6			// string pulling: this many points ahead
#define PATH_STUB_LEN		160.0f		// no route: this far toward the partner at most

#define PATH_STATE_OFF			0
#define PATH_STATE_NOPARTNER	1
#define PATH_STATE_NEAR			2		// close enough: nothing drawn
#define PATH_STATE_NAV			3		// over the waypoints
#define PATH_STATE_STRAIGHT		4		// no nav data or no route: straight at it
#define PATH_STATE_DEAD			5		// our player is dead (the respawn brings it to the partner)
#define PATH_STATE_MESH			6		// over the navigation mesh
#define PATH_STATE_PARTIAL		7		// as far as the mesh gets (the partner is where it does not reach)
static const char *pathStateNames[] = { "off", "no partner", "near", "route", "straight", "dead", "mesh route", "reachable part" };

static struct {
	qboolean	on;
	int			state;
	int			nextTime;
	int			why;				// PATH_STATE_STRAIGHT: 1 no nav data, 2 no route
	float		pts[PATH_MAX_DRAW][3];
	int			numPts;
	int			seq;				// a new set of points
} gPath;

static cvar_t *coop_findpartnerDebug;

static cvar_t *G_CoopPathDebug( void ) {
	if ( !coop_findpartnerDebug ) {
		coop_findpartnerDebug = gi.cvar( "coop_findpartnerDebug", "0", 0 );
	}
	return coop_findpartnerDebug;
}

// ---------------------------------------------------------------- traces

// a trace that a door does not stop (the route goes through doors: they open as we come), nor a player or an NPC
// (they move). Each one it meets is made not solid for the next try (both halves of a double door, a door inside
// the box at the start too), then solid again. Use a mask with CONTENTS_BODY: the engine clips every entity that
// is no brush model (a crate, a console, a barrel) as a body box, so without it those would not stop the trace.
#define PATH_TRACE_DOORS	8
static void G_CoopPathTrace( trace_t *tr, const vec3_t a, const vec3_t mins, const vec3_t maxs, const vec3_t b, int mask ) {
	gentity_t *opened[PATH_TRACE_DOORS];
	int contents[PATH_TRACE_DOORS];
	int numOpened = 0;
	for ( ;; ) {
		gi.trace( tr, a, mins, maxs, b, ENTITYNUM_NONE, mask, G2_NOCOLLIDE, 0 );
		if ( ( tr->fraction >= 1.0f && !tr->startsolid ) || tr->entityNum < 0 || tr->entityNum >= ENTITYNUM_WORLD
			|| numOpened == PATH_TRACE_DOORS ) {
			break;
		}
		const gentity_t *hit = &g_entities[tr->entityNum];
		if ( !G_EntIsDoor( tr->entityNum ) && !hit->client && !hit->NPC ) {
			break;
		}
		gentity_t *door = &g_entities[tr->entityNum];
		opened[numOpened] = door;
		contents[numOpened++] = door->contents;
		door->contents = 0;
	}
	while ( numOpened-- > 0 ) {
		opened[numOpened]->contents = contents[numOpened];
	}
}

// a walk from a to b in a straight line: the box gets through (steps allowed) and there is floor all the way (no
// corner cut over a pit), every 32 units
// why the last walk failed (the check's log): 1 the box hit something (ent, fraction, start solid), 2 no floor at
static struct {
	int		kind, ent, startSolid;
	float	frac;
	vec3_t	at;
} walkWhy;

static qboolean G_CoopPathWalkBox( const vec3_t a, const vec3_t b, qboolean crouch ) {
	const int mask = MASK_PLAYERSOLID;
	trace_t tr;
	vec3_t mins, maxs;
	VectorCopy( playerMins, mins );
	mins[2] += STEPSIZE;
	VectorCopy( playerMaxs, maxs );
	if ( crouch ) {
		maxs[2] = CROUCH_MAXS_2;
	}
	G_CoopPathTrace( &tr, a, mins, maxs, b, mask );
	if ( tr.fraction < 0.98f || tr.allsolid ) {
		walkWhy.kind = 1;
		walkWhy.ent = tr.entityNum;
		walkWhy.startSolid = tr.startsolid;
		walkWhy.frac = tr.fraction;
		VectorCopy( tr.endpos, walkWhy.at );
		return qfalse;
	}
	const float flat = (float)sqrt( DistanceHorizontalSquared( a, b ) );
	int n = (int)ceil( flat / 32.0f );
	n = n < 1 ? 1 : n > 64 ? 64 : n;
	const vec3_t fmins = { -8, -8, 0 }, fmaxs = { 8, 8, 1 };
	for ( int k = 1; k <= n; k++ ) {
		vec3_t at, down;
		VectorSubtract( b, a, at );
		VectorMA( a, (float)k / n, at, at );
		VectorCopy( at, down );
		down[2] -= 96 - playerMins[2];
		gi.trace( &tr, at, fmins, fmaxs, down, ENTITYNUM_NONE, mask | MASK_WATER, G2_NOCOLLIDE, 0 );
		if ( tr.fraction >= 1.0f && !tr.startsolid ) {
			walkWhy.kind = 2;
			VectorCopy( at, walkWhy.at );
			return qfalse;
		}
	}
	return qtrue;
}

static qboolean G_CoopPathWalk( const vec3_t a, const vec3_t b ) {
	return G_CoopPathWalkBox( a, b, qfalse );
}

static qboolean G_CoopPathWalkCrouch( const vec3_t a, const vec3_t b ) {		// (a crawlway: the mesh has those)
	return G_CoopPathWalkBox( a, b, qtrue );
}

#define PATH_PULL_WALKS		400			// string pulling: at most this many walk checks a route (a very long one stays
										// partly as the waypoints have it)
static int G_CoopPathClear( void *ctx, const float a[3], const float b[3] ) {
	int *budget = (int *)ctx;
	if ( --*budget < 0 ) {
		return 0;
	}
	return G_CoopPathWalk( a, b );
}

// ---------------------------------------------------------------- the route

// the waypoints near org that a straight walk reaches, with the walk's length (a waypoint on another floor counts
// as farther: the stairs to it are)
static int G_CoopPathEnds( const vec3_t org, coopPathEnd_t *out ) {
	const int count = navigator.GetNumNodes();
	int near[PATH_END_NODES * 2];
	float nearDist[PATH_END_NODES * 2];
	int numNear = 0;
	for ( int i = 0; i < count; i++ ) {
		vec3_t pos;
		navigator.GetNodePosition( i, pos );
		const float dz = pos[2] - org[2];
		const float d = DistanceSquared( pos, org ) + 8.0f * dz * dz;
		if ( d > PATH_END_RANGE * PATH_END_RANGE ) {
			continue;
		}
		const qboolean full = (qboolean)( numNear == PATH_END_NODES * 2 );	// (before the count goes up: the last slot is set then)
		if ( full && d >= nearDist[PATH_END_NODES * 2 - 1] ) {
			continue;
		}
		int k = full ? PATH_END_NODES * 2 - 1 : numNear++;
		for ( ; k > 0 && nearDist[k - 1] > d; k-- ) {
			near[k] = near[k - 1];
			nearDist[k] = nearDist[k - 1];
		}
		near[k] = i;
		nearDist[k] = d;
	}
	int n = 0;
	for ( int i = 0; i < numNear && n < PATH_END_NODES; i++ ) {
		vec3_t pos;
		navigator.GetNodePosition( near[i], pos );
		if ( G_CoopPathWalk( org, pos ) ) {
			out[n].node = near[i];
			out[n].cost = Distance( org, pos );
			n++;
		}
	}
	for ( int i = 0; i < numNear && i < 2 && !n; i++ ) {
		// none a straight walk reaches (a bend, a ledge): the nearest anyway, dearer, so the rest of the way is still
		// round the walls (the first or last piece may not be)
		vec3_t pos;
		navigator.GetNodePosition( near[i], pos );
		out[n].node = near[i];
		out[n].cost = 2.0f * Distance( org, pos ) + 256.0f;
		n++;
	}
	return n;
}

static void G_CoopPathAdd( const vec3_t p ) {
	if ( gPath.numPts < PATH_MAX_DRAW ) {
		VectorCopy( p, gPath.pts[gPath.numPts] );
		gPath.numPts++;
	}
}

// the route's points dropped onto the floor, a point every step
static void G_CoopPathFloor( const float ( *way )[3], int n ) {
	const float len = CoopPath_Length( way, n );
	float step = PATH_FLOOR_STEP;
	if ( len / step > PATH_MAX_DRAW - 2 ) {
		step = len / ( PATH_MAX_DRAW - 2 );
	}
	gPath.numPts = 0;
	const int samples = (int)( len / step ) + 1;
	for ( int k = 0; k <= samples; k++ ) {
		float s = k * step;
		if ( s > len ) {
			s = len;
		}
		vec3_t at, dir, top, down;
		CoopPath_At( way, n, s, at, dir );
		VectorCopy( at, top );
		top[2] += 8;
		VectorCopy( at, down );
		down[2] -= 128 - playerMins[2];
		trace_t tr;
		gi.trace( &tr, top, vec3_origin, vec3_origin, down, ENTITYNUM_NONE, MASK_SOLID | MASK_WATER, G2_NOCOLLIDE, 0 );
		if ( tr.startsolid || tr.fraction >= 1.0f ) {
			at[2] += playerMins[2] + PATH_FLOOR_ABOVE;		// in a closed door or over a drop: where a player's feet would be
		} else {
			VectorCopy( tr.endpos, at );
			at[2] += PATH_FLOOR_ABOVE;
		}
		G_CoopPathAdd( at );
		if ( s >= len ) {
			break;
		}
	}
}

// ---------------------------------------------------------------- the old route: over the waypoints

// the shortest route over the waypoint graph (and the bot's links between its pieces), the string pulled tight.
// way gets us, the waypoints, the partner (origins), wayNode each point's waypoint (-1: us, the partner). Returns
// the count; *found 0: no route (way is then the two ends), *why 1 no nav data, 2 no route, 3 nav not ready yet.
typedef struct {
	int		numNodes, numLinks, extra, starts, goals, expanded, wps;
} pathOldInfo_t;

static int G_CoopPathOld( gentity_t *self, const vec3_t from, const vec3_t to, float ( *way )[3], int *wayNode,
	int *found, int *why, pathOldInfo_t *info ) {
	const int numNodes = navigator.GetNumNodes();
	// the links between the pieces the NPCs' graph leaves apart (drops, jumps our Force allows, lifts, crouch
	// passages: g_coop_botlinks.cpp, measured once per level in a few ms)
	const int force = self && self->client ? self->client->ps.forcePowerLevel[FP_LEVITATION] : 0;
	std::vector<float> pos( numNodes * 3 + 3 ), linkCost;
	std::vector<int> first( numNodes + 1 ), linkTo;
	int navLinks = 0;
	for ( int i = 0; i < numNodes; i++ ) {
		navigator.GetNodePosition( i, &pos[i * 3] );
		navLinks += navigator.GetNodeNumEdges( i );
	}
	if ( navLinks && self ) {
		BotLinks_Build( self );		// (not on a graph with no links yet: it keeps its table for the level)
	}
	int extra = 0;
	for ( int i = 0; i < numNodes; i++ ) {
		first[i] = (int)linkTo.size();
		const int edges = navigator.GetNodeNumEdges( i );
		for ( int e = 0; e < edges; e++ ) {
			const int other = navigator.GetNodeEdge( i, e );
			if ( other >= 0 && other < numNodes && other != i ) {
				linkTo.push_back( other );
				linkCost.push_back( Distance( &pos[i * 3], &pos[other * 3] ) );
			}
		}
		int idx[32];
		const int numExtra = navLinks ? BotLinks_From( i, idx, 32 ) : 0;
		for ( int k = 0; k < numExtra; k++ ) {
			const botLink_t *l = BotLinks_At( idx[k] );
			if ( !l || l->to < 0 || l->to >= numNodes || l->needForce > force || l->fail > l->ok + 2 ) {
				continue;
			}
			const float d = Distance( &pos[i * 3], &pos[l->to * 3] );
			float c = ( l->cost > d ? l->cost : d ) + 64.0f;		// a jump or a lift: a walk is better
			if ( l->kind == COOP_LINK_DROP && pos[i * 3 + 2] - pos[l->to * 3 + 2] > COOP_MOVE_SAFE_DROP ) {
				c += 512.0f;		// a drop that hurts (up to COOP_MOVE_HURT_DROP): only when nothing else gets there
			}
			linkTo.push_back( l->to );
			linkCost.push_back( c );
			extra++;
		}
	}
	first[numNodes] = (int)linkTo.size();

	int route[PATH_MAX_NODES];
	int numRoute = 0, numStarts = 0, numGoals = 0, expanded = 0;
	float cost = 0.0f;
	if ( !navLinks ) {
		*why = NAV_PathsPending() ? 3 : 1;		// no nav data, or not yet (a first start works the links out a little later)
	} else {
		coopPathEnd_t starts[PATH_END_NODES], goals[PATH_END_NODES];
		numStarts = G_CoopPathEnds( from, starts );
		numGoals = G_CoopPathEnds( to, goals );
		coopPathGraph_t g;
		g.numNodes = numNodes;
		g.pos = (const float ( * )[3])pos.data();
		g.first = first.data();
		g.to = linkTo.data();
		g.cost = linkCost.data();
		numRoute = CoopPath_Find( &g, starts, numStarts, goals, numGoals, COOP_PATH_MAX_EXPAND, route, PATH_MAX_NODES,
			&cost, &expanded );
		*why = numRoute ? 0 : 2;
	}
	// the polyline: us, the waypoints, the partner
	int n = 0;
	VectorCopy( from, way[n] );
	wayNode[n++] = -1;
	for ( int i = 0; i < numRoute; i++ ) {
		VectorCopy( &pos[route[i] * 3], way[n] );
		wayNode[n++] = route[i];
	}
	VectorCopy( to, way[n] );
	wayNode[n++] = -1;
	if ( info ) {
		info->numNodes = numNodes;
		info->numLinks = (int)linkTo.size();
		info->extra = extra;
		info->starts = numStarts;
		info->goals = numGoals;
		info->expanded = expanded;
		info->wps = n - 2;
	}
	if ( numRoute ) {
		// the string pulled tight; then which point is which waypoint again (for the checks)
		static float pulled[PATH_MAX_NODES + 2][3];
		memcpy( pulled, way, sizeof( float ) * 3 * n );
		int budget = PATH_PULL_WALKS;
		const int m = CoopPath_Pull( pulled, n, NULL, PATH_PULL_LOOK, G_CoopPathClear, &budget );
		int j = 0;
		for ( int i = 0; i < m; i++ ) {
			while ( j < n && !VectorCompare( way[j], pulled[i] ) ) {
				j++;
			}
			wayNode[i] = j < n ? wayNode[j] : -1;
			VectorCopy( pulled[i], way[i] );
		}
		n = m;
	}
	*found = numRoute > 0;
	return n;
}

// each piece of a route: a straight walk the traces pass, else a link of the waypoint graph (a jump, a lift, a door
// the trace saw shut), else neither (through a wall, over a pit)
static void G_CoopPathClassify( const float ( *way )[3], const int *wayNode, int n, int *clear, int *links, int *bad ) {
	*clear = *links = *bad = 0;
	for ( int i = 1; i < n; i++ ) {
		if ( G_CoopPathWalk( way[i - 1], way[i] ) || G_CoopPathWalkCrouch( way[i - 1], way[i] ) ) {
			( *clear )++;
		} else if ( wayNode && wayNode[i - 1] >= 0 && wayNode[i] >= 0 && ( navigator.NodesAreNeighbors( wayNode[i - 1], wayNode[i] )
			|| BotLinks_Find( wayNode[i - 1], wayNode[i] ) ) ) {
			( *links )++;
		} else {
			( *bad )++;
		}
	}
}

// ---------------------------------------------------------------- the new route: over the navigation mesh

// the way over the level's navigation mesh (g_coop_nav.cpp): its corners as origins (the mesh is at the feet)
static int G_CoopPathMesh( coopNavMesh_t *mesh, const vec3_t from, const vec3_t to, float ( *way )[3], unsigned char *areas,
	int max, coopNavPathInfo_t *info ) {
	vec3_t a, b;
	VectorCopy( from, a );
	VectorCopy( to, b );
	a[2] += playerMins[2];
	b[2] += playerMins[2];
	const int n = CoopNav_FindPath( mesh, a, b, way, areas, max, info );
	for ( int i = 0; i < n; i++ ) {
		way[i][2] -= playerMins[2];
	}
	return n;
}

// no route at all: straight at the partner if a walk gets there, else only a short way toward it, to where the
// first wall stops the box (never a line through a wall)
static int G_CoopPathStub( const vec3_t from, const vec3_t to, float ( *way )[3] ) {
	VectorCopy( from, way[0] );
	if ( G_CoopPathWalk( from, to ) ) {
		VectorCopy( to, way[1] );
		return 2;
	}
	vec3_t dir, end, mins;
	VectorSubtract( to, from, dir );
	dir[2] = 0;
	const float len = VectorNormalize( dir );
	VectorMA( from, len < PATH_STUB_LEN ? len : PATH_STUB_LEN, dir, end );
	VectorCopy( playerMins, mins );
	mins[2] += STEPSIZE;
	trace_t tr;
	G_CoopPathTrace( &tr, from, mins, playerMaxs, end, MASK_PLAYERSOLID );
	if ( tr.startsolid || tr.allsolid ) {
		VectorCopy( from, tr.endpos );
	}
	if ( Distance( from, tr.endpos ) < 24.0f ) {
		VectorMA( from, 24.0f, dir, tr.endpos );		// (an arrow's worth: which way the partner is)
	}
	VectorCopy( tr.endpos, way[1] );
	return 2;
}

// the route as the line shows it: over the mesh when it gets there; else the old waypoint route when every piece of
// it is a walk or a link; else as far as the mesh gets (marked); else the old route anyway (the mesh has nothing
// under one of us: a lift, a jump), else straight only where a walk gets through. Returns PATH_STATE_*.
#define ROUTE_SRC_MESH		0
#define ROUTE_SRC_OLD		1
#define ROUTE_SRC_PARTIAL	2
#define ROUTE_SRC_OLDANY	3
#define ROUTE_SRC_STUB		4
#define ROUTE_SRC_NOMESH	5		// no mesh (building, off, failed): the old route as it always was
static const char *routeSrcNames[] = { "mesh", "waypoints (mesh does not connect)", "mesh, partial", "waypoints (off mesh)", "stub",
	"waypoints (no mesh)" };

typedef struct {
	int					src;
	int					why;
	coopNavPathInfo_t	mesh;
	int					meshState;
	pathOldInfo_t		old;
	int					oldTried, oldFound, oldClear, oldLinks, oldBad;
} pathRoute_t;

static int G_CoopPathRoute( gentity_t *self, const vec3_t from, const vec3_t to, float ( *way )[3], int *wayNode, int max,
	int *count, pathRoute_t *r ) {
	memset( r, 0, sizeof( *r ) );
	static float oldWay[PATH_MAX_NODES + 2][3];
	static int oldNode[PATH_MAX_NODES + 2];
	coopNavMesh_t *mesh = G_CoopNavMesh( &r->meshState );
	int n = 0;
	if ( mesh ) {
		static unsigned char areas[PATH_MAX_DRAW];
		n = G_CoopPathMesh( mesh, from, to, way, areas, max < PATH_MAX_DRAW ? max : PATH_MAX_DRAW, &r->mesh );
		for ( int i = 0; i < n; i++ ) {
			wayNode[i] = -1;
		}
		*count = n;
		if ( r->mesh.status == COOPNAV_PATH_FULL && n >= 2 ) {
			r->src = ROUTE_SRC_MESH;
			return PATH_STATE_MESH;
		}
	}
	r->oldTried = 1;
	const int m = G_CoopPathOld( self, from, to, oldWay, oldNode, &r->oldFound, &r->why, &r->old );
	if ( r->oldFound ) {
		G_CoopPathClassify( oldWay, oldNode, m, &r->oldClear, &r->oldLinks, &r->oldBad );
	}
	const int partial = mesh && r->mesh.status == COOPNAV_PATH_PARTIAL && n >= 2;
	if ( r->oldFound && m <= max && ( !mesh || !r->oldBad || !partial ) ) {
		memcpy( way, oldWay, sizeof( float ) * 3 * m );
		memcpy( wayNode, oldNode, sizeof( int ) * m );
		*count = m;
		r->src = !mesh ? ROUTE_SRC_NOMESH : r->oldBad ? ROUTE_SRC_OLDANY : ROUTE_SRC_OLD;
		return PATH_STATE_NAV;
	}
	if ( partial ) {
		r->src = ROUTE_SRC_PARTIAL;
		return PATH_STATE_PARTIAL;
	}
	r->src = ROUTE_SRC_STUB;
	wayNode[0] = wayNode[1] = -1;
	*count = G_CoopPathStub( from, to, way );
	return PATH_STATE_STRAIGHT;
}

// the check: a route cut into pieces of PATH_CHECK_PIECE at most, each a box walk (standing or crouched) the traces
// pass, floor under it
#define PATH_CHECK_PIECE	64.0f
static char metricWhy[128];
static void G_CoopPathMetric( const float ( *way )[3], int n, int *pieces, int *clear, vec3_t firstBad ) {
	metricWhy[0] = 0;
	*pieces = *clear = 0;
	int bad = 0;
	for ( int i = 1; i < n; i++ ) {
		const float len = Distance( way[i - 1], way[i] );
		const int k = len > 0.0f ? (int)ceil( len / PATH_CHECK_PIECE ) : 0;
		for ( int j = 0; j < k; j++ ) {
			vec3_t a, b, d;
			VectorSubtract( way[i], way[i - 1], d );
			VectorMA( way[i - 1], (float)j / k, d, a );
			VectorMA( way[i - 1], (float)( j + 1 ) / k, d, b );
			( *pieces )++;
			if ( G_CoopPathWalk( a, b ) ) {
				( *clear )++;
			} else {
				const int why = walkWhy.kind, ent = walkWhy.ent, ss = walkWhy.startSolid;
				const float frac = walkWhy.frac;
				vec3_t at;
				VectorCopy( walkWhy.at, at );
				if ( G_CoopPathWalkCrouch( a, b ) ) {
					( *clear )++;
				} else if ( !bad++ && firstBad ) {
					VectorCopy( a, firstBad );
					if ( why == 2 ) {
						Com_sprintf( metricWhy, sizeof( metricWhy ), " no floor at (%.0f %.0f %.0f)", at[0], at[1], at[2] );
					} else {
						const gentity_t *he = ent >= 0 && ent < ENTITYNUM_WORLD ? &g_entities[ent] : NULL;
						Com_sprintf( metricWhy, sizeof( metricWhy ), " box hit ent %d %s%s frac %.2f at (%.0f %.0f %.0f) to (%.0f %.0f %.0f)",
							ent, he && he->classname ? he->classname : "world", ss ? " startsolid" : "", frac, at[0], at[1], at[2],
							b[0], b[1], b[2] );
					}
				}
			}
		}
	}
}

static int G_CoopPathCompute( gentity_t *self, gentity_t *partner, int *why ) {
	vec3_t from, to;
	VectorCopy( self->currentOrigin, from );
	VectorCopy( partner->currentOrigin, to );
	const int t0 = gi.Milliseconds();
	static float way[PATH_MAX_DRAW][3];
	static int wayNode[PATH_MAX_DRAW];
	pathRoute_t r;
	int n = 0;
	const int state = G_CoopPathRoute( self, from, to, way, wayNode, PATH_MAX_DRAW, &n, &r );
	*why = state == PATH_STATE_STRAIGHT ? ( r.why ? r.why : 2 ) : 0;
	G_CoopPathFloor( way, n );
	gPath.seq++;

	// the log: a route unlike the last one logged (debug 1), every route (debug 2)
	static int lastSig = -1;
	const int sig = state * 1000003 + r.src * 30011 + n * 101 + (int)( CoopPath_Length( way, n ) / 64.0f );
	if ( G_CoopPathDebug()->integer > 1 || ( G_CoopPathDebug()->integer && sig != lastSig ) ) {
		lastSig = sig;
		int clear = 0, links = 0, bad = 0;
		G_CoopPathClassify( way, wayNode, n, &clear, &links, &bad );
		gi.Printf( "COOP: findpartner %s via %s: mesh %s status=%d polys=%d pieces=%d/%d; old tried=%d found=%d clear=%d links=%d bad=%d"
			" (nodes=%d links=%d extra=%d starts=%d goals=%d wps=%d); line pieces=%d clear=%d links=%d bad=%d len=%.0f straight=%.0f"
			" floorPts=%d first=(%.0f %.0f %.0f) last=(%.0f %.0f %.0f) ms=%d\n",
			pathStateNames[state], routeSrcNames[r.src], G_CoopNavStateName(), r.mesh.status, r.mesh.polys, r.mesh.startComp,
			r.mesh.goalComp, r.oldTried, r.oldFound, r.oldClear, r.oldLinks, r.oldBad, r.old.numNodes, r.old.numLinks, r.old.extra,
			r.old.starts, r.old.goals, r.old.wps, n - 1, clear, links, bad, CoopPath_Length( way, n ), Distance( from, to ),
			gPath.numPts, gPath.pts[0][0], gPath.pts[0][1], gPath.pts[0][2], gPath.pts[gPath.numPts - 1][0],
			gPath.pts[gPath.numPts - 1][1], gPath.pts[gPath.numPts - 1][2], gi.Milliseconds() - t0 );
		if ( G_CoopPathDebug()->integer > 1 ) {
			for ( int i = 0; i < n; i++ ) {
				gi.Printf( "COOP: findpartner  %d: (%.0f %.0f %.0f) node %d\n", i, way[i][0], way[i][1], way[i][2], wayNode[i] );
			}
		}
	}
	return state;
}

// ---------------------------------------------------------------- coop_findpartnerCheck

// a standing spot at a waypoint: its floor, an origin above it (0: none)
static qboolean G_CoopPathStandAt( const vec3_t p, vec3_t org ) {
	vec3_t top, down;
	VectorCopy( p, top );
	top[2] += 16;
	VectorCopy( p, down );
	down[2] -= 256;
	trace_t tr;
	gi.trace( &tr, top, playerMins, playerMaxs, down, ENTITYNUM_NONE, MASK_PLAYERSOLID & ~CONTENTS_BODY, G2_NOCOLLIDE, 0 );
	if ( tr.startsolid || tr.allsolid || tr.fraction >= 1.0f ) {
		return qfalse;
	}
	VectorCopy( tr.endpos, org );
	return qtrue;
}

static void G_CoopPathCheckPrintWay( const char *what, const float ( *way )[3], int n ) {
	for ( int i = 1; i < n; i++ ) {
		gi.Printf( "COOP: pathcheck   %s %d: (%.0f %.0f %.0f) -> (%.0f %.0f %.0f) len %.0f %s\n", what, i, way[i - 1][0], way[i - 1][1],
			way[i - 1][2], way[i][0], way[i][1], way[i][2], Distance( way[i - 1], way[i] ),
			G_CoopPathWalk( way[i - 1], way[i] ) ? "clear" : G_CoopPathWalkCrouch( way[i - 1], way[i] ) ? "clear crouched" : "BLOCKED" );
	}
}

// console: coop_findpartnerCheck [<x y z> <x y z> | sample <pairs> [seed]]: the guide line's route between us and the
// partner (or two spots, origins; or pairs of waypoints at random), the old one (waypoints, else straight) and the
// new one (the mesh first), each cut into pieces of 64 checked with the player's box: walkable, floor under it
static void G_CoopPathCheckPair( gentity_t *self, const vec3_t from, const vec3_t to, int verbose, int *tot ) {
	static float oldWay[PATH_MAX_NODES + 2][3], newWay[PATH_MAX_DRAW][3];
	static int oldNode[PATH_MAX_NODES + 2], newNode[PATH_MAX_DRAW];
	int found = 0, why = 0;
	const int t0 = gi.Milliseconds();
	int on = G_CoopPathOld( self, from, to, oldWay, oldNode, &found, &why, NULL );
	if ( !found ) {
		VectorCopy( from, oldWay[0] );		// (the old line: straight at it)
		VectorCopy( to, oldWay[1] );
		on = 2;
	}
	const int t1 = gi.Milliseconds();
	pathRoute_t r;
	int nn = 0;
	const int state = G_CoopPathRoute( self, from, to, newWay, newNode, PATH_MAX_DRAW, &nn, &r );
	const int t2 = gi.Milliseconds();
	int op, oc, np, nc;
	vec3_t ob = { 0, 0, 0 }, nb = { 0, 0, 0 };
	G_CoopPathMetric( oldWay, on, &op, &oc, ob );
	char oldWhy[128];
	Q_strncpyz( oldWhy, metricWhy, sizeof( oldWhy ) );
	G_CoopPathMetric( newWay, nn, &np, &nc, nb );
	gi.Printf( "COOP: pathcheck (%.0f %.0f %.0f) -> (%.0f %.0f %.0f) dist %.0f | old %s len %.0f pieces %d clear %d (%.0f%%)%s"
		" | new %s via %s len %.0f pieces %d clear %d (%.0f%%)%s | mesh status %d pieces %d/%d | ms old %d new %d\n",
		from[0], from[1], from[2], to[0], to[1], to[2], Distance( from, to ), found ? "route" : "straight", CoopPath_Length( oldWay, on ),
		op, oc, op ? 100.0f * oc / op : 100.0f, oc < op ? va( " firstBlocked (%.0f %.0f %.0f)%s", ob[0], ob[1], ob[2], oldWhy ) : "",
		pathStateNames[state], routeSrcNames[r.src], CoopPath_Length( newWay, nn ), np, nc, np ? 100.0f * nc / np : 100.0f,
		nc < np ? va( " firstBlocked (%.0f %.0f %.0f)%s", nb[0], nb[1], nb[2], metricWhy ) : "", r.mesh.status, r.mesh.startComp, r.mesh.goalComp,
		t1 - t0, t2 - t1 );
	if ( verbose ) {
		G_CoopPathCheckPrintWay( "old", oldWay, on );
		G_CoopPathCheckPrintWay( "new", newWay, nn );
	}
	tot[0]++;
	tot[1] += op;
	tot[2] += oc;
	tot[3] += np;
	tot[4] += nc;
	tot[5] += found;
	tot[6 + r.src]++;
	tot[12] += oc == op;
	tot[13] += nc == np;
	tot[14] += t1 - t0;
	tot[15] += t2 - t1;
}

void G_CoopFindPartnerCheck_f( void ) {
	G_CoopPathDebug();
	gentity_t *self = G_PlayerNum( 0 );
	if ( !self || !self->client ) {
		gi.Printf( "coop_findpartnerCheck: no player\n" );
		return;
	}
	const int tw = gi.Milliseconds();
	coopNavMesh_t *mesh = G_CoopNavMeshWait();
	gi.Printf( "COOP: pathcheck %s: mesh %s (waited %d ms), polys %d pieces %d, as %s\n", level.mapname, G_CoopNavStateName(),
		gi.Milliseconds() - tw, CoopNav_MeshPolys( mesh ), CoopNav_MeshComponents( mesh ), g_coopMode == COOP_MODE_SOLO ? "solo"
		: g_coopMode == COOP_MODE_GUEST ? "guest" : "host" );
	int tot[16];
	memset( tot, 0, sizeof( tot ) );
	if ( gi.argc() >= 7 ) {
		vec3_t from, to;
		for ( int k = 0; k < 3; k++ ) {
			from[k] = atof( gi.argv( 1 + k ) );
			to[k] = atof( gi.argv( 4 + k ) );
		}
		G_CoopPathCheckPair( self, from, to, 1, tot );
	} else if ( gi.argc() >= 2 && !Q_stricmp( gi.argv( 1 ), "sample" ) ) {
		const int pairs = gi.argc() >= 3 ? atoi( gi.argv( 2 ) ) : 100;
		unsigned seed = gi.argc() >= 4 ? (unsigned)atoi( gi.argv( 3 ) ) : 12345u;
		const int numNodes = navigator.GetNumNodes();
		const qboolean onMesh = numNodes < 2 || ( gi.argc() >= 5 && !Q_stricmp( gi.argv( 4 ), "mesh" ) ) ? qtrue : qfalse;
		if ( onMesh && !mesh ) {
			gi.Printf( "COOP: pathcheck: no waypoints and no mesh to sample\n" );
			return;
		}
		gi.Printf( "COOP: pathcheck: sampling %s\n", onMesh ? "spots on the mesh" : "waypoints" );
		for ( int i = 0, tries = 0; i < pairs && tries < pairs * 20; tries++ ) {
			vec3_t pa, pb, from, to;
			int a = 0, b = 1;
			if ( onMesh ) {
				// (spots on the mesh are feet: up to the player's origin)
				if ( !CoopNav_RandomPoint( mesh, &seed, pa ) || !CoopNav_RandomPoint( mesh, &seed, pb ) ) {
					continue;
				}
				pa[2] -= playerMins[2];
				pb[2] -= playerMins[2];
			} else {
				seed = seed * 1103515245u + 12345u;
				a = (int)( ( seed >> 8 ) % (unsigned)numNodes );
				seed = seed * 1103515245u + 12345u;
				b = (int)( ( seed >> 8 ) % (unsigned)numNodes );
				navigator.GetNodePosition( a, pa );
				navigator.GetNodePosition( b, pb );
			}
			const float d = Distance( pa, pb );
			if ( a == b || d < 256.0f || d > 3072.0f || !G_CoopPathStandAt( pa, from ) || !G_CoopPathStandAt( pb, to ) ) {
				continue;
			}
			G_CoopPathCheckPair( self, from, to, 0, tot );
			i++;
		}
	} else {
		gentity_t *partner = G_PlayerNum( 1 );
		if ( !partner || !G_CoopPartnerInWorld() ) {
			gi.Printf( "COOP: pathcheck: no partner (give two spots, or sample)\n" );
			return;
		}
		G_CoopPathCheckPair( self, self->currentOrigin, partner->currentOrigin, 1, tot );
	}
	gi.Printf( "COOP: pathcheck total %s pairs %d | old pieces %d clear %d (%.1f%%) routes %d allClear %d ms %d | new pieces %d clear %d"
		" (%.1f%%) allClear %d ms %d via mesh %d waypoints %d partial %d waypointsAny %d stub %d noMesh %d\n", level.mapname, tot[0],
		tot[1], tot[2], tot[1] ? 100.0f * tot[2] / tot[1] : 0.0f, tot[5], tot[12], tot[14], tot[3], tot[4],
		tot[3] ? 100.0f * tot[4] / tot[3] : 0.0f, tot[13], tot[15], tot[6], tot[7], tot[8], tot[9], tot[10], tot[11] );
}

// a change of what the line shows: a log line, and a word on screen when the line is not what was asked for
static void G_CoopPathSetState( int state, int why ) {
	if ( state == gPath.state && why == gPath.why ) {
		return;
	}
	gPath.state = state;
	gPath.why = why;
	gi.Printf( "COOP: findpartner: %s%s\n", pathStateNames[state], state != PATH_STATE_STRAIGHT ? ""
		: why == 1 ? " (no nav data)" : why == 3 ? " (nav links not made yet)" : " (no route over the waypoints)" );
	if ( state == PATH_STATE_NOPARTNER ) {
		G_CoopCenterPrint( "Partner neni v levelu" );
	} else if ( state == PATH_STATE_STRAIGHT && why != 3 ) {
		G_CoopCenterPrint( why == 1 ? "Mapa nema navigaci: primy smer k partnerovi" : "Cesta nenalezena: primy smer k partnerovi" );
	} else if ( state == PATH_STATE_PARTIAL ) {
		G_CoopCenterPrint( "Cesta nenalezena: ukazuji kam se da dojit" );
	}
}

// G_RunFrame
void G_CoopPathFrame( void ) {
	G_CoopNavFrame( (qboolean)( g_coopMode != COOP_MODE_SOLO || G_CoopNavViewOn() || G_CoopBotOn() ) );	// (the mesh: built in co-op, for the bot)
	if ( !gPath.on ) {
		return;
	}
	if ( g_coopMode == COOP_MODE_SOLO ) {
		gPath.on = qfalse;
		gPath.numPts = 0;
		return;
	}
	if ( in_camera ) {
		return;		// not drawn in a cutscene: the route again once it is over
	}
	if ( level.time < gPath.nextTime && level.time >= gPath.nextTime - PATH_REFRESH_MS * 4 ) {
		return;
	}
	gPath.nextTime = level.time + PATH_REFRESH_MS;
	gentity_t *self = G_PlayerNum( 0 );
	gentity_t *partner = G_PlayerNum( 1 );
	if ( !partner || !G_CoopPartnerInWorld() ) {
		gPath.numPts = 0;
		G_CoopPathSetState( PATH_STATE_NOPARTNER, 0 );
		return;
	}
	if ( !self || self->health <= 0 ) {
		gPath.numPts = 0;
		G_CoopPathSetState( PATH_STATE_DEAD, 0 );
		return;
	}
	if ( DistanceHorizontalSquared( self->currentOrigin, partner->currentOrigin ) < PATH_NEAR_DIST * PATH_NEAR_DIST
		&& fabsf( self->currentOrigin[2] - partner->currentOrigin[2] ) < PATH_NEAR_HEIGHT ) {
		gPath.numPts = 0;
		G_CoopPathSetState( PATH_STATE_NEAR, 0 );
		return;
	}
	int why = 0;
	const int state = G_CoopPathCompute( self, partner, &why );
	G_CoopPathSetState( state, why );
}

// cgame: the floor points to draw (0: nothing), *kind 0 a route, 1 straight (no route), 2 only the reachable part,
// *seq a new set
extern int G_CoopBotPlanPoints( const float ( **pts )[3], int *seq );
int G_CoopPathPoints( const float ( **pts )[3], int *kind, int *seq ) {
	const int plan = G_CoopBotPlanPoints( pts, seq );	// bot_showPlan: the line is the bot's plan
	if ( plan >= 0 ) {
		*kind = 0;
		return in_camera ? 0 : plan;
	}
	*pts = (const float ( * )[3])gPath.pts;
	*kind = gPath.state == PATH_STATE_STRAIGHT ? 1 : gPath.state == PATH_STATE_PARTIAL ? 2 : 0;
	*seq = gPath.seq;
	return ( gPath.on && g_coopMode != COOP_MODE_SOLO && !in_camera ) ? gPath.numPts : 0;
}

void G_CoopPathInit( void ) {		// G_CoopInitGame: a new level starts with the line as it was (on stays on)
	gPath.numPts = 0;
	gPath.nextTime = 0;
	gPath.state = PATH_STATE_OFF;
	gPath.why = 0;
}

// console: coop_findpartner
void G_CoopFindPartner_f( void ) {
	G_CoopPathDebug();
	if ( g_coopMode == COOP_MODE_SOLO ) {
		gi.Printf( "coop_findpartner: only in co-op\n" );
		return;
	}
	gPath.on = (qboolean)!gPath.on;
	gPath.numPts = 0;
	gPath.nextTime = 0;		// at once
	gPath.state = PATH_STATE_OFF;
	gPath.why = 0;
	gi.Printf( "COOP: findpartner %s\n", gPath.on ? "on" : "off" );
	G_CoopCenterPrint( gPath.on ? "Cesta k partnerovi: ZAP" : "Cesta k partnerovi: VYP" );
}

// ---------------------------------------------------------------- coop_topartner

// console: coop_topartner, our player next to the partner (a trap door shut between us: kejim_base)
void G_CoopToPartner_f( void ) {
	static int lastTime = -1000000;
	const char *why = NULL;
	vec3_t spot;
	gentity_t *self = G_PlayerNum( 0 );
	gentity_t *partner = G_PlayerNum( 1 );
	if ( g_coopMode == COOP_MODE_SOLO ) {
		gi.Printf( "coop_topartner: only in co-op\n" );
		return;
	}
	if ( !partner || !G_CoopPartnerInWorld() ) {
		why = "Partner neni v levelu";
	} else if ( in_camera ) {
		why = "Ne behem filmu";
	} else if ( !self || !self->client || self->health <= 0 ) {
		why = "Jsi mrtvy";
	} else if ( partner->health <= 0 ) {
		why = "Partner je mrtvy";
	} else if ( ( self->client->ps.eFlags & EF_LOCKED_TO_WEAPON ) || self->owner
		|| ( self->client->ps.viewEntity > 0 && self->client->ps.viewEntity < ENTITYNUM_WORLD ) ) {
		why = "Nejdriv opust zbran nebo kameru";		// an emplaced gun, a turret, a droid's view
	} else if ( player_locked ) {
		why = "Ted se nemuzes hnout";				// a script holds us (SET_PLAYER_LOCKED, the guest's too)
	} else if ( self->client->ps.saberLockTime > level.time ) {
		why = "Ne behem souboje mecu";				// a saber lock
	} else if ( self->client->NPC_class == CLASS_ATST ) {
		why = "Nejdriv vystup z AT-ST";
	} else if ( level.time >= lastTime && level.time < lastTime + 2000 ) {
		why = "Pockej chvili";						// one move every 2 s
	} else if ( !G_CoopFindSpotNear( self, partner->currentOrigin, spot ) ) {
		why = "Vedle partnera neni bezpecne misto";	// in the air, in a hurting place, in a wall: not onto it
	}
	if ( why ) {
		gi.Printf( "COOP: topartner refused: %s\n", why );
		G_CoopCenterPrint( why );
		return;
	}
	vec3_t org;
	VectorCopy( partner->currentOrigin, org );
	gi.Printf( "COOP: topartner from (%.0f %.0f %.0f) to the partner at (%.0f %.0f %.0f), spot (%.0f %.0f %.0f)\n",
		self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2], org[0], org[1], org[2], spot[0], spot[1], spot[2] );
	lastTime = level.time;
	G_CoopTeleportNear( self, org );		// finds that free spot again (the same search, the same frame)
	gPath.nextTime = 0;		// the line at once
}
