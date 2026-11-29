#version 450
// A flat polygon with the Model 2 checker: the native pixels whose column and row add up to an even number are
// not drawn (Raster: (x ^ y) & 1 clear). The native pixel from the display's: the 496x384 screen at 1.875 times,
// 175 pixels in from the left of 1280x720 (gpu/model2_frame.h, GpuViewport).
layout(location = 0) in vec4 v_texcoord;
layout(location = 1) in float v_z;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 1) uniform sampler2D u_palette;

void main()
{
	const float x = floor((gl_FragCoord.x - 175.0) * (1.0 / 1.875));
	const float y = floor(gl_FragCoord.y * (1.0 / 1.875));
	if (fract((x + y) * 0.5) < 0.25)
		discard;
	o_color = vec4(textureLod(u_palette, vec2(0.5 / 128.0, v_texcoord.z), 0.0).rgb, 1.0);
}
