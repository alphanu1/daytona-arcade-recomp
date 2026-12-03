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
        if (name_entry_) {
            // Name entry (Revision A): the wheel's position picks the symbol the game shows, too finely to hold
            // with a stick (about 5 ADC steps a letter). Here a push left or right (held, it repeats) moves the
            // wheel that way until the game shows another symbol, a little into its range, and the wheel stays
            // there; if nothing comes that way, the wheel goes back. Going by what the game shows matters: the
            // game moves the selection itself (after the third letter it jumps to END and offers only the back
            // arrow, below about 0x72, and END), and the game's steering calibration (test mode) moves the ranges.
            const int dir = dpad ? (target > 0.f ? 1 : -1) : target > 0.5f ? 1 : target < -0.5f ? -1 : 0;
            ++name_frames_;
            const bool known = name_symbol_ >= 0 && name_frames_ > kNameSettleFrames; // the game reads the wheel
            const int shown = known ? name_symbol_ : name_index_;
            int step = 0;
            if (dir == 0) {
                name_dir_ = 0;
            } else if (dir != name_dir_) {
                name_dir_ = dir;
                name_hold_ = 0;
                step = dir;
            } else if (++name_hold_ >= kNameRepeatDelay && (name_hold_ - kNameRepeatDelay) % kNameRepeatEvery == 0) {
                step = dir;
            }
            if (step && known && !name_chasing_) {
                // Move the wheel the way pushed until the game shows another symbol, whatever its ranges are (a
                // calibration's, or after the third letter only the back arrow and END). Repeats while moving wait.
                name_chasing_ = true;
                name_dir_move_ = step;
                name_from_ = shown;
                name_found_ = -1;
                name_home_ = name_steer_;
                name_stuck_ = 0;
            } else if (step && !known) {
                // The game's symbol not known yet: the table's place for the next one.
                name_index_ = std::clamp(name_index_ + step, 0, kNameEntrySymbols - 1);
                name_steer_ = kNameEntrySteer[name_index_];
            }
            if (name_chasing_ && name_found_ < 0) {
                if (name_symbol_ != name_from_) {
                    name_found_ = name_symbol_;
                    name_extra_ = kNameInto; // a little into its range, off the edge
                } else if (++name_stuck_ > kNameChaseFrames || name_steer_ == (name_dir_move_ > 0 ? 255 : 0)) {
                    name_steer_ = name_home_; // nothing that way (A, END, or the arrow after the letters): back
                    name_chasing_ = false;
                } else {
                    const int by = std::min(1 + name_stuck_ / 4, 4); // 1 a frame near, faster when the range is wide
                    name_steer_ = std::clamp(name_steer_ + name_dir_move_ * by, 0, 255);
                }
            } else if (name_chasing_) {
                if (name_symbol_ != name_found_) {
                    name_steer_ -= name_dir_move_; // past it: back
                    name_extra_ = 0;
                } else if (name_extra_ > 0) {
                    --name_extra_;
                    name_steer_ = std::clamp(name_steer_ + name_dir_move_, 0, 255);
                } else {
                    name_chasing_ = false;
                }
            }
            if (!name_chasing_ && known) name_index_ = name_symbol_;
            in.steer = uint8_t(name_steer_);
            steer_ = 0.f; // the race after starts centred
            full_hold_ = 0;
        } else if (smooth_) {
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
                float curved =
                    std::copysign(range_ * std::pow(a, kExpo) + (1.f - range_) * u * u * (3.f - 2.f * u), target);
                if (full_first_ > 0.f && a > 0.85f) {
                    // Gradual full lock: pushed to the end of its travel, the stick first takes the wheel to
                    // full_first_ of the lock (half or three quarters; or to where the curve already was at 85% of
                    // the travel, if more), and only held there kFullLockDelay frames does it open on to full lock,
                    // over kFullLockFrames. A full push for a quick correction then doesn't swing the wheel all the
                    // way. Leaving the last 15% starts it again.
                    if (a > 0.95f) full_hold_ = std::min(full_hold_ + 1, kFullLockDelay + kFullLockFrames);
                    const float base = std::max(full_first_, range_ * std::pow(0.85f, kExpo));
                    const float r = float(std::max(full_hold_ - kFullLockDelay, 0)) / float(kFullLockFrames);
                    const float cap = base + (1.f - base) * r * r * (3.f - 2.f * r);
                    curved = std::copysign(std::min(std::fabs(curved), cap), target);
                } else {
                    full_hold_ = 0;
                }
                steer_ += (curved * std::sqrt(speed_fac) - steer_) * kSmooth * speed_fac;
            }
        } else {
            steer_ = target;
        }
        if (!name_entry_) in.steer = uint8_t(std::lround(128.f + 96.f * std::clamp(steer_, -1.f, 1.f)));
        last_steer_ = in.steer;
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
    // Smooth: a full push reaches half lock first and full lock only held (see sample).
    // Smooth: a full push first reaches this share of the lock (0.5, 0.75), and full lock only held (see
    // sample); 0: full lock at once.
    void set_full_lock_first(float share) { full_first_ = std::clamp(share, 0.f, 1.f); }
    float full_lock_first() const { return full_first_; }
    static constexpr int kFullLockDelay = 12, kFullLockFrames = 30; // the first stop 0.2 s, then full in 0.5 s more

    // Revision A's name entry: 29 symbols (A to Z, '.', the back arrow, END), each picked by a range of the
    // steering ADC, measured with the game (factory steering calibration) (tools: the symbol at 0x501394 for every ADC value 0x18 to 0xe8). The middle
    // of each range; the centre (symbol 15, P) and both ends are wider.
    static constexpr int kNameEntrySymbols = 29;
    static constexpr uint8_t kNameEntrySteer[kNameEntrySymbols] = {
        0x26, 0x37, 0x3b, 0x40, 0x45, 0x49, 0x4e, 0x53, 0x58, 0x5c, 0x61, 0x66, 0x6a, 0x6f, 0x74,
        0x7e, 0x88, 0x8c, 0x91, 0x96, 0x9b, 0x9f, 0xa4, 0xa9, 0xad, 0xb2, 0xb7, 0xbc, 0xd2};
    static constexpr int kNameRepeatDelay = 18, kNameRepeatEvery = 6; // held: repeats after 0.3 s, ~10 a second
    // While the game shows name entry (the frontend reads it from work RAM). The stepping starts on the symbol
    // the wheel was on as it opened (the game shows symbol 0 for its first frames, then reads the wheel).
    // `symbol`: the one the game shows now (work RAM), -1 if unknown (then the table alone).
    void set_name_entry(bool active, int symbol = -1) {
        name_symbol_ = symbol;
        if (active && !name_entry_) {
            name_frames_ = 0;
            name_chasing_ = false;
            name_steer_ = last_steer_; // the wheel stays where it was until a push
            int best = 0;
            for (int i = 1; i < kNameEntrySymbols; ++i)
                if (std::abs(int(kNameEntrySteer[i]) - int(last_steer_)) < std::abs(int(kNameEntrySteer[best]) - int(last_steer_)))
                    best = i;
            name_index_ = best;
            name_dir_ = 0;
        }
        name_entry_ = active;
    }
    bool name_entry() const { return name_entry_; }
    bool invert() const { return invert_; }

private:
    void set_gear(Input &in) const {
        constexpr uint8_t codes[] = {0, 2, 1, 6, 5}; // the gearbox, as src/app/controls.cpp encodes it
        in.in1 = uint8_t((in.in1 & ~0x70) | (codes[gear_] << 4));
    }
    uint32_t held_ = 0;
    int gear_ = 1;
    float deadzone_ = 0.15f, range_ = 0.6f, speed_ = 0.f, steer_ = 0.f;
    bool invert_ = false, back_used_ = false, smooth_ = false, name_entry_ = false;
    float full_first_ = 0.f;
    int full_hold_ = 0, name_index_ = 15, name_dir_ = 0, name_hold_ = 0;
    int name_symbol_ = -1, name_frames_ = 0, name_steer_ = 0x80, name_stuck_ = 0;
    bool name_chasing_ = false;
    static constexpr int kNameChaseFrames = 90; // 1.5 s
    int name_dir_move_ = 0, name_from_ = 0, name_found_ = -1, name_home_ = 0x80, name_extra_ = 0;
    static constexpr int kNameInto = 2;
    static constexpr int kNameSettleFrames = 40; // the game shows symbol 0 for its first ~30 frames
    uint8_t last_steer_ = 0x80;
};
} // namespace x360
