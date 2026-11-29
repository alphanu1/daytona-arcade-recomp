// Xbox 360 controller to cabinet controls, without xsdk so the host tests run
// it (tests/test_xbox360_frontend.cpp). The pad is XamInputGetState's: the
// buttons are its INPUT_GAMEPAD_* bits, the sticks signed 16 bits, the
// triggers 0 to 255. Modelled on platform/vita/controls.h.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace x360 {
// XamInputGetState's button bits (xsdk/kernel.h, INPUT_GAMEPAD_*).
enum Button : uint32_t {
    DpadUp = 0x0001, DpadDown = 0x0002, DpadLeft = 0x0004, DpadRight = 0x0008,
    Start = 0x0010, Back = 0x0020, LeftThumb = 0x0040, RightThumb = 0x0080,
    LeftShoulder = 0x0100, RightShoulder = 0x0200,
    A = 0x1000, B = 0x2000, X = 0x4000, Y = 0x8000
};
struct Pad {
    uint32_t buttons = 0;
    int16_t lx = 0, ly = 0;
    uint8_t left_trigger = 0, right_trigger = 0;
};
// The I/O board's inputs (rt::Inputs).
struct Input {
    uint8_t steer = 0x80, accel = 0x20, brake = 0x20;
    uint8_t in0 = 0xff, in1 = 0x8f, in2 = 0xff;
};

// Back + Start opens the menu (the Guide button is XAM's).
inline bool menu_chord(uint32_t buttons) { return (buttons & (Back | Start)) == (Back | Start); }

// A stick's axis to -1..1 past a dead zone (a fraction of full travel).
inline float stick(int16_t value, float deadzone) {
    const float x = value < 0 ? float(value) / 32768.f : float(value) / 32767.f;
    const float magnitude = std::abs(x);
    if (magnitude <= deadzone) return 0.f;
    return std::copysign(std::min((magnitude - deadzone) / (1.f - deadzone), 1.f), x);
}
// A trigger to 0..1 past a small dead zone: they read a little above 0 at rest.
inline float trigger(uint8_t value) {
    constexpr int kRest = 8;
    return value <= kRest ? 0.f : float(value - kRest) / float(255 - kRest);
}

// Default layout, as the desktop's gamepad defaults (README.md, "Playing"):
//   left stick: steering          right / left trigger: accelerate / brake
//   A B X Y: view buttons VR1-VR4 right / left shoulder, D-pad up / down: shift up / down
//   Start: start                  Back (on release): coin
//   Back + Y: test   Back + X: service   Back + Start: menu
class Controls {
public:
    Input sample(const Pad &pad) {
        Input in;
        const uint32_t pressed = pad.buttons & ~held_;
        const uint32_t previous = held_;
        held_ = pad.buttons;
        if (pressed & Back) back_used_ = false;
        if (menu_chord(pad.buttons)) { back_used_ = true; set_gear(in); return in; }
        // Back is the modifier of the cabinet switches; with Y or X it inserts no coin.
        if (pad.buttons & Back) {
            const bool test = pad.buttons & Y, service = pad.buttons & X;
            if (test || service) {
                back_used_ = true;
                if (test) in.in0 &= uint8_t(~0x04);
                if (service) in.in0 &= uint8_t(~0x08);
                set_gear(in);
                return in;
            }
        }
        float target = stick(pad.lx, deadzone_);
        const bool dpad = pad.buttons & (DpadLeft | DpadRight);
        if (dpad) target = float(bool(pad.buttons & DpadRight)) - float(bool(pad.buttons & DpadLeft));
        if (invert_) target = -target;
        if (smooth_) {
            // The desktop's gamepad steering fix (src/app/controls.cpp, docs/gamepad-steering.md): the game turns
            // the car from the wheel's position as it is, at every speed, and on the cabinet only the heavy wheel
            // limits how far a hand turns it. So most of the stick's travel reaches only `range` of the lock (on a
            // curve: small pushes turn little), the last 15% opens up to full lock, the lock shrinks a little with
            // speed, and the wheel moves toward where the stick says over a few frames rather than at once.
            constexpr float kSpeedCut = 0.45f, kSmooth = 0.18f, kExpo = 2.6f;
            const float v = std::clamp(speed_, 0.f, 1.2f);
            const float speed_fac = 1.f / (1.f + kSpeedCut * v * v);
            if (dpad) {
                // The D-pad as a push on the wheel: full lock is reached over about 16 frames, back in 12.
                const float t = target * std::sqrt(speed_fac);
                const bool out = t * steer_ >= 0.f && std::fabs(t) > std::fabs(steer_);
                const float rate = out ? 0.06f : 0.08f;
                steer_ += std::clamp(t - steer_, -rate, rate);
            } else {
                const float a = std::fabs(target);
                const float u = std::clamp((a - 0.85f) / 0.15f, 0.f, 1.f);
                const float curved =
                    std::copysign(range_ * std::pow(a, kExpo) + (1.f - range_) * u * u * (3.f - 2.f * u), target);
                steer_ += (curved * std::sqrt(speed_fac) - steer_) * kSmooth * speed_fac;
            }
        } else {
            steer_ = target;
        }
        in.steer = uint8_t(std::lround(128.f + 96.f * std::clamp(steer_, -1.f, 1.f)));
        in.accel = uint8_t(std::lround(32.f + 192.f * trigger(pad.right_trigger)));
        in.brake = uint8_t(std::lround(32.f + 192.f * trigger(pad.left_trigger)));
        // Shift on presses only, however many board frames run per sample.
        const int shift = int(bool(pressed & (RightShoulder | DpadUp))) - int(bool(pressed & (LeftShoulder | DpadDown)));
        gear_ = std::clamp(gear_ + shift, 1, 4);
        set_gear(in);
        // A coin on release, so Back can still turn into a chord.
        if ((previous & Back) && !(pad.buttons & Back) && !back_used_) in.in0 &= uint8_t(~0x01);
        if (pad.buttons & Start) in.in0 &= uint8_t(~0x10);
        if (pad.buttons & A) in.in0 &= uint8_t(~0x20);
        if (pad.buttons & B) in.in0 &= uint8_t(~0x40);
        if (pad.buttons & X) in.in0 &= uint8_t(~0x80);
        if (pad.buttons & Y) in.in1 &= uint8_t(~0x01);
        return in;
    }
    // After the menu: buttons still held do nothing until released.
    void latch(uint32_t buttons) {
        held_ = buttons;
        if (buttons & Back) back_used_ = true;
    }
    int gear() const { return gear_; }
    void set_deadzone(float value) { deadzone_ = std::clamp(value, 0.f, 0.5f); }
    float deadzone() const { return deadzone_; }
    void set_invert(bool value) { invert_ = value; }
    // Steering feel: smooth (the curve and easing above) or direct (the stick is the wheel, as before).
    void set_smooth(bool value) { smooth_ = value; }
    bool smooth() const { return smooth_; }
    // Smooth: the share of full lock most of the stick's travel reaches, 0.3 to 1 (the desktop's 0.6).
    void set_range(float value) { range_ = std::clamp(value, 0.3f, 1.f); }
    float range() const { return range_; }
    // The car's speed for the next samples, 0 at rest, 1 at about 215 km/h (0 when unknown).
    void set_speed(float value) { speed_ = value; }
    bool invert() const { return invert_; }

private:
    void set_gear(Input &in) const {
        constexpr uint8_t codes[] = {0, 2, 1, 6, 5}; // the gearbox, as src/app/controls.cpp encodes it
        in.in1 = uint8_t((in.in1 & ~0x70) | (codes[gear_] << 4));
    }
    uint32_t held_ = 0;
    int gear_ = 1;
    float deadzone_ = 0.15f, range_ = 0.6f, speed_ = 0.f, steer_ = 0.f;
    bool invert_ = false, back_used_ = false, smooth_ = false;
};
} // namespace x360
