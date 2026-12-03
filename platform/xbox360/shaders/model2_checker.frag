#version 450
// A textured polygon with the Model 2 checker (model2_flat_checker.frag), see-through texels not drawn either
// (an opaque texture's are never see-through: its alpha is 1 everywhere).
layout(location = 0) in vec4 v_texcoord;
layout(location = 1) in float v_z;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_index;
layout(set = 0, binding = 1) uniform sampler2D u_palette;

void main()
{
	const float x = floor((gl_FragCoord.x - 175.0) * (1.0 / 1.875));
	const float y = floor(gl_FragCoord.y * (1.0 / 1.875));
	const float lod = max(2.0 * log2(v_z) - v_texcoord.w, 0.0);
	const vec2 texel = textureLod(u_index, v_texcoord.xy, lod).rg;
	if (fract((x + y) * 0.5) < 0.25 || texel.g < 0.5)
		discard;
	const float k = floor(texel.r * 127.5 + 0.01);
	o_color = vec4(textureLod(u_palette, vec2((k + 0.5) * (1.0 / 128.0), v_texcoord.z), 0.0).rgb, 1.0);
}
