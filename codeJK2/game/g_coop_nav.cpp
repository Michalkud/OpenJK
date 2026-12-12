// (the standard library first: the game headers define things it does not expect)
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include "g_headers.h"
#include "g_local.h"
#include "g_coop.h"
#include "../../code/coop/coop_navmesh.h"

// The level's navigation mesh for the coop guide line (g_coop_path.cpp) and its view (cg_view.cpp).
//
// Built from the collision world in the level's BSP (read with gi.FS_ReadFile, the engine's CM is not reachable
// from here) by code/coop/coop_navmesh.cpp, on a thread of its own (a few tiles at once) so the game never waits:
// until it is ready the line keeps to the old waypoint route. Then kept in the home path as
// coopnav/<map>-<BSP hash>-v<version>.nav, so the next time the level loads it is there at once. Each machine
// builds and keeps its own; nothing goes over the network.
//
//   coop_navmesh 0          the line does not use it (the old waypoint route only); 1 (default) it does
//   coop_navmeshInfo        a log line: what the mesh is (state, polygons, pieces, build time, cache)
//
// The build thread touches no engine function (no gi.*): the BSP bytes are copied for it, the result is picked up
// here in the frame, the cache written then. ShutdownGame stops it and waits (the DLL goes away after that).

#define NAV_STATE_NONE		0
#define NAV_STATE_BUILDING	1
#define NAV_STATE_READY		2
#define NAV_STATE_FAILED	3
static const char *navStateNames[] = { "none", "building", "ready", "failed" };

static struct {
	int					state;
	char				map[MAX_QPATH];
	uint64_t			key;
	char				cacheName[MAX_QPATH];
	std::thread			worker;
	std::atomic<int>	abort;
	std::atomic<int>	done;
	std::vector<unsigned char> bspData;		// the worker's own copy
	std::vector<float>	boxes;				// solid entities that are no brush models (crates, consoles): mins, maxs
	std::vector<coopNavStatic_t> models;	// brush models that are walls now (func_wall, func_usable)
	coopNavBsp_t		bsp;
	coopNavBuilt_t		built;
	int					builtOk;
	char				err[128];
	int					threads;
	float				radius, cell;		// coop_navmeshRadius, coop_navmeshCell (tuning; part of the cache key)
	coopNavMesh_t		*mesh;
	int					startMs;
	int					buildMs, loadMs, cacheBytes, fromCache;
	int					version;			// a new mesh (the view rebuilds what it draws)
} nav;

static cvar_t *coop_navmesh;

static void G_CoopNavWorker( void ) {
	char err[128] = "";
	int ok = CoopNav_ParseBsp( nav.bspData.data(), nav.bspData.size(), &nav.bsp, err, sizeof( err ) );
	if ( ok ) {
		coopNavConfig_t cfg;
		CoopNav_DefaultConfig( &cfg );
		cfg.threads = nav.threads;
		cfg.radius = nav.radius;
		cfg.cellSize = nav.cell;
		cfg.cellHeight = nav.cell * 0.5f;
		cfg.boxes = nav.boxes.data();
		cfg.numBoxes = (int)( nav.boxes.size() / 6 );
		cfg.models = nav.models.data();
		cfg.numModels = (int)nav.models.size();
		ok = CoopNav_Build( &nav.bsp, &cfg, &nav.abort, &nav.built, err, sizeof( err ) );
	}
	nav.builtOk = ok;
	Q_strncpyz( nav.err, err, sizeof( nav.err ) );
	nav.done = 1;
}

static void G_CoopNavStop( void ) {
	if ( nav.worker.joinable() ) {
		nav.abort = 1;
		nav.worker.join();
	}
	CoopNav_FreeBuilt( &nav.built );
	CoopNav_FreeMesh( nav.mesh );
	nav.mesh = NULL;
	nav.bsp = coopNavBsp_t();
	std::vector<unsigned char>().swap( nav.bspData );
	nav.state = NAV_STATE_NONE;
	nav.map[0] = 0;
	nav.abort = 0;
	nav.done = 0;
}

static void G_CoopNavFail( const char *why ) {
	Q_strncpyz( nav.err, why, sizeof( nav.err ) );
	nav.state = NAV_STATE_FAILED;
	gi.Printf( "COOP: navmesh %s: failed: %s\n", nav.map, why );
}

static void G_CoopNavReady( coopNavBuilt_t *built ) {
	nav.mesh = CoopNav_CreateMesh( built );
	if ( !nav.mesh ) {
		G_CoopNavFail( "the mesh would not load" );
		return;
	}
	nav.state = NAV_STATE_READY;
	nav.version++;
}

extern qboolean G_EntIsDoor( int entityNum );

// the solid entities a player walks round that the BSP's world does not have: models with a box (crates, consoles,
// barrels: misc_model_breakable and the like), and the brush models that are walls while the level starts (func_wall,
// func_usable: a force field, a wall a script removes). Not the other brush models (func_static comes from the
// BSP; doors, lifts and breakable glass are ways through), not players or NPCs, nothing huge.
static void G_CoopNavBoxes( std::vector<float> &boxes, std::vector<coopNavStatic_t> &models ) {
	boxes.clear();
	models.clear();
	for ( int i = 0; i < globals.num_entities; i++ ) {
		const gentity_t *e = &g_entities[i];
		if ( !e->inuse || e->client || e->NPC || !e->linked || !( e->contents & ( CONTENTS_SOLID | CONTENTS_PLAYERCLIP ) )
			|| G_EntIsDoor( i ) ) {
			continue;
		}
		if ( e->bmodel || e->s.solid == SOLID_BMODEL ) {
			if ( e->classname && e->model && e->model[0] == '*' && ( !Q_stricmp( e->classname, "func_wall" )
				|| !Q_stricmp( e->classname, "func_usable" ) ) ) {
				coopNavStatic_t m;
				m.model = atoi( e->model + 1 );
				VectorCopy( e->currentOrigin, m.origin );
				models.push_back( m );
			}
			continue;
		}
		vec3_t size;
		VectorSubtract( e->absmax, e->absmin, size );
		if ( size[0] < 2 || size[1] < 2 || size[2] < 2 || size[0] > 1024 || size[1] > 1024 || size[2] > 1024 ) {
			continue;
		}
		for ( int k = 0; k < 3; k++ ) {
			boxes.push_back( floorf( e->absmin[k] ) );
		}
		for ( int k = 0; k < 3; k++ ) {
			boxes.push_back( ceilf( e->absmax[k] ) );
		}
	}
}

// the level's mesh: from the cache, else a build starts
static void G_CoopNavStart( void ) {
	Q_strncpyz( nav.map, level.mapname, sizeof( nav.map ) );
	const int t0 = gi.Milliseconds();
	void *buf = NULL;
	const long len = gi.FS_ReadFile( va( "maps/%s.bsp", level.mapname ), &buf );
	if ( len <= 0 || !buf ) {
		G_CoopNavFail( "no BSP" );
		return;
	}
	G_CoopNavBoxes( nav.boxes, nav.models );
	coopNavConfig_t def;
	CoopNav_DefaultConfig( &def );
	nav.radius = gi.cvar( "coop_navmeshRadius", va( "%g", def.radius ), 0 )->value;
	nav.cell = gi.cvar( "coop_navmeshCell", va( "%g", def.cellSize ), 0 )->value;
	nav.radius = nav.radius < 8.0f ? 8.0f : nav.radius > 32.0f ? 32.0f : nav.radius;
	nav.cell = nav.cell < 2.0f ? 2.0f : nav.cell > 8.0f ? 8.0f : nav.cell;
	const float tuning[2] = { nav.radius, nav.cell };
	nav.key = CoopNav_Hash( buf, (size_t)len ) ^ ( CoopNav_Hash( nav.boxes.data(), nav.boxes.size() * sizeof( float ) ) * 31 )
		^ ( CoopNav_Hash( tuning, sizeof( tuning ) ) * 131 ) ^ ( CoopNav_Hash( nav.models.data(), nav.models.size() * sizeof( coopNavStatic_t ) ) * 257 );
	CoopNav_CacheName( level.mapname, nav.key, COOPNAV_VERSION, nav.cacheName, sizeof( nav.cacheName ) );
	void *cache = NULL;
	const long cacheLen = gi.FS_ReadFile( nav.cacheName, &cache );
	if ( cacheLen > 0 && cache ) {
		coopNavBuilt_t built;
		const int ok = CoopNav_Deserialize( cache, (size_t)cacheLen, nav.key, &built );
		gi.FS_FreeFile( cache );
		if ( ok ) {
			gi.FS_FreeFile( buf );
			G_CoopNavReady( &built );
			nav.fromCache = 1;
			nav.cacheBytes = (int)cacheLen;
			nav.loadMs = gi.Milliseconds() - t0;
			if ( nav.state == NAV_STATE_READY ) {
				gi.Printf( "COOP: navmesh %s: from the cache %s (%d bytes) in %d ms: polys %d pieces %d\n", nav.map, nav.cacheName,
					nav.cacheBytes, nav.loadMs, CoopNav_MeshPolys( nav.mesh ), CoopNav_MeshComponents( nav.mesh ) );
			}
			return;
		}
		gi.Printf( "COOP: navmesh %s: cache %s is stale, building again\n", nav.map, nav.cacheName );
	}
	nav.bspData.assign( (const unsigned char *)buf, (const unsigned char *)buf + len );
	gi.FS_FreeFile( buf );
	const unsigned hw = std::thread::hardware_concurrency();
	nav.threads = hw >= 8 ? 4 : hw >= 4 ? 2 : 1;		// (the game itself keeps a core or two)
	nav.abort = 0;
	nav.done = 0;
	nav.fromCache = 0;
	nav.startMs = gi.Milliseconds();
	nav.state = NAV_STATE_BUILDING;
	try {
		nav.worker = std::thread( G_CoopNavWorker );
	} catch ( ... ) {
		G_CoopNavFail( "no thread" );
		return;
	}
	gi.Printf( "COOP: navmesh %s: building (%d threads, %d KB of BSP, %d solid entities, %d wall models, radius %g cell %g)\n", nav.map,
		nav.threads, (int)( len / 1024 ), (int)( nav.boxes.size() / 6 ), (int)nav.models.size(), nav.radius, nav.cell );
}

static void G_CoopNavFinish( void ) {
	if ( nav.worker.joinable() ) {
		nav.worker.join();
	}
	nav.buildMs = gi.Milliseconds() - nav.startMs;
	std::vector<unsigned char>().swap( nav.bspData );
	nav.bsp = coopNavBsp_t();
	if ( !nav.builtOk ) {
		G_CoopNavFail( nav.err );
		return;
	}
	coopNavBuilt_t built = nav.built;
	nav.built = coopNavBuilt_t();
	std::vector<unsigned char> blob;
	CoopNav_Serialize( &built, nav.key, blob );
	nav.cacheBytes = (int)blob.size();
	fileHandle_t f = 0;
	gi.FS_FOpenFile( nav.cacheName, &f, FS_WRITE );
	int wrote = 0;
	if ( f ) {
		wrote = gi.FS_Write( blob.data(), (int)blob.size(), f ) == (int)blob.size();
		gi.FS_FCloseFile( f );
	}
	const int waited = nav.buildMs;
	nav.buildMs = built.ms;		// (the build itself: the frames may have stood still meanwhile, a guest joining)
	gi.Printf( "COOP: navmesh %s: built in %d ms (picked up after %d ms; %d threads; brushes %d patches %d statics %d tris %d,"
		" tiles %dx%d, %d failed), polys %d; cache %s %d bytes%s\n", nav.map, nav.buildMs, waited, nav.threads, built.brushes,
		built.patches, built.statics,
		built.triangles, built.tilesX, built.tilesY, built.failedTiles, built.polys, nav.cacheName, nav.cacheBytes,
		wrote ? "" : " NOT WRITTEN" );
	G_CoopNavReady( &built );
	if ( nav.mesh ) {
		gi.Printf( "COOP: navmesh %s: ready, polys %d pieces %d\n", nav.map, CoopNav_MeshPolys( nav.mesh ), CoopNav_MeshComponents( nav.mesh ) );
	}
}

static qboolean G_CoopNavWanted( void ) {
	if ( !coop_navmesh ) {
		coop_navmesh = gi.cvar( "coop_navmesh", "1", CVAR_ARCHIVE );
	}
	return (qboolean)( coop_navmesh->integer != 0 );
}

// G_RunFrame (through G_CoopPathFrame): a new level's mesh starts, a finished build is picked up
void G_CoopNavFrame( qboolean need ) {
	if ( !level.mapname[0] ) {
		return;
	}
	if ( nav.state != NAV_STATE_NONE && Q_stricmp( nav.map, level.mapname ) ) {
		G_CoopNavStop();		// (another level in the same DLL)
	}
	if ( nav.state == NAV_STATE_BUILDING && nav.done ) {
		G_CoopNavFinish();
	}
	if ( nav.state == NAV_STATE_NONE && need && G_CoopNavWanted() ) {
		G_CoopNavStart();
	}
}

// the mesh when ready (and wanted), else NULL; *state (may be NULL) gets NAV_STATE_*
coopNavMesh_t *G_CoopNavMesh( int *state ) {
	if ( state ) {
		*state = nav.state;
	}
	return ( nav.state == NAV_STATE_READY && G_CoopNavWanted() ) ? nav.mesh : NULL;
}

int G_CoopNavVersion( void ) {
	return nav.version;
}

const char *G_CoopNavStateName( void ) {
	return navStateNames[nav.state];
}

// ...and waits for it to be built (a debug command only)
coopNavMesh_t *G_CoopNavMeshWait( void ) {
	G_CoopNavFrame( qtrue );
	if ( nav.state == NAV_STATE_BUILDING ) {
		G_CoopNavFinish();		// (waits for the thread)
	}
	return G_CoopNavMesh( NULL );
}

// ShutdownGame: the build stops (the DLL is unloaded after this)
void G_CoopNavShutdown( void ) {
	G_CoopNavStop();
}

// console: coop_navmeshInfo
void G_CoopNavInfo_f( void ) {
	G_CoopNavWanted();
	gi.Printf( "COOP: navmesh %s: %s%s%s, polys %d pieces %d, %s %d ms, cache %s (%d bytes), coop_navmesh %d\n",
		nav.map[0] ? nav.map : level.mapname, navStateNames[nav.state], nav.state == NAV_STATE_FAILED ? ": " : "",
		nav.state == NAV_STATE_FAILED ? nav.err : "", CoopNav_MeshPolys( nav.mesh ), CoopNav_MeshComponents( nav.mesh ),
		nav.fromCache ? "loaded in" : "built in", nav.fromCache ? nav.loadMs : nav.buildMs, nav.cacheName, nav.cacheBytes,
		coop_navmesh->integer );
	if ( gi.argc() >= 2 && !Q_stricmp( gi.argv( 1 ), "solids" ) ) {		// the entities the mesh walks round
		std::vector<float> boxes;
		std::vector<coopNavStatic_t> models;
		G_CoopNavBoxes( boxes, models );
		for ( size_t i = 0; i + 6 <= boxes.size(); i += 6 ) {
			gi.Printf( "COOP: navmesh solid box (%.0f %.0f %.0f) - (%.0f %.0f %.0f)\n", boxes[i], boxes[i + 1], boxes[i + 2],
				boxes[i + 3], boxes[i + 4], boxes[i + 5] );
		}
		for ( size_t i = 0; i < models.size(); i++ ) {
			gi.Printf( "COOP: navmesh wall model *%d at (%.0f %.0f %.0f)\n", models[i].model, models[i].origin[0],
				models[i].origin[1], models[i].origin[2] );
		}
	}
}

// ---------------------------------------------------------------- the view (key N)

//   cg_coopNavMeshView 0/1  the view allowed (the options menu, archived; default 1). The view starts hidden.
//   coop_navview            shows / hides it (default key N); cgame draws it (cg_view.cpp CG_CoopNavDraw)
//   coop_navviewDebug 1     a log line a second while shown: what is drawn and what it costs

#define VIEW_RADIUS			1500.0f
#define VIEW_MAX_POLYS		700			// (the renderer takes 2048 polygons a frame, marks and effects need theirs)
#define VIEW_MAX_EDGES		300			// (each a line entity)
#define VIEW_MOVE			256.0f		// collected again when we are this far from where it was
#define VIEW_EVERY_MS		500			// ...or the guide line changed, at most this often

static struct {
	qboolean		on;
	coopNavView_t	data;
	vec3_t			centre;
	int				meshVersion, pathSeq, seq, lastMs;
	int				collectUs;
} view;

static cvar_t *cg_coopNavMeshView;

static qboolean G_CoopNavViewAllowed( void ) {
	if ( !cg_coopNavMeshView ) {
		cg_coopNavMeshView = gi.cvar( "cg_coopNavMeshView", "1", CVAR_ARCHIVE );
	}
	return (qboolean)( cg_coopNavMeshView->integer != 0 );
}

qboolean G_CoopNavViewOn( void ) {
	return (qboolean)( view.on && G_CoopNavViewAllowed() );
}

int G_CoopNavNowUs( void ) {
	return (int)( std::chrono::duration_cast<std::chrono::microseconds>( std::chrono::steady_clock::now().time_since_epoch() ).count()
		& 0x7fffffff );
}

// console: coop_navview
void G_CoopNavView_f( void ) {
	if ( !G_CoopNavViewAllowed() ) {
		view.on = qfalse;
		gi.Printf( "COOP: navview: off in the options (cg_coopNavMeshView 0)\n" );
		G_CoopCenterPrint( "Navigacni sit je vypnuta v nastaveni" );
		return;
	}
	view.on = (qboolean)!view.on;
	view.meshVersion = -1;		// collected at once
	int state = 0;
	G_CoopNavFrame( view.on );		// (solo: the mesh is built now)
	G_CoopNavMesh( &state );
	gi.Printf( "COOP: navview %s (mesh %s)\n", view.on ? "on" : "off", navStateNames[state] );
	G_CoopCenterPrint( !view.on ? "Navigacni sit: vypnuto" : state == NAV_STATE_BUILDING ? "Navigacni sit: zapnuto (jeste se pocita)"
		: state == NAV_STATE_READY ? "Navigacni sit: zapnuto" : "Navigacni sit: zapnuto (mapa ji nema)" );
}

// cgame, each frame while shown: the polygons near the player (collected again when it has moved, the mesh is new
// or the guide line changed); NULL when hidden or there is no mesh yet. *seq changes with each collection.
const coopNavView_t *G_CoopNavViewData( const float origin[3], int pathSeq, int *seq ) {
	coopNavMesh_t *mesh = G_CoopNavViewOn() ? G_CoopNavMesh( NULL ) : NULL;
	if ( !mesh ) {
		return NULL;
	}
	const int now = gi.Milliseconds();
	if ( view.meshVersion != nav.version || DistanceSquared( origin, view.centre ) > VIEW_MOVE * VIEW_MOVE
		|| ( pathSeq != view.pathSeq && ( now - view.lastMs >= VIEW_EVERY_MS || now < view.lastMs ) ) ) {
		const int t0 = G_CoopNavNowUs();
		vec3_t feet;
		VectorCopy( origin, feet );
		feet[2] += DEFAULT_MINS_2;
		CoopNav_CollectView( mesh, feet, VIEW_RADIUS, VIEW_MAX_POLYS, VIEW_MAX_EDGES, &view.data );
		view.collectUs = G_CoopNavNowUs() - t0;
		VectorCopy( origin, view.centre );
		view.meshVersion = nav.version;
		view.pathSeq = pathSeq;
		view.lastMs = now;
		view.seq++;
	}
	*seq = view.seq;
	return &view.data;
}

int G_CoopNavViewCollectUs( void ) {
	return view.collectUs;
}
