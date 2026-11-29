#include "gpu/model2_reference.h"

#include <algorithm>
#include <cmath>

namespace x360 {
namespace {

// The coordinate of a texel for repeat or mirrored repeat, as samplers wrap.
int wrap(int i, int n, bool mirror) {
    if (!mirror) {
        i %= n;
        return i < 0 ? i + n : i;
    }
    const int period = 2 * n;
    int m = i % period;
    if (m < 0) m += period;
    return m < n ? m : period - 1 - m;
}

struct Sample { float r, a; };

// Bilinear in one level: texture coordinate u (1 = the width) at texel u * width - 0.5, and the same for v.
Sample bilinear(const GpuSource &s, uint32_t level, float u, float v) {
    const int width = int(s.level_width(level)), height = int(s.level_height(level));
    const uint8_t *texels = &s.texels[s.level_offset(level)];
    const float x = u * float(width) - 0.5f, y = v * float(height) - 0.5f;
    const float fx = std::floor(x), fy = std::floor(y);
    const int x0 = int(fx), y0 = int(fy);
    const float ax = x - fx, ay = y - fy;
    Sample out{0, 0};
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            const int tx = wrap(x0 + i, width, s.mirror_u), ty = wrap(y0 + j, height, s.mirror_v);
            const uint8_t *t = &texels[(size_t(ty) * size_t(width) + size_t(tx)) * 2];
            const float weight = (i ? ax : 1.0f - ax) * (j ? ay : 1.0f - ay);
            out.r += weight * float(t[0]) / 255.0f;
            out.a += weight * float(t[1]) / 255.0f;
        }
    return out;
}

// The sampler's linear mip filter at an explicit level of detail (shaders: textureLod), clamped to the levels.
Sample trilinear(const GpuSource &s, float lod, float u, float v) {
    lod = std::clamp(lod, 0.0f, float(s.levels - 1));
    const uint32_t level = uint32_t(lod);
    const float f = lod - float(level);
    Sample a = bilinear(s, level, u, v);
    if (f > 0.0f && level + 1 < s.levels) {
        const Sample b = bilinear(s, level + 1, u, v);
        a.r += (b.r - a.r) * f;
        a.a += (b.a - a.a) * f;
    }
    return a;
}

struct Screen { float x, y, z, iw, u, v, p, t; }; // window coordinates, z / w, 1 / w, attributes / w

float edge(const Screen &a, const Screen &b, float x, float y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); }

// Direct3D's top-left rule, for a clockwise triangle in window coordinates (y down): an edge owns the pixels
// on it if it is a top edge (horizontal, the others below it) or a left edge (going up).
bool owns(const Screen &a, const Screen &b) {
    const float dy = b.y - a.y, dx = b.x - a.x;
    return (dy == 0.0f && dx > 0.0f) || dy < 0.0f;
}

} // namespace

void Model2Reference::draw(const Model2Frame &frame, std::vector<uint32_t> &pixels, int width, int height) {
    depth_.assign(size_t(width) * size_t(height), 0.0f);
    covered_.assign(size_t(width) * size_t(height), 0);
    pixels.resize(size_t(width) * size_t(height));
    const auto &verts = frame.vertices();
    const auto &palette = frame.palette();
    const GpuViewport &vp = frame.viewport();
    for (const GpuBatch &batch : frame.batches()) {
        const GpuSource *source = batch.source >= 0 ? &frame.source(batch.source) : nullptr;
        const int sx0 = std::max(batch.clip_x0, 0), sy0 = std::max(batch.clip_y0, 0);
        const int sx1 = std::min(batch.clip_x1, width), sy1 = std::min(batch.clip_y1, height);
        for (uint32_t t = batch.first; t + 2 < batch.first + batch.count; t += 3) {
            Screen s[3];
            bool behind = false;
            for (int k = 0; k < 3; ++k) {
                const GpuVertex &g = verts[t + uint32_t(k)];
                if (!(g.w > 0.0f)) behind = true;
                const float iw = 1.0f / g.w;
                s[k] = {(g.x * iw + 1.0f) * 0.5f * float(width), (1.0f - g.y * iw) * 0.5f * float(height), g.z * iw,
                        iw, g.u * iw, g.v * iw, g.p * iw, g.t * iw};
            }
            if (behind) continue; // the frame drops polygons with w <= 0: none here
            float area = edge(s[0], s[1], s[2].x, s[2].y);
            if (area == 0.0f) continue;
            if (area < 0.0f) { std::swap(s[1], s[2]); area = -area; } // no culling: both windings drawn
            const int x0 = std::max(sx0, int(std::floor(std::min({s[0].x, s[1].x, s[2].x}))));
            const int x1 = std::min(sx1 - 1, int(std::ceil(std::max({s[0].x, s[1].x, s[2].x}))));
            const int y0 = std::max(sy0, int(std::floor(std::min({s[0].y, s[1].y, s[2].y}))));
            const int y1 = std::min(sy1 - 1, int(std::ceil(std::max({s[0].y, s[1].y, s[2].y}))));
            const bool own0 = owns(s[1], s[2]), own1 = owns(s[2], s[0]), own2 = owns(s[0], s[1]);
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const float px = float(x) + 0.5f, py = float(y) + 0.5f;
                    const float e0 = edge(s[1], s[2], px, py), e1 = edge(s[2], s[0], px, py), e2 = edge(s[0], s[1], px, py);
                    if (e0 < 0 || e1 < 0 || e2 < 0) continue;
                    if ((e0 == 0 && !own0) || (e1 == 0 && !own1) || (e2 == 0 && !own2)) continue;
                    const float b0 = e0 / area, b1 = e1 / area, b2 = e2 / area;
                    const float z = b0 * s[0].z + b1 * s[1].z + b2 * s[2].z;
                    const size_t at = size_t(y) * size_t(width) + size_t(x);
                    if (!(z >= depth_[at])) continue;
                    const float iw = b0 * s[0].iw + b1 * s[1].iw + b2 * s[2].iw;
                    const float u = (b0 * s[0].u + b1 * s[1].u + b2 * s[2].u) / iw;
                    const float v = (b0 * s[0].v + b1 * s[1].v + b2 * s[2].v) / iw;
                    const float p = (b0 * s[0].p + b1 * s[1].p + b2 * s[2].p) / iw;
                    const float lod_bias = (b0 * s[0].t + b1 * s[1].t + b2 * s[2].t) / iw;
                    // The checker: in native pixels (shaders/model2_checker.frag).
                    if (batch.program == GpuProgram::FlatChecker || batch.program == GpuProgram::ModelChecker) {
                        const float nx = std::floor((px - vp.off_x) / vp.scale), ny = std::floor((py - vp.off_y) / vp.scale);
                        const float sum = nx + ny;
                        if (sum - 2.0f * std::floor(sum * 0.5f) < 0.5f) continue;
                    }
                    int row = int(std::floor(p * float(Model2Frame::kPaletteRows)));
                    row = std::clamp(row, 0, int(frame.palette_rows()) - 1);
                    int k = 0;
                    if (textured(batch.program)) {
                        // The level: twice log2 of the pixel's z (1 / the interpolated 1 / w; Raster's fast_log2 is in
                        // 256ths, its levels 128ths) less the polygon's bias.
                        const Sample t = trilinear(*source, 2.0f * std::log2(1.0f / iw) - lod_bias, u, v);
                        if ((batch.program == GpuProgram::ModelAlpha || batch.program == GpuProgram::ModelChecker) &&
                            t.a < 0.5f)
                            continue;
                        k = std::clamp(int(std::floor(t.r * 127.5f + 0.01f)), 0, int(Model2Frame::kPaletteWidth) - 1);
                    }
                    pixels[at] = palette[size_t(row) * Model2Frame::kPaletteWidth + size_t(k)] & 0xffffffu;
                    depth_[at] = z;
                    covered_[at] = 1;
                }
        }
    }
}

} // namespace x360
