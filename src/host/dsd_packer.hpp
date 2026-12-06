#pragma once

// Converts DSD bytes from a .dsf file into the buffers an ASIO driver expects.
// Pure functions: no ASIO, COM or Win32 dependency, so every byte is testable.
//
// Source bytes
//   .dsf bits_per_sample == 1: LSB-first, the oldest DSD sample is in bit 0.
//   .dsf bits_per_sample == 8: MSB-first, the oldest DSD sample is in bit 7.
//
// Output units (one "unit" is the smallest step a driver buffer advances)
//   Native DSD: one unit is one byte per channel (8 DSD samples).
//   DoP:        one unit is one PCM frame per channel, which carries 2 source
//               bytes (16 DSD samples) behind an alternating 0x05 / 0xFA marker.
// docs/asio_dop_spec.md sections 3.3 and 4.2.

#include <cstddef>
#include <cstdint>

namespace mmb::host {

enum class OutputKind {
    NativeLSB1,   // ASIOSTDSDInt8LSB1: oldest sample in bit 0
    NativeMSB1,   // ASIOSTDSDInt8MSB1: oldest sample in bit 7
    DoPInt32LSB,  // ASIOSTInt32LSB, DoP in bits 31..8
    DoPInt24LSB,  // ASIOSTInt24LSB
    DoPInt32MSB,  // ASIOSTInt32MSB
    DoPInt24MSB,  // ASIOSTInt24MSB
};

constexpr bool IsDoP(OutputKind kind) noexcept {
    return kind != OutputKind::NativeLSB1 && kind != OutputKind::NativeMSB1;
}

// Bytes one unit occupies in the driver's per-channel buffer.
constexpr std::size_t OutputBytesPerUnit(OutputKind kind) noexcept {
    switch (kind) {
    case OutputKind::NativeLSB1:
    case OutputKind::NativeMSB1:
        return 1;
    case OutputKind::DoPInt32LSB:
    case OutputKind::DoPInt32MSB:
        return 4;
    case OutputKind::DoPInt24LSB:
    case OutputKind::DoPInt24MSB:
        return 3;
    }
    return 1;
}

// .dsf bytes per channel one unit consumes.
constexpr std::size_t SourceBytesPerUnit(OutputKind kind) noexcept {
    return IsDoP(kind) ? 2 : 1;
}

// DoP marker for PCM frame number `frame_phase`: 0x05 on even frames, 0xFA on odd.
// The phase must advance by one per frame and be identical for every channel.
constexpr std::uint8_t DoPMarker(std::uint32_t frame_phase) noexcept {
    return (frame_phase & 1u) != 0 ? std::uint8_t{0xFA} : std::uint8_t{0x05};
}

// Packs `units` units of one channel. `src` holds units * SourceBytesPerUnit(kind)
// bytes, `dst` receives units * OutputBytesPerUnit(kind) bytes.
// `source_bits_per_sample` is the .dsf header value, 1 or 8.
// `first_frame_phase` is the DoP marker phase of the first frame; it is ignored
// for native kinds.
void PackUnits(OutputKind kind, unsigned source_bits_per_sample, const std::uint8_t* src, std::size_t units,
               std::uint8_t* dst, std::uint32_t first_frame_phase) noexcept;

// Writes `units` units of DSD silence (0x69). DoP silence keeps the markers
// running, so the DAC stays locked to DSD.
void FillSilence(OutputKind kind, std::uint8_t* dst, std::size_t units, std::uint32_t first_frame_phase) noexcept;

}  // namespace mmb::host
