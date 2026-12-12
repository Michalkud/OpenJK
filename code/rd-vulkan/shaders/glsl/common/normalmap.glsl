// normal maps (r_normalMaps). The maps are tangent space in DirectX's convention: x along +s, y along +t
// (down the image), z out of the surface. The tangent frame comes from the screen derivatives of the
// position and the texture coordinates (the gradients of s and t on the surface), so the vertices need
// no tangents. p: position, n: the normalized geometric normal facing the eye, tc: the texture
// coordinates, all in one space

// the frame: columns grad s, grad t (scaled together so the longer is 1) and n; false where it degenerates
bool normal_frame( vec3 p, vec3 n, vec2 tc, out mat3 frame )
{
	vec3 dp1 = dFdx( p );
	vec3 dp2 = dFdy( p );
	vec2 duv1 = dFdx( tc );
	vec2 duv2 = dFdy( tc );
	float det = dot( n, cross( dp1, dp2 ) );

	frame = mat3( 1.0 );
	if ( abs( det ) < 1e-12 )
		return false;

	vec3 dp2perp = cross( dp2, n );
	vec3 dp1perp = cross( n, dp1 );
	vec3 T = ( dp2perp * duv1.x + dp1perp * duv2.x ) * sign( det );	// grad s
	vec3 B = ( dp2perp * duv1.y + dp1perp * duv2.y ) * sign( det );	// grad t
	float m = max( dot( T, T ), dot( B, B ) );

	if ( m < 1e-24 )
		return false;
	m = inversesqrt( m );
	frame = mat3( T * m, B * m, n );
	return true;
}

// a texel of the map as a tangent-space vector, its tilt scaled by strength (0 = flat); not normalized
vec3 normal_texel( vec4 texel, float strength )
{
	vec3 t = texel.xyz * 2.0 - 1.0;
	return vec3( t.xy * strength, max( t.z, 0.0 ) );
}

// the normal with the normal map
vec3 normal_mapped( sampler2D map, vec3 p, vec3 n, vec2 tc, float strength )
{
	mat3 frame;

	if ( strength <= 0.0 || !normal_frame( p, n, tc, frame ) )
		return n;

	return normalize( frame * normal_texel( texture( map, tc ), strength ) );
}
