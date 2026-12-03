#version 450
// A textured polygon with see-through texels (index 15): model2_model.frag, the pixel not drawn where the filtered
// texels are mostly see-through (Raster: the blended flag under 0x400000).
layout(location = 0) in vec4 v_texcoord;
layout(location = 1) in float v_z;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_index;
layout(set = 0, binding = 1) uniform sampler2D u_palette;

void main()
{
	const float lod = max(2.0 * log2(v_z) - v_texcoord.w, 0.0);
	const vec2 texel = textureLod(u_index, v_texcoord.xy, lod).rg;
	if (texel.g < 0.5)
		discard;
	const float k = floor(texel.r * 127.5 + 0.01);
	o_color = vec4(textureLod(u_palette, vec2((k + 0.5) * (1.0 / 128.0), v_texcoord.z), 0.0).rgb, 1.0);
}
