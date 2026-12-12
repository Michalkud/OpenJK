#include "coop_test.h"
#include "coop_navgeom.h"
#include "coop_navmesh.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

// ---------------------------------------------------------------- helpers

static void Cross( const float *a, const float *b, const float *c, float *n ) {
	const float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
	n[0] = e1[1] * e2[2] - e1[2] * e2[1];
	n[1] = e1[2] * e2[0] - e1[0] * e2[2];
	n[2] = e1[0] * e2[1] - e1[1] * e2[0];
}

static void BoxPlanes( const float mins[3], const float maxs[3], std::vector<coopNavPlane_t> &planes ) {
	for ( int axis = 0; axis < 3; axis++ ) {
		coopNavPlane_t p;
		memset( &p, 0, sizeof( p ) );
		p.n[axis] = 1.0f;
		p.d = maxs[axis];
		planes.push_back( p );
		p.n[axis] = -1.0f;
		p.d = -mins[axis];
		planes.push_back( p );
	}
}

// a level of boxes (world model only, no BSP tree: nothing counts as buried)
struct TestLevel {
	coopNavBsp_t bsp;
	TestLevel() {
		coopNavModel_t m;
		memset( &m, 0, sizeof( m ) );
		bsp.models.push_back( m );
	}
	void Box( float x0, float y0, float z0, float x1, float y1, float z1, int contents = COOPNAV_CONTENTS_SOLID ) {
		const float mins[3] = { x0, y0, z0 }, maxs[3] = { x1, y1, z1 };
		std::vector<coopNavPlane_t> planes;
		BoxPlanes( mins, maxs, planes );
		coopNavBrush_t b;
		b.firstSide = (int)bsp.sidePlanes.size();
		b.numSides = (int)planes.size();
		b.contents = contents;
		for ( size_t i = 0; i < planes.size(); i++ ) {
			bsp.sidePlanes.push_back( (int)bsp.planes.size() );
			bsp.planes.push_back( planes[i] );
		}
		bsp.brushes.push_back( b );
		bsp.models[0].numBrushes = (int)bsp.brushes.size();
	}
};

static float PathLen( const float ( *p )[3], int n ) {
	float len = 0;
	for ( int i = 1; i < n; i++ ) {
		len += sqrtf( ( p[i][0] - p[i - 1][0] ) * ( p[i][0] - p[i - 1][0] ) + ( p[i][1] - p[i - 1][1] ) * ( p[i][1] - p[i - 1][1] )
			+ ( p[i][2] - p[i - 1][2] ) * ( p[i][2] - p[i - 1][2] ) );
	}
	return len;
}

static coopNavMesh_t *BuildMesh( TestLevel &lvl, coopNavBuilt_t *keep = NULL ) {
	coopNavConfig_t cfg;
	CoopNav_DefaultConfig( &cfg );
	cfg.threads = 2;
	coopNavBuilt_t built;
	char err[128];
	if ( !CoopNav_Build( &lvl.bsp, &cfg, NULL, &built, err, sizeof( err ) ) ) {
		std::printf( "  build failed: %s\n", err );
		return NULL;
	}
	if ( keep ) {
		*keep = built;
		return NULL;
	}
	return CoopNav_CreateMesh( &built );
}

// ---------------------------------------------------------------- the cache key

COOP_TEST( navHashIsFnv1a64 ) {
	CHECK( CoopNav_Hash( "", 0 ) == 0xcbf29ce484222325ULL );
	CHECK( CoopNav_Hash( "a", 1 ) == 0xaf63dc4c8601ec8cULL );
	const char *a = "maps/kejim_post.bsp v1", *b = "maps/kejim_post.bsp v2";
	CHECK( CoopNav_Hash( a, strlen( a ) ) != CoopNav_Hash( b, strlen( b ) ) );
}

COOP_TEST( navCacheNameHasMapHashAndVersion ) {
	char name[128];
	CoopNav_CacheName( "kejim_post", 0x0123456789abcdefULL, 3, name, sizeof( name ) );
	CHECK( !strcmp( name, "coopnav/kejim_post-0123456789abcdef-v3.nav" ) );
	CoopNav_CacheName( "Maps/Odd Name", 1, 7, name, sizeof( name ) );		// made safe: no path, no spaces, lower case
	CHECK( !strcmp( name, "coopnav/maps_odd_name-0000000000000001-v7.nav" ) );
	CoopNav_CacheName( "", 1, 1, name, sizeof( name ) );
	CHECK( !strcmp( name, "coopnav/_-0000000000000001-v1.nav" ) );
}

// ---------------------------------------------------------------- brushes and patches

COOP_TEST( navBrushTrisCubeFacesOut ) {
	const float mins[3] = { 0, 0, 0 }, maxs[3] = { 64, 32, 16 };
	std::vector<coopNavPlane_t> planes;
	BoxPlanes( mins, maxs, planes );
	std::vector<float> tris;
	CHECK_EQ( CoopNav_BrushTris( planes.data(), (int)planes.size(), NULL, tris ), 12 );
	CHECK_EQ( tris.size(), 12 * 9 );
	const float centre[3] = { 32, 16, 8 };
	float area = 0;
	int up = 0;
	for ( size_t t = 0; t + 9 <= tris.size(); t += 9 ) {
		float n[3];
		Cross( &tris[t], &tris[t + 3], &tris[t + 6], n );
		area += 0.5f * sqrtf( n[0] * n[0] + n[1] * n[1] + n[2] * n[2] );
		float mid[3];
		for ( int k = 0; k < 3; k++ ) {
			mid[k] = ( tris[t + k] + tris[t + 3 + k] + tris[t + 6 + k] ) / 3.0f - centre[k];
		}
		CHECK( n[0] * mid[0] + n[1] * mid[1] + n[2] * mid[2] > 0.0f );		// right-hand normal points out
		up += n[2] > 0.0f;
		for ( int k = 0; k < 9; k++ ) {
			CHECK( tris[t + k] >= mins[k % 3] - 0.01f && tris[t + k] <= maxs[k % 3] + 0.01f );
		}
	}
	CHECK( fabsf( area - 2.0f * ( 64 * 32 + 64 * 16 + 32 * 16 ) ) < 0.5f );
	CHECK_EQ( up, 2 );		// the top face: two triangles facing up
}

COOP_TEST( navBrushTrisBevelAndOffset ) {
	// a cube with an axial bevel along one edge (q3map adds such planes): the bevel has no area, nothing from it
	const float mins[3] = { 0, 0, 0 }, maxs[3] = { 64, 64, 64 };
	std::vector<coopNavPlane_t> planes;
	BoxPlanes( mins, maxs, planes );
	coopNavPlane_t bevel;
	bevel.n[0] = bevel.n[1] = sqrtf( 0.5f );
	bevel.n[2] = 0.0f;
	bevel.d = 64.0f * 2.0f * sqrtf( 0.5f );
	planes.push_back( bevel );
	std::vector<float> tris;
	CHECK_EQ( CoopNav_BrushTris( planes.data(), (int)planes.size(), NULL, tris ), 12 );
	// moved by an offset (a func_static's origin)
	const float off[3] = { 1000, -500, 8 };
	std::vector<float> moved;
	CHECK_EQ( CoopNav_BrushTris( planes.data(), 6, off, moved ), 12 );
	float lo = 1e9f, hi = -1e9f;
	for ( size_t i = 0; i < moved.size(); i += 3 ) {
		lo = moved[i] < lo ? moved[i] : lo;
		hi = moved[i] > hi ? moved[i] : hi;
	}
	CHECK( fabsf( lo - 1000 ) < 0.01f && fabsf( hi - 1064 ) < 0.01f );
	// a wedge (a ramp): 5 faces, its slope facing up and out
	std::vector<coopNavPlane_t> wedge;
	BoxPlanes( mins, maxs, wedge );
	coopNavPlane_t slope;
	slope.n[0] = slope.n[2] = sqrtf( 0.5f );
	slope.n[1] = 0.0f;
	slope.d = 64.0f * sqrtf( 0.5f );
	wedge[0] = slope;
	wedge.erase( wedge.begin() + 4 );		// no top (+z): the slope is it
	std::vector<float> w;
	CHECK_EQ( CoopNav_BrushTris( wedge.data(), (int)wedge.size(), NULL, w ), 2 + 2 + 1 + 1 + 2 );
}

COOP_TEST( navPatchTrisFlatFacesUp ) {
	// a flat 3x3 patch 128 square, its points listed so the plain winding faces down: still all up
	float pts[9 * 3];
	for ( int j = 0; j < 3; j++ ) {
		for ( int i = 0; i < 3; i++ ) {
			pts[( j * 3 + i ) * 3] = (float)( 64 * j );
			pts[( j * 3 + i ) * 3 + 1] = (float)( 64 * i );
			pts[( j * 3 + i ) * 3 + 2] = 32.0f;
		}
	}
	std::vector<float> tris;
	CHECK_EQ( CoopNav_PatchTris( pts, 3, 3, 4, NULL, tris ), 32 );
	float area = 0;
	for ( size_t t = 0; t + 9 <= tris.size(); t += 9 ) {
		float n[3];
		Cross( &tris[t], &tris[t + 3], &tris[t + 6], n );
		CHECK( n[2] > 0.0f );
		area += 0.5f * n[2];
		CHECK( fabsf( tris[t + 2] - 32.0f ) < 0.01f );
	}
	CHECK( fabsf( area - 128.0f * 128.0f ) < 1.0f );
	CHECK_EQ( CoopNav_PatchTris( pts, 2, 3, 4, NULL, tris ), 0 );		// not a patch (even width)
}

// ---------------------------------------------------------------- the BSP

COOP_TEST( navParseBspRejectsOtherFiles ) {
	coopNavBsp_t bsp;
	char err[128];
	std::vector<unsigned char> junk( 400, 0 );
	CHECK( !CoopNav_ParseBsp( junk.data(), junk.size(), &bsp, err, sizeof( err ) ) );
	memcpy( junk.data(), "RBSP", 4 );
	junk[4] = 1;
	junk[8 + 8 * 2 + 4] = 192;		// planes: 192 bytes at offset 0, fine; then a lump past the end
	junk[8 + 8 * 3] = 0x90;
	junk[8 + 8 * 3 + 1] = 0x01;
	junk[8 + 8 * 3 + 4] = 36;
	CHECK( !CoopNav_ParseBsp( junk.data(), junk.size(), &bsp, err, sizeof( err ) ) );
	CHECK( !CoopNav_ParseBsp( junk.data(), 20, &bsp, err, sizeof( err ) ) );
}

COOP_TEST( navPointSolidLeafsAndBrushes ) {
	// one node at x = 0: x >= 0 is a leaf with a brush (0..64 cube), x < 0 is an opaque leaf
	TestLevel lvl;
	lvl.Box( 0, 0, 0, 64, 64, 64 );
	lvl.Box( 0, 100, 0, 64, 164, 64, COOPNAV_CONTENTS_LAVA );
	coopNavBsp_t &b = lvl.bsp;
	coopNavPlane_t split = { { 1, 0, 0 }, 0 };
	b.planes.push_back( split );
	coopNavNode_t node = { (int)b.planes.size() - 1, { -1, -2 } };
	b.nodes.push_back( node );
	coopNavLeaf_t open = { 3, 0, 2 }, opaque = { -1, 0, 0 };
	b.leafs.push_back( open );
	b.leafs.push_back( opaque );
	b.leafBrushes.push_back( 0 );
	b.leafBrushes.push_back( 1 );
	const float in[3] = { 32, 32, 32 }, out[3] = { 32, 32, 80 }, behind[3] = { -10, 32, 32 }, lava[3] = { 32, 120, 32 };
	CHECK( CoopNav_PointSolid( &b, in, COOPNAV_PLAYER_SOLID ) );
	CHECK( !CoopNav_PointSolid( &b, out, COOPNAV_PLAYER_SOLID ) );
	CHECK( CoopNav_PointSolid( &b, behind, COOPNAV_PLAYER_SOLID ) );
	CHECK( !CoopNav_PointSolid( &b, lava, COOPNAV_PLAYER_SOLID ) );
	CHECK( CoopNav_PointSolid( &b, lava, COOPNAV_CONTENTS_LAVA ) );
}

COOP_TEST( navStaticModelsFromEntities ) {
	const char *ents =
		"{\n\"classname\" \"worldspawn\"\n}\n"
		"{\n\"model\" \"*3\"\n\"classname\" \"func_static\"\n\"origin\" \"10 -20 30\"\n}\n"
		"{\n\"classname\" \"func_door\"\n\"model\" \"*4\"\n}\n"
		"{\n\"classname\" \"func_static\"\n\"model\" \"*7\"\n}\n"
		"{\n\"classname\" \"func_static\"\n\"model\" \"models/map_objects/x.md3\"\n}\n";
	std::vector<coopNavStatic_t> st;
	CHECK_EQ( CoopNav_StaticModels( ents, st ), 2 );
	CHECK_EQ( st.size(), 2 );
	if ( st.size() == 2 ) {
		CHECK_EQ( st[0].model, 3 );
		CHECK( st[0].origin[0] == 10.0f && st[0].origin[1] == -20.0f && st[0].origin[2] == 30.0f );
		CHECK_EQ( st[1].model, 7 );
		CHECK( st[1].origin[0] == 0.0f );
	}
}

// ---------------------------------------------------------------- the mesh

// a floor 1024 square, a wall across its middle (x 480..544) open only at the y = 900 end; the way from one
// side to the other goes round the wall's end, never through it
COOP_TEST( navPathGoesRoundTheWall ) {
	TestLevel lvl;
	lvl.Box( 0, 0, -16, 1024, 1024, 0 );
	lvl.Box( 480, 0, 0, 544, 840, 128 );
	coopNavMesh_t *mesh = BuildMesh( lvl );
	CHECK( mesh != NULL );
	if ( !mesh ) {
		return;
	}
	CHECK( CoopNav_MeshPolys( mesh ) > 0 );
	CHECK_EQ( CoopNav_MeshComponents( mesh ), 2 );		// the floor, and the wall's top (32 wide once the box is off its edges)
	const float from[3] = { 200, 200, 0 }, to[3] = { 800, 200, 0 };
	float pts[256][3];
	unsigned char areas[256];
	coopNavPathInfo_t info;
	const int n = CoopNav_FindPath( mesh, from, to, pts, areas, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_FULL );
	CHECK_EQ( info.startComp, info.goalComp );
	CHECK( n >= 3 );
	float maxY = 0;
	for ( int i = 0; i < n; i++ ) {
		maxY = pts[i][1] > maxY ? pts[i][1] : maxY;
		CHECK( fabsf( pts[i][2] ) < 4.0f );		// on the floor
		CHECK_EQ( areas[i], COOPNAV_AREA_WALK );
	}
	if ( getenv( "NAVTEST_DUMP" ) ) {
		for ( int i = 0; i < n; i++ ) {
			std::printf( "  corner %d: %.1f %.1f %.1f\n", i, pts[i][0], pts[i][1], pts[i][2] );
		}
	}
	CHECK( maxY > 840.0f + 15.0f );				// past the wall's end, by the player's half-width at least
	// every piece stays clear of the wall
	for ( int i = 1; i < n; i++ ) {
		for ( int s = 0; s <= 20; s++ ) {
			const float t = s / 20.0f;
			const float x = pts[i - 1][0] + ( pts[i][0] - pts[i - 1][0] ) * t, y = pts[i - 1][1] + ( pts[i][1] - pts[i - 1][1] ) * t;
			CHECK( !( x > 480 - 15 && x < 544 + 15 && y < 840 + 15 ) );
		}
	}
	CHECK( PathLen( pts, n ) > 2.0f * ( 840 - 200 ) );
	CoopNav_FreeMesh( mesh );
}

// an island the floor does not reach (a gap far wider than a step): the way gets as near as it can, partial
COOP_TEST( navPathPartialToAnIsland ) {
	TestLevel lvl;
	lvl.Box( 0, 0, -16, 512, 512, 0 );
	lvl.Box( 900, 0, 184, 1400, 512, 200 );		// 200 up, 388 away
	coopNavMesh_t *mesh = BuildMesh( lvl );
	CHECK( mesh != NULL );
	if ( !mesh ) {
		return;
	}
	CHECK_EQ( CoopNav_MeshComponents( mesh ), 2 );
	const float from[3] = { 100, 256, 0 }, to[3] = { 1200, 256, 200 };
	float pts[256][3];
	coopNavPathInfo_t info;
	const int n = CoopNav_FindPath( mesh, from, to, pts, NULL, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_PARTIAL );
	CHECK( info.startComp != info.goalComp );
	CHECK( n >= 2 );
	CHECK( n >= 1 && pts[n - 1][0] > 450.0f && pts[n - 1][0] < 512.0f );		// at the floor's edge facing the island
	CHECK( fabsf( info.reached[0] - pts[n - 1][0] ) < 1.0f );
	const float far[3] = { 5000, 5000, 0 };
	CoopNav_FindPath( mesh, from, far, pts, NULL, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_NOGOAL );
	CoopNav_FindPath( mesh, far, to, pts, NULL, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_NOSTART );
	CoopNav_FreeMesh( mesh );
}

// a stair of 16-unit steps climbs (STEPSIZE 18); a 32-unit ledge does not
COOP_TEST( navStepsClimbLedgesDoNot ) {
	TestLevel lvl;
	lvl.Box( 0, 0, -16, 256, 256, 0 );
	for ( int s = 0; s < 6; s++ ) {
		lvl.Box( 256 + 32 * s, 0, -16, 256 + 32 * ( s + 1 ), 256, 16.0f * ( s + 1 ) );
	}
	lvl.Box( 448, 0, -16, 704, 256, 96 );			// the landing, 96 up
	lvl.Box( 704, 0, -16, 960, 256, 128 );			// a ledge 32 higher
	coopNavMesh_t *mesh = BuildMesh( lvl );
	CHECK( mesh != NULL );
	if ( !mesh ) {
		return;
	}
	const float from[3] = { 64, 128, 0 }, landing[3] = { 600, 128, 96 }, ledge[3] = { 850, 128, 128 };
	float pts[256][3];
	coopNavPathInfo_t info;
	CoopNav_FindPath( mesh, from, landing, pts, NULL, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_FULL );
	CoopNav_FindPath( mesh, from, ledge, pts, NULL, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_PARTIAL );
	CoopNav_FreeMesh( mesh );
}

// under a low ceiling (48 clear: crouch height 40, standing 64) the way is crouched; lower (32) is no way
COOP_TEST( navLowCeilingIsCrouch ) {
	TestLevel lvl;
	lvl.Box( 0, 0, -16, 1024, 256, 0 );
	lvl.Box( 384, 0, 48, 640, 256, 96 );			// a crawlway, 48 high
	lvl.Box( 0, 300, -16, 1024, 556, 0 );			// a second room...
	lvl.Box( 384, 300, 32, 640, 556, 96 );			// ...whose passage is 32 high
	lvl.Box( 0, 256, -16, 1024, 300, 200 );			// (a wall between them)
	coopNavMesh_t *mesh = BuildMesh( lvl );
	CHECK( mesh != NULL );
	if ( !mesh ) {
		return;
	}
	const float a[3] = { 100, 128, 0 }, b[3] = { 900, 128, 0 };
	float pts[256][3];
	unsigned char areas[256];
	coopNavPathInfo_t info;
	const int n = CoopNav_FindPath( mesh, a, b, pts, areas, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_FULL );
	int crouch = 0;
	for ( int i = 0; i < n; i++ ) {
		crouch += areas[i] == COOPNAV_AREA_CROUCH;
	}
	CHECK( crouch > 0 );
	const float c[3] = { 100, 428, 0 }, d[3] = { 900, 428, 0 };
	CoopNav_FindPath( mesh, c, d, pts, areas, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_PARTIAL );
	CoopNav_FreeMesh( mesh );
}

// lava keeps the way out (the floor under it is no floor)
COOP_TEST( navHazardsAreNoFloor ) {
	TestLevel lvl;
	lvl.Box( 0, 0, -16, 1024, 512, 0 );
	lvl.Box( 400, 0, -16, 600, 400, 24, COOPNAV_CONTENTS_LAVA );		// a lava strip, open at y 400..512
	coopNavMesh_t *mesh = BuildMesh( lvl );
	CHECK( mesh != NULL );
	if ( !mesh ) {
		return;
	}
	const float a[3] = { 100, 100, 0 }, b[3] = { 900, 100, 0 };
	float pts[256][3];
	coopNavPathInfo_t info;
	const int n = CoopNav_FindPath( mesh, a, b, pts, NULL, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_FULL );
	float maxY = 0;
	for ( int i = 0; i < n; i++ ) {
		maxY = pts[i][1] > maxY ? pts[i][1] : maxY;
	}
	if ( getenv( "NAVTEST_DUMP" ) ) {
		for ( int i = 0; i < n; i++ ) {
			std::printf( "  lava corner %d: %.1f %.1f %.1f\n", i, pts[i][0], pts[i][1], pts[i][2] );
		}
	}
	CHECK( maxY >= 400.0f + 15.0f );		// round the lava's end, a box's half-width off it
	CoopNav_FreeMesh( mesh );
}

// ---------------------------------------------------------------- the cache file

COOP_TEST( navCacheRoundTripAndKey ) {
	TestLevel lvl;
	lvl.Box( 0, 0, -16, 600, 600, 0 );
	coopNavBuilt_t built;
	BuildMesh( lvl, &built );
	CHECK( !built.tiles.empty() );
	std::vector<unsigned char> blob;
	CoopNav_Serialize( &built, 0x1122334455667788ULL, blob );
	CoopNav_FreeBuilt( &built );
	CHECK( blob.size() > 100 );
	coopNavBuilt_t back;
	CHECK( !CoopNav_Deserialize( blob.data(), blob.size(), 0x1122334455667789ULL, &back ) );		// another level
	CHECK( !CoopNav_Deserialize( blob.data(), blob.size() - 1, 0x1122334455667788ULL, &back ) );	// cut short
	std::vector<unsigned char> longer( blob );
	longer.push_back( 0 );
	CHECK( !CoopNav_Deserialize( longer.data(), longer.size(), 0x1122334455667788ULL, &back ) );
	std::vector<unsigned char> bad( blob );
	bad[4] ^= 1;																					// another builder
	CHECK( !CoopNav_Deserialize( bad.data(), bad.size(), 0x1122334455667788ULL, &back ) );
	CHECK( CoopNav_Deserialize( blob.data(), blob.size(), 0x1122334455667788ULL, &back ) );
	coopNavMesh_t *mesh = CoopNav_CreateMesh( &back );
	CHECK( mesh != NULL );
	if ( mesh ) {
		const float a[3] = { 50, 50, 0 }, b[3] = { 550, 550, 0 };
		float pts[64][3];
		coopNavPathInfo_t info;
		CoopNav_FindPath( mesh, a, b, pts, NULL, 64, &info );
		CHECK_EQ( info.status, COOPNAV_PATH_FULL );
		CoopNav_FreeMesh( mesh );
	}
}

// a build asked to stop stops, and gives nothing
COOP_TEST( navBuildAborts ) {
	TestLevel lvl;
	lvl.Box( 0, 0, -16, 2048, 2048, 0 );
	coopNavConfig_t cfg;
	CoopNav_DefaultConfig( &cfg );
	std::atomic<int> abort( 1 );
	coopNavBuilt_t built;
	char err[128];
	CHECK( !CoopNav_Build( &lvl.bsp, &cfg, &abort, &built, err, sizeof( err ) ) );
	CHECK( built.tiles.empty() );
	CHECK( !strcmp( err, "aborted" ) );
}

// a solid entity box (a crate) is walked round like a brush
COOP_TEST( navEntityBoxIsAnObstacle ) {
	TestLevel lvl;
	lvl.Box( 0, 0, -16, 1024, 512, 0 );
	const float crate[6] = { 448, -16, 0, 576, 400, 64 };		// across the floor, open at y 400..512
	coopNavConfig_t cfg;
	CoopNav_DefaultConfig( &cfg );
	cfg.boxes = crate;
	cfg.numBoxes = 1;
	coopNavBuilt_t built;
	char err[128];
	CHECK( CoopNav_Build( &lvl.bsp, &cfg, NULL, &built, err, sizeof( err ) ) );
	coopNavMesh_t *mesh = CoopNav_CreateMesh( &built );
	CHECK( mesh != NULL );
	if ( !mesh ) {
		return;
	}
	const float a[3] = { 100, 100, 0 }, b[3] = { 900, 100, 0 };
	float pts[256][3];
	coopNavPathInfo_t info;
	const int n = CoopNav_FindPath( mesh, a, b, pts, NULL, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_FULL );
	float maxY = 0;
	for ( int i = 0; i < n; i++ ) {
		maxY = pts[i][1] > maxY ? pts[i][1] : maxY;
	}
	CHECK( maxY >= 400.0f + 15.0f );
	CoopNav_FreeMesh( mesh );
}

// the view: the polygons near a spot, flagged reachable or on the last way; capped; wall edges
COOP_TEST( navViewCollectsNearPolygons ) {
	TestLevel lvl;
	lvl.Box( 0, 0, -16, 2048, 512, 0 );
	lvl.Box( 0, 1000, 184, 512, 1400, 200 );		// an island, not reachable
	coopNavMesh_t *mesh = BuildMesh( lvl );
	CHECK( mesh != NULL );
	if ( !mesh ) {
		return;
	}
	const float a[3] = { 100, 100, 0 }, b[3] = { 1900, 400, 0 };
	float pts[256][3];
	coopNavPathInfo_t info;
	CoopNav_FindPath( mesh, a, b, pts, NULL, 256, &info );
	CHECK_EQ( info.status, COOPNAV_PATH_FULL );
	coopNavView_t view;
	const int n = CoopNav_CollectView( mesh, a, 3000.0f, 1000, 1000, &view );
	CHECK( n > 0 );
	CHECK_EQ( n, view.inRadius );
	int reach = 0, path = 0, island = 0;
	for ( int p = 0; p < n; p++ ) {
		reach += ( view.polyFlags[p] & COOPNAV_VIEW_REACH ) != 0;
		path += ( view.polyFlags[p] & COOPNAV_VIEW_PATH ) != 0;
		island += !( view.polyFlags[p] & COOPNAV_VIEW_REACH );
		CHECK( view.polyCount[p] >= 3 );
		CHECK( view.polyFirst[p] + view.polyCount[p] <= (int)( view.verts.size() / 3 ) );
	}
	CHECK( reach > 0 && path > 0 && island > 0 );
	CHECK( !view.edges.empty() );
	CHECK_EQ( CoopNav_CollectView( mesh, a, 3000.0f, 2, 3, &view ), 2 );		// capped: the nearest
	CHECK( view.edges.size() <= 3 * 6 );
	CHECK( view.inRadius > 2 );
	CoopNav_FreeMesh( mesh );
}
