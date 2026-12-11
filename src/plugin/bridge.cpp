#include "plugin/bridge.hpp"

#include "plugin/config_dialog.hpp"
#include "plugin/dsd_pace.hpp"
#include "plugin/host_process.hpp"
#include "plugin/http_server.hpp"
#include "plugin/track_router.hpp"
#include "plugin/wasapi_devices.hpp"
#include "plugin/wasapi_sink.hpp"

#include "common/asio_registry.hpp"
#include "common/clsid.hpp"
#include "common/logger.hpp"
#include "common/text.hpp"

#include <bcrypt.h>

#include <shellapi.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace mmb::plugin {
namespace {

constexpr int kPcmBufferMs = 500;
constexpr DWORD kProbeTimeoutMs = 3000;

std::int64_t NowMs() {
    return static_cast<std::int64_t>(::GetTickCount64());
}

std::int64_t QpcAfter(std::int64_t started) {
    static const std::int64_t frequency = [] {
        LARGE_INTEGER value{};
        ::QueryPerformanceFrequency(&value);
        return value.QuadPart > 0 ? value.QuadPart : 1;
    }();
    LARGE_INTEGER now{};
    ::QueryPerformanceCounter(&now);
    std::int64_t ticks = now.QuadPart - started;
    if (ticks < 0) {
        ticks = 0;
    }
    std::int64_t ms = ticks * 1000 / frequency;
    if (ms > 500) {
        ms = 500;
    }
    return ms;
}

std::filesystem::path EnvPath(const wchar_t* name) {
    wchar_t buffer[32768];
    const DWORD got = ::GetEnvironmentVariableW(name, buffer, static_cast<DWORD>(std::size(buffer)));
    if (got == 0 || got >= std::size(buffer)) {
        return {};
    }
    return std::filesystem::path(buffer);
}

std::filesystem::path ThisModulePath() {
    HMODULE module = nullptr;
    // The address is inside this DLL, so the lookup does not depend on the file name MediaMonkey used.
    const auto* self = reinterpret_cast<LPCWSTR>(reinterpret_cast<const void*>(&ThisModulePath));
    if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, self,
                             &module) == FALSE) {
        module = ::GetModuleHandleW(L"out_asio_bridge.dll");
    }
    wchar_t buffer[4096];
    const DWORD got = module == nullptr ? 0 : ::GetModuleFileNameW(module, buffer, static_cast<DWORD>(std::size(buffer)));
    if (got == 0 || got >= std::size(buffer)) {
        return {};
    }
    return std::filesystem::path(buffer);
}

std::filesystem::path ModuleDirectory() {
    const std::filesystem::path path = ThisModulePath();
    return path.empty() ? path : path.parent_path();
}

std::filesystem::path EngineDirectory() {
    wchar_t buffer[4096];
    const DWORD got = ::GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (got == 0 || got >= std::size(buffer)) {
        return {};
    }
    return std::filesystem::path(buffer).parent_path();
}

std::filesystem::path InstallDirectory() {
    HKEY key = nullptr;
    // A 32-bit process must open this key in the 64-bit registry view. Without
    // KEY_WOW64_64KEY, WOW6432Node is redirected a second time.
    const LSTATUS opened = ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\mm-asio-dsd-bridge", 0,
                                           KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key);
    if (opened != ERROR_SUCCESS) {
        return {};
    }
    wchar_t buffer[4096];
    DWORD bytes = sizeof(buffer);
    DWORD type = 0;
    const LSTATUS read = ::RegQueryValueExW(key, L"InstallDir", nullptr, &type, reinterpret_cast<LPBYTE>(buffer), &bytes);
    ::RegCloseKey(key);
    if (read != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || buffer[0] == L'\0') {
        return {};
    }
    buffer[std::size(buffer) - 1] = L'\0';
    return std::filesystem::path(buffer);
}

int BitnessFor(const std::string& clsid) {
    if (!clsid.empty()) {
        for (const AsioDriverEntry& driver : EnumerateAsioDrivers()) {
            if (mmb::EqualsIgnoreCaseAscii(driver.clsid, clsid)) {
                return driver.PreferredBitness();
            }
        }
    }
    return 64;
}

const wchar_t* HostFileName(int bitness) {
    return bitness == 32 ? L"asio-bridge-host32.exe" : L"asio-bridge-host64.exe";
}

bool FilePresent(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::exists(path, error) && !error;
}

// Installed copies live in the registry InstallDir. With no installer, the field
// kit's host folder may sit beside this DLL, beside the Plugins folder, or
// beside MediaMonkeyEngine.exe. The first copy that exists is the one started.
std::vector<std::filesystem::path> HostSearchDirs() {
    std::vector<std::filesystem::path> dirs;
    const auto add = [&dirs](const std::filesystem::path& dir) {
        if (dir.empty()) {
            return;
        }
        for (const std::filesystem::path& existing : dirs) {
            if (_wcsicmp(existing.c_str(), dir.c_str()) == 0) {
                return;
            }
        }
        dirs.push_back(dir);
    };
    const auto add_place = [&add](const std::filesystem::path& dir) {
        add(dir);
        if (!dir.empty()) {
            add(dir / L"host");
        }
    };
    add_place(InstallDirectory());
    const std::filesystem::path module_dir = ModuleDirectory();
    add_place(module_dir);
    if (!module_dir.empty()) {
        add_place(module_dir.parent_path());
    }
    add_place(EngineDirectory());
    return dirs;
}

std::filesystem::path HostExecutable(int bitness) {
    const wchar_t* name = HostFileName(bitness);
    std::filesystem::path fallback;
    for (const std::filesystem::path& dir : HostSearchDirs()) {
        const std::filesystem::path candidate = dir / name;
        if (fallback.empty()) {
            fallback = candidate;
        }
        if (FilePresent(candidate)) {
            return candidate;
        }
    }
    return fallback.empty() ? std::filesystem::path(name) : fallback;
}

std::string DescribeHostSearch(int bitness) {
    const wchar_t* name = HostFileName(bitness);
    const std::filesystem::path loaded = ThisModulePath();
    std::string text = "loaded from " + (loaded.empty() ? std::string("(unknown)") : mmb::Utf8FromWide(loaded.wstring()));
    const std::vector<std::filesystem::path> dirs = HostSearchDirs();
    text += "; looked for";
    if (dirs.empty()) {
        text += " ";
        text += mmb::Utf8FromWide(name);
        return text;
    }
    for (const std::filesystem::path& dir : dirs) {
        text += " ";
        text += mmb::Utf8FromWide((dir / name).wstring());
        text += ";";
    }
    return text;
}

std::string RandomToken() {
    unsigned char bytes[32];
    if (::BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        return {};
    }
    constexpr char kHex[] = "0123456789abcdef";
    std::string token(64, '0');
    for (std::size_t index = 0; index < sizeof(bytes); ++index) {
        token[index * 2] = kHex[bytes[index] >> 4];
        token[index * 2 + 1] = kHex[bytes[index] & 0x0F];
    }
    return token;
}

bool TokenMatches(std::string_view presented, std::string_view expected) {
    unsigned diff = static_cast<unsigned>(presented.size() ^ expected.size());
    const std::size_t count = std::max(presented.size(), expected.size());
    for (std::size_t index = 0; index < count; ++index) {
        const unsigned char left = index < presented.size() ? static_cast<unsigned char>(presented[index]) : 0;
        const unsigned char right = index < expected.size() ? static_cast<unsigned char>(expected[index]) : 0;
        diff |= static_cast<unsigned>(left ^ right);
    }
    return diff == 0;
}

bool IsDsdCarrierRate(int rate) noexcept {
    return rate == 88200 || rate == 176400 || rate == 352800 || rate == 705600;
}

struct SessionFile {
    bool parsed = false;
    int port = 0;
    unsigned long pid = 0;
};

SessionFile ReadSession(const std::filesystem::path& path) {
    SessionFile file;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return file;
    }
    std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    try {
        const nlohmann::json json = nlohmann::json::parse(text);
        if (!json.is_object() || !json.contains("pid") || !json["pid"].is_number_integer() || json["pid"].get<std::int64_t>() < 0) {
            return file;
        }
        file.pid = json["pid"].get<unsigned long>();
        file.port = json.value("port", 0);
        file.parsed = true;
    } catch (const std::exception&) {
        return file;
    }
    return file;
}

bool WriteSession(const std::filesystem::path& path, int port, const std::string& token, unsigned long pid) {
    std::error_code ignored;
    std::filesystem::create_directories(path.parent_path(), ignored);
    nlohmann::ordered_json json = nlohmann::ordered_json::object();
    json["port"] = port;
    json["token"] = token;
    json["pid"] = pid;
    const std::string text = json.dump(2);
    const std::filesystem::path temp = path.native() + L".tmp";
    {
        std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
        if (!stream) {
            return false;
        }
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        stream.flush();
        if (!stream) {
            return false;
        }
    }
    if (::MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) == FALSE) {
        ::DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

void Fail(HttpResponse& response, int status, const std::string& error) {
    response.status = status;
    response.body = nlohmann::json{{"ok", false}, {"error", error}}.dump();
}

void Ok(HttpResponse& response) {
    response.status = 200;
    response.body = "{\"ok\":true}";
}

std::string DrainPipe(HANDLE pipe) {
    std::string output;
    DWORD available = 0;
    while (::PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) != FALSE && available > 0) {
        char buffer[1024];
        const DWORD ask = available > sizeof(buffer) ? static_cast<DWORD>(sizeof(buffer)) : available;
        DWORD got = 0;
        if (::ReadFile(pipe, buffer, ask, &got, nullptr) == FALSE || got == 0) {
            break;
        }
        output.append(buffer, got);
    }
    return output;
}

// `timeout_ms` 0 returns as soon as the process is running. Otherwise the
// process is waited on and, when `capture` is set, its stdout is returned.
struct Spawned {
    bool started = false;
    bool timed_out = false;
    std::string output;
    std::string error;
};

Spawned SpawnHost(const std::filesystem::path& exe, const std::wstring& arguments, DWORD timeout_ms, bool capture) {
    Spawned spawned;
    const int bitness = _wcsicmp(exe.filename().c_str(), L"asio-bridge-host32.exe") == 0 ? 32 : 64;
    if (exe.empty() || !FilePresent(exe)) {
        spawned.error = "the ASIO host executable was not found: " + DescribeHostSearch(bitness);
        return spawned;
    }
    SECURITY_ATTRIBUTES inherit{};
    inherit.nLength = sizeof(inherit);
    inherit.bInheritHandle = TRUE;
    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (capture) {
        if (::CreatePipe(&read_pipe, &write_pipe, &inherit, 0) == FALSE) {
            spawned.error = "the probe pipe could not be created";
            return spawned;
        }
        ::SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);
    }

    std::wstring command = L"\"" + exe.wstring() + L"\" " + arguments;
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    if (capture) {
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = write_pipe;
        startup.hStdError = write_pipe;
        startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    }
    PROCESS_INFORMATION info{};
    const DWORD flags = capture ? CREATE_NO_WINDOW : 0;
    const BOOL created = ::CreateProcessW(exe.c_str(), buffer.data(), nullptr, nullptr, capture ? TRUE : FALSE, flags,
                                          nullptr, nullptr, &startup, &info);
    if (write_pipe != nullptr) {
        ::CloseHandle(write_pipe);
        write_pipe = nullptr;
    }
    if (created == FALSE) {
        if (read_pipe != nullptr) {
            ::CloseHandle(read_pipe);
        }
        spawned.error = "the ASIO host could not be started";
        return spawned;
    }
    ::CloseHandle(info.hThread);
    spawned.started = true;
    if (timeout_ms == 0) {
        ::CloseHandle(info.hProcess);
        if (read_pipe != nullptr) {
            ::CloseHandle(read_pipe);
        }
        return spawned;
    }

    const DWORD began = ::GetTickCount();
    for (;;) {
        if (read_pipe != nullptr) {
            spawned.output += DrainPipe(read_pipe);
        }
        const DWORD wait = ::WaitForSingleObject(info.hProcess, 50);
        if (wait == WAIT_OBJECT_0) {
            if (read_pipe != nullptr) {
                spawned.output += DrainPipe(read_pipe);
            }
            break;
        }
        if (::GetTickCount() - began >= timeout_ms) {
            spawned.timed_out = true;
            ::TerminateProcess(info.hProcess, 1);
            ::WaitForSingleObject(info.hProcess, 1000);
            break;
        }
    }
    ::CloseHandle(info.hProcess);
    if (read_pipe != nullptr) {
        ::CloseHandle(read_pipe);
    }
    return spawned;
}

}  // namespace

struct Bridge::State {
    std::mutex mu;
    std::condition_variable route_cv;
    bool inited = false;
    bool owns_session = false;

    std::uint64_t epoch = 0;
    std::filesystem::path config_path;
    std::filesystem::path session_path;
    std::filesystem::path log_path;
    std::string token;
    BridgeConfig config;
    Logger logger;

    TrackRouter router;
    WasapiSink sink;
    HostProcess host;

    bool open = false;
    bool dsd = false;
    bool paused = false;
    // Set when the ASIO host is stopped. The next PCM open waits for the saved
    // endpoint, because MediaMonkey closes the DSF track before it opens PCM.
    bool pcm_device_returning = false;
    std::atomic<int> open_flag{0};
    std::atomic<int> dsd_flag{0};
    std::atomic<int> paused_flag{0};
    std::atomic<int> written_ms{0};
    std::atomic<int> seek_floor{0};

    WasapiSink::Format format{};
    int lead_ms = kDefaultLeadMs;
    int bytes_per_second = 0;
    std::int64_t base_ms = 0;
    std::int64_t accepted_bytes = 0;
    int volume = 255;
    int pan = 0;

    HttpServer server;
};

Bridge::State& Bridge::state() {
    static State storage;
    return storage;
}

const Bridge::State& Bridge::state() const {
    return const_cast<Bridge*>(this)->state();
}

namespace {

void Note(Bridge::State& state, LogLevel level, std::string_view component, std::string_view message) {
    state.logger.Log(level, component, mmb::RedactSecret(message, state.token));
}

void PublishWritten(Bridge::State& state) {
    if (state.bytes_per_second <= 0) {
        const std::int64_t ms = std::clamp(state.base_ms, std::int64_t{0}, static_cast<std::int64_t>(INT_MAX));
        state.written_ms.store(static_cast<int>(ms), std::memory_order_relaxed);
        return;
    }
    const std::int64_t ms = state.base_ms + state.accepted_bytes * 1000 / state.bytes_per_second;
    state.written_ms.store(static_cast<int>(std::clamp(ms, std::int64_t{0}, static_cast<std::int64_t>(INT_MAX))),
                           std::memory_order_relaxed);
}

int WrittenMs(const Bridge::State& state) {
    return state.written_ms.load(std::memory_order_relaxed);
}

int HeardMs(const Bridge::State& state) {
    if (state.dsd_flag.load(std::memory_order_relaxed) == 0) {
        return state.sink.output_time_ms();
    }
    const HostView view = state.host.View();
    if (!view.valid) {
        return state.seek_floor.load(std::memory_order_relaxed);
    }
    std::int64_t position = static_cast<std::int64_t>(view.position_ms);
    if (view.eof && view.duration_ms > 0) {
        position = static_cast<std::int64_t>(view.duration_ms);
    } else if (view.playing && state.paused_flag.load(std::memory_order_relaxed) == 0) {
        position += QpcAfter(view.qpc);
    }
    const int floor = state.seek_floor.load(std::memory_order_relaxed);
    if (position < floor) {
        position = floor;
    }
    if (view.duration_ms > 0 && position > static_cast<std::int64_t>(view.duration_ms)) {
        position = static_cast<std::int64_t>(view.duration_ms);
    }
    if (position < 0) {
        position = 0;
    }
    if (position > INT_MAX) {
        position = INT_MAX;
    }
    return static_cast<int>(position);
}

void ClaimSession(Bridge::State& state) {
    if (state.server.port() <= 0 || state.token.empty()) {
        return;
    }
    const SessionFile existing = ReadSession(state.session_path);
    // The addon reads this one file. The engine that just started is the one
    // that will open the DAC, so it has to own the file. A recorded pid can
    // still look alive after that engine is gone (pid reuse, or a process we
    // cannot query), and leaving the file in place made this engine play PCM.
    if (existing.parsed && existing.pid != ::GetCurrentProcessId()) {
        Note(state, LogLevel::Info, "plugin",
             "replacing the session file left by pid " + std::to_string(existing.pid));
    }
    state.owns_session = WriteSession(state.session_path, state.server.port(), state.token, ::GetCurrentProcessId());
    if (!state.owns_session) {
        Note(state, LogLevel::Error, "plugin", "the session file could not be written");
    }
}

void ReleaseSession(Bridge::State& state) {
    if (!state.owns_session) {
        return;
    }
    const SessionFile existing = ReadSession(state.session_path);
    if (existing.parsed && existing.pid == ::GetCurrentProcessId()) {
        ::DeleteFileW(state.session_path.c_str());
    }
    state.owns_session = false;
}

enum class RouteResult { Ready, Failed, Retry };

RouteResult StartHost(Bridge::State& state, std::unique_lock<std::mutex>& lock, const std::string& path,
                      std::int64_t position_ms, std::uint64_t epoch) {
    if (state.epoch != epoch || !state.router.has_session()) {
        return RouteResult::Failed;
    }
    if (!mmb::IsValidClsid(state.config.active_driver_clsid)) {
        Note(state, LogLevel::Error, "plugin", "no ASIO driver is selected, so the DSF track cannot play");
        return RouteResult::Failed;
    }
    const std::string clsid = state.config.active_driver_clsid;
    const int bitness = BitnessFor(clsid);
    HostLaunch launch;
    launch.executable = HostExecutable(bitness);
    launch.file = path;
    launch.clsid = clsid;
    launch.profile = state.config.ProfileFor(clsid);
    launch.log_level = state.config.log_level;
    if (position_ms < 0) {
        position_ms = 0;
    }
    launch.start_ms = position_ms > 0xFFFFFFFFLL ? 0xFFFFFFFFu : static_cast<std::uint32_t>(position_ms);
    launch.start_paused = state.paused;
    const bool started_paused = state.paused;
    Note(state, LogLevel::Info, "plugin", "ASIO host executable " + mmb::Utf8FromWide(launch.executable.wstring()));
    lock.unlock();
    std::string error;
    const bool started = state.host.Start(launch, &error);
    lock.lock();
    if (!started) {
        if (error.find("the ASIO host executable was not found") != std::string::npos) {
            error = "the ASIO host executable was not found: " + DescribeHostSearch(bitness);
        }
        Note(state, LogLevel::Error, "plugin", error.empty() ? "the ASIO host did not start" : error);
        return RouteResult::Failed;
    }
    if (state.epoch != epoch || !state.router.has_session() || state.router.route_mode() != RouteMode::Dsd ||
        !mmb::EqualsIgnoreCaseAscii(state.router.session_path(), path)) {
        lock.unlock();
        state.host.Stop();
        lock.lock();
        return state.epoch == epoch ? RouteResult::Retry : RouteResult::Failed;
    }
    if (state.paused != started_paused) {
        const bool want = state.paused;
        lock.unlock();
        state.host.Pause(want, nullptr);
        lock.lock();
    }
    state.dsd = true;
    state.dsd_flag.store(1, std::memory_order_relaxed);
    Note(state, LogLevel::Info, "plugin", "DSF routed to the ASIO host (" + path + ")");
    return RouteResult::Ready;
}

bool RenderDeviceActive(const std::string& id) {
    std::string error;
    const std::vector<WasapiEndpoint> devices = EnumerateRenderDevices(&error);
    for (const WasapiEndpoint& device : devices) {
        if (mmb::EqualsIgnoreCaseAscii(device.id, id)) {
            return true;
        }
    }
    return false;
}

// The ASIO host can exit before the DAC's Windows endpoint is active again.
// Returns how long the poll ran.
int WaitForRenderDevice(const std::string& id) {
    constexpr int kReturnMs = 3000;
    const auto start = std::chrono::steady_clock::now();
    const auto deadline = start + std::chrono::milliseconds(kReturnMs);
    while (!RenderDeviceActive(id) && std::chrono::steady_clock::now() < deadline) {
        ::Sleep(50);
    }
    return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

std::string DescribeRenderDevices(const std::vector<WasapiEndpoint>& devices) {
    if (devices.empty()) {
        return "none";
    }
    std::string text;
    for (const WasapiEndpoint& device : devices) {
        if (!text.empty()) {
            text += "; ";
        }
        text += device.name.empty() ? device.id : device.name;
        if (device.is_default) {
            text += " [Windows default]";
        }
    }
    return text;
}

std::string RenderDeviceLabel(const std::vector<WasapiEndpoint>& devices, const std::string& id) {
    for (const WasapiEndpoint& device : devices) {
        const bool match = id.empty() ? device.is_default : mmb::EqualsIgnoreCaseAscii(device.id, id);
        if (!match) {
            continue;
        }
        std::string label = device.name.empty() ? device.id : device.name;
        if (device.is_default) {
            label += " [Windows default]";
        }
        return label;
    }
    return id.empty() ? std::string("Windows default") : id;
}

bool OpenWasapi(Bridge::State& state, std::int64_t position_ms) {
    std::string error;
    const std::vector<WasapiEndpoint> devices = EnumerateRenderDevices(&error);
    if (!error.empty()) {
        Note(state, LogLevel::Warn, "plugin", "playback devices could not be listed: " + error);
    }
    const DeviceChoice choice = ChooseDevice(state.config.wasapi_device_id, devices);
    if (choice.fell_back) {
        Note(state, LogLevel::Warn, "plugin",
             "PCM device \"" + state.config.wasapi_device_id + "\" is not available (active: " + DescribeRenderDevices(devices) +
                 "); using the Windows default");
    }
    bool fell_back = false;
    const bool exclusive = state.config.wasapi_mode == WasapiMode::Exclusive;
    if (!state.sink.Open(mmb::WideFromUtf8(choice.id), exclusive, state.format, kPcmBufferMs, state.volume, state.pan,
                         &fell_back, &error)) {
        Note(state, LogLevel::Error, "plugin", error.empty() ? "WASAPI did not open" : error);
        return false;
    }
    if (fell_back && !choice.fell_back) {
        Note(state, LogLevel::Warn, "plugin", "WASAPI opened the Windows default device");
    }
    if (position_ms > 0) {
        state.sink.Flush(static_cast<int>(std::min<std::int64_t>(position_ms, INT_MAX)));
    }
    state.dsd = false;
    state.dsd_flag.store(0, std::memory_order_relaxed);
    Note(state, LogLevel::Info, "plugin",
         std::string("PCM routed to WASAPI (") + (exclusive ? "exclusive" : "shared") + ") on \"" +
             RenderDeviceLabel(devices, choice.id) + "\"");
    return true;
}

RouteResult ApplyRoute(Bridge::State& state, std::unique_lock<std::mutex>& lock, std::int64_t position_ms, std::uint64_t epoch) {
    for (int pass = 0; pass < 4; ++pass) {
        if (state.epoch != epoch || !state.router.has_session()) {
            return RouteResult::Failed;
        }
        const RouteMode mode = state.router.route_mode();
        const std::string path = state.router.session_path();
        if (mode == RouteMode::Dsd) {
            if (state.sink.IsOpen()) {
                state.sink.Close();
                const int settle = std::clamp(state.config.settle_ms, 0, kMaxSettleMs);
                Note(state, LogLevel::Info, "plugin", "released WASAPI and settling for " + std::to_string(settle) + " ms");
                lock.unlock();
                if (settle > 0) {
                    ::Sleep(static_cast<DWORD>(settle));
                }
                lock.lock();
                continue;
            }
            if (state.host.running() && mmb::EqualsIgnoreCaseAscii(state.host.file(), path)) {
                state.dsd = true;
                state.dsd_flag.store(1, std::memory_order_relaxed);
                return RouteResult::Ready;
            }
            const RouteResult started = StartHost(state, lock, path, position_ms, epoch);
            if (started == RouteResult::Retry) {
                continue;
            }
            return started;
        }
        if (state.host.running()) {
            Note(state, LogLevel::Info, "plugin", "stopping the ASIO host before opening WASAPI");
            const std::string pcm_device = state.config.wasapi_device_id;
            state.pcm_device_returning = true;
            lock.unlock();
            state.host.Stop();
            int waited_ms = 0;
            if (!pcm_device.empty() && !RenderDeviceActive(pcm_device)) {
                waited_ms = WaitForRenderDevice(pcm_device);
            }
            lock.lock();
            state.pcm_device_returning = false;
            if (!pcm_device.empty()) {
                Note(state, LogLevel::Info, "plugin",
                     RenderDeviceActive(pcm_device) ? "PCM device returned after " + std::to_string(waited_ms) + " ms"
                                                    : "PCM device still missing after " + std::to_string(waited_ms) + " ms");
            }
            if (state.epoch != epoch || !state.router.has_session()) {
                return RouteResult::Failed;
            }
            continue;
        }
        if (state.pcm_device_returning && !state.config.wasapi_device_id.empty()) {
            const std::string pcm_device = state.config.wasapi_device_id;
            state.pcm_device_returning = false;
            if (!RenderDeviceActive(pcm_device)) {
                Note(state, LogLevel::Info, "plugin", "waiting for the PCM device to return after ASIO");
                lock.unlock();
                const int waited_ms = WaitForRenderDevice(pcm_device);
                const bool back = RenderDeviceActive(pcm_device);
                lock.lock();
                Note(state, LogLevel::Info, "plugin",
                     back ? "PCM device returned after " + std::to_string(waited_ms) + " ms"
                          : "PCM device still missing after " + std::to_string(waited_ms) + " ms");
                if (state.epoch != epoch || !state.router.has_session()) {
                    return RouteResult::Failed;
                }
            }
        }
        if (state.sink.IsOpen()) {
            state.dsd = false;
            state.dsd_flag.store(0, std::memory_order_relaxed);
            return RouteResult::Ready;
        }
        return OpenWasapi(state, position_ms) ? RouteResult::Ready : RouteResult::Failed;
    }
    return RouteResult::Failed;
}

void TearDown(Bridge::State& state, std::unique_lock<std::mutex>& lock) {
    if (state.sink.IsOpen()) {
        state.sink.Close();
    }
    if (state.host.running()) {
        state.pcm_device_returning = true;
    }
    lock.unlock();
    state.host.Stop();
    lock.lock();
    state.dsd = false;
    state.dsd_flag.store(0, std::memory_order_relaxed);
}

std::string StatusText(const Bridge::State& state) {
    if (!state.open) {
        return "Idle";
    }
    if (!state.dsd) {
        if (state.router.route_source() == RouteSource::None) {
            return "WASAPI PCM (track path unknown)";
        }
        return "WASAPI PCM";
    }
    const HostView view = state.host.View();
    if (!view.mode.empty()) {
        return view.mode;
    }
    return "DSD";
}

void HandleTrack(Bridge::State& state, std::unique_lock<std::mutex>& lock, const HttpRequest& request, HttpResponse& response) {
    const nlohmann::json body = nlohmann::json::parse(request.body.empty() ? "{}" : request.body);
    if (!body.is_object() || !body.contains("path") || !body["path"].is_string()) {
        Fail(response, 400, "path is required");
        return;
    }
    const std::string path = body["path"].get<std::string>();
    if (path.size() > 32768) {
        Fail(response, 400, "path is too long");
        return;
    }
    std::optional<std::string> next_path;
    if (body.contains("next_path") && !body["next_path"].is_null()) {
        if (!body["next_path"].is_string()) {
            Fail(response, 400, "next_path must be a string");
            return;
        }
        next_path = body["next_path"].get<std::string>();
    }
    const TrackNotice notice = state.router.Notify(path, std::move(next_path), NowMs());
    state.route_cv.notify_all();
    if (notice == TrackNotice::SwitchToDsd || notice == TrackNotice::SwitchToPcm) {
        Note(state, LogLevel::Info, "plugin",
             std::string("late track notification corrected the route to ") + (notice == TrackNotice::SwitchToDsd ? "DSD" : "PCM"));
        ApplyRoute(state, lock, HeardMs(state), state.epoch);
    }
    Ok(response);
}

void HandleState(Bridge::State& state, HttpResponse& response) {
    state.router.NoteAddon();
    std::string enum_error;
    const std::vector<WasapiEndpoint> devices = EnumerateRenderDevices(&enum_error);
    bool available = true;
    if (!state.config.wasapi_device_id.empty()) {
        available = false;
        for (const WasapiEndpoint& device : devices) {
            if (mmb::EqualsIgnoreCaseAscii(device.id, state.config.wasapi_device_id)) {
                available = true;
                break;
            }
        }
    }
    nlohmann::ordered_json drivers = nlohmann::ordered_json::array();
    for (const AsioDriverEntry& driver : EnumerateAsioDrivers()) {
        drivers.push_back({{"clsid", driver.clsid},
                           {"description", driver.description},
                           {"bitness", driver.PreferredBitness()}});
    }
    nlohmann::ordered_json listed = nlohmann::ordered_json::array();
    for (const WasapiEndpoint& device : devices) {
        listed.push_back({{"id", device.id}, {"name", device.name}, {"is_default", device.is_default}});
    }
    nlohmann::ordered_json json = nlohmann::ordered_json::object();
    json["ok"] = true;
    json["clsid"] = state.config.active_driver_clsid;
    json["log_level"] = std::string(mmb::ToString(state.config.log_level));
    json["drivers"] = std::move(drivers);
    json["wasapi_device_id"] = state.config.wasapi_device_id;
    json["wasapi_devices"] = std::move(listed);
    json["wasapi_device_available"] = available;
    json["addon_connected"] = state.router.addon_connected();
    json["route_source"] = std::string(ToString(state.router.route_source()));
    json["status"] = StatusText(state);
    response.status = 200;
    response.body = json.dump();
}

void HandleDriver(Bridge::State& state, std::unique_lock<std::mutex>& lock, const HttpRequest& request, HttpResponse& response) {
    const nlohmann::json body = nlohmann::json::parse(request.body.empty() ? "{}" : request.body);
    if (!body.is_object() || !body.contains("clsid") || !body["clsid"].is_string()) {
        Fail(response, 400, "clsid is required");
        return;
    }
    const std::string clsid = body["clsid"].get<std::string>();
    if (!mmb::IsValidClsid(clsid)) {
        Fail(response, 400, "clsid is not valid");
        return;
    }
    BridgeConfig next = state.config;
    next.active_driver_clsid = mmb::NormalizeClsid(clsid);
    std::string error;
    if (!SaveConfigAtomic(state.config_path, next, &error)) {
        Fail(response, 500, error.empty() ? "the configuration could not be saved" : error);
        return;
    }
    const bool changed = !mmb::EqualsIgnoreCaseAscii(state.config.active_driver_clsid, next.active_driver_clsid);
    state.config = std::move(next);
    // A repeated POST of the current CLSID is the single-DAC respawn. The
    // position is taken first: Stop clears the host clock.
    if (state.open && state.dsd) {
        Note(state, LogLevel::Info, "plugin",
             (changed ? "switching the ASIO driver to " : "reopening the ASIO driver ") + state.config.active_driver_clsid);
        const std::string path = state.router.session_path();
        const std::int64_t position = HeardMs(state);
        lock.unlock();
        state.host.Stop();
        lock.lock();
        if (state.open && state.router.route_mode() == RouteMode::Dsd) {
            StartHost(state, lock, path, position, state.epoch);
        }
    }
    Ok(response);
}

void HandleWasapiDevice(Bridge::State& state, const HttpRequest& request, HttpResponse& response) {
    const nlohmann::json body = nlohmann::json::parse(request.body.empty() ? "{}" : request.body);
    if (!body.is_object() || !body.contains("id") || !body["id"].is_string()) {
        Fail(response, 400, "id is required");
        return;
    }
    const std::string id = body["id"].get<std::string>();
    if (!mmb::IsValidWasapiDeviceId(id)) {
        Fail(response, 400, "id is not a valid device id");
        return;
    }
    BridgeConfig next = state.config;
    next.wasapi_device_id = id;
    std::string error;
    if (!SaveConfigAtomic(state.config_path, next, &error)) {
        Fail(response, 500, error.empty() ? "the configuration could not be saved" : error);
        return;
    }
    state.config = std::move(next);
    Note(state, LogLevel::Info, "plugin", id.empty() ? "PCM device set to the Windows default" : "PCM device updated");
    Ok(response);
}

void HandleLog(Bridge::State& state, const HttpRequest& request, HttpResponse& response) {
    const nlohmann::json body = nlohmann::json::parse(request.body.empty() ? "{}" : request.body);
    if (!body.is_object() || !body.contains("level") || !body["level"].is_string() || !body.contains("msg") ||
        !body["msg"].is_string()) {
        Fail(response, 400, "level and msg are required");
        return;
    }
    const std::optional<LogLevel> level = mmb::ParseLogLevel(body["level"].get<std::string>());
    if (!level) {
        Fail(response, 400, "level is not valid");
        return;
    }
    Note(state, *level, "addon", body["msg"].get<std::string>());
    Ok(response);
}

void Handle(Bridge::State& state, const HttpRequest& request, HttpResponse& response) {
    if (request.method == "OPTIONS") {
        response.status = 204;
        response.body.clear();
        return;
    }
    if (!TokenMatches(request.Header("x-bridge-token"), state.token)) {
        Fail(response, 401, "unauthorized");
        Note(state, LogLevel::Warn, "plugin", "rejected an HTTP request with a missing or wrong token");
        return;
    }

    std::unique_lock<std::mutex> lock(state.mu);
    if (!state.inited) {
        Fail(response, 503, "stopped");
        return;
    }
    state.router.NoteAddon();
    try {
        if (request.method == "POST" && request.target == "/v1/track") {
            HandleTrack(state, lock, request, response);
        } else if (request.method == "GET" && request.target == "/v1/state") {
            HandleState(state, response);
        } else if (request.method == "POST" && request.target == "/v1/driver") {
            HandleDriver(state, lock, request, response);
        } else if (request.method == "POST" && request.target == "/v1/wasapi-device") {
            HandleWasapiDevice(state, request, response);
        } else if (request.method == "POST" && request.target == "/v1/control-panel") {
            const std::string clsid = state.config.active_driver_clsid;
            if (!mmb::IsValidClsid(clsid)) {
                Fail(response, 400, "no ASIO driver is selected");
                return;
            }
            const std::filesystem::path exe = HostExecutable(BitnessFor(clsid));
            lock.unlock();
            const Spawned spawned = SpawnHost(exe, L"--control-panel " + mmb::WideFromUtf8(clsid), 0, false);
            lock.lock();
            if (!spawned.started) {
                Fail(response, 500, spawned.error.empty() ? "the control panel could not be opened" : spawned.error);
                return;
            }
            Ok(response);
        } else if (request.method == "POST" && request.target == "/v1/log") {
            HandleLog(state, request, response);
        } else if (request.method == "POST" && request.target == "/v1/open-logs") {
            const std::filesystem::path dir = state.log_path.parent_path();
            lock.unlock();
            std::error_code ignored;
            std::filesystem::create_directories(dir, ignored);
            ::ShellExecuteW(nullptr, L"explore", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            lock.lock();
            Ok(response);
        } else {
            Fail(response, 404, "not found");
        }
    } catch (const nlohmann::json::exception&) {
        Fail(response, 400, "the request body is not valid JSON");
    }
}

void InitLocked(Bridge::State& state) {
    if (state.inited) {
        return;
    }
    const std::filesystem::path config_override = EnvPath(L"MMB_CONFIG_PATH");
    const std::filesystem::path session_override = EnvPath(L"MMB_SESSION_PATH");
    const std::filesystem::path log_override = EnvPath(L"MMB_LOG_PATH");
    state.config_path = config_override.empty() ? mmb::GetConfigPath() : config_override;
    state.session_path = session_override.empty() ? mmb::GetSessionFilePath() : session_override;
    state.log_path = log_override.empty() ? mmb::GetLogsDirectory() / mmb::kPluginLogFileName : log_override;

    const ConfigLoadResult loaded = mmb::LoadConfig(state.config_path);
    state.config = loaded.config;
    if (loaded.status == ConfigLoadStatus::Invalid) {
        // The logger is not open yet; open it first, then record the warning.
    }

    Logger::Options options;
    options.file = state.log_path;
    options.level = state.config.log_level;
    state.logger.Open(options);
    if (loaded.status == ConfigLoadStatus::Invalid) {
        Note(state, LogLevel::Warn, "plugin", "the configuration file was rejected; using defaults");
    }

    state.token = RandomToken();
    if (state.token.empty()) {
        Note(state, LogLevel::Error, "plugin", "the session token could not be generated");
    }
    std::string error;
    if (!state.server.Start([&state](const HttpRequest& request, HttpResponse& response) { Handle(state, request, response); },
                            &error)) {
        Note(state, LogLevel::Error, "plugin", error.empty() ? "the loopback server did not start" : error);
    } else if (!state.token.empty()) {
        ClaimSession(state);
    }
    state.inited = true;
    Note(state, LogLevel::Info, "plugin", "output plugin initialized");
}

}  // namespace

Bridge& Plugin() {
    static Bridge bridge;
    return bridge;
}

void Bridge::Init() {
    std::lock_guard<std::mutex> lock(state().mu);
    InitLocked(state());
}

void Bridge::Quit() {
    State& mine = state();
    {
        std::unique_lock<std::mutex> lock(mine.mu);
        if (!mine.inited) {
            return;
        }
        mine.inited = false;
        ++mine.epoch;
        mine.route_cv.notify_all();
        TearDown(mine, lock);
        if (mine.router.has_session()) {
            mine.router.CloseSession(false);
        }
        mine.open = false;
        mine.open_flag.store(0, std::memory_order_relaxed);
        mine.paused = false;
        mine.paused_flag.store(0, std::memory_order_relaxed);
        Note(mine, LogLevel::Info, "plugin", "output plugin stopped");
    }
    mine.server.Stop();
    std::lock_guard<std::mutex> lock(mine.mu);
    ReleaseSession(mine);
    mine.logger.Close();
}

int Bridge::Open(int samplerate, int numchannels, int bitspersamp, int bufferlenms, int prebufferms) {
    State& mine = state();
    std::unique_lock<std::mutex> lock(mine.mu);
    if (!mine.inited) {
        InitLocked(mine);
    } else {
        ClaimSession(mine);
    }
    const std::uint64_t epoch = mine.epoch;
    const std::int64_t began = NowMs();
    std::optional<OpenDecision> decision = mine.router.PollOpen(began);
    if (!decision) {
        mine.route_cv.wait_for(lock, std::chrono::milliseconds(kHandoffWaitMs), [&mine, epoch] {
            return mine.epoch != epoch || mine.router.has_unconsumed();
        });
        if (mine.epoch != epoch) {
            return -1;
        }
        decision = mine.router.FinishOpen(NowMs());
    }
    if (mine.epoch != epoch) {
        mine.router.CloseSession(false);
        return -1;
    }

    const OpenDecision& route = *decision;
    Note(mine, LogLevel::Info, "plugin",
         "Open route " + std::string(ToString(route.source)) + " " + std::string(ToString(route.mode)) + " after " +
             std::to_string(route.waited_ms) + " ms (signal " + std::to_string(route.signal_age_ms) + " ms, prebuffer " +
             std::to_string(prebufferms) + ")");
    if (route.source == RouteSource::Predicted || route.source == RouteSource::None) {
        Note(mine, LogLevel::Warn, "plugin",
             std::string("track path was ") + std::string(ToString(route.source)) + " after waiting " +
                 std::to_string(route.waited_ms) + " ms");
    }
    if (route.mode == RouteMode::Dsd && (bitspersamp != 24 || !IsDsdCarrierRate(samplerate))) {
        Note(mine, LogLevel::Warn, "plugin",
             "DSF route opened as " + std::to_string(samplerate) + " Hz " + std::to_string(bitspersamp) +
                 "-bit; expected 24-bit at 88200, 176400, 352800 or 705600");
    }
    if (samplerate <= 0 || numchannels < 1 || numchannels > 8 ||
        (bitspersamp != 16 && bitspersamp != 24 && bitspersamp != 32)) {
        mine.router.CloseSession(false);
        Note(mine, LogLevel::Error, "plugin", "Open rejected an unsupported PCM format");
        return -1;
    }

    mine.format = WasapiSink::Format{samplerate, numchannels, bitspersamp};
    mine.lead_ms = LeadMs(bufferlenms);
    mine.bytes_per_second = samplerate * numchannels * (bitspersamp / 8);
    mine.base_ms = 0;
    mine.accepted_bytes = 0;
    mine.seek_floor.store(0, std::memory_order_relaxed);
    PublishWritten(mine);

    if (ApplyRoute(mine, lock, 0, epoch) != RouteResult::Ready || mine.epoch != epoch) {
        TearDown(mine, lock);
        if (mine.router.has_session()) {
            mine.router.CloseSession(false);
        }
        return -1;
    }
    mine.open = true;
    mine.open_flag.store(1, std::memory_order_relaxed);
    return mine.dsd ? mine.lead_ms : kPcmBufferMs;
}

void Bridge::Close() {
    State& mine = state();
    std::unique_lock<std::mutex> lock(mine.mu);
    ++mine.epoch;
    mine.route_cv.notify_all();
    bool drained = false;
    if (mine.open && !mine.paused) {
        if (mine.dsd) {
            const HostView view = mine.host.View();
            drained = view.valid && view.eof;
        } else {
            drained = mine.sink.played_out();
        }
    }
    Note(mine, LogLevel::Info, "plugin", std::string("Close (") + (drained ? "drained" : "early") + ")");
    TearDown(mine, lock);
    if (mine.router.has_session()) {
        mine.router.CloseSession(drained);
    }
    mine.open = false;
    mine.open_flag.store(0, std::memory_order_relaxed);
    mine.paused = false;
    mine.paused_flag.store(0, std::memory_order_relaxed);
}

int Bridge::Write(const char* buf, int len) {
    State& mine = state();
    std::lock_guard<std::mutex> lock(mine.mu);
    if (!mine.open || len < 0) {
        return 1;
    }
    if (len == 0) {
        return 0;
    }
    if (mine.dsd) {
        // f_dsd.dll's PCM is discarded. The pointer is not read: DSD bits are
        // never scaled and never taken from this buffer.
        (void)buf;
        const int room = PaceCanWrite(WrittenMs(mine), HeardMs(mine), mine.lead_ms, mine.bytes_per_second);
        if (len > room) {
            return 1;
        }
        mine.accepted_bytes += len;
        PublishWritten(mine);
        return 0;
    }
    return mine.sink.Write(buf, len);
}

int Bridge::CanWrite() {
    State& mine = state();
    std::lock_guard<std::mutex> lock(mine.mu);
    if (!mine.open) {
        return 0;
    }
    if (mine.dsd) {
        return PaceCanWrite(WrittenMs(mine), HeardMs(mine), mine.lead_ms, mine.bytes_per_second);
    }
    return mine.sink.CanWrite();
}

int Bridge::IsPlaying() {
    State& mine = state();
    std::lock_guard<std::mutex> lock(mine.mu);
    if (!mine.open) {
        return 0;
    }
    if (mine.paused) {
        return 1;
    }
    if (mine.dsd) {
        if (!mine.host.running()) {
            return 0;
        }
        const HostView view = mine.host.View();
        return (view.valid && view.eof) ? 0 : 1;
    }
    return mine.sink.played_out() ? 0 : 1;
}

int Bridge::Pause(int pause) {
    State& mine = state();
    std::unique_lock<std::mutex> lock(mine.mu);
    const int previous = mine.paused ? 1 : 0;
    mine.paused = pause != 0;
    mine.paused_flag.store(mine.paused ? 1 : 0, std::memory_order_relaxed);
    Note(mine, LogLevel::Info, "plugin", mine.paused ? "Pause" : "Unpause");
    if (mine.sink.IsOpen()) {
        mine.sink.Pause(pause);
    }
    if (mine.host.running()) {
        const bool want = mine.paused;
        lock.unlock();
        mine.host.Pause(want, nullptr);
    }
    return previous;
}

void Bridge::SetVolume(int volume) {
    State& mine = state();
    std::lock_guard<std::mutex> lock(mine.mu);
    mine.volume = std::clamp(volume, 0, 255);
    // Applied to the PCM sink only. DSD and DoP bits are never scaled.
    if (mine.sink.IsOpen()) {
        mine.sink.SetVolume(mine.volume);
    }
}

void Bridge::SetPan(int pan) {
    State& mine = state();
    std::lock_guard<std::mutex> lock(mine.mu);
    mine.pan = std::clamp(pan, -128, 128);
    if (mine.sink.IsOpen()) {
        mine.sink.SetPan(mine.pan);
    }
}

void Bridge::Flush(int time_ms) {
    State& mine = state();
    std::unique_lock<std::mutex> lock(mine.mu);
    if (time_ms < 0) {
        time_ms = 0;
    }
    Note(mine, LogLevel::Info, "plugin", "Flush " + std::to_string(time_ms));
    mine.base_ms = time_ms;
    mine.accepted_bytes = 0;
    mine.seek_floor.store(time_ms, std::memory_order_relaxed);
    PublishWritten(mine);
    if (mine.sink.IsOpen()) {
        mine.sink.Flush(time_ms);
    }
    if (mine.dsd && mine.host.running()) {
        lock.unlock();
        mine.host.Seek(static_cast<std::uint32_t>(time_ms), nullptr);
    }
}

int Bridge::GetOutputTime() const {
    const State& mine = state();
    if (mine.open_flag.load(std::memory_order_relaxed) == 0) {
        return 0;
    }
    return HeardMs(mine);
}

int Bridge::GetWrittenTime() const {
    const State& mine = state();
    if (mine.open_flag.load(std::memory_order_relaxed) == 0) {
        return 0;
    }
    if (mine.dsd_flag.load(std::memory_order_relaxed) != 0) {
        return mine.written_ms.load(std::memory_order_relaxed);
    }
    return mine.sink.written_time_ms();
}

void Bridge::ShowConfig(HWND parent) {
    {
        State& mine = state();
        std::lock_guard<std::mutex> lock(mine.mu);
        if (!mine.inited) {
            InitLocked(mine);
        } else {
            ClaimSession(mine);
        }
    }
    ShowConfigDialog(parent, *this);
}

bool Bridge::AddonConnected() {
    std::lock_guard<std::mutex> lock(state().mu);
    return state().router.addon_connected();
}

BridgeConfig Bridge::ConfigCopy() {
    std::lock_guard<std::mutex> lock(state().mu);
    return state().config;
}

bool Bridge::SaveSettings(const BridgeConfig& next, std::string* error) {
    State& mine = state();
    std::unique_lock<std::mutex> lock(mine.mu);
    if (!mmb::ValidateConfig(next, error)) {
        return false;
    }
    if (!mmb::SaveConfigAtomic(mine.config_path, next, error)) {
        return false;
    }
    const bool driver_changed = !mmb::EqualsIgnoreCaseAscii(mine.config.active_driver_clsid, next.active_driver_clsid);
    mine.config = next;
    mine.logger.SetLevel(mine.config.log_level);
    if (driver_changed && mine.open && mine.dsd) {
        Note(mine, LogLevel::Info, "plugin", "switching the ASIO driver to " + mine.config.active_driver_clsid);
        const std::string path = mine.router.session_path();
        // Read the clock before Stop. Afterwards the host view is gone and
        // HeardMs falls back to the seek floor, which is 0 until the first Flush.
        const std::int64_t position = HeardMs(mine);
        lock.unlock();
        mine.host.Stop();
        lock.lock();
        if (mine.open && mine.router.route_mode() == RouteMode::Dsd) {
            StartHost(mine, lock, path, position, mine.epoch);
        }
    }
    return true;
}

std::string Bridge::ProbeDriver(const std::string& clsid) {
    std::filesystem::path exe;
    {
        std::lock_guard<std::mutex> lock(state().mu);
        if (!mmb::IsValidClsid(clsid)) {
            return "The selected value is not an ASIO driver id.";
        }
        exe = HostExecutable(BitnessFor(mmb::NormalizeClsid(clsid)));
    }
    const Spawned spawned = SpawnHost(exe, L"--probe " + mmb::WideFromUtf8(clsid) + L" --log-level Info", kProbeTimeoutMs, true);
    if (!spawned.started) {
        return spawned.error.empty() ? "The ASIO host could not be started." : spawned.error;
    }
    if (spawned.timed_out) {
        return spawned.output + "\nThe probe timed out after 3 seconds.";
    }
    return spawned.output.empty() ? "The probe produced no output." : spawned.output;
}

void Bridge::LaunchControlPanel(const std::string& clsid) {
    std::filesystem::path exe;
    {
        std::lock_guard<std::mutex> lock(state().mu);
        if (!mmb::IsValidClsid(clsid)) {
            return;
        }
        exe = HostExecutable(BitnessFor(mmb::NormalizeClsid(clsid)));
    }
    SpawnHost(exe, L"--control-panel " + mmb::WideFromUtf8(clsid), 0, false);
}

void Bridge::OpenLogsFolder() {
    std::filesystem::path dir;
    {
        std::lock_guard<std::mutex> lock(state().mu);
        dir = state().log_path.parent_path();
    }
    std::error_code ignored;
    std::filesystem::create_directories(dir, ignored);
    ::ShellExecuteW(nullptr, L"explore", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

}  // namespace mmb::plugin
