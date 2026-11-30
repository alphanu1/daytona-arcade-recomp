#version 450
// A System 24 tile layer (gpu/system24_frame.h): the texel holds a pen NUMBER, its column * 2 in blue and its
// row * 4 in green, alpha 0 where the layer draws nothing; the pen's colour is in the palette texture.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_index;   // 512x512 A8R8G8B8, point sampled, repeating
layout(set = 0, binding = 1) uniform sampler2D u_palette; // 128x64 A8R8G8B8, the 8192 pens, point sampled

void main()
{
	const vec4 texel = textureLod(u_index, v_uv, 0.0);
	if (texel.a < 0.5)
		discard;
	const float column = floor(texel.b * 127.5 + 0.01);
	const float row = floor(texel.g * 63.75 + 0.01);
	o_color = vec4(textureLod(u_palette, vec2((column + 0.5) * (1.0 / 128.0), (row + 0.5) * (1.0 / 64.0)), 0.0).rgb,
		1.0);
}
