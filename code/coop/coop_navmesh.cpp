#include "coop_navmesh.h"
#include "Recast.h"
#include "DetourAlloc.h"
#include "DetourCommon.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshBuilder.h"
#include "DetourNavMeshQuery.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <chrono>
#include <thread>

#define SOLID_PROBE_UP		24.0f		// a floor voxel whose point this far above it is inside a brush is no floor
#define MAX_PATH_POLYS		4096
#define QUERY_NODES			32768

void CoopNav_DefaultConfig( coopNavConfig_t *cfg ) {
	cfg->cellSize = 4.0f;
	cfg->cellHeight = 2.0f;
	cfg->radius = 20.0f;
	cfg->height = 64.0f;
	cfg->crouchHeight = 40.0f;
	cfg->climb = 18.0f;
	cfg->slope = 45.5f;
	cfg->tileSize = 64;
	cfg->patchSubdiv = 6;
	cfg->threads = 2;
	cfg->boxes = NULL;
	cfg->numBoxes = 0;
	cfg->models = NULL;
	cfg->numModels = 0;
}

// Quake <-> Recast
static void ToRc( const float *q, float *r ) {
	r[0] = q[0];
	r[1] = q[2];
	r[2] = -q[1];
}
static void ToQ( const float *r, float *q ) {
	q[0] = r[0];
	q[1] = -r[2];
	q[2] = r[1];
}

// ---------------------------------------------------------------- building

typedef struct {
	const coopNavBsp_t		*bsp;
	const coopNavConfig_t	*cfg;
	const std::atomic<int>	*abort;
	rcConfig				base;
	std::vector<float>		verts;			// Recast coordinates, 3 a triangle (not shared)
	std::vector<unsigned char> walkable;	// per triangle: RC_WALKABLE_AREA or RC_NULL_AREA
	std::vector<std::vector<int> > tileTris;	// per tile: triangles touching it (with its border)
	std::vector<float>		hazards;		// Recast boxes, 6 each
	std::vector<coopNavPlane_t> solidPlanes;	// the solid brushes (Quake planes)
	std::vector<int>		solidFirst;
	std::vector<float>		solidBounds;	// Quake mins, maxs
	std::vector<float>		walkNz;			// cos of the walkable slope
	std::vector<std::vector<int> > tileSolids;	// per tile: brushes touching it
	int						tilesX, tilesY;
	std::atomic<int>		next;
	std::vector<coopNavTile_t> results;
	std::atomic<int>		failed, polys;
} buildJob_t;

// fills every voxel column the tile's solid brushes cover, from where the vertical line through its centre goes in
// to where it comes out (after the triangles: a span merged into a higher one keeps the higher one's floor or not)
static void FillSolids( buildJob_t *job, rcContext *ctx, rcHeightfield &hf, const std::vector<int> &list, int mergeThr ) {
	const float walkNz = job->walkNz[0];
	for ( size_t li = 0; li < list.size(); li++ ) {
		const int b = list[li];
		const coopNavPlane_t *pl = &job->solidPlanes[job->solidFirst[b]];
		const int np = job->solidFirst[b + 1] - job->solidFirst[b];
		const float *box = &job->solidBounds[b * 6];
		const float qlo[2] = { box[0], box[1] }, qhi[2] = { box[3], box[4] };
		// Recast x = Quake x, Recast z = -Quake y
		int x0 = (int)floorf( ( qlo[0] - hf.bmin[0] ) / hf.cs ), x1 = (int)floorf( ( qhi[0] - hf.bmin[0] ) / hf.cs );
		int z0 = (int)floorf( ( -qhi[1] - hf.bmin[2] ) / hf.cs ), z1 = (int)floorf( ( -qlo[1] - hf.bmin[2] ) / hf.cs );
		x0 = x0 < 0 ? 0 : x0;
		z0 = z0 < 0 ? 0 : z0;
		x1 = x1 >= hf.width ? hf.width - 1 : x1;
		z1 = z1 >= hf.height ? hf.height - 1 : z1;
		for ( int z = z0; z <= z1; z++ ) {
			for ( int x = x0; x <= x1; x++ ) {
				const float qx = hf.bmin[0] + ( x + 0.5f ) * hf.cs, qy = -( hf.bmin[2] + ( z + 0.5f ) * hf.cs );
				float lo = -1e30f, hi = 1e30f, topNz = 0.0f;
				int in = 1;
				for ( int i = 0; i < np && in; i++ ) {
					const float r = pl[i].d - pl[i].n[0] * qx - pl[i].n[1] * qy;
					const float nz = pl[i].n[2];
					if ( nz > 1e-4f ) {
						const float t = r / nz;
						if ( t < hi ) {
							hi = t;
							topNz = nz;
						}
					} else if ( nz < -1e-4f ) {
						const float t = r / nz;
						lo = t > lo ? t : lo;
					} else if ( r < 0.0f ) {
						in = 0;
					}
				}
				if ( !in || lo >= hi || hi > 1e29f || lo < -1e29f ) {
					continue;
				}
				int smin = (int)floorf( ( lo - hf.bmin[1] ) / hf.ch ), smax = (int)ceilf( ( hi - hf.bmin[1] ) / hf.ch );
				if ( smax <= 0 || smin >= RC_SPAN_MAX_HEIGHT ) {
					continue;
				}
				smin = smin < 0 ? 0 : smin;
				smax = smax > RC_SPAN_MAX_HEIGHT ? RC_SPAN_MAX_HEIGHT : smax;
				if ( smax <= smin ) {
					smax = smin + 1;
				}
				rcAddSpan( ctx, hf, x, z, (unsigned short)smin, (unsigned short)smax,
					topNz > walkNz ? RC_WALKABLE_AREA : RC_NULL_AREA, mergeThr );
			}
		}
	}
}

// the neighbour of compact span i (column x, y) in direction dir, -1 if none
static int Neighbour( const rcCompactHeightfield &chf, int x, int y, int i, int dir ) {
	const rcCompactSpan &s = chf.spans[i];
	if ( rcGetCon( s, dir ) == RC_NOT_CONNECTED ) {
		return -1;
	}
	return (int)chf.cells[( x + rcGetDirOffsetX( dir ) ) + ( y + rcGetDirOffsetY( dir ) ) * chf.width].index + rcGetCon( s, dir );
}

// rcErodeWalkableArea with a square instead of a disc: the player is a box (15 each way of its centre, along the
// axes), so a spot is free when no wall is within `radius` voxels along x or along y, diagonals included
// (chessboard distance). A diagonal wall keeps it 15 * sqrt(2) off, a corner is passed at a box's corner's
// distance: the box trace along the line passes there.
static void ErodeBox( rcCompactHeightfield &chf, int radius ) {
	const int w = chf.width, h = chf.height;
	std::vector<unsigned char> dist( chf.spanCount, 0xff );
	for ( int y = 0; y < h; y++ ) {
		for ( int x = 0; x < w; x++ ) {
			const rcCompactCell &c = chf.cells[x + y * w];
			for ( int i = (int)c.index, ni = (int)( c.index + c.count ); i < ni; i++ ) {
				if ( chf.areas[i] == RC_NULL_AREA ) {
					dist[i] = 0;
					continue;
				}
				for ( int dir = 0; dir < 4; dir++ ) {		// (the 8 around: a wall's corner diagonally next to it too)
					const int n = Neighbour( chf, x, y, i, dir );
					if ( n < 0 || chf.areas[n] == RC_NULL_AREA ) {
						dist[i] = 0;
						break;
					}
					const int d = Neighbour( chf, x + rcGetDirOffsetX( dir ), y + rcGetDirOffsetY( dir ), n, ( dir + 1 ) & 3 );
					if ( d < 0 || chf.areas[d] == RC_NULL_AREA ) {
						dist[i] = 0;
						break;
					}
				}
			}
		}
	}
	// two passes, each looking at the neighbours already done (a straight step and a diagonal one cost the same)
	static const int passDirs[2][2] = { { 0, 3 }, { 2, 1 } };		// (-x, -y) then (+x, +y); the diagonal turns once more
	static const int diagTurn[2][2] = { { 3, 2 }, { 1, 0 } };
	for ( int pass = 0; pass < 2; pass++ ) {
		for ( int yy = 0; yy < h; yy++ ) {
			const int y = pass ? h - 1 - yy : yy;
			for ( int xx = 0; xx < w; xx++ ) {
				const int x = pass ? w - 1 - xx : xx;
				const rcCompactCell &c = chf.cells[x + y * w];
				for ( int i = (int)c.index, ni = (int)( c.index + c.count ); i < ni; i++ ) {
					for ( int k = 0; k < 2; k++ ) {
						const int dir = passDirs[pass][k];
						const int a = Neighbour( chf, x, y, i, dir );
						if ( a < 0 ) {
							continue;
						}
						if ( dist[a] + 1 < dist[i] ) {
							dist[i] = (unsigned char)( dist[a] + 1 );
						}
						const int ax = x + rcGetDirOffsetX( dir ), ay = y + rcGetDirOffsetY( dir );
						const int d = Neighbour( chf, ax, ay, a, diagTurn[pass][k] );
						if ( d >= 0 && dist[d] + 1 < dist[i] ) {
							dist[i] = (unsigned char)( dist[d] + 1 );
						}
					}
				}
			}
		}
	}
	for ( int i = 0; i < chf.spanCount; i++ ) {
		if ( dist[i] < radius ) {
			chf.areas[i] = RC_NULL_AREA;
		}
	}
}

// a voxel column's floor spans that are inside the solid world (a brush's top face buried in another brush, the
// roof of the level seen from the void): no floor
static void CullBuried( buildJob_t *job, rcHeightfield &hf ) {
	for ( int z = 0; z < hf.height; z++ ) {
		for ( int x = 0; x < hf.width; x++ ) {
			for ( rcSpan *s = hf.spans[x + z * hf.width]; s; s = s->next ) {
				if ( s->area == RC_NULL_AREA ) {
					continue;
				}
				const float r[3] = { hf.bmin[0] + ( x + 0.5f ) * hf.cs, hf.bmin[1] + s->smax * hf.ch + SOLID_PROBE_UP,
					hf.bmin[2] + ( z + 0.5f ) * hf.cs };
				float q[3];
				ToQ( r, q );
				if ( CoopNav_PointSolid( job->bsp, q, COOPNAV_PLAYER_SOLID ) ) {
					s->area = RC_NULL_AREA;
				}
			}
		}
	}
}

static void BuildTile( buildJob_t *job, rcContext *ctx, int tx, int ty, coopNavTile_t *result ) {
	result->x = tx;
	result->y = ty;
	result->data = NULL;
	result->size = 0;
	const std::vector<int> &list = job->tileTris[tx + ty * job->tilesX];
	if ( list.empty() ) {
		return;
	}
	rcConfig cfg = job->base;
	const float tw = cfg.tileSize * cfg.cs;
	cfg.bmin[0] = job->base.bmin[0] + tx * tw - cfg.borderSize * cfg.cs;
	cfg.bmin[2] = job->base.bmin[2] + ty * tw - cfg.borderSize * cfg.cs;
	cfg.bmax[0] = job->base.bmin[0] + ( tx + 1 ) * tw + cfg.borderSize * cfg.cs;
	cfg.bmax[2] = job->base.bmin[2] + ( ty + 1 ) * tw + cfg.borderSize * cfg.cs;
	// the height range: this tile's triangles (a span's height has 13 bits)
	float ylo = 1e30f, yhi = -1e30f;
	for ( size_t i = 0; i < list.size(); i++ ) {
		for ( int k = 0; k < 3; k++ ) {
			const float y = job->verts[list[i] * 9 + k * 3 + 1];
			ylo = y < ylo ? y : ylo;
			yhi = y > yhi ? y : yhi;
		}
	}
	cfg.bmin[1] = ylo - 2.0f * cfg.ch;
	cfg.bmax[1] = yhi + cfg.walkableHeight * cfg.ch + 2.0f * cfg.ch;
	const float maxRange = ( RC_SPAN_MAX_HEIGHT - 8 ) * cfg.ch;
	if ( cfg.bmax[1] - cfg.bmin[1] > maxRange ) {
		cfg.bmax[1] = cfg.bmin[1] + maxRange;
	}

	rcHeightfield *hf = rcAllocHeightfield();
	rcCompactHeightfield *chf = NULL;
	rcContourSet *cset = NULL;
	rcPolyMesh *pmesh = NULL;
	rcPolyMeshDetail *dmesh = NULL;
	int ok = 0;
	do {
		if ( !hf || !rcCreateHeightfield( ctx, *hf, cfg.width, cfg.height, cfg.bmin, cfg.bmax, cfg.cs, cfg.ch ) ) {
			break;
		}
		std::vector<int> tris( list.size() * 3 );
		std::vector<unsigned char> areas( list.size() );
		for ( size_t i = 0; i < list.size(); i++ ) {
			tris[i * 3] = list[i] * 3;
			tris[i * 3 + 1] = list[i] * 3 + 1;
			tris[i * 3 + 2] = list[i] * 3 + 2;
			areas[i] = job->walkable[list[i]];
		}
		if ( !rcRasterizeTriangles( ctx, job->verts.data(), (int)( job->verts.size() / 3 ), tris.data(), areas.data(),
			(int)list.size(), *hf, cfg.walkableClimb ) ) {
			break;
		}
		FillSolids( job, ctx, *hf, job->tileSolids[tx + ty * job->tilesX], cfg.walkableClimb );
		rcFilterLowHangingWalkableObstacles( ctx, cfg.walkableClimb, *hf );
		rcFilterLedgeSpans( ctx, cfg.walkableHeight, cfg.walkableClimb, *hf );
		rcFilterWalkableLowHeightSpans( ctx, cfg.walkableHeight, *hf );
		CullBuried( job, *hf );
		chf = rcAllocCompactHeightfield();
		if ( !chf || !rcBuildCompactHeightfield( ctx, cfg.walkableHeight, cfg.walkableClimb, *hf, *chf ) ) {
			break;
		}
		rcFreeHeightField( hf );
		hf = NULL;
		// lower than a standing player: crouch
		const int standCells = (int)ceilf( job->cfg->height / cfg.ch );
		for ( int i = 0; i < chf->spanCount; i++ ) {
			if ( chf->areas[i] != RC_NULL_AREA && (int)chf->spans[i].h < standCells ) {
				chf->areas[i] = COOPNAV_AREA_CROUCH;
			}
		}
		for ( size_t h = 0; h + 6 <= job->hazards.size(); h += 6 ) {		// (before the erosion: kept off them too)
			rcMarkBoxArea( ctx, &job->hazards[h], &job->hazards[h + 3], RC_NULL_AREA, *chf );
		}
		ErodeBox( *chf, cfg.walkableRadius );
		if ( !rcBuildDistanceField( ctx, *chf ) || !rcBuildRegions( ctx, *chf, cfg.borderSize, cfg.minRegionArea, cfg.mergeRegionArea ) ) {
			break;
		}
		cset = rcAllocContourSet();
		if ( !cset || !rcBuildContours( ctx, *chf, cfg.maxSimplificationError, cfg.maxEdgeLen, *cset ) ) {
			break;
		}
		if ( !cset->nconts ) {
			ok = 1;			// nothing walkable here
			break;
		}
		pmesh = rcAllocPolyMesh();
		if ( !pmesh || !rcBuildPolyMesh( ctx, *cset, cfg.maxVertsPerPoly, *pmesh ) ) {
			break;
		}
		dmesh = rcAllocPolyMeshDetail();
		if ( !dmesh || !rcBuildPolyMeshDetail( ctx, *pmesh, *chf, cfg.detailSampleDist, cfg.detailSampleMaxError, *dmesh ) ) {
			break;
		}
		if ( !pmesh->npolys ) {
			ok = 1;
			break;
		}
		if ( pmesh->nverts >= 0xffff ) {
			break;
		}
		for ( int i = 0; i < pmesh->npolys; i++ ) {
			if ( pmesh->areas[i] == RC_WALKABLE_AREA ) {
				pmesh->areas[i] = COOPNAV_AREA_WALK;
			}
			pmesh->flags[i] = pmesh->areas[i] == COOPNAV_AREA_CROUCH ? 2 : 1;
		}
		dtNavMeshCreateParams params;
		memset( &params, 0, sizeof( params ) );
		params.verts = pmesh->verts;
		params.vertCount = pmesh->nverts;
		params.polys = pmesh->polys;
		params.polyAreas = pmesh->areas;
		params.polyFlags = pmesh->flags;
		params.polyCount = pmesh->npolys;
		params.nvp = pmesh->nvp;
		params.detailMeshes = dmesh->meshes;
		params.detailVerts = dmesh->verts;
		params.detailVertsCount = dmesh->nverts;
		params.detailTris = dmesh->tris;
		params.detailTriCount = dmesh->ntris;
		params.walkableHeight = job->cfg->crouchHeight;
		params.walkableRadius = job->cfg->radius;
		params.walkableClimb = job->cfg->climb;
		params.tileX = tx;
		params.tileY = ty;
		params.tileLayer = 0;
		rcVcopy( params.bmin, pmesh->bmin );
		rcVcopy( params.bmax, pmesh->bmax );
		params.cs = cfg.cs;
		params.ch = cfg.ch;
		params.buildBvTree = true;
		unsigned char *data = NULL;
		int size = 0;
		if ( !dtCreateNavMeshData( &params, &data, &size ) ) {
			break;
		}
		result->data = data;
		result->size = size;
		job->polys += pmesh->npolys;
		ok = 1;
	} while ( 0 );
	if ( !ok ) {
		job->failed++;
	}
	rcFreeHeightField( hf );
	rcFreeCompactHeightfield( chf );
	rcFreeContourSet( cset );
	rcFreePolyMesh( pmesh );
	rcFreePolyMeshDetail( dmesh );
}

static void BuildWorker( buildJob_t *job ) {
	rcContext ctx( false );
	const int count = job->tilesX * job->tilesY;
	for ( ;; ) {
		if ( job->abort && job->abort->load() ) {
			return;
		}
		const int i = job->next++;
		if ( i >= count ) {
			return;
		}
		BuildTile( job, &ctx, i % job->tilesX, i / job->tilesX, &job->results[i] );
	}
}

int CoopNav_Build( const coopNavBsp_t *bsp, const coopNavConfig_t *cfg, const std::atomic<int> *abort, coopNavBuilt_t *out,
	char *err, int errSize ) {
	const auto t0 = std::chrono::steady_clock::now();
	*out = coopNavBuilt_t();
	coopNavGeometry_t geo;
	CoopNav_Geometry( bsp, cfg->patchSubdiv, &geo );
	for ( int i = 0; i < cfg->numModels; i++ ) {
		CoopNav_AddModel( bsp, cfg->models[i].model, cfg->models[i].origin, cfg->patchSubdiv, &geo );
	}
	for ( int i = 0; i < cfg->numBoxes; i++ ) {
		CoopNav_AddBox( &geo, cfg->boxes + i * 6, cfg->boxes + i * 6 + 3 );
	}
	const int numTris = (int)( geo.tris.size() / 9 );
	if ( !numTris ) {
		snprintf( err, errSize, "no solid geometry" );
		return 0;
	}
	buildJob_t *job = new buildJob_t;
	job->bsp = bsp;
	job->cfg = cfg;
	job->abort = abort;
	job->verts.resize( geo.tris.size() );
	for ( size_t i = 0; i < geo.tris.size(); i += 3 ) {
		ToRc( &geo.tris[i], &job->verts[i] );
	}
	geo.tris.clear();
	geo.tris.shrink_to_fit();
	// which triangles are floors
	const float walkThr = cosf( cfg->slope / 180.0f * RC_PI );
	job->walkable.resize( numTris );
	float bmin[3] = { 1e30f, 1e30f, 1e30f }, bmax[3] = { -1e30f, -1e30f, -1e30f };
	for ( int t = 0; t < numTris; t++ ) {
		const float *v0 = &job->verts[t * 9], *v1 = v0 + 3, *v2 = v0 + 6;
		float e0[3], e1[3], n[3];
		rcVsub( e0, v1, v0 );
		rcVsub( e1, v2, v0 );
		rcVcross( n, e0, e1 );
		const float len = sqrtf( n[0] * n[0] + n[1] * n[1] + n[2] * n[2] );
		job->walkable[t] = ( len > 0.0f && n[1] / len > walkThr ) ? RC_WALKABLE_AREA : RC_NULL_AREA;
		for ( int k = 0; k < 3; k++ ) {
			rcVmin( bmin, v0 + k * 3 );
			rcVmax( bmax, v0 + k * 3 );
		}
	}
	job->solidPlanes.swap( geo.solidPlanes );
	job->solidFirst.swap( geo.solidFirst );
	job->solidBounds = geo.solidBounds;
	job->walkNz.assign( 1, walkThr );
	for ( size_t h = 0; h + 6 <= geo.hazards.size(); h += 6 ) {
		const float *q = &geo.hazards[h];
		const float box[6] = { q[0], q[2], -q[4], q[3], q[5] + 8.0f, -q[1] };		// (Recast mins, maxs)
		job->hazards.insert( job->hazards.end(), box, box + 6 );
	}

	rcConfig &c = job->base;
	memset( &c, 0, sizeof( c ) );
	c.cs = cfg->cellSize;
	c.ch = cfg->cellHeight;
	c.walkableSlopeAngle = cfg->slope;
	c.walkableHeight = (int)ceilf( cfg->crouchHeight / c.ch );
	c.walkableClimb = (int)floorf( cfg->climb / c.ch );
	c.walkableRadius = (int)ceilf( cfg->radius / c.cs );
	c.maxEdgeLen = (int)( 256.0f / c.cs );
	c.maxSimplificationError = 0.5f;
	c.minRegionArea = 8 * 8;
	c.mergeRegionArea = 20 * 20;
	c.maxVertsPerPoly = 6;
	c.tileSize = cfg->tileSize;
	c.borderSize = c.walkableRadius + 3;
	c.width = c.tileSize + c.borderSize * 2;
	c.height = c.tileSize + c.borderSize * 2;
	c.detailSampleDist = c.cs * 6.0f;
	c.detailSampleMaxError = c.ch * 1.0f;
	rcVcopy( c.bmin, bmin );
	rcVcopy( c.bmax, bmax );
	const float tw = c.tileSize * c.cs;
	job->tilesX = (int)ceilf( ( bmax[0] - bmin[0] ) / tw );
	job->tilesY = (int)ceilf( ( bmax[2] - bmin[2] ) / tw );
	if ( job->tilesX < 1 ) job->tilesX = 1;
	if ( job->tilesY < 1 ) job->tilesY = 1;
	const int numTiles = job->tilesX * job->tilesY;
	// the triangles of each tile (its border too)
	job->tileTris.resize( numTiles );
	const float border = c.borderSize * c.cs + 1.0f;
	for ( int t = 0; t < numTris; t++ ) {
		const float *v = &job->verts[t * 9];
		float lo[2] = { v[0], v[2] }, hi[2] = { v[0], v[2] };
		for ( int k = 1; k < 3; k++ ) {
			lo[0] = v[k * 3] < lo[0] ? v[k * 3] : lo[0];
			hi[0] = v[k * 3] > hi[0] ? v[k * 3] : hi[0];
			lo[1] = v[k * 3 + 2] < lo[1] ? v[k * 3 + 2] : lo[1];
			hi[1] = v[k * 3 + 2] > hi[1] ? v[k * 3 + 2] : hi[1];
		}
		int x0 = (int)floorf( ( lo[0] - border - bmin[0] ) / tw ), x1 = (int)floorf( ( hi[0] + border - bmin[0] ) / tw );
		int y0 = (int)floorf( ( lo[1] - border - bmin[2] ) / tw ), y1 = (int)floorf( ( hi[1] + border - bmin[2] ) / tw );
		x0 = x0 < 0 ? 0 : x0;
		y0 = y0 < 0 ? 0 : y0;
		x1 = x1 >= job->tilesX ? job->tilesX - 1 : x1;
		y1 = y1 >= job->tilesY ? job->tilesY - 1 : y1;
		for ( int y = y0; y <= y1; y++ ) {
			for ( int x = x0; x <= x1; x++ ) {
				job->tileTris[x + y * job->tilesX].push_back( t );
			}
		}
	}
	// ...and the solid brushes of each
	job->tileSolids.resize( numTiles );
	for ( size_t b = 0; b + 6 <= geo.solidBounds.size(); b += 6 ) {
		const float *q = &geo.solidBounds[b];		// Quake mins, maxs: Recast x = x, z from -maxs y to -mins y
		int x0 = (int)floorf( ( q[0] - border - bmin[0] ) / tw ), x1 = (int)floorf( ( q[3] + border - bmin[0] ) / tw );
		int y0 = (int)floorf( ( -q[4] - border - bmin[2] ) / tw ), y1 = (int)floorf( ( -q[1] + border - bmin[2] ) / tw );
		x0 = x0 < 0 ? 0 : x0;
		y0 = y0 < 0 ? 0 : y0;
		x1 = x1 >= job->tilesX ? job->tilesX - 1 : x1;
		y1 = y1 >= job->tilesY ? job->tilesY - 1 : y1;
		for ( int y = y0; y <= y1; y++ ) {
			for ( int x = x0; x <= x1; x++ ) {
				job->tileSolids[x + y * job->tilesX].push_back( (int)( b / 6 ) );
			}
		}
	}
	job->results.resize( numTiles );
	job->next = 0;
	job->failed = 0;
	job->polys = 0;
	const int threads = cfg->threads < 1 ? 1 : cfg->threads > 16 ? 16 : cfg->threads;
	std::vector<std::thread> pool;
	for ( int i = 1; i < threads; i++ ) {
		pool.emplace_back( BuildWorker, job );
	}
	BuildWorker( job );
	for ( size_t i = 0; i < pool.size(); i++ ) {
		pool[i].join();
	}
	const int aborted = abort && abort->load();
	for ( int i = 0; i < numTiles; i++ ) {
		if ( job->results[i].data ) {
			if ( aborted ) {
				dtFree( job->results[i].data );
			} else {
				out->tiles.push_back( job->results[i] );
			}
		}
	}
	rcVcopy( out->orig, bmin );
	out->tileWidth = tw;
	out->tilesX = job->tilesX;
	out->tilesY = job->tilesY;
	out->triangles = numTris;
	out->brushes = geo.brushes;
	out->patches = geo.patches;
	out->statics = geo.statics;
	out->hazards = (int)( geo.hazards.size() / 6 );
	out->polys = job->polys;
	out->failedTiles = job->failed;
	delete job;
	out->ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>( std::chrono::steady_clock::now() - t0 ).count();
	if ( aborted ) {
		snprintf( err, errSize, "aborted" );
		return 0;
	}
	if ( out->tiles.empty() ) {
		snprintf( err, errSize, "no walkable tiles (%d failed)", out->failedTiles );
		return 0;
	}
	return 1;
}

void CoopNav_FreeBuilt( coopNavBuilt_t *built ) {
	for ( size_t i = 0; i < built->tiles.size(); i++ ) {
		dtFree( built->tiles[i].data );
	}
	built->tiles.clear();
}

// ---------------------------------------------------------------- the cache file

#define CACHE_MAGIC		0x56414e43		// "CNAV"

static void PutInt( std::vector<unsigned char> &o, int32_t v ) {
	for ( int i = 0; i < 4; i++ ) {
		o.push_back( (unsigned char)( (uint32_t)v >> ( 8 * i ) ) );
	}
}
static void PutFloat( std::vector<unsigned char> &o, float f ) {
	int32_t v;
	memcpy( &v, &f, 4 );
	PutInt( o, v );
}
static int32_t GetInt( const unsigned char *p ) {
	return (int32_t)( (uint32_t)p[0] | ( (uint32_t)p[1] << 8 ) | ( (uint32_t)p[2] << 16 ) | ( (uint32_t)p[3] << 24 ) );
}
static float GetFloat( const unsigned char *p ) {
	const int32_t v = GetInt( p );
	float f;
	memcpy( &f, &v, 4 );
	return f;
}

static int CacheVersion( void ) {
	return COOPNAV_VERSION * 1000 + DT_NAVMESH_VERSION * 10 + (int)sizeof( dtPolyRef );
}

void CoopNav_Serialize( const coopNavBuilt_t *built, uint64_t key, std::vector<unsigned char> &out ) {
	out.clear();
	PutInt( out, CACHE_MAGIC );
	PutInt( out, CacheVersion() );
	PutInt( out, (int32_t)( key & 0xffffffffu ) );
	PutInt( out, (int32_t)( key >> 32 ) );
	for ( int k = 0; k < 3; k++ ) {
		PutFloat( out, built->orig[k] );
	}
	PutFloat( out, built->tileWidth );
	PutInt( out, built->tilesX );
	PutInt( out, built->tilesY );
	PutInt( out, (int)built->tiles.size() );
	for ( size_t i = 0; i < built->tiles.size(); i++ ) {
		const coopNavTile_t &t = built->tiles[i];
		PutInt( out, t.x );
		PutInt( out, t.y );
		PutInt( out, t.size );
		out.insert( out.end(), t.data, t.data + t.size );
	}
}

int CoopNav_Deserialize( const void *data, size_t len, uint64_t key, coopNavBuilt_t *out ) {
	const unsigned char *p = (const unsigned char *)data, *end = p + len;
	*out = coopNavBuilt_t();
	if ( len < 48 || GetInt( p ) != CACHE_MAGIC || GetInt( p + 4 ) != CacheVersion()
		|| (uint32_t)GetInt( p + 8 ) != (uint32_t)( key & 0xffffffffu ) || (uint32_t)GetInt( p + 12 ) != (uint32_t)( key >> 32 ) ) {
		return 0;
	}
	for ( int k = 0; k < 3; k++ ) {
		out->orig[k] = GetFloat( p + 16 + 4 * k );
	}
	out->tileWidth = GetFloat( p + 28 );
	out->tilesX = GetInt( p + 32 );
	out->tilesY = GetInt( p + 36 );
	const int count = GetInt( p + 40 );
	p += 44;
	if ( out->tilesX < 1 || out->tilesY < 1 || out->tilesX > 4096 || out->tilesY > 4096 || count < 0
		|| count > out->tilesX * out->tilesY || !( out->tileWidth > 0.0f ) ) {
		return 0;
	}
	for ( int i = 0; i < count; i++ ) {
		if ( end - p < 12 ) {
			CoopNav_FreeBuilt( out );
			return 0;
		}
		coopNavTile_t t;
		t.x = GetInt( p );
		t.y = GetInt( p + 4 );
		t.size = GetInt( p + 8 );
		p += 12;
		if ( t.size <= (int)sizeof( dtMeshHeader ) || end - p < t.size ) {
			CoopNav_FreeBuilt( out );
			return 0;
		}
		t.data = (unsigned char *)dtAlloc( t.size, DT_ALLOC_PERM );
		if ( !t.data ) {
			CoopNav_FreeBuilt( out );
			return 0;
		}
		memcpy( t.data, p, t.size );
		p += t.size;
		const dtMeshHeader *h = (const dtMeshHeader *)t.data;
		if ( h->magic != DT_NAVMESH_MAGIC || h->version != DT_NAVMESH_VERSION || h->x != t.x || h->y != t.y ) {
			dtFree( t.data );
			CoopNav_FreeBuilt( out );
			return 0;
		}
		out->tiles.push_back( t );
	}
	return p == end;
}

// ---------------------------------------------------------------- queries

struct coopNavMesh_s {
	dtNavMesh			*nav;
	dtNavMeshQuery		*query;
	dtQueryFilter		filter;
	std::vector<int>	tileBase;		// per tile slot: its first polygon's index in comp
	std::vector<int>	comp;			// per polygon: its connected piece
	int					numPolys, numComps;
	dtPolyRef			path[MAX_PATH_POLYS];
	std::vector<int>	lastPath;		// polygon indexes of the last way found (sorted)
};

static int PolyIndex( const coopNavMesh_t *m, dtPolyRef ref ) {
	unsigned int salt, it, ip;
	m->nav->decodePolyId( ref, salt, it, ip );
	if ( it >= m->tileBase.size() ) {
		return -1;
	}
	return m->tileBase[it] + (int)ip;
}

static void LabelComponents( coopNavMesh_t *m ) {
	const dtNavMesh *nav = m->nav;
	const int maxTiles = nav->getMaxTiles();
	m->tileBase.assign( maxTiles, 0 );
	int total = 0;
	for ( int i = 0; i < maxTiles; i++ ) {
		m->tileBase[i] = total;
		const dtMeshTile *t = nav->getTile( i );
		if ( t && t->header ) {
			total += t->header->polyCount;
		}
	}
	m->numPolys = total;
	m->comp.assign( total, -1 );
	m->numComps = 0;
	std::vector<std::pair<int, int> > stack;		// (tile, poly)
	for ( int i = 0; i < maxTiles; i++ ) {
		const dtMeshTile *t = nav->getTile( i );
		if ( !t || !t->header ) {
			continue;
		}
		for ( int p = 0; p < t->header->polyCount; p++ ) {
			if ( m->comp[m->tileBase[i] + p] >= 0 ) {
				continue;
			}
			const int c = m->numComps++;
			m->comp[m->tileBase[i] + p] = c;
			stack.push_back( std::make_pair( i, p ) );
			while ( !stack.empty() ) {
				const std::pair<int, int> cur = stack.back();
				stack.pop_back();
				const dtMeshTile *ct = nav->getTile( cur.first );
				const dtPoly &poly = ct->polys[cur.second];
				for ( unsigned int l = poly.firstLink; l != DT_NULL_LINK; l = ct->links[l].next ) {
					const dtPolyRef ref = ct->links[l].ref;
					unsigned int salt, it, ip;
					nav->decodePolyId( ref, salt, it, ip );
					if ( (int)it >= maxTiles ) {
						continue;
					}
					const int idx = m->tileBase[it] + (int)ip;
					if ( idx >= 0 && idx < total && m->comp[idx] < 0 ) {
						m->comp[idx] = c;
						stack.push_back( std::make_pair( (int)it, (int)ip ) );
					}
				}
			}
		}
	}
}

coopNavMesh_t *CoopNav_CreateMesh( coopNavBuilt_t *built ) {
	coopNavMesh_t *m = new coopNavMesh_t;
	m->nav = dtAllocNavMesh();
	m->query = dtAllocNavMeshQuery();
	dtNavMeshParams params;
	memset( &params, 0, sizeof( params ) );
	rcVcopy( params.orig, built->orig );
	params.tileWidth = built->tileWidth;
	params.tileHeight = built->tileWidth;
	params.maxTiles = built->tilesX * built->tilesY;
	params.maxPolys = 1 << 16;
	if ( !m->nav || !m->query || dtStatusFailed( m->nav->init( &params ) ) ) {
		CoopNav_FreeBuilt( built );
		CoopNav_FreeMesh( m );
		return NULL;
	}
	for ( size_t i = 0; i < built->tiles.size(); i++ ) {
		coopNavTile_t &t = built->tiles[i];
		if ( dtStatusFailed( m->nav->addTile( t.data, t.size, DT_TILE_FREE_DATA, 0, NULL ) ) ) {
			dtFree( t.data );
		}
		t.data = NULL;
	}
	built->tiles.clear();
	if ( dtStatusFailed( m->query->init( m->nav, QUERY_NODES ) ) ) {
		CoopNav_FreeMesh( m );
		return NULL;
	}
	m->filter.setIncludeFlags( 0xffff );
	m->filter.setExcludeFlags( 0 );
	m->filter.setAreaCost( COOPNAV_AREA_WALK, 1.0f );
	m->filter.setAreaCost( COOPNAV_AREA_CROUCH, 2.0f );
	LabelComponents( m );
	return m;
}

void CoopNav_FreeMesh( coopNavMesh_t *mesh ) {
	if ( !mesh ) {
		return;
	}
	dtFreeNavMeshQuery( mesh->query );
	dtFreeNavMesh( mesh->nav );
	delete mesh;
}

int CoopNav_MeshPolys( const coopNavMesh_t *mesh ) {
	return mesh ? mesh->numPolys : 0;
}

int CoopNav_MeshComponents( const coopNavMesh_t *mesh ) {
	return mesh ? mesh->numComps : 0;
}

static unsigned *randomSeed;
static float RandomFloat( void ) {
	*randomSeed = *randomSeed * 1103515245u + 12345u;
	return (float)( ( *randomSeed >> 8 ) & 0xffffff ) / 16777216.0f;
}

int CoopNav_RandomPoint( coopNavMesh_t *mesh, unsigned *seed, float out[3] ) {
	if ( !mesh || !seed ) {
		return 0;
	}
	randomSeed = seed;		// (the queries run on the game's thread only)
	dtPolyRef ref;
	float pt[3];
	if ( dtStatusFailed( mesh->query->findRandomPoint( &mesh->filter, RandomFloat, &ref, pt ) ) || !ref ) {
		return 0;
	}
	ToQ( pt, out );
	return 1;
}

// the polygon under a spot: first close by (the floor we stand on), then wider
static dtPolyRef NearestPoly( coopNavMesh_t *m, const float q[3], float *rcPt, float *off ) {
	float c[3];
	ToRc( q, c );
	static const float ext[3][3] = { { 20, 40, 20 }, { 48, 80, 48 }, { 96, 128, 96 } };
	for ( int i = 0; i < 3; i++ ) {
		dtPolyRef ref = 0;
		if ( dtStatusSucceed( m->query->findNearestPoly( c, ext[i], &m->filter, &ref, rcPt ) ) && ref ) {
			*off = dtVdist( c, rcPt );
			return ref;
		}
	}
	return 0;
}

int CoopNav_StartPiece( coopNavMesh_t *mesh, const float p[3] ) {
	float rcPt[3], off;
	const dtPolyRef ref = mesh ? NearestPoly( mesh, p, rcPt, &off ) : 0;
	const int idx = ref ? PolyIndex( mesh, ref ) : -1;
	return idx < 0 || idx >= mesh->numPolys ? -1 : mesh->comp[idx];
}

int CoopNav_Nearest( coopNavMesh_t *mesh, const float p[3], float across, float up, float out[3] ) {
	float c[3], pt[3];
	ToRc( p, c );
	const float ext[3] = { across, up, across };
	dtPolyRef ref = 0;
	if ( !mesh || dtStatusFailed( mesh->query->findNearestPoly( c, ext, &mesh->filter, &ref, pt ) ) || !ref ) {
		return 0;
	}
	ToQ( pt, out );
	return 1;
}

int CoopNav_PieceAt( coopNavMesh_t *mesh, const float p[3], float across, float up, float out[3] ) {
	float c[3], pt[3];
	ToRc( p, c );
	const float ext[3] = { across, up, across };
	dtPolyRef ref = 0;
	if ( !mesh || dtStatusFailed( mesh->query->findNearestPoly( c, ext, &mesh->filter, &ref, pt ) ) || !ref ) {
		return -1;
	}
	const int idx = PolyIndex( mesh, ref );
	if ( idx < 0 || idx >= mesh->numPolys ) {
		return -1;
	}
	if ( out ) {
		ToQ( pt, out );
	}
	return mesh->comp[idx];
}

int CoopNav_EdgeSpots( coopNavMesh_t *m, float step, std::vector<float> &out ) {
	out.clear();
	if ( !m || step < 1 ) {
		return 0;
	}
	const dtNavMesh *nav = m->nav;
	for ( int i = 0; i < nav->getMaxTiles(); i++ ) {
		const dtMeshTile *t = nav->getTile( i );
		if ( !t || !t->header ) {
			continue;
		}
		for ( int p = 0; p < t->header->polyCount; p++ ) {
			const dtPoly &poly = t->polys[p];
			if ( poly.getType() != DT_POLYTYPE_GROUND ) {
				continue;
			}
			const int idx = m->tileBase[i] + p;
			const int comp = idx >= 0 && idx < m->numPolys ? m->comp[idx] : -1;
			float c[3] = { 0, 0, 0 };
			for ( int v = 0; v < poly.vertCount; v++ ) {
				float q[3];
				ToQ( &t->verts[poly.verts[v] * 3], q );
				dtVadd( c, c, q );
			}
			dtVscale( c, c, 1.0f / poly.vertCount );
			for ( int v = 0; v < poly.vertCount; v++ ) {
				if ( poly.neis[v] ) {
					continue;
				}
				float a[3], b[3];
				ToQ( &t->verts[poly.verts[v] * 3], a );
				ToQ( &t->verts[poly.verts[( v + 1 ) % poly.vertCount] * 3], b );
				const float ex = b[0] - a[0], ey = b[1] - a[1];
				const float len = sqrtf( ex * ex + ey * ey );
				if ( len < 1 ) {
					continue;
				}
				float nx = ey / len, ny = -ex / len;		// a side of the edge: the one away from the middle
				const float mx = ( a[0] + b[0] ) * 0.5f - c[0], my = ( a[1] + b[1] ) * 0.5f - c[1];
				if ( nx * mx + ny * my < 0 ) {
					nx = -nx;
					ny = -ny;
				}
				const int n = (int)( len / step ) + 1;
				for ( int k = 0; k < n; k++ ) {
					const float f = ( k + 0.5f ) / n;
					const float s6[6] = { a[0] + ( b[0] - a[0] ) * f, a[1] + ( b[1] - a[1] ) * f, a[2] + ( b[2] - a[2] ) * f, nx, ny,
						(float)comp };
					out.insert( out.end(), s6, s6 + 6 );
				}
			}
		}
	}
	return (int)( out.size() / 6 );
}

int CoopNav_PiecesAhead( coopNavMesh_t *m, const float p[3], const float dir[2], float reach, float down, float up,
	float minDot, int fromComp, int maxOut, std::vector<float> &out ) {
	out.clear();
	if ( !m ) {
		return 0;
	}
	const float mid[3] = { p[0], p[1], p[2] + ( up - down ) * 0.5f };
	float c[3];
	ToRc( mid, c );
	const float ext[3] = { reach, ( up + down ) * 0.5f, reach };
	static dtPolyRef polys[2048];
	int n = 0;
	m->query->queryPolygons( c, ext, &m->filter, polys, &n, 2048 );
	std::vector<std::pair<float, int> > best;		// per piece: (distance, index into hits)
	std::vector<float> hits;
	for ( int i = 0; i < n; i++ ) {
		const int idx = PolyIndex( m, polys[i] );
		if ( idx < 0 || idx >= m->numPolys || m->comp[idx] == fromComp ) {
			continue;
		}
		float pr[3], cr[3], q[3];
		ToRc( p, pr );
		if ( dtStatusFailed( m->query->closestPointOnPoly( polys[i], pr, cr, NULL ) ) ) {
			continue;
		}
		ToQ( cr, q );
		const float dx = q[0] - p[0], dy = q[1] - p[1], dz = q[2] - p[2];
		const float d = sqrtf( dx * dx + dy * dy );
		if ( d > reach || dz < -down || dz > up || d < 1 || ( dx * dir[0] + dy * dir[1] ) / d < minDot ) {
			continue;
		}
		const int comp = m->comp[idx];
		size_t k = 0;
		for ( ; k < best.size() && (int)hits[best[k].second * 4 + 3] != comp; k++ ) {
		}
		if ( k == best.size() ) {
			best.push_back( std::make_pair( d, (int)( hits.size() / 4 ) ) );
			const float h[4] = { q[0], q[1], q[2], (float)comp };
			hits.insert( hits.end(), h, h + 4 );
		} else if ( d < best[k].first ) {
			best[k].first = d;
			float *h = &hits[best[k].second * 4];
			h[0] = q[0];
			h[1] = q[1];
			h[2] = q[2];
		}
	}
	std::sort( best.begin(), best.end() );
	for ( size_t k = 0; k < best.size() && (int)k < maxOut; k++ ) {
		out.insert( out.end(), &hits[best[k].second * 4], &hits[best[k].second * 4] + 4 );
	}
	return (int)( out.size() / 4 );
}

int CoopNav_FindPath( coopNavMesh_t *m, const float from[3], const float to[3], float ( *out )[3], unsigned char *areas,
	int maxOut, coopNavPathInfo_t *info ) {
	memset( info, 0, sizeof( *info ) );
	info->startComp = info->goalComp = -1;
	if ( !m ) {
		info->status = COOPNAV_PATH_FAIL;
		return 0;
	}
	float sp[3], ep[3];
	const dtPolyRef startRef = NearestPoly( m, from, sp, &info->startOff );
	if ( !startRef ) {
		info->status = COOPNAV_PATH_NOSTART;
		return 0;
	}
	const dtPolyRef endRef = NearestPoly( m, to, ep, &info->goalOff );
	if ( !endRef ) {
		info->status = COOPNAV_PATH_NOGOAL;
		return 0;
	}
	const int si = PolyIndex( m, startRef ), gi = PolyIndex( m, endRef );
	info->startComp = si >= 0 && si < m->numPolys ? m->comp[si] : -1;
	info->goalComp = gi >= 0 && gi < m->numPolys ? m->comp[gi] : -1;
	int npath = 0;
	const dtStatus st = m->query->findPath( startRef, endRef, sp, ep, &m->filter, m->path, &npath, MAX_PATH_POLYS );
	if ( dtStatusFailed( st ) || !npath ) {
		info->status = COOPNAV_PATH_FAIL;
		return 0;
	}
	info->polys = npath;
	m->lastPath.clear();
	for ( int i = 0; i < npath; i++ ) {
		const int idx = PolyIndex( m, m->path[i] );
		if ( idx >= 0 ) {
			m->lastPath.push_back( idx );
		}
	}
	std::sort( m->lastPath.begin(), m->lastPath.end() );
	const int partial = m->path[npath - 1] != endRef;
	if ( partial ) {
		float c[3];
		m->query->closestPointOnPoly( m->path[npath - 1], ep, c, NULL );
		dtVcopy( ep, c );
	}
	std::vector<float> straight( maxOut * 3 );
	std::vector<unsigned char> flags( maxOut );
	std::vector<dtPolyRef> refs( maxOut );
	int n = 0;
	if ( dtStatusFailed( m->query->findStraightPath( sp, ep, m->path, npath, straight.data(), flags.data(), refs.data(), &n,
		maxOut, DT_STRAIGHTPATH_ALL_CROSSINGS ) ) || n < 1 ) {
		info->status = COOPNAV_PATH_FAIL;
		return 0;
	}
	for ( int i = 0; i < n; i++ ) {
		ToQ( &straight[i * 3], out[i] );
		if ( areas ) {
			unsigned char a = COOPNAV_AREA_WALK;
			if ( refs[i] ) {
				m->nav->getPolyArea( refs[i], &a );
			}
			areas[i] = a;
		}
	}
	info->status = partial ? COOPNAV_PATH_PARTIAL : COOPNAV_PATH_FULL;
	ToQ( ep, info->reached );
	return n;
}

// ---------------------------------------------------------------- the view

int CoopNav_CollectView( coopNavMesh_t *m, const float centre[3], float radius, int maxPolys, int maxEdges, coopNavView_t *out ) {
	out->verts.clear();
	out->polyFirst.clear();
	out->polyCount.clear();
	out->polyArea.clear();
	out->polyFlags.clear();
	out->edges.clear();
	out->inRadius = 0;
	if ( !m ) {
		return 0;
	}
	float c[3], pt[3], off;
	ToRc( centre, c );
	const dtPolyRef here = NearestPoly( m, centre, pt, &off );
	const int hereIdx = here ? PolyIndex( m, here ) : -1;
	const int hereComp = hereIdx >= 0 && hereIdx < m->numPolys ? m->comp[hereIdx] : -1;
	// the polygons near: (distance squared, tile, poly)
	struct cand_t {
		float	d;
		int		tile, poly;
	};
	std::vector<cand_t> cands;
	const dtNavMesh *nav = m->nav;
	const float r2 = radius * radius;
	for ( int i = 0; i < nav->getMaxTiles(); i++ ) {
		const dtMeshTile *t = nav->getTile( i );
		if ( !t || !t->header ) {
			continue;
		}
		const float *bmin = t->header->bmin, *bmax = t->header->bmax;
		const float dx = c[0] < bmin[0] ? bmin[0] - c[0] : c[0] > bmax[0] ? c[0] - bmax[0] : 0.0f;
		const float dz = c[2] < bmin[2] ? bmin[2] - c[2] : c[2] > bmax[2] ? c[2] - bmax[2] : 0.0f;
		if ( dx * dx + dz * dz > r2 ) {
			continue;
		}
		for ( int p = 0; p < t->header->polyCount; p++ ) {
			const dtPoly &poly = t->polys[p];
			if ( poly.getType() != DT_POLYTYPE_GROUND || poly.vertCount < 3 ) {
				continue;
			}
			float mid[3] = { 0, 0, 0 };
			for ( int v = 0; v < poly.vertCount; v++ ) {
				dtVadd( mid, mid, &t->verts[poly.verts[v] * 3] );
			}
			dtVscale( mid, mid, 1.0f / poly.vertCount );
			const float ex = mid[0] - c[0], ey = mid[1] - c[1], ez = mid[2] - c[2];
			if ( ex * ex + ez * ez > r2 || ey > 768.0f || ey < -768.0f ) {
				continue;
			}
			cand_t cd = { ex * ex + ez * ez + 4.0f * ey * ey, i, p };
			cands.push_back( cd );
		}
	}
	out->inRadius = (int)cands.size();
	if ( (int)cands.size() > maxPolys ) {
		std::nth_element( cands.begin(), cands.begin() + maxPolys, cands.end(), []( const cand_t &a, const cand_t &b ) { return a.d < b.d; } );
		cands.resize( maxPolys );
	}
	std::sort( cands.begin(), cands.end(), []( const cand_t &a, const cand_t &b ) { return a.d < b.d; } );
	for ( size_t k = 0; k < cands.size(); k++ ) {
		const dtMeshTile *t = nav->getTile( cands[k].tile );
		const dtPoly &poly = t->polys[cands[k].poly];
		const int idx = m->tileBase[cands[k].tile] + cands[k].poly;
		unsigned char flags = 0;
		if ( hereComp >= 0 && idx < m->numPolys && m->comp[idx] == hereComp ) {
			flags |= COOPNAV_VIEW_REACH;
		}
		if ( std::binary_search( m->lastPath.begin(), m->lastPath.end(), idx ) ) {
			flags |= COOPNAV_VIEW_PATH;
		}
		out->polyFirst.push_back( (int)( out->verts.size() / 3 ) );
		out->polyCount.push_back( poly.vertCount );
		out->polyArea.push_back( poly.getArea() );
		out->polyFlags.push_back( flags );
		for ( int v = 0; v < poly.vertCount; v++ ) {
			float q[3];
			ToQ( &t->verts[poly.verts[v] * 3], q );
			q[2] += 2.0f;
			out->verts.insert( out->verts.end(), q, q + 3 );
		}
		for ( int v = 0; v < poly.vertCount && (int)( out->edges.size() / 6 ) < maxEdges; v++ ) {
			if ( poly.neis[v] ) {
				continue;		// a neighbour (or another tile's): no wall there
			}
			const int a = out->polyFirst.back() + v, b = out->polyFirst.back() + ( v + 1 ) % poly.vertCount;
			out->edges.insert( out->edges.end(), &out->verts[a * 3], &out->verts[a * 3] + 3 );
			out->edges.insert( out->edges.end(), &out->verts[b * 3], &out->verts[b * 3] + 3 );
		}
	}
	return (int)out->polyFirst.size();
}
