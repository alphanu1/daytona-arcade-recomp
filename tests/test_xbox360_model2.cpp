// The Xbox 360 GPU renderer's frame (platform/xbox360/gpu/model2_frame) against
// the exact CPU renderer (rt::Raster), on random polygons and memory: the
// frame drawn by the software GPU model (model2_reference) at the native
// 496x384 must match the CPU's pixels away from polygon edges. Edges differ
// by design (the GPU's fill rule and filtering are its own), so the test
// counts the pixels that differ by more than a small colour step and allows a
// few percent of them; a wrong texture, palette, depth order or projection
// changes far more. Also checks the frame's bookkeeping: batches cover every
// vertex once, palettes and sources are made once, and texture RAM writes
// drop the sources.
#include "gpu/model2_frame.h"
#include "gpu/model2_reference.h"
#include "runtime/raster.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

namespace {

std::mt19937 rng(0x360d47a);
uint32_t random32() { return rng(); }
int pick(int max) { return int(random32() % unsigned(max)); }
int failures = 0;
void check(bool ok, const char *what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}

// Board memory as the game keeps it: texture RAM in little-endian words whatever the host.
struct Memory {
    std::vector<uint8_t> pal, xlat, luma;
    std::vector<uint32_t> tex0, tex1;
    uint64_t generation = 1;
    Memory() : pal(0x4000), xlat(0xc000), luma(0x20000), tex0(0x80000), tex1(0x80000) {
        // Random colours, but smooth tables, as the game's: a colour's channel rises with luma (colorxlat), and
        // the luma ramp rises with the luminance step (lumaram). A step or two of luma then moves a colour a
        // little, as on the board, not to an unrelated one.
        for (auto &b : pal) b = uint8_t(random32());
        for (unsigned i = 0; i < 0x6000; ++i) { // three channels x 32 levels x 256 lumas, u16 entries
            const unsigned level = (i >> 8) & 31, l = i & 255;
            const unsigned v = std::min(255u, 64 + (level * 6 + 7) * std::min(l, 63u) / 63 * 191 / 193);
            xlat[i * 2] = uint8_t(v);
            xlat[i * 2 + 1] = 0;
        }
        for (unsigned i = 0; i < 0x8000; ++i) { // ramps of 128 steps: lumaram byte lane 0 of each dword
            const unsigned base = random32() & 63;
            luma[i * 4] = uint8_t(std::min(255u, base + (i & 127) * 2));
        }
        // Smooth texture regions (as the game's art), so bilinear filtering of the index is meaningful: blocks
        // of one index with random seams.
        for (auto *sheet : {&tex0, &tex1})
            for (size_t i = 0; i < sheet->size(); ++i) {
                const uint32_t n = uint32_t(random32() & 15u) * 0x11111111u;
                (*sheet)[i] = (i % 7) ? (*sheet)[i - 1] : n;
            }
    }
    rt::VideoMem view() const { return {pal.data(), xlat.data(), luma.data(), tex0.data(), tex1.data(), generation}; }
};

// A random convex polygon in the game's form: x, y relative to the centre times z, p[0] = z, u, v in texel
// units x8 (rt::Raster: screen x = centre + x / z).
rt::GeoPoly polygon(int windows) {
    rt::GeoPoly p{};
    const int vertices = 3 + pick(4);
    const int renderer = pick(3) == 0 ? 0 : 2 + pick(2);
    p.num_vertices = uint8_t(vertices);
    p.window = uint8_t(pick(windows + 1));
    p.z = uint16_t(pick(64));
    p.luma = uint8_t(random32());
    p.viewport[0] = 0; p.viewport[1] = 0; p.viewport[2] = 495; p.viewport[3] = 384;
    if (pick(4) == 0) { // a smaller viewport, as the mirror and the course map use
        p.viewport[0] = int16_t(pick(200)); p.viewport[2] = int16_t(p.viewport[0] + 100 + pick(190));
        p.viewport[1] = int16_t(pick(150)); p.viewport[3] = int16_t(p.viewport[1] + 100 + pick(130));
    }
    p.texlod = pick(1024) - 128; // levels 0 to 6 or so: z from 1 to 10, the level 2 log2(z) - texlod / 128
    p.texheader[0] = uint16_t(pick(4) | (pick(4) << 3) | 0xc0 | (pick(4) << 8) | (renderer << 13) | (pick(8) == 0 ? 0x8000 : 0));
    p.texheader[1] = uint16_t(random32());
    p.texheader[2] = uint16_t(random32());
    p.texheader[3] = uint16_t(random32());
    const float cx = float(pick(560) - 32), cy = float(pick(440) - 28), rx = float(pick(150) + 20), ry = float(pick(130) + 20);
    // A plane seen in perspective: 1 / z, u / z and v / z linear across the screen, as projected geometry is.
    const float ooz0 = 1.0f / (float(pick(100) + 10) / 10.0f), oozx = float(pick(41) - 20) / 40000.0f,
                oozy = float(pick(41) - 20) / 40000.0f;
    const float u0 = float(pick(4000)), v0 = float(pick(4000)), us = float(pick(5) + 1) * 0.5f, vs = float(pick(5) + 1) * 0.5f;
    for (int i = 0; i < vertices; ++i) {
        const double angle = 6.2831853071795864769 * double(i) / double(vertices);
        const float x = cx + rx * float(std::cos(angle)), y = cy + ry * float(std::sin(angle));
        const float ooz = std::max(0.02f, ooz0 + oozx * (x - cx) + oozy * (y - cy));
        const float z = 1.0f / ooz;
        p.v[i].x = (x - 248.0f) * z; // relative to the centre (248, 192): Model2Frame and Raster add it back
        p.v[i].y = (192.0f - y) * z;
        p.v[i].p[0] = z;
        // u / z linear on the screen (the texture's own slope us, vs at the centre's depth): texel units x8.
        p.v[i].p[1] = (u0 + us * (x - cx)) * ooz0 * z * 8.0f;
        p.v[i].p[2] = (v0 + vs * (y - cy)) * ooz0 * z * 8.0f;
    }
    p.center[0] = 248; p.center[1] = 192;
    return p;
}

struct Diff { double over = 0, drawn = 0; };

// CPU pixels against the model's, inside the 496x384 screen, over the pixels either drew.
Diff compare(const rt::Raster &cpu, const std::vector<uint32_t> &gpu, const std::vector<uint8_t> &covered, int step) {
    Diff d;
    for (int y = 0; y < rt::Video::H; ++y)
        for (int x = 0; x < rt::Video::W; ++x) {
            const uint32_t a = cpu.pixels()[size_t(y) * size_t(cpu.stride()) + size_t(x)] & 0xffffffu;
            const uint32_t b = gpu[size_t(y) * rt::Video::W + size_t(x)];
            if (!a && !covered[size_t(y) * rt::Video::W + size_t(x)]) continue;
            d.drawn += 1;
            int worst = 0;
            for (int s = 0; s < 24; s += 8) worst = std::max(worst, std::abs(int((a >> s) & 255) - int((b >> s) & 255)));
            if (worst > step) d.over += 1;
        }
    return d;
}

x360::GpuViewport native() { return {1.0f, 0.0f, 0.0f, float(rt::Video::W), float(rt::Video::H)}; }

void build_all(x360::Model2Frame &frame, const std::vector<rt::GeoPoly> &polys, int windows, const rt::VideoMem &mem) {
    for (int pass = 0; pass < 64; ++pass) { // a cold cache spreads its sources over frames
        frame.build(polys, windows, mem, 0, 0, 0, 0);
        if (!frame.stats().deferred_sources) return;
    }
}

void bookkeeping() {
    Memory mem;
    std::vector<rt::GeoPoly> polys;
    for (int i = 0; i < 300; ++i) polys.push_back(polygon(1));
    x360::Model2Frame frame;
    frame.set_viewport(native());
    frame.build(polys, 1, mem.view(), 0, 0, 0, 0);
    check(frame.sources_reset(), "the first frame resets the backend's textures");
    build_all(frame, polys, 1, mem.view());
    const x360::GpuFrameStats s = frame.stats(); // a copy: the builds below change it
    uint32_t covered = 0, last = 0;
    bool ordered = true;
    for (const auto &b : frame.batches()) {
        ordered &= b.first == last && b.count % 3 == 0 && b.count > 0;
        last = b.first + b.count;
        covered += b.count;
    }
    check(ordered && covered == frame.vertices().size(), "batches cover the vertices in order, whole triangles");
    check(s.polys_out + s.skip_window + s.skip_texture + s.skip_palette + s.skip_clip + s.skip_invalid +
              s.skip_renderer + s.skip_vertices == s.polys_in,
          "every polygon drawn or counted as skipped");
    check(frame.palette_rows() > 0 && frame.palette().size() == size_t(frame.palette_rows()) * 128, "palette rows");
    const size_t sources = frame.source_count();
    frame.build(polys, 1, mem.view(), 0, 0, 0, 0);
    check(!frame.sources_reset() && frame.stats().new_sources == 0, "sources are kept while texture RAM is unchanged");
    (void)sources;
    Memory written = mem;
    written.generation = mem.generation + 1;
    frame.build(polys, 1, written.view(), 0, 0, 0, 0);
    check(frame.sources_reset() && frame.stats().source_resets == 1, "a texture RAM write drops the sources");
    std::printf("bookkeeping: %u polygons, %u drawn, %u batches, %u palette rows, %u sources\n", s.polys_in, s.polys_out,
                s.batches, s.palette_rows, unsigned(sources));
}

void pictures() {
    double worst = 0, sum = 0;
    const int cases = 24;
    for (int c = 0; c < cases; ++c) {
        Memory mem;
        const int windows = pick(3);
        std::vector<rt::GeoPoly> polys;
        const int count = 20 + pick(120);
        for (int i = 0; i < count; ++i) polys.push_back(polygon(windows));
        rt::Raster cpu;
        cpu.render(polys, windows, mem.view(), 0, 0, 0, 0, 0, rt::Video::W - 1, 0, rt::Video::H - 1);
        x360::Model2Frame frame;
        frame.set_viewport(native());
        build_all(frame, polys, windows, mem.view());
        check(frame.stats().skip_texture == 0 && frame.stats().skip_palette == 0, "every polygon has its texture and palette");
        x360::Model2Reference gpu;
        std::vector<uint32_t> pixels(size_t(rt::Video::W) * rt::Video::H, 0);
        gpu.draw(frame, pixels, rt::Video::W, rt::Video::H);
        const Diff d = compare(cpu, pixels, gpu.covered(), 24);
        const double share = d.drawn ? d.over / d.drawn : 0.0;
        worst = std::max(worst, share);
        sum += share;
        if (share > 0.06) {
            std::fprintf(stderr, "FAIL: case %d: %.2f%% of %.0f pixels differ\n", c, share * 100.0, d.drawn);
            ++failures;
        }
    }
    std::printf("pictures: %d cases, pixels differing by more than 24: mean %.2f%%, worst %.2f%%\n", cases,
                sum / cases * 100.0, worst * 100.0);
}

} // namespace

int main() {
    bookkeeping();
    pictures();
    if (failures) return 1;
    std::printf("test_xbox360_model2: ok\n");
    return 0;
}
