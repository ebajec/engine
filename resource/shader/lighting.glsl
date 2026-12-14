#ifndef EV2_LIGHTING_GLSL
#define EV2_LIGHTING_GLSL

#define PI 3.141592654

struct MaterialPatch
{
	vec3 pos;
	vec3 N;
	vec3 V;
	vec4 base;
	float metallic;
	float roughness;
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

#endif //EV2_LIGHTING_GLSL
