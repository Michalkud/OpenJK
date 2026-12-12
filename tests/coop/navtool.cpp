// CoopNavTool: builds a level's navigation mesh from a .bsp file on disk and asks it for ways (a development tool for
// tuning code/coop/coop_navmesh.cpp without the game; not a test).
//   CoopNavTool <file.bsp> [threads] [x y z x y z ...]   points at foot level, in pairs
#include "coop_navmesh.h"
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

int main( int argc, char **argv ) {
	if ( argc < 2 ) {
		fprintf( stderr, "usage: %s <file.bsp> [threads] [x y z x y z ...]\n", argv[0] );
		return 2;
	}
	FILE *f = fopen( argv[1], "rb" );
	if ( !f ) {
		perror( argv[1] );
		return 1;
	}
	std::vector<unsigned char> data;
	unsigned char buf[65536];
	size_t r;
	while ( ( r = fread( buf, 1, sizeof( buf ), f ) ) > 0 ) {
		data.insert( data.end(), buf, buf + r );
	}
	fclose( f );
	coopNavBsp_t bsp;
	char err[256];
	if ( !CoopNav_ParseBsp( data.data(), data.size(), &bsp, err, sizeof( err ) ) ) {
		fprintf( stderr, "parse: %s\n", err );
		return 1;
	}
	if ( getenv( "NAVTOOL_WALLS" ) ) {
		// as the game adds them: func_wall and func_usable models too (here: all of them, as if solid)
		for ( const char *cls : { "\"func_wall\"", "\"func_usable\"" } ) {
			size_t at;
			while ( ( at = bsp.entities.find( cls ) ) != std::string::npos ) {
				bsp.entities.replace( at, strlen( cls ), "\"func_static\"" );
			}
		}
	}
	coopNavConfig_t cfg;
	CoopNav_DefaultConfig( &cfg );
	if ( argc > 2 ) {
		cfg.threads = atoi( argv[2] );
	}
	coopNavBuilt_t built;
	if ( !CoopNav_Build( &bsp, &cfg, NULL, &built, err, sizeof( err ) ) ) {
		fprintf( stderr, "build: %s\n", err );
		return 1;
	}
	const uint64_t key = CoopNav_Hash( data.data(), data.size() );
	std::vector<unsigned char> blob;
	CoopNav_Serialize( &built, key, blob );
	printf( "built: %d ms, threads %d, brushes %d patches %d statics %d hazards %d tris %d, tiles %dx%d (%d with polys, %d failed), polys %d, cache %d bytes\n",
		built.ms, cfg.threads, built.brushes, built.patches, built.statics, built.hazards, built.triangles, built.tilesX, built.tilesY,
		(int)built.tiles.size(), built.failedTiles, built.polys, (int)blob.size() );
	CoopNav_FreeBuilt( &built );
	coopNavBuilt_t loaded;
	if ( !CoopNav_Deserialize( blob.data(), blob.size(), key, &loaded ) ) {
		fprintf( stderr, "cache read back failed\n" );
		return 1;
	}
	coopNavMesh_t *mesh = CoopNav_CreateMesh( &loaded );
	if ( !mesh ) {
		fprintf( stderr, "mesh failed\n" );
		return 1;
	}
	printf( "mesh: polys %d components %d\n", CoopNav_MeshPolys( mesh ), CoopNav_MeshComponents( mesh ) );
	for ( int a = 3; a + 5 < argc; a += 6 ) {
		const float from[3] = { (float)atof( argv[a] ), (float)atof( argv[a + 1] ), (float)atof( argv[a + 2] ) };
		const float to[3] = { (float)atof( argv[a + 3] ), (float)atof( argv[a + 4] ), (float)atof( argv[a + 5] ) };
		float pts[512][3];
		unsigned char areas[512];
		coopNavPathInfo_t info;
		const int n = CoopNav_FindPath( mesh, from, to, pts, areas, 512, &info );
		float len = 0;
		for ( int i = 1; i < n; i++ ) {
			float d2 = 0;
			for ( int k = 0; k < 3; k++ ) {
				d2 += ( pts[i][k] - pts[i - 1][k] ) * ( pts[i][k] - pts[i - 1][k] );
			}
			len += sqrtf( d2 );
		}
		printf( "path (%.0f %.0f %.0f) -> (%.0f %.0f %.0f): status %d polys %d comps %d/%d off %.0f/%.0f corners %d len %.0f\n",
			from[0], from[1], from[2], to[0], to[1], to[2], info.status, info.polys, info.startComp, info.goalComp,
			info.startOff, info.goalOff, n, len );
		for ( int i = 0; i < n; i++ ) {
			printf( "  (%.0f %.0f %.0f)%s\n", pts[i][0], pts[i][1], pts[i][2], areas[i] == COOPNAV_AREA_CROUCH ? " crouch" : "" );
		}
	}
	CoopNav_FreeMesh( mesh );
	return 0;
}
