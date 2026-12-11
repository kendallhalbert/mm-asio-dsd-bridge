#include "install_logic.hpp"

#include "common/clsid.hpp"
#include "common/paths.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <nlohmann/json.hpp>

#include <fstream>
#include <utility>

namespace mmb::install {
namespace {

std::filesystem::path StripTrailingSeparators(std::filesystem::path path) {
    std::wstring text = path.wstring();
    while (text.size() > 3 && (text.back() == L'\\' || text.back() == L'/')) {
        text.pop_back();
    }
    return std::filesystem::path(text);
}

std::wstring JoinMessage(std::wstring prefix, const std::filesystem::path& path) {
    prefix.push_back(L' ');
    prefix += path.wstring();
    return prefix;
}

bool FileExists(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error;
}

bool DirExists(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::is_directory(path, error) && !error;
}

// The engine is the process that loads the plugin. Fall back to the player
// executable when a portable copy has not unpacked the engine beside it.
std::filesystem::path BitnessExecutable(const std::filesystem::path& directory) {
    const std::filesystem::path engine = directory / L"MediaMonkeyEngine.exe";
    if (FileExists(engine)) {
        return engine;
    }
    return directory / L"MediaMonkey.exe";
}

std::wstring BitnessError(const std::filesystem::path& directory) {
    const std::filesystem::path executable = BitnessExecutable(directory);
    if (!FileExists(executable)) {
        return JoinMessage(L"MediaMonkey.exe was not found in", directory);
    }
    const PeHeader header = ReadPeMachine(executable);
    if (!header.is_pe) {
        return JoinMessage(L"MediaMonkey.exe is not a Windows executable in", directory);
    }
    if (header.machine != kPeMachineI386) {
        return kNot32BitMessage;
    }
    return {};
}

bool CanCreateAndWrite(const std::filesystem::path& directory, std::wstring* error) {
    std::error_code create_error;
    std::filesystem::create_directories(directory, create_error);
    if (create_error || !DirExists(directory)) {
        *error = JoinMessage(L"This folder cannot be created:", directory);
        return false;
    }
    const std::filesystem::path probe = directory / L".mm-asio-bridge-write-probe";
    HANDLE file = ::CreateFileW(
        probe.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        *error = JoinMessage(L"This folder is not writable:", directory);
        return false;
    }
    ::CloseHandle(file);
    return true;
}

bool SameClsid(std::string_view left, std::string_view right) {
    return IsValidClsid(left) && IsValidClsid(right) && NormalizeClsid(left) == NormalizeClsid(right);
}

bool DriverListed(const std::vector<AsioDriverEntry>& drivers, std::string_view clsid) {
    for (const AsioDriverEntry& driver : drivers) {
        if (SameClsid(driver.clsid, clsid)) {
            return true;
        }
    }
    return false;
}

void ApplySelection(BridgeConfig* config, const InstallChoices& choices, bool write_profile) {
    if (choices.active_driver_clsid.empty()) {
        return;
    }
    const std::string clsid = NormalizeClsid(choices.active_driver_clsid);
    config->active_driver_clsid = clsid;
    if (!write_profile) {
        return;
    }
    DriverProfile profile;
    profile.dsd_mode = choices.dsd_mode;
    profile.bit_order = choices.bit_order;
    profile.silence_ms = choices.silence_ms;
    config->drivers[clsid] = profile;
}

bool DeleteRegularFile(const std::filesystem::path& path, const ReparseQuery& is_reparse, CleanupReport* report) {
    std::error_code error;
    if (!std::filesystem::exists(path, error) || error) {
        return false;
    }
    if (is_reparse(path) || !std::filesystem::is_regular_file(path, error)) {
        report->notes.push_back(L"skipped " + path.wstring());
        report->skipped_reparse = report->skipped_reparse || is_reparse(path);
        return false;
    }
    std::filesystem::remove(path, error);
    if (error) {
        report->notes.push_back(L"could not delete " + path.wstring());
        return false;
    }
    report->deleted.push_back(path.wstring());
    return true;
}

void RemoveIfEmpty(const std::filesystem::path& directory, CleanupReport* report) {
    if (::RemoveDirectoryW(directory.c_str()) != FALSE) {
        report->removed_directory = true;
        return;
    }
    std::error_code error;
    if (std::filesystem::exists(directory, error)) {
        report->left_non_empty = true;
        report->notes.push_back(L"left in place because it is not empty: " + directory.wstring());
    }
}

CleanupReport CleanupShared(const std::filesystem::path& directory, const ReparseQuery& is_reparse) {
    CleanupReport report;
    std::error_code error;
    if (!std::filesystem::exists(directory, error)) {
        report.removed_directory = true;
        return report;
    }
    if (is_reparse(directory)) {
        report.skipped_reparse = true;
        report.notes.push_back(L"skipped reparse point " + directory.wstring());
        return report;
    }
    DeleteRegularFile(directory / kConfigFileName, is_reparse, &report);
    DeleteRegularFile(directory / kConfigTempFileName, is_reparse, &report);
    RemoveIfEmpty(directory, &report);
    return report;
}

CleanupReport CleanupUser(const std::filesystem::path& directory, const ReparseQuery& is_reparse) {
    CleanupReport report;
    std::error_code error;
    if (!std::filesystem::exists(directory, error)) {
        report.removed_directory = true;
        return report;
    }
    if (is_reparse(directory)) {
        report.skipped_reparse = true;
        report.notes.push_back(L"skipped reparse point " + directory.wstring());
        return report;
    }
    DeleteRegularFile(directory / kSessionFileName, is_reparse, &report);

    const std::filesystem::path logs = directory / L"logs";
    if (std::filesystem::exists(logs, error) && !error) {
        if (is_reparse(logs) || !std::filesystem::is_directory(logs, error)) {
            report.skipped_reparse = report.skipped_reparse || is_reparse(logs);
            report.notes.push_back(L"skipped " + logs.wstring());
        } else {
            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(logs, error)) {
                DeleteRegularFile(entry.path(), is_reparse, &report);
            }
            if (::RemoveDirectoryW(logs.c_str()) == FALSE && std::filesystem::exists(logs, error)) {
                report.left_non_empty = true;
                report.notes.push_back(L"left in place because it is not empty: " + logs.wstring());
            }
        }
    }
    RemoveIfEmpty(directory, &report);
    return report;
}

const nlohmann::json* FindObject(const nlohmann::json& value, const char* key) {
    if (!value.is_object()) {
        return nullptr;
    }
    const auto found = value.find(key);
    if (found == value.end()) {
        return nullptr;
    }
    return &(*found);
}

bool NativeDsdUsable(const nlohmann::json& root) {
    const nlohmann::json* native = FindObject(root, "native_dsd");
    if (native == nullptr || !native->is_object() || native->value("supported", false) != true) {
        return false;
    }
    const nlohmann::json* rates = FindObject(root, "rates");
    if (rates == nullptr || !rates->is_object()) {
        return false;
    }
    for (const auto& item : rates->items()) {
        if (item.value().is_object() && item.value().value("native", false) == true) {
            return true;
        }
    }
    return false;
}

std::string SampleTypeOf(const nlohmann::json& root) {
    const nlohmann::json* native = FindObject(root, "native_dsd");
    if (native == nullptr || !native->is_object()) {
        return {};
    }
    if (const nlohmann::json* type = FindObject(*native, "sample_type"); type != nullptr && type->is_string()) {
        return type->get_ref<const std::string&>();
    }
    return {};
}

}  // namespace

InstallLayout LayoutFor(const std::filesystem::path& mm_dir, const std::filesystem::path& install_folder) {
    const std::filesystem::path monkey = StripTrailingSeparators(mm_dir);
    const std::filesystem::path install = StripTrailingSeparators(install_folder);
    const std::filesystem::path addon = monkey / L"Scripts" / L"mmAsioDsdBridge";
    InstallLayout layout;
    layout.host64 = (install / L"asio-bridge-host64.exe").wstring();
    layout.host32 = (install / L"asio-bridge-host32.exe").wstring();
    layout.mmip = (install / L"mmAsioDsdBridge.mmip").wstring();
    layout.plugin = (monkey / L"Plugins" / L"out_asio_bridge.dll").wstring();
    layout.addon_directory = addon.wstring();
    layout.toolbar_icon = (addon / L"skin" / L"icon" / L"asioDsdBridge.svg").wstring();
    return layout;
}

std::vector<std::filesystem::path> UserAddonDirectories(
    const std::filesystem::path& mm_dir,
    const std::filesystem::path& roaming_appdata,
    bool portable_directory) {
    std::vector<std::filesystem::path> directories;
    const std::filesystem::path roaming = StripTrailingSeparators(roaming_appdata);
    if (!roaming.empty()) {
        directories.push_back(roaming / L"MediaMonkey5" / L"Scripts" / L"mmAsioDsdBridge");
    }
    if (portable_directory) {
        directories.push_back(StripTrailingSeparators(mm_dir) / L"Portable" / L"Scripts" / L"mmAsioDsdBridge");
    }
    return directories;
}

PeHeader ReadPeMachine(const std::filesystem::path& path) {
    PeHeader header;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return header;
    }
    char dos[0x40] = {};
    stream.read(dos, sizeof(dos));
    if (stream.gcount() != static_cast<std::streamsize>(sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') {
        return header;
    }
    const auto* lfanew_bytes = reinterpret_cast<const unsigned char*>(dos + 0x3C);
    const unsigned lfanew = static_cast<unsigned>(lfanew_bytes[0]) | (static_cast<unsigned>(lfanew_bytes[1]) << 8) |
                            (static_cast<unsigned>(lfanew_bytes[2]) << 16) | (static_cast<unsigned>(lfanew_bytes[3]) << 24);
    if (lfanew < 0x40 || lfanew > 0x100000) {
        return header;
    }
    stream.seekg(static_cast<std::streamoff>(lfanew));
    unsigned char signature[4] = {};
    stream.read(reinterpret_cast<char*>(signature), 4);
    if (stream.gcount() != 4 || signature[0] != 'P' || signature[1] != 'E' || signature[2] != 0 || signature[3] != 0) {
        return header;
    }
    unsigned char machine[2] = {};
    stream.read(reinterpret_cast<char*>(machine), 2);
    if (stream.gcount() != 2) {
        return header;
    }
    header.is_pe = true;
    header.machine = static_cast<std::uint16_t>(machine[0] | (machine[1] << 8));
    return header;
}

DetectResult DetectMediaMonkey(const std::vector<std::filesystem::path>& candidates) {
    DetectResult result;
    bool saw_wrong_bitness = false;
    for (const std::filesystem::path& candidate : candidates) {
        const std::filesystem::path directory = StripTrailingSeparators(candidate);
        if (!FileExists(directory / L"MediaMonkey.exe") || !DirExists(directory / L"Plugins")) {
            continue;
        }
        const std::wstring bitness = BitnessError(directory);
        if (!bitness.empty()) {
            saw_wrong_bitness = saw_wrong_bitness || bitness == kNot32BitMessage;
            result.error = bitness;
            continue;
        }
        result.found = true;
        result.directory = directory;
        result.error.clear();
        return result;
    }
    if (saw_wrong_bitness) {
        result.error = kNot32BitMessage;
        return result;
    }
    result.error = L"MediaMonkey was not found. Choose the folder that contains MediaMonkey.exe.";
    return result;
}

ValidateResult ValidateMediaMonkeyDir(const std::filesystem::path& directory) {
    ValidateResult result;
    const std::filesystem::path root = StripTrailingSeparators(directory);
    if (root.empty() || !DirExists(root)) {
        result.error = L"The MediaMonkey folder was not found.";
        return result;
    }
    if (!FileExists(root / L"MediaMonkey.exe")) {
        result.error = JoinMessage(L"MediaMonkey.exe was not found in", root);
        return result;
    }
    result.error = BitnessError(root);
    if (!result.error.empty()) {
        return result;
    }
    if (!CanCreateAndWrite(root / L"Plugins", &result.error) || !CanCreateAndWrite(root / L"Scripts", &result.error)) {
        return result;
    }
    result.ok = true;
    result.error.clear();
    return result;
}

std::string ChooseDefaultDriver(
    const std::vector<AsioDriverEntry>& drivers,
    std::string_view remembered,
    const std::vector<ProbeVote>& votes) {
    if (!remembered.empty() && DriverListed(drivers, remembered)) {
        return NormalizeClsid(remembered);
    }
    if (drivers.size() == 1) {
        return drivers.front().clsid;
    }
    const ProbeVote* only = nullptr;
    for (const ProbeVote& vote : votes) {
        if (!vote.online || !DriverListed(drivers, vote.clsid)) {
            continue;
        }
        if (only != nullptr) {
            return {};
        }
        only = &vote;
    }
    return only == nullptr ? std::string{} : NormalizeClsid(only->clsid);
}

ProbeSuggestion InterpretProbeOutput(std::string_view output, bool timed_out) {
    ProbeSuggestion suggestion;
    suggestion.status = kProbeOfflineStatus;
    if (timed_out) {
        return suggestion;
    }
    const std::size_t start = output.find('{');
    if (start == std::string_view::npos) {
        return suggestion;
    }
    nlohmann::json root;
    try {
        root = nlohmann::json::parse(output.substr(start));
    } catch (const nlohmann::json::exception&) {
        return suggestion;
    }
    if (!root.is_object() || root.value("ok", false) != true || root.value("online", false) != true) {
        return suggestion;
    }
    suggestion.apply = true;
    suggestion.bit_order = BitOrder::Auto;
    if (NativeDsdUsable(root)) {
        suggestion.dsd_mode = DsdMode::Auto;
        const std::string sample_type = SampleTypeOf(root);
        suggestion.status = sample_type.empty()
                                ? "Native DSD accepted. Transport left on Auto, bit order left on Auto."
                                : "Native DSD accepted (" + sample_type + "). Transport left on Auto, bit order left on Auto.";
        return suggestion;
    }
    suggestion.dsd_mode = DsdMode::ForceDoP;
    suggestion.status = "Native DSD is not available. Transport set to ForceDoP, bit order left on Auto.";
    return suggestion;
}

std::optional<InstallChoices> ParseInstallChoices(const InstallChoiceText& text, std::string* error) {
    InstallChoices choices;
    choices.apply_profile = text.apply_profile;
    choices.apply_globals = text.apply_globals;
    if (!text.clsid.empty()) {
        if (!IsValidClsid(text.clsid)) {
            if (error != nullptr) {
                *error = "active_driver_clsid: must be a COM CLSID";
            }
            return std::nullopt;
        }
        choices.active_driver_clsid = NormalizeClsid(text.clsid);
    }
    if (!text.dsd_mode.empty()) {
        const std::optional<DsdMode> mode = ParseDsdMode(text.dsd_mode);
        if (!mode) {
            if (error != nullptr) {
                *error = "dsd_mode: must be Auto or ForceDoP";
            }
            return std::nullopt;
        }
        choices.dsd_mode = *mode;
    }
    if (!text.bit_order.empty()) {
        const std::optional<BitOrder> order = ParseBitOrder(text.bit_order);
        if (!order) {
            if (error != nullptr) {
                *error = "bit_order: must be Auto, LSB1 or MSB1";
            }
            return std::nullopt;
        }
        choices.bit_order = *order;
    }
    if (!text.wasapi_mode.empty()) {
        const std::optional<WasapiMode> mode = ParseWasapiMode(text.wasapi_mode);
        if (!mode) {
            if (error != nullptr) {
                *error = "wasapi_mode: must be Shared or Exclusive";
            }
            return std::nullopt;
        }
        choices.wasapi_mode = *mode;
    }
    if (!text.log_level.empty()) {
        const std::optional<LogLevel> level = ParseLogLevel(text.log_level);
        if (!level) {
            if (error != nullptr) {
                *error = "log_level: must be Error, Warn, Info, Debug or Trace";
            }
            return std::nullopt;
        }
        choices.log_level = *level;
    }

    const auto parse_int = [error](std::string_view raw, int fallback, int max_value, const char* name, int* destination) {
        if (raw.empty()) {
            *destination = fallback;
            return true;
        }
        int value = 0;
        for (const char ch : raw) {
            if (ch < '0' || ch > '9') {
                if (error != nullptr) {
                    *error = std::string(name) + ": must be an integer";
                }
                return false;
            }
            value = (value * 10) + (ch - '0');
            if (value > max_value) {
                if (error != nullptr) {
                    *error = std::string(name) + ": is out of range";
                }
                return false;
            }
        }
        *destination = value;
        return true;
    };
    if (!parse_int(text.silence_ms, kDefaultSilenceMs, kMaxSilenceMs, "silence_ms", &choices.silence_ms) ||
        !parse_int(text.settle_ms, kDefaultSettleMs, kMaxSettleMs, "settle_ms", &choices.settle_ms)) {
        return std::nullopt;
    }
    return choices;
}

std::optional<BridgeConfig> MergeInstalledConfig(
    const BridgeConfig* existing,
    const InstallChoices& choices,
    std::string* error) {
    if (!choices.active_driver_clsid.empty() && !IsValidClsid(choices.active_driver_clsid)) {
        if (error != nullptr) {
            *error = "active_driver_clsid: must be a COM CLSID";
        }
        return std::nullopt;
    }
    DriverProfile check;
    check.dsd_mode = choices.dsd_mode;
    check.bit_order = choices.bit_order;
    check.silence_ms = choices.silence_ms;
    if (!ValidateDriverProfile(check, error)) {
        return std::nullopt;
    }
    if (choices.settle_ms < 0 || choices.settle_ms > kMaxSettleMs) {
        if (error != nullptr) {
            *error = "settle_ms: must be an integer from 0 to 500";
        }
        return std::nullopt;
    }

    if (existing == nullptr) {
        BridgeConfig config;
        config.log_level = choices.log_level;
        config.wasapi_mode = choices.wasapi_mode;
        config.settle_ms = choices.settle_ms;
        config.wasapi_device_id.clear();
        ApplySelection(&config, choices, !choices.active_driver_clsid.empty());
        if (!ValidateConfig(config, error)) {
            return std::nullopt;
        }
        return config;
    }

    BridgeConfig config = *existing;
    if (choices.apply_globals) {
        config.wasapi_mode = choices.wasapi_mode;
        config.settle_ms = choices.settle_ms;
    }
    ApplySelection(&config, choices, choices.apply_profile && !choices.active_driver_clsid.empty());
    if (!ValidateConfig(config, error)) {
        return std::nullopt;
    }
    return config;
}

bool ShouldCleanupOnUninstall(bool remove_all, bool upgrading) noexcept {
    return remove_all && !upgrading;
}

bool FoldedEqualAt(std::wstring_view text, std::size_t offset, std::wstring_view expected) noexcept {
    if (offset > text.size() || text.size() - offset < expected.size()) {
        return false;
    }
    for (std::size_t index = 0; index < expected.size(); ++index) {
        wchar_t left = text[offset + index];
        wchar_t right = expected[index];
        if (left >= L'A' && left <= L'Z') {
            left = static_cast<wchar_t>(left - L'A' + L'a');
        }
        if (right >= L'A' && right <= L'Z') {
            right = static_cast<wchar_t>(right - L'A' + L'a');
        }
        if (left != right) {
            return false;
        }
    }
    return true;
}

std::wstring_view StripTaskManagerBitness(std::wstring_view description) noexcept {
    constexpr std::wstring_view suffixes[] = {L" (32 bit)", L" (64 bit)", L" (32-bit)", L" (64-bit)"};
    for (const std::wstring_view suffix : suffixes) {
        if (description.size() >= suffix.size() &&
            FoldedEqualAt(description, description.size() - suffix.size(), suffix)) {
            return description.substr(0, description.size() - suffix.size());
        }
    }
    return description;
}

bool ContainsFolded(std::wstring_view text, std::wstring_view needle) noexcept {
    if (needle.empty() || text.size() < needle.size()) {
        return false;
    }
    for (std::size_t offset = 0; offset + needle.size() <= text.size(); ++offset) {
        if (FoldedEqualAt(text, offset, needle)) {
            return true;
        }
    }
    return false;
}

ShutdownRank ShutdownRankFor(std::wstring_view image_name) noexcept {
    const auto equals = [image_name](std::wstring_view expected) {
        if (image_name.size() != expected.size()) {
            return false;
        }
        for (std::size_t index = 0; index < image_name.size(); ++index) {
            wchar_t left = image_name[index];
            wchar_t right = expected[index];
            if (left >= L'A' && left <= L'Z') {
                left = static_cast<wchar_t>(left - L'A' + L'a');
            }
            if (right >= L'A' && right <= L'Z') {
                right = static_cast<wchar_t>(right - L'A' + L'a');
            }
            if (left != right) {
                return false;
            }
        }
        return true;
    };
    if (equals(L"mediamonkey.exe")) {
        return ShutdownRank::MediaMonkey;
    }
    if (equals(L"mediamonkeyengine.exe")) {
        return ShutdownRank::Engine;
    }
    if (equals(L"asio-bridge-host64.exe") || equals(L"asio-bridge-host32.exe")) {
        return ShutdownRank::Host;
    }
    return ShutdownRank::Ignore;
}

ShutdownRank ShutdownRankForDescription(std::wstring_view file_description) noexcept {
    const std::wstring_view description = StripTaskManagerBitness(file_description);
    if (!FoldedEqualAt(description, 0, L"mediamonkey")) {
        return ShutdownRank::Ignore;
    }
    if (ContainsFolded(description.substr(std::wstring_view(L"mediamonkey").size()), L"engine")) {
        return ShutdownRank::Engine;
    }
    return ShutdownRank::MediaMonkey;
}

bool IsMediaMonkeyPlayerImage(std::wstring_view image_name) noexcept {
    if (ContainsFolded(image_name, L"asio-bridge-host")) {
        return false;
    }
    return ContainsFolded(image_name, L"mediamonkey");
}

bool IsProcessUnderMediaMonkey(std::wstring_view image_path, std::wstring_view mm_dir) noexcept {
    if (image_path.empty() || mm_dir.empty() || image_path.size() < mm_dir.size()) {
        return false;
    }
    if (!FoldedEqualAt(image_path, 0, mm_dir)) {
        return false;
    }
    if (image_path.size() == mm_dir.size()) {
        return true;
    }
    const wchar_t next = image_path[mm_dir.size()];
    return next == L'\\' || next == L'/';
}

std::uint32_t ServiceStopBudgetMs(std::uint32_t wait_hint_ms) noexcept {
    if (wait_hint_ms < kServiceStopFloorMs) {
        return kServiceStopFloorMs;
    }
    if (wait_hint_ms > kServiceStopCapMs) {
        return kServiceStopCapMs;
    }
    return wait_hint_ms;
}

ServiceAction PlanServiceChange(ServiceState state, ServiceStartMode start_mode) noexcept {
    ServiceAction action;
    if (state == ServiceState::Absent || state == ServiceState::Stopped) {
        return action;
    }
    if (state == ServiceState::StopPending) {
        action.wait_until_stopped = true;
        return action;
    }
    action.stop = true;
    action.wait_until_stopped = true;
    action.start_when_finished = start_mode != ServiceStartMode::Disabled;
    return action;
}

bool PathIsReparsePoint(const std::filesystem::path& path) {
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

CleanupReport CleanupSharedConfigDir(const std::filesystem::path& directory) {
    return CleanupShared(directory, PathIsReparsePoint);
}

CleanupReport CleanupSharedConfigDir(const std::filesystem::path& directory, const ReparseQuery& is_reparse) {
    return CleanupShared(directory, is_reparse);
}

CleanupReport CleanupUserRuntimeDir(const std::filesystem::path& directory) {
    return CleanupUser(directory, PathIsReparsePoint);
}

CleanupReport CleanupUserRuntimeDir(const std::filesystem::path& directory, const ReparseQuery& is_reparse) {
    return CleanupUser(directory, is_reparse);
}

}  // namespace mmb::install
