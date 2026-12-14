#version 450

// ambient occlusion (r_gtao) onto the scene: the half size occlusion from ao.frag, blurred away from edges (each
// tap counts by how near its depth is to this pixel's), and mixed with white by intensity and by distance.
// Drawn over the main pass's color with a multiply blend (the base of what is lit), before blended surfaces and
// effects, so a saber, a glow, smoke or glass is not darkened. r_gtao 2: the occlusion alone, grey, no blend.

layout(set = 0, binding = 0) uniform sampler2D u_depth;	// the depth buffer copy, full size
layout(set = 1, binding = 0) uniform sampler2D u_ao;	// the occlusion, half size
layout(set = 2, binding = 0) uniform sampler2D u_scene;	// what is drawn so far (a copy of the main pass's color)

layout(push_constant) uniform Params {
	vec4 proj;		// the view's projection: P[0], P[5], P[10], P[14]
	vec4 gtao;		// x = world radius, y = intensity, z = power, w = fade out distance (world units)
	vec4 size;		// x, y = the depth copy's size in pixels, z, w = the occlusion's
	vec4 extra;		// x = r_gtao mode (2 = show the occlusion alone), y = fade in start (world units)
} pc;

layout(location = 0) in vec2 frag_tex_coord;
layout(location = 0) out vec4 out_color;

// --- to tinker with ---
const int	TAPS			= 2;		// half size texels each way around the pixel (5 x 5 in all)
const float	SPACE_SIGMA		= 2.2;		// the blur's reach in full size pixels
const float	WEAPON_DEPTH	= 0.3005;	// the first person weapon's depth range is 0 .. 0.3 (DEPTH_RANGE_WEAPON): left alone
const float	EMISSIVE_LO		= 0.55;		// a pixel this bright in some channel (light panels, glowing consoles) is left alone ...
const float	EMISSIVE_HI		= 0.85;		// ... entirely at this: occlusion is for what a light lands on, not for a light
const float	DEPTH_SHARPNESS	= 40.0;		// how fast a tap at another depth stops counting (per part of this pixel's distance)

float depth_distance( float d )
{
	return pc.proj.w / ( d + pc.proj.z );
}

float fetch_distance( ivec2 p )
{
	const ivec2 q = clamp( p, ivec2( 0 ), ivec2( pc.size.xy ) - 1 );
	return depth_distance( texelFetch( u_depth, q, 0 ).r );
}

void main()
{
	const ivec2 fp = ivec2( gl_FragCoord.xy );
	const float far_distance = max( depth_distance( 0.0 ), depth_distance( 1.0 ) );
	const float raw_depth = texelFetch( u_depth, clamp( fp, ivec2( 0 ), ivec2( pc.size.xy ) - 1 ), 0 ).r;
	const float dc = depth_distance( raw_depth );

	float vis = 1.0;
	float fade = 0.0;
	if ( raw_depth > WEAPON_DEPTH && dc < far_distance * 0.999 && dc >= 1.0 ) {
		const ivec2 base = fp / 2;
		const ivec2 ao_max = ivec2( pc.size.zw ) - 1;
		float sum = 0.0;
		float wsum = 0.0;
		for ( int y = -TAPS; y <= TAPS; y++ ) {
			for ( int x = -TAPS; x <= TAPS; x++ ) {
				const ivec2 t = clamp( base + ivec2( x, y ), ivec2( 0 ), ao_max );
				// ao.frag looked at the full size pixel at 2 * t
				const ivec2 tp = t * 2;
				const float dt = fetch_distance( tp );
				const vec2 dp = vec2( tp - fp );
				const float w = exp( -dot( dp, dp ) / ( 2.0 * SPACE_SIGMA * SPACE_SIGMA ) )
					* exp( -abs( dt - dc ) / dc * DEPTH_SHARPNESS );
				sum += w * texelFetch( u_ao, t, 0 ).r;
				wsum += w;
			}
		}
		vis = wsum > 1e-5 ? sum / wsum : texelFetch( u_ao, clamp( base, ivec2( 0 ), ao_max ), 0 ).r;
		vis = pow( clamp( vis, 0.0, 1.0 ), max( pc.gtao.z, 0.01 ) );
		// near fully, to nothing at the far end
		fade = ( 1.0 - smoothstep( pc.extra.y, pc.gtao.w, dc ) ) * pc.gtao.y;
		const vec3 scene = texture( u_scene, gl_FragCoord.xy / pc.size.xy ).rgb;
		fade *= 1.0 - smoothstep( EMISSIVE_LO, EMISSIVE_HI, max( scene.r, max( scene.g, scene.b ) ) );
	}

	const float result = mix( 1.0, vis, clamp( fade, 0.0, 1.0 ) );
	if ( int( pc.extra.x + 0.5 ) == 2 )
		out_color = vec4( vec3( vis ), 1.0 );
	else
		out_color = vec4( vec3( result ), 1.0 );
}
