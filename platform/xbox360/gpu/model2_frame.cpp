#include "gpu/model2_frame.h"

#include "polygon_order.h" // platform/vita: the CPU renderer's draw order
#include "texel_index.h"   // platform/vita: one texel index from packed texture RAM

#include <algorithm>
#include <bit>
#include <cmath>

namespace x360 {
namespace {

uint16_t le16(const uint8_t *base, uint32_t index) { return uint16_t(base[index * 2] | base[index * 2 + 1] << 8); }
uint32_t argb(uint8_t r, uint8_t g, uint8_t b) { return 0xff000000u | uint32_t(r) << 16 | uint32_t(g) << 8 | b; }

// A textured palette's key keeps the polygon's whole luma (the Vita's keeps 64 levels of it): palettes are made
// each frame, so the extra rows only cost the frames that use them.
constexpr uint32_t kFlatKey = 1u << 31; // a flat colour's row, not a texture's palette

} // namespace

Model2Frame::Model2Frame()
    : color_cache_(kColorEntries), color_stamp_(kColorEntries, 0), palette_key_(kPaletteSlots),
      palette_slot_row_(kPaletteSlots), palette_slot_stamp_(kPaletteSlots, 0), batch_key_(kBatchSlots),
      batch_slot_index_(kBatchSlots), batch_slot_stamp_(kBatchSlots, 0) {
    // MAME video_start, as rt::Raster.
    for (int i = 0; i < 256; ++i) gamma_[i] = uint8_t(std::max((double(i) - 64.0) * 255.0 / 191.0, 0.0));
}

void Model2Frame::reset() {
    sources_.clear();
    source_index_.clear();
    source_bytes_ = 0;
    tex_generation_ = ~0ull;
    reset_pending_ = true; // build() tells the backend
}

// The colour of a palette entry at this luma (0..63), as the CPU renderer's: the colour table, then gamma.
// The same, made once a frame for each (entry, luma) used: a frame's palette rows ask for each many times.
uint32_t Model2Frame::color(uint32_t color_index, uint32_t luma, const rt::VideoMem &mem) {
    const uint32_t at = (color_index & 0x3ff) << 6 | (luma & 0x3f);
    if (color_stamp_[at] != frame_stamp_) {
        color_cache_[at] = make_color(color_index, luma, mem);
        color_stamp_[at] = frame_stamp_;
    }
    return color_cache_[at];
}

uint32_t Model2Frame::make_color(uint32_t color_index, uint32_t luma, const rt::VideoMem &mem) const {
    const uint32_t c = le16(mem.palram, color_index + 0x1000) & 0x7fff;
    const uint8_t r = gamma_[le16(mem.colorxlat, (((c >> 0) & 0x1f) << 8) + luma) & 0xff];
    const uint8_t g = gamma_[le16(mem.colorxlat, 0x4000 / 2 + (((c >> 5) & 0x1f) << 8) + luma) & 0xff];
    const uint8_t b = gamma_[le16(mem.colorxlat, 0x8000 / 2 + (((c >> 10) & 0x1f) << 8) + luma) & 0xff];
    return argb(tone_.lut[r], tone_.lut[g], tone_.lut[b]);
}

// This frame's row for a palette (made on first use), -1 when the texture is full. A textured polygon's
// entry k = the colour of luminance step k: luma = lumaram[luma base + k] * polygon luma / 256 (the
// Vita's palette_row). A flat polygon's: its colour at luma >> 2 in every entry (the Vita's solid_color).
int Model2Frame::palette_row(uint32_t key, const rt::GeoPoly &poly, const rt::VideoMem &mem, bool textured) {
    uint32_t slot = (key * 2654435761u) >> 20; // 12 bits: kPaletteSlots
    for (; palette_slot_stamp_[slot] == frame_stamp_; slot = (slot + 1) & (kPaletteSlots - 1))
        if (palette_key_[slot] == key) return int(palette_slot_row_[slot]);
    const uint32_t row = palette_rows();
    if (row >= kPaletteRows) return -1;
    palette_.resize(palette_.size() + kPaletteWidth);
    uint32_t *out = &palette_[size_t(row) * kPaletteWidth];
    const uint32_t color_index = (poly.texheader[3] >> 6) & 0x3ff;
    if (textured) {
        const uint32_t lumabase = poly.texheader[1] & 0xff, luma_scale = poly.luma;
        for (uint32_t k = 0; k < kPaletteWidth; ++k) {
            const uint32_t luma = std::min(uint32_t(mem.lumaram[((lumabase << 7) + k) * 4]) * luma_scale / 256, 0x3fu);
            out[k] = color(color_index, luma, mem);
        }
    } else {
        std::fill(out, out + kPaletteWidth, color(color_index, uint32_t(poly.luma >> 2), mem));
    }
    palette_key_[slot] = key;
    palette_slot_row_[slot] = row;
    palette_slot_stamp_[slot] = frame_stamp_;
    return int(row);
}

int Model2Frame::source_for(const rt::GeoPoly &poly, const rt::VideoMem &mem) {
    const uint32_t key = uint32_t(poly.texheader[0] & 0x23ff) | uint32_t(poly.texheader[2] & 0x1fff) << 16;
    const auto found = source_index_.find(key);
    if (found != source_index_.end()) return found->second;
    if (source_bytes_ >= kSourceCacheBytes) return -1; // emptied at the next texture RAM write or new game
    GpuSource s;
    s.source_w = 32u << (poly.texheader[0] & 7);
    s.source_h = 32u << ((poly.texheader[0] >> 3) & 7);
    const uint32_t texels = std::min(s.source_w, kTextureLimit) * std::min(s.source_h, kTextureLimit) * 4 / 3; // with its levels
    if (stats_.new_sources > 0 &&
        (stats_.new_sources >= kSourceBuildBudget || stats_.new_texels + texels > kSourceTexelBudget)) {
        ++stats_.deferred_sources;
        return -1;
    }
    s.transparent = (poly.texheader[0] >> 13) & 1;
    s.mirror_u = (poly.texheader[0] >> 8) & 1;
    s.mirror_v = (poly.texheader[0] >> 9) & 1;
    const uint32_t step_x = std::max(1u, (s.source_w + kTextureLimit - 1) / kTextureLimit);
    const uint32_t step_y = std::max(1u, (s.source_h + kTextureLimit - 1) / kTextureLimit);
    s.width = (s.source_w + step_x - 1) / step_x;
    s.height = (s.source_h + step_y - 1) / step_y;
    const uint32_t texx = 32u * (poly.texheader[2] & 0x3f), texy = 32u * ((poly.texheader[2] >> 6) & 0x1f);
    const uint32_t *sheets[2] = {(poly.texheader[2] & 0x1000) ? mem.tex1 : mem.tex0,
                                 (poly.texheader[2] & 0x1000) ? mem.tex0 : mem.tex1};
    // Raster's max_level: levels down to the narrower side's 2 texels.
    if (step_x == 1 && step_y == 1) s.levels = uint32_t(30 - std::countl_zero(std::min(s.source_w, s.source_h))) + 1;
    s.texels.resize(s.level_offset(s.levels));
    const uint8_t transparent_alpha = s.transparent ? 0 : 255; // alpha of index 15
    for (uint32_t level = 0; level < s.levels; ++level) {
        const uint32_t w = s.level_width(level), h = s.level_height(level);
        const uint32_t bx = level ? ((texx - 2048u) >> level) & 2047u : texx;
        const uint32_t by = level ? ((texy - 1024u) >> level) & 1023u : texy;
        const uint32_t *sheet = sheets[level & 1];
        uint8_t *texels = &s.texels[s.level_offset(level)];
        for (uint32_t y = 0; y < h; ++y) {
            const uint32_t ty = std::min(y * step_y, s.source_h - 1);
            uint8_t *row = &texels[size_t(y) * w * 2u];
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t index = vita::texel_index(bx, by, x * step_x, ty, sheet);
                row[x * 2u] = uint8_t(index * 16);
                row[x * 2u + 1] = index == 15 ? transparent_alpha : 255;
            }
        }
        // See-through texels take a neighbour's index, so filtering at an edge blends no index 15 in.
        if (!s.transparent) continue;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const size_t i = (size_t(y) * w + x) * 2u;
                if (texels[i + 1]) continue;
                const size_t n[4] = {(size_t(y) * w + (x + 1) % w) * 2u, (size_t(y) * w + (x + w - 1) % w) * 2u,
                                     (size_t((y + 1) % h) * w + x) * 2u, (size_t((y + h - 1) % h) * w + x) * 2u};
                for (size_t j : n)
                    if (texels[j + 1]) { texels[i] = texels[j]; break; }
            }
    }
    source_bytes_ += s.texels.size();
    ++stats_.new_sources;
    stats_.new_texels += uint32_t(s.texels.size() / 2);
    const int id = int(sources_.size());
    sources_.push_back(std::move(s));
    source_index_.emplace(key, id);
    return id;
}

void Model2Frame::build(const rt::Video &video) {
    build(video.gpu_polys(), video.gpu_windows(), video.gpu_mem(), video.crtc_x(), video.crtc_y(), video.render_x(),
          video.render_y());
}

void Model2Frame::build(const std::vector<rt::GeoPoly> &polys, int windows, const rt::VideoMem &mem, int crtc_x,
                        int crtc_y, int rx, int ry) {
    stats_ = {};
    stats_.polys_in = unsigned(polys.size());
    vertices_.clear();
    batches_.clear();
    palette_.clear();
    if (++frame_stamp_ == 0) { // a new frame's stamp; after 2^32 frames, the stamps start again from clean
        std::fill(color_stamp_.begin(), color_stamp_.end(), 0u);
        std::fill(palette_slot_stamp_.begin(), palette_slot_stamp_.end(), 0u);
        std::fill(batch_slot_stamp_.begin(), batch_slot_stamp_.end(), 0u);
        frame_stamp_ = 1;
    }
    if (mem.tex_generation != tex_generation_) {
        // Texture RAM was written since the sources were made: make them again from what it holds now.
        if (!sources_.empty()) ++stats_.source_resets;
        reset();
        tex_generation_ = mem.tex_generation;
    }
    sources_reset_ = reset_pending_;
    reset_pending_ = false;
    if (!mem.palram || !mem.tex0) return;

    // The board's priority order, as one depth per polygon (first drawn wins: largest).
    static thread_local vita::PolygonOrder order;
    depth_.assign(polys.size(), 0.0f);
    if (!polys.empty()) {
        const auto &sorted = order.sort(polys);
        const float step = 1.0f / float(polys.size() + 1);
        for (size_t rank = 0; rank < sorted.size(); ++rank) depth_[sorted[rank].index] = 1.0f - float(rank + 1) * step;
    }

    const GpuViewport &vp = viewport_;
    // Clip space from native pixels: X = (2 off_x / W - 1) w + (2 scale / W) (x w), Y = (1 - 2 off_y / H) w -
    // (2 scale / H) (y w).
    const float ax = 2.0f * vp.off_x / vp.width - 1.0f, bx = 2.0f * vp.scale / vp.width;
    const float ay = 1.0f - 2.0f * vp.off_y / vp.height, by = 2.0f * vp.scale / vp.height;
    // Rounded to the nearest (never negative: lround's, without its library call).
    auto display_x = [&](int x) { return int(vp.off_x + float(x) * vp.scale + 0.5f); };
    auto display_y = [&](int y) { return int(vp.off_y + float(y) * vp.scale + 0.5f); };

    // Polygons gathered per batch first (program, source, clip), then written batch by batch. The order of the
    // batches does not change the picture: each polygon has its own depth, and nothing is blended.
    pending_used_ = 0;

    for (size_t pi = 0; pi < polys.size(); ++pi) {
        const rt::GeoPoly &poly = polys[pi];
        if (poly.num_vertices < 3 || poly.num_vertices > 8) { ++stats_.skip_vertices; continue; }
        if (poly.window > windows) { ++stats_.skip_window; continue; }
        // The polygon's viewport, as a scissor (CPU renderer: render_x/y, 384 lines).
        const int l = std::max<int>(poly.viewport[0] + rx, 0);
        const int r = std::min<int>(poly.viewport[2] + rx, rt::Video::W - 1);
        const int t = std::max<int>(384 - poly.viewport[3] + ry, 0);
        const int b = std::min<int>(384 - poly.viewport[1] + ry, rt::Video::H - 1);
        if (l > r || t > b) { ++stats_.skip_clip; continue; }
        const int renderer = (poly.texheader[0] >> 13) & 3; // 0 flat, 1 unsupported, 2-3 textured
        const bool checker = (poly.texheader[0] & 0x8000) != 0;
        GpuProgram program;
        int source = -1;
        float u_scale = 0.0f, v_scale = 0.0f;
        if (renderer & 2) {
            source = source_for(poly, mem);
            if (source < 0) { ++stats_.skip_texture; continue; }
            const GpuSource &s = sources_[size_t(source)];
            program = checker ? GpuProgram::ModelChecker : s.transparent ? GpuProgram::ModelAlpha : GpuProgram::Model;
            u_scale = 1.0f / (8.0f * float(s.source_w)); // Model 2 texel units are x8
            v_scale = 1.0f / (8.0f * float(s.source_h));
        } else if (renderer == 0) {
            program = checker ? GpuProgram::FlatChecker : GpuProgram::Flat;
        } else {
            ++stats_.skip_renderer;
            continue;
        }
        const uint32_t color_index = (poly.texheader[3] >> 6) & 0x3ff;
        const uint32_t key = textured(program)
            ? (poly.texheader[1] & 0xff) | color_index << 8 | uint32_t(poly.luma) << 18
            : kFlatKey | color_index | uint32_t(poly.luma >> 2) << 10;
        const int row = palette_row(key, poly, mem, textured(program));
        if (row < 0) { ++stats_.skip_palette; continue; }
        const float p = (float(row) + 0.5f) / float(kPaletteRows);

        const int x0 = display_x(l), x1 = display_x(r + 1), y0 = display_y(t), y1 = display_y(b + 1);
        const uint64_t batch_key = uint64_t(program) | uint64_t(uint32_t(source + 1) & 0xffffu) << 8 |
                                   uint64_t(l) << 24 | uint64_t(t) << 34 | uint64_t(r) << 44 | uint64_t(b) << 54;
        uint32_t slot = uint32_t((batch_key * 0x9e3779b97f4a7c15ull) >> 50); // 14 bits: kBatchSlots
        while (batch_slot_stamp_[slot] == frame_stamp_ && batch_key_[slot] != batch_key)
            slot = (slot + 1) & (kBatchSlots - 1);
        if (batch_slot_stamp_[slot] != frame_stamp_) {
            batch_key_[slot] = batch_key;
            batch_slot_index_[slot] = uint32_t(pending_used_);
            batch_slot_stamp_[slot] = frame_stamp_;
            if (pending_used_ == pending_.size()) pending_.emplace_back();
            Pending &pb = pending_[pending_used_++];
            pb.batch = GpuBatch{program, source, x0, y0, x1, y1, 0, 0};
            pb.refs.clear();
        }
        const float lod_bias = textured(program) ? float(poly.texlod) / 128.0f : 0.0f;
        pending_[batch_slot_index_[slot]].refs.push_back({pi, u_scale, v_scale, p, lod_bias});
    }

    for (size_t bi = 0; bi < pending_used_; ++bi) {
        const Pending &pb = pending_[bi];
        GpuBatch batch = pb.batch;
        batch.first = uint32_t(vertices_.size());
        for (const Ref &ref : pb.refs) {
            const rt::GeoPoly &poly = polys[ref.poly];
            const int n = poly.num_vertices;
            const float base_x = float(crtc_x + poly.center[0]), base_y = float(384 - poly.center[1] + crtc_y);
            const float d = depth_[ref.poly];
            GpuVertex v[8];
            bool valid = true;
            for (int i = 0; i < n && valid; ++i) {
                const float w = poly.v[i].p[0];
                const float xw = base_x * w + poly.v[i].x, yw = base_y * w - poly.v[i].y; // native pixels times w
                v[i] = {ax * w + bx * xw, ay * w - by * yw, d * w, w,
                        poly.v[i].p[1] * ref.u_scale, poly.v[i].p[2] * ref.v_scale, ref.p, ref.t};
                valid = w > 0.0f && std::isfinite(w) && std::isfinite(v[i].x) && std::isfinite(v[i].y) &&
                        std::isfinite(v[i].u) && std::isfinite(v[i].v);
            }
            if (!valid) { ++stats_.skip_invalid; continue; }
            for (int i = 1; i + 1 < n; ++i) { // the fan from the first vertex, as the CPU renderer draws it
                vertices_.push_back(v[0]);
                vertices_.push_back(v[i]);
                vertices_.push_back(v[i + 1]);
            }
            ++stats_.polys_out;
        }
        batch.count = uint32_t(vertices_.size()) - batch.first;
        if (batch.count) batches_.push_back(batch);
    }
    stats_.vertices = unsigned(vertices_.size());
    stats_.batches = unsigned(batches_.size());
    stats_.palette_rows = palette_rows();
}

} // namespace x360
