// The Xbox 360 GPU renderer: a Model2Frame (model2_frame.h) drawn with xsdk's
// GPU layer, between x360_video_begin and x360_video_end, after the back
// layer and before the front one (video_xenos.h). Called from the drawing
// thread only, with the GPU open.
//
// What the GPU holds:
//   * each source as a tiled R8G8 texture with its levels, in one pool of GPU
//     memory filled from the start; when the pool is full, or the frame's
//     sources are dropped (texture RAM written), the GPU is let finish and the
//     pool starts again;
//   * the frame's palette rows in one of two 128x2048 A8R8G8B8 textures, and
//     its vertices in one of two buffers, taking turns: with two front
//     buffers, the frame that used one last is off screen by the time
//     x360_video_begin returns (video_xenos.c), so the GPU is done with it.
#pragma once
#include "gpu/model2_frame.h"

#include <cstdint>

namespace x360 {

struct Model2GpuStats {
    uint64_t build_us = 0, upload_us = 0; // the CPU's time: making the frame, then writing it for the GPU
    unsigned uploaded_sources = 0, pool_resets = 0, dropped_triangles = 0;
};

class Model2Xenos {
public:
    Model2Xenos();
    ~Model2Xenos();
    Model2Xenos(const Model2Xenos &) = delete;
    Model2Xenos &operator=(const Model2Xenos &) = delete;

    // GPU memory, shaders and samplers; false (the reason in the log) if any failed.
    bool open();
    void close();
    bool is_open() const;
    // Makes the frame from the video's last screen update and queues its polygons.
    void draw(const rt::Video &video);
    // Forgets the textures (a new game): the next frame makes them again.
    void reset();
    const Model2Frame &frame() const { return frame_; }
    void set_tone(const Tone &tone) { frame_.set_tone(tone); }
    const Model2GpuStats &stats() const { return stats_; }
    void clear_timing() { stats_.build_us = stats_.upload_us = 0; } // the times are summed till then

private:
    struct State;
    State *s_ = nullptr;
    Model2Frame frame_;
    Model2GpuStats stats_;
};

} // namespace x360
