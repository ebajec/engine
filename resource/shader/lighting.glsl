#ifndef EV2_LIGHTING_GLSL
#define EV2_LIGHTING_GLSL

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

#include "core.glsl"

#define PI 3.141592654

#define NO_SHADOW 0xFFFFFFFF

struct MaterialPatch
{
	vec3 pos;
	vec3 N;
	vec3 N_geom;
	vec3 V;
	vec4 base;
	float metallic;
	float roughness;
};

struct LocalLight
{
	vec3 pos;
	float radius;
	vec3 dir;
	uint color;
	uint shadow;
	float cone;
	float intensity;
	uint pad;
};

struct DirLight
{
	vec3 dir;
	uint color;
	uint shadow;
	float intensity;
	uint _pad[2];
};

struct ShadowView
{
	mat4 T;
	vec2 uv_scale;
	vec2 uv_offset;
	uint map;
	float tex_scale;
	uint _pad[2];
};

layout (buffer_reference, std430, buffer_reference_align = 16) readonly buffer ShadowViewBuffer
{
	ShadowView v;
};

layout (buffer_reference, std430, buffer_reference_align = 16) readonly buffer DirLightBuffer
{
	DirLight v;
};

layout (buffer_reference, std430, buffer_reference_align = 16) readonly buffer LocalLightBuffer
{
	LocalLight v;
};

layout (buffer_reference, std430, buffer_reference_align = 16) readonly buffer LightBuffer
{
	uint num_loc_lights;
	uint num_dir_lights;
	LocalLightBuffer loc_lights;
	DirLightBuffer dir_lights;
	ShadowViewBuffer shadows;
};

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

vec3 brdf(in MaterialPatch m, vec3 L)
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

vec3 ambient_brdf(in MaterialPatch m)
{
    float NV = max(dot(m.N, m.V), 1e-4);
    vec3 F0 = mix(vec3(0.04), m.base.rgb, m.metallic);
    vec3 c_diff = m.base.rgb * (1 - m.metallic);

    vec4 r = m.roughness * vec4(-1, -0.0275, -0.572, 0.022)
            + vec4(1, 0.0425, 1.04, -0.04);
    float a = min(r.x * r.x, exp2(-9.28 * NV)) * r.x + r.y;
    vec2 AB = max(vec2(-1.04, 1.04) * a + r.zw, vec2(0));

    return c_diff * (1 - F0) + F0 * AB.x + AB.y;
}

float sample_shadow1x1(uint map, vec2 uv, float ref)
{
	return textureLod(u_shadows[nonuniformEXT(map)], vec3(uv, ref), 0);
}

float sample_shadow_3x3(uint map, vec2 uv, float ref)
{
	vec2 scale = 0.5/vec2(textureSize(u_shadows[nonuniformEXT(map)], 0));

	float s = 0;

	for (int y = -1; y <= 1; ++y) {
		for (int x = -1; x <= 1; ++x) {
			s += textureLod(u_shadows[nonuniformEXT(map)], 
				   vec3(uv + vec2(x,y) * scale, ref), 0);
		}
	}

	return s / 9.0;
}

float sample_shadow_tent5(uint map, vec2 uv, float ref)
{
        vec2 size = vec2(textureSize(u_shadows[nonuniformEXT(map)], 0));
        vec2 p = uv * size;
        vec2 base = floor(p + 0.5);
        vec2 s = p + 0.5 - base;
        base -= 0.5;

        vec2 w[3] = { 4 - 3 * s, vec2(7), 1 + 3 * s };
        vec2 o[3] = { (3 - 2 * s) / w[0] - 2, (3 + s) / w[1], s / w[2] + 2 };

        float sum = 0;
        for (int y = 0; y < 3; ++y)
                for (int x = 0; x < 3; ++x) {
                        vec2 q = (base + vec2(o[x].x, o[y].y)) / size;
                        sum += w[x].x * w[y].y *
                                textureLod(u_shadows[nonuniformEXT(map)], vec3(q, ref), 0);
                }
        return sum / 144.0;
}

// TODO: Handle boundaries between atlas regions
float get_shadow(in LightBuffer buf, uint id, vec3 P, vec3 N, vec3 L)
{
	if (id == NO_SHADOW)
		return 1.f;

	ShadowView shadow = buf.shadows[id].v;

	const float bias = 1e-6;

	float prod = min(dot(N, -L), 1);

	if (prod < 0)
		return 0;

	float sin_tht = sqrt(1 - prod*prod);

	const float tex_scale = shadow.tex_scale;

	vec4 clip = shadow.T * vec4(P + 2.2 * sin_tht * tex_scale * N, 1);
    vec3 ndc = clip.xyz / clip.w;
    vec2 uv = vec2(0.5 + 0.5 * ndc.x, 0.5 - 0.5 * ndc.y);
	float ref = ndc.z + bias;

	if (any(lessThan(uv, vec2(0))) || any(greaterThan(uv, vec2(1))))
        return 0;

	uv = shadow.uv_offset + uv * shadow.uv_scale;

	return sample_shadow_tent5(shadow.map, uv, ref);
}

vec3 calc_directional_light(in MaterialPatch m, in LightBuffer buf, in DirLight l)
{
	float s = get_shadow(buf, l.shadow, m.pos, m.N_geom, l.dir);

	vec3 radiance = s * l.intensity * PI * unpackUnorm4x8(l.color).rgb;
	return brdf(m, -l.dir) * radiance;
}

vec3 calc_point_light(in MaterialPatch m, in LightBuffer buf, in LocalLight l)
{
	vec3 r = vec3(l.pos - m.pos);
	float d_sq = dot(r,r);
	float factor = clamp(1.f - d_sq/(l.radius * l.radius), 0.f, 1.f);

	if (factor == 0.f)
		return vec3(0);

	vec3 L = normalize(r);

	float cone = float(dot(L, l.dir) > l.cone); 

	float s = cone * get_shadow(buf, l.shadow, m.pos, m.N_geom, l.dir);

	vec3 radiance = factor * s * l.intensity / max(d_sq, 1e-4) * unpackUnorm4x8(l.color).rgb;
	return brdf(m, L) * radiance;
}

vec3 calc_light(in MaterialPatch m, in LightBuffer lights)
{
	vec3 c = vec3(0);

	for (uint i = 0; i < lights.num_loc_lights; ++i) {
		c += calc_point_light(m, lights, lights.loc_lights[i].v);
	}

	for (uint i = 0; i < lights.num_dir_lights; ++i) {
		c += calc_directional_light(m, lights, lights.dir_lights[i].v);
	}

	return c;
}

#endif //EV2_LIGHTING_GLSL
