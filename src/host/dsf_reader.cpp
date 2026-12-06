#include "host/dsf_reader.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace mmb::host {
namespace {

constexpr std::uint32_t kSupportedFrequencies[] = {2822400u, 5644800u, 11289600u, 22579200u};

std::uint32_t ReadU32(const std::uint8_t* bytes, std::size_t offset) noexcept {
    return static_cast<std::uint32_t>(bytes[offset]) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) | (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

std::uint64_t ReadU64(const std::uint8_t* bytes, std::size_t offset) noexcept {
    return static_cast<std::uint64_t>(ReadU32(bytes, offset)) | (static_cast<std::uint64_t>(ReadU32(bytes, offset + 4)) << 32);
}

bool HasTag(const std::uint8_t* bytes, std::size_t offset, const char (&tag)[5]) noexcept {
    return std::memcmp(bytes + offset, tag, 4) == 0;
}

void SetError(std::string* error, std::string text) {
    if (error != nullptr) {
        *error = std::move(text);
    }
}

std::string Win32Error(const char* action, DWORD code) {
    return std::string(action) + " failed (Win32 error " + std::to_string(code) + ")";
}

}  // namespace

std::optional<DsfInfo> ParseDsfHeader(const std::uint8_t* bytes, std::size_t size, std::uint64_t file_size,
                                      std::string* error) {
    if (bytes == nullptr || size < kDsfHeaderBytes) {
        SetError(error, "the file is too short to be a DSF (the header is 92 bytes)");
        return std::nullopt;
    }
    if (!HasTag(bytes, 0x00, "DSD ")) {
        SetError(error, "not a DSF file: the first chunk is not \"DSD \"");
        return std::nullopt;
    }
    if (ReadU64(bytes, 0x04) != 28) {
        SetError(error, "unsupported DSF: the DSD chunk is not 28 bytes");
        return std::nullopt;
    }
    if (!HasTag(bytes, 0x1C, "fmt ")) {
        SetError(error, "not a DSF file: the second chunk is not \"fmt \"");
        return std::nullopt;
    }
    if (ReadU64(bytes, 0x20) != 52) {
        SetError(error, "unsupported DSF: the fmt chunk is not 52 bytes");
        return std::nullopt;
    }
    if (ReadU32(bytes, 0x28) != 1) {
        SetError(error, "unsupported DSF format version " + std::to_string(ReadU32(bytes, 0x28)) + " (need 1)");
        return std::nullopt;
    }
    if (ReadU32(bytes, 0x2C) != 0) {
        SetError(error, "unsupported DSF format id " + std::to_string(ReadU32(bytes, 0x2C)) + " (need 0, DSD raw)");
        return std::nullopt;
    }

    DsfInfo info;
    info.channels = ReadU32(bytes, 0x34);
    // The specification lists stereo and 5/6 channels; every count a DSF can
    // declare (1 to 6) is accepted here, and the engine checks the DAC's outputs.
    if (info.channels < 1 || info.channels > kMaxDsfChannels) {
        SetError(error, "unsupported DSF channel count " + std::to_string(info.channels));
        return std::nullopt;
    }
    info.sample_frequency = ReadU32(bytes, 0x38);
    if (std::find(std::begin(kSupportedFrequencies), std::end(kSupportedFrequencies), info.sample_frequency) ==
        std::end(kSupportedFrequencies)) {
        SetError(error, "unsupported DSD sample frequency " + std::to_string(info.sample_frequency) + " Hz");
        return std::nullopt;
    }
    info.bits_per_sample = ReadU32(bytes, 0x3C);
    if (info.bits_per_sample != 1 && info.bits_per_sample != 8) {
        SetError(error, "unsupported DSF bits_per_sample " + std::to_string(info.bits_per_sample) + " (need 1 or 8)");
        return std::nullopt;
    }
    info.sample_count = ReadU64(bytes, 0x40);
    info.block_size = ReadU32(bytes, 0x48);
    if (info.block_size == 0 || info.block_size > kMaxDsfBlockBytes) {
        SetError(error, "unsupported DSF block size " + std::to_string(info.block_size));
        return std::nullopt;
    }
    if (!HasTag(bytes, 0x50, "data")) {
        SetError(error, "not a DSF file: the third chunk is not \"data\"");
        return std::nullopt;
    }
    const std::uint64_t data_chunk_size = ReadU64(bytes, 0x54);
    if (data_chunk_size < 12) {
        SetError(error, "corrupt DSF: the data chunk is smaller than its own header");
        return std::nullopt;
    }
    info.data_offset = kDsfHeaderBytes;
    info.audio_bytes = data_chunk_size - 12;

    // The file cannot hold more audio than it has bytes.
    const std::uint64_t available = file_size > kDsfHeaderBytes ? file_size - kDsfHeaderBytes : 0;
    if (info.audio_bytes > available) {
        info.audio_bytes = available;
        info.clamped = true;
    }

    const std::uint64_t group_bytes = static_cast<std::uint64_t>(info.block_size) * info.channels;
    const std::uint64_t whole_groups = info.audio_bytes / group_bytes;
    const std::uint64_t stored_per_channel = whole_groups * info.block_size;
    const std::uint64_t promised_per_channel = info.sample_count / 8;
    info.valid_bytes_per_channel = std::min(promised_per_channel, stored_per_channel);
    if (info.valid_bytes_per_channel < promised_per_channel) {
        info.clamped = true;
    }
    if (info.valid_bytes_per_channel == 0) {
        SetError(error, "the DSF contains no audio");
        return std::nullopt;
    }
    return info;
}

std::string DsdRateName(std::uint32_t sample_frequency) {
    const std::uint32_t multiple = sample_frequency / 44100u;
    if (multiple * 44100u == sample_frequency && multiple >= 64) {
        return "DSD" + std::to_string(multiple);
    }
    return "DSD" + std::to_string(sample_frequency) + "Hz";
}

DsfReader::~DsfReader() {
    Close();
}

void DsfReader::Close() noexcept {
    if (file_ != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(file_));
        file_ = nullptr;
    }
    info_ = DsfInfo{};
    cursor_ = 0;
}

bool DsfReader::Open(const std::filesystem::path& path, std::string* error) {
    Close();
    const HANDLE handle = ::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        SetError(error, Win32Error("opening the DSF file", ::GetLastError()));
        return false;
    }

    LARGE_INTEGER size{};
    if (::GetFileSizeEx(handle, &size) == FALSE) {
        SetError(error, Win32Error("reading the DSF file size", ::GetLastError()));
        ::CloseHandle(handle);
        return false;
    }

    std::uint8_t header[kDsfHeaderBytes] = {};
    DWORD got = 0;
    if (::ReadFile(handle, header, static_cast<DWORD>(sizeof(header)), &got, nullptr) == FALSE) {
        SetError(error, Win32Error("reading the DSF header", ::GetLastError()));
        ::CloseHandle(handle);
        return false;
    }

    std::string parse_error;
    const std::optional<DsfInfo> info = ParseDsfHeader(header, got, static_cast<std::uint64_t>(size.QuadPart), &parse_error);
    if (!info) {
        SetError(error, parse_error);
        ::CloseHandle(handle);
        return false;
    }
    file_ = handle;
    info_ = *info;
    cursor_ = 0;
    return true;
}

std::uint64_t DsfReader::ByteOffsetForMs(std::uint32_t time_ms) const noexcept {
    const std::uint64_t target_sample = static_cast<std::uint64_t>(time_ms) * info_.sample_frequency / 1000ull;
    const std::uint64_t target_byte = (target_sample / 16ull) * 2ull;
    return std::min(target_byte, info_.StreamBytesPerChannel());
}

bool DsfReader::ReadRange(std::uint64_t byte_pos, std::size_t count, std::uint8_t* const* dst, std::string* error) {
    if (file_ == nullptr) {
        SetError(error, "the DSF file is not open");
        return false;
    }
    const std::uint64_t valid = info_.valid_bytes_per_channel;
    const std::uint64_t block = info_.block_size;
    std::size_t done = 0;
    while (done < count) {
        const std::uint64_t pos = byte_pos + done;
        if (pos >= valid) {
            for (std::uint32_t channel = 0; channel < info_.channels; ++channel) {
                std::memset(dst[channel] + done, kDsfPadByte, count - done);
            }
            return true;
        }
        const std::uint64_t group = pos / block;
        const std::uint64_t offset_in_block = pos % block;
        const std::uint64_t take = std::min<std::uint64_t>({count - done, block - offset_in_block, valid - pos});
        for (std::uint32_t channel = 0; channel < info_.channels; ++channel) {
            const std::uint64_t file_offset =
                info_.data_offset + (group * info_.channels + channel) * block + offset_in_block;
            OVERLAPPED position{};
            position.Offset = static_cast<DWORD>(file_offset & 0xFFFFFFFFull);
            position.OffsetHigh = static_cast<DWORD>(file_offset >> 32);
            DWORD got = 0;
            if (::ReadFile(static_cast<HANDLE>(file_), dst[channel] + done, static_cast<DWORD>(take), &got, &position) == FALSE) {
                const DWORD code = ::GetLastError();
                if (code != ERROR_HANDLE_EOF) {
                    SetError(error, Win32Error("reading DSF audio", code));
                    return false;
                }
                got = 0;
            }
            if (got < take) {
                // A file shorter than its header: play what exists, then silence.
                std::memset(dst[channel] + done + got, kDsfPadByte, static_cast<std::size_t>(take) - got);
            }
        }
        done += static_cast<std::size_t>(take);
    }
    return true;
}

void DsfReader::SeekMs(std::uint32_t time_ms) noexcept {
    cursor_ = ByteOffsetForMs(time_ms);
}

std::size_t DsfReader::ReadChannelBytes(std::uint8_t* const* dst, std::size_t bytes_per_ch, std::string* error) {
    if (!ReadRange(cursor_, bytes_per_ch, dst, error)) {
        return 0;
    }
    const std::uint64_t stream_bytes = info_.StreamBytesPerChannel();
    const std::uint64_t inside = cursor_ < stream_bytes ? std::min<std::uint64_t>(bytes_per_ch, stream_bytes - cursor_) : 0;
    cursor_ += inside;
    return static_cast<std::size_t>(inside);
}

}  // namespace mmb::host
