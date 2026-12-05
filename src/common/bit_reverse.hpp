#pragma once

#include <array>
#include <cstdint>

namespace mmb {

constexpr std::array<std::uint8_t, 256> MakeBitReverseTable() noexcept {
    std::array<std::uint8_t, 256> table{};
    for (int value = 0; value < 256; ++value) {
        std::uint8_t bits = static_cast<std::uint8_t>(value);
        std::uint8_t reversed = 0;
        for (int bit = 0; bit < 8; ++bit) {
            reversed = static_cast<std::uint8_t>((reversed << 1) | (bits & 0x01));
            bits = static_cast<std::uint8_t>(bits >> 1);
        }
        table[static_cast<std::size_t>(value)] = reversed;
    }
    return table;
}

// kBitRev[b] is b with its eight bits in the opposite order. A .dsf byte with
// bits_per_sample == 1 holds the oldest DSD sample in bit 0; ASIOSTDSDInt8MSB1
// and DoP v1.1 want it in bit 7, so those paths run every byte through this table.
inline constexpr std::array<std::uint8_t, 256> kBitRev = MakeBitReverseTable();

// DSD silence: 01101001, a 50% duty cycle. Its reversal 0x96 is also balanced.
inline constexpr std::uint8_t kDsdSilence = 0x69;

static_assert(kBitRev[0x00] == 0x00);
static_assert(kBitRev[0xFF] == 0xFF);
static_assert(kBitRev[0x01] == 0x80);
static_assert(kBitRev[0x80] == 0x01);
static_assert(kBitRev[0xF0] == 0x0F);
static_assert(kBitRev[kDsdSilence] == 0x96);

}  // namespace mmb
