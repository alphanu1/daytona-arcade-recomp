#version 450
// A textured polygon. As on the board, the texel INDEX is filtered (bilinear, between two levels), then looked up:
// luminance step k = the filtered index * 8, in the polygon's palette row (gpu/model2_frame.h). The level is the
// board's: 2 log2(z) less the polygon's bias (Raster: fast_log2(z) - texlod, in 128ths).
layout(location = 0) in vec4 v_texcoord;
layout(location = 1) in float v_z;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_index;   // R8G8: index * 16, alpha (0: see-through)
layout(set = 0, binding = 1) uniform sampler2D u_palette; // 128 x 2048 A8R8G8B8, point sampled

void main()
{
	const float lod = max(2.0 * log2(v_z) - v_texcoord.w, 0.0);
	const vec2 texel = textureLod(u_index, v_texcoord.xy, lod).rg;
	const float k = floor(texel.r * 127.5 + 0.01);
	o_color = vec4(textureLod(u_palette, vec2((k + 0.5) * (1.0 / 128.0), v_texcoord.z), 0.0).rgb, 1.0);
}
