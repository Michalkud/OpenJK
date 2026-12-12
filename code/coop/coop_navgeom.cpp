#include "coop_navgeom.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- the cache key

uint64_t CoopNav_Hash( const void *data, size_t len ) {
	const unsigned char *p = (const unsigned char *)data;
	uint64_t h = 14695981039346656037ULL;
	for ( size_t i = 0; i < len; i++ ) {
		h ^= p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

void CoopNav_CacheName( const char *map, uint64_t hash, int version, char *out, int outSize ) {
	char safe[64];
	int n = 0;
	for ( const char *c = map ? map : ""; *c && n < (int)sizeof( safe ) - 1; c++ ) {
		const char ch = *c;
		const int ok = ( ch >= 'a' && ch <= 'z' ) || ( ch >= 'A' && ch <= 'Z' ) || ( ch >= '0' && ch <= '9' ) || ch == '_' || ch == '-';
		safe[n++] = ok ? ( ( ch >= 'A' && ch <= 'Z' ) ? (char)( ch - 'A' + 'a' ) : ch ) : '_';
	}
	safe[n] = 0;
	snprintf( out, outSize, "coopnav/%s-%016llx-v%d.nav", n ? safe : "_", (unsigned long long)hash, version );
}

// ---------------------------------------------------------------- the BSP

#define BSP_LUMPS			18
#define LUMP_ENTITIES		0
#define LUMP_SHADERS		1
#define LUMP_PLANES			2
#define LUMP_NODES			3
#define LUMP_LEAFS			4
#define LUMP_LEAFBRUSHES	6
#define LUMP_MODELS			7
#define LUMP_BRUSHES		8
#define LUMP_BRUSHSIDES		9
#define LUMP_DRAWVERTS		10
#define LUMP_SURFACES		13

#define SIZE_SHADER		72		// name[64], surfaceFlags, contentFlags
#define SIZE_PLANE		16
#define SIZE_NODE		36
#define SIZE_LEAF		48
#define SIZE_MODEL		40
#define SIZE_BRUSH		12
#define SIZE_SIDE		12		// RBSP: planeNum, shaderNum, drawSurfNum
#define SIZE_VERT		80		// xyz, st, lightmap[4][2], normal, color[4][4]
#define SIZE_SURFACE	148		// qfiles.h dsurface_t (RBSP)
#define MST_PATCH		2

static int32_t RdInt( const unsigned char *p ) {
	return (int32_t)( (uint32_t)p[0] | ( (uint32_t)p[1] << 8 ) | ( (uint32_t)p[2] << 16 ) | ( (uint32_t)p[3] << 24 ) );
}

static float RdFloat( const unsigned char *p ) {
	const int32_t i = RdInt( p );
	float f;
	memcpy( &f, &i, 4 );
	return f;
}

int CoopNav_ParseBsp( const void *data, size_t len, coopNavBsp_t *out, char *err, int errSize ) {
	const unsigned char *d = (const unsigned char *)data;
	*out = coopNavBsp_t();
	if ( len < 8 + 8 * BSP_LUMPS || memcmp( d, "RBSP", 4 ) || RdInt( d + 4 ) != 1 ) {
		snprintf( err, errSize, "not a JK2 BSP (RBSP 1)" );
		return 0;
	}
	int ofs[BSP_LUMPS], num[BSP_LUMPS];
	static const int sizes[BSP_LUMPS] = { 1, SIZE_SHADER, SIZE_PLANE, SIZE_NODE, SIZE_LEAF, 4, 4, SIZE_MODEL, SIZE_BRUSH,
		SIZE_SIDE, SIZE_VERT, 4, 1, SIZE_SURFACE, 1, 1, 1, 1 };
	for ( int i = 0; i < BSP_LUMPS; i++ ) {
		ofs[i] = RdInt( d + 8 + 8 * i );
		const int l = RdInt( d + 12 + 8 * i );
		if ( ofs[i] < 0 || l < 0 || (size_t)ofs[i] + (size_t)l > len || l % sizes[i] ) {
			snprintf( err, errSize, "lump %d bad (ofs %d len %d)", i, ofs[i], l );
			return 0;
		}
		num[i] = l / sizes[i];
	}
	// shaders: contents, surface flags
	const int numShaders = num[LUMP_SHADERS];
	std::vector<int> shContents( numShaders ), shFlags( numShaders );
	for ( int i = 0; i < numShaders; i++ ) {
		const unsigned char *s = d + ofs[LUMP_SHADERS] + i * SIZE_SHADER;
		shFlags[i] = RdInt( s + 64 );
		shContents[i] = RdInt( s + 68 );
	}
	out->planes.resize( num[LUMP_PLANES] );
	for ( int i = 0; i < num[LUMP_PLANES]; i++ ) {
		const unsigned char *s = d + ofs[LUMP_PLANES] + i * SIZE_PLANE;
		for ( int k = 0; k < 3; k++ ) {
			out->planes[i].n[k] = RdFloat( s + 4 * k );
		}
		out->planes[i].d = RdFloat( s + 12 );
	}
	const int numPlanes = (int)out->planes.size();
	out->sidePlanes.resize( num[LUMP_BRUSHSIDES] );
	for ( int i = 0; i < num[LUMP_BRUSHSIDES]; i++ ) {
		const int p = RdInt( d + ofs[LUMP_BRUSHSIDES] + i * SIZE_SIDE );
		if ( p < 0 || p >= numPlanes ) {
			snprintf( err, errSize, "brush side %d: plane %d", i, p );
			return 0;
		}
		out->sidePlanes[i] = p;
	}
	out->brushes.resize( num[LUMP_BRUSHES] );
	for ( int i = 0; i < num[LUMP_BRUSHES]; i++ ) {
		const unsigned char *s = d + ofs[LUMP_BRUSHES] + i * SIZE_BRUSH;
		coopNavBrush_t &b = out->brushes[i];
		b.firstSide = RdInt( s );
		b.numSides = RdInt( s + 4 );
		const int sh = RdInt( s + 8 );
		if ( b.firstSide < 0 || b.numSides < 0 || b.firstSide + b.numSides > (int)out->sidePlanes.size() || sh < 0 || sh >= numShaders ) {
			snprintf( err, errSize, "brush %d bad", i );
			return 0;
		}
		b.contents = shContents[sh];
		if ( shFlags[sh] & COOPNAV_SURF_SLICK ) {
			b.contents &= ~COOPNAV_CONTENTS_SOLID;		// (the engine's JK2 hack, cm_load.cpp CMod_LoadBrushes)
		}
	}
	out->nodes.resize( num[LUMP_NODES] );
	for ( int i = 0; i < num[LUMP_NODES]; i++ ) {
		const unsigned char *s = d + ofs[LUMP_NODES] + i * SIZE_NODE;
		coopNavNode_t &n = out->nodes[i];
		n.plane = RdInt( s );
		n.children[0] = RdInt( s + 4 );
		n.children[1] = RdInt( s + 8 );
		if ( n.plane < 0 || n.plane >= numPlanes ) {
			snprintf( err, errSize, "node %d: plane %d", i, n.plane );
			return 0;
		}
	}
	out->leafBrushes.resize( num[LUMP_LEAFBRUSHES] );
	for ( int i = 0; i < num[LUMP_LEAFBRUSHES]; i++ ) {
		const int b = RdInt( d + ofs[LUMP_LEAFBRUSHES] + i * 4 );
		out->leafBrushes[i] = ( b >= 0 && b < (int)out->brushes.size() ) ? b : 0;
	}
	out->leafs.resize( num[LUMP_LEAFS] );
	for ( int i = 0; i < num[LUMP_LEAFS]; i++ ) {
		const unsigned char *s = d + ofs[LUMP_LEAFS] + i * SIZE_LEAF;
		coopNavLeaf_t &l = out->leafs[i];
		l.cluster = RdInt( s );
		l.firstBrush = RdInt( s + 40 );
		l.numBrushes = RdInt( s + 44 );
		if ( l.firstBrush < 0 || l.numBrushes < 0 || l.firstBrush + l.numBrushes > (int)out->leafBrushes.size() ) {
			l.firstBrush = l.numBrushes = 0;
		}
	}
	for ( size_t i = 0; i < out->nodes.size(); i++ ) {
		for ( int k = 0; k < 2; k++ ) {
			const int c = out->nodes[i].children[k];
			if ( c >= (int)out->nodes.size() || ( c < 0 && -c - 1 >= (int)out->leafs.size() ) ) {
				snprintf( err, errSize, "node %d: child %d", (int)i, c );
				return 0;
			}
		}
	}
	out->models.resize( num[LUMP_MODELS] );
	for ( int i = 0; i < num[LUMP_MODELS]; i++ ) {
		const unsigned char *s = d + ofs[LUMP_MODELS] + i * SIZE_MODEL;
		coopNavModel_t &m = out->models[i];
		for ( int k = 0; k < 3; k++ ) {
			m.mins[k] = RdFloat( s + 4 * k );
			m.maxs[k] = RdFloat( s + 12 + 4 * k );
		}
		m.firstSurface = RdInt( s + 24 );
		m.numSurfaces = RdInt( s + 28 );
		m.firstBrush = RdInt( s + 32 );
		m.numBrushes = RdInt( s + 36 );
		if ( m.firstBrush < 0 || m.numBrushes < 0 || m.firstBrush + m.numBrushes > (int)out->brushes.size() ) {
			m.firstBrush = m.numBrushes = 0;
		}
	}
	if ( out->models.empty() ) {
		snprintf( err, errSize, "no models" );
		return 0;
	}
	// patches: their control points
	const int numVerts = num[LUMP_DRAWVERTS];
	for ( int i = 0; i < num[LUMP_SURFACES]; i++ ) {
		const unsigned char *s = d + ofs[LUMP_SURFACES] + i * SIZE_SURFACE;
		if ( RdInt( s + 8 ) != MST_PATCH ) {
			continue;
		}
		const int sh = RdInt( s ), firstVert = RdInt( s + 12 ), nv = RdInt( s + 16 );
		const int w = RdInt( s + 140 ), h = RdInt( s + 144 );
		if ( sh < 0 || sh >= numShaders || w < 3 || h < 3 || !( w & 1 ) || !( h & 1 ) || w * h != nv || firstVert < 0
			|| firstVert + nv > numVerts ) {
			continue;
		}
		coopNavPatch_t p;
		p.surface = i;
		p.contents = shContents[sh];
		p.width = w;
		p.height = h;
		p.firstPoint = (int)( out->patchPoints.size() / 3 );
		for ( int k = 0; k < nv; k++ ) {
			const unsigned char *v = d + ofs[LUMP_DRAWVERTS] + ( firstVert + k ) * SIZE_VERT;
			out->patchPoints.push_back( RdFloat( v ) );
			out->patchPoints.push_back( RdFloat( v + 4 ) );
			out->patchPoints.push_back( RdFloat( v + 8 ) );
		}
		out->patches.push_back( p );
	}
	out->entities.assign( (const char *)d + ofs[LUMP_ENTITIES], strnlen( (const char *)d + ofs[LUMP_ENTITIES], num[LUMP_ENTITIES] ) );
	return 1;
}

// ---------------------------------------------------------------- brushes

#define WORLD_SIZE		131072.0
#define CLIP_EPSILON	0.01

typedef struct {
	double	x, y, z;
} dvec_t;

static dvec_t DV( double x, double y, double z ) {
	dvec_t v = { x, y, z };
	return v;
}
static dvec_t DSub( dvec_t a, dvec_t b ) { return DV( a.x - b.x, a.y - b.y, a.z - b.z ); }
static dvec_t DAdd( dvec_t a, dvec_t b ) { return DV( a.x + b.x, a.y + b.y, a.z + b.z ); }
static dvec_t DScale( dvec_t a, double s ) { return DV( a.x * s, a.y * s, a.z * s ); }
static double DDot( dvec_t a, dvec_t b ) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static dvec_t DCross( dvec_t a, dvec_t b ) { return DV( a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x ); }

// a huge square on the plane (q3map's BaseWindingForPlane)
static void BaseWinding( dvec_t n, double dist, std::vector<dvec_t> &w ) {
	const double ax = fabs( n.x ), ay = fabs( n.y ), az = fabs( n.z );
	dvec_t up = ( az >= ax && az >= ay ) ? DV( 1, 0, 0 ) : DV( 0, 0, 1 );
	up = DSub( up, DScale( n, DDot( up, n ) ) );
	up = DScale( up, 1.0 / sqrt( DDot( up, up ) ) );
	const dvec_t org = DScale( n, dist );
	const dvec_t right = DScale( DCross( up, n ), WORLD_SIZE );
	up = DScale( up, WORLD_SIZE );
	w.clear();
	w.push_back( DAdd( DSub( org, right ), up ) );
	w.push_back( DAdd( DAdd( org, right ), up ) );
	w.push_back( DSub( DAdd( org, right ), up ) );
	w.push_back( DSub( DSub( org, right ), up ) );
}

// keeps the part of w behind the plane (n.p <= dist)
static void ClipWinding( std::vector<dvec_t> &w, dvec_t n, double dist ) {
	const size_t count = w.size();
	if ( !count ) {
		return;
	}
	std::vector<double> dists( count );
	int front = 0, back = 0;
	for ( size_t i = 0; i < count; i++ ) {
		dists[i] = DDot( w[i], n ) - dist;
		front += dists[i] > CLIP_EPSILON;
		back += dists[i] < -CLIP_EPSILON;
	}
	if ( !front ) {
		return;			// all behind (or on it)
	}
	if ( !back ) {
		w.clear();		// all in front
		return;
	}
	std::vector<dvec_t> out;
	out.reserve( count + 4 );
	for ( size_t i = 0; i < count; i++ ) {
		const dvec_t &p = w[i];
		const dvec_t &q = w[( i + 1 ) % count];
		const double dp = dists[i], dq = dists[( i + 1 ) % count];
		if ( dp <= CLIP_EPSILON ) {
			out.push_back( p );
		}
		if ( ( dp > CLIP_EPSILON && dq < -CLIP_EPSILON ) || ( dp < -CLIP_EPSILON && dq > CLIP_EPSILON ) ) {
			const double t = dp / ( dp - dq );
			out.push_back( DAdd( p, DScale( DSub( q, p ), t ) ) );
		}
	}
	w.swap( out );
}

int CoopNav_BrushTris( const coopNavPlane_t *planes, int numPlanes, const float offset[3], std::vector<float> &tris ) {
	const dvec_t off = offset ? DV( offset[0], offset[1], offset[2] ) : DV( 0, 0, 0 );
	int added = 0;
	std::vector<dvec_t> w;
	for ( int i = 0; i < numPlanes; i++ ) {
		const dvec_t n = DV( planes[i].n[0], planes[i].n[1], planes[i].n[2] );
		if ( DDot( n, n ) < 0.5 ) {
			continue;
		}
		BaseWinding( n, planes[i].d, w );
		for ( int j = 0; j < numPlanes && w.size() >= 3; j++ ) {
			if ( j == i ) {
				continue;
			}
			const dvec_t m = DV( planes[j].n[0], planes[j].n[1], planes[j].n[2] );
			if ( DDot( m, n ) > 0.999 && fabs( planes[j].d - planes[i].d ) < 0.01 ) {
				continue;		// the same plane twice
			}
			ClipWinding( w, m, planes[j].d );
		}
		if ( w.size() < 3 ) {
			continue;
		}
		// its area (Newell) and which way it winds
		dvec_t area = DV( 0, 0, 0 );
		for ( size_t k = 1; k + 1 < w.size(); k++ ) {
			area = DAdd( area, DCross( DSub( w[k], w[0] ), DSub( w[k + 1], w[0] ) ) );
		}
		const double a = DDot( area, n );
		if ( fabs( a ) < 0.5 ) {		// (twice the area: a bevel, or a sliver)
			continue;
		}
		const int flip = a < 0;
		for ( size_t k = 1; k + 1 < w.size(); k++ ) {
			const dvec_t &p0 = w[0], &p1 = flip ? w[k + 1] : w[k], &p2 = flip ? w[k] : w[k + 1];
			const dvec_t v[3] = { DAdd( p0, off ), DAdd( p1, off ), DAdd( p2, off ) };
			for ( int t = 0; t < 3; t++ ) {
				tris.push_back( (float)v[t].x );
				tris.push_back( (float)v[t].y );
				tris.push_back( (float)v[t].z );
			}
			added++;
		}
	}
	return added;
}

// ---------------------------------------------------------------- patches

static void Bezier( const float *a, const float *b, const float *c, float t, float *out ) {
	const float u = 1.0f - t;
	for ( int k = 0; k < 3; k++ ) {
		out[k] = u * u * a[k] + 2.0f * u * t * b[k] + t * t * c[k];
	}
}

static void PushTriUp( const float *a, const float *b, const float *c, const float off[3], std::vector<float> &tris ) {
	const float e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
	const float nx = e1[1] * e2[2] - e1[2] * e2[1], ny = e1[2] * e2[0] - e1[0] * e2[2], nz = e1[0] * e2[1] - e1[1] * e2[0];
	if ( nx * nx + ny * ny + nz * nz < 1e-6f ) {
		return;			// (a degenerate piece: the curve's pinched corner)
	}
	const float *v[3] = { a, nz >= 0.0f ? b : c, nz >= 0.0f ? c : b };
	for ( int t = 0; t < 3; t++ ) {
		for ( int k = 0; k < 3; k++ ) {
			tris.push_back( v[t][k] + off[k] );
		}
	}
}

int CoopNav_PatchTris( const float *points, int width, int height, int subdiv, const float offset[3], std::vector<float> &tris ) {
	if ( width < 3 || height < 3 || !( width & 1 ) || !( height & 1 ) || subdiv < 1 ) {
		return 0;
	}
	const float zero[3] = { 0, 0, 0 };
	const float *off = offset ? offset : zero;
	const size_t before = tris.size();
	std::vector<float> grid( ( subdiv + 1 ) * ( subdiv + 1 ) * 3 );
	for ( int py = 0; py + 2 < height; py += 2 ) {
		for ( int px = 0; px + 2 < width; px += 2 ) {
			// control point (i, j): column px + i, row py + j
#define CP( i, j ) ( points + ( ( py + ( j ) ) * width + ( px + ( i ) ) ) * 3 )
			for ( int sy = 0; sy <= subdiv; sy++ ) {
				const float ty = (float)sy / subdiv;
				float r[3][3];
				for ( int i = 0; i < 3; i++ ) {
					Bezier( CP( i, 0 ), CP( i, 1 ), CP( i, 2 ), ty, r[i] );
				}
				for ( int sx = 0; sx <= subdiv; sx++ ) {
					Bezier( r[0], r[1], r[2], (float)sx / subdiv, &grid[( sy * ( subdiv + 1 ) + sx ) * 3] );
				}
			}
#undef CP
			for ( int sy = 0; sy < subdiv; sy++ ) {
				for ( int sx = 0; sx < subdiv; sx++ ) {
					const float *a = &grid[( sy * ( subdiv + 1 ) + sx ) * 3];
					const float *b = &grid[( sy * ( subdiv + 1 ) + sx + 1 ) * 3];
					const float *c = &grid[( ( sy + 1 ) * ( subdiv + 1 ) + sx + 1 ) * 3];
					const float *e = &grid[( ( sy + 1 ) * ( subdiv + 1 ) + sx ) * 3];
					PushTriUp( a, b, c, off, tris );
					PushTriUp( a, c, e, off, tris );
				}
			}
		}
	}
	return (int)( ( tris.size() - before ) / 9 );
}

// ---------------------------------------------------------------- points

int CoopNav_PointSolid( const coopNavBsp_t *bsp, const float p[3], int contentMask ) {
	if ( bsp->nodes.empty() || bsp->leafs.empty() ) {
		return 0;
	}
	int n = 0;
	while ( n >= 0 ) {
		const coopNavNode_t &node = bsp->nodes[n];
		const coopNavPlane_t &pl = bsp->planes[node.plane];
		const float d = pl.n[0] * p[0] + pl.n[1] * p[1] + pl.n[2] * p[2] - pl.d;
		n = node.children[d >= 0.0f ? 0 : 1];
	}
	const coopNavLeaf_t &leaf = bsp->leafs[-n - 1];
	if ( leaf.cluster < 0 ) {
		return 1;
	}
	for ( int i = 0; i < leaf.numBrushes; i++ ) {
		const coopNavBrush_t &b = bsp->brushes[bsp->leafBrushes[leaf.firstBrush + i]];
		if ( !( b.contents & contentMask ) || b.numSides <= 0 ) {
			continue;
		}
		int inside = 1;
		for ( int s = 0; s < b.numSides && inside; s++ ) {
			const coopNavPlane_t &pl = bsp->planes[bsp->sidePlanes[b.firstSide + s]];
			inside = pl.n[0] * p[0] + pl.n[1] * p[1] + pl.n[2] * p[2] - pl.d <= 0.0f;
		}
		if ( inside ) {
			return 1;
		}
	}
	return 0;
}

// ---------------------------------------------------------------- entities

// the next "token" of the entity text (quoted, or a brace); 0 at the end
static int EntToken( const char *&s, std::string &tok ) {
	while ( *s && (unsigned char)*s <= ' ' ) {
		s++;
	}
	if ( !*s ) {
		return 0;
	}
	tok.clear();
	if ( *s == '"' ) {
		s++;
		while ( *s && *s != '"' ) {
			tok += *s++;
		}
		if ( *s ) {
			s++;
		}
		return 1;
	}
	while ( *s && (unsigned char)*s > ' ' ) {
		tok += *s++;
	}
	return 1;
}

int CoopNav_StaticModels( const char *entities, std::vector<coopNavStatic_t> &out ) {
	const char *s = entities ? entities : "";
	std::string tok, key, classname, model, origin;
	int depth = 0, found = 0;
	while ( EntToken( s, tok ) ) {
		if ( tok == "{" ) {
			depth = 1;
			classname.clear();
			model.clear();
			origin.clear();
			continue;
		}
		if ( tok == "}" ) {
			if ( depth && classname == "func_static" && model.size() > 1 && model[0] == '*' ) {
				coopNavStatic_t st;
				st.model = atoi( model.c_str() + 1 );
				st.origin[0] = st.origin[1] = st.origin[2] = 0.0f;
				if ( !origin.empty() ) {
					sscanf( origin.c_str(), "%f %f %f", &st.origin[0], &st.origin[1], &st.origin[2] );
				}
				if ( st.model > 0 ) {
					out.push_back( st );
					found++;
				}
			}
			depth = 0;
			continue;
		}
		key = tok;
		if ( !EntToken( s, tok ) ) {
			break;
		}
		if ( key == "classname" ) {
			classname = tok;
		} else if ( key == "model" ) {
			model = tok;
		} else if ( key == "origin" ) {
			origin = tok;
		}
	}
	return found;
}

// ---------------------------------------------------------------- all of it

static void AddSolid( coopNavGeometry_t *out, const coopNavPlane_t *planes, int numPlanes, const float offset[3] );

static void AddModel( const coopNavBsp_t *bsp, int m, const float offset[3], int patchSubdiv, coopNavGeometry_t *out ) {
	const coopNavModel_t &model = bsp->models[m];
	std::vector<coopNavPlane_t> planes;
	for ( int i = 0; i < model.numBrushes; i++ ) {
		const coopNavBrush_t &b = bsp->brushes[model.firstBrush + i];
		const int solid = ( b.contents & COOPNAV_PLAYER_SOLID ) != 0;
		const int hazard = ( b.contents & COOPNAV_HAZARD ) != 0;
		if ( !solid && !hazard ) {
			continue;
		}
		planes.resize( b.numSides );
		for ( int s = 0; s < b.numSides; s++ ) {
			planes[s] = bsp->planes[bsp->sidePlanes[b.firstSide + s]];
		}
		if ( solid ) {
			AddSolid( out, planes.data(), b.numSides, offset );
			continue;
		}
		// a hazard: its box (its triangles' bounds)
		std::vector<float> t;
		if ( CoopNav_BrushTris( planes.data(), b.numSides, offset, t ) ) {
			float box[6] = { 1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f };
			for ( size_t k = 0; k < t.size(); k += 3 ) {
				for ( int c = 0; c < 3; c++ ) {
					box[c] = t[k + c] < box[c] ? t[k + c] : box[c];
					box[3 + c] = t[k + c] > box[3 + c] ? t[k + c] : box[3 + c];
				}
			}
			out->hazards.insert( out->hazards.end(), box, box + 6 );
		}
	}
	for ( size_t i = 0; i < bsp->patches.size(); i++ ) {
		const coopNavPatch_t &p = bsp->patches[i];
		if ( p.surface < model.firstSurface || p.surface >= model.firstSurface + model.numSurfaces
			|| !( p.contents & COOPNAV_PLAYER_SOLID ) ) {
			continue;
		}
		if ( CoopNav_PatchTris( &bsp->patchPoints[p.firstPoint * 3], p.width, p.height, patchSubdiv, offset, out->tris ) ) {
			out->patches++;
		}
	}
}

static void AddSolid( coopNavGeometry_t *out, const coopNavPlane_t *planes, int numPlanes, const float offset[3] ) {
	const size_t first = out->tris.size();
	if ( !CoopNav_BrushTris( planes, numPlanes, offset, out->tris ) ) {
		return;
	}
	out->brushes++;
	float box[6] = { 1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f };
	for ( size_t k = first; k < out->tris.size(); k += 3 ) {
		for ( int c = 0; c < 3; c++ ) {
			box[c] = out->tris[k + c] < box[c] ? out->tris[k + c] : box[c];
			box[3 + c] = out->tris[k + c] > box[3 + c] ? out->tris[k + c] : box[3 + c];
		}
	}
	if ( out->solidFirst.empty() ) {
		out->solidFirst.push_back( 0 );
	}
	for ( int s = 0; s < numPlanes; s++ ) {
		coopNavPlane_t pl = planes[s];
		if ( offset ) {
			pl.d += pl.n[0] * offset[0] + pl.n[1] * offset[1] + pl.n[2] * offset[2];
		}
		out->solidPlanes.push_back( pl );
	}
	out->solidFirst.push_back( (int)out->solidPlanes.size() );
	out->solidBounds.insert( out->solidBounds.end(), box, box + 6 );
}

void CoopNav_AddModel( const coopNavBsp_t *bsp, int model, const float origin[3], int patchSubdiv, coopNavGeometry_t *geo ) {
	if ( model > 0 && model < (int)bsp->models.size() ) {
		AddModel( bsp, model, origin, patchSubdiv, geo );
		geo->statics++;
	}
}

void CoopNav_AddBox( coopNavGeometry_t *geo, const float mins[3], const float maxs[3] ) {
	coopNavPlane_t planes[6];
	memset( planes, 0, sizeof( planes ) );
	for ( int axis = 0; axis < 3; axis++ ) {
		planes[axis * 2].n[axis] = 1.0f;
		planes[axis * 2].d = maxs[axis];
		planes[axis * 2 + 1].n[axis] = -1.0f;
		planes[axis * 2 + 1].d = -mins[axis];
	}
	AddSolid( geo, planes, 6, NULL );
}

void CoopNav_Geometry( const coopNavBsp_t *bsp, int patchSubdiv, coopNavGeometry_t *out ) {
	*out = coopNavGeometry_t();
	if ( bsp->models.empty() ) {
		return;
	}
	AddModel( bsp, 0, NULL, patchSubdiv, out );
	std::vector<coopNavStatic_t> statics;
	CoopNav_StaticModels( bsp->entities.c_str(), statics );
	for ( size_t i = 0; i < statics.size(); i++ ) {
		if ( statics[i].model < (int)bsp->models.size() ) {
			AddModel( bsp, statics[i].model, statics[i].origin, patchSubdiv, out );
			out->statics++;
		}
	}
}
