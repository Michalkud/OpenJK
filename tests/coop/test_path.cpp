#include "coop_test.h"
#include "coop_path.h"
#include <math.h>
#include <vector>

// A small graph built from node positions and two-way links
struct TestGraph {
	std::vector<float>	pos;		// 3 per node
	std::vector<std::pair<int, int>> links;
	std::vector<int>	first, to;
	coopPathGraph_t		g;
	int Add( float x, float y, float z = 0.0f ) {
		pos.push_back( x ); pos.push_back( y ); pos.push_back( z );
		return (int)pos.size() / 3 - 1;
	}
	void Link( int a, int b ) { links.push_back( { a, b } ); links.push_back( { b, a } ); }
	const coopPathGraph_t *Build() {
		const int n = (int)pos.size() / 3;
		first.assign( n + 1, 0 );
		to.clear();
		for ( int k = 0; k < n; k++ ) {
			first[k] = (int)to.size();
			for ( auto &l : links ) {
				if ( l.first == k ) {
					to.push_back( l.second );
				}
			}
		}
		first[n] = (int)to.size();
		g.numNodes = n;
		g.pos = (const float ( * )[3])pos.data();
		g.first = first.data();
		g.to = to.data();
		g.cost = NULL;
		return &g;
	}
};

// A wall between x = 0 and x = 100 (y from -50 up to 200): the way goes round its end at y = 250, not the short
// link-less hop across. The route is the waypoints in order.
COOP_TEST( path_goes_round_a_wall ) {
	TestGraph t;
	const int a = t.Add( -50, 0 ), up1 = t.Add( -50, 250 ), up2 = t.Add( 150, 250 ), b = t.Add( 150, 0 );
	t.Link( a, up1 ); t.Link( up1, up2 ); t.Link( up2, b );
	const coopPathGraph_t *g = t.Build();
	coopPathEnd_t s = { a, 10.0f }, e = { b, 20.0f };
	int out[16], exp = 0;
	float total = 0.0f;
	const int n = CoopPath_Find( g, &s, 1, &e, 1, COOP_PATH_MAX_EXPAND, out, 16, &total, &exp );
	CHECK_EQ( n, 4 );
	CHECK_EQ( out[0], a ); CHECK_EQ( out[1], up1 ); CHECK_EQ( out[2], up2 ); CHECK_EQ( out[3], b );
	CHECK( fabsf( total - ( 10 + 250 + 200 + 250 + 20 ) ) < 0.01f );
	CHECK( exp > 0 );
}

// two ways, the shorter one wins
COOP_TEST( path_takes_the_shorter_way ) {
	TestGraph t;
	const int a = t.Add( 0, 0 ), longWay = t.Add( 0, 500 ), shortWay = t.Add( 100, 50 ), b = t.Add( 200, 0 );
	t.Link( a, longWay ); t.Link( longWay, b ); t.Link( a, shortWay ); t.Link( shortWay, b );
	const coopPathGraph_t *g = t.Build();
	coopPathEnd_t s = { a, 0 }, e = { b, 0 };
	int out[16];
	float total;
	CHECK_EQ( CoopPath_Find( g, &s, 1, &e, 1, COOP_PATH_MAX_EXPAND, out, 16, &total, NULL ), 3 );
	CHECK_EQ( out[1], shortWay );
}

// the partner in a part of the map no link reaches: no route
COOP_TEST( path_none_between_parts ) {
	TestGraph t;
	const int a = t.Add( 0, 0 ), a2 = t.Add( 100, 0 ), b = t.Add( 300, 0 ), b2 = t.Add( 400, 0 );
	t.Link( a, a2 ); t.Link( b, b2 );
	const coopPathGraph_t *g = t.Build();
	coopPathEnd_t s = { a, 0 }, e = { b2, 0 };
	int out[16];
	float total = 5.0f;
	CHECK_EQ( CoopPath_Find( g, &s, 1, &e, 1, COOP_PATH_MAX_EXPAND, out, 16, &total, NULL ), 0 );
	CHECK_EQ( (int)total, 0 );
}

// several waypoints near us and near the partner: the entry and exit costs count with the way between
COOP_TEST( path_best_of_several_ends ) {
	TestGraph t;
	const int s1 = t.Add( 0, 0 ), s2 = t.Add( 0, 100 ), m = t.Add( 500, 100 ), g1 = t.Add( 1000, 100 ), g2 = t.Add( 1000, 0 );
	t.Link( s1, m ); t.Link( s2, m ); t.Link( m, g1 ); t.Link( m, g2 );
	const coopPathGraph_t *g = t.Build();
	// s1 is nearer us but its way to m is longer by ~10; s2's entry costs 50 more: s1 wins
	coopPathEnd_t starts[2] = { { s1, 10 }, { s2, 60 } };
	// g2 is the one the partner stands next to, g1 behind a wall (a long exit)
	coopPathEnd_t goals[2] = { { g1, 400 }, { g2, 20 } };
	int out[16];
	float total;
	const int n = CoopPath_Find( g, starts, 2, goals, 2, COOP_PATH_MAX_EXPAND, out, 16, &total, NULL );
	CHECK_EQ( n, 3 );
	CHECK_EQ( out[0], s1 );
	CHECK_EQ( out[1], m );
	CHECK_EQ( out[2], g2 );
	// we stand on the goal's own waypoint: a route of one node
	coopPathEnd_t same = { m, 0 }, sameGoal = { m, 5 };
	CHECK_EQ( CoopPath_Find( g, &same, 1, &sameGoal, 1, COOP_PATH_MAX_EXPAND, out, 16, &total, NULL ), 1 );
	CHECK_EQ( out[0], m );
}

// the caps: a route longer than out holds is no route; the search stops after maxExpand pops
COOP_TEST( path_caps ) {
	TestGraph t;
	int prev = t.Add( 0, 0 );
	for ( int i = 1; i < 100; i++ ) {
		const int k = t.Add( i * 50.0f, 0 );
		t.Link( prev, k );
		prev = k;
	}
	const coopPathGraph_t *g = t.Build();
	coopPathEnd_t s = { 0, 0 }, e = { 99, 0 };
	int out[128];
	float total;
	CHECK_EQ( CoopPath_Find( g, &s, 1, &e, 1, COOP_PATH_MAX_EXPAND, out, 128, &total, NULL ), 100 );
	CHECK_EQ( CoopPath_Find( g, &s, 1, &e, 1, COOP_PATH_MAX_EXPAND, out, 50, &total, NULL ), 0 );
	int exp = 0;
	CHECK_EQ( CoopPath_Find( g, &s, 1, &e, 1, 20, out, 128, &total, &exp ), 0 );
	CHECK( exp <= 21 );
	// bad input: nothing, no crash
	coopPathEnd_t bad = { 500, 0 };
	CHECK_EQ( CoopPath_Find( g, &bad, 1, &e, 1, COOP_PATH_MAX_EXPAND, out, 128, &total, NULL ), 0 );
	CHECK_EQ( CoopPath_Find( g, &s, 1, &bad, 1, COOP_PATH_MAX_EXPAND, out, 128, &total, NULL ), 0 );
}

// A* explores toward the partner: on a long line with a branch away from it, few pops
COOP_TEST( path_astar_is_directed ) {
	TestGraph t;
	int prev = t.Add( 0, 0 );
	const int start = prev;
	for ( int i = 1; i <= 50; i++ ) {			// toward the goal
		const int k = t.Add( i * 50.0f, 0 );
		t.Link( prev, k );
		prev = k;
	}
	const int goal = prev;
	prev = start;
	for ( int i = 1; i <= 500; i++ ) {			// a long dead end the other way
		const int k = t.Add( -i * 50.0f, 0 );
		t.Link( prev, k );
		prev = k;
	}
	const coopPathGraph_t *g = t.Build();
	coopPathEnd_t s = { start, 0 }, e = { goal, 0 };
	int out[128], exp = 0;
	float total;
	CHECK_EQ( CoopPath_Find( g, &s, 1, &e, 1, COOP_PATH_MAX_EXPAND, out, 128, &total, &exp ), 51 );
	CHECK( exp < 60 );
}

// string pulling: the clear test says which straight walks are possible
static int ClearNoWallAtY( void *ctx, const float a[3], const float b[3] ) {
	// a wall on x = 50 for y < 100: a walk that crosses x = 50 below y = 100 is blocked
	(void)ctx;
	if ( ( a[0] - 50 ) * ( b[0] - 50 ) >= 0 ) {
		return 1;
	}
	const float t = ( 50 - a[0] ) / ( b[0] - a[0] );
	const float y = a[1] + t * ( b[1] - a[1] );
	return y >= 100;
}

COOP_TEST( path_pull_drops_needless_points ) {
	// a zigzag round the wall's end: (0,0) (0,50) (0,120) (50,130) (100,120) (100,50) (100,0)
	float pts[7][3] = { { 0, 0, 0 }, { 0, 50, 0 }, { 0, 120, 0 }, { 50, 130, 0 }, { 100, 120, 0 }, { 100, 50, 0 }, { 100, 0, 0 } };
	const int n = CoopPath_Pull( pts, 7, NULL, 8, ClearNoWallAtY, NULL );
	// (0,0) -> (50,130) -> (100,0): round the wall's end, the walk never crosses it
	CHECK_EQ( n, 3 );
	CHECK_EQ( (int)pts[1][0], 50 );
	CHECK_EQ( (int)pts[1][1], 130 );
	CHECK_EQ( (int)pts[0][1], 0 );
	CHECK_EQ( (int)pts[n - 1][0], 100 );
	CHECK_EQ( (int)pts[n - 1][1], 0 );
	for ( int i = 1; i < n; i++ ) {
		CHECK( ClearNoWallAtY( NULL, pts[i - 1], pts[i] ) );
	}
	// a kept point stays
	float pts2[3][3] = { { 0, 0, 0 }, { 10, 0, 0 }, { 20, 0, 0 } };
	int keep[3] = { 0, 1, 0 };
	CHECK_EQ( CoopPath_Pull( pts2, 3, keep, 8, ClearNoWallAtY, NULL ), 3 );
	CHECK_EQ( CoopPath_Pull( pts2, 3, NULL, 8, ClearNoWallAtY, NULL ), 2 );
}

COOP_TEST( path_dashes_follow_the_line ) {
	const float pts[3][3] = { { 0, 0, 0 }, { 100, 0, 0 }, { 100, 100, 0 } };
	CHECK( fabsf( CoopPath_Length( pts, 3 ) - 200 ) < 0.01f );
	float at[3], dir[3];
	CoopPath_At( pts, 3, 150, at, dir );
	CHECK( fabsf( at[0] - 100 ) < 0.01f && fabsf( at[1] - 50 ) < 0.01f );
	CHECK( fabsf( dir[1] - 1 ) < 0.01f );
	CoopPath_At( pts, 3, 999, at, dir );
	CHECK( fabsf( at[1] - 100 ) < 0.01f );
	float dashes[64][2][3];
	// 20 long, 20 gap, no phase: [0,20] [40,60] [80,100] [120,140] [160,180] (the one at 80 ends on the bend)
	int n = CoopPath_Dashes( pts, 3, 0, 200, 20, 20, 0, dashes, 64 );
	CHECK_EQ( n, 5 );
	float covered = 0;
	for ( int i = 0; i < n; i++ ) {
		const float dx = dashes[i][1][0] - dashes[i][0][0], dy = dashes[i][1][1] - dashes[i][0][1];
		covered += sqrtf( dx * dx + dy * dy );
	}
	CHECK( fabsf( covered - 100 ) < 0.1f );
	// a phase of 30 moves them on: [−10,10]→[0,10], [30,50], [70,90], [110,130], [150,170], [190,200]; the one at 90..110
	// is not there (a gap); none crosses the bend in one piece
	n = CoopPath_Dashes( pts, 3, 0, 200, 20, 20, 30, dashes, 64 );
	CHECK_EQ( n, 6 );
	CHECK( fabsf( dashes[0][0][0] ) < 0.01f && fabsf( dashes[0][1][0] - 10 ) < 0.01f );
	// a dash over the bend is two pieces: phase 90 → [90,110] = (90,0)-(100,0) + (100,0)-(100,10)
	n = CoopPath_Dashes( pts, 3, 85, 115, 20, 20, 90, dashes, 64 );
	CHECK_EQ( n, 2 );
	CHECK( fabsf( dashes[0][0][0] - 90 ) < 0.01f && fabsf( dashes[1][1][1] - 10 ) < 0.01f );
	// only a window of the line, and the cap
	n = CoopPath_Dashes( pts, 3, 0, 60, 20, 20, 0, dashes, 64 );
	CHECK_EQ( n, 2 );
	CHECK_EQ( CoopPath_Dashes( pts, 3, 0, 200, 20, 20, 0, dashes, 3 ), 3 );
	CHECK_EQ( CoopPath_Dashes( pts, 1, 0, 200, 20, 20, 0, dashes, 64 ), 0 );
}
