
#version 460 core
#extension GL_GOOGLE_include_directive : require
#include "core/shader/core.glsl"
#include "core/shader/common.glsl"
#include "core/shader/lighting.glsl"

layout (push_constant) uniform PC {
	DrawInstanceBuffer inst;
	ShadowViewBuffer shadows;
	uint view;
} pc;

layout (location = 0) out vec2 out_uv;
layout (location = 1) flat out uint out_base_color_tex;

void main()
{
	int inst_id = gl_InstanceIndex;
	DrawInstance inst = pc.inst.data[inst_id];
	MeshInfo mesh_info = u_meshes[inst.mesh_id];
	MeshVertex vert = read_vertex(mesh_info, gl_VertexIndex);
	
	mat4 T = 
		u_transforms[inst.world_transform_id] * 
		u_transforms[inst.loc_transform_id];

	vec3 pos = (T * vec4(vert.pos, 1)).xyz; 

	gl_Position = pc.shadows[pc.view].v.T*vec4(pos, 1);
}

