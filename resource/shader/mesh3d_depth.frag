
#version 460 core

#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

#include "core/shader/core.glsl"

layout (location = 0) in vec2 in_uv;
layout (location = 1) flat in uint in_base_color_tex;

void main()
{
	//vec4 base = texture(u_textures[nonuniformEXT(in_base_color_tex)], in_uv).a; 

}

