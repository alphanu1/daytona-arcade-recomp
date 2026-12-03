#include "gpu/system24_frame.h"

#include "system24_upload.h" // platform/vita: the index texels, written as the Vita writes them

#include <algorithm>

namespace x360 {

// The rectangles: GpuGlRenderer::s24_prepare's layer, window and split logic (platform/vita/gpu_gl.cpp).
void System24Frame::build(const rt::Video &video) {
    rects_.clear();
    runs_.clear();
    backdrop_ = video.system24_pen(0);
    auto add_run = [&](int layer, const std::vector<S24Rect> &list) {
        if (list.empty()) return;
        runs_.push_back({layer, uint32_t(rects_.size()), uint32_t(list.size())});
        rects_.insert(rects_.end(), list.begin(), list.end());
    };
    constexpr int W = rt::Video::W, H = rt::Video::H;
    for (int layer = 3; layer >= 0; --layer) {
        const uint16_t hreg = video.system24_word(0x5000u + unsigned(layer));
        const uint16_t vreg = video.system24_word(0x5004u + unsigned(layer));
        if (vreg & 0x8000) continue; // layer disabled
        const uint16_t ctrl = video.system24_word(0x5004u + unsigned(layer & 2));
        const int split_mode = (ctrl >> 13) & 3;
        const bool line_scroll = (hreg & 0x8000) != 0;
        const uint32_t line_base = 0x4000u + 0x200u * unsigned(layer);

        if (split_mode) {
            // The even layer draws itself and the following odd layer; the odd one is skipped.
            if (layer & 1) continue;
            split_[0].clear();
            split_[1].clear();
            const int source_y = vreg & 511;
            auto add = [&](int source_layer, int x0, int x1, int y0, int y1, int scroll) {
                x0 = std::clamp(x0, 0, W);
                x1 = std::clamp(x1, 0, W);
                y0 = std::clamp(y0, 0, H);
                y1 = std::clamp(y1, 0, H);
                if (x0 < x1 && y0 < y1) split_[size_t(source_layer - layer)].push_back({x0, x1, y0, y1, scroll, source_y + y0});
            };
            if (split_mode == 1) { // horizontal split line
                const int neg_v = (-int(vreg)) & 0x3ff;
                const int cut = neg_v & 511;
                int first_layer = layer;
                if (!(neg_v & 0x200)) first_layer ^= 1;
                if (line_scroll) {
                    for (int y = 0; y < H;) {
                        const int scroll = (-int(video.system24_word(line_base + unsigned(y)))) & 511;
                        const int source_layer = y >= cut ? first_layer ^ 1 : first_layer;
                        int y1 = y + 1;
                        while (y1 < H && ((-int(video.system24_word(line_base + unsigned(y1)))) & 511) == scroll &&
                               (y1 >= cut ? first_layer ^ 1 : first_layer) == source_layer)
                            ++y1;
                        add(source_layer, 0, W, y, y1, scroll);
                        y = y1;
                    }
                } else {
                    const int scroll = (-int(hreg)) & 511;
                    add(first_layer, 0, W, 0, cut, scroll);
                    add(first_layer ^ 1, 0, W, cut, H, scroll);
                }
            } else { // vertical split column
                if (line_scroll) {
                    for (int y = 0; y < H; ++y) {
                        const int raw = video.system24_word(line_base + unsigned(y));
                        const int cut = raw & 511;
                        const int first_layer = (raw & 0x200) ? layer : layer ^ 1;
                        const int scroll = (-cut) & 511;
                        add(first_layer, 0, cut, y, y + 1, scroll);
                        add(first_layer ^ 1, cut, W, y, y + 1, scroll);
                    }
                } else {
                    const int cut = hreg & 511;
                    const int first_layer = (hreg & 0x200) ? layer : layer ^ 1;
                    const int scroll = (-cut) & 511;
                    add(first_layer, 0, cut, 0, H, scroll);
                    add(first_layer ^ 1, cut, W, 0, H, scroll);
                }
            }
            add_run(layer, split_[0]);
            add_run(layer + 1, split_[1]);
            continue;
        }

        // Normal mode: each line has a 4x16-bit mask of visible 8-pixel blocks ("windows"). Lines with the
        // same scroll and mask are merged into one rectangle per visible run.
        const bool win = (layer & 1) != 0;
        const uint32_t mask_base = layer >= 2 ? 0x6800u : 0x6000u;
        auto line_scroll_of = [&](int y) {
            return line_scroll ? ((-int(video.system24_word(line_base + unsigned(y)))) & 511) : ((-int(hreg)) & 511);
        };
        const uint32_t run_first = uint32_t(rects_.size());
        for (int y = 0; y < H;) {
            const int h = line_scroll_of(y);
            std::array<uint16_t, 4> masks{};
            for (int w = 0; w < 4; ++w) masks[size_t(w)] = video.system24_word(mask_base + unsigned(y * 4 + w));
            int y1 = y + 1;
            for (; y1 < H && line_scroll_of(y1) == h; ++y1) {
                bool same = true;
                for (int w = 0; same && w < 4; ++w) same = video.system24_word(mask_base + unsigned(y1 * 4 + w)) == masks[size_t(w)];
                if (!same) break;
            }
            auto visible = [&](int block) { return ((masks[size_t(block / 16)] & (0x8000u >> (block & 15))) != 0) == win; };
            for (int block = 0; block * 8 < W;) {
                while (block * 8 < W && !visible(block)) ++block;
                const int first = block;
                while (block * 8 < W && visible(block)) ++block;
                if (first < block) rects_.push_back({first * 8, std::min(block * 8, W), y, y1, h, (vreg & 511) + y});
            }
            y = y1;
        }
        if (rects_.size() > run_first) runs_.push_back({layer, run_first, uint32_t(rects_.size()) - run_first});
    }
}

uint32_t System24Texels::index_texel(uint16_t pen, bool visible) { return vita::system24_index_texel(pen, visible); }

System24Texels::System24Texels() {
    for (auto &t : texels_) t.assign(size_t(kSize) * kSize, 0u);
    palette_.assign(size_t(kPaletteWidth) * kPaletteHeight, 0u);
    set_copies(2);
}

void System24Texels::mark_all() {
    for (Dirty &d : dirty_) {
        for (auto &t : d.bands) t.fill(true);
        d.palette = true;
    }
}

unsigned System24Texels::update(const rt::Video &video) {
    unsigned tiles = 0;
    if (generation_ != video.system24_texture_generation()) {
        const bool full = generation_ == UINT64_MAX;
        for (int layer = 0; layer < 4; ++layer) {
            // The bands (rows of 64 tiles) this layer rewrites, as upload_system24_layer_indices chooses them.
            for (unsigned band = 0; band < kBands; ++band) {
                bool changed = full;
                for (unsigned tx = 0; tx < 64 && !changed; ++tx)
                    changed = video.system24_tile_generation(layer, band * 64u + tx) > generation_;
                if (!changed) continue;
                for (Dirty &d : dirty_) d.bands[size_t(layer)][band] = d.bands[size_t(layer + 4)][band] = true;
            }
            tiles += vita::upload_system24_layer_indices(video, layer, generation_, texels_[size_t(layer)].data(),
                                                         kSize * 4u, texels_[size_t(layer + 4)].data(), kSize * 4u);
        }
        generation_ = video.system24_texture_generation();
    }
    if (palette_generation_ != video.system24_palette_generation()) {
        for (unsigned pen = 0; pen < kPaletteWidth * kPaletteHeight; ++pen)
            palette_[pen] = tone_.apply(0xff000000u | (video.system24_pen(pen) & 0xffffffu)); // 0xAARRGGBB
        palette_generation_ = video.system24_palette_generation();
        for (Dirty &d : dirty_) d.palette = true;
    }
    return tiles;
}

void compose_system24(const System24Frame &frame, const System24Texels &texels, std::vector<uint32_t> &back,
                      std::vector<uint32_t> &front) {
    const uint32_t *textures[8];
    for (unsigned t = 0; t < 8; ++t) textures[t] = texels.texels(t);
    compose_system24(frame, textures, texels.palette(), back, front);
}

void compose_system24(const System24Frame &frame, const uint32_t *const textures[8], const uint32_t *palette,
                      std::vector<uint32_t> &back, std::vector<uint32_t> &front) {
    constexpr int W = rt::Video::W, H = rt::Video::H;
    back.assign(size_t(W) * H, palette[0]); // pen 0, as the backdrop's quad draws it
    front.assign(size_t(W) * H, 0u);
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<uint32_t> &out = pass ? front : back;
        for (const S24Run &run : frame.runs()) {
            const uint32_t *t = textures[run.layer + (pass ? 4 : 0)];
            for (uint32_t i = run.first; i < run.first + run.count; ++i) {
                const S24Rect &r = frame.rects()[i];
                for (int y = r.y0; y < r.y1; ++y) {
                    const unsigned ty = unsigned(r.v + (y - r.y0)) & 511u;
                    for (int x = r.x0; x < r.x1; ++x) {
                        const uint32_t texel = t[size_t(ty) * 512u + (unsigned(x + r.h) & 511u)];
                        if (!(texel >> 24)) continue; // nothing drawn here
                        const unsigned pen = ((texel >> 8) & 0xffu) / 4u * 128u + (texel & 0xffu) / 2u;
                        out[size_t(y) * W + size_t(x)] = palette[pen];
                    }
                }
            }
        }
    }
}

} // namespace x360
