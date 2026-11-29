#version 450
// The Model 2 polygons (gpu/model2_frame.h, GpuVertex): the position is in clip space already, times w, so the GPU
// interpolates what follows perspective-correctly; the shader only passes it on.
layout(location = 0) in vec4 a_position;
layout(location = 2) in vec4 a_texcoord; // u, v (1 = the source's size), the palette row p, the level bias t
layout(location = 0) out vec4 v_texcoord;
layout(location = 1) out float v_z; // w, interpolated perspective-correctly: the pixel's own z

void main()
{
	gl_Position = a_position;
	v_texcoord = a_texcoord;
	v_z = a_position.w;
}
