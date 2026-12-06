#include "host/dsd_packer.hpp"

#include "common/bit_reverse.hpp"

namespace mmb::host {
namespace {

// Writes one DoP sample: marker, then the older and the newer 8 DSD samples.
inline void StoreDoP(OutputKind kind, std::uint8_t* out, std::uint8_t marker, std::uint8_t hi,
                     std::uint8_t lo) noexcept {
    switch (kind) {
    case OutputKind::DoPInt32LSB:  // little-endian 0xMMHHLL00
        out[0] = 0x00;
        out[1] = lo;
        out[2] = hi;
        out[3] = marker;
        break;
    case OutputKind::DoPInt24LSB:  // little-endian 0xMMHHLL
        out[0] = lo;
        out[1] = hi;
        out[2] = marker;
        break;
    case OutputKind::DoPInt32MSB:  // big-endian 0xMMHHLL00
        out[0] = marker;
        out[1] = hi;
        out[2] = lo;
        out[3] = 0x00;
        break;
    case OutputKind::DoPInt24MSB:  // big-endian 0xMMHHLL
        out[0] = marker;
        out[1] = hi;
        out[2] = lo;
        break;
    case OutputKind::NativeLSB1:
    case OutputKind::NativeMSB1:
        break;
    }
}

}  // namespace

void PackUnits(OutputKind kind, unsigned source_bits_per_sample, const std::uint8_t* src, std::size_t units,
               std::uint8_t* dst, std::uint32_t first_frame_phase) noexcept {
    const bool source_lsb_first = source_bits_per_sample == 1;

    switch (kind) {
    case OutputKind::NativeLSB1:
    case OutputKind::NativeMSB1: {
        // The driver wants the oldest sample in bit 0 (LSB1) or bit 7 (MSB1).
        const bool reverse = (kind == OutputKind::NativeLSB1) ? !source_lsb_first : source_lsb_first;
        if (reverse) {
            for (std::size_t index = 0; index < units; ++index) {
                dst[index] = kBitRev[src[index]];
            }
        } else {
            for (std::size_t index = 0; index < units; ++index) {
                dst[index] = src[index];
            }
        }
        return;
    }
    case OutputKind::DoPInt32LSB:
    case OutputKind::DoPInt24LSB:
    case OutputKind::DoPInt32MSB:
    case OutputKind::DoPInt24MSB:
        break;
    }

    // DoP carries the oldest DSD sample in bit 15, so a LSB-first source is
    // reversed. The older byte of each pair goes in the higher payload byte.
    const std::size_t stride = OutputBytesPerUnit(kind);
    for (std::size_t frame = 0; frame < units; ++frame) {
        const std::uint8_t b0 = src[frame * 2];
        const std::uint8_t b1 = src[frame * 2 + 1];
        const std::uint8_t hi = source_lsb_first ? kBitRev[b0] : b0;
        const std::uint8_t lo = source_lsb_first ? kBitRev[b1] : b1;
        StoreDoP(kind, dst + frame * stride, DoPMarker(first_frame_phase + static_cast<std::uint32_t>(frame)), hi, lo);
    }
}

void FillSilence(OutputKind kind, std::uint8_t* dst, std::size_t units, std::uint32_t first_frame_phase) noexcept {
    if (!IsDoP(kind)) {
        for (std::size_t index = 0; index < units; ++index) {
            dst[index] = kDsdSilence;
        }
        return;
    }
    const std::size_t stride = OutputBytesPerUnit(kind);
    for (std::size_t frame = 0; frame < units; ++frame) {
        StoreDoP(kind, dst + frame * stride, DoPMarker(first_frame_phase + static_cast<std::uint32_t>(frame)),
                 kDsdSilence, kDsdSilence);
    }
}

}  // namespace mmb::host
