#version 460 core

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

#include "core/shader/core.glsl"
#include "core/shader/lighting.glsl"

layout (location = 0) in vec3 in_pos;
layout (location = 1) in vec2 in_uv;
layout (location = 2) in vec3 in_normal;
layout (location = 3) flat in vec4 in_base_color_factor;
layout (location = 4) flat in uint in_base_color_tex;
layout (location = 5) flat in uint in_metallic_roughness_tex;

layout (location = 0) out vec4 out_color;

#define SUN normalize(-vec3(1, 1, 1))

#define NLIGHTS 2

void main()
{
	vec4 base = 
		texture(u_textures[nonuniformEXT(in_base_color_tex)], in_uv) * 
		in_base_color_factor;
	float metallic = 
		texture(u_textures[nonuniformEXT(in_metallic_roughness_tex)], in_uv).b;
	float roughness = 
		texture(u_textures[nonuniformEXT(in_metallic_roughness_tex)], in_uv).g;

	vec3 N = in_normal;//normalize(cross(dFdy(in_pos), dFdx(in_pos)));
	vec3 V = normalize(u_pass.center - in_pos);

	MaterialPatch m = MaterialPatch(in_pos, N, V, base, metallic, roughness);

	vec3 color = vec3(0);

	DirectionalLight sun = DirectionalLight(SUN, vec3(1), 1);

	//color += calc_directional_light(m, sun);

	float t = ftime();
	vec3 P = vec3(sin(t),0,1 + cos(t));

	PointLight points[NLIGHTS] = {
		PointLight(P, vec3(0,0,1), 1),
		PointLight(vec3(-P.xy, P.z), vec3(1,1,0), 1)
	};

	for (int i = 0; i < NLIGHTS; ++i) {
		color += calc_point_light(m, points[i]);
	}

	vec3 ambient = base.rgb * 0.01;

	out_color = vec4(color + ambient, 1);
}

