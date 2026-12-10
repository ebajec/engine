// Vertex shader body for a quad showing u_tex in the 2D world of the current
// pass, scaled to the texture's aspect ratio. Draw 6 vertices.
//
// With IMAGE_QUAD_ORIGIN_LOWER defined, this will flip the image
layout (set = EV2_BASE_USER_SET, binding = 0) uniform sampler2D u_tex;

layout (location = 0) out vec2 frag_pos;
layout (location = 1) out vec2 frag_uv;

void main()
{
	const vec2 corners[4] = {
		vec2(-1,-1),
		vec2( 1,-1),
		vec2(-1, 1),
		vec2( 1, 1)
	};

	// Two CCW triangles.
	const uint quad_idx[6] = {0, 1, 2, 1, 3, 2};

	vec2 pos = corners[quad_idx[gl_VertexIndex]];
	vec2 uv = 0.5 * pos + 0.5;

#ifndef IMAGE_QUAD_ORIGIN_LOWER
	uv.y = 1.0 - uv.y;
#endif

	ivec2 size = textureSize(u_tex, 0);

	float aspect = float(size.x)/float(size.y);
	pos.x *= aspect;

	float scr_aspect = u_pass.resolution.x / u_pass.resolution.y;
	if (scr_aspect < aspect) {
		pos *= scr_aspect/aspect;
	}

	frag_pos = pos;
	frag_uv = uv;

	gl_Position = u_pass.pv * vec4(pos,0.0,1.0);
}
