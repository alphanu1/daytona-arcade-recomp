// The CPU rasterizer's frame drawn on several threads: the screen's rows
// shared out in interleaved strips (Raster::render_band), each share drawn by
// its own Raster on its own thread, the caller's thread drawing the first.
// Each row is drawn exactly as render() draws it, so the frame is render()'s,
// pixel for pixel (tests/test_raster_pool.cpp; m2run --raster-threads). For consoles whose
// cores are slow one at a time (the Xbox 360: platform/xbox360).
#pragma once
#include "runtime/raster.h"

#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace rt {

class RasterPool {
public:
    // bands: 2 or more (the caller's thread draws one, a worker each of the
    // others). on_thread_start runs first on each worker thread, with its index
    // from 1: where a console places it on a hardware thread.
    explicit RasterPool(int bands, std::function<void(int)> on_thread_start = {});
    ~RasterPool();
    RasterPool(const RasterPool &) = delete;
    RasterPool &operator=(const RasterPool &) = delete;

    int bands() const { return int(workers_.size()) + 1; }
    // As Raster::render into `main`: main draws the first band, the workers the
    // rest, and their rows are copied into main's layer.
    void render(Raster &main, const std::vector<GeoPoly> &polys, int windows, const VideoMem &mem, int crtc_x,
                int crtc_y, int render_x, int render_y, int clip_minx, int clip_maxx, int clip_miny, int clip_maxy);

private:
    struct Frame {
        const std::vector<GeoPoly> *polys = nullptr;
        int windows = 0;
        const VideoMem *mem = nullptr;
        int crtc_x = 0, crtc_y = 0, render_x = 0, render_y = 0;
        int clip_minx = 0, clip_maxx = 0, clip_miny = 0, clip_maxy = 0;
    };
    struct Worker {
        Raster raster;
        std::thread thread;
    };
    void run(int index);

    std::vector<std::unique_ptr<Worker>> workers_;
    std::function<void(int)> on_thread_start_;
    std::mutex mutex_;
    std::condition_variable start_, done_;
    Frame frame_;
    uint64_t generation_ = 0;
    int pending_ = 0;
    bool stopping_ = false;
    std::exception_ptr error_;
};

} // namespace rt
