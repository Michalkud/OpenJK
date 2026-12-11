#pragma once
// The way to the partner (coop_findpartner): the shortest route over the level's waypoints and the dashes that
// draw it on the floor. Each machine finds and draws its own, nothing goes over the network. Pure module: no
// engine headers (unit tested), compiled into the JK2 game DLL (g_coop_path.cpp, cg_view.cpp).

#define COOP_PATH_MAX_EXPAND	8192	// A* pops at most this many waypoints (a JK2 map has a few hundred to ~2000)

// the waypoint graph, as flat arrays: node n's links are to[first[n]] .. to[first[n + 1] - 1]
typedef struct {
	int				numNodes;
	const float		( *pos )[3];
	const int		*first;			// numNodes + 1 entries
	const int		*to;
	const float		*cost;			// per link; NULL: the distance between the two nodes
} coopPathGraph_t;

// a way onto the graph (a waypoint near us) or off it (one near the partner), and what that piece costs
typedef struct {
	int		node;
	float	cost;
} coopPathEnd_t;

// A* from the best of starts to the best of goals (entry and exit costs count). Writes the nodes in order to
// out (at most maxOut: a longer route is no route), *total gets the whole cost. 0: no route within maxExpand
// pops. *expanded (may be NULL) gets the pops it took.
int		CoopPath_Find( const coopPathGraph_t *g, const coopPathEnd_t *starts, int numStarts,
			const coopPathEnd_t *goals, int numGoals, int maxExpand, int *out, int maxOut, float *total, int *expanded );

// a straight walk from a to b is possible (traces): the caller's test for CoopPath_Pull
typedef int ( *coopPathClear_t )( void *ctx, const float a[3], const float b[3] );

// pulls the string: drops points the walk can go past (from each kept point, the farthest of the next lookahead
// points it reaches straight). keep[i] != 0 (may be NULL) never goes. Returns the new count, the first and the
// last point always stay.
int		CoopPath_Pull( float ( *pts )[3], int n, const int *keep, int lookahead, coopPathClear_t clear, void *ctx );

float	CoopPath_Length( const float ( *pts )[3], int n );

// where the polyline is at distance s from its start (clamped to its ends), and its direction there (unit)
void	CoopPath_At( const float ( *pts )[3], int n, float s, float out[3], float dir[3] );

// the dashes that draw the polyline from distance `from` to `to`: dash long, gap between them, shifted on by phase
// (0 .. dash + gap; a growing phase moves them toward the end). Each dash is two points, a bend inside a dash is
// cut there. Returns the count (at most maxDashes).
int		CoopPath_Dashes( const float ( *pts )[3], int n, float from, float to, float dash, float gap, float phase,
			float ( *out )[2][3], int maxDashes );
