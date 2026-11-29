// RasterPool draws the 3D layer render() draws, pixel for pixel, for every
// band count: random textured, flat and translucent polygons over random
// texture, palette, translation and luma RAM, no ROM set. Also run as
// big-endian PowerPC under qemu (.github/workflows/xbox360.yml).
#include "runtime/raster.h"
#include "runtime/raster_pool.h"

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
struct Rng {
    uint64_t s;
    uint32_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return uint32_t(s >> 16);
    }
    uint32_t below(uint32_t n) { return next() % n; }
    float in(float lo, float hi) { return lo + (hi - lo) * float(below(1u << 20)) / float(1u << 20); }
};

std::vector<rt::GeoPoly> polygons(Rng &r, int count) {
    std::vector<rt::GeoPoly> polys;
    for (int n = 0; n < count; ++n) {
        rt::GeoPoly p;
        p.z = uint16_t(r.next());
        p.window = uint8_t(r.below(2));
        p.texheader[0] = uint16_t((r.next() & 0x1fff) | ((r.below(4) == 0 ? 0u : 2u + r.below(2)) << 13) |
                                  ((r.next() & 1) << 15));
        for (int i = 1; i < 4; ++i) p.texheader[i] = uint16_t(r.next());
        p.luma = uint8_t(r.next());
        p.texlod = int32_t(r.below(64));
        p.viewport[0] = 0, p.viewport[1] = 0, p.viewport[2] = 495, p.viewport[3] = 383;
        p.center[0] = 248, p.center[1] = 192;
        p.num_vertices = uint8_t(3 + r.below(6));
        const float z = r.in(1.0f, 200.0f), cx = r.in(-200.0f, 200.0f), cy = r.in(-160.0f, 160.0f);
        for (int i = 0; i < p.num_vertices; ++i) {
            const float a = 6.2831853f * float(i) / float(p.num_vertices), radius = r.in(10.0f, 220.0f);
            p.v[i].x = (cx + radius * (a < 3.1415926f ? 1.0f - a / 1.5707963f : a / 1.5707963f - 3.0f)) * z;
            p.v[i].y = (cy + radius * (a < 3.1415926f ? 1.0f : -1.0f) * 0.5f) * z;
            p.v[i].p[0] = z;
            p.v[i].p[1] = r.in(-4096.0f, 4096.0f);
            p.v[i].p[2] = r.in(-4096.0f, 4096.0f);
        }
        polys.push_back(p);
    }
    return polys;
}
} // namespace

int main() {
    Rng r{0x5eed5eed12345678ull};
    std::vector<uint8_t> palette(0x4000), xlat(0xc000), luma(0x20000);
    std::vector<uint32_t> tex0(0x80000), tex1(0x80000);
    for (auto &b : palette) b = uint8_t(r.next());
    for (auto &b : xlat) b = uint8_t(r.next());
    for (auto &b : luma) b = uint8_t(r.next());
    for (auto &w : tex0) w = r.next();
    for (auto &w : tex1) w = r.next();
    rt::VideoMem mem;
    mem.palram = palette.data(), mem.colorxlat = xlat.data(), mem.lumaram = luma.data();
    mem.tex0 = tex0.data(), mem.tex1 = tex1.data();

    int failures = 0;
    for (int frame = 0; frame < 4; ++frame) {
        const auto polys = polygons(r, 400);
        // A clip short of the layer's edges, as the game sets, on the last frame.
        const int miny = frame == 3 ? 17 : 0, maxy = frame == 3 ? 350 : 383;
        rt::Raster reference;
        reference.render(polys, 1, mem, 0, 0, 0, 495, miny, maxy);
        const uint64_t want = reference.hash(0, 511, 0, 511);
        size_t lit = 0;
        for (int y = 0; y < 384; ++y)
            for (int x = 0; x < 496; ++x) lit += reference.pixels()[size_t(y) * 512 + size_t(x)] != 0;
        if (lit < 496 * 384 / 10) {
            std::fprintf(stderr, "raster_pool: frame %d drew only %zu pixels\n", frame, lit);
            ++failures;
        }
        for (int bands : {2, 3, 5, 6}) {
            rt::RasterPool pool(bands);
            rt::Raster banded;
            // Twice: the second frame starts from the first's layer, as frames do.
            for (int pass = 0; pass < 2; ++pass) {
                pool.render(banded, polys, 1, mem, 0, 0, 0, 0, 0, 495, miny, maxy);
                if (banded.hash(0, 511, 0, 511) != want) {
                    std::fprintf(stderr, "raster_pool: frame %d, %d bands, pass %d differs from render()\n", frame,
                                 bands, pass);
                    ++failures;
                }
            }
        }
    }
    if (failures) std::fprintf(stderr, "raster_pool: %d failures\n", failures);
    else std::printf("raster_pool: every band count draws render()'s layer\n");
    return failures ? 1 : 0;
}
