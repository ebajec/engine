#version 460 core
#extension GL_GOOGLE_include_directive : require
#include "core/shader/core.glsl"
#include "core/shader/common.glsl"

layout (location = 0) out vec3 out_pos;
layout (location = 1) out vec2 out_uv;
layout (location = 2) out vec3 out_normal;
layout (location = 3) flat out uint out_base_color_factor;

layout (location = 4) flat out uint out_base_color_tex;
layout (location = 5) flat out uint out_metallic_roughness_tex;
layout (location = 6) flat out uint out_normal_tex;
layout (location = 7) flat out uint out_emissive_tex;

layout (location = 8) flat out float out_metallic_factor;
layout (location = 9) flat out float out_roughness_factor;
layout (location = 10) flat out vec3 out_emissive_factor;

layout (push_constant) uniform PC {
	DrawInstanceBuffer inst;
} pc;

mat3 cofactor_signed(mat3 m)
{
    vec3 c0 = cross(m[1], m[2]);
    float s = sign(dot(m[0], c0)); // det(m) = dot(m[0], cross(m[1], m[2]))
    return s * mat3(c0, cross(m[2], m[0]), cross(m[0], m[1]));
}

void main()
{
	int inst_id = gl_InstanceIndex;
	DrawInstance inst = pc.inst.data[inst_id];

	MaterialInfo material = u_materials[inst.material_id];
	MeshInfo mesh_info = u_meshes[inst.mesh_id];
	MeshVertex vert = read_vertex(mesh_info, gl_VertexIndex);
	
	mat4 T = 
		u_transforms[inst.world_transform_id] * 
		u_transforms[inst.loc_transform_id];

	mat3 cof = cofactor_signed(mat3(T));

	vec3 pos = (T * vec4(vert.pos, 1)).xyz; 
	vec3 normal = normalize(cof * vert.normal); 

	out_pos = pos;
	out_uv = vert.uv;
	out_normal = normal;
	out_base_color_factor = material.base_color_factor;

	out_base_color_tex = material.base_color_tex;
	out_metallic_roughness_tex = material.metallic_roughness_tex;
	out_normal_tex = material.normal_tex;
	out_emissive_tex = material.emissive_tex;

	out_metallic_factor = unpackUnorm2x16(material.metallic_roughness_factor).x;
	out_roughness_factor = unpackUnorm2x16(material.metallic_roughness_factor).y;
	out_emissive_factor = unpackUnorm4x8(material.emissive_factor).rgb * material.emissive_scale;

	gl_Position = u_pass.pv*vec4(pos, 1);
}
