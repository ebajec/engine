#version 460 core

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

#include "core/shader/core.glsl"

layout (location = 0) in vec3 in_pos;
layout (location = 1) in vec2 in_uv;
layout (location = 2) in vec3 in_normal;
layout (location = 3) flat in uint in_base_color_tex_id;
layout (location = 4) flat in vec4 in_base_color_factor;

layout (location = 0) out vec4 out_color;

vec3 calc_light(vec3 base, vec3 n)
{
	const vec3 sun = normalize(vec3(1,1,1));
	float f = mix(clamp(dot(n, sun), 0, 1), 1, 0.05);
	return f * base;
}

void main()
{
	vec4 base = 
		texture(u_textures[nonuniformEXT(in_base_color_tex_id)], in_uv) * 
		in_base_color_factor;

	vec3 n = normalize(cross(dFdx(in_pos), dFdy(in_pos)));
	vec3 c = calc_light(base.rgb, n);
	out_color = vec4(c, 1);
}

