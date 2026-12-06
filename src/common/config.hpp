#pragma once

#include "common/log_level.hpp"
#include "common/paths.hpp"

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace mmb {

// Shared configuration, docs/asio_dop_spec.md section 7.
// Stored at %ProgramData%\mm-asio-dsd-bridge\asio-bridge.json (GetConfigPath()).

inline constexpr int kConfigSchemaVersion = 1;
inline constexpr int kMaxSilenceMs = 1000;
inline constexpr int kMaxSettleMs = 500;
inline constexpr int kDefaultSilenceMs = 100;
inline constexpr int kDefaultSettleMs = 50;
// Longest accepted WASAPI endpoint ID. Real IDs are about 55 characters
// ("{0.0.0.00000000}.{GUID}"); the limit only bounds a corrupt file.
inline constexpr std::size_t kMaxWasapiDeviceIdBytes = 200;

enum class WasapiMode { Shared, Exclusive };
enum class DsdMode { Auto, ForceDoP };
enum class BitOrder { Auto, LSB1, MSB1 };

std::string_view ToString(WasapiMode mode) noexcept;
std::string_view ToString(DsdMode mode) noexcept;
std::string_view ToString(BitOrder order) noexcept;
std::optional<WasapiMode> ParseWasapiMode(std::string_view text) noexcept;
std::optional<DsdMode> ParseDsdMode(std::string_view text) noexcept;
std::optional<BitOrder> ParseBitOrder(std::string_view text) noexcept;

// Per-DAC overrides, keyed by the driver's COM CLSID.
struct DriverProfile {
    DsdMode dsd_mode = DsdMode::Auto;
    BitOrder bit_order = BitOrder::Auto;
    int silence_ms = kDefaultSilenceMs;

    bool operator==(const DriverProfile&) const = default;
};

struct BridgeConfig {
    int schema_version = kConfigSchemaVersion;
    // Upper-case CLSID string, or empty when no driver has been chosen yet.
    std::string active_driver_clsid;
    WasapiMode wasapi_mode = WasapiMode::Shared;
    // IMMDevice endpoint ID (UTF-8) of the render device for PCM playback, or
    // empty for the Windows default playback device. Keyed by endpoint ID,
    // never by display name or list index.
    std::string wasapi_device_id;
    int settle_ms = kDefaultSettleMs;
    LogLevel log_level = kDefaultLogLevel;
    // Keys are upper-case CLSID strings.
    std::map<std::string, DriverProfile> drivers;

    // The stored profile for `clsid` (any letter case), or the default
    // profile when that driver has no entry.
    DriverProfile ProfileFor(std::string_view clsid) const;

    bool operator==(const BridgeConfig&) const = default;
};

// Checks ranges and CLSID syntax. On failure returns false and, when `error`
// is not null, names the offending field.
bool ValidateDriverProfile(const DriverProfile& profile, std::string* error);

// An empty ID (Windows default device) or printable text of at most
// kMaxWasapiDeviceIdBytes bytes without control characters.
bool IsValidWasapiDeviceId(std::string_view id) noexcept;
bool ValidateConfig(const BridgeConfig& config, std::string* error);

// JSON text in the documented field order. The config must be valid.
std::string SerializeConfig(const BridgeConfig& config);

// Parses and validates. Missing optional fields take their defaults, unknown
// fields are ignored, and CLSIDs are normalized to upper case. Any present
// field with a wrong type or an out-of-range value rejects the whole document.
std::optional<BridgeConfig> ParseConfig(std::string_view json_text, std::string* error);

enum class ConfigLoadStatus {
    Loaded,   // file read and valid
    Missing,  // no file; `config` holds the defaults
    Invalid,  // file unreadable or rejected; `config` holds the defaults
};

struct ConfigLoadResult {
    ConfigLoadStatus status = ConfigLoadStatus::Missing;
    BridgeConfig config;
    std::string error;
};

ConfigLoadResult LoadConfig(const std::filesystem::path& path);

// Writes <path>.tmp in the same directory, flushes it, then replaces `path`
// with MoveFileExW so a reader never sees a partial file.
bool SaveConfigAtomic(const std::filesystem::path& path, const BridgeConfig& config, std::string* error);

}  // namespace mmb
