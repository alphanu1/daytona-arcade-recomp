// Guest memory is little-endian bytes, as the i960 and MAME see it: work RAM,
// texture RAM, the ROM images and every byte array the bus maps. These read
// and write its 16- and 32-bit words on any host. On a little-endian host
// (the desktop, Android, iOS, the Vita, the Dreamcast) each is the plain
// memcpy that was there before, one load or store; on a big-endian one (the
// Xbox 360's PowerPC) the same load or store with the bytes swapped, which
// GCC emits as one lwbrx / lhbrx / stwbrx / sthbrx.
//
// Words the runtime keeps for itself (registers, the TGP's buffer RAM and
// tables, the geometrizer's ROM words) are host order and need none of this;
// they are converted once where they are made from guest bytes (le_words).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define M2_BIG_ENDIAN 1
#else
#define M2_BIG_ENDIAN 0
#endif

namespace rt {

constexpr bool kBigEndianHost = M2_BIG_ENDIAN != 0;

inline uint16_t host_le16(uint16_t v) {
#if M2_BIG_ENDIAN
    return __builtin_bswap16(v);
#else
    return v;
#endif
}
inline uint32_t host_le32(uint32_t v) {
#if M2_BIG_ENDIAN
    return __builtin_bswap32(v);
#else
    return v;
#endif
}

inline uint16_t load_le16(const void *p) { uint16_t v; std::memcpy(&v, p, 2); return host_le16(v); }
inline uint32_t load_le32(const void *p) { uint32_t v; std::memcpy(&v, p, 4); return host_le32(v); }
inline void store_le16(void *p, uint16_t v) { v = host_le16(v); std::memcpy(p, &v, 2); }
inline void store_le32(void *p, uint32_t v) { v = host_le32(v); std::memcpy(p, &v, 4); }

// Word i of a little-endian word array kept as host uint32_t storage (texture
// RAM as the rasterizer reads it): the word itself on a little-endian host.
inline uint32_t le_word(const uint32_t *words, size_t i) { return host_le32(words[i]); }

// Host-order words from little-endian bytes (whole words; a tail is dropped).
inline std::vector<uint32_t> le_words(const uint8_t *bytes, size_t size) {
    std::vector<uint32_t> w(size / 4);
    std::memcpy(w.data(), bytes, w.size() * 4);
#if M2_BIG_ENDIAN
    for (auto &v : w) v = __builtin_bswap32(v);
#endif
    return w;
}
// The same in place, for word arrays filled straight from guest bytes.
inline void le_to_host(uint32_t *w, size_t n) {
#if M2_BIG_ENDIAN
    for (size_t i = 0; i < n; ++i) w[i] = __builtin_bswap32(w[i]);
#else
    (void)w, (void)n;
#endif
}
inline void le_to_host(uint16_t *w, size_t n) {
#if M2_BIG_ENDIAN
    for (size_t i = 0; i < n; ++i) w[i] = __builtin_bswap16(w[i]);
#else
    (void)w, (void)n;
#endif
}

} // namespace rt
