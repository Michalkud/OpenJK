#version 450
#extension GL_GOOGLE_include_directive : enable

// screen-space reflections, the vertex half: world surfaces, and models skinned on the CPU (r_ssrModels),
// whose positions and normals are their own: the main uniform's model matrix takes them to world space
// (identity for the world; see vk_draw_ssr in vk_shade_geometry.cpp, the fragment half is ssr.frag).
// Vertex input as the dynamic light pass binds it (vk_bind_lighting): position, the lighting stage's
// texture coordinates (for the normal map), normal

#include "global.h"

layout(push_constant) uniform Transform {
	mat4 mvp;
};

// laid out as vkUniform_t (vk_local.h): four vec4, the fog / refraction union (four more), the model matrix
layout(set = VK_DESC_UNIFORM, binding = VK_DESC_UNIFORM_MAIN_BINDING) uniform UBO {
	vec4 eyePos;
	vec4 lightPos;
	vec4 lightColor;
	vec4 lightVector;
	vec4 unionPart[4];
	mat4 modelMatrix;
};

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec2 in_tex_coord;
layout(location = 2) in vec3 in_normal;

layout(location = 0) out vec3 ws_position;
layout(location = 1) out vec3 ws_normal;
layout(location = 2) out vec2 frag_tex_coord;

out gl_PerVertex {
	vec4 gl_Position;
};

void main() {
	gl_Position = mvp * vec4( in_position, 1.0 );

	ws_position = ( modelMatrix * vec4( in_position, 1.0 ) ).xyz;
	ws_normal = mat3( modelMatrix ) * in_normal;
	frag_tex_coord = in_tex_coord;
}
