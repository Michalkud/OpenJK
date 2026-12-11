#include "g_headers.h"
#include "g_local.h"
#include "g_navigator.h"
#include "g_coop.h"
#include "g_coop_botlinks.h"
#include "../../code/coop/coop_path.h"
#include <vector>

// Reaching the partner (coop): a guide line on the floor to it, and a jump to its side.
//
//   coop_findpartner           the line on/off (default key H). Each machine finds and draws its own: the shortest
//                              route over the level's waypoints (the NPCs' navigator) from one we can walk to
//                              straight to one next to the partner, the string pulled tight, dropped onto the
//                              floor. Again twice a second; a straight line when there is no nav data or no route.
//                              cgame draws it (cg_view.cpp CG_CoopPathDraw). Nothing goes over the network.
//   coop_findpartnerDebug 1    a log line per route (waypoints, length, how each piece is checked, ends)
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

#define PATH_STATE_OFF			0
#define PATH_STATE_NOPARTNER	1
#define PATH_STATE_NEAR			2		// close enough: nothing drawn
#define PATH_STATE_NAV			3		// over the waypoints
#define PATH_STATE_STRAIGHT		4		// no nav data or no route: straight at it
#define PATH_STATE_DEAD			5		// our player is dead (the respawn brings it to the partner)
static const char *pathStateNames[] = { "off", "no partner", "near", "route", "straight", "dead" };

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

// a trace that a door does not stop (the route goes through doors: they open as we come)
static void G_CoopPathTrace( trace_t *tr, const vec3_t a, const vec3_t mins, const vec3_t maxs, const vec3_t b, int mask ) {
	int pass = ENTITYNUM_NONE;
	for ( int i = 0; i < 3; i++ ) {
		gi.trace( tr, a, mins, maxs, b, pass, mask, G2_NOCOLLIDE, 0 );
		if ( tr->fraction >= 1.0f || tr->startsolid || !G_EntIsDoor( tr->entityNum ) ) {
			return;
		}
		pass = tr->entityNum;		// (a second door: the next pass sees it, a third stops us)
	}
}

// a walk from a to b in a straight line: the box gets through (steps allowed) and there is floor all the way (no
// corner cut over a pit), every 32 units
static qboolean G_CoopPathWalk( const vec3_t a, const vec3_t b ) {
	const int mask = ( MASK_PLAYERSOLID & ~CONTENTS_BODY );
	trace_t tr;
	vec3_t mins;
	VectorCopy( playerMins, mins );
	mins[2] += STEPSIZE;
	G_CoopPathTrace( &tr, a, mins, playerMaxs, b, mask );
	if ( tr.fraction < 0.98f || tr.allsolid ) {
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
			return qfalse;
		}
	}
	return qtrue;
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

static int G_CoopPathCompute( gentity_t *self, gentity_t *partner, int *why ) {
	vec3_t from, to;
	VectorCopy( self->currentOrigin, from );
	VectorCopy( partner->currentOrigin, to );
	const int t0 = gi.Milliseconds();
	const int numNodes = navigator.GetNumNodes();
	// the links between the pieces the NPCs' graph leaves apart (drops, jumps our Force allows, lifts, crouch
	// passages: g_coop_botlinks.cpp, measured once per level in a few ms)
	const int force = self->client ? self->client->ps.forcePowerLevel[FP_LEVITATION] : 0;
	std::vector<float> pos( numNodes * 3 ), linkCost;
	std::vector<int> first( numNodes + 1 ), linkTo;
	int navLinks = 0;
	for ( int i = 0; i < numNodes; i++ ) {
		navigator.GetNodePosition( i, &pos[i * 3] );
		navLinks += navigator.GetNodeNumEdges( i );
	}
	if ( navLinks ) {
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

	static float way[PATH_MAX_NODES + 2][3];
	static int wayNode[PATH_MAX_NODES + 2];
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
	const int wps = n - 2;
	if ( numRoute ) {
		// the string pulled tight; then which point is which waypoint again (for the checks below)
		float pulled[PATH_MAX_NODES + 2][3];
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
	const int state = numRoute ? PATH_STATE_NAV : PATH_STATE_STRAIGHT;
	G_CoopPathFloor( way, n );
	gPath.seq++;

	// the log: a route unlike the last one logged (debug 1), every route (debug 2)
	static int lastSig = -1;
	const int sig = state * 1000003 + wps * 1009 + n * 101 + (int)( CoopPath_Length( way, n ) / 64.0f );
	if ( G_CoopPathDebug()->integer > 1 || ( G_CoopPathDebug()->integer && sig != lastSig ) ) {
		lastSig = sig;
		// each piece: a straight walk the traces pass, else a link of the waypoint graph (a jump, a lift, a door the
		// trace saw shut), else neither
		int clear = 0, links = 0, bad = 0;
		for ( int i = 1; i < n; i++ ) {
			if ( G_CoopPathWalk( way[i - 1], way[i] ) ) {
				clear++;
			} else if ( wayNode[i - 1] >= 0 && wayNode[i] >= 0 && ( navigator.NodesAreNeighbors( wayNode[i - 1], wayNode[i] )
				|| BotLinks_Find( wayNode[i - 1], wayNode[i] ) ) ) {
				links++;
			} else {
				bad++;
			}
		}
		gi.Printf( "COOP: findpartner %s%s nodes=%d links=%d (extra %d) starts=%d goals=%d expanded=%d wps=%d pieces=%d clear=%d links=%d bad=%d"
			" len=%.0f straight=%.0f straightClear=%d floorPts=%d first=(%.0f %.0f %.0f) last=(%.0f %.0f %.0f) ms=%d\n",
			pathStateNames[state], *why == 1 ? " (no nav)" : *why == 2 ? " (no route)" : *why == 3 ? " (nav pending)" : "",
			numNodes, (int)linkTo.size(), extra, numStarts, numGoals, expanded, wps, n - 1, clear, links, bad,
			CoopPath_Length( way, n ), Distance( from, to ), (int)G_CoopPathWalk( from, to ), gPath.numPts,
			gPath.pts[0][0], gPath.pts[0][1], gPath.pts[0][2],
			gPath.pts[gPath.numPts - 1][0], gPath.pts[gPath.numPts - 1][1], gPath.pts[gPath.numPts - 1][2],
			gi.Milliseconds() - t0 );
		if ( G_CoopPathDebug()->integer > 1 ) {
			for ( int i = 0; i < n; i++ ) {
				gi.Printf( "COOP: findpartner  %d: (%.0f %.0f %.0f) node %d\n", i, way[i][0], way[i][1], way[i][2], wayNode[i] );
			}
		}
	}
	return state;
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
	}
}

// G_RunFrame
void G_CoopPathFrame( void ) {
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

// cgame: the floor points to draw (0: nothing), *kind PATH_STATE_NAV or PATH_STATE_STRAIGHT, *seq a new set
int G_CoopPathPoints( const float ( **pts )[3], int *straight, int *seq ) {
	*pts = (const float ( * )[3])gPath.pts;
	*straight = ( gPath.state == PATH_STATE_STRAIGHT );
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
