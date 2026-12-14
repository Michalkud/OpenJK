#version 450

// ground-truth ambient occlusion (r_gtao), Jimenez et al. 2016 "Practical Realtime Strategies for Accurate
// Indirect Occlusion", in the form of XeGTAO's main loop: per pixel a few slices through the surface along the view
// vector, on each the highest horizon either way, integrated against the surface normal's cosine.
//
// Drawn at half size into an R8 target from the depth buffer copy (vk_ssr_depth_copy); the normal comes from the
// depth itself. ao_apply.frag blurs this (depth aware) and multiplies it onto the scene.
// out_color.r = 1 where nothing is in the way, less where the surface is boxed in.

layout(set = 0, binding = 0) uniform sampler2D u_depth;

layout(push_constant) uniform Params {
	vec4 proj;		// the view's projection: P[0], P[5], P[10], P[14] (turns a depth value into a distance)
	vec4 gtao;		// x = world radius, y = intensity, z = power, w = fade out distance (world units)
	vec4 size;		// x, y = the depth copy's size in pixels, z, w = this target's
	vec4 extra;		// x = r_gtao mode (2 = show the occlusion alone), y = fade in start (world units)
} pc;

layout(location = 0) in vec2 frag_tex_coord;
layout(location = 0) out vec4 out_color;

// --- to tinker with ---
const int	SLICES			= 3;		// directions per pixel (the noise spreads the rest over the neighbours)
const int	STEPS			= 8;		// samples each way on a slice
const float	FALLOFF_RANGE	= 0.615;	// the outer part of the radius, where an occluder counts less and less
const float	MIN_RADIUS_PX	= 3.0;		// a radius smaller than this on the screen: not worth the samples
const float	MAX_RADIUS_PX	= 160.0;	// larger: far too many cache misses (a wall in front of the nose)
const float	START_PX		= 1.5;		// the nearest sample this many pixels out, else a slanted surface occludes itself
const float	WEAPON_DEPTH	= 0.3005;	// the first person weapon is drawn in the depth range 0 .. 0.3 (DEPTH_RANGE_WEAPON): no positions to occlude
const float	PI				= 3.14159265;

float depth_distance( float d )
{
	// the inverse of the projection (tr_main.cpp, R_SetupProjectionZ), as ssr.frag's depth_to_distance
	return pc.proj.w / ( d + pc.proj.z );
}

float fetch_distance( ivec2 p )
{
	const ivec2 q = clamp( p, ivec2( 0 ), ivec2( pc.size.xy ) - 1 );
	return depth_distance( texelFetch( u_depth, q, 0 ).r );
}

// the point in view space (x right, y up, the eye looks down -z) at a pixel
vec3 view_pos( ivec2 p, float dist )
{
	const vec2 ndc = ( vec2( p ) + 0.5 ) / pc.size.xy * 2.0 - 1.0;
	return vec3( ndc.x / pc.proj.x * dist, -ndc.y / pc.proj.y * dist, -dist );
}

float ign( vec2 p )
{
	// interleaved gradient noise (Jimenez, 2014)
	return fract( 52.9829189 * fract( dot( p, vec2( 0.06711056, 0.00583715 ) ) ) );
}

void main()
{
	const ivec2 ip = ivec2( gl_FragCoord.xy ) * 2;
	// the sky: nothing there to shade (the far end of the depth range, whichever way it runs)
	const float far_distance = max( depth_distance( 0.0 ), depth_distance( 1.0 ) );

	const float raw_depth = texelFetch( u_depth, clamp( ip, ivec2( 0 ), ivec2( pc.size.xy ) - 1 ), 0 ).r;
	const float dc = depth_distance( raw_depth );
	if ( raw_depth <= WEAPON_DEPTH || dc >= far_distance * 0.999 || dc < 1.0 ) {
		out_color = vec4( 1.0 );
		return;
	}

	const float R = pc.gtao.x;
	const float radius_px = min( R * pc.proj.x * 0.5 * pc.size.x / dc, MAX_RADIUS_PX );
	if ( radius_px < MIN_RADIUS_PX ) {
		out_color = vec4( 1.0 );
		return;
	}

	const vec3 P = view_pos( ip, dc );
	const vec3 V = normalize( -P );

	// the normal from the depth: along each axis the side that is nearer in depth (the other is across an edge)
	const float dl = fetch_distance( ip + ivec2( -1, 0 ) );
	const float dr = fetch_distance( ip + ivec2(  1, 0 ) );
	const float du = fetch_distance( ip + ivec2( 0, -1 ) );
	const float dd = fetch_distance( ip + ivec2( 0,  1 ) );
	const vec3 ex = abs( dr - dc ) < abs( dc - dl ) ? view_pos( ip + ivec2( 1, 0 ), dr ) - P : P - view_pos( ip + ivec2( -1, 0 ), dl );
	const vec3 ey = abs( dd - dc ) < abs( dc - du ) ? view_pos( ip + ivec2( 0, 1 ), dd ) - P : P - view_pos( ip + ivec2( 0, -1 ), du );
	vec3 N = cross( ex, ey );
	if ( dot( N, N ) < 1e-12 ) {
		out_color = vec4( 1.0 );
		return;
	}
	N = normalize( N );
	if ( dot( N, V ) < 0.0 )
		N = -N;

	const float noise_slice = ign( gl_FragCoord.xy );
	const float noise_step = ign( gl_FragCoord.xy + vec2( 5.588238, 5.588238 ) );

	const float falloff_range = FALLOFF_RANGE * R;
	const float falloff_from = R - falloff_range;

	float visibility = 0.0;
	for ( int slice = 0; slice < SLICES; slice++ ) {
		const float phi = ( float( slice ) + noise_slice ) / float( SLICES ) * PI;
		const vec2 omega = vec2( cos( phi ), sin( phi ) );	// on the screen, y up

		const vec3 dir = vec3( omega, 0.0 );
		const vec3 ortho = dir - dot( dir, V ) * V;
		const vec3 axis = cross( dir, V );
		const vec3 proj_n = N - axis * dot( N, axis );
		const float proj_len = length( proj_n );
		if ( proj_len < 1e-4 ) {
			visibility += 1.0;
			continue;
		}
		const float sign_n = sign( dot( ortho, proj_n ) );
		const float cos_n = clamp( dot( proj_n, V ) / proj_len, 0.0, 1.0 );
		const float n = sign_n * acos( cos_n );

		// the horizon cosines start as the ones of the tangent plane's half circle
		float h_cos0 = cos( n + PI * 0.5 );
		float h_cos1 = cos( n - PI * 0.5 );
		const float low0 = h_cos0;
		const float low1 = h_cos1;

		for ( int step = 0; step < STEPS; step++ ) {
			float s = ( float( step ) + noise_step ) / float( STEPS );
			s *= s;	// more samples near the pixel
			const float off = s * radius_px + START_PX;
			const ivec2 o = ivec2( floor( vec2( omega.x, -omega.y ) * off + 0.5 ) );

			const ivec2 p0 = ip + o;
			const vec3 d0 = view_pos( p0, fetch_distance( p0 ) ) - P;
			const float l0 = length( d0 );
			const float w0 = clamp( ( R - l0 ) / falloff_range, 0.0, 1.0 );	// 1 inside falloff_from, 0 at R
			h_cos0 = max( h_cos0, mix( low0, dot( d0, V ) / max( l0, 1e-4 ), w0 ) );

			const ivec2 p1 = ip - o;
			const vec3 d1 = view_pos( p1, fetch_distance( p1 ) ) - P;
			const float l1 = length( d1 );
			const float w1 = clamp( ( R - l1 ) / falloff_range, 0.0, 1.0 );
			h_cos1 = max( h_cos1, mix( low1, dot( d1, V ) / max( l1, 1e-4 ), w1 ) );
		}

		float h0 = -acos( clamp( h_cos1, -1.0, 1.0 ) );
		float h1 = acos( clamp( h_cos0, -1.0, 1.0 ) );
		h0 = n + clamp( h0 - n, -PI * 0.5, PI * 0.5 );
		h1 = n + clamp( h1 - n, -PI * 0.5, PI * 0.5 );

		const float arc0 = ( cos_n + 2.0 * h0 * sin( n ) - cos( 2.0 * h0 - n ) ) * 0.25;
		const float arc1 = ( cos_n + 2.0 * h1 * sin( n ) - cos( 2.0 * h1 - n ) ) * 0.25;
		visibility += proj_len * ( arc0 + arc1 );
	}

	out_color = vec4( vec3( clamp( visibility / float( SLICES ), 0.0, 1.0 ) ), 1.0 );
}
