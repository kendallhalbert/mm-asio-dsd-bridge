#pragma once

// Decisions the MSI custom actions share with Catch2. Nothing here talks to
// Windows Installer, starts a process, or loads an ASIO driver.

#include "common/asio_registry.hpp"
#include "common/config.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mmb::install {

inline constexpr char kProbeOfflineStatus[] = "Driver registered; DAC currently offline";
inline constexpr wchar_t kNot32BitMessage[] =
    L"This MediaMonkey is not a 32-bit build; the ASIO DSD Bridge plugin cannot load in it.";

inline constexpr std::uint16_t kPeMachineI386 = 0x014C;
inline constexpr std::uint16_t kPeMachineAmd64 = 0x8664;

// Where one install puts the binaries. `mm_dir` is the MediaMonkey folder
// (the one that contains MediaMonkey.exe). `install_folder` is
// %ProgramFiles%\mm-asio-dsd-bridge, also written to InstallDir so the 32-bit
// plugin can find the hosts.
struct InstallLayout {
    std::wstring host64;
    std::wstring host32;
    std::wstring mmip;
    std::wstring plugin;
    std::wstring addon_directory;
    std::wstring toolbar_icon;

    bool operator==(const InstallLayout&) const = default;
};

InstallLayout LayoutFor(const std::filesystem::path& mm_dir, const std::filesystem::path& install_folder);

// Folders MediaMonkey 2024 scans for a user addon. A regular install always
// uses %APPDATA%\MediaMonkey5\Scripts\mmAsioDsdBridge (the data folder measured
// on the test computer). A portable install also uses
// [MM_DIR]\Portable\Scripts\mmAsioDsdBridge. `portable_directory` is true when
// that Portable folder exists and is not a reparse point. An empty
// `roaming_appdata` omits the regular path.
std::vector<std::filesystem::path> UserAddonDirectories(
    const std::filesystem::path& mm_dir,
    const std::filesystem::path& roaming_appdata,
    bool portable_directory);

struct PeHeader {
    bool is_pe = false;
    std::uint16_t machine = 0;
};

// Reads the Machine field. `is_pe` is false when the file is missing or is
// not a PE image.
PeHeader ReadPeMachine(const std::filesystem::path& path);

struct DetectResult {
    bool found = false;
    std::filesystem::path directory;
    std::wstring error;
};

// First candidate that contains MediaMonkey.exe, a Plugins directory, and a
// 32-bit MediaMonkeyEngine.exe (or MediaMonkey.exe when the engine is absent).
// A 64-bit install is skipped so a later 32-bit candidate can still win. When
// every existing install is 64-bit, `error` is kNot32BitMessage.
DetectResult DetectMediaMonkey(const std::vector<std::filesystem::path>& candidates);

struct ValidateResult {
    bool ok = false;
    std::wstring error;
};

// `directory` must contain MediaMonkey.exe. Plugins and Scripts must be
// writable, and are created when they are absent. The same PE rule as
// DetectMediaMonkey applies.
ValidateResult ValidateMediaMonkeyDir(const std::filesystem::path& directory);

struct ProbeVote {
    std::string clsid;
    bool online = false;
};

// Remembered CLSID wins when it is still registered. Otherwise the only
// registered driver wins. Otherwise the only driver whose vote says online.
// `votes` empty means nobody was probed.
std::string ChooseDefaultDriver(
    const std::vector<AsioDriverEntry>& drivers,
    std::string_view remembered,
    const std::vector<ProbeVote>& votes);

struct ProbeSuggestion {
    // False: leave DSD_MODE and BIT_ORDER alone (offline, timeout, or junk).
    bool apply = false;
    std::string status;
    DsdMode dsd_mode = DsdMode::Auto;
    BitOrder bit_order = BitOrder::Auto;
};

// `output` is the host's stdout. Native DSD at one or more rates selects Auto.
// An online driver with no usable native rate selects ForceDoP. Bit order stays
// Auto either way: the host reads the sample type the driver reports.
ProbeSuggestion InterpretProbeOutput(std::string_view output, bool timed_out);

struct InstallChoices {
    std::string active_driver_clsid;
    DsdMode dsd_mode = DsdMode::Auto;
    BitOrder bit_order = BitOrder::Auto;
    int silence_ms = kDefaultSilenceMs;
    WasapiMode wasapi_mode = WasapiMode::Shared;
    int settle_ms = kDefaultSettleMs;
    LogLevel log_level = kDefaultLogLevel;
    // Upgrade / reinstall: write the selected driver's profile. A fresh file
    // writes it whenever the CLSID is set, whether or not this is true.
    bool apply_profile = false;
    // Upgrade / reinstall: write wasapi_mode and settle_ms. wasapi_device_id
    // and log_level are never overwritten once a file exists.
    bool apply_globals = false;

    bool operator==(const InstallChoices&) const = default;
};

struct InstallChoiceText {
    std::string clsid;
    std::string dsd_mode;
    std::string bit_order;
    std::string silence_ms;
    std::string wasapi_mode;
    std::string settle_ms;
    std::string log_level;
    bool apply_profile = false;
    bool apply_globals = false;
};

// Empty strings take the defaults. A non-empty string that is not a legal
// value fails.
std::optional<InstallChoices> ParseInstallChoices(const InstallChoiceText& text, std::string* error);

// `existing` null means the file is absent (fresh install). An existing file
// keeps log_level, wasapi_device_id, every stored driver profile, and, unless
// apply_globals is set, wasapi_mode and settle_ms.
std::optional<BridgeConfig> MergeInstalledConfig(
    const BridgeConfig* existing,
    const InstallChoices& choices,
    std::string* error);

// True only for a full uninstall that is not the removal half of a major upgrade.
bool ShouldCleanupOnUninstall(bool remove_all, bool upgrading) noexcept;

// Setup closes the player window, then the engine that holds the plugin, then
// any ASIO host still running.
enum class ShutdownRank { MediaMonkey = 0, Engine = 1, Host = 2, Ignore = 3 };

ShutdownRank ShutdownRankFor(std::wstring_view image_name) noexcept;

// Task Manager's Processes tab shows the executable's FileDescription and
// appends its own "(32 bit)" marker. MediaMonkey 2024's player is described
// as "MediaMonkey 2024".
ShutdownRank ShutdownRankForDescription(std::wstring_view file_description) noexcept;

// Image names for the player, the engine, and MediaMonkey's COM server.
// ASIO bridge hosts are not players.
bool IsMediaMonkeyPlayerImage(std::wstring_view image_name) noexcept;

// True when `image_path` is `mm_dir` or a file inside that directory.
bool IsProcessUnderMediaMonkey(std::wstring_view image_path, std::wstring_view mm_dir) noexcept;

// MediaMonkey 2024's Wi-Fi sync service. Its image is MediaMonkeyEngine.exe.
inline constexpr wchar_t kMediaMonkeyServiceName[] = L"MediaMonkey5Service";

// SCM states that matter for replacing out_asio_bridge.dll. Unknown is any
// status code this installer does not name.
enum class ServiceState {
    Absent = 0,
    Stopped,
    StopPending,
    StartPending,
    Running,
    ContinuePending,
    PausePending,
    Paused,
    Unknown,
};

enum class ServiceStartMode { Enabled = 0, Disabled };

// MediaMonkey5Service can take well over 30 seconds to leave Running.
// The stop wait is at least three minutes. A larger service wait hint is
// honored up to five minutes.
inline constexpr std::uint32_t kServiceStopFloorMs = 180000;
inline constexpr std::uint32_t kServiceStopCapMs = 300000;

std::uint32_t ServiceStopBudgetMs(std::uint32_t wait_hint_ms) noexcept;

// stop: send SERVICE_CONTROL_STOP.
// wait_until_stopped: poll until the service reports Stopped before files move.
// start_when_finished: start it again after the files are in place.
struct ServiceAction {
    bool stop = false;
    bool wait_until_stopped = false;
    bool start_when_finished = false;

    bool operator==(const ServiceAction&) const = default;
};

// A missing or already-stopped service is left alone. A disabled service that
// is running is stopped for the file copy and is not started. Stop-pending
// is waited out and not started. Every other live state is stopped and,
// unless the start mode is Disabled, started again.
ServiceAction PlanServiceChange(ServiceState state, ServiceStartMode start_mode) noexcept;

struct CleanupReport {
    bool skipped_reparse = false;
    bool removed_directory = false;
    bool left_non_empty = false;
    std::vector<std::wstring> deleted;
    std::vector<std::wstring> notes;
};

using ReparseQuery = std::function<bool(const std::filesystem::path&)>;

bool PathIsReparsePoint(const std::filesystem::path& path);

// Deletes asio-bridge.json and asio-bridge.json.tmp by name, then
// RemoveDirectory on `directory`. Never walks into other names. A reparse
// point is left untouched.
CleanupReport CleanupSharedConfigDir(const std::filesystem::path& directory);
CleanupReport CleanupSharedConfigDir(const std::filesystem::path& directory, const ReparseQuery& is_reparse);

// Deletes session.json and the files directly inside logs\, then removes
// logs\ and, when nothing else remains, the parent directory.
CleanupReport CleanupUserRuntimeDir(const std::filesystem::path& directory);
CleanupReport CleanupUserRuntimeDir(const std::filesystem::path& directory, const ReparseQuery& is_reparse);

}  // namespace mmb::install
