// The Xbox 360 frontend's portable parts (platform/xbox360): the controller
// mapping and the audio mixer, on the host without xsdk.
#include "pad_controls.h"
#include "audio_mixer.h"
#include "cabinet_defaults.h"
#include "gpu/tone.h"
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char *what) {
    if (!ok) { ++failures; std::fprintf(stderr, "xbox360_frontend: %s\n", what); }
}

void controls() {
    using namespace x360;
    Controls c;
    Pad idle;
    Input in = c.sample(idle);
    check(in.steer == 0x80 && in.accel == 0x20 && in.brake == 0x20 && in.in0 == 0xff, "idle inputs");
    check(((in.in1 >> 4) & 7) == 2, "first gear at start");

    Pad full;
    full.lx = 32767; full.right_trigger = 255; full.left_trigger = 0;
    in = c.sample(full);
    check(in.steer == 224 && in.accel == 224 && in.brake == 32, "full right, full throttle");
    full.lx = -32768; full.right_trigger = 0; full.left_trigger = 255;
    in = c.sample(full);
    check(in.steer == 32 && in.accel == 32 && in.brake == 224, "full left, full brake");
    Pad rest; rest.lx = 3000; rest.left_trigger = 6;
    in = c.sample(rest);
    check(in.steer == 0x80 && in.brake == 0x20, "stick and trigger dead zones");

    // Shifts on presses only.
    c.sample(Pad{});
    Pad up; up.buttons = RightShoulder;
    c.sample(up); c.sample(up); c.sample(up);
    check(c.gear() == 2, "a held shoulder shifts once");
    c.sample(Pad{}); c.sample(up); c.sample(Pad{}); c.sample(up); c.sample(Pad{}); c.sample(up);
    check(c.gear() == 4, "fourth gear is the top");
    Pad down; down.buttons = DpadDown;
    c.sample(Pad{}); in = c.sample(down);
    check(c.gear() == 3 && ((in.in1 >> 4) & 7) == 6, "D-pad down shifts down, gear code");

    // Coin on the release of Back, not when Back made a chord.
    c.sample(Pad{});
    Pad back; back.buttons = Back;
    in = c.sample(back);
    check(in.in0 == 0xff, "no coin while Back is held");
    in = c.sample(Pad{});
    check(in.in0 == 0xfe, "coin on Back's release");
    Pad test; test.buttons = Back | Y;
    c.sample(back); in = c.sample(test);
    check(!(in.in0 & 0x04) && (in.in0 & 0x01), "Back + Y is the test switch");
    in = c.sample(Pad{});
    check(in.in0 == 0xff, "no coin after the test chord");
    Pad menu; menu.buttons = Back | Start;
    check(menu_chord(menu.buttons), "Back + Start is the menu");
    in = c.sample(menu);
    check(in.in0 == 0xff, "the menu chord presses nothing");
    in = c.sample(Pad{});
    check(in.in0 == 0xff, "no coin after the menu chord");

    Pad views; views.buttons = A | B | X | Y | Start;
    in = c.sample(views);
    check(in.in0 == uint8_t(~(0x20 | 0x40 | 0x80 | 0x10)) && !(in.in1 & 0x01), "view buttons and start");
    c.set_invert(true);
    Pad right; right.buttons = DpadRight;
    in = c.sample(right);
    check(in.steer == 32, "D-pad steering, inverted");
}

void audio() {
    constexpr double fm_rate = 8000000.0 / 144, pcm_rate = 10000000.0 / 224; // snd::SoundBoard
    x360::AudioMixer mixer(fm_rate, pcm_rate);
    float block[x360::AudioMixer::kBlock * 2];
    double fm_phase = 0, pcm_carry = 0, fm_carry = 0;
    unsigned silent_blocks = 0, blocks = 0;
    // 600 board frames at 57.52 Hz against the 48 kHz output: the queue holds.
    for (int frame = 0; frame < 600; ++frame) {
        pcm_carry += pcm_rate / 57.52; fm_carry += fm_rate / 57.52;
        std::vector<float> pcm(size_t(pcm_carry) * 2, 0.25f), fm(size_t(fm_carry) * 2);
        pcm_carry -= double(size_t(pcm_carry)); fm_carry -= double(size_t(fm_carry));
        for (size_t i = 0; i < fm.size(); i += 2) fm[i] = fm[i + 1] = float(0.25 * std::sin(fm_phase += 0.05));
        mixer.push(fm, pcm);
        // 48000 / 57.52 output frames per board frame, in whole blocks.
        static double out_carry = 0;
        out_carry += 48000.0 / 57.52;
        while (out_carry >= x360::AudioMixer::kBlock) {
            out_carry -= x360::AudioMixer::kBlock;
            mixer.fill(block);
            ++blocks;
            bool silent = true;
            for (float v : block) {
                check(std::isfinite(v) && v >= -1.f && v <= 1.f, "sample in range");
                silent &= v == 0.f;
            }
            silent_blocks += silent;
        }
    }
    // Silent only while the cushion first fills (3072 frames: 12 blocks).
    check(silent_blocks <= 13, "silence past the first cushion");
    check(mixer.underruns() == 0, "no underrun at full speed");
    check(std::abs(mixer.ratio() - 1.0) < 0.01, "speed near 1");
    // Starved: one underrun, then silence until the cushion is back.
    for (int i = 0; i < 40; ++i) mixer.fill(block);
    check(mixer.underruns() == 1, "starving underruns once");
    mixer.fill(block);
    bool silent = true;
    for (float v : block) silent &= v == 0.f;
    check(silent, "silent until primed again");
    (void)blocks;
}
} // namespace

// Smooth steering (the desktop's gamepad fix): half the stick turns far less than half the lock, a held stick
// eases to its lock over a few frames, full lock is reached at the end of the travel at rest, less at speed, and
// the D-pad ramps rather than jumping.
void steering() {
    using namespace x360;
    auto lock = [](const Input &in) { return (int(in.steer) - 128) / 96.f; };
    Controls c;
    c.set_smooth(true);
    Pad half; half.lx = 16384;
    float first = lock(c.sample(half)), settled = first;
    for (int i = 0; i < 120; ++i) settled = lock(c.sample(half));
    check(first > 0.f && first < settled, "smooth: a push eases in");
    check(settled > 0.03f && settled < 0.08f, "smooth: half the stick, a small share of the lock");
    Pad full; full.lx = 32767;
    for (int i = 0; i < 120; ++i) settled = lock(c.sample(full));
    check(settled > 0.97f, "smooth: the end of the travel, full lock at rest");
    c.set_speed(1.f);
    for (int i = 0; i < 240; ++i) settled = lock(c.sample(full));
    check(settled > 0.8f && settled < 0.9f, "smooth: less lock at speed");
    c.set_speed(0.f);
    Pad idle;
    for (int i = 0; i < 120; ++i) settled = lock(c.sample(idle));
    check(settled == 0.f, "smooth: back to centre");
    Pad right; right.buttons = DpadRight;
    const float tap = lock(c.sample(right));
    check(tap > 0.f && tap < 0.1f, "smooth: the D-pad ramps");
    c.set_range(1.f);
    for (int i = 0; i < 120; ++i) settled = lock(c.sample(half));
    check(settled > 0.08f && settled < 0.12f, "smooth: a wider range turns more for the same push");
    c.set_smooth(false);
    check(lock(c.sample(full)) == 1.f, "direct: the stick is the wheel");
}

// Gradual full lock: a full push settles at the first stop (half or three quarters), then after 0.2 s opens to
// full lock while held; leaving the end of the travel starts it again.
void full_lock() {
    using namespace x360;
    auto lock = [](const Input &in) { return (int(in.steer) - 128) / 96.f; };
    for (float first : {0.5f, 0.75f}) {
        Controls c;
        c.set_smooth(true);
        c.set_full_lock_first(first);
        Pad full; full.lx = 32767;
        float l = 0, peak = 0;
        for (int i = 0; i < Controls::kFullLockDelay; ++i) peak = std::max(peak, l = lock(c.sample(full)));
        check(peak <= first + 0.02f && l > first * 0.6f, "full lock: a fresh full push heads for the first stop");
        for (int i = 0; i < 120; ++i) l = lock(c.sample(full));
        check(l > 0.97f, "full lock: held, it opens to full lock");
        Pad mid; mid.lx = 20000;
        for (int i = 0; i < 60; ++i) c.sample(mid);
        peak = 0;
        for (int i = 0; i < Controls::kFullLockDelay; ++i) peak = std::max(peak, lock(c.sample(full)));
        check(peak <= first + 0.02f, "full lock: the first stop again after leaving the end of the travel");
    }
    Controls c;
    c.set_smooth(true);
    Pad mid, full;
    mid.lx = 20000;
    full.lx = 32767;
    float l = 0;
    for (int i = 0; i < 120; ++i) l = lock(c.sample(mid));
    for (int i = 0; i < 25; ++i) l = lock(c.sample(full));
    check(l > 0.9f, "full lock: at once when off");
}

// Name entry: pushes step one symbol, held they repeat, the wheel sits in the middle of the symbol's range.
void name_entry() {
    using namespace x360;
    Controls c;
    c.set_smooth(true);
    Pad idle, right, left, dright;
    c.sample(idle); // the wheel centred as name entry opens: symbol 15 (P)
    c.set_name_entry(true);
    right.lx = 30000; left.lx = -30000; dright.buttons = DpadRight;
    check(c.sample(idle).steer == 0x80, "name entry: the wheel stays where it was until a push");
    check(c.sample(right).steer == Controls::kNameEntrySteer[16], "name entry: a push steps one symbol");
    check(c.sample(right).steer == Controls::kNameEntrySteer[16], "name entry: held, no step at once");
    c.sample(idle);
    check(c.sample(dright).steer == Controls::kNameEntrySteer[17], "name entry: the D-pad steps too");
    c.sample(idle);
    uint8_t s = 0;
    for (int i = 0; i < Controls::kNameRepeatDelay + Controls::kNameRepeatEvery * 3; ++i) s = c.sample(left).steer;
    check(s == Controls::kNameEntrySteer[13], "name entry: held, it repeats"); // 17, a step to 16, 3 repeats
    for (int i = 0; i < 400; ++i) s = c.sample(left).steer;
    check(s == Controls::kNameEntrySteer[0], "name entry: stops at the first symbol");
    c.set_name_entry(false);
    check(c.sample(idle).steer == 0x80, "name entry over: the wheel centred");
    bool rising = true;
    for (int i = 1; i < Controls::kNameEntrySymbols; ++i) rising &= Controls::kNameEntrySteer[i] > Controls::kNameEntrySteer[i - 1];
    check(rising && Controls::kNameEntrySteer[0] >= 0x20 && Controls::kNameEntrySteer[28] <= 0xe0, "name entry: the table");
}

// Name entry against a simulated game: the symbol from the steering ADC through the measured ranges, moved by a
// steering calibration; then the game's own state after the third letter, where it jumps to END and offers
// only the back arrow (below about 0x72) and END. Pushes step from the symbol the game shows.
void name_entry_calibrated() {
    using namespace x360;
    static const int lower[29] = {0x18, 0x35, 0x3a, 0x3e, 0x43, 0x48, 0x4c, 0x51, 0x56, 0x5b, 0x5f, 0x64, 0x69, 0x6d, 0x72,
                                  0x77, 0x86, 0x8b, 0x8f, 0x94, 0x99, 0x9e, 0xa2, 0xa7, 0xac, 0xb0, 0xb5, 0xba, 0xbf};
    for (int shift : {0, 30, -25}) {
        bool letters_done = false;
        auto symbol_of = [&](int steer) {
            const int v = steer - shift;
            if (letters_done) return v < 0x72 ? 27 : 28;
            int s = 0;
            for (int i = 0; i < 29; ++i) if (v >= lower[i]) s = i;
            return s;
        };
        Controls c;
        Pad idle, right, left;
        right.lx = 30000; left.lx = -30000;
        int shown = 0, steer = 0x80;
        c.sample(idle);
        auto frame = [&](const Pad &p) { c.set_name_entry(true, shown); steer = c.sample(p).steer; shown = symbol_of(steer); };
        auto pushes = [&](const Pad &p, int n) {
            for (int k = 0; k < n; ++k) { for (int i = 0; i < 4; ++i) frame(p); for (int i = 0; i < 40; ++i) frame(idle); }
        };
        auto expect = [&](int want, const char *what) {
            if (shown == want) return;
            std::fprintf(stderr, "FAIL: name entry, ranges moved %d: %s: symbol %d, wanted %d (steer 0x%02x)\n", shift,
                         what, shown, want, steer);
            ++failures;
        };
        for (int i = 0; i < 60; ++i) frame(idle);
        const int start = shown;
        pushes(right, 1);
        expect(start + 1, "one push right");
        pushes(right, 30);
        expect(28, "END at the right-hand end");
        pushes(left, 1);
        expect(27, "the back arrow");
        pushes(left, 30);
        expect(0, "A at the left-hand end");
        pushes(right, 7);
        expect(7, "7 pushes right");
        // The third letter entered: the game jumps to END and offers the arrow and END only.
        letters_done = true;
        for (int i = 0; i < 20; ++i) frame(idle);
        pushes(right, 1);
        expect(28, "after the letters: END");
        pushes(left, 1);
        expect(27, "after the letters: the arrow");
        pushes(right, 1);
        expect(28, "after the letters: END again");
        pushes(left, 3);
        expect(27, "after the letters: the arrow, pushed on");
        pushes(right, 3);
        expect(28, "after the letters: END, pushed on");
        c.set_name_entry(false);
    }
}

// Contrast: 100% leaves colours as they are; more stretches them around the middle grey, alpha kept.
void tone() {
    x360::Tone t;
    check(t.identity() && t.apply(0x80123456u) == 0x80123456u, "tone: 100% is the identity");
    t.set_contrast(115);
    check(!t.identity() && t.lut[128] == 128 && t.lut[0] == 0 && t.lut[255] == 255 && t.lut[64] < 64 && t.lut[192] > 192,
          "tone: 115% darkens the darks and lightens the lights");
    check((t.apply(0x00406080u) >> 24) == 0, "tone: alpha kept (see-through stays see-through)");
}

// The single-cabinet EEPROM: the CRC the game checks (the factory EEPROM's own, 0x27f8, from the same function),
// and the fields that make it single.
void eeprom() {
    std::array<uint8_t, x360::kEepromBytes> e{};
    x360::single_cabinet_eeprom(e);
    check(e[0] == 'S' && e[3] == 'A' && e[11] == 0 && e[26] == 2 && e[27] == 0,
          "eeprom: SEGA header, LINK ID single, upright, USA");
    check(uint16_t(e[8] | e[9] << 8) == x360::eeprom_crc(e.data()) && x360::eeprom_crc(e.data()) == 0x26cd,
          "eeprom: its CRC, as test mode wrote it");
    e[11] = 1; e[26] = 1; e[27] = 1; e[124] = 1; // the factory settings
    check(x360::eeprom_crc(e.data()) == 0x27f8, "eeprom: the factory EEPROM's CRC from the same function");
}

int main() {
    controls();
    audio();
    eeprom();
    steering();
    full_lock();
    name_entry();
    name_entry_calibrated();
    tone();
    if (failures) std::fprintf(stderr, "xbox360_frontend: %d failures\n", failures);
    else std::printf("xbox360_frontend: all checks passed\n");
    return failures ? 1 : 0;
}
