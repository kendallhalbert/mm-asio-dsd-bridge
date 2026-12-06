#pragma once

// Decodes what the pump wrote into ASIO buffers back into DSD bytes, so tests
// compare against the .dsf the output came from instead of re-deriving the packer.

#include "common/bit_reverse.hpp"
#include "host/dsd_packer.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mmb_test {

using OutputBuffers = std::vector<std::vector<std::uint8_t>>;  // [channel][bytes]

struct DecodedUnit {
    std::uint8_t marker = 0;  // DoP marker; 0 for native units
    std::uint8_t hi = 0;      // native byte, or the older DoP byte (oldest sample in bit 7)
    std::uint8_t lo = 0;      // the newer DoP byte
};

inline std::vector<DecodedUnit> DecodeUnits(mmb::host::OutputKind kind, const std::vector<std::uint8_t>& bytes) {
    using mmb::host::OutputKind;
    const std::size_t stride = mmb::host::OutputBytesPerUnit(kind);
    std::vector<DecodedUnit> units(bytes.size() / stride);
    for (std::size_t index = 0; index < units.size(); ++index) {
        const std::uint8_t* in = bytes.data() + index * stride;
        DecodedUnit& unit = units[index];
        switch (kind) {
        case OutputKind::NativeLSB1:
        case OutputKind::NativeMSB1:
            unit.hi = in[0];
            break;
        case OutputKind::DoPInt32LSB:
            unit.marker = in[3];
            unit.hi = in[2];
            unit.lo = in[1];
            break;
        case OutputKind::DoPInt24LSB:
            unit.marker = in[2];
            unit.hi = in[1];
            unit.lo = in[0];
            break;
        case OutputKind::DoPInt32MSB:
            unit.marker = in[0];
            unit.hi = in[1];
            unit.lo = in[2];
            break;
        case OutputKind::DoPInt24MSB:
            unit.marker = in[0];
            unit.hi = in[1];
            unit.lo = in[2];
            break;
        }
    }
    return units;
}

// The audio in `bytes`, silence dropped, in the byte order of the source .dsf.
// The tests' pattern never contains 0x69 or 0x96, so any unit whose first
// DSD byte is 0x69 is silence in either bit order.
inline std::vector<std::uint8_t> ExtractAudio(mmb::host::OutputKind kind, unsigned source_bits_per_sample,
                                              const std::vector<std::uint8_t>& bytes) {
    using mmb::host::OutputKind;
    std::vector<std::uint8_t> audio;
    const bool source_lsb_first = source_bits_per_sample == 1;
    for (const DecodedUnit& unit : DecodeUnits(kind, bytes)) {
        if (unit.hi == 0x69) {
            continue;
        }
        if (!mmb::host::IsDoP(kind)) {
            const bool reversed = (kind == OutputKind::NativeLSB1) ? !source_lsb_first : source_lsb_first;
            audio.push_back(reversed ? mmb::kBitRev[unit.hi] : unit.hi);
        } else {
            audio.push_back(source_lsb_first ? mmb::kBitRev[unit.hi] : unit.hi);
            audio.push_back(source_lsb_first ? mmb::kBitRev[unit.lo] : unit.lo);
        }
    }
    return audio;
}

}  // namespace mmb_test
