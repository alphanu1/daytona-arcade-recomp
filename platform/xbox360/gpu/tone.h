// The picture's contrast (the menu's CONTRAST, 100% = the arcade's own): a
// table from each 8-bit channel value to the shown one, stretched around the
// middle grey: out = 128 + (in - 128) * percent / 100, clamped to 0..255.
// The same table serves every path: the GPU renderer's palettes (Model2Frame,
// System24Texels) and the CPU renderer's screen (video_xenos.c), so both
// renderers show the same picture.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace x360 {

struct Tone {
    std::array<uint8_t, 256> lut{};
    unsigned percent = 0;
    Tone() { set_contrast(100); }
    void set_contrast(unsigned p) {
        percent = p;
        for (int i = 0; i < 256; ++i)
            lut[size_t(i)] = uint8_t(std::clamp(std::lround(128.0 + (i - 128.0) * double(p) / 100.0), 0L, 255L));
    }
    bool identity() const { return percent == 100; }
    // 0xAARRGGBB with each colour channel through the table; alpha as it was.
    uint32_t apply(uint32_t argb) const {
        return (argb & 0xff000000u) | uint32_t(lut[(argb >> 16) & 0xff]) << 16 | uint32_t(lut[(argb >> 8) & 0xff]) << 8 |
               lut[argb & 0xff];
    }
};

} // namespace x360
