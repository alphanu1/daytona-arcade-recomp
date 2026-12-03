// The display, through xsdk's GPU layer (video_xenos.c): the game's screen as
// one textured quad at its own aspect, centred on the 1280x720 display, and
// text over it (xsdk_text). Called from the drawing thread only.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opens the GPU, the display and the text; false (with the reason in the log) if any of them failed.
bool x360_video_open(uint32_t *width, uint32_t *height);
void x360_video_close(void);
// Starts a frame: waits for a front buffer to come off screen (that paces the loop to the display).
bool x360_video_begin(void);
// Copies the screen (width x height 0x00RRGGBB words, stride words apart) into the next screen texture and
// draws it, filtered or sharp, as large as the display's height allows at square pixels.
void x360_video_screen(const uint32_t *pixels, uint32_t width, uint32_t height, uint32_t stride, bool smooth);
// The same for one of the GPU renderer's two System 24 layers: 0 the back (opaque, under the polygons), 1 the
// front (see_through: its pixels of alpha 0 not drawn), each with textures of its own.
void x360_video_layer(uint32_t layer, const uint32_t *pixels, uint32_t width, uint32_t height, uint32_t stride,
	bool smooth, bool see_through);
// The contrast table for x360_video_screen and x360_video_layer: 256 entries, each colour channel through it
// (gpu/tone.h), or NULL for the colours as they are. The table must outlive its use.
void x360_video_set_tone(const uint8_t *lut);
void x360_video_text(int32_t x, int32_t y, uint32_t scale, uint32_t argb, const char *utf8);
// Ends the frame: shows it at the next vblank; the next frame starts on clear_argb.
void x360_video_end(uint32_t clear_argb);

#ifdef __cplusplus
}
#endif
