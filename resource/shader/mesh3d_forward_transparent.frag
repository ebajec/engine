#version 460 core

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

#include "core/shader/core.glsl"
#include "core/shader/lighting.glsl"
#include "core/shader/frag_utils.glsl"

layout (location = 0) in vec3 in_pos;
layout (location = 1) in vec2 in_uv;
layout (location = 2) in vec3 in_normal;
layout (location = 3) flat in uint in_base_color_factor;

layout (location = 4) flat in uint in_base_color_tex;
layout (location = 5) flat in uint in_metallic_roughness_tex;
layout (location = 6) flat in uint in_normal_tex;
layout (location = 7) flat in uint in_emissive_tex;

layout (location = 8) flat in float in_metallic_factor;
layout (location = 9) flat in float in_roughness_factor;
layout (location = 10) flat in vec3 in_emissive_factor;


layout (location = 0) out vec4 out_color;

layout (push_constant) uniform PC {
	layout (offset = 8)
	LightBuffer lights;
} pc;

// TODO: This is just duplicated...

void main()
{
	vec4 base = 
		texture(u_textures[nonuniformEXT(in_base_color_tex)], in_uv); 

	base.rgb = pow(base.rgb, vec3(2.2));
	base *= unpackUnorm4x8(in_base_color_factor);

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

	vec3 emissive = in_emissive_factor * 
		pow(texture(u_textures[nonuniformEXT(in_emissive_tex)], in_uv).rgb, vec3(2.2));

	vec3 light = calc_light(m, pc.lights);
	vec3 ambient = ambient_brdf(m) * 0.04;

	vec3 color = emissive + ambient + light;
	color = vec3(1) - exp(-color);
	out_color = vec4(color, base.a);
}

