// DDGI (r_ddgi): shared bindings and functions of the compute passes in vk_ddgi.cpp.
// Light is kept in lightmap units: 1.0 = a raw lightmap byte of 255 before the
// overbright shift (R_ColorShiftLightingBytes).

#extension GL_EXT_ray_query : require

layout(set = 0, binding = 0) uniform accelerationStructureEXT u_tlas;

layout(std430, set = 0, binding = 1) readonly buffer Positions { vec4 positions[]; };	// xyz
layout(std430, set = 0, binding = 2) readonly buffer Indices { uint indices[]; };
// per triangle: [0] albedo rgb, emitted light; [1] normal xyz, lightmap page (-1 = none)
layout(std430, set = 0, binding = 3) readonly buffer Triangles { vec4 tris[]; };
layout(std430, set = 0, binding = 4) readonly buffer LightmapUV { vec2 lmuv[]; };		// per vertex, 0..1 in its page
// per light: [0] origin, type; [1] colour * photons, cut-off radius; [2] spot direction, radius by distance; [3] emitter normal
layout(std430, set = 0, binding = 5) readonly buffer Lights { vec4 lights[]; };
layout(std430, set = 0, binding = 6) readonly buffer LightCells { uvec2 lightCells[]; };	// first, count
layout(std430, set = 0, binding = 7) readonly buffer LightList { uint lightList[]; };
layout(std430, set = 0, binding = 8) buffer RayData { vec4 rayData[]; };				// radiance, hit distance
layout(std430, set = 0, binding = 9) buffer ProbeState { uint probeState[]; };			// bit 0 active, bits 8.. updates
layout(std430, set = 0, binding = 10) readonly buffer ActiveProbes { uint activeProbes[]; };
layout(set = 0, binding = 11, rgba16f) uniform image2D u_irradianceImage;
layout(set = 0, binding = 12, rg16f) uniform image2D u_distanceImage;
layout(set = 0, binding = 13) uniform sampler2D u_irradiance;
layout(set = 0, binding = 14) uniform sampler2D u_distance;
// per lightmap texel: [0] position, pixel index (as bits); [1] normal
layout(std430, set = 0, binding = 15) readonly buffer Texels { vec4 texels[]; };
layout(std430, set = 0, binding = 16) buffer DirectLight { vec4 direct[]; };			// per lightmap pixel
layout(std430, set = 0, binding = 17) buffer LightmapOut { uint lightmapOut[]; };		// rgba8 per lightmap pixel
layout(std430, set = 0, binding = 19) readonly buffer Baked { uint baked[]; };			// the baked lightmaps, rgba8
layout(std430, set = 0, binding = 20) buffer ProbeSummary { vec4 probeSummary[]; };	// r_ddgiDebug 5, 6: mean irradiance, state

layout(std140, set = 0, binding = 18) uniform Params {
	vec4 gridOrigin;		// xyz
	vec4 gridSpacing;		// xyz, w = max distance kept in the distance probes
	ivec4 gridDims;			// xyz, probes per atlas row
	ivec4 counts;			// probes in the grid, active probes, texels, rays per probe
	vec4 cellOrigin;		// light cells: xyz, cell size
	ivec4 cellDims;			// xyz, lights
	vec4 sunDir;			// xyz, 1 = there is a sun
	vec4 sunColor;			// rgb in lightmap units
	ivec4 lm;				// pages, page size, overbright shift, shadow ray cull mask
} P;

layout(push_constant) uniform Push {
	vec4 rot0, rot1, rot2;	// ray rotation of this update
	uint frame;
	uint probeOffset;		// first of the active probes updated now
	uint probeCount;
	uint mode;				// r_ddgiMode
	float hysteresis;
	float pointScale;		// r_ddgiScale
	float areaScale;		// r_ddgiAreaScale
	float sky;				// r_ddgiSky
	float indirect;			// r_ddgiIndirect
	float normalBias;
	float viewBias;
	uint texelOffset;
} PC;

#define IRR_N	6		// interior texels of an irradiance probe (8 with its border)
#define DIST_N	14		// interior texels of a distance probe (16 with its border)

#define LIGHT_POINT		0.0
#define LIGHT_LINEAR	1.0
#define LIGHT_SPOT		2.0
#define LIGHT_AREA		3.0

const float PI = 3.14159265;

vec2 sign_not_zero( vec2 v ) {
	return vec2( v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0 );
}

// direction -> [-1,1]^2 (octahedral)
vec2 oct_encode( vec3 n ) {
	n /= abs( n.x ) + abs( n.y ) + abs( n.z );
	vec2 p = n.xy;
	if ( n.z < 0.0 )
		p = ( 1.0 - abs( p.yx ) ) * sign_not_zero( p );
	return p;
}

vec3 oct_decode( vec2 p ) {
	vec3 n = vec3( p, 1.0 - abs( p.x ) - abs( p.y ) );
	if ( n.z < 0.0 )
		n.xy = ( 1.0 - abs( n.yx ) ) * sign_not_zero( n.xy );
	return normalize( n );
}

ivec3 probe_coords( int index ) {
	return ivec3( index % P.gridDims.x, ( index / P.gridDims.x ) % P.gridDims.y, index / ( P.gridDims.x * P.gridDims.y ) );
}

int probe_index( ivec3 c ) {
	return c.x + P.gridDims.x * ( c.y + P.gridDims.y * c.z );
}

vec3 probe_position( ivec3 c ) {
	return P.gridOrigin.xyz + vec3( c ) * P.gridSpacing.xyz;
}

// top left texel of a probe's tile, border included
ivec2 probe_tile( int index, int size ) {
	return ivec2( index % P.gridDims.w, index / P.gridDims.w ) * size;
}

vec2 probe_uv( int index, vec3 dir, int interior, vec2 atlasSize ) {
	vec2 tile = vec2( probe_tile( index, interior + 2 ) ) + 1.0;
	return ( tile + ( oct_encode( dir ) * 0.5 + 0.5 ) * float( interior ) ) / atlasSize;
}

// irradiance at P with normal N seen from V, from the 8 probes around it
vec3 ddgi_irradiance( vec3 pos, vec3 N, vec3 V ) {
	vec3 biased = pos + ( N * PC.normalBias + V * PC.viewBias );
	vec3 rel = ( biased - P.gridOrigin.xyz ) / P.gridSpacing.xyz;
	ivec3 base = clamp( ivec3( floor( rel ) ), ivec3( 0 ), P.gridDims.xyz - 2 );
	vec3 alpha = clamp( rel - vec3( base ), 0.0, 1.0 );
	vec2 irrSize = vec2( textureSize( u_irradiance, 0 ) );
	vec2 distSize = vec2( textureSize( u_distance, 0 ) );
	vec3 sum = vec3( 0.0 );
	float wsum = 0.0;

	for ( int i = 0; i < 8; i++ ) {
		ivec3 off = ivec3( i & 1, ( i >> 1 ) & 1, ( i >> 2 ) & 1 );
		ivec3 c = base + off;
		int index = probe_index( c );
		if ( ( probeState[index] & 1u ) == 0u )
			continue;

		vec3 ppos = probe_position( c );
		vec3 tri = mix( 1.0 - alpha, alpha, vec3( off ) );
		float w = 1.0;

		// smooth backface: probes behind the surface count less
		vec3 toProbe = normalize( ppos - pos );
		float wrap = ( dot( toProbe, N ) + 1.0 ) * 0.5;
		w *= wrap * wrap + 0.2;

		// visibility (Chebyshev) from the probe's distance moments
		vec3 fromProbe = biased - ppos;
		float r = length( fromProbe );
		vec2 moments = textureLod( u_distance, probe_uv( index, fromProbe / max( r, 0.0001 ), DIST_N, distSize ), 0.0 ).rg;
		float mean = moments.x;
		if ( r > mean ) {
			float variance = abs( moments.y - mean * mean );
			float d = r - mean;
			float cheb = variance / ( variance + d * d );
			w *= max( cheb * cheb * cheb, 0.0 );
		}

		w = max( 0.000001, w );
		if ( w < 0.2 )
			w *= w * w / ( 0.2 * 0.2 );	// crush tiny weights (light leaks)
		w *= tri.x * tri.y * tri.z;

		vec3 irr = textureLod( u_irradiance, probe_uv( index, N, IRR_N, irrSize ), 0.0 ).rgb;
		sum += irr * w;
		wsum += w;
	}

	return wsum > 0.0 ? sum / wsum : vec3( 0.0 );
}

// light from one light entity at pos with normal N, without shadow (q3map's falloff)
vec3 light_contribution( uint li, vec3 pos, vec3 N, out vec3 toLight, out float dist ) {
	vec4 l0 = lights[li * 4u + 0u];
	vec4 l1 = lights[li * 4u + 1u];
	vec3 d = l0.xyz - pos;
	dist = length( d );
	toLight = d / max( dist, 0.0001 );
	if ( dist >= l1.w )
		return vec3( 0.0 );
	float angle = dot( N, toLight );
	if ( angle <= 0.0 )
		return vec3( 0.0 );
	float dc = max( dist, 16.0 );
	float add;
	if ( l0.w == LIGHT_LINEAR ) {
		// l1.rgb: colour / 255, l2.w: intensity (photons = intensity * 7500, linear scale 1 / 8000)
		add = max( 0.0, angle * lights[li * 4u + 2u].w * PC.pointScale * 7500.0 / 8000.0 - dc );
		return l1.rgb * add;
	}
	if ( l0.w == LIGHT_AREA ) {
		float angle2 = dot( lights[li * 4u + 3u].xyz, -toLight );
		if ( angle2 <= 0.0 )
			return vec3( 0.0 );
		add = PC.areaScale / ( dc * dc ) * angle * angle2;
		return l1.rgb * add;
	}
	add = PC.pointScale / ( dc * dc ) * angle;
	if ( l0.w == LIGHT_SPOT ) {
		vec4 l2 = lights[li * 4u + 2u];
		vec3 v = pos - l0.xyz;
		float distByNormal = dot( v, l2.xyz );
		if ( distByNormal < 0.0 )
			return vec3( 0.0 );
		float radiusAtDist = l2.w * distByNormal;
		float sampleRadius = length( v - l2.xyz * distByNormal );
		if ( sampleRadius >= radiusAtDist )
			return vec3( 0.0 );
		if ( sampleRadius > radiusAtDist - 32.0 )
			add *= ( radiusAtDist - sampleRadius ) / 32.0;
	}
	return l1.rgb * add;
}

// true when nothing opaque is between from and from + dir * tmax
bool visible( vec3 from, vec3 dir, float tmax ) {
	rayQueryEXT q;
	rayQueryInitializeEXT( q, u_tlas, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsSkipClosestHitShaderEXT,
		uint( P.lm.w ), from, 0.5, dir, tmax );
	while ( rayQueryProceedEXT( q ) ) {}
	return rayQueryGetIntersectionTypeEXT( q, true ) == gl_RayQueryCommittedIntersectionNoneEXT;
}

// a texel's code (texels[i * 2 + 1].w): the direct light's share (0.1 .. 1) + 2 * its class
uint texel_class( float code ) {
	return uint( code * 0.5 - 0.0001 );
}

float texel_weight( float code ) {
	return code - 2.0 * float( texel_class( code ) );
}

uint light_cell( vec3 pos ) {
	ivec3 c = ivec3( floor( ( pos - P.cellOrigin.xyz ) / P.cellOrigin.w ) );
	if ( any( lessThan( c, ivec3( 0 ) ) ) || any( greaterThanEqual( c, P.cellDims.xyz ) ) )
		return 0xFFFFFFFFu;
	return uint( c.x + P.cellDims.x * ( c.y + P.cellDims.y * c.z ) );
}

// all lights with shadows (lightmap texels)
vec3 direct_light( vec3 pos, vec3 N ) {
	vec3 sum = vec3( 0.0 );
	uint cell = light_cell( pos );
	if ( cell != 0xFFFFFFFFu ) {
		uvec2 range = lightCells[cell];
		for ( uint i = 0u; i < range.y; i++ ) {
			uint li = lightList[range.x + i];
			vec3 toLight;
			float dist;
			vec3 c = light_contribution( li, pos, N, toLight, dist );
			if ( max( c.r, max( c.g, c.b ) ) < 0.0005 )
				continue;
			if ( visible( pos, toLight, dist - 1.0 ) )
				sum += c;
		}
	}
	if ( P.sunDir.w > 0.0 ) {
		float angle = dot( N, P.sunDir.xyz );
		if ( angle > 0.0 && visible( pos, P.sunDir.xyz, 65536.0 ) )
			sum += P.sunColor.rgb * angle;
	}
	return sum;
}

uint hash( uint x ) {
	x ^= x >> 16; x *= 0x7feb352du;
	x ^= x >> 15; x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

float rand01( inout uint seed ) {
	seed = hash( seed );
	return float( seed ) / 4294967296.0;
}

// one light picked by its unshadowed contribution (weighted reservoir over the cell's lights),
// with a shadow ray: surfaces without a lightmap
vec3 direct_light_sampled( vec3 pos, vec3 N, inout uint seed ) {
	uint cell = light_cell( pos );
	vec3 sum = vec3( 0.0 );
	if ( cell != 0xFFFFFFFFu ) {
		uvec2 range = lightCells[cell];
		float total = 0.0, chosenW = 0.0;
		vec3 chosen = vec3( 0.0 ), chosenDir = vec3( 0.0 );
		float chosenDist = 0.0;
		for ( uint i = 0u; i < range.y; i++ ) {
			vec3 toLight;
			float dist;
			vec3 c = light_contribution( lightList[range.x + i], pos, N, toLight, dist );
			float w = c.r + c.g + c.b;
			if ( w <= 0.0 )
				continue;
			total += w;
			if ( rand01( seed ) * total < w ) {
				chosen = c;
				chosenW = w;
				chosenDir = toLight;
				chosenDist = dist;
			}
		}
		if ( chosenW > 0.0 && visible( pos, chosenDir, chosenDist - 1.0 ) )
			sum = chosen * ( total / chosenW );
	}
	if ( P.sunDir.w > 0.0 ) {
		float angle = dot( N, P.sunDir.xyz );
		if ( angle > 0.0 && visible( pos, P.sunDir.xyz, 65536.0 ) )
			sum += P.sunColor.rgb * angle;
	}
	return sum;
}

uint pack_lightmap( vec3 c ) {
	c *= float( 1 << P.lm.z );		// overbright shift
	float m = max( c.r, max( c.g, c.b ) );
	if ( m > 1.0 )
		c /= m;						// normalise by colour instead of saturating to white
	uvec3 b = uvec3( clamp( c, 0.0, 1.0 ) * 255.0 + 0.5 );
	return b.r | ( b.g << 8 ) | ( b.b << 16 ) | ( 255u << 24 );
}
