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
layout (location = 6) flat in uint in_normal_tex;
layout (location = 7) flat in float in_metallic_factor;
layout (location = 8) flat in float in_roughness_factor;

layout (location = 0) out vec4 out_color;

layout (push_constant) uniform PC {
	layout (offset = 8)
	LightBuffer lights;
} pc;

#define SUN normalize(-vec3(1, 1, 1))

#define NLIGHTS 2

vec3 perturb_normal(vec3 N, vec3 p, vec2 uv, vec3 n_ts)
{
	vec2 uv_x = dFdx(uv), uv_y = dFdy(uv);
	vec3 p_x = dFdx(p), p_y = dFdy(p);

	vec3 Su = p_x * uv_y.y - p_y * uv_x.y;
	vec3 Sv = p_y * uv_x.x - p_x * uv_y.x;

	vec3 T = cross(Sv, N);
	vec3 B = cross(N, Su);
	
	float det = dot(N, cross(p_x, p_y));
	float norm2 = max(dot(T,T), dot(B,B));

	if (norm2 == 0)
		return N;

	return normalize((sign(det) / sqrt(norm2)) * (T * n_ts.x - B * n_ts.y) + N * n_ts.z); 
}

void main()
{
	vec4 base = 
		texture(u_textures[nonuniformEXT(in_base_color_tex)], in_uv); 

	base.rgb = pow(base.rgb, vec3(2.2));
	base *= in_base_color_factor;

	if (base.a < 1)
		discard;

	float metallic = 
		in_metallic_factor *
		texture(u_textures[nonuniformEXT(in_metallic_roughness_tex)], in_uv).b;
	float roughness = max( 
		in_roughness_factor *
		texture(u_textures[nonuniformEXT(in_metallic_roughness_tex)], in_uv).g, 0.045);

	vec3 N_geom = normalize(in_normal);
	vec3 N = N_geom;

	if (bool(in_normal_tex)) {
		vec3 n_ts = texture(u_textures[nonuniformEXT(in_normal_tex)], in_uv).xyz * 2.0 - 1.0;
		N = perturb_normal(N, in_pos, in_uv, n_ts);
	}
	vec3 V = normalize(u_pass.center - in_pos);

	MaterialPatch m = MaterialPatch(
		in_pos, N, N_geom, V, base, metallic, roughness);

	vec3 color = vec3(0);

	for (int i = 0; i < pc.lights.count; ++i) {
		color += calc_directional_shadow_light(m, pc.lights.data[i]);
	}

	vec3 ambient = ambient_brdf(m) * 0.05;

	out_color = vec4(color + ambient, 1);
}

