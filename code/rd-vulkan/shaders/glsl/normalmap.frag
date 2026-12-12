#version 450
#extension GL_GOOGLE_include_directive : enable

// normal maps (r_normalMaps) on static lighting, the fragment half (normalmap.vert). The lightmaps have no
// light direction, the light grid has one: a ratio of the light the normal map's normal gets from it to what
// the map's mean normal gets, (ambient + directed * N'.L) / (ambient + directed * Nmean.L), multiplies what
// the lighting stage drew (blend dst * src * 2, so 0.5 leaves it). The mean normal (the map's last mip level,
// not normalized) gets the mean of N'.L, so over the texture the light stays as bright as without the map;
// a flat map is exactly 1.

#include "global.h"
#include "common/normalmap.glsl"

layout(set = VK_DESC_UNIFORM, binding = VK_DESC_UNIFORM_MAIN_BINDING) uniform UBO {
	vec4 gridOrigin;		// w: strength (r_normalMaps)
	vec4 gridInvSize;		// w: tiles across the grid image
	vec4 gridDims;			// w: wrap of the light term
	vec4 gridImageSize;		// z: the directed share's scale (r_normalMapsDirect), w: debug view (r_normalMapsDebug)
	vec4 unionPart[4];		// [0]: the eye, world space
	mat4 modelMatrix;
};

layout(set = VK_DESC_TEXTURE0, binding = 0) uniform sampler2D normalMap;
layout(set = VK_DESC_TEXTURE1, binding = 0) uniform sampler2D lightGrid;	// R_CreateLightGridImage (tr_bsp.cpp)

layout(location = 0) in vec3 ws_position;
layout(location = 1) in vec3 ws_normal;
layout(location = 2) in vec2 frag_tex_coord;

layout(location = 0) out vec4 out_color;

// one z slice of the grid, bilinear within it (the slices are tiles: no filtering across them)
vec4 grid_slice( vec2 cell, float z )
{
	vec2 tile = vec2( mod( z, gridInvSize.w ), floor( z / gridInvSize.w + 0.001 ) );
	vec2 texel = tile * gridDims.xy + clamp( cell, vec2( 0.0 ), gridDims.xy - 1.0 ) + 0.5;
	return texture( lightGrid, texel / gridImageSize.xy );
}

float wrapped( float d )
{
	return max( ( d + gridDims.w ) / ( 1.0 + gridDims.w ), 0.0 );
}

void main() {
	vec3 n = normalize( ws_normal );
	if ( dot( n, unionPart[0].xyz - ws_position ) < 0.0 )
		n = -n;

	mat3 frame;
	if ( !normal_frame( ws_position, n, frag_tex_coord, frame ) || gridOrigin.w <= 0.0 ) {
		out_color = vec4( 0.5 );
		return;
	}
	vec3 nm = normalize( frame * normal_texel( texture( normalMap, frag_tex_coord ), gridOrigin.w ) );
	vec3 nmean = frame * normal_texel( textureLod( normalMap, frag_tex_coord, 16.0 ), gridOrigin.w );

	// the grid a little off the surface: the points behind it are in the wall
	vec3 g = ( ws_position + n * 8.0 - gridOrigin.xyz ) * gridInvSize.xyz;
	float z0 = clamp( floor( g.z ), 0.0, gridDims.z - 1.0 );
	float z1 = min( z0 + 1.0, gridDims.z - 1.0 );
	vec4 s = mix( grid_slice( g.xy, z0 ), grid_slice( g.xy, z1 ), clamp( g.z - z0, 0.0, 1.0 ) );

	// rgb: the direction * the directed share; where the points disagree the share shrinks with its length
	vec3 d = s.xyz * ( 255.0 / 127.5 ) - ( 128.0 / 127.5 );
	float share = length( d );
	vec3 L = share > 0.004 ? d / share : vec3( 0.0, 0.0, 1.0 );
	share = share > 0.004 ? min( share * gridImageSize.z, 1.0 ) : 0.0;

	if ( gridImageSize.w == 1.0 ) {
		// the relief alone: all the light from straight above, on a mid grey
		out_color = vec4( vec3( 0.25 + 0.5 * max( dot( nm, vec3( 0.0, 0.0, 1.0 ) ), 0.0 ) ), 1.0 );
		return;
	}

	// + 0.1: a surface the whole light misses (turned away, all of it directed) stays as it is instead of going black
	float f = ( 1.1 - share + share * wrapped( dot( nm, L ) ) ) / ( 1.1 - share + share * wrapped( dot( nmean, L ) ) );
	f = clamp( f, 0.0, 2.0 );

	if ( gridImageSize.w == 2.0 ) {
		out_color = vec4( vec3( f * 0.5 ), 1.0 );	// replaces the surface (vk_draw_normal_map): mid grey = unchanged
		return;
	}

	out_color = vec4( vec3( f * 0.5 ), 0.5 );	// alpha 0.5: the blend (dst * src * 2) leaves the destination's
}
