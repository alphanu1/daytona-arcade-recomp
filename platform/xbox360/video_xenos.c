// The display through xsdk's GPU layer (video_xenos.h). One frame:
//   xsdk_present_begin (waits for a front buffer to come off screen)
//   the screen texture's quad (or, with the GPU renderer, the back layer's, the polygons (gpu/model2_xenos.cpp),
//   then the front layer's), then the text, into eDRAM
//   xsdk_gpu_resolve into the front buffer (eDRAM cleared for the next frame)
//   xsdk_present_end (shown at a vblank)
// as xsdk's samples/cube and samples/hello do (docs/GUIDE.md, "A title's life"). Two screen textures take
// turns: with two front buffers, the frame that last drew a texture is off screen, so the GPU is done with it
// when xsdk_present_begin returns, and the CPU may write it again (docs/GUIDE.md, "Memory the GPU reads").
#include "video_xenos.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// xsdk_add_shaders' header, named after the CMake target (CMakeLists.txt).
#ifndef DAYTONA_SHADERS_HEADER
#define DAYTONA_SHADERS_HEADER "default_shaders.h"
#endif
#include DAYTONA_SHADERS_HEADER
#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/shader.h"
#include "xsdk/text.h"
#include "xsdk/texture.h"

enum {
	BUFFERS = 2,
	SWAP_INTERVAL = 1,
	// The Guide's first opening held a frame up 2.7 s (xsdk docs/HARDWARE.md, "The Guide, milestone 37").
	BEGIN_TIMEOUT_MS = 5000,
	TEXTURES = 2, // a layer's, taking turns
	LAYERS = 2,   // the screen or back layer, and the front layer
	VERTEX_FLOATS = 4, // x, y, u, v
	VERTICES = 4,      // a triangle strip
	STRIDE_BYTES = VERTEX_FLOATS * 4,
	UV_OFFSET_BYTES = 8,
	QUAD_BYTES = VERTICES * STRIDE_BYTES,
	// The screen textures: the original screen, 496x384, fits (the widescreen enhancements are not offered here).
	TEXTURE_WIDTH = 512,
	TEXTURE_HEIGHT = 384,
	FENCE_TIMEOUT_MS = 1000,
};

static const XsdkVertexElement layout[] = {
	{ .usage = XSDK_USAGE_POSITION, .format = XSDK_VERTEX_FLOAT2, .offset_bytes = 0 },
	{ .usage = XSDK_USAGE_TEXCOORD, .format = XSDK_VERTEX_FLOAT2, .offset_bytes = UV_OFFSET_BYTES },
};

static struct {
	bool gpu, present, text, shaders;
	uint32_t width, height, address;
	XsdkShader vertex, pixel, see_through;
	XsdkSamplerState smooth, sharp;
	XsdkTexture textures[LAYERS][TEXTURES];
	uint32_t next[LAYERS], quad_width, quad_height;
	volatile uint32_t *quads;
	uint32_t *staging; // TEXTURE_WIDTH x TEXTURE_HEIGHT, CPU memory
	const uint8_t *tone; // contrast table, or NULL
} v;

// GPU memory takes 32-bit stores (xsdk docs/PITFALLS.md, "Plain stores to GPU memory").
static void write_gpu(volatile uint32_t *memory, const float *data, uint32_t count)
{
	for (uint32_t i = 0; i < count; i++) {
		uint32_t word;
		memcpy(&word, &data[i], 4);
		memory[i] = word;
	}
	xsdk_gpu_invalidate(xsdk_gpu_address(memory), count * 4);
}

bool x360_video_open(uint32_t *width, uint32_t *height)
{
	NTSTATUS status = xsdk_gpu_open();
	if (!NT_SUCCESS(status)) {
		xsdk_log_write("video: xsdk_gpu_open failed: 0x%08X", (unsigned)status);
		return false;
	}
	v.gpu = true;
	status = xsdk_present_open(XSDK_DISPLAY_720P, BUFFERS, SWAP_INTERVAL, &v.width, &v.height);
	if (!NT_SUCCESS(status)) {
		xsdk_log_write("video: xsdk_present_open failed: 0x%08X", (unsigned)status);
		return false;
	}
	v.present = true;
	status = xsdk_text_open();
	if (!NT_SUCCESS(status)) {
		xsdk_log_write("video: xsdk_text_open failed: 0x%08X", (unsigned)status);
		return false;
	}
	v.text = true;
	status = xsdk_shader_load(&v.vertex, blit_vert.container, blit_vert.container_bytes);
	if (NT_SUCCESS(status))
		status = xsdk_shader_load(&v.pixel, blit_frag.container, blit_frag.container_bytes);
	if (NT_SUCCESS(status))
		status = xsdk_shader_load(&v.see_through, layer_frag.container, layer_frag.container_bytes);
	if (NT_SUCCESS(status))
		status = xsdk_shader_set_vertex_layout(
			&v.vertex, layout, sizeof layout / sizeof layout[0], (const uint32_t[]){ STRIDE_BYTES });
	if (!NT_SUCCESS(status)) {
		xsdk_log_write("video: loading the shaders failed: 0x%08X", (unsigned)status);
		return false;
	}
	v.shaders = true;
	const XsdkSampler smooth = { .mag_filter = XSDK_FILTER_LINEAR, .min_filter = XSDK_FILTER_LINEAR,
		.mip_filter = XSDK_FILTER_POINT, .address_u = XSDK_ADDRESS_CLAMP, .address_v = XSDK_ADDRESS_CLAMP };
	const XsdkSampler sharp = { .mag_filter = XSDK_FILTER_POINT, .min_filter = XSDK_FILTER_POINT,
		.mip_filter = XSDK_FILTER_POINT, .address_u = XSDK_ADDRESS_CLAMP, .address_v = XSDK_ADDRESS_CLAMP };
	xsdk_texture_sampler_state(&v.smooth, &smooth);
	xsdk_texture_sampler_state(&v.sharp, &sharp);
	v.quads = xsdk_gpu_alloc(QUAD_BYTES);
	v.staging = calloc((size_t)TEXTURE_WIDTH * TEXTURE_HEIGHT, 4);
	if (!v.quads || !v.staging) {
		xsdk_log_write("video: out of memory for the screen");
		return false;
	}
	for (uint32_t layer = 0; layer < LAYERS; layer++)
		for (uint32_t i = 0; i < TEXTURES; i++) {
			status = xsdk_texture_create(
				&v.textures[layer][i], XSDK_FORMAT_A8R8G8B8, TEXTURE_WIDTH, TEXTURE_HEIGHT, 1, true);
			if (!NT_SUCCESS(status)) {
				xsdk_log_write("video: xsdk_texture_create failed: 0x%08X", (unsigned)status);
				return false;
			}
		}
	// The resolves clear depth to 0: the GPU renderer's polygons test GREATER_EQUAL, larger in front.
	xsdk_gpu_set_depth_clear(0.0f, 0);
	xsdk_log_write("video: the display is %ux%u", (unsigned)v.width, (unsigned)v.height);
	*width = v.width;
	*height = v.height;
	return true;
}

static void free_textures(void)
{
	for (uint32_t layer = 0; layer < LAYERS; layer++)
		for (uint32_t i = 0; i < TEXTURES; i++)
			if (v.textures[layer][i].texels)
				xsdk_texture_free(&v.textures[layer][i]);
	memset(v.textures, 0, sizeof v.textures);
	free(v.staging);
	v.staging = NULL;
}

void x360_video_close(void)
{
	if (v.present)
		xsdk_present_close(); // waits for the queued frames, so nothing still reads what is freed below
	free_textures();
	if (v.quads)
		xsdk_gpu_free(v.quads);
	if (v.shaders) {
		xsdk_shader_free(&v.vertex);
		xsdk_shader_free(&v.pixel);
		xsdk_shader_free(&v.see_through);
	}
	if (v.text)
		xsdk_text_close();
	if (v.gpu)
		xsdk_gpu_close();
	memset(&v, 0, sizeof v);
}

bool x360_video_begin(void)
{
	const NTSTATUS status = xsdk_present_begin(&v.address, BEGIN_TIMEOUT_MS);
	if (!NT_SUCCESS(status)) {
		xsdk_log_write("video: xsdk_present_begin failed: 0x%08X", (unsigned)status);
		return false;
	}
	xsdk_gpu_set_target(v.width, v.height);
	return true;
}

// The quad for a screen of this size: square pixels, as tall as the display, centred (the desktop's and the
// Vita's shape). Written only when the size changes, before the frame's draw reads it: the frames before that
// read the same words.
static void fit_quad(uint32_t width, uint32_t height)
{
	if (width == v.quad_width && height == v.quad_height)
		return;
	const float shown_width = (float)v.height * (float)width / (float)height;
	const float x = shown_width >= (float)v.width ? 1.0f : shown_width / (float)v.width;
	const float u = (float)width / (float)TEXTURE_WIDTH, vv = (float)height / (float)TEXTURE_HEIGHT;
	// Clip space is y up; texture v = 0 is the first row (docs/GUIDE.md, "Textures, render targets and resolves").
	const float quad[VERTICES * VERTEX_FLOATS] = {
		-x, 1.0f, 0.0f, 0.0f, //
		x, 1.0f, u, 0.0f,     //
		-x, -1.0f, 0.0f, vv,  //
		x, -1.0f, u, vv,      //
	};
	// The frames still queued may read the old quad: wait for them (a size change is rare: once at start).
	xsdk_gpu_wait(xsdk_gpu_fence(), FENCE_TIMEOUT_MS);
	write_gpu(v.quads, quad, VERTICES * VERTEX_FLOATS);
	v.quad_width = width;
	v.quad_height = height;
}

void x360_video_layer(uint32_t layer, const uint32_t *pixels, uint32_t width, uint32_t height, uint32_t stride,
	bool smooth, bool see_through)
{
	if (layer >= LAYERS || !width || !height || width > TEXTURE_WIDTH || height > TEXTURE_HEIGHT)
		return;
	fit_quad(width, height);
	XsdkTexture *const texture = &v.textures[layer][v.next[layer]];
	v.next[layer] = (v.next[layer] + 1) % TEXTURES;
	if (!v.tone) {
		for (uint32_t y = 0; y < height; y++)
			memcpy(&v.staging[(size_t)y * TEXTURE_WIDTH], &pixels[(size_t)y * stride], (size_t)width * 4);
	} else {
		const uint8_t *const t = v.tone;
		for (uint32_t y = 0; y < height; y++) {
			const uint32_t *in = &pixels[(size_t)y * stride];
			uint32_t *out = &v.staging[(size_t)y * TEXTURE_WIDTH];
			for (uint32_t x = 0; x < width; x++) {
				const uint32_t c = in[x]; // alpha kept: the front layer's 0 is see-through
				out[x] = (c & 0xff000000u) | (uint32_t)t[(c >> 16) & 0xff] << 16 | (uint32_t)t[(c >> 8) & 0xff] << 8 |
					t[c & 0xff];
			}
		}
	}
	xsdk_texture_upload_rows(texture, 0, 0, height, v.staging, TEXTURE_WIDTH * 4);
	xsdk_gpu_invalidate(texture->address, texture->size_bytes);
	xsdk_gpu_set_shaders(&v.vertex, see_through ? &v.see_through : &v.pixel);
	xsdk_built_shader_set_literals(&blit_vert);
	xsdk_built_shader_set_literals(see_through ? &layer_frag : &blit_frag);
	xsdk_gpu_set_texture(see_through ? LAYER_FRAG_SAMPLER_0_0 : BLIT_FRAG_SAMPLER_0_0, texture,
		smooth ? &v.smooth : &v.sharp);
	xsdk_gpu_set_vertices(0, xsdk_gpu_address(v.quads), QUAD_BYTES);
	xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_STRIP, VERTICES);
}

void x360_video_screen(const uint32_t *pixels, uint32_t width, uint32_t height, uint32_t stride, bool smooth)
{
	x360_video_layer(0, pixels, width, height, stride, smooth, false);
}

void x360_video_set_tone(const uint8_t *lut)
{
	v.tone = lut;
}

void x360_video_text(int32_t x, int32_t y, uint32_t scale, uint32_t argb, const char *utf8)
{
	xsdk_text_draw(x, y, scale, argb, utf8);
}

void x360_video_end(uint32_t clear_argb)
{
	xsdk_gpu_resolve(v.address, v.width, v.height, clear_argb);
	xsdk_present_end();
}
