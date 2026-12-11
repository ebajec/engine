#version 460 core

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

#include "core/shader/core.glsl"

layout (location = 0) in vec3 in_pos;
layout (location = 1) in vec2 in_uv;
layout (location = 2) in vec3 in_normal;
layout (location = 3) flat in vec4 in_base_color_factor;
layout (location = 4) flat in uint in_base_color_tex;
layout (location = 5) flat in uint in_metallic_roughness_tex;

layout (location = 0) out vec4 out_color;

#define SUN (-vec3(1, 1, 1))
#define PI 3.141592654

float D_GGX(float a2, float NH)
{
        float d = NH * NH * (a2 - 1.0) + 1.0;
        return a2 / (PI * d * d);
}

float V_GGX(float a2, float NL, float NV)
{
        float gl = NL + sqrt(a2 + (1.0 - a2) * NL * NL);
        float gv = NV + sqrt(a2 + (1.0 - a2) * NV * NV);
        return 1.0 / (gl * gv);
}

struct MaterialPatch
{
	vec3 pos;
	vec3 N;
	vec3 V;
	vec4 base;
	float metallic;
	float roughness;
};

vec3 bdrf(in MaterialPatch m, vec3 L)
{
	// From the example in the glTF spec
	vec3 H = normalize(0.5 * (L + m.V));

	vec3 diffuse = m.base.rgb * (1 - m.metallic);
	vec3 F0 = mix(vec3(0.04), m.base.rgb, m.metallic);
	float alpha = m.roughness * m.roughness;

	float VH = max(dot(m.V, H), 0);
	float NL = max(dot(m.N, L), 0);
	float NH = max(dot(m.N, H), 0);
	float NV = max(dot(m.N, m.V), 1e-4);

	vec3 F = F0 + (vec3(1) - F0) * pow(1 - abs(VH), 5);
	vec3 f_diffuse = (vec3(1) - F) * (diffuse / PI);
	vec3 f_spec = F * V_GGX(alpha * alpha, NL, NV) * D_GGX(alpha * alpha, NH);

	return (f_spec + f_diffuse) * NL;
}

struct PointLight
{
	vec3 pos;
	vec3 color;	
	float intensity;
};

vec3 calc_point_light(in MaterialPatch m, in PointLight light)
{
	vec3 r = vec3(light.pos - m.pos);
	vec3 radiance = (light.intensity * PI / dot(r,r)) * light.color;
	return bdrf(m, normalize(r)) * radiance;
}

struct DirectionalLight
{
	vec3 dir;
	vec3 color;	
	float intensity;
};

vec3 calc_directional_light(in MaterialPatch m, in DirectionalLight light)
{
	vec3 radiance = light.intensity * PI * light.color;
	return bdrf(m, -light.dir) * radiance;
}
#define NLIGHTS 2

void main()
{
	vec4 base = 
		texture(u_textures[nonuniformEXT(in_base_color_tex)], in_uv) * 
		in_base_color_factor;
	float metallic = 
		texture(u_textures[nonuniformEXT(in_metallic_roughness_tex)], in_uv).r;
	float roughness = 
		texture(u_textures[nonuniformEXT(in_metallic_roughness_tex)], in_uv).g;

	vec3 N = in_normal;//normalize(cross(dFdy(in_pos), dFdx(in_pos)));
	vec3 V = normalize(u_pass.center - in_pos);

	MaterialPatch m = MaterialPatch(in_pos, N, V, base, metallic, roughness);

	vec3 color = vec3(0);

	DirectionalLight sun = DirectionalLight(SUN, vec3(1), 1);

	color += calc_directional_light(m, sun);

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

