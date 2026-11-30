// x360gpucheck: the Xbox 360 GPU renderer's frames (platform/xbox360/gpu/
// model2_frame) against the CPU renderer's, on the real game: runs it headless
// as m2run does and, every N frames, draws that frame's polygons both ways at
// the native 496x384 (the GPU's through the software model model2_reference)
// and reports how many pixels differ. --dump DIR writes the pairs side by side
// (CPU left, GPU right) as .ppm.
//
//   x360gpucheck IMAGES_DIR FRAMES [--every N] [--from F] [--inputs FILE] [--nvram DIR] [--dump DIR] [--composite]
//
// --composite: runs the game in Video's external-3D mode, as the console's GPU renderer does, and dumps the
// whole picture as the console composes it (the back layer, the polygons, the front layer's opaque pixels),
// as DIR/composite<frame>.ppm, to set beside m2run --dump's screen of the same frame.

#include "gpu/model2_frame.h"
#include "gpu/model2_reference.h"
#include "gpu/system24_frame.h"
#include "runtime/game_loop.h"
#include "runtime/raster.h"
#include "../common/input_script.h"
#include "../common/nvram.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: x360gpucheck IMAGES_DIR FRAMES [--every N] [--from F] [--inputs FILE] "
                             "[--nvram DIR] [--dump DIR]\n");
        return 2;
    }
    const std::string dir = argv[1];
    const uint64_t frames = std::strtoull(argv[2], nullptr, 10);
    uint64_t every = 60, from = 0;
    std::string inputs, nvram, dump;
    bool composite = false;
    int skip_draws = 0; // --skip-draws N: the frontend's catch-up, N undrawn frames before each drawn one
    for (int i = 3; i < argc; ++i)
        if (!std::strcmp(argv[i], "--composite")) composite = true;
    for (int i = 3; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--composite")) { --i; continue; }
        if (!std::strcmp(argv[i], "--every")) every = std::max<uint64_t>(1, std::strtoull(argv[i + 1], nullptr, 10));
        else if (!std::strcmp(argv[i], "--from")) from = std::strtoull(argv[i + 1], nullptr, 10);
        else if (!std::strcmp(argv[i], "--inputs")) inputs = argv[i + 1];
        else if (!std::strcmp(argv[i], "--nvram")) nvram = argv[i + 1];
        else if (!std::strcmp(argv[i], "--dump")) dump = argv[i + 1];
        else if (!std::strcmp(argv[i], "--skip-draws")) skip_draws = std::atoi(argv[i + 1]);
    }
    try {
        rt::GameLoop game(dir);
        if (composite) {
            game.board().video().set_external_3d(true);
            // As the console's frontend before the GPU drew the tile layers, so Video's own layers can be
            // compared with System24Frame's; X360_GPU_LAYERS=1: as it is now (no CPU layers: the comparison
            // then only shows that the GPU's layers don't depend on them).
            game.board().video().set_cpu_layers(!std::getenv("X360_GPU_LAYERS"));
        }
        if (!nvram.empty()) tools::load_nvram(game, nvram);
        tools::Script script;
        if (!inputs.empty()) script.load(inputs);
        x360::Model2Frame frame;
        frame.set_viewport({1.0f, 0.0f, 0.0f, float(rt::Video::W), float(rt::Video::H)});
        x360::Model2Reference gpu;
        x360::System24Frame s24_frame;
        x360::System24Texels s24_texels;
        std::vector<uint32_t> s24_back, s24_front;
        unsigned s24_worst = 0;
        struct S24Copy { std::vector<uint32_t> textures[8], palette; };
        S24Copy s24_copies[2];
        unsigned s24_copy = 0;
        rt::Raster cpu;
        std::vector<uint32_t> pixels;
        double worst = 0, sum = 0;
        unsigned checked = 0;
        for (uint64_t f = 0; f < frames; ++f) {
            if (skip_draws && f % uint64_t(skip_draws + 1) != uint64_t(skip_draws) && f + 1 < frames)
                game.board().skip_next_draw(f % uint64_t(skip_draws + 1) + 1 != uint64_t(skip_draws));
            game.run_frame(script.at(game.board().frame()));
            const rt::Video &video = game.board().video();
            if (f < from || (f - from) % every) {
                frame.build(video); // keeps the texture cache as the console's does
                if (std::getenv("X360_SOURCE_LOG") && (frame.stats().source_resets || frame.stats().deferred_sources ||
                                                       frame.stats().skip_texture))
                    std::printf("frame %llu: %u source resets, %u new, %u deferred, %u polygons without texture, %zu "
                                "sources\n",
                                (unsigned long long)f, frame.stats().source_resets, frame.stats().new_sources,
                                frame.stats().deferred_sources, frame.stats().skip_texture, frame.source_count());
                continue;
            }
            if (composite) {
                // The System 24 layers as the GPU draws them (gpu/system24_frame) against the CPU's (Video's
                // background and foreground layers, set_cpu_layers): every pixel the same.
                s24_texels.update(video);
                s24_frame.build(video);
                // As the console holds them: two GPU copies, taking turns, each given only the bands it missed.
                s24_copy ^= 1u;
                {
                    auto &copy = s24_copies[s24_copy];
                    for (unsigned t = 0; t < x360::System24Texels::kTextures; ++t) {
                        if (copy.textures[t].empty()) copy.textures[t].assign(512u * 512u, 0xdeadbeefu);
                        for (unsigned band = 0; band < x360::System24Texels::kBands; ++band)
                            if (s24_texels.band_dirty(s24_copy, t, band))
                                std::copy_n(s24_texels.texels(t) + band * 8u * 512u, 8u * 512u,
                                            copy.textures[t].begin() + band * 8u * 512u);
                    }
                    if (copy.palette.empty() || s24_texels.palette_dirty(s24_copy))
                        copy.palette.assign(s24_texels.palette(), s24_texels.palette() + 8192);
                    s24_texels.taken(s24_copy);
                    const uint32_t *textures[8];
                    for (unsigned t = 0; t < 8; ++t) textures[t] = copy.textures[t].data();
                    x360::compose_system24(s24_frame, textures, copy.palette.data(), s24_back, s24_front);
                }
                {
                    const auto &cb = video.background_layer(), &cf = video.foreground_layer();
                    const size_t cw = cb.size() / rt::Video::H, cfw = cf.size() / rt::Video::H;
                    unsigned back_diff = 0, front_diff = 0;
                    for (int y = 0; y < rt::Video::H; ++y)
                        for (int x = 0; x < rt::Video::W; ++x) {
                            const size_t i = size_t(y) * rt::Video::W + size_t(x);
                            back_diff += (cb[size_t(y) * cw + size_t(x)] & 0xffffffu) != (s24_back[i] & 0xffffffu);
                            const uint32_t a = cf[size_t(y) * cfw + size_t(x)], b = s24_front[i];
                            front_diff += (a != 0) != (b != 0) || (a & 0xffffffu) != (b & 0xffffffu);
                        }
                    s24_worst = std::max(s24_worst, back_diff + front_diff);
                    std::printf("frame %llu: System 24 on the GPU: %zu rects; %u back, %u front pixels differ from the "
                                "CPU's layers\n",
                                (unsigned long long)f, s24_frame.rects().size(), back_diff, front_diff);
                }
                frame.build(video);
                for (int pass = 0; pass < 64 && frame.stats().deferred_sources; ++pass) frame.build(video);
                const auto &back = s24_back, &front = s24_front; // the GPU's layers (checked above)
                const size_t w = rt::Video::W, fw = rt::Video::W;
                pixels.assign(size_t(rt::Video::W) * rt::Video::H, 0);
                for (int y = 0; y < rt::Video::H; ++y)
                    for (int x = 0; x < rt::Video::W; ++x)
                        pixels[size_t(y) * rt::Video::W + size_t(x)] = back[size_t(y) * w + size_t(x)] & 0xffffffu;
                gpu.draw(frame, pixels, rt::Video::W, rt::Video::H);
                for (int y = 0; y < rt::Video::H; ++y)
                    for (int x = 0; x < rt::Video::W; ++x) {
                        const uint32_t c = front[size_t(y) * fw + size_t(x)];
                        if (c) pixels[size_t(y) * rt::Video::W + size_t(x)] = c & 0xffffffu;
                    }
                const std::string path = dump + "/composite" + std::to_string(f) + ".ppm";
                if (FILE *out = std::fopen(path.c_str(), "wb")) {
                    std::fprintf(out, "P6 %d %d 255\n", rt::Video::W, rt::Video::H);
                    for (uint32_t c : pixels) {
                        const unsigned char rgb[3] = {uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c)};
                        std::fwrite(rgb, 1, 3, out);
                    }
                    std::fclose(out);
                }
                ++checked;
                continue;
            }
            const auto &polys = video.gpu_polys();
            cpu.render(polys, video.gpu_windows(), video.gpu_mem(), video.crtc_x(), video.crtc_y(), video.render_x(),
                       video.render_y(), 0, rt::Video::W - 1, 0, rt::Video::H - 1);
            frame.build(video);
            for (int pass = 0; pass < 64 && frame.stats().deferred_sources; ++pass) frame.build(video);
            pixels.assign(size_t(rt::Video::W) * rt::Video::H, 0);
            gpu.draw(frame, pixels, rt::Video::W, rt::Video::H);
            unsigned drawn = 0, over = 0;
            for (int y = 0; y < rt::Video::H; ++y)
                for (int x = 0; x < rt::Video::W; ++x) {
                    const uint32_t a = cpu.pixels()[size_t(y) * size_t(cpu.stride()) + size_t(x)] & 0xffffffu;
                    const uint32_t b = pixels[size_t(y) * rt::Video::W + size_t(x)];
                    if (!a && !gpu.covered()[size_t(y) * rt::Video::W + size_t(x)]) continue;
                    ++drawn;
                    int d = 0;
                    for (int s = 0; s < 24; s += 8) d = std::max(d, std::abs(int((a >> s) & 255) - int((b >> s) & 255)));
                    over += d > 24;
                }
            const double share = drawn ? double(over) / drawn : 0.0;
            worst = std::max(worst, share);
            sum += share;
            ++checked;
            const auto &st = frame.stats();
            std::printf("frame %llu: %u polygons, %u drawn, %u batches, %u palette rows, %zu sources; %.2f%% of %u "
                        "pixels differ\n",
                        (unsigned long long)f, st.polys_in, st.polys_out, st.batches, st.palette_rows,
                        frame.source_count(), share * 100.0, drawn);
            if (!dump.empty()) {
                const std::string path = dump + "/frame" + std::to_string(f) + ".ppm";
                if (FILE *out = std::fopen(path.c_str(), "wb")) {
                    std::fprintf(out, "P6 %d %d 255\n", rt::Video::W * 2, rt::Video::H);
                    for (int y = 0; y < rt::Video::H; ++y)
                        for (int half = 0; half < 2; ++half)
                            for (int x = 0; x < rt::Video::W; ++x) {
                                const uint32_t c = half ? pixels[size_t(y) * rt::Video::W + size_t(x)]
                                                        : cpu.pixels()[size_t(y) * size_t(cpu.stride()) + size_t(x)];
                                const unsigned char rgb[3] = {uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c)};
                                std::fwrite(rgb, 1, 3, out);
                            }
                    std::fclose(out);
                }
            }
        }
        if (composite) std::printf("x360gpucheck: System 24 on the GPU, most pixels differing in a frame: %u\n", s24_worst);
        std::printf("x360gpucheck: last screen hash %016llx\n", (unsigned long long)game.board().video().screen_hash());
        std::printf("x360gpucheck: %u frames checked, pixels differing by more than 24: mean %.2f%%, worst %.2f%%\n",
                    checked, checked ? sum / checked * 100.0 : 0.0, worst * 100.0);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "x360gpucheck: %s\n", e.what());
        return 1;
    }
    return 0;
}
