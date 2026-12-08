// Drives out_asio_bridge.dll the way 32-bit MediaMonkey does.
// Open() starts a real WASAPI stream, and a .dsf route starts asio-bridge-host.
// Build it with the x86-release preset. Run it only on the test computer.

#include "common/winamp_out.hpp"

#include <nlohmann/json.hpp>

#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <winhttp.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Options {
    std::wstring plugin;
    std::wstring dsf;
    std::wstring also_dsf;
    std::wstring log_level = L"Debug";
    std::string switch_to;
    bool same_driver = false;
};

struct SessionInfo {
    int port = 0;
    unsigned long pid = 0;
    std::wstring token;
};

void Say(const std::wstring& text) {
    std::wcout << text << L'\n';
}

void Fail(const std::wstring& text) {
    std::wcerr << L"FAIL " << text << L'\n';
}

std::string Narrow(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(bytes), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), bytes, nullptr, nullptr);
    return out;
}

std::wstring Widen(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int chars = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (chars <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(chars), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), chars);
    return out;
}

std::filesystem::path KnownFolder(const KNOWNFOLDERID& id) {
    PWSTR raw = nullptr;
    std::filesystem::path folder;
    if (SUCCEEDED(::SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)) && raw != nullptr) {
        folder = raw;
    }
    ::CoTaskMemFree(raw);
    return folder;
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool WriteFileBytes(const std::filesystem::path& path, std::string_view bytes) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

// Puts log_level into asio-bridge.json for this process and puts the previous
// bytes back, including deleting a file this run created.
class LogLevelGuard {
public:
    explicit LogLevelGuard(std::wstring level) : level_(std::move(level)) {}

    ~LogLevelGuard() { Restore(); }

    LogLevelGuard(const LogLevelGuard&) = delete;
    LogLevelGuard& operator=(const LogLevelGuard&) = delete;

    bool Apply() {
        const std::filesystem::path root = KnownFolder(FOLDERID_ProgramData);
        if (root.empty()) {
            Fail(L"ProgramData is not available");
            return false;
        }
        path_ = root / L"mm-asio-dsd-bridge" / L"asio-bridge.json";
        std::error_code error;
        existed_ = std::filesystem::is_regular_file(path_, error);
        if (existed_) {
            original_ = ReadFile(path_);
            nlohmann::json document = nlohmann::json::parse(original_, nullptr, false);
            if (document.is_discarded() || !document.is_object()) {
                Fail(L"asio-bridge.json is not a JSON object; it was left unchanged");
                path_.clear();
                return false;
            }
            document["log_level"] = Narrow(level_);
            if (!WriteFileBytes(path_, document.dump(2) + "\n")) {
                Fail(L"asio-bridge.json could not be updated");
                path_.clear();
                return false;
            }
        } else {
            const std::string created = std::string("{\"schema_version\":1,\"log_level\":\"") + Narrow(level_) + "\"}\n";
            if (!WriteFileBytes(path_, created)) {
                Fail(L"asio-bridge.json could not be created");
                path_.clear();
                return false;
            }
        }
        armed_ = true;
        return true;
    }

    void Restore() {
        if (!armed_) {
            return;
        }
        armed_ = false;
        if (existed_) {
            WriteFileBytes(path_, original_);
        } else {
            std::error_code error;
            std::filesystem::remove(path_, error);
        }
    }

private:
    std::wstring level_;
    std::filesystem::path path_;
    std::string original_;
    bool existed_ = false;
    bool armed_ = false;
};

bool Request(int port, const std::wstring& token, const wchar_t* method, const wchar_t* path, std::string_view body, int* status,
             std::string* response) {
    HINTERNET session = ::WinHttpOpen(L"mm-asio-qualify/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                                      WINHTTP_NO_PROXY_BYPASS, 0);
    if (session == nullptr) {
        return false;
    }
    ::WinHttpSetTimeouts(session, 5000, 5000, 10000, 60000);
    HINTERNET connection = ::WinHttpConnect(session, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0);
    if (connection == nullptr) {
        ::WinHttpCloseHandle(session);
        return false;
    }
    HINTERNET request = ::WinHttpOpenRequest(connection, method, path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (request == nullptr) {
        ::WinHttpCloseHandle(connection);
        ::WinHttpCloseHandle(session);
        return false;
    }
    const std::wstring headers = L"X-Bridge-Token: " + token + L"\r\nContent-Type: application/json\r\n";
    const void* payload = body.empty() ? WINHTTP_NO_REQUEST_DATA : body.data();
    const DWORD payload_length = static_cast<DWORD>(body.size());
    const BOOL sent = ::WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(headers.size()),
                                           const_cast<void*>(payload), payload_length, payload_length, 0);
    BOOL received = FALSE;
    if (sent == TRUE) {
        received = ::WinHttpReceiveResponse(request, nullptr);
    }
    bool ok = sent == TRUE && received == TRUE;
    if (ok && status != nullptr) {
        DWORD code = 0;
        DWORD size = sizeof(code);
        if (::WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                  &code, &size, WINHTTP_NO_HEADER_INDEX) == TRUE) {
            *status = static_cast<int>(code);
        } else {
            ok = false;
        }
    }
    if (ok && response != nullptr) {
        response->clear();
        for (;;) {
            DWORD available = 0;
            if (::WinHttpQueryDataAvailable(request, &available) != TRUE) {
                ok = false;
                break;
            }
            if (available == 0) {
                break;
            }
            const std::size_t at = response->size();
            response->resize(at + available);
            DWORD read = 0;
            if (::WinHttpReadData(request, response->data() + at, available, &read) != TRUE) {
                ok = false;
                break;
            }
            response->resize(at + read);
        }
    }
    ::WinHttpCloseHandle(request);
    ::WinHttpCloseHandle(connection);
    ::WinHttpCloseHandle(session);
    return ok;
}

bool ReadSession(const std::filesystem::path& path, SessionInfo* session) {
    const nlohmann::json document = nlohmann::json::parse(ReadFile(path), nullptr, false);
    if (document.is_discarded() || !document.is_object() || !document.contains("port") || !document.contains("token") ||
        !document.contains("pid")) {
        return false;
    }
    if (!document["port"].is_number_integer() || !document["token"].is_string() || !document["pid"].is_number_integer()) {
        return false;
    }
    const std::int64_t port = document["port"].get<std::int64_t>();
    const std::int64_t pid = document["pid"].get<std::int64_t>();
    const std::string token = document["token"].get<std::string>();
    if (port < 1 || port > 65535 || pid < 0 || token.size() != 64) {
        return false;
    }
    session->port = static_cast<int>(port);
    session->pid = static_cast<unsigned long>(pid);
    session->token = Widen(token);
    return true;
}

std::size_t LogSize(const std::filesystem::path& path) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    return error ? 0 : static_cast<std::size_t>(size);
}

std::string LogSince(const std::filesystem::path& path, std::size_t offset) {
    const std::string text = ReadFile(path);
    if (offset >= text.size()) {
        return {};
    }
    return text.substr(offset);
}

bool Contains(std::string_view text, std::string_view needle) {
    return text.find(needle) != std::string_view::npos;
}

std::vector<unsigned long> HostPids() {
    std::vector<unsigned long> pids;
    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return pids;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (::Process32FirstW(snapshot, &entry) == TRUE) {
        do {
            if (_wcsicmp(entry.szExeFile, L"asio-bridge-host64.exe") == 0 ||
                _wcsicmp(entry.szExeFile, L"asio-bridge-host32.exe") == 0) {
                pids.push_back(entry.th32ProcessID);
            }
        } while (::Process32NextW(snapshot, &entry) == TRUE);
    }
    ::CloseHandle(snapshot);
    return pids;
}

std::size_t CountHosts() {
    return HostPids().size();
}

bool HasNewPid(const std::vector<unsigned long>& before, const std::vector<unsigned long>& after) {
    for (unsigned long pid : after) {
        bool seen = false;
        for (unsigned long previous : before) {
            if (previous == pid) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            return true;
        }
    }
    return false;
}

bool HostsBackTo(std::size_t baseline) {
    for (int attempt = 0; attempt < 40; ++attempt) {
        if (CountHosts() <= baseline) {
            return CountHosts() == baseline;
        }
        ::Sleep(100);
    }
    return CountHosts() == baseline;
}

struct Plugin {
    HMODULE library = nullptr;
    Out_Module* module = nullptr;
    bool started = false;
    bool open = false;

    Plugin() = default;
    ~Plugin() { Shutdown(); }

    Plugin(const Plugin&) = delete;
    Plugin& operator=(const Plugin&) = delete;

    bool Load(const std::wstring& path) {
        library = ::LoadLibraryW(path.c_str());
        if (library == nullptr) {
            Fail(L"LoadLibrary failed for the output plugin");
            return false;
        }
        const FARPROC raw = ::GetProcAddress(library, "winampGetOutModule");
        WinampGetOutModuleFn get_module = nullptr;
        static_assert(sizeof(raw) == sizeof(get_module));
        if (raw != nullptr) {
            std::memcpy(&get_module, &raw, sizeof(raw));
        }
        if (get_module == nullptr) {
            Fail(L"winampGetOutModule is not exported");
            return false;
        }
        module = get_module();
        if (module == nullptr || module->version != OUT_VER || module->Init == nullptr || module->Open == nullptr) {
            Fail(L"the output plugin returned an unexpected module");
            return false;
        }
        module->hDllInstance = library;
        module->hMainWindow = nullptr;
        module->Init();
        started = true;
        return true;
    }

    void Close() {
        if (open && module != nullptr && module->Close != nullptr) {
            module->Close();
        }
        open = false;
    }

    void Shutdown() {
        Close();
        if (started && module != nullptr && module->Quit != nullptr) {
            module->Quit();
        }
        started = false;
        if (library != nullptr) {
            ::FreeLibrary(library);
            library = nullptr;
        }
    }

    int OpenFormat(int rate, int channels, int bits) {
        Close();
        const int result = module->Open(rate, channels, bits, 500, 0);
        open = result >= 0;
        return result;
    }
};

struct OpenJob {
    Out_Module* module = nullptr;
    int result = -1;
};

DWORD WINAPI OpenPcm(LPVOID param) {
    auto* job = static_cast<OpenJob*>(param);
    job->result = job->module->Open(44100, 2, 16, 500, 0);
    return 0;
}

struct LateNote {
    int port = 0;
    std::wstring token;
    std::string path;
    int status = 0;
    bool ok = false;
};

DWORD WINAPI NotifyAfterOpen(LPVOID param) {
    auto* note = static_cast<LateNote*>(param);
    ::Sleep(300);
    nlohmann::json body;
    body["path"] = note->path;
    const std::string text = body.dump();
    std::string response;
    note->ok = Request(note->port, note->token, L"POST", L"/v1/track", text, &note->status, &response);
    return 0;
}

bool PostTrack(const SessionInfo& session, const std::string& path, const std::string& next_path) {
    nlohmann::json body;
    body["path"] = path;
    if (!next_path.empty()) {
        body["next_path"] = next_path;
    }
    int status = 0;
    std::string response;
    if (!Request(session.port, session.token, L"POST", L"/v1/track", body.dump(), &status, &response) || status != 200) {
        Fail(L"POST /v1/track failed");
        return false;
    }
    return true;
}

// Feeds silence until `target_bytes` have been accepted. The elapsed time has
// to sit near one second of audio: the plugin's lead buffer is capped, so a
// dump of the whole second would mean pacing is not running.
bool FeedBytes(Out_Module* module, int target_bytes, int* elapsed_ms, bool* monotonic) {
    std::vector<char> silence(4096, '\0');
    int accepted = 0;
    int previous = module->GetOutputTime();
    *monotonic = true;
    const ULONGLONG began = ::GetTickCount64();
    while (accepted < target_bytes) {
        if (::GetTickCount64() - began > 5000) {
            Fail(L"timed out waiting for CanWrite to accept one second of audio");
            return false;
        }
        int room = module->CanWrite();
        if (room > 4096) {
            room = 4096;
        }
        if (room > target_bytes - accepted) {
            room = target_bytes - accepted;
        }
        if (room > 0) {
            if (module->Write(silence.data(), room) != 0) {
                ::Sleep(10);
            } else {
                accepted += room;
            }
        } else {
            ::Sleep(10);
        }
        const int now = module->GetOutputTime();
        if (now < previous) {
            *monotonic = false;
        }
        previous = now;
    }
    *elapsed_ms = static_cast<int>(::GetTickCount64() - began);
    return true;
}

bool FeedFor(Out_Module* module, int milliseconds, bool* advanced) {
    std::vector<char> silence(4096, '\0');
    const int first = module->GetOutputTime();
    int previous = first;
    const ULONGLONG began = ::GetTickCount64();
    while (::GetTickCount64() - began < static_cast<ULONGLONG>(milliseconds)) {
        int room = module->CanWrite();
        if (room > 4096) {
            room = 4096;
        }
        if (room > 0) {
            if (module->Write(silence.data(), room) != 0) {
                ::Sleep(10);
            }
        } else {
            ::Sleep(10);
        }
        const int now = module->GetOutputTime();
        if (now < previous) {
            Fail(L"GetOutputTime went backwards");
            return false;
        }
        previous = now;
    }
    *advanced = module->GetOutputTime() > first;
    return true;
}

bool ParseArguments(int argc, wchar_t** argv, Options* options) {
    for (int index = 1; index < argc; ++index) {
        const std::wstring argument = argv[index];
        const auto take = [&](std::wstring* target) {
            if (index + 1 >= argc) {
                return false;
            }
            *target = argv[++index];
            return true;
        };
        if (argument == L"--plugin") {
            if (!take(&options->plugin)) {
                return false;
            }
        } else if (argument == L"--dsf") {
            if (!take(&options->dsf)) {
                return false;
            }
        } else if (argument == L"--also-dsf") {
            if (!take(&options->also_dsf)) {
                return false;
            }
        } else if (argument == L"--log-level") {
            if (!take(&options->log_level)) {
                return false;
            }
        } else if (argument == L"--switch-to") {
            std::wstring clsid;
            if (!take(&clsid)) {
                return false;
            }
            options->switch_to = Narrow(clsid);
        } else if (argument == L"--same-driver") {
            options->same_driver = true;
        } else {
            return false;
        }
    }
    return !options->plugin.empty() && !options->dsf.empty();
}

}  // namespace

int main() {
    int argc = 0;
    wchar_t** argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    Options options;
    const bool parsed = argv != nullptr && ParseArguments(argc, argv, &options);
    if (argv != nullptr) {
        ::LocalFree(argv);
    }
    if (!parsed) {
        Fail(L"usage: winamp_host_harness --plugin <dll> --dsf <file> [--also-dsf <file>] [--log-level Debug] "
             L"[--switch-to <CLSID> | --same-driver]");
        return 2;
    }

    LogLevelGuard log_level(options.log_level);
    if (!log_level.Apply()) {
        return 1;
    }

    const std::filesystem::path local = KnownFolder(FOLDERID_LocalAppData);
    if (local.empty()) {
        Fail(L"LocalAppData is not available");
        return 1;
    }
    const std::filesystem::path session_path = local / L"mm-asio-dsd-bridge" / L"session.json";
    const std::filesystem::path plugin_log = local / L"mm-asio-dsd-bridge" / L"logs" / L"plugin.log";
    const std::filesystem::path host_log = local / L"mm-asio-dsd-bridge" / L"logs" / L"host.log";

    Plugin plugin;
    if (!plugin.Load(options.plugin)) {
        return 1;
    }

    SessionInfo session;
    if (!ReadSession(session_path, &session)) {
        Fail(L"session.json was not written");
        return 1;
    }
    if (session.pid != ::GetCurrentProcessId()) {
        Fail(L"session.json belongs to another process; quit MediaMonkey first");
        return 1;
    }
    Say(L"session attached");

    int status = 0;
    std::string state_body;
    if (!Request(session.port, session.token, L"GET", L"/v1/state", {}, &status, &state_body) || status != 200) {
        Fail(L"GET /v1/state failed");
        return 1;
    }
    const nlohmann::json state = nlohmann::json::parse(state_body, nullptr, false);
    if (state.is_discarded() || !state.is_object()) {
        Fail(L"GET /v1/state was not JSON");
        return 1;
    }
    std::string response;
    if (!Request(session.port, session.token, L"POST", L"/v1/log", "{\"level\":\"Info\",\"msg\":\"qualify harness attached\"}", &status,
                 &response) ||
        status != 200) {
        Fail(L"POST /v1/log failed");
        return 1;
    }
    Say(L"state and log accepted");

    std::string active = state.value("clsid", std::string());
    std::vector<std::string> drivers;
    if (state.contains("drivers") && state["drivers"].is_array()) {
        for (const nlohmann::json& driver : state["drivers"]) {
            if (driver.is_object() && driver.contains("clsid") && driver["clsid"].is_string()) {
                drivers.push_back(driver["clsid"].get<std::string>());
            }
        }
    }
    if (active.empty() && !drivers.empty()) {
        nlohmann::json body;
        body["clsid"] = drivers.front();
        if (!Request(session.port, session.token, L"POST", L"/v1/driver", body.dump(), &status, &response) || status != 200) {
            Fail(L"POST /v1/driver could not select the first driver");
            return 1;
        }
        active = drivers.front();
    }
    if (active.empty()) {
        Fail(L"no ASIO driver is registered");
        return 1;
    }

    const std::size_t baseline = CountHosts();
    const std::string dsf = Narrow(options.dsf);
    const std::string pcm_path = "C:\\mm-asio-qualify\\silence.wav";

    // Open with the addon connected and no track notification.
    const std::size_t before_blind = LogSize(plugin_log);
    const int blind = plugin.OpenFormat(44100, 2, 16);
    if (blind < 0) {
        Fail(L"Open with no notification failed");
        return 1;
    }
    plugin.Close();
    const std::string blind_log = LogSince(plugin_log, before_blind);
    const bool blind_route = Contains(blind_log, "Open route none") || Contains(blind_log, "Open route predicted");
    const bool blind_warn = Contains(blind_log, "track path was none") || Contains(blind_log, "track path was predicted");
    if (!blind_route || !blind_warn) {
        Fail(L"Open with no notification did not log predicted/none and a Warn line");
        return 1;
    }
    if (!HostsBackTo(baseline)) {
        Fail(L"a host process was left after the unnotified Open");
        return 1;
    }
    Say(L"unnotified Open logged a Warn");

    // Notification 300 ms after Open starts. Open decides at 250 ms, then the
    // late .dsf path corrects that PCM route in place.
    const std::size_t before_late = LogSize(plugin_log);
    OpenJob open_job;
    open_job.module = plugin.module;
    LateNote late;
    late.port = session.port;
    late.token = session.token;
    late.path = dsf;
    HANDLE open_thread = ::CreateThread(nullptr, 0, &OpenPcm, &open_job, 0, nullptr);
    HANDLE late_thread = ::CreateThread(nullptr, 0, &NotifyAfterOpen, &late, 0, nullptr);
    if (open_thread == nullptr || late_thread == nullptr) {
        Fail(L"the correction threads did not start");
        if (open_thread != nullptr) {
            ::WaitForSingleObject(open_thread, 20000);
            ::CloseHandle(open_thread);
        }
        if (late_thread != nullptr) {
            ::WaitForSingleObject(late_thread, 20000);
            ::CloseHandle(late_thread);
        }
        return 1;
    }
    ::WaitForSingleObject(open_thread, 20000);
    ::WaitForSingleObject(late_thread, 20000);
    ::CloseHandle(open_thread);
    ::CloseHandle(late_thread);
    plugin.open = open_job.result >= 0;
    if (open_job.result < 0 || !late.ok || late.status != 200) {
        Fail(L"the late notification did not complete");
        return 1;
    }
    std::string corrected_body;
    if (!Request(session.port, session.token, L"GET", L"/v1/state", {}, &status, &corrected_body) || status != 200) {
        Fail(L"GET /v1/state after the correction failed");
        return 1;
    }
    const nlohmann::json corrected = nlohmann::json::parse(corrected_body, nullptr, false);
    const std::string route = corrected.is_object() ? corrected.value("route_source", std::string()) : std::string();
    const std::string correction_log = LogSince(plugin_log, before_late);
    if (route != "corrected" || !Contains(correction_log, "late track notification corrected the route to DSD")) {
        Fail(L"the 300 ms notification did not correct the route in place");
        return 1;
    }
    bool advanced = false;
    if (!FeedFor(plugin.module, 1000, &advanced) || !advanced) {
        Fail(L"GetOutputTime did not advance through the corrected route");
        return 1;
    }
    plugin.Close();
    if (!HostsBackTo(baseline)) {
        Fail(L"a host process was left after the correction");
        return 1;
    }
    Say(L"late notification corrected the route");

    auto play_dsf = [&](const std::wstring& path, bool pace) {
        const std::string utf8 = Narrow(path);
        if (!PostTrack(session, utf8, pcm_path)) {
            return false;
        }
        const std::size_t mark = LogSize(plugin_log);
        const int opened = plugin.OpenFormat(88200, 2, 24);
        if (opened < 0) {
            Fail(L"DSF Open failed");
            return false;
        }
        const std::string opened_log = LogSince(plugin_log, mark);
        if (!Contains(opened_log, "Open route notified") || Contains(opened_log, "0x8889000A")) {
            Fail(L"DSF Open was not notified, or WASAPI reported device in use");
            return false;
        }
        if (CountHosts() < baseline + 1) {
            Fail(L"the ASIO host did not start for the DSF");
            return false;
        }
        if (pace) {
            int elapsed = 0;
            bool forward = false;
            // One second of 24-bit stereo at the DSD64 carrier rate.
            if (!FeedBytes(plugin.module, 88200 * 2 * 3, &elapsed, &forward)) {
                return false;
            }
            if (!forward || elapsed < 400 || elapsed > 3000) {
                Fail(L"CanWrite did not pace near real time, or GetOutputTime stalled");
                return false;
            }
            plugin.module->Flush(5000);
            if (plugin.module->GetWrittenTime() < 5000) {
                Fail(L"Flush(5000) did not move the written time");
                return false;
            }
            if (plugin.module->Pause(1) != 0 || plugin.module->Pause(0) != 1) {
                Fail(L"Pause did not report the previous state");
                return false;
            }
        } else {
            bool forward = false;
            if (!FeedFor(plugin.module, 400, &forward)) {
                return false;
            }
        }
        plugin.Close();
        if (!HostsBackTo(baseline)) {
            Fail(L"a host process was left after DSF Close");
            return false;
        }
        return true;
    };

    if (!play_dsf(options.dsf, true)) {
        return 1;
    }
    Say(L"synthetic DSF played");
    if (!options.also_dsf.empty() && !play_dsf(options.also_dsf, false)) {
        return 1;
    }
    if (!options.also_dsf.empty()) {
        Say(L"real DSF played");
    }

    for (int round = 0; round < 3; ++round) {
        const std::size_t mark = LogSize(plugin_log);
        if (!play_dsf(options.dsf, false)) {
            return 1;
        }
        if (!PostTrack(session, pcm_path, dsf)) {
            return 1;
        }
        const int pcm = plugin.OpenFormat(44100, 2, 16);
        if (pcm < 0) {
            Fail(L"PCM Open failed during a transition");
            return 1;
        }
        bool forward = false;
        if (!FeedFor(plugin.module, 250, &forward)) {
            return 1;
        }
        plugin.Close();
        if (!play_dsf(options.dsf, false)) {
            return 1;
        }
        const std::string round_log = LogSince(plugin_log, mark);
        if (Contains(round_log, "0x8889000A")) {
            Fail(L"AUDCLNT_E_DEVICE_IN_USE during a DSF/PCM transition");
            return 1;
        }
        if (!HostsBackTo(baseline)) {
            Fail(L"a host process leaked across a transition");
            return 1;
        }
    }
    Say(L"three DSF/PCM/DSF transitions released the device");

    if (!PostTrack(session, dsf, pcm_path)) {
        return 1;
    }
    if (plugin.OpenFormat(88200, 2, 24) < 0) {
        Fail(L"DSF Open before the driver switch failed");
        return 1;
    }
    plugin.module->Flush(5000);
    bool forward = false;
    if (!FeedFor(plugin.module, 400, &forward)) {
        return 1;
    }
    const int position_before = plugin.module->GetOutputTime();
    const std::vector<unsigned long> hosts_before = HostPids();
    std::string target = options.switch_to;
    if (target.empty()) {
        target = active;
        if (!options.same_driver) {
            for (const std::string& driver : drivers) {
                if (_stricmp(driver.c_str(), active.c_str()) != 0) {
                    target = driver;
                    break;
                }
            }
        }
    }
    const std::size_t before_switch = LogSize(plugin_log);
    nlohmann::json switch_body;
    switch_body["clsid"] = target;
    if (!Request(session.port, session.token, L"POST", L"/v1/driver", switch_body.dump(), &status, &response) || status != 200) {
        Fail(L"POST /v1/driver failed");
        return 1;
    }
    const std::string switch_log = LogSince(plugin_log, before_switch);
    const bool switch_line =
        Contains(switch_log, "switching the ASIO driver to ") || Contains(switch_log, "reopening the ASIO driver ");
    if (!switch_line || !HasNewPid(hosts_before, HostPids())) {
        Fail(L"the driver switch did not respawn the host");
        return 1;
    }
    const int position_after = plugin.module->GetOutputTime();
    if (position_after + 1500 < position_before) {
        Fail(L"the driver switch did not keep the playback position");
        return 1;
    }
    plugin.Close();
    if (!HostsBackTo(baseline)) {
        Fail(L"a host process was left after the driver switch");
        return 1;
    }
    Say(L"driver switch kept the position");

    const std::string token = Narrow(session.token);
    const std::string plugin_text = ReadFile(plugin_log);
    const std::string host_text = ReadFile(host_log);
    if ((!plugin_text.empty() && Contains(plugin_text, token)) || (!host_text.empty() && Contains(host_text, token))) {
        Fail(L"the bearer token appears in a log");
        return 1;
    }

    plugin.Shutdown();
    std::error_code removed;
    if (std::filesystem::is_regular_file(session_path, removed)) {
        Fail(L"session.json was not removed on Quit");
        return 1;
    }
    if (!HostsBackTo(baseline)) {
        Fail(L"a host process was still running after Quit");
        return 1;
    }
    Say(L"ok");
    return 0;
}
