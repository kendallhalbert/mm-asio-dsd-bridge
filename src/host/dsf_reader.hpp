#pragma once

// Direct Sony DSF v1.01 reader, docs/asio_dop_spec.md section 2.
// Files are opened read-only with full sharing, so MediaMonkey's f_dsd.dll and
// other readers are never blocked.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace mmb::host {

inline constexpr std::size_t kDsfHeaderBytes = 92;
inline constexpr std::uint32_t kMaxDsfBlockBytes = 1u << 20;
inline constexpr unsigned kMaxDsfChannels = 6;
// What the DSD silence pad is made of (docs/asio_dop_spec.md section 2.2).
inline constexpr std::uint8_t kDsfPadByte = 0x69;

struct DsfInfo {
    std::uint32_t channels = 0;
    std::uint32_t sample_frequency = 0;  // DSD clock in Hz, e.g. 2822400
    std::uint32_t bits_per_sample = 0;   // 1: LSB-first, 8: MSB-first
    std::uint32_t block_size = 0;        // bytes per channel in one block
    std::uint64_t sample_count = 0;      // 1-bit samples per channel, from the header
    // Audio bytes per channel that the file really holds: sample_count / 8,
    // lowered to the whole blocks present when the file is shorter than it says.
    std::uint64_t valid_bytes_per_channel = 0;
    std::uint64_t audio_bytes = 0;  // bytes of block data available in the file
    std::uint64_t data_offset = kDsfHeaderBytes;
    bool clamped = false;  // the file holds less audio than sample_count promises

    // 64, 128, 256 or 512.
    int DsdMultiple() const noexcept { return static_cast<int>(sample_frequency / 44100u); }

    // Bytes per channel a stream delivers: the valid bytes rounded up to a whole
    // DoP pair. The extra byte, when there is one, is DSD silence.
    std::uint64_t StreamBytesPerChannel() const noexcept { return (valid_bytes_per_channel + 1) & ~std::uint64_t{1}; }

    std::uint64_t DurationMs() const noexcept {
        return sample_frequency == 0 ? 0 : valid_bytes_per_channel * 8ull * 1000ull / sample_frequency;
    }

    bool operator==(const DsfInfo&) const = default;
};

// Parses and validates the 92-byte header. `file_size` bounds how much audio
// the file can hold. Returns nullopt and names the problem in `error` when the
// header is not a DSF this bridge can play.
std::optional<DsfInfo> ParseDsfHeader(const std::uint8_t* bytes, std::size_t size, std::uint64_t file_size,
                                      std::string* error);

// "DSD64", "DSD128", ... for the standard clocks, otherwise "DSD<n>x".
std::string DsdRateName(std::uint32_t sample_frequency);

class DsfReader {
public:
    DsfReader() = default;
    ~DsfReader();
    DsfReader(const DsfReader&) = delete;
    DsfReader& operator=(const DsfReader&) = delete;

    bool Open(const std::filesystem::path& path, std::string* error);
    void Close() noexcept;
    bool IsOpen() const noexcept { return file_ != nullptr; }
    const DsfInfo& info() const noexcept { return info_; }

    // Byte index (per channel) of the DoP-aligned position nearest below `time_ms`:
    // (time_ms * frequency / 1000 / 16) * 2, limited to the stream length.
    std::uint64_t ByteOffsetForMs(std::uint32_t time_ms) const noexcept;

    // Reads bytes [byte_pos, byte_pos + count) of every channel into dst[channel].
    // Everything at or past the valid audio is DSD silence. Returns false on an I/O error.
    bool ReadRange(std::uint64_t byte_pos, std::size_t count, std::uint8_t* const* dst, std::string* error);

    // Cursor-based access over the same data.
    void SeekMs(std::uint32_t time_ms) noexcept;
    std::uint64_t cursor() const noexcept { return cursor_; }
    // Reads bytes_per_ch bytes of every channel at the cursor and advances by
    // the number that lie inside the stream. Returns that number; the rest of
    // the request is DSD silence. Returns 0 at the end of the stream and on error.
    std::size_t ReadChannelBytes(std::uint8_t* const* dst, std::size_t bytes_per_ch, std::string* error = nullptr);

private:
    void* file_ = nullptr;
    DsfInfo info_;
    std::uint64_t cursor_ = 0;
};

}  // namespace mmb::host
