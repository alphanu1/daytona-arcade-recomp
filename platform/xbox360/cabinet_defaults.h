// The settings EEPROM a new Revision A install starts from (main.cpp, when
// save/daytona/ has none): the game's own factory settings with GAME SYSTEM >
// LINK ID: SINGLE, CABINET: UPLIGHT and COUNTRY: USA, as test mode writes
// them. The factory settings are LINK ID: MASTER, CABINET: TWIN, COUNTRY: JPN;
// MASTER waits for a linked cabinet at NETWORK CHECKING.
//
// The I/O board EEPROM's 128 bytes as the game lays them out: "SEGA" and a
// version, then a CRC-16 (CCITT polynomial 0x1021, initial 0, not reflected:
// XMODEM's) of bytes 10 to 127, little-endian, at 8; the link ID at 11 (0
// single, 1 master), the cabinet at 26 (1 twin, 2 upright), the country at
// 27 (0 USA, 1 JPN, 2 export), and at 124 a count of the changes test mode
// saved. Found by comparing the factory EEPROM with ones test mode saved; the
// game accepts this one (m2run --nvram with only this file, race_basic.txt:
// no NETWORK CHECKING, the race in miles per hour).
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace x360 {

constexpr size_t kEepromBytes = 128;

inline uint16_t eeprom_crc(const uint8_t *eeprom) {
    uint16_t crc = 0;
    for (size_t i = 10; i < kEepromBytes; ++i) {
        crc ^= uint16_t(eeprom[i] << 8);
        for (int bit = 0; bit < 8; ++bit) crc = uint16_t(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
    }
    return crc;
}

// Writes the single-cabinet settings into eeprom.
inline void single_cabinet_eeprom(std::array<uint8_t, kEepromBytes> &eeprom) {
    eeprom.fill(0);
    static const uint8_t header[] = {'S', 'E', 'G', 'A', 0x40, 0x82, 0x02, 0x00};
    for (size_t i = 0; i < sizeof header; ++i) eeprom[i] = header[i];
    // The factory settings' other bytes (difficulty, sound, game mode, rival arrow, coin settings...).
    static const struct { uint8_t at, value; } factory[] = {
        {17, 1}, {18, 1}, {19, 1}, {21, 1}, {22, 1}, {27, 1}, {32, 1},
        {48, 2}, {49, 2}, {50, 0x14}, {51, 0x1c}, {53, 1}, {55, 1}, {56, 4}, {57, 1},
    };
    for (const auto &f : factory) eeprom[f.at] = f.value;
    eeprom[11] = 0;   // LINK ID: SINGLE (factory 1, MASTER)
    eeprom[26] = 2;   // CABINET: UPLIGHT (factory 1, TWIN)
    eeprom[27] = 0;   // COUNTRY: USA (factory 1, JPN)
    eeprom[124] = 3;  // as test mode leaves it after those three changes (factory 1)
    const uint16_t crc = eeprom_crc(eeprom.data());
    eeprom[8] = uint8_t(crc);
    eeprom[9] = uint8_t(crc >> 8);
}

} // namespace x360
