#pragma once
// A navigation mesh of a level (Recast & Detour, lib/recastnavigation) for the coop guide line: built from the
// collision world of its BSP (coop_navgeom.h), kept in a cache file, asked for the way from one spot to another.
// Pure module: no engine headers (unit tested), compiled into the JK2 game DLL (g_coop_nav.cpp).
//
// Coordinates are the game's (x, y, z up) at foot level (a player's origin is 24 above its feet). Recast works in
// (x, y up, z): a Quake point (x, y, z) is Recast (x, z, -y), a rotation, so triangles keep their winding.
#include "coop_navgeom.h"
#include <atomic>

#define COOPNAV_VERSION			3			// the builder: a cache file made by another one is built again

#define COOPNAV_AREA_WALK		1
#define COOPNAV_AREA_CROUCH		2			// lower than a standing player: crouch through (costs more)

typedef struct {
	float	cellSize;			// Recast's voxel, across
	float	cellHeight;			// ...and up
	float	radius;				// the player: 15 half-width (a little more, so a box gets past corners)
	float	height;				// standing (64)
	float	crouchHeight;		// crouching (40): lower than this is no way
	float	climb;				// a step (STEPSIZE 18)
	float	slope;				// degrees (MIN_WALK_NORMAL 0.7: 45.6)
	int		tileSize;			// voxels a tile, across
	int		patchSubdiv;		// curve tessellation, steps a 3x3 piece
	int		threads;			// tiles built at once
	const float	*boxes;			// solid boxes besides the BSP (entities: crates, consoles), mins and maxs, 6 floats each
	int		numBoxes;
	const coopNavStatic_t *models;	// brush models besides the func_statics (func_wall solid at the start)
	int		numModels;
} coopNavConfig_t;

void	CoopNav_DefaultConfig( coopNavConfig_t *cfg );

typedef struct {
	int				x, y;
	unsigned char	*data;		// dtAlloc'd Detour tile data
	int				size;
} coopNavTile_t;

typedef struct {
	float						orig[3];		// Recast coordinates
	float						tileWidth;
	int							tilesX, tilesY;
	std::vector<coopNavTile_t>	tiles;
	// what went into it (a build only)
	int							triangles, brushes, patches, statics, hazards, polys, failedTiles, ms;
} coopNavBuilt_t;

// builds every tile (cfg->threads at once); *abort set stops it soon (0 returned). 0 and err on failure.
int		CoopNav_Build( const coopNavBsp_t *bsp, const coopNavConfig_t *cfg, const std::atomic<int> *abort,
			coopNavBuilt_t *out, char *err, int errSize );
void	CoopNav_FreeBuilt( coopNavBuilt_t *built );		// the tiles' data (not once CoopNav_CreateMesh has it)

// the cache file: the tiles and the key they were built for (the BSP's hash); reading checks key, version, sizes
void	CoopNav_Serialize( const coopNavBuilt_t *built, uint64_t key, std::vector<unsigned char> &out );
int		CoopNav_Deserialize( const void *data, size_t len, uint64_t key, coopNavBuilt_t *out );

typedef struct coopNavMesh_s coopNavMesh_t;

// the mesh for queries; takes the tiles' data (built->tiles is emptied). NULL on failure.
coopNavMesh_t	*CoopNav_CreateMesh( coopNavBuilt_t *built );
void			CoopNav_FreeMesh( coopNavMesh_t *mesh );
int				CoopNav_MeshPolys( const coopNavMesh_t *mesh );
int				CoopNav_MeshComponents( const coopNavMesh_t *mesh );	// connected pieces

#define COOPNAV_PATH_FULL		1		// to the goal
#define COOPNAV_PATH_PARTIAL	2		// the mesh does not connect: as near to the goal as it gets
#define COOPNAV_PATH_NOSTART	-1		// no mesh under the start
#define COOPNAV_PATH_NOGOAL		-2		// no mesh under the goal
#define COOPNAV_PATH_FAIL		-3

typedef struct {
	int		status;					// COOPNAV_PATH_*
	int		polys;					// on the way
	int		startComp, goalComp;	// their connected pieces
	float	startOff, goalOff;		// how far from the asked spots the mesh is
	float	reached[3];				// PARTIAL: the end (Quake, feet)
} coopNavPathInfo_t;

// the way from one spot to the other (Quake coordinates, feet level): its corners (every crossing into another
// polygon is one, so the line follows floors up and down), and each corner's area (COOPNAV_AREA_*; may be NULL).
// Returns the count (0 when status < 0).
int		CoopNav_FindPath( coopNavMesh_t *mesh, const float from[3], const float to[3], float ( *out )[3],
			unsigned char *areas, int maxOut, coopNavPathInfo_t *info );

// a random spot on the mesh (by area; Quake, feet), from a seed it moves on: for samples. 1 when found.
int		CoopNav_RandomPoint( coopNavMesh_t *mesh, unsigned *seed, float out[3] );

// the mesh nearest a spot (Quake, feet): 1 and the point on it, within up to `across` sideways and `up` vertically
int		CoopNav_Nearest( coopNavMesh_t *mesh, const float p[3], float across, float up, float out[3] );

// the connected piece (CoopNav_MeshComponents' numbering) of the mesh nearest a spot (Quake, feet), within up to
// `across` sideways and `up` vertically: the piece and the point on it (out may be NULL), -1 when there is none
int		CoopNav_PieceAt( coopNavMesh_t *mesh, const float p[3], float across, float up, float out[3] );
// the piece a path from p starts in (the planner's own lookup: close by first, then wider); -1 none
int		CoopNav_StartPiece( coopNavMesh_t *mesh, const float p[3] );

// spots along the mesh's outer edges (no neighbour there: a ledge or a wall), every `step` units: per spot 6 floats,
// x y z (Quake, feet), the outward horizontal direction nx ny, and its piece. Returns the count.
int		CoopNav_EdgeSpots( coopNavMesh_t *mesh, float step, std::vector<float> &out );

// the nearest point of each other piece (not `fromComp`) within `reach` sideways of p and between `down` below and
// `up` above it, in front of p (the horizontal direction to it within acos(minDot) of dir[2]); nearest first.
// Per hit 4 floats: x y z (Quake, feet) and the piece. Returns the count (at most maxOut).
int		CoopNav_PiecesAhead( coopNavMesh_t *mesh, const float p[3], const float dir[2], float reach, float down, float up,
			float minDot, int fromComp, int maxOut, std::vector<float> &out );

// the mesh around a spot for drawing it (the coop navmesh view): the nearest maxPolys polygons within radius (and
// 768 up or down), their outlines' wall edges (no neighbour: where the mesh ends) up to maxEdges, nearest first
#define COOPNAV_VIEW_REACH		1		// in the same connected piece as the spot (reachable from it)
#define COOPNAV_VIEW_PATH		2		// on the last way CoopNav_FindPath found
typedef struct {
	std::vector<float>			verts;			// Quake, a little over the mesh
	std::vector<int>			polyFirst;		// per polygon: its first vertex (index into verts / 3)
	std::vector<unsigned char>	polyCount, polyArea, polyFlags;
	std::vector<float>			edges;			// 6 floats each
	int							inRadius;		// polygons there were (before the cap)
} coopNavView_t;
int		CoopNav_CollectView( coopNavMesh_t *mesh, const float centre[3], float radius, int maxPolys, int maxEdges,
			coopNavView_t *out );
