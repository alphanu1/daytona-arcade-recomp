#version 450
// A flat polygon: its palette row holds its colour in every entry.
layout(location = 0) in vec4 v_texcoord;
layout(location = 1) in float v_z;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 1) uniform sampler2D u_palette; // 128 x 2048 A8R8G8B8, point sampled

void main()
{
	o_color = vec4(textureLod(u_palette, vec2(0.5 / 128.0, v_texcoord.z), 0.0).rgb, 1.0);
}
