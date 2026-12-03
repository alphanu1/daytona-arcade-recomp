#include "runtime/raster_pool.h"

#include <algorithm>

namespace rt {

RasterPool::RasterPool(int bands, std::function<void(int)> on_thread_start)
    : on_thread_start_(std::move(on_thread_start)) {
    bands = std::clamp(bands, 2, 16);
    for (int i = 1; i < bands; ++i) workers_.push_back(std::make_unique<Worker>());
    // Started once every worker exists: run() reads workers_.
    for (int i = 1; i < bands; ++i) workers_[size_t(i - 1)]->thread = std::thread([this, i] { run(i); });
}

RasterPool::~RasterPool() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    start_.notify_all();
    for (auto &worker : workers_)
        if (worker->thread.joinable()) worker->thread.join();
}

void RasterPool::render(Raster &main, const std::vector<GeoPoly> &polys, int windows, const VideoMem &mem,
                        int crtc_x, int crtc_y, int render_x, int render_y, int clip_minx, int clip_maxx,
                        int clip_miny, int clip_maxy) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        frame_ = Frame{&polys, windows, &mem, crtc_x, crtc_y, render_x, render_y, clip_minx, clip_maxx, clip_miny,
                       clip_maxy};
        for (auto &worker : workers_) worker->raster.copy_settings_from(main);
        pending_ = int(workers_.size());
        error_ = nullptr;
        ++generation_;
    }
    start_.notify_all();
    std::exception_ptr error;
    try {
        main.render_band(polys, windows, mem, crtc_x, crtc_y, render_x, render_y, clip_minx, clip_maxx, clip_miny,
                         clip_maxy, 0, bands());
    } catch (...) {
        error = std::current_exception();
    }
    std::unique_lock<std::mutex> lock(mutex_);
    done_.wait(lock, [this] { return pending_ == 0; });
    if (!error) error = error_;
    if (error) std::rethrow_exception(error);
    for (auto &worker : workers_) main.copy_band_from(worker->raster);
}

void RasterPool::run(int index) {
    if (on_thread_start_) on_thread_start_(index);
    Worker &worker = *workers_[size_t(index - 1)];
    uint64_t seen = 0;
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        start_.wait(lock, [&] { return stopping_ || generation_ != seen; });
        if (stopping_) return;
        seen = generation_;
        const Frame frame = frame_;
        lock.unlock();
        std::exception_ptr error;
        try {
            worker.raster.render_band(*frame.polys, frame.windows, *frame.mem, frame.crtc_x, frame.crtc_y,
                                      frame.render_x, frame.render_y, frame.clip_minx, frame.clip_maxx,
                                      frame.clip_miny, frame.clip_maxy, index, bands());
        } catch (...) {
            error = std::current_exception();
        }
        lock.lock();
        if (error && !error_) error_ = error;
        if (--pending_ == 0) done_.notify_all();
    }
}

} // namespace rt
