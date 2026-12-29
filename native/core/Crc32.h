#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <span>

namespace fp {
// IEEE CRC-32, little-endian Windows. Slicing by eight uses 8 KiB of read-only tables.
inline uint32_t updateCrc32(uint32_t crc, std::span<const uint8_t> data) noexcept {
    static constexpr auto table = [] {
        std::array<std::array<uint32_t, 256>, 8> t{};
        for (unsigned i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (auto& row : t) {
                for (int bit = 0; bit < 8; ++bit) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
                row[i] = c;
            }
        }
        return t;
    }();
    while (data.size() >= 8) {
        uint32_t a, b;
        std::memcpy(&a, data.data(), 4);
        std::memcpy(&b, data.data() + 4, 4);
        a ^= crc;
        crc = table[7][a & 255] ^ table[6][(a >> 8) & 255] ^
              table[5][(a >> 16) & 255] ^ table[4][a >> 24] ^
              table[3][b & 255] ^ table[2][(b >> 8) & 255] ^
              table[1][(b >> 16) & 255] ^ table[0][b >> 24];
        data = data.subspan(8);
    }
    if (data.size() >= 4) {
        uint32_t word;
        std::memcpy(&word, data.data(), sizeof(word));
        crc ^= word;
        crc = table[3][crc & 255] ^ table[2][(crc >> 8) & 255] ^
              table[1][(crc >> 16) & 255] ^ table[0][crc >> 24];
        data = data.subspan(4);
    }
    for (const auto byte : data) crc = table[0][(crc ^ byte) & 255] ^ (crc >> 8);
    return crc;
}
} // namespace fp
