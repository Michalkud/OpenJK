#version 450
#extension GL_GOOGLE_include_directive : enable

// screen-space reflections (r_ssr): drawn over a reflective world surface after the main pass.
// A ray goes from the surface along the mirrored view direction; its points are projected to the screen
// and compared with the depth buffer copy; where the ray passes just behind what is on the screen,
// that is what the surface reflects, taken from the color copy.
//
// Where the screen has nothing (the ray leaves it, goes toward the eye, or passes behind what is on it), the
// cube map drawn around the camera (r_ssrCube, vk_ssr_cube.cpp) is used: the ray is marched through the cube's
// depth from where the cube was drawn, so what it shows lands where it is in the room, and the screen's
// reflection fades into it. With neither, nothing is drawn (alpha 0).
//
// r_ssr 2 draws the color copy at the fragment's own place (the floor must look unchanged),
// r_ssr 3 draws the depth copy as grey (near is dark), to check the inputs;
// r_ssr 4 draws the cube map looked up by the reflected direction alone (are its faces turned right?),
// r_ssr 5 the cube map's reflection alone (does it land where the screen's does, r_ssr 1?), magenta where
// it knows nothing.

#include "global.h"
#include "common/normalmap.glsl"

layout(set = VK_DESC_UNIFORM, binding = VK_DESC_UNIFORM_CAMERA_BINDING) uniform Camera {
	vkUniformCamera_t u_camera;
};

layout(set = VK_DESC_TEXTURE0, binding = 0) uniform sampler2D u_sceneColor;	// the main pass, half size (vk_refraction_extract)
layout(set = VK_DESC_TEXTURE1, binding = 0) uniform sampler2D u_sceneDepth;	// its depth buffer (vk_ssr_depth_copy)
layout(set = VK_DESC_TEXTURE2, binding = 0) uniform samplerCube u_cubeColor;	// the cube map around the camera (r_ssrCube) ...
layout(set = VK_DESC_FOG_COLLAPSE, binding = 0) uniform samplerCube u_cubeDepth;	// ... and its depth
layout(set = VK_DESC_TEXTURE3, binding = 0) uniform sampler2D u_normalMap;	// the surface's normal map (a flat one without)

// laid out as vkUniform_t (vk_local.h), as ssr.vert reads it: eyePos.w = the normal map's strength (vk_draw_ssr)
layout(set = VK_DESC_UNIFORM, binding = VK_DESC_UNIFORM_MAIN_BINDING) uniform UBO {
	vec4 eyePos;
	vec4 lightPos;
	vec4 lightColor;
	vec4 lightVector;
	vec4 unionPart[4];
	mat4 modelMatrix;
};

// the shader's vk_reflect strength / 4 (vk_draw_ssr)
layout(constant_id = 10) const float identity_alpha = 0.25;
// 0.25 on a floor (r_ssrFloors): an ordinary world shader, reflecting only where it faces up;
// 1 on a model (r_ssrModels): glossy armour, masked by its own brightness on the screen (white plates
// reflect, the black suit does not), with a plastic's fresnel
layout(constant_id = 9) const float identity_color = 0.0;

layout(location = 0) in vec3 ws_position;
layout(location = 1) in vec3 ws_normal;
layout(location = 2) in vec2 frag_tex_coord;

layout(location = 0) out vec4 out_color;

// --- to tinker with ---
const float SSR_OPACITY			= 0.6;		// how much of the reflection covers the surface, before fresnel and fades
const float SSR_MAX_DISTANCE	= 1500.0;	// how far the ray goes, in world units
const int	SSR_STEPS			= 96;		// most ray samples; more = fewer gaps on long rays, slower
const float SSR_STRIDE			= 3.0;		// screen pixels between ray samples
const int	SSR_REFINE			= 6;		// binary search steps after a hit
const float SSR_THICKNESS		= 16.0;		// how far behind the screen surface a ray point still hits, world units ...
const float SSR_THICKNESS_SCALE	= 0.02;		// ... plus this part of its distance from the eye
const float SSR_FRESNEL_MIN		= 0.25;		// the reflection looking straight down at the surface ...
const float SSR_FRESNEL_POW		= 3.0;		// ... and how fast it grows to 1 at a grazing angle
const float SSR_EDGE_FADE		= 0.1;		// screen border part where the reflection fades out (nothing is known past it)
const float MODEL_MASK_LO		= 0.06;		// models: how bright their own pixel must be to reflect at all ...
const float MODEL_MASK_HI		= 0.30;		// ... and fully
const float MODEL_FRESNEL_MIN	= 0.10;		// models: the reflection head-on ...
const float MODEL_FRESNEL_MAX	= 0.80;		// ... and at a grazing angle (plastic)
const float MODEL_COVER			= 0.3;		// models: how much of what is under the reflection it takes away
											// (a clear coat adds its reflection: dark surroundings do not grey the armour)
const float FLOOR_NZ_LO		= 0.7;		// floors (r_ssrFloors): how far up a surface must face to reflect at all ...
const float FLOOR_NZ_HI		= 0.9;		// ... and fully
const float SSR_BLUR			= 0.0025;		// world surfaces: how fast the reflection blurs with its distance from the
											// surface (the cone's radius per unit of distance; 0 = sharp)
const int	SSR_BLUR_TAPS		= 12;		// the screen's samples over the blur
const float SSR_BLUR_MAX		= 0.05;		// its largest radius, a part of the screen's height
const float CUBE_OPACITY		= 1.0;		// the cube map's reflection against the screen's (it is coarser)
const float CUBE_MAX_DISTANCE	= 4096.0;	// how far its ray goes
const int	CUBE_STEPS			= 48;		// its samples, closer together near the surface
const int	CUBE_REFINE			= 6;
const float CUBE_THICKNESS		= 24.0;		// as SSR_THICKNESS, for the cube's coarser depth ...
const float CUBE_THICKNESS_SCALE = 0.04;	// ... plus this part of the distance from the cube's center
const float CUBE_BIAS			= 2.0;		// a ray point counts as behind the cube's depth only past this ...
const float CUBE_BIAS_SCALE		= 0.01;		// ... and this part of its distance: a ray skimming the floor it starts
											// on is not behind it where one depth texel covers a long stretch

// the output for the blend: plain (ONE_MINUS_SRC_ALPHA over SRC_ALPHA) for the world; premultiplied for models,
// whose reflection is added and covers what is under it only by MODEL_COVER
vec4 ssr_output( vec3 rgb, float a )
{
	if ( identity_color > 0.5 )
		return vec4( rgb * a, a * MODEL_COVER );
	return vec4( rgb, a );
}

// the output with the glowing sprites' reflection added (glow, 0..1 each; ssr_output's rgb and a as without them).
// The world's blend is plain: the sprites' light goes in with an alpha raised to carry it
vec4 ssr_output_glow( vec3 rgb, float a, vec3 glow )
{
	glow = clamp( glow, vec3( 0.0 ), vec3( 1.0 ) );
	if ( identity_color > 0.5 )
		return vec4( rgb * a + glow, a * MODEL_COVER );
	const float a2 = a + ( 1.0 - a ) * max( glow.r, max( glow.g, glow.b ) );
	return vec4( ( rgb * a + glow ) / max( a2, 1e-4 ), a2 );
}

// the glowing sprites (blaster bolts, sparks, saber blades; vk_ssr_sprites, r_ssrSprites) the ray from P0 along R
// passes before t_max (what the screen's reflection hit): each by how near the ray goes, in its radius (wider and
// dimmer with its distance from the surface, as the screen's reflection blurs). A ball or capsule (kind 0) glows
// by the distance from its axis; a line (kind 1) has its texture stretched along it, an ellipse
vec3 sprites_glow( vec3 P0, vec3 R, float t_max, float blur )
{
	const int n = int( u_camera.ssrSpriteParams.x + 0.5 );
	vec3 sum = vec3( 0.0 );

	for ( int i = 0; i < n; i++ ) {
		const vec4 s0 = u_camera.ssrSprites[i * 3 + 0];
		const vec4 s1 = u_camera.ssrSprites[i * 3 + 1];
		const vec3 D = s1.xyz - s0.xyz;
		const vec3 w0 = P0 - s0.xyz;
		const float b = dot( R, D );
		const float c = dot( D, D );
		const float d = dot( R, w0 );
		const float e = dot( D, w0 );

		// the nearest points of the ray (t) and of the sprite's axis (u, 0..1 from its start to its end)
		const float den = c - b * b;
		float u = 0.5;
		if ( c < 1e-4 )
			u = 0.0;
		else if ( den > 1e-4 * c )
			u = ( e - b * d ) / den;
		const bool line = s1.w > 0.5;
		if ( !line )
			u = clamp( u, 0.0, 1.0 );
		const float t = b * u - d;
		if ( t <= 0.5 || t >= t_max )
			continue;

		const float r = s0.w + blur * t;
		const float across = length( w0 + R * t - D * u ) / r;
		const float x = line ? length( vec2( ( u - 0.5 ) * 2.0, across ) ) : across;
		if ( x >= 1.0 )
			continue;
		const float f = 1.0 - x;
		sum += u_camera.ssrSprites[i * 3 + 2].rgb * ( f * f * s0.w / r );
	}

	return sum * u_camera.ssrSpriteParams.y;
}

// the cube's layers are looked up with a world direction's y and z swapped (R_RenderSsrCubeFaces)
vec3 cube_dir( vec3 v )
{
	return vec3( v.x, v.z, v.y );
}

// how far the cube's depth goes in the direction v, along the axis of the face v falls on
float cube_depth( vec3 v )
{
	const float d = textureLod( u_cubeDepth, cube_dir( v ), 0.0 ).r;
	return u_camera.ssrCubeParams.y / ( d + u_camera.ssrCubeParams.x );
}

float major_axis( vec3 v )
{
	return max( abs( v.x ), max( abs( v.y ), abs( v.z ) ) );
}

// the cube's mip level for a blur of radius r (world units) at distance m from its center: a texel there is
// about 2m / size across
float cube_lod( float r, float m )
{
	return log2( max( r * u_camera.ssrCubeParams.z / ( 2.0 * max( m, 1.0 ) ), 1.0 ) );
}

// the screen's color around uv, over a disc of radius r (a part of the screen's height), turned per pixel
vec3 blurred_scene( vec2 uv, float r, float jitter, vec2 screen_size )
{
	if ( r * screen_size.y < 1.0 )
		return textureLod( u_sceneColor, uv, 0.0 ).rgb;
	const vec2 scale = vec2( r * screen_size.y / screen_size.x, r );
	const float turn = jitter * 6.2831853;
	vec3 sum = vec3( 0.0 );
	for ( int i = 0; i < SSR_BLUR_TAPS; i++ ) {
		// a golden-angle spiral: even cover of the disc
		const float a = float( i ) * 2.3999632 + turn;
		const float d = sqrt( ( float( i ) + 0.5 ) / float( SSR_BLUR_TAPS ) );
		sum += textureLod( u_sceneColor, clamp( uv + vec2( cos( a ), sin( a ) ) * d * scale, vec2( 0.0 ), vec2( 1.0 ) ), 0.0 ).rgb;
	}
	return sum / float( SSR_BLUR_TAPS );
}

// the reflection from the cube map: the ray from P0 along R, marched through the cube's depth.
// rgb, and a = 1 where it is known: a hit, or nothing on the way (the sky, the far plane); 0 where the ray
// went behind something seen from the cube's center and found nothing after (unknown: not drawn, so that a
// lookup by direction alone, which does not line up with the room, is never shown)
vec4 cube_trace( vec3 P0, vec3 R, float jitter, float blur )
{
	const vec3 C = u_camera.ssrCubeOrigin.xyz;
	float prev_t = 0.0;
	float prev_behind = -1.0;

	for ( int i = 0; i < CUBE_STEPS; i++ ) {
		const float s = ( float( i ) + jitter + 0.5 ) / float( CUBE_STEPS );
		const float t = 4.0 + CUBE_MAX_DISTANCE * s * s;
		const vec3 v = P0 + R * t - C;
		const float m = major_axis( v );
		const float behind = m - cube_depth( v ) - ( CUBE_BIAS + m * CUBE_BIAS_SCALE );

		if ( behind > 0.0 && prev_behind <= 0.0 ) {
			float lo = prev_t, hi = t, hi_behind = behind;
			for ( int j = 0; j < CUBE_REFINE; j++ ) {
				const float mid = 0.5 * ( lo + hi );
				const vec3 vm = P0 + R * mid - C;
				const float mm = major_axis( vm );
				const float bm = mm - cube_depth( vm ) - ( CUBE_BIAS + mm * CUBE_BIAS_SCALE );
				if ( bm > 0.0 ) {
					hi = mid;
					hi_behind = bm;
				}
				else
					lo = mid;
			}
			// just behind a surface: that is it; far behind: the ray passed behind something seen from the
			// cube's center (an edge), go on. "Just" grows with what is left of the step after the search
			const vec3 vh = P0 + R * hi - C;
			const float thickness = max( CUBE_THICKNESS + major_axis( vh ) * CUBE_THICKNESS_SCALE, ( hi - lo ) * 2.0 );
			if ( hi_behind < thickness )
				return vec4( textureLod( u_cubeColor, cube_dir( vh ), cube_lod( blur * hi, major_axis( vh ) ) ).rgb, 1.0 );
		}

		prev_t = t;
		prev_behind = behind;
	}

	// no hit: where the ray ends, if the cube has nothing there either (the sky, the far plane); else unknown
	const vec3 v_end = P0 + R * CUBE_MAX_DISTANCE - C;
	// (depth 1 is far, or 0 with reversed depth: the larger of the two distances)
	const float far_plane = max( u_camera.ssrCubeParams.y / u_camera.ssrCubeParams.x, u_camera.ssrCubeParams.y / ( 1.0 + u_camera.ssrCubeParams.x ) );
	const float known = smoothstep( 0.8, 0.95, cube_depth( v_end ) / far_plane );
	return vec4( textureLod( u_cubeColor, cube_dir( v_end ), cube_lod( blur * CUBE_MAX_DISTANCE, major_axis( v_end ) ) ).rgb, known );
}

// depth buffer value -> distance along the view axis, the inverse of the projection (tr_main.cpp, R_SetupProjectionZ)
float depth_to_distance( float d )
{
	return u_camera.ssrParams.z / ( d + u_camera.ssrParams.y );
}

void main()
{
	const vec2 screen_size = vec2( textureSize( u_sceneDepth, 0 ) );
	const vec2 frag_uv = gl_FragCoord.xy / screen_size;
	const int mode = int( u_camera.ssrParams.w + 0.5 );

	// the normal: the surface's, facing the eye (the back of a two-sided surface turned), with its normal map
	// (before any discard: the map's frame takes screen derivatives)
	vec3 Ng = normalize( ws_normal );
	const vec3 V = normalize( ws_position - u_camera.viewOrigin.xyz );
	if ( dot( Ng, V ) > 0.0 )
		Ng = -Ng;
	vec3 N = normal_mapped( u_normalMap, ws_position, Ng, frag_tex_coord, eyePos.w );

	// own depth test: the depth attachment is not tested (it is copied, and this pass does not write it);
	// something nearer than this surface hides it
	const float frag_distance = 1.0 / gl_FragCoord.w;
	const float scene_distance = depth_to_distance( texelFetch( u_sceneDepth, ivec2( gl_FragCoord.xy ), 0 ).r );
	if ( frag_distance > scene_distance * 1.01 + 2.0 )
		discard;

	if ( mode == 2 ) {
		out_color = vec4( textureLod( u_sceneColor, frag_uv, 0.0 ).rgb, 1.0 );
		return;
	}
	if ( mode == 3 ) {
		out_color = vec4( vec3( clamp( scene_distance / 2048.0, 0.0, 1.0 ) ), 1.0 );
		return;
	}

	// the mapped normal must face the eye too, and the ray leave the surface: a bump tilted past it would
	// send the ray into the surface it starts on
	if ( dot( N, V ) > -0.05 )
		N = normalize( N - V * ( dot( N, V ) + 0.05 ) );
	vec3 R = reflect( V, N );
	if ( dot( R, Ng ) < 0.02 )
		R = normalize( R + Ng * ( 0.02 - dot( R, Ng ) ) );

	const float cos_view = clamp( -dot( V, N ), 0.0, 1.0 );
	const float fresnel = mix( SSR_FRESNEL_MIN, 1.0, pow( 1.0 - cos_view, SSR_FRESNEL_POW ) );

	const vec3 P0 = ws_position + Ng * 0.5;
	const bool have_cube = u_camera.ssrCubeOrigin.w > 0.5;

	// a different start per pixel turns banding into fine noise (interleaved gradient noise)
	const float jitter = fract( 52.9829189 * fract( dot( gl_FragCoord.xy, vec2( 0.06711056, 0.00583715 ) ) ) );

	// a floor (r_ssrFloors): the walls of the same shader do not reflect
	float floor_fade = 1.0;
	if ( identity_color > 0.1 && identity_color < 0.5 ) {
		floor_fade = smoothstep( FLOOR_NZ_LO, FLOOR_NZ_HI, normalize( ws_normal ).z );
		if ( floor_fade <= 0.0 )
			discard;
	}

	const float blur = identity_color > 0.5 ? 0.0 : SSR_BLUR;	// world surfaces blur with distance, models stay sharp

	const float strength = identity_alpha * 4.0 * u_camera.ssrParams.x;
	float opacity = clamp( SSR_OPACITY * strength * fresnel * floor_fade, 0.0, 1.0 );
	if ( identity_color > 0.5 ) {
		const vec3 own = textureLod( u_sceneColor, frag_uv, 0.0 ).rgb;
		const float mask = smoothstep( MODEL_MASK_LO, MODEL_MASK_HI, dot( own, vec3( 0.3, 0.59, 0.11 ) ) );
		opacity = clamp( strength * mask * mix( MODEL_FRESNEL_MIN, MODEL_FRESNEL_MAX, pow( 1.0 - cos_view, 4.0 ) ), 0.0, 1.0 );
		if ( opacity <= 0.002 )
			discard;
	}

	if ( mode == 4 || mode == 5 ) {
		if ( !have_cube )
			discard;
		if ( mode == 4 ) {
			out_color = vec4( textureLod( u_cubeColor, cube_dir( R ), 0.0 ).rgb, 1.0 );
			return;
		}
		const vec4 c = cube_trace( P0, R, jitter, 0.0 );
		out_color = vec4( mix( vec3( 1.0, 0.0, 1.0 ), c.rgb, c.a ), 1.0 );	// unknown: magenta
		return;
	}

	// --- the screen's reflection: ssr_rgb, and how much of it to trust (ssr_conf, 0 = none)
	vec3 ssr_rgb = vec3( 0.0 );
	float ssr_conf = 0.0;

	// the ray as a segment in clip space: a point at a part s of it is mix( c0, c1, s ),
	// since the projection is linear before the divide by w
	const vec4 c0 = u_camera.ssrViewProj * vec4( P0, 1.0 );
	// how w grows along the ray per world unit (to turn the hit's w into its distance), and that distance
	const float ray_dw = ( u_camera.ssrViewProj * vec4( R, 0.0 ) ).w;
	float hit_distance = 1e9;
	vec4 c1 = u_camera.ssrViewProj * vec4( P0 + R * SSR_MAX_DISTANCE, 1.0 );

	// a ray toward the eye ends before it would pass behind it (one that starts there: the cube only)
	const float near_w = 1.0;
	bool trace = true;
	if ( c1.w < near_w ) {
		if ( c0.w <= near_w )
			trace = false;
		else
			c1 = mix( c0, c1, ( c0.w - near_w ) / ( c0.w - c1.w ) );
	}

	if ( trace ) {
		// walk it on the screen in even steps, so that no pixel along it is skipped by much:
		// the screen position goes linearly with t, and so does 1/w (perspective-correct)
		const float k0 = 1.0 / c0.w, k1 = 1.0 / c1.w;
		const vec2 p0 = c0.xy * k0;
		const vec2 p1 = c1.xy * k1;

		// end it where it leaves the screen
		float t_end = 1.0;
		{
			const vec2 d = p1 - p0;
			if ( d.x > 0.0 ) t_end = min( t_end, ( 1.0 - p0.x ) / d.x );
			if ( d.x < 0.0 ) t_end = min( t_end, ( -1.0 - p0.x ) / d.x );
			if ( d.y > 0.0 ) t_end = min( t_end, ( 1.0 - p0.y ) / d.y );
			if ( d.y < 0.0 ) t_end = min( t_end, ( -1.0 - p0.y ) / d.y );
		}

		const float pixels = length( ( p1 - p0 ) * t_end * 0.5 * screen_size );
		const int steps = int( clamp( pixels / SSR_STRIDE, 1.0, float( SSR_STEPS ) ) );

		float prev_t = 0.0;
		float prev_w = c0.w;
		float prev_behind = -1.0;
		float hit_t = -1.0;

		for ( int i = 0; i < steps; i++ ) {
			const float t = t_end * ( float( i ) + jitter ) / float( steps );
			const vec2 p = mix( p0, p1, t );
			const float ray_w = 1.0 / mix( k0, k1, t );

			const float sd = depth_to_distance( textureLod( u_sceneDepth, p * 0.5 + 0.5, 0.0 ).r );
			const float behind = ray_w - sd;

			// a hit: the ray went from in front of what is on the screen to just behind it. "Just" grows with
			// how far one step goes in depth, else rays running away from the eye step over thin things
			// on some pixels and not on their neighbours (a dotted reflection)
			const float thickness = max( SSR_THICKNESS + ray_w * SSR_THICKNESS_SCALE, abs( ray_w - prev_w ) * 2.0 );
			if ( behind > 0.0 && ( behind < thickness || prev_behind <= 0.0 ) && behind < thickness * 4.0 ) {
				// hit between prev_t and t: find the crossing
				float lo = prev_t, hi = t, hi_behind = behind;
				for ( int j = 0; j < SSR_REFINE; j++ ) {
					const float mid = 0.5 * ( lo + hi );
					const vec2 pm = mix( p0, p1, mid );
					const float wm = 1.0 / mix( k0, k1, mid );
					const float bm = wm - depth_to_distance( textureLod( u_sceneDepth, pm * 0.5 + 0.5, 0.0 ).r );
					if ( bm > 0.0 ) {
						hi = mid;
						hi_behind = bm;
					}
					else
						lo = mid;
				}
				// a real surface: the crossing ends just behind it. Across an edge, where the depth on the screen
				// jumps (a near object over a far wall), it stays far behind: no hit there, go on
				if ( hi_behind < SSR_THICKNESS + ray_w * SSR_THICKNESS_SCALE ) {
					hit_t = hi;
					break;
				}
			}

			prev_t = t;
			prev_w = ray_w;
			prev_behind = behind;
		}

		if ( hit_t >= 0.0 ) {
			const vec2 hit_uv = mix( p0, p1, hit_t ) * 0.5 + 0.5;

			// how far along the ray in the world the hit is (0..1 of its length), from 1/w at the hit
			const float hit_w = 1.0 / mix( k0, k1, hit_t );
			const float hit_s = abs( c1.w - c0.w ) > 0.001 ? clamp( ( hit_w - c0.w ) / ( c1.w - c0.w ), 0.0, 1.0 ) : hit_t;

			const vec2 edge = smoothstep( vec2( 0.0 ), vec2( SSR_EDGE_FADE ), hit_uv ) * smoothstep( vec2( 0.0 ), vec2( SSR_EDGE_FADE ), 1.0 - hit_uv );
			const float far_fade = 1.0 - smoothstep( 0.6, 1.0, hit_s );
			hit_distance = abs( ray_dw ) > 1e-3 ? ( hit_w - c0.w ) / ray_dw : hit_s * SSR_MAX_DISTANCE;

			// blurred with the hit's distance from the surface, as seen from the eye at the hit (world surfaces)
			const float blur_r = min( blur * hit_s * SSR_MAX_DISTANCE / max( hit_w, 1.0 ) * u_camera.ssrCubeParams.w, SSR_BLUR_MAX );
			ssr_rgb = blurred_scene( hit_uv, blur_r, jitter, screen_size );
			ssr_conf = clamp( edge.x * edge.y * far_fade, 0.0, 1.0 );
		}
	}

	// --- the glowing sprites in front of what the screen's reflection hit: bright, so as strong as the surface
	// reflects, without the part of it the screen's reflection covers (SSR_OPACITY)
	vec3 glow = vec3( 0.0 );
	if ( u_camera.ssrSpriteParams.x > 0.5 )
		glow = sprites_glow( P0, R, hit_distance, blur ) * clamp( opacity / SSR_OPACITY, 0.0, 1.0 );
	const bool has_glow = max( glow.r, max( glow.g, glow.b ) ) > 0.002;

	// --- with the cube map where the screen's reflection is not trusted
	if ( have_cube ) {
		if ( ssr_conf >= 0.999 ) {
			out_color = ssr_output_glow( ssr_rgb, opacity, glow );
			return;
		}
		// the screen's part by its trust, the cube's the rest
		const vec4 cube = cube_trace( P0, R, jitter, blur );
		const vec3 cube_rgb = cube.rgb;
		const float cube_w = CUBE_OPACITY * ( 1.0 - ssr_conf ) * cube.a;
		const float a = ssr_conf + cube_w;
		if ( a <= 0.0 ) {
			if ( !has_glow )
				discard;
			out_color = ssr_output_glow( vec3( 0.0 ), 0.0, glow );
			return;
		}
		out_color = ssr_output_glow( ( ssr_rgb * ssr_conf + cube_rgb * cube_w ) / a, opacity * a, glow );
		return;
	}

	if ( ssr_conf <= 0.0 && !has_glow )
		discard;

	out_color = ssr_output_glow( ssr_rgb, opacity * max( ssr_conf, 0.0 ), glow );
}
