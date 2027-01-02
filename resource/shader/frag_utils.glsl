#ifndef EV2_FRAG_UTILS_GLSL
#define EV2_FRAG_UTILS_GLSL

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

#endif
