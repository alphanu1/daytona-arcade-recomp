#version 450
// A System 24 layer over the 3D: its pixels with alpha 0 (nothing drawn there) not drawn.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_screen;

void main()
{
	const vec4 c = texture(u_screen, v_uv);
	if (c.a < 0.5)
		discard;
	o_color = vec4(c.rgb, 1.0);
}
