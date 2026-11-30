// The Xbox 360 GPU renderer's frame, without xsdk (host-tested:
// tests/test_xbox360_model2.cpp): the Model 2 polygons of one frame, from
// rt::Video in external-3D mode, as the GPU draws them. Ported from the Vita's
// vitaGL renderer (platform/vita/gpu_gl.cpp), whose design it keeps:
//
//   * Textures are 4-bit texel indices. As on the board, the GPU filters the
//     INDEX, then looks the colour up: a source is the indices of one texture
//     region (R8G8: index * 16, alpha 0 for a see-through texel), shared by
//     every palette; a palette is one 128-entry row (luminance step k = index
//     * 8 + the filtered fraction) per luma base, colour and polygon luma.
//   * Flat polygons take their colour from a palette row too (every entry the
//     colour), so every polygon is drawn by the same lookup, and the vertices
//     carry no colour (no byte-order question on the GPU's side).
//   * The board draws in priority order and has no depth buffer; a depth
//     buffer reproduces that order: one depth per polygon, larger in front,
//     by its rank in the CPU renderer's order (platform/vita/polygon_order.h).
//   * Positions are in clip space times w, so the GPU interpolates u, v
//     perspective-correctly and the vertex shader passes them through.
//
// What differs from the Vita's: palettes are made again every frame (the
// game fades its palettes: rows keyed by index alone would keep old colours),
// and the sources are dropped when texture RAM is written (VideoMem::
// tex_generation), instead of only when a new game starts.
#pragma once
#include "gpu/tone.h"
#include "runtime/video.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace x360 {

// Where the 496x384 screen goes on the display: native pixel (x, y) at display (off_x + x * scale, off_y + y *
// scale), the display width x height. The 360's: 720p, square pixels, as tall as the display.
struct GpuViewport {
    float scale = 720.0f / 384.0f, off_x = (1280.0f - 496.0f * 720.0f / 384.0f) * 0.5f, off_y = 0.0f;
    float width = 1280.0f, height = 720.0f;
};

// One vertex, 32 bytes: clip-space position (x, y, z already times w), texture u, v (1 = the source's size),
// the palette row's coordinate p (v of the palette texture), and the polygon's texture level bias t: the board
// samples level 2 log2(z) - t (Raster: mml = fast_log2(z) - texlod, fast_log2 in 256ths of an octave, levels
// 128ths: t = texlod / 128), blending the two levels around it.
struct GpuVertex {
    float x, y, z, w;
    float u, v, p, t;
};
static_assert(sizeof(GpuVertex) == 32);

// The pixel shaders (shaders/model2_*.frag):
//   Flat          the palette row's first entry
//   Model         the source's filtered index through the palette row
//   ModelAlpha    the same, see-through texels discarded
//   *Checker      the Model 2 checker: one native pixel out of two discarded
enum class GpuProgram : uint8_t { Flat, FlatChecker, Model, ModelAlpha, ModelChecker, Count };
inline bool textured(GpuProgram p) { return p != GpuProgram::Flat && p != GpuProgram::FlatChecker; }

// Consecutive triangles sharing a program, a source and a scissor rectangle (display pixels, exclusive).
struct GpuBatch {
    GpuProgram program;
    int source; // -1 for flat polygons
    int clip_x0, clip_y0, clip_x1, clip_y1;
    uint32_t first, count; // vertices (count a multiple of 3)
};

// One index texture and its levels. The board's levels are not made from the base: level L is its own
// region of texture RAM (Raster: ((x - 2048) >> L) & 2047, ((y - 1024) >> L) & 1023, on the other sheet for odd
// L), w >> L by h >> L texels, down to the narrower side's 2 texels; the GPU samples them as a mip chain.
struct GpuSource {
    uint32_t width = 1, height = 1;       // level 0's (a source wider than kTextureLimit keeps every n-th texel)
    uint32_t source_w = 1, source_h = 1;  // in Model 2 texels
    uint32_t levels = 1;                  // 1 when the base was thinned (no level matches a thinned base)
    bool mirror_u = false, mirror_v = false, transparent = false;
    std::vector<uint8_t> texels;          // the levels' R8G8 pairs one after another: index * 16, alpha (0 or 255)
    uint32_t level_width(uint32_t level) const { return std::max(1u, width >> level); }
    uint32_t level_height(uint32_t level) const { return std::max(1u, height >> level); }
    size_t level_offset(uint32_t level) const { // in bytes
        size_t at = 0;
        for (uint32_t l = 0; l < level; ++l) at += size_t(level_width(l)) * level_height(l) * 2u;
        return at;
    }
};

struct GpuFrameStats {
    unsigned polys_in = 0, polys_out = 0, vertices = 0, batches = 0;
    unsigned skip_vertices = 0, skip_window = 0, skip_clip = 0, skip_texture = 0, skip_palette = 0,
             skip_renderer = 0, skip_invalid = 0;
    unsigned new_sources = 0, deferred_sources = 0, palette_rows = 0, source_resets = 0;
    uint32_t new_texels = 0;
};

class Model2Frame {
public:
    static constexpr uint32_t kPaletteWidth = 128; // luminance steps per palette row
    static constexpr uint32_t kPaletteRows = 2048; // rows in the palette texture
    static constexpr uint32_t kTextureLimit = 1024;
    // A cold cache is spread over several frames: new sources a frame, and texels decoded (the first always).
    static constexpr unsigned kSourceBuildBudget = 64;
    static constexpr uint32_t kSourceTexelBudget = 512u * 1024u;
    static constexpr size_t kSourceCacheBytes = 48u * 1024u * 1024u;

    Model2Frame();
    void set_viewport(const GpuViewport &viewport) { viewport_ = viewport; }
    // The colours' contrast (gpu/tone.h): the palettes are made each frame, so it shows at once.
    void set_tone(const Tone &tone) { tone_ = tone; }
    const GpuViewport &viewport() const { return viewport_; }

    // The frame's draw list from `video` (external 3D: Video::gpu_polys and gpu_mem, as of its last
    // screen update).
    void build(const rt::Video &video);
    // The same from the pieces (host tests): what Video's external 3D hands over.
    void build(const std::vector<rt::GeoPoly> &polys, int windows, const rt::VideoMem &mem, int crtc_x, int crtc_y,
               int render_x, int render_y);

    const std::vector<GpuVertex> &vertices() const { return vertices_; }
    const std::vector<GpuBatch> &batches() const { return batches_; }
    // kPaletteWidth x palette_rows() 0xAARRGGBB words, this frame's rows.
    const std::vector<uint32_t> &palette() const { return palette_; }
    uint32_t palette_rows() const { return uint32_t(palette_.size() / kPaletteWidth); }

    // Sources by id, stable until sources_reset(). The backend makes a texture of each id it has not seen;
    // after build() returns true from sources_reset(), it first drops every texture it made.
    const GpuSource &source(int id) const { return sources_[size_t(id)]; }
    size_t source_count() const { return sources_.size(); }
    bool sources_reset() const { return sources_reset_; }

    const GpuFrameStats &stats() const { return stats_; }
    // Drops every source (a new game).
    void reset();

private:
    int source_for(const rt::GeoPoly &poly, const rt::VideoMem &mem);
    int palette_row(uint32_t key, const rt::GeoPoly &poly, const rt::VideoMem &mem, bool textured);
    uint32_t color(uint32_t color_index, uint32_t luma, const rt::VideoMem &mem);
    uint32_t make_color(uint32_t color_index, uint32_t luma, const rt::VideoMem &mem) const;

    GpuViewport viewport_;
    uint8_t gamma_[256];
    Tone tone_;
    std::vector<GpuVertex> vertices_;
    std::vector<GpuBatch> batches_;
    std::vector<uint32_t> palette_;
    // This frame's tables, kept between frames so a frame allocates nothing (the console's build time): a
    // frame's number stamps the entries it made, so moving to the next frame empties them all.
    uint32_t frame_stamp_ = 0;
    // The colour of (palette entry, luma 0..63), made on first use (color()).
    static constexpr uint32_t kColorEntries = 1024u * 64u;
    std::vector<uint32_t> color_cache_, color_stamp_;
    // Palette key -> row: open addressing, twice the rows a frame can have.
    static constexpr uint32_t kPaletteSlots = 2 * kPaletteRows;
    std::vector<uint32_t> palette_key_, palette_slot_row_, palette_slot_stamp_;
    // Polygons gathered per batch (program, source, clip) before they are written batch by batch.
    struct Ref { size_t poly; float u_scale, v_scale, p, t; };
    struct Pending { GpuBatch batch; std::vector<Ref> refs; };
    std::vector<Pending> pending_; // the first pending_used_ are this frame's (their refs keep their storage)
    size_t pending_used_ = 0;
    // Batch key -> pending_ index: open addressing; more slots than a frame's batches can be (one a polygon).
    static constexpr uint32_t kBatchSlots = 16384;
    std::vector<uint64_t> batch_key_;
    std::vector<uint32_t> batch_slot_index_, batch_slot_stamp_;
    std::vector<GpuSource> sources_;
    std::unordered_map<uint32_t, int> source_index_; // (texheader[0] & 0x23ff) | (texheader[2] & 0x1fff) << 16
    size_t source_bytes_ = 0;
    uint64_t tex_generation_ = ~0ull;
    bool sources_reset_ = false, reset_pending_ = true;
    GpuFrameStats stats_;
    std::vector<float> depth_;
    std::vector<size_t> order_scratch_;
};

} // namespace x360
