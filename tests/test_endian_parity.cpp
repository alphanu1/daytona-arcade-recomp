// The runtime's results do not depend on the host's byte order. The board is
// driven without a ROM set, from images and inputs made by a fixed
// pseudo-random sequence: bus reads and writes of every width over each
// memory region, register frames spilled to and filled from work RAM, the TGP
// tables and the geometrizer's ROM words as decoded, and a frame drawn by the
// CPU renderer from textured and flat polygons over random tile, character,
// palette, colour translation, luma and texture RAM.
//
// It checks what it can on its own (each decoded word against the image's
// little-endian bytes; byte and word views of one write agreeing) and prints
// a hash of everything it saw. The hash is the same on every host only if the
// runtime is byte-order neutral: the Xbox 360 workflow runs this test on the
// PC and as big-endian PowerPC under qemu and compares the two lines
// (platform/xbox360/README.md, "Big-endian tests"). No game code runs: the
// TGP's generated program is stubbed below, and never booted.
#include <array>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include "compat/bit_cast.h"
#define private public
#include "runtime/m2_board.h"
#include "runtime/m2_tgp_board.h"
#undef private
#include "runtime/cpu.h"
#include "runtime/byte_order.h"
#include "runtime/gen_support.h"
#include "runtime/lockstep.h"
#include "runtime/tgp.h"

// The TGP program is generated from the ROM set; this test never uploads one,
// so the board never boots it.
namespace rt::tgpgen {
void run(Tgp &, uint64_t) { std::fprintf(stderr, "endian_parity: the TGP ran\n"); std::exit(1); }
const uint32_t program_crc32 = 0;
const uint32_t program_words = 0xffffffffu;
} // namespace rt::tgpgen

namespace {
int failures = 0;
void check(bool ok, const char *what, uint64_t detail = 0) {
    if (ok) return;
    if (++failures <= 20) std::fprintf(stderr, "endian_parity: %s (%" PRIx64 ")\n", what, detail);
}

struct Rng {
    uint64_t s;
    uint32_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return uint32_t(s >> 16);
    }
    uint32_t below(uint32_t n) { return next() % n; }
};

struct Hash {
    uint64_t h = 0xcbf29ce484222325ull;
    void add(uint64_t v, int bytes = 8) {
        for (int i = 0; i < bytes; ++i) h = (h ^ ((v >> (8 * i)) & 0xff)) * 0x100000001b3ull;
    }
};

std::vector<uint8_t> random_bytes(Rng &r, size_t n) {
    std::vector<uint8_t> v(n);
    for (auto &b : v) b = uint8_t(r.next());
    return v;
}
uint32_t le32_at(const std::vector<uint8_t> &b, size_t o) {
    return uint32_t(b[o]) | uint32_t(b[o + 1]) << 8 | uint32_t(b[o + 2]) << 16 | uint32_t(b[o + 3]) << 24;
}

// Writable regions (start, bytes) and read-only ones, as m2_board.cpp maps them.
struct Region { uint32_t start, bytes; bool writable; };
constexpr Region kRegions[] = {
    {0x00000000, 0x200000, false},  // program ROM
    {0x00200000, 0x20000, true},    // RAM
    {0x00500000, 0x100000, true},   // work RAM
    {0x00e00000, 0x1000, true},     // CPU control
    {0x01000000, 0x10000, true},    // tile RAM
    {0x01080000, 0x80000, true},    // character RAM
    {0x01800000, 0x4000, true},     // palette
    {0x01810000, 0xc000, true},     // colour translation
    {0x01a00000, 0x4000, true},     // communication RAM
    {0x01d00000, 0x4000, true},     // backup RAM
    {0x02000000, 0x2000000, false}, // main data ROM
    {0x11600000, 0x100000, true},   // frame buffers
    {0x12800000, 0x20000, true},    // luma RAM
};

void bus_traffic(rt::M2Board &board, Rng &r, Hash &hash) {
    for (int n = 0; n < 400000; ++n) {
        const Region &g = kRegions[r.below(std::size(kRegions))];
        const int width = 1 << r.below(3);
        const uint32_t addr = g.start + (r.below(g.bytes) & ~uint32_t(width - 1));
        const bool write = g.writable && (r.next() & 1);
        const uint32_t data = r.next();
        if (write) {
            if (width == 1) board.write_byte(addr, uint8_t(data));
            else if (width == 2) board.write_word(addr, uint16_t(data));
            else board.write_dword(addr, data);
            // Each width reads back what was written, and the bytes are the
            // little-endian bytes of the word.
            if (width == 4) {
                check(board.read_dword(addr) == data, "dword read back", addr);
                for (int b = 0; b < 4; ++b)
                    check(board.read_byte(addr + uint32_t(b)) == uint8_t(data >> (8 * b)), "byte of a dword", addr);
                check(board.read_word(addr + 2) == uint16_t(data >> 16), "high word of a dword", addr);
            } else if (width == 2) {
                check(board.read_word(addr) == uint16_t(data), "word read back", addr);
                check(board.read_byte(addr + 1) == uint8_t(data >> 8), "high byte of a word", addr);
            }
        } else {
            uint32_t v;
            if (width == 1) v = board.read_byte(addr);
            else if (width == 2) v = board.read_word(addr);
            else v = board.read_dword(addr);
            hash.add(v, width);
        }
    }
    // Instruction fetch reads ROM as little-endian words.
    for (uint32_t a = 0; a < 0x200000; a += 0x1004) hash.add(board.fetch(a), 4);
}

// Texture RAM takes 16 bits of each 32-bit write (m2_board.cpp, tex_write).
void texture_traffic(rt::M2Board &board, Rng &r) {
    for (uint32_t sheet : {0x12000000u, 0x12400000u})
        for (uint32_t o = 0; o < 0x200000; o += 4) board.write_dword(sheet + o, r.next());
}

// Register frames past the four-entry cache go to work RAM and come back.
void frame_traffic(rt::Cpu &cpu, rt::M2Board &board, Rng &r, Hash &hash) {
    cpu.m_rcache_pos = 0;
    cpu.m_r[rt::I960_FP] = 0x00540000;
    cpu.m_r[rt::I960_SP] = 0x00540040;
    for (int depth = 0; depth < 12; ++depth) {
        for (int i = 3; i < 16; ++i) cpu.m_r[i] = r.next();
        cpu.do_call(0x1000u + uint32_t(depth) * 4, 0, 0);
    }
    for (uint32_t a = 0x00540000; a < 0x00540000 + 12 * 64; a += 4) hash.add(board.read_dword(a), 4);
    for (int depth = 0; depth < 12; ++depth) {
        cpu.do_ret_0();
        for (int i = 0; i < 16; ++i) hash.add(cpu.m_r[i], 4);
    }
}

#ifdef M2_FAST_GEN
// The generated code's direct work-RAM accesses (gen::wram_*) and the bus agree.
void wram_traffic(rt::Cpu &cpu, rt::M2Board &board, Rng &r, Hash &hash) {
    for (int n = 0; n < 20000; ++n) {
        const uint32_t o = r.below(0x100000) & ~3u, v = r.next();
        gen::wram_w32(cpu, o, v);
        check(board.read_dword(0x00500000 + o) == v, "wram_w32 through the bus", o);
        board.write_word(0x00500000 + (o ^ 2), uint16_t(v >> 7));
        check(gen::wram_r16(cpu, o ^ 2) == uint16_t(v >> 7), "wram_r16 of a bus write", o);
        gen::wram_w16(cpu, o, uint16_t(v));
        hash.add(gen::wram_r32(cpu, o), 4);
        hash.add(board.read_byte(0x00500000 + o + 1), 1);
    }
}
#endif

void decoded_words(rt::M2Board &board, const rt::M2Board::Images &images, Hash &hash) {
    const auto &geo = *board.geo_;
    for (size_t i = 0; i < geo.polygon_rom_.size(); i += 97) {
        check(geo.polygon_rom_[i] == le32_at(images.polygons, i * 4), "polygon ROM word", i);
        hash.add(geo.polygon_rom_[i], 4);
    }
    for (size_t i = 0; i < geo.texture_rom_.size(); i += 89) {
        const uint16_t want = uint16_t(images.textures[i * 2] | images.textures[i * 2 + 1] << 8);
        check(geo.texture_rom_[i] == want, "texture ROM word", i);
        hash.add(geo.texture_rom_[i], 2);
    }
    const auto &tgp = board.tgp_;
    for (size_t i = 0; i < tgp.tables_.size(); i += 13) {
        check(tgp.tables_[i] == le32_at(images.copro_tables, i * 4), "TGP table word", i);
        hash.add(tgp.tables_[i], 4);
    }
    for (size_t i = 0; i < tgp.copro_data_.size(); i += 1021)
        check(tgp.copro_data_[i] == le32_at(images.copro_data, i * 4), "copro data word", i);
}

float rnd(Rng &r, float lo, float hi) { return lo + (hi - lo) * float(r.below(1u << 20)) / float(1u << 20); }

// Polygons as the geometrizer leaves them for the renderer: in view space,
// x and y over z, the renderer projecting them (raster.cpp).
void polygons(rt::M2Board &board, Rng &r) {
    auto &polys = board.geo_->polys;
    polys.clear();
    for (int n = 0; n < 300; ++n) {
        rt::GeoPoly p;
        p.z = uint16_t(r.next());
        // Textured (renderers 2, 3) more often than flat; any sheet, size, wrap and mirror.
        p.texheader[0] = uint16_t((r.next() & 0x1fff) | ((r.below(4) == 0 ? 0u : 2u + r.below(2)) << 13) |
                                  ((r.next() & 1) << 15));
        p.texheader[1] = uint16_t(r.next());
        p.texheader[2] = uint16_t(r.next());
        p.texheader[3] = uint16_t(r.next());
        p.luma = uint8_t(r.next());
        p.texlod = int32_t(r.below(64));
        p.viewport[0] = 0; p.viewport[1] = 0; p.viewport[2] = 495; p.viewport[3] = 383;
        p.center[0] = int16_t(248); p.center[1] = int16_t(192);
        p.num_vertices = uint8_t(3 + r.below(6));
        const float z = rnd(r, 1.0f, 200.0f), cx = rnd(r, -150.0f, 150.0f), cy = rnd(r, -120.0f, 120.0f);
        for (int i = 0; i < p.num_vertices; ++i) {
            const float a = 6.2831853f * float(i) / float(p.num_vertices);
            const float radius = rnd(r, 20.0f, 160.0f);
            p.v[i].x = (cx + radius * (a < 3.1415926f ? 1.0f - a / 1.5707963f : a / 1.5707963f - 3.0f)) * z / 100.0f;
            p.v[i].y = (cy + radius * (a < 3.1415926f ? 1.0f : -1.0f) * 0.5f) * z / 100.0f;
            p.v[i].p[0] = z;
            p.v[i].p[1] = rnd(r, -4096.0f, 4096.0f);
            p.v[i].p[2] = rnd(r, -4096.0f, 4096.0f);
        }
        polys.push_back(p);
    }
}
} // namespace

int main() {
    Rng r{0x9e3779b97f4a7c15ull};
    rt::M2Board::Images images;
    images.program = random_bytes(r, 0x200000);
    images.main_data = random_bytes(r, 0x2000000);
    images.copro_tables = random_bytes(r, 0x40000);
    images.copro_data = random_bytes(r, 0x800000);
    images.polygons = random_bytes(r, 0x100000);
    images.textures = random_bytes(r, 0x100000);
    const auto copy = images;
    Hash hash;
    try {
        auto board = std::make_unique<rt::M2Board>(std::move(images));
        rt::Cpu cpu(board.get());
        rt::Lockstep ls(cpu);
        board->attach(cpu, ls);
        decoded_words(*board, copy, hash);
        bus_traffic(*board, r, hash);
        frame_traffic(cpu, *board, r, hash);
#ifdef M2_FAST_GEN
        wram_traffic(cpu, *board, r, hash);
#endif
        texture_traffic(*board, r);
        // Tile RAM's layer registers in range: layers on, as the game sets them.
        for (uint32_t o = 0x5000; o < 0x5010; o += 2) board->write_word(0x01000000 + o, uint16_t(r.next() & 0x0fff));
        Hash screen;
        for (int frame = 0; frame < 3; ++frame) {
            polygons(*board, r);
            board->vblank_end();
            const auto &pixels = board->video().screen();
            for (uint32_t p : pixels) screen.add(p, 4);
            uint32_t lit = 0;
            for (uint32_t p : pixels) lit += (p & 0xffffff) != 0;
            check(lit > pixels.size() / 20, "the frame drew little", lit);
        }
        hash.add(screen.h);
        std::printf("endian_parity: screen %016" PRIx64 "\n", screen.h);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "endian_parity: %s\n", e.what());
        return 1;
    }
    std::printf("endian_parity: %s-endian host, hash %016" PRIx64 "\n", rt::kBigEndianHost ? "big" : "little", hash.h);
    if (failures) std::fprintf(stderr, "endian_parity: %d failures\n", failures);
    return failures ? 1 : 0;
}
