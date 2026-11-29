// The Xbox 360 frontend's portable parts (platform/xbox360): the controller
// mapping and the audio mixer, on the host without xsdk.
#include "pad_controls.h"
#include "audio_mixer.h"
#include "cabinet_defaults.h"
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
    if (failures) std::fprintf(stderr, "xbox360_frontend: %d failures\n", failures);
    else std::printf("xbox360_frontend: all checks passed\n");
    return failures ? 1 : 0;
}
