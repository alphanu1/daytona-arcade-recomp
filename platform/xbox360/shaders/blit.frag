#version 450
// The screen texture's colour, opaque: the game's pixels carry no alpha the display wants.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_screen;

void main()
{
	o_color = vec4(texture(u_screen, v_uv).rgb, 1.0);
}
