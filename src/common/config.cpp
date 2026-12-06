#include "common/config.hpp"

#include "common/clsid.hpp"
#include "common/json_util.hpp"

#include <windows.h>

#include <system_error>
#include <utility>

namespace mmb {
namespace {

using detail::Find;
using detail::Json;
using detail::SetError;

constexpr std::uint64_t kMaxConfigFileBytes = 1024ull * 1024ull;

template <typename Enum, std::size_t Count>
std::optional<Enum> ParseEnum(std::string_view text, const Enum (&values)[Count]) noexcept {
    for (const Enum value : values) {
        if (text == ToString(value)) {
            return value;
        }
    }
    return std::nullopt;
}

constexpr WasapiMode kWasapiModes[] = {WasapiMode::Shared, WasapiMode::Exclusive};
constexpr DsdMode kDsdModes[] = {DsdMode::Auto, DsdMode::ForceDoP};
constexpr BitOrder kBitOrders[] = {BitOrder::Auto, BitOrder::LSB1, BitOrder::MSB1};

std::string Win32Message(const char* action, DWORD code) {
    std::string text(action);
    text.append(" failed (Win32 error ");
    text.append(std::to_string(code));
    text.append(")");
    return text;
}

}  // namespace

std::string_view ToString(WasapiMode mode) noexcept {
    switch (mode) {
    case WasapiMode::Shared:
        return "Shared";
    case WasapiMode::Exclusive:
        return "Exclusive";
    }
    return "Shared";
}

std::string_view ToString(DsdMode mode) noexcept {
    switch (mode) {
    case DsdMode::Auto:
        return "Auto";
    case DsdMode::ForceDoP:
        return "ForceDoP";
    }
    return "Auto";
}

std::string_view ToString(BitOrder order) noexcept {
    switch (order) {
    case BitOrder::Auto:
        return "Auto";
    case BitOrder::LSB1:
        return "LSB1";
    case BitOrder::MSB1:
        return "MSB1";
    }
    return "Auto";
}

std::optional<WasapiMode> ParseWasapiMode(std::string_view text) noexcept {
    return ParseEnum(text, kWasapiModes);
}

std::optional<DsdMode> ParseDsdMode(std::string_view text) noexcept {
    return ParseEnum(text, kDsdModes);
}

std::optional<BitOrder> ParseBitOrder(std::string_view text) noexcept {
    return ParseEnum(text, kBitOrders);
}

DriverProfile BridgeConfig::ProfileFor(std::string_view clsid) const {
    const auto it = drivers.find(NormalizeClsid(clsid));
    return it == drivers.end() ? DriverProfile{} : it->second;
}

bool ValidateDriverProfile(const DriverProfile& profile, std::string* error) {
    if (profile.silence_ms < 0 || profile.silence_ms > kMaxSilenceMs) {
        SetError(error, "silence_ms: must be an integer from 0 to 1000");
        return false;
    }
    return true;
}

bool IsValidWasapiDeviceId(std::string_view id) noexcept {
    if (id.size() > kMaxWasapiDeviceIdBytes) {
        return false;
    }
    for (const char ch : id) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < 0x20 || byte == 0x7F) {
            return false;
        }
    }
    return true;
}

bool ValidateConfig(const BridgeConfig& config, std::string* error) {
    if (config.schema_version != kConfigSchemaVersion) {
        SetError(error, "schema_version: must be 1");
        return false;
    }
    if (!config.active_driver_clsid.empty() && !IsValidClsid(config.active_driver_clsid)) {
        SetError(error, "active_driver_clsid: must be a CLSID such as {XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}");
        return false;
    }
    if (!IsValidWasapiDeviceId(config.wasapi_device_id)) {
        SetError(error, "wasapi_device_id: must be empty or an endpoint ID of at most 200 characters without control characters");
        return false;
    }
    if (config.settle_ms < 0 || config.settle_ms > kMaxSettleMs) {
        SetError(error, "settle_ms: must be an integer from 0 to 500");
        return false;
    }
    for (const auto& [clsid, profile] : config.drivers) {
        if (!IsValidClsid(clsid)) {
            SetError(error, "drivers: key '" + clsid + "' is not a CLSID");
            return false;
        }
        std::string profile_error;
        if (!ValidateDriverProfile(profile, &profile_error)) {
            SetError(error, "drivers[" + clsid + "]." + profile_error);
            return false;
        }
    }
    return true;
}

namespace detail {

Json ProfileToJson(const DriverProfile& profile) {
    Json json = Json::object();
    json["dsd_mode"] = ToString(profile.dsd_mode);
    json["bit_order"] = ToString(profile.bit_order);
    json["silence_ms"] = profile.silence_ms;
    return json;
}

bool ProfileFromJson(const Json& value, DriverProfile& profile, std::string* error) {
    if (!value.is_object()) {
        SetError(error, "profile must be an object");
        return false;
    }
    DriverProfile parsed;
    if (const Json* mode = Find(value, "dsd_mode")) {
        const auto result = mode->is_string() ? ParseDsdMode(mode->get_ref<const std::string&>()) : std::nullopt;
        if (!result) {
            SetError(error, "dsd_mode: must be Auto or ForceDoP");
            return false;
        }
        parsed.dsd_mode = *result;
    }
    if (const Json* order = Find(value, "bit_order")) {
        const auto result = order->is_string() ? ParseBitOrder(order->get_ref<const std::string&>()) : std::nullopt;
        if (!result) {
            SetError(error, "bit_order: must be Auto, LSB1 or MSB1");
            return false;
        }
        parsed.bit_order = *result;
    }
    if (const Json* silence = Find(value, "silence_ms")) {
        std::int64_t number = 0;
        if (!ReadIntInRange(*silence, 0, kMaxSilenceMs, number)) {
            SetError(error, "silence_ms: must be an integer from 0 to 1000");
            return false;
        }
        parsed.silence_ms = static_cast<int>(number);
    }
    profile = parsed;
    return true;
}

}  // namespace detail

std::string SerializeConfig(const BridgeConfig& config) {
    Json json = Json::object();
    json["schema_version"] = config.schema_version;
    json["active_driver_clsid"] = NormalizeClsid(config.active_driver_clsid);
    json["wasapi_mode"] = ToString(config.wasapi_mode);
    json["wasapi_device_id"] = config.wasapi_device_id;
    json["settle_ms"] = config.settle_ms;
    json["log_level"] = ToString(config.log_level);
    Json drivers = Json::object();
    for (const auto& [clsid, profile] : config.drivers) {
        drivers[NormalizeClsid(clsid)] = detail::ProfileToJson(profile);
    }
    json["drivers"] = std::move(drivers);
    std::string text = detail::Dump(json, 2);
    text.push_back('\n');
    return text;
}

std::optional<BridgeConfig> ParseConfig(std::string_view json_text, std::string* error) {
    const Json document = Json::parse(json_text, nullptr, false);
    if (document.is_discarded() || !document.is_object()) {
        SetError(error, "configuration must be a JSON object");
        return std::nullopt;
    }

    BridgeConfig config;

    const Json* schema = Find(document, "schema_version");
    std::int64_t schema_version = 0;
    if (schema == nullptr || !detail::ReadIntInRange(*schema, kConfigSchemaVersion, kConfigSchemaVersion, schema_version)) {
        SetError(error, "schema_version: must be 1");
        return std::nullopt;
    }
    config.schema_version = static_cast<int>(schema_version);

    if (const Json* active = Find(document, "active_driver_clsid")) {
        if (!active->is_string()) {
            SetError(error, "active_driver_clsid: must be a string");
            return std::nullopt;
        }
        config.active_driver_clsid = NormalizeClsid(active->get_ref<const std::string&>());
    }

    if (const Json* mode = Find(document, "wasapi_mode")) {
        const auto result = mode->is_string() ? ParseWasapiMode(mode->get_ref<const std::string&>()) : std::nullopt;
        if (!result) {
            SetError(error, "wasapi_mode: must be Shared or Exclusive");
            return std::nullopt;
        }
        config.wasapi_mode = *result;
    }

    if (const Json* device = Find(document, "wasapi_device_id")) {
        if (!device->is_string()) {
            SetError(error, "wasapi_device_id: must be a string");
            return std::nullopt;
        }
        config.wasapi_device_id = device->get_ref<const std::string&>();
    }

    if (const Json* settle = Find(document, "settle_ms")) {
        std::int64_t number = 0;
        if (!detail::ReadIntInRange(*settle, 0, kMaxSettleMs, number)) {
            SetError(error, "settle_ms: must be an integer from 0 to 500");
            return std::nullopt;
        }
        config.settle_ms = static_cast<int>(number);
    }

    if (const Json* level = Find(document, "log_level")) {
        const auto result = level->is_string() ? ParseLogLevel(level->get_ref<const std::string&>()) : std::nullopt;
        if (!result) {
            SetError(error, "log_level: must be Error, Warn, Info, Debug or Trace");
            return std::nullopt;
        }
        config.log_level = *result;
    }

    if (const Json* drivers = Find(document, "drivers")) {
        if (!drivers->is_object()) {
            SetError(error, "drivers: must be an object keyed by CLSID");
            return std::nullopt;
        }
        for (auto it = drivers->begin(); it != drivers->end(); ++it) {
            if (!IsValidClsid(it.key())) {
                SetError(error, "drivers: key '" + it.key() + "' is not a CLSID");
                return std::nullopt;
            }
            DriverProfile profile;
            std::string profile_error;
            if (!detail::ProfileFromJson(it.value(), profile, &profile_error)) {
                SetError(error, "drivers[" + it.key() + "]." + profile_error);
                return std::nullopt;
            }
            config.drivers[NormalizeClsid(it.key())] = profile;
        }
    }

    if (!ValidateConfig(config, error)) {
        return std::nullopt;
    }
    return config;
}

ConfigLoadResult LoadConfig(const std::filesystem::path& path) {
    ConfigLoadResult result;

    const HANDLE file = ::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD code = ::GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            result.status = ConfigLoadStatus::Missing;
        } else {
            result.status = ConfigLoadStatus::Invalid;
            result.error = Win32Message("opening the configuration file", code);
        }
        return result;
    }

    std::string text;
    LARGE_INTEGER size{};
    bool read_ok = ::GetFileSizeEx(file, &size) != FALSE && size.QuadPart >= 0 &&
                   static_cast<std::uint64_t>(size.QuadPart) <= kMaxConfigFileBytes;
    if (read_ok) {
        text.resize(static_cast<std::size_t>(size.QuadPart));
        std::size_t offset = 0;
        while (offset < text.size()) {
            DWORD got = 0;
            if (::ReadFile(file, text.data() + offset, static_cast<DWORD>(text.size() - offset), &got, nullptr) == FALSE ||
                got == 0) {
                break;
            }
            offset += got;
        }
        read_ok = offset == text.size();
    }
    ::CloseHandle(file);

    if (!read_ok) {
        result.status = ConfigLoadStatus::Invalid;
        result.error = "the configuration file could not be read or is larger than 1 MB";
        return result;
    }

    // Tolerate a UTF-8 byte order mark left by a text editor.
    std::string_view view(text);
    if (view.size() >= 3 && view.substr(0, 3) == "\xEF\xBB\xBF") {
        view.remove_prefix(3);
    }

    std::string error;
    std::optional<BridgeConfig> parsed = ParseConfig(view, &error);
    if (!parsed) {
        result.status = ConfigLoadStatus::Invalid;
        result.error = std::move(error);
        return result;
    }
    result.status = ConfigLoadStatus::Loaded;
    result.config = std::move(*parsed);
    return result;
}

bool SaveConfigAtomic(const std::filesystem::path& path, const BridgeConfig& config, std::string* error) {
    if (path.empty()) {
        SetError(error, "the configuration path is empty");
        return false;
    }
    if (!ValidateConfig(config, error)) {
        return false;
    }
    const std::string text = SerializeConfig(config);

    std::error_code ignored;
    std::filesystem::create_directories(path.parent_path(), ignored);

    const std::filesystem::path temp = path.native() + L".tmp";
    const HANDLE file = ::CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, Win32Message("creating the temporary configuration file", ::GetLastError()));
        return false;
    }

    DWORD written = 0;
    const bool wrote = ::WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) != FALSE &&
                       written == text.size() && ::FlushFileBuffers(file) != FALSE;
    const DWORD write_error = wrote ? ERROR_SUCCESS : ::GetLastError();
    ::CloseHandle(file);
    if (!wrote) {
        ::DeleteFileW(temp.c_str());
        SetError(error, Win32Message("writing the temporary configuration file", write_error));
        return false;
    }

    if (::MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        const DWORD move_error = ::GetLastError();
        ::DeleteFileW(temp.c_str());
        SetError(error, Win32Message("replacing the configuration file", move_error));
        return false;
    }
    return true;
}

}  // namespace mmb
