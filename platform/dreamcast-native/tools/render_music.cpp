// The original's music as MultiPCM VGM logs, played from the ROM set by its own sound program (host only;
// recipes/build_music.sh --from-rom).
//
//   render_music SOUND_DIR CAPTURE.tsv OUT_DIR
//       Every track of CAPTURE (recipes/music-capture.tsv) as OUT_DIR/"NN TITLE.vgm".
//   render_music SOUND_DIR - OUT.vgm COMMAND DELAY ROTATE ORIGIN TOTAL [LOOP]
//       One command (the low byte of ae10xx, hex) with the capture values given (tools/calibrate_music.py).
//
// SOUND_DIR: sound_program.bin, pcm1.bin, pcm2.bin (tools/extract_sound_roms.py). The sound board is
// src/runtime/sound_board.*: the 68000 program recompiled by tools/m2sndrecomp --cycles (its output linked in), the
// YM3438 whose timer B paces the music, the UART and the MultiPCMs. From reset it gets the game's boot bytes
// (f8 f8 ff, then the frame-179 controller burst), runs DELAY samples, and is sent ae 10 COMMAND; every write
// the program then makes to the music MultiPCM (the first; vgmrips' logs leave out the second, which only
// plays effects) becomes a VGM command at ORIGIN + its time since the command, in 44.1 kHz samples, until
// TOTAL. Register writes are the program's own, in its order; the log has the subset AICAforge's afx_vgm
// reads: the sample ROM's header table and the samples keyed on as data blocks, C3 bank and B5 register
// writes, waits.
//
// The capture values say how vgmrips' recording of the same track was made, which the ROM cannot: DELAY sets
// the free-running clocks (timer phase, the 36-tick percussion pulse) as they stood when the command came;
// ROTATE is the voice the round-robin allocation had reached (slot s is written as s + ROTATE, mod 28); ORIGIN
// where the command falls in the log; TOTAL its length and LOOP its loop point (0: none), both in samples.
// Time: the board counts 68000 clock cycles (10 MHz, the user's manual's instruction times, no bus wait states), so
// a write lands where a cycle-counted 68000 puts it, give or take what MAME's core times differently. When the
// program is still busy at the next music tick, that tick is lost, as on the board. Every output is ROM-derived:
// keep it under build/.
#include "runtime/sound_board.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr uint32_t kRate = 44100;
constexpr uint32_t kClock = 8000000; // The MultiPCM clock vgmrips' logs carry (0x7a1200), as prepare_sfx.cpp.
constexpr unsigned kSlots = 28;

std::vector<uint8_t> read_file(const std::string &path, size_t size) {
    std::vector<uint8_t> data(size);
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f || std::fread(data.data(), 1, size, f) != size) { std::fprintf(stderr, "cannot read %s\n", path.c_str()); std::exit(2); }
    std::fclose(f);
    return data;
}
void put16(std::vector<uint8_t> &v, uint16_t x) { v.push_back(uint8_t(x)); v.push_back(uint8_t(x >> 8)); }
void put32(std::vector<uint8_t> &v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i))); }
void set32(std::vector<uint8_t> &v, size_t at, uint32_t x) { for (int i = 0; i < 4; ++i) v[at + i] = uint8_t(x >> (8 * i)); }

struct Sound { std::vector<uint8_t> program, pcm1, pcm2; };
struct Capture { std::string track, title; unsigned command; double delay; unsigned rotate; int64_t origin; uint32_t total, loop; };

// One write the program made to the music chip: a register port (0 data, 1 slot, 2 register) or the bank.
struct Write { uint64_t count; bool bank; uint8_t port, value; };

class Board : public snd::SoundBoard {
public:
    using SoundBoard::SoundBoard;
    bool logging = false;
    std::vector<Write> writes;
    void write(uint32_t addr, uint16_t data) override {
        SoundBoard::write(addr, data);
        if (!logging) return;
        if (addr == 0xc50000) writes.push_back({instructions(), true, 0, uint8_t(data & 3)});
        else if (addr >= 0xc40001 && addr <= 0xc40005 && (addr & 1)) writes.push_back({instructions(), false, uint8_t((addr - 0xc40001) / 2), uint8_t(data)});
    }
};

// MultiPCM slot numbers in the register select: 0..27 skip every eighth value (7, 15, 23).
int slot_of(uint8_t value) { value &= 31; return (value & 7) == 7 ? -1 : value - value / 8; }
uint8_t select_of(unsigned slot) { return uint8_t(slot + slot / 7); }

std::vector<uint8_t> render(const Sound &sound, const Capture &c) {
    Board board(sound.program, sound.pcm1, sound.pcm2, snd::SoundBoard::kCycles);
    const uint8_t boot[] = {0xf8, 0xf8, 0xff};
    const uint8_t setup[] = {0xbe, 0x14, 0x1f, 0xbe, 0x16, 0x02, 0xbe, 0x1b, 0x06, 0xbe, 0x1c, 0x03, 0xbe, 0x1d, 0x01,
                             0xbe, 0x1e, 0x02, 0xbe, 0x1f, 0x05, 0xbe, 0x36, 0x09, 0xbe, 0x17, 0x00, 0xbe, 0x18, 0x04,
                             0xbe, 0x35, 0x00, 0xbe, 0x34, 0x00, 0xbe, 0x17, 0x00, 0xbe, 0x19, 0x00};
    auto run = [&](double seconds) {
        for (; seconds > 0; seconds -= 0.05) { board.advance(std::min(seconds, 0.05)); board.take_fm(); board.take_pcm(); }
    };
    run(1.0);
    board.send(boot, sizeof boot); run(0.5);
    board.send(setup, sizeof setup); run(0.5);
    run(c.delay / kRate);
    const uint8_t command[] = {0xae, 0x10, uint8_t(c.command)};
    const uint64_t sent = board.instructions();
    board.logging = true;
    board.send(command, sizeof command);
    run((double(c.total) - double(c.origin)) / kRate + 0.01);
    board.logging = false;

    // Samples keyed on (the sample ROM's header table, with the bank for the upper MiB) and their extents.
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    {
        uint8_t number[kSlots] = {}, high[kSlots] = {};
        int slot = -1; unsigned reg = 0, bank = 0;
        for (const Write &w : board.writes) {
            if (w.bank) { bank = w.value; continue; }
            if (w.port == 1) slot = slot_of(w.value);
            else if (w.port == 2) reg = w.value;
            else if (slot >= 0) {
                if (reg == 1) number[slot] = w.value;
                else if (reg == 2) high[slot] = w.value & 1;
                else if (reg == 4 && (w.value & 0x80)) {
                    const uint8_t *h = sound.pcm1.data() + 12 * (number[slot] | high[slot] << 8);
                    uint32_t start = (uint32_t(h[0]) << 16 | uint32_t(h[1]) << 8 | h[2]) & 0x3fffff;
                    const uint32_t frames = 0x10000u - (uint32_t(h[5]) << 8 | h[6]);
                    if (start >= 0x100000) start = (start & 0xfffff) + bank * 0x100000;
                    if (start < sound.pcm1.size()) ranges.push_back({start, std::min<uint32_t>(start + frames, uint32_t(sound.pcm1.size()))});
                }
            }
        }
    }
    constexpr uint32_t kHeaders = 512 * 12;
    ranges.push_back({0, kHeaders});
    std::sort(ranges.begin(), ranges.end());
    std::vector<std::pair<uint32_t, uint32_t>> blocks;
    for (auto r : ranges) {
        if (!blocks.empty() && r.first <= blocks.back().second) blocks.back().second = std::max(blocks.back().second, r.second);
        else blocks.push_back(r);
    }

    std::vector<uint8_t> vgm(0x8c, 0);
    std::memcpy(vgm.data(), "Vgm ", 4);
    set32(vgm, 0x08, 0x161);
    set32(vgm, 0x34, 0x8c - 0x34);
    set32(vgm, 0x88, kClock);
    for (auto [from, to] : blocks) {
        vgm.push_back(0x67); vgm.push_back(0x66); vgm.push_back(0x89);
        put32(vgm, to - from + 8); put32(vgm, uint32_t(sound.pcm1.size())); put32(vgm, from);
        vgm.insert(vgm.end(), sound.pcm1.begin() + from, sound.pcm1.begin() + to);
    }
    uint64_t now = 0;
    size_t loop_at = 0;
    auto wait_to = [&](uint64_t t) {
        while (now < t) {
            if (c.loop && !loop_at && now == c.loop) loop_at = vgm.size();
            uint64_t step = std::min<uint64_t>(t - now, 65535);
            if (c.loop && !loop_at && now < c.loop) step = std::min<uint64_t>(step, c.loop - now);
            vgm.push_back(0x61); put16(vgm, uint16_t(step)); now += step;
        }
        if (c.loop && !loop_at && now == c.loop) loop_at = vgm.size();
    };
    for (const Write &w : board.writes) {
        const double since = double(w.count - sent) * kRate / double(board.ips());
        const int64_t at = std::max<int64_t>(0, c.origin + std::llround(since));
        if (at >= int64_t(c.total)) break;
        wait_to(uint64_t(at));
        if (w.bank) { vgm.push_back(0xc3); vgm.push_back(3); vgm.push_back(uint8_t(w.value * 16)); vgm.push_back(0); continue; }
        uint8_t value = w.value;
        if (w.port == 1) {
            const int slot = slot_of(value);
            if (slot >= 0) value = select_of((unsigned(slot) + c.rotate) % kSlots);
        }
        vgm.push_back(0xb5); vgm.push_back(w.port); vgm.push_back(value);
    }
    wait_to(c.total);
    vgm.push_back(0x66);
    set32(vgm, 0x04, uint32_t(vgm.size() - 4));
    set32(vgm, 0x18, c.total);
    if (loop_at) { set32(vgm, 0x1c, uint32_t(loop_at - 0x1c)); set32(vgm, 0x20, c.total - c.loop); }
    return vgm;
}

void write_file(const std::string &path, const std::vector<uint8_t> &data) {
    std::FILE *f = std::fopen(path.c_str(), "wb");
    if (!f || std::fwrite(data.data(), 1, data.size(), f) != data.size() || std::fclose(f)) {
        std::fprintf(stderr, "cannot write %s\n", path.c_str()); std::exit(2);
    }
}

// CAPTURE.tsv: track, command (hex), delay, rotate, origin, total, loop, title; '#' lines are comments.
std::vector<Capture> read_capture(const char *path) {
    std::FILE *f = std::fopen(path, "r");
    if (!f) { std::fprintf(stderr, "cannot read %s\n", path); std::exit(2); }
    std::vector<Capture> out;
    char line[1024];
    while (std::fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        line[std::strcspn(line, "\r\n")] = 0;
        std::vector<std::string> field;
        for (char *p = line;;) {
            char *tab = std::strchr(p, '\t');
            field.emplace_back(p, tab ? size_t(tab - p) : std::strlen(p));
            if (!tab) break;
            p = tab + 1;
        }
        if (field.size() != 8) { std::fprintf(stderr, "%s: bad line: %s\n", path, line); std::exit(2); }
        out.push_back({field[0], field[7], unsigned(std::strtoul(field[1].c_str(), nullptr, 16)), std::atof(field[2].c_str()),
                       unsigned(std::atoi(field[3].c_str())), std::atoll(field[4].c_str()), uint32_t(std::atol(field[5].c_str())),
                       uint32_t(std::atol(field[6].c_str()))});
    }
    std::fclose(f);
    return out;
}
} // namespace

int main(int argc, char **argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: render_music SOUND_DIR CAPTURE.tsv OUT_DIR\n"
                             "       render_music SOUND_DIR - OUT.vgm COMMAND DELAY ROTATE ORIGIN TOTAL [LOOP]\n");
        return 2;
    }
    const std::string dir = argv[1];
    const Sound sound{read_file(dir + "/sound_program.bin", 0x40000), read_file(dir + "/pcm1.bin", 0x400000),
                      read_file(dir + "/pcm2.bin", 0x400000)};
    if (!std::strcmp(argv[2], "-")) {
        if (argc != 9 && argc != 10) return 2;
        const Capture c{"", "", unsigned(std::strtoul(argv[4], nullptr, 16)), std::atof(argv[5]), unsigned(std::atoi(argv[6])),
                        std::atoll(argv[7]), uint32_t(std::atol(argv[8])), argc == 10 ? uint32_t(std::atol(argv[9])) : 0};
        write_file(argv[3], render(sound, c));
        return 0;
    }
    const std::vector<Capture> captures = read_capture(argv[2]);
    for (const Capture &c : captures) {
        write_file(std::string(argv[3]) + "/" + c.track.substr(1) + " " + c.title + ".vgm", render(sound, c));
        std::printf("%s ae10%02x %s\n", c.track.c_str(), c.command, c.title.c_str());
    }
    return 0;
}
