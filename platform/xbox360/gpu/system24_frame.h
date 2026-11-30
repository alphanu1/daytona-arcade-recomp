// The System 24 tile layers on the Xbox 360's GPU, without xsdk (host-tested:
// tools/x360gpucheck --composite): the Vita's vitaGL design
// (platform/vita/gpu_gl.cpp, s24_prepare and s24_emit).
//
//   * Each of the 4 tile layers is a 512x512 texture of pen NUMBERS, twice:
//     the texels drawn behind the polygons and those drawn in front of them
//     (vita::upload_system24_layer_indices: opaque or not, category 0 or 1).
//     A texel is 0xff000000 | row * 4 << 8 | column * 2 (pen = row * 128 +
//     column; alpha 0 where nothing is drawn); the shader reads the column
//     from blue and the row from green of an A8R8G8B8 texture, then the pen's
//     colour from a 128x64 palette texture of the 8192 pens.
//   * The textures change only where tiles change (Video's tile generations),
//     not when a layer scrolls: scrolling, line scroll, windows and the split
//     modes are rectangles, each drawn from its place in the texture.
//   * Drawn as the CPU composes them: pen 0 over the screen, the layers from
//     3 down to 0 behind the polygons, then the same rectangles' front texels.
//
// The CPU keeps one copy of the 8 textures and the palette (System24Texels),
// and which 8-line bands changed, so each GPU copy is brought up to date
// with the bands it missed.
#pragma once
#include "gpu/tone.h"
#include "runtime/video.h"

#include <array>
#include <cstdint>
#include <vector>

namespace x360 {

struct S24Rect { int x0, x1, y0, y1, h, v; }; // native pixels [x0, x1) x [y0, y1); texture column x + h, row v + (y - y0)
struct S24Run { int layer; uint32_t first, count; }; // consecutive rects of one source layer

// This frame's rectangles from the System 24 registers (as Video::system24_word sees them).
class System24Frame {
public:
    void build(const rt::Video &video);
    const std::vector<S24Rect> &rects() const { return rects_; }
    const std::vector<S24Run> &runs() const { return runs_; } // in drawing order, layer 3 to 0
    uint32_t backdrop() const { return backdrop_; }             // pen 0, 0xAARRGGBB

private:
    std::vector<S24Rect> rects_, split_[2];
    std::vector<S24Run> runs_;
    uint32_t backdrop_ = 0;
};

// The CPU's copy of the textures: 0-3 the layers' back texels, 4-7 their front texels, then the palette.
class System24Texels {
public:
    static constexpr unsigned kSize = 512, kBands = kSize / 8, kTextures = 8;
    static constexpr unsigned kPaletteWidth = 128, kPaletteHeight = 64;
    static uint32_t index_texel(uint16_t pen, bool visible); // as vita::system24_index_texel

    System24Texels();
    // Brings the copy up to date with Video's tiles and pens; returns the tiles rewritten. Each band (8 lines)
    // it rewrites, and the palette if a pen changed, is marked dirty for every one of `copies` GPU copies.
    unsigned update(const rt::Video &video);
    void set_copies(unsigned copies) { dirty_.assign(copies, Dirty{}), mark_all(); }
    void reset() { generation_ = palette_generation_ = UINT64_MAX; } // the next update rewrites everything
    // The pens' contrast (gpu/tone.h); a change rewrites the palette at the next update.
    void set_tone(const Tone &tone) {
        if (tone.percent != tone_.percent) palette_generation_ = UINT64_MAX;
        tone_ = tone;
    }

    const uint32_t *texels(unsigned texture) const { return texels_[texture].data(); }
    const uint32_t *palette() const { return palette_.data(); }
    // GPU copy `copy`: whether band `band` of `texture` (or the palette) changed since the copy last took it;
    // taken() clears them.
    bool band_dirty(unsigned copy, unsigned texture, unsigned band) const { return dirty_[copy].bands[texture][band]; }
    bool palette_dirty(unsigned copy) const { return dirty_[copy].palette; }
    void taken(unsigned copy) { dirty_[copy] = Dirty{}; }

private:
    struct Dirty {
        std::array<std::array<bool, kBands>, kTextures> bands{};
        bool palette = false;
    };
    void mark_all();
    std::array<std::vector<uint32_t>, kTextures> texels_;
    std::vector<uint32_t> palette_;
    std::vector<Dirty> dirty_;
    uint64_t generation_ = UINT64_MAX, palette_generation_ = UINT64_MAX;
    Tone tone_;
};

// What the GPU draws, on the CPU (tests): the layers as the console composes them, native pixels.
// back: pen 0, then the back texels of each rect, layer 3 to 0; front: 0 (see-through), then the front texels.
void compose_system24(const System24Frame &frame, const System24Texels &texels, std::vector<uint32_t> &back,
                      std::vector<uint32_t> &front);
// The same from any copy of the textures (8 of 512x512) and the palette, as a GPU copy holds them.
void compose_system24(const System24Frame &frame, const uint32_t *const textures[8], const uint32_t *palette,
                      std::vector<uint32_t> &back, std::vector<uint32_t> &front);

} // namespace x360
