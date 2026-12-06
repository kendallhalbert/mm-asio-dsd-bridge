#pragma once

// Builds synthetic .dsf files for the host tests, and the matching expected audio.

#include "common/bit_reverse.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "test_support.hpp"

namespace mmb_test {

struct DsfSpec {
    std::uint32_t channels = 2;
    std::uint32_t frequency = 2822400;
    std::uint32_t bits_per_sample = 1;
    std::uint32_t block_size = 4096;
    std::uint64_t bytes_per_channel = 20000;  // valid audio bytes per channel
    std::uint64_t sample_count = 0;           // 0: bytes_per_channel * 8
    std::size_t trailing_bytes = 0;           // junk after the data chunk, like an ID3 tag
};

// The byte at index `index` of channel `channel`. The pattern never produces
// 0x69 (DSD silence) or 0x96 (its bit reversal), so audio and silence can be
// told apart in the output whichever way the bits are ordered.
inline std::uint8_t PatternByte(std::uint32_t channel, std::uint64_t index) {
    std::uint8_t value = static_cast<std::uint8_t>((index * 31u + channel * 97u + 7u) & 0xFFu);
    if (value == 0x69 || value == 0x96) {
        value = static_cast<std::uint8_t>(value + 1);
    }
    return value;
}

inline void PutLe(std::string& out, std::uint64_t value, int bytes) {
    for (int index = 0; index < bytes; ++index) {
        out.push_back(static_cast<char>((value >> (8 * index)) & 0xFFu));
    }
}

// The per-channel audio the header promises: PatternByte for every valid byte.
inline std::vector<std::vector<std::uint8_t>> ExpectedChannels(const DsfSpec& spec) {
    std::vector<std::vector<std::uint8_t>> channels(spec.channels);
    for (std::uint32_t channel = 0; channel < spec.channels; ++channel) {
        channels[channel].resize(static_cast<std::size_t>(spec.bytes_per_channel));
        for (std::uint64_t index = 0; index < spec.bytes_per_channel; ++index) {
            channels[channel][static_cast<std::size_t>(index)] = PatternByte(channel, index);
        }
    }
    return channels;
}

inline std::string BuildDsf(const DsfSpec& spec) {
    const std::uint64_t groups = (spec.bytes_per_channel + spec.block_size - 1) / spec.block_size;
    const std::uint64_t audio_bytes = groups * spec.channels * spec.block_size;
    const std::uint64_t sample_count = spec.sample_count != 0 ? spec.sample_count : spec.bytes_per_channel * 8;

    std::string file;
    file.append("DSD ");
    PutLe(file, 28, 8);
    PutLe(file, 92 + audio_bytes + spec.trailing_bytes, 8);  // total file size
    PutLe(file, 0, 8);                                       // no metadata chunk
    file.append("fmt ");
    PutLe(file, 52, 8);
    PutLe(file, 1, 4);  // format version
    PutLe(file, 0, 4);  // format id: DSD raw
    PutLe(file, spec.channels, 4);  // channel type (informational)
    PutLe(file, spec.channels, 4);
    PutLe(file, spec.frequency, 4);
    PutLe(file, spec.bits_per_sample, 4);
    PutLe(file, sample_count, 8);
    PutLe(file, spec.block_size, 4);
    PutLe(file, 0, 4);  // reserved
    file.append("data");
    PutLe(file, 12 + audio_bytes, 8);

    for (std::uint64_t group = 0; group < groups; ++group) {
        for (std::uint32_t channel = 0; channel < spec.channels; ++channel) {
            for (std::uint32_t offset = 0; offset < spec.block_size; ++offset) {
                const std::uint64_t index = group * spec.block_size + offset;
                file.push_back(index < spec.bytes_per_channel ? static_cast<char>(PatternByte(channel, index)) : '\0');
            }
        }
    }
    file.append(spec.trailing_bytes, 'I');
    return file;
}

inline std::filesystem::path WriteDsf(const TempDir& dir, const DsfSpec& spec, const std::wstring& name = L"track.dsf") {
    const std::filesystem::path path = dir.path() / name;
    WriteFile(path, BuildDsf(spec));
    return path;
}

}  // namespace mmb_test
