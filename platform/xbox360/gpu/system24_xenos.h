// The System 24 tile layers drawn by Xenos (gpu/system24_frame.h): the back
// layers before the polygons (Model2Xenos), the front layers after them, so
// the CPU composes no 2D bitmaps in GPU mode (Video's external 3D without
// set_cpu_layers). Called from the drawing thread only, with the GPU open,
// between x360_video_begin and x360_video_end.
//
// What the GPU holds: two copies of the 8 index textures and the palette,
// and of the rectangles' vertices, taking turns by frame (the frame that used
// a copy last is off screen when x360_video_begin returns, video_xenos.c);
// each copy is brought up to date with the 8-line bands it missed.
#pragma once
#include "gpu/model2_frame.h" // GpuViewport
#include "gpu/system24_frame.h"

#include <cstdint>

namespace x360 {

struct System24GpuStats {
    uint64_t prepare_us = 0; // the CPU's time: tiles, rectangles, uploads
    unsigned tiles = 0, bands = 0, rects = 0; // summed till clear_timing
};

class System24Xenos {
public:
    System24Xenos();
    ~System24Xenos();
    System24Xenos(const System24Xenos &) = delete;
    System24Xenos &operator=(const System24Xenos &) = delete;

    bool open(); // false (the reason in the log) if GPU memory or the shaders failed
    void close();
    bool is_open() const;
    void reset(); // a new game: every texel again
    // Brings this frame's copy up to date and draws pen 0 and the back layers.
    void draw_back(const rt::Video &video);
    // The same rectangles' front layers (after draw_back, in the same frame).
    void draw_front();
    void set_tone(const Tone &tone) { texels_.set_tone(tone); }
    const System24GpuStats &stats() const { return stats_; }
    void clear_timing() { stats_ = {}; }

private:
    struct State;
    void draw_runs(bool front);
    State *s_ = nullptr;
    System24Frame frame_;
    System24Texels texels_;
    GpuViewport viewport_;
    System24GpuStats stats_;
};

} // namespace x360
