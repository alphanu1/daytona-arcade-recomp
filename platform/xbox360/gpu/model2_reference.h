// A software model of what the Xbox 360's GPU does with a Model2Frame, for
// checking the frame against the exact CPU renderer on the PC (tools/
// x360gpucheck, tests/test_xbox360_model2.cpp). It follows Direct3D's rules,
// which the Xenos keeps: pixel centres at +0.5, the top-left fill rule,
// attributes interpolated perspective-correctly, the depth test GREATER_EQUAL
// with writes, the scissor, bilinear filtering of the index texture with
// repeat or mirrored repeat, then the shaders of platform/xbox360/shaders.
// Not the GPU's exact arithmetic: a model of the method, to find mistakes in
// the frame's data (textures, palettes, coordinates, order), not a promise of
// the console's last bit.
#pragma once
#include "gpu/model2_frame.h"

#include <cstdint>
#include <vector>

namespace x360 {

class Model2Reference {
public:
    // Draws the frame into width x height 0x00RRGGBB pixels (the viewport's display size), over the pixels
    // already there; depth starts at 0 everywhere. Every source the frame names must exist.
    void draw(const Model2Frame &frame, std::vector<uint32_t> &pixels, int width, int height);
    // The pixels any polygon wrote in the last draw (1) or none (0).
    const std::vector<uint8_t> &covered() const { return covered_; }

private:
    std::vector<float> depth_;
    std::vector<uint8_t> covered_;
};

} // namespace x360
