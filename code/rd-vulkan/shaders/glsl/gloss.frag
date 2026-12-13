#version 450
#extension GL_GOOGLE_include_directive : enable

// glossy walls (r_gloss): world surfaces and brush models, drawn again after their lighting stage
// (vk_draw_gloss in vk_shade_geometry.cpp; the vertex half is normalmap.vert). A little of the room is
// blended over the surface: the reflection cube map around the camera (r_ssrCube, vk_ssr_cube.cpp), from a
// blurred mip level (r_glossBlur), looked up where the reflected ray meets the cube's depth, so that it lands
// about where it is in the room. The normal map, when the shader has one, bends the reflection.

#include "global.h"
#include "common/normalmap.glsl"

layout(set = VK_DESC_UNIFORM, binding = VK_DESC_UNIFORM_CAMERA_BINDING) uniform Camera {
	vkUniformCamera_t u_camera;
};

// laid out as vkUniform_t (vk_local.h)
layout(set = VK_DESC_UNIFORM, binding = VK_DESC_UNIFORM_MAIN_BINDING) uniform UBO {
	vec4 eyeStrength;		// xyz: the eye, world space; w: strength (r_gloss)
	vec4 params;			// x: normal map strength (0 = none), y: mip level (r_glossBlur), z: 1 where floors get ssr.frag's
							// reflection (r_ssrFloors), w: debug (r_glossDebug)
	vec4 unused0;
	vec4 unused1;
	vec4 unionPart[4];
	mat4 modelMatrix;
};

layout(set = VK_DESC_TEXTURE0, binding = 0) uniform sampler2D normalMap;
layout(set = VK_DESC_TEXTURE1, binding = 0) uniform samplerCube u_cubeColor;
layout(set = VK_DESC_TEXTURE2, binding = 0) uniform samplerCube u_cubeDepth;

layout(location = 0) in vec3 ws_position;
layout(location = 1) in vec3 ws_normal;
layout(location = 2) in vec2 frag_tex_coord;

layout(location = 0) out vec4 out_color;

// --- to tinker with ---
const float FRESNEL_MIN		= 0.3;		// the reflection head-on, against 1 at a grazing angle ...
const float FRESNEL_POW		= 5.0;		// ... and how fast it grows
const int	STEPS			= 10;		// the ray's samples through the cube's depth ...
const float MAX_DISTANCE	= 3000.0;	// ... out to here
const float BIAS			= 2.0;		// a ray point counts as behind the cube's depth only past this ...
const float BIAS_SCALE		= 0.01;		// ... and this part of its distance
const float COVER			= 0.5;		// how much of the surface under the reflection it takes away (a clear coat adds
									// its reflection: the lights show on it, dark surroundings do not grey the wall)

// the cube's layers are looked up with a world direction's y and z swapped (R_RenderSsrCubeFaces)
vec3 cube_dir( vec3 v )
{
	return vec3( v.x, v.z, v.y );
}

float major_axis( vec3 v )
{
	return max( abs( v.x ), max( abs( v.y ), abs( v.z ) ) );
}

// how far the cube's depth goes in the direction v, along the axis of the face v falls on
float cube_depth( vec3 v )
{
	const float d = textureLod( u_cubeDepth, cube_dir( v ), 0.0 ).r;
	return u_camera.ssrCubeParams.y / ( d + u_camera.ssrCubeParams.x );
}

bool behind( vec3 v )
{
	const float m = major_axis( v );
	return m - cube_depth( v ) > BIAS + m * BIAS_SCALE;
}

// where the ray from P0 along R first goes behind what the cube saw, from the cube's center; coarse (the
// reflection is blurred), then a few halvings
vec3 cube_hit( vec3 P0, vec3 R )
{
	const vec3 C = u_camera.ssrCubeOrigin.xyz;
	float lo = 0.0;

	for ( int i = 1; i <= STEPS; i++ ) {
		const float s = float( i ) / float( STEPS );
		const float t = 4.0 + MAX_DISTANCE * s * s;
		if ( behind( P0 + R * t - C ) ) {
			float hi = t;
			for ( int j = 0; j < 4; j++ ) {
				const float m = ( lo + hi ) * 0.5;
				if ( behind( P0 + R * m - C ) )
					hi = m;
				else
					lo = m;
			}
			return P0 + R * hi - C;
		}
		lo = t;
	}
	return P0 + R * MAX_DISTANCE - C;
}

void main() {
	if ( u_camera.ssrCubeOrigin.w < 0.5 || eyeStrength.w <= 0.0 )
		discard;

	const vec3 V = normalize( ws_position - eyeStrength.xyz );
	vec3 n = normalize( ws_normal );
	if ( dot( n, V ) > 0.0 )
		n = -n;	// the back of a two-sided surface

	vec3 N = n;
	mat3 frame;
	if ( params.x > 0.0 && normal_frame( ws_position, n, frag_tex_coord, frame ) )
		N = normalize( frame * normal_texel( texture( normalMap, frag_tex_coord ), params.x ) );

	vec3 R = reflect( V, N );
	// a bumped normal can send the ray into the wall: bend it out
	const float rn = dot( R, n );
	if ( rn < 0.05 )
		R = normalize( R + n * ( 0.05 - rn ) );

	const float cos_view = clamp( -dot( V, N ), 0.0, 1.0 );
	const float fresnel = mix( FRESNEL_MIN, 1.0, pow( 1.0 - cos_view, FRESNEL_POW ) );

	const vec3 env = textureLod( u_cubeColor, cube_dir( cube_hit( ws_position + n, R ) ), params.y ).rgb;

	if ( params.w == 1.0 ) {
		out_color = vec4( env, 1.0 );	// the reflection alone
		return;
	}

	// not on a floor that gets the screen-space reflection (r_ssrFloors, as ssr.frag fades it)
	const float floor_fade = params.z > 0.5 ? smoothstep( 0.7, 0.9, n.z ) : 0.0;
	const float a = clamp( eyeStrength.w * fresnel * ( 1.0 - floor_fade ), 0.0, 1.0 );
	out_color = vec4( env * a, a * COVER );	// premultiplied (vk_draw_gloss)
}
