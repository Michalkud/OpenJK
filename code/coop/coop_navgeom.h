#pragma once
// The collision world of a level, read straight from its BSP, as triangles for a navigation mesh (the coop guide
// line, coop_navmesh.h). Pure module: no engine headers (unit tested), compiled into the JK2 game DLL.
//
// What a player collides with is brushes (convex, a plane per side) and patches (curves); both are here. Doors and
// the other movers are brush models of their own and stay out: the route goes through a door, it opens. Only the
// world (model 0) and func_static brush models count.
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// JK2 contents and surface flags (codeJK2/game/surfaceflags.h; the BSP has these, not Jedi Academy's)
#define COOPNAV_CONTENTS_SOLID		0x00000001u
#define COOPNAV_CONTENTS_LAVA		0x00000002u
#define COOPNAV_CONTENTS_PLAYERCLIP	0x00000010u
#define COOPNAV_CONTENTS_NODROP		0x00000800u
#define COOPNAV_CONTENTS_SLIME		0x00020000u
#define COOPNAV_SURF_SLICK			0x00004000u		// a JK2 brush with it is not solid (cm_load.cpp: yavin swamp water)
#define COOPNAV_PLAYER_SOLID		( COOPNAV_CONTENTS_SOLID | COOPNAV_CONTENTS_PLAYERCLIP )
#define COOPNAV_HAZARD				( COOPNAV_CONTENTS_LAVA | COOPNAV_CONTENTS_SLIME | COOPNAV_CONTENTS_NODROP )

typedef struct {
	float	n[3];
	float	d;			// points p with n.p == d; a brush's planes face out of it
} coopNavPlane_t;

typedef struct {
	int		firstSide, numSides;
	int		contents;
} coopNavBrush_t;

typedef struct {
	int		plane;
	int		children[2];	// < 0: leaf -(child + 1)
} coopNavNode_t;

typedef struct {
	int		cluster;		// -1: opaque (inside the structure, or the void outside the level)
	int		firstBrush, numBrushes;		// into leafBrushes
} coopNavLeaf_t;

typedef struct {
	float	mins[3], maxs[3];
	int		firstSurface, numSurfaces;
	int		firstBrush, numBrushes;
} coopNavModel_t;

typedef struct {
	int		surface;		// its index in the BSP (which model it belongs to)
	int		contents;
	int		width, height;
	int		firstPoint;		// into patchPoints (xyz each)
} coopNavPatch_t;

typedef struct {
	std::vector<coopNavPlane_t>	planes;
	std::vector<int>			sidePlanes;		// per brush side
	std::vector<coopNavBrush_t>	brushes;
	std::vector<coopNavNode_t>	nodes;
	std::vector<coopNavLeaf_t>	leafs;
	std::vector<int>			leafBrushes;
	std::vector<coopNavModel_t>	models;
	std::vector<coopNavPatch_t>	patches;
	std::vector<float>			patchPoints;
	std::string					entities;
} coopNavBsp_t;

// FNV-1a, 64 bits: the cache key of a level's BSP
uint64_t	CoopNav_Hash( const void *data, size_t len );

// the cache file of a level (under the home path): "coopnav/<map>-<hash>-v<version>.nav", the map name made safe
void		CoopNav_CacheName( const char *map, uint64_t hash, int version, char *out, int outSize );

// reads a JK2 BSP (RBSP version 1). 0 and a reason in err on a file that is not one, or is cut short.
int			CoopNav_ParseBsp( const void *data, size_t len, coopNavBsp_t *out, char *err, int errSize );

// a convex brush (planes facing out) as triangles, 9 floats each, wound counter-clockwise seen from outside (the
// right-hand normal points out of the brush), moved by offset (may be NULL). Sides that are only bevels (no area)
// give nothing. Returns the triangles added.
int			CoopNav_BrushTris( const coopNavPlane_t *planes, int numPlanes, const float offset[3], std::vector<float> &tris );

// a patch (width x height control points, 3x3 Bezier pieces) as triangles, subdiv steps a piece each way, each
// triangle wound to face up (+z; a wall either way). Returns the triangles added.
int			CoopNav_PatchTris( const float *points, int width, int height, int subdiv, const float offset[3],
				std::vector<float> &tris );

// a point inside the collision world: an opaque leaf, or a brush of the world with these contents
int			CoopNav_PointSolid( const coopNavBsp_t *bsp, const float p[3], int contentMask );

// the brush models the guide line treats as walls (func_static): model number and origin offset
typedef struct {
	int		model;
	float	origin[3];
} coopNavStatic_t;
int			CoopNav_StaticModels( const char *entities, std::vector<coopNavStatic_t> &out );

// everything a player walks on or into: the world's and the func_static models' player-solid brushes and patches,
// as triangles (9 floats each, see above; patches face up), plus the boxes of lava, slime and death-fog brushes
// (hazards: the line keeps out of them, 6 floats each, mins then maxs)
//
// The solid brushes come once more as what they are, convex volumes (their planes, moved by the offset, and their
// bounds: 6 floats each): the navigation mesh fills each voxel column a brush covers, so the inside of a thick
// brush is never taken for open space over a floor.
typedef struct {
	std::vector<float>			tris;
	std::vector<float>			hazards;
	std::vector<coopNavPlane_t>	solidPlanes;
	std::vector<int>			solidFirst;		// brush i: solidPlanes[solidFirst[i]] .. [solidFirst[i + 1] - 1]
	std::vector<float>			solidBounds;
	int							brushes, patches, statics;
} coopNavGeometry_t;
void		CoopNav_Geometry( const coopNavBsp_t *bsp, int patchSubdiv, coopNavGeometry_t *out );

// one more brush model as walls (a func_wall solid when the level starts), moved by origin
void		CoopNav_AddModel( const coopNavBsp_t *bsp, int model, const float origin[3], int patchSubdiv, coopNavGeometry_t *geo );

// one more solid box (a solid entity that is no brush model: a crate, a console), as a brush of six sides
void		CoopNav_AddBox( coopNavGeometry_t *geo, const float mins[3], const float maxs[3] );
