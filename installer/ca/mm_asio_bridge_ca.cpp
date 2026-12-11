#include "install_logic.hpp"

#include "common/clsid.hpp"
#include "common/paths.hpp"
#include "common/text.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winsvc.h>
#include <aclapi.h>
#include <msi.h>
#include <msiquery.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <tlhelp32.h>
#include <wtsapi32.h>
#include <restartmanager.h>

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace {

constexpr DWORD kModifyRights = FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE;
constexpr DWORD kProbeTimeoutMs = 3000;

std::wstring GetProperty(MSIHANDLE install, const wchar_t* name) {
    DWORD size = 0;
    wchar_t empty[] = L"";
    const UINT first = ::MsiGetPropertyW(install, name, empty, &size);
    if (first == ERROR_SUCCESS) {
        return {};
    }
    if (first != ERROR_MORE_DATA) {
        return {};
    }
    std::wstring value(static_cast<std::size_t>(size) + 1, L'\0');
    DWORD capacity = size + 1;
    if (::MsiGetPropertyW(install, name, value.data(), &capacity) != ERROR_SUCCESS) {
        return {};
    }
    value.resize(capacity);
    return value;
}

void SetProperty(MSIHANDLE install, const wchar_t* name, const std::wstring& value) {
    ::MsiSetPropertyW(install, name, value.c_str());
}

void Log(MSIHANDLE install, const std::wstring& message) {
    const MSIHANDLE record = ::MsiCreateRecord(1);
    if (record == 0) {
        return;
    }
    ::MsiRecordSetStringW(record, 0, L"mm-asio-bridge: [1]");
    ::MsiRecordSetStringW(record, 1, message.c_str());
    ::MsiProcessMessage(install, INSTALLMESSAGE_INFO, record);
    ::MsiCloseHandle(record);
}

UINT Fail(MSIHANDLE install, const std::wstring& message) {
    Log(install, message);
    const MSIHANDLE record = ::MsiCreateRecord(1);
    if (record != 0) {
        ::MsiRecordSetStringW(record, 0, L"[1]");
        ::MsiRecordSetStringW(record, 1, message.c_str());
        ::MsiProcessMessage(install, INSTALLMESSAGE(INSTALLMESSAGE_ERROR | MB_OK | MB_ICONERROR), record);
        ::MsiCloseHandle(record);
    }
    return ERROR_INSTALL_FAILURE;
}

std::wstring Trim(std::wstring text) {
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\t' || text.back() == L'\r' || text.back() == L'\n')) {
        text.pop_back();
    }
    std::size_t start = 0;
    while (start < text.size() && (text[start] == L' ' || text[start] == L'\t')) {
        ++start;
    }
    return text.substr(start);
}

std::wstring StripTrailingSlash(std::wstring text) {
    while (text.size() > 3 && (text.back() == L'\\' || text.back() == L'/')) {
        text.pop_back();
    }
    return text;
}

bool StartsWith(const std::wstring& text, const wchar_t* prefix) {
    const std::size_t length = wcslen(prefix);
    return text.size() >= length && text.compare(0, length, prefix) == 0;
}

// The helper's write probe runs as the installing user. Program Files is not
// writable then; InstallFiles still creates Plugins and Scripts as SYSTEM.
bool IsPrivilegeLimit(const std::wstring& error) {
    return StartsWith(error, L"This folder is not writable:") || StartsWith(error, L"This folder cannot be created:");
}

std::wstring RegistryString(HKEY key, const wchar_t* name) {
    DWORD type = 0;
    DWORD bytes = 0;
    const LSTATUS size_status = ::RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes);
    if (size_status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t)) {
        return {};
    }
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (::RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(value.data()), &bytes) != ERROR_SUCCESS) {
        return {};
    }
    if (!value.empty() && value.back() == L'\0') {
        value.pop_back();
    }
    if (type == REG_EXPAND_SZ) {
        wchar_t expanded[1024] = {};
        const DWORD written = ::ExpandEnvironmentStringsW(value.c_str(), expanded, 1024);
        if (written > 0 && written < 1024) {
            return expanded;
        }
    }
    return value;
}

bool ContainsMediaMonkey(const std::wstring& display_name) {
    std::wstring lower = display_name;
    for (wchar_t& ch : lower) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return lower.find(L"mediamonkey") != std::wstring::npos;
}

void AppendUninstallLocations(HKEY root, const wchar_t* path, REGSAM view, std::vector<std::filesystem::path>* candidates) {
    HKEY key = nullptr;
    if (::RegOpenKeyExW(root, path, 0, KEY_READ | view, &key) != ERROR_SUCCESS) {
        return;
    }
    DWORD index = 0;
    for (;;) {
        wchar_t name[256] = {};
        DWORD name_length = 256;
        const LSTATUS enumerated = ::RegEnumKeyExW(key, index, name, &name_length, nullptr, nullptr, nullptr, nullptr);
        if (enumerated != ERROR_SUCCESS) {
            break;
        }
        ++index;
        HKEY sub = nullptr;
        if (::RegOpenKeyExW(key, name, 0, KEY_READ | view, &sub) != ERROR_SUCCESS) {
            continue;
        }
        const std::wstring display = RegistryString(sub, L"DisplayName");
        const std::wstring location = StripTrailingSlash(RegistryString(sub, L"InstallLocation"));
        ::RegCloseKey(sub);
        if (!location.empty() && ContainsMediaMonkey(display)) {
            candidates->emplace_back(location);
        }
    }
    ::RegCloseKey(key);
}

std::vector<std::filesystem::path> MediaMonkeyCandidates() {
    std::vector<std::filesystem::path> candidates;
    PWSTR program_files = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_ProgramFilesX86, KF_FLAG_DEFAULT, nullptr, &program_files)) &&
        program_files != nullptr) {
        candidates.emplace_back(std::filesystem::path(program_files) / L"MediaMonkey 5");
    }
    ::CoTaskMemFree(program_files);
    const wchar_t* uninstall = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    AppendUninstallLocations(HKEY_LOCAL_MACHINE, uninstall, KEY_WOW64_64KEY, &candidates);
    AppendUninstallLocations(HKEY_LOCAL_MACHINE, uninstall, KEY_WOW64_32KEY, &candidates);
    AppendUninstallLocations(HKEY_CURRENT_USER, uninstall, KEY_WOW64_64KEY, &candidates);
    AppendUninstallLocations(HKEY_CURRENT_USER, uninstall, KEY_WOW64_32KEY, &candidates);
    return candidates;
}

struct ProcessHit {
    DWORD pid = 0;
    std::wstring name;
    std::wstring path;
    std::wstring description;
    mmb::install::ShutdownRank rank = mmb::install::ShutdownRank::Ignore;
};

bool ContainsInsensitive(std::wstring_view text, std::wstring_view needle) {
    if (needle.empty() || text.size() < needle.size()) {
        return false;
    }
    for (std::size_t offset = 0; offset + needle.size() <= text.size(); ++offset) {
        bool match = true;
        for (std::size_t index = 0; index < needle.size(); ++index) {
            wchar_t left = text[offset + index];
            wchar_t right = needle[index];
            if (left >= L'A' && left <= L'Z') {
                left = static_cast<wchar_t>(left - L'A' + L'a');
            }
            if (right >= L'A' && right <= L'Z') {
                right = static_cast<wchar_t>(right - L'A' + L'a');
            }
            if (left != right) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

std::wstring ProcessImagePath(DWORD pid) {
    const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return {};
    }
    wchar_t path[MAX_PATH * 4] = {};
    DWORD size = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
    std::wstring result;
    if (::QueryFullProcessImageNameW(process, 0, path, &size) != FALSE) {
        result.assign(path, size);
    }
    ::CloseHandle(process);
    return result;
}

// Task Manager labels the process with this string, then adds "(32 bit)".
std::wstring FileDescriptionOf(const std::wstring& path) {
    if (path.empty()) {
        return {};
    }
    DWORD unused = 0;
    const DWORD bytes = ::GetFileVersionInfoSizeW(path.c_str(), &unused);
    if (bytes == 0) {
        return {};
    }
    std::vector<BYTE> block(bytes);
    if (::GetFileVersionInfoW(path.c_str(), 0, bytes, block.data()) == FALSE) {
        return {};
    }
    struct Translation {
        WORD language;
        WORD code_page;
    };
    Translation* translation = nullptr;
    UINT translation_bytes = 0;
    if (::VerQueryValueW(block.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&translation), &translation_bytes) == FALSE ||
        translation == nullptr || translation_bytes < sizeof(Translation)) {
        return {};
    }
    wchar_t query[80] = {};
    swprintf_s(query, L"\\StringFileInfo\\%04x%04x\\FileDescription", translation[0].language, translation[0].code_page);
    wchar_t* value = nullptr;
    UINT value_bytes = 0;
    if (::VerQueryValueW(block.data(), query, reinterpret_cast<void**>(&value), &value_bytes) == FALSE || value == nullptr) {
        return {};
    }
    return value;
}

std::vector<ProcessHit> SnapshotProcesses() {
    std::vector<ProcessHit> hits;
    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return hits;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (::Process32FirstW(snapshot, &entry) != FALSE) {
        do {
            ProcessHit hit;
            hit.pid = entry.th32ProcessID;
            hit.name = entry.szExeFile;
            hit.path = ProcessImagePath(hit.pid);
            hit.rank = mmb::install::ShutdownRankFor(hit.name);
            if (ContainsInsensitive(hit.name, L"monkey") || ContainsInsensitive(hit.path, L"monkey")) {
                hit.description = FileDescriptionOf(hit.path);
                if (hit.rank == mmb::install::ShutdownRank::Ignore) {
                    hit.rank = mmb::install::ShutdownRankForDescription(hit.description);
                }
            }
            hits.push_back(std::move(hit));
        } while (::Process32NextW(snapshot, &entry) != FALSE);
    }
    ::CloseHandle(snapshot);
    return hits;
}

bool PidListed(DWORD pid) {
    for (const ProcessHit& hit : SnapshotProcesses()) {
        if (hit.pid == pid) {
            return true;
        }
    }
    return false;
}

// A deferred action starts impersonating the installing user on a thread
// inside the installer service. OpenProcess and CreateProcess then run with
// that impersonation and cannot end a program in the interactive session.
// RevertToSelf makes the thread the process identity (SYSTEM in the service,
// the elevated user in the wizard) before any handle or taskkill is opened.
// Returns ERROR_SUCCESS when the privilege is enabled. AdjustTokenPrivileges
// leaves a stale last-error when the privilege is already enabled, so the
// last-error is cleared before the call.
DWORD EnablePrivilege(const wchar_t* name) {
    ::RevertToSelf();
    HANDLE token = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token) == FALSE) {
        return ::GetLastError();
    }
    LUID luid{};
    if (::LookupPrivilegeValueW(nullptr, name, &luid) == FALSE) {
        const DWORD error = ::GetLastError();
        ::CloseHandle(token);
        return error;
    }
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Luid = luid;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    ::SetLastError(ERROR_SUCCESS);
    if (::AdjustTokenPrivileges(token, FALSE, &privileges, sizeof(privileges), nullptr, nullptr) == FALSE) {
        const DWORD error = ::GetLastError();
        ::CloseHandle(token);
        return error == ERROR_SUCCESS ? ERROR_NOT_ALL_ASSIGNED : error;
    }
    const DWORD error = ::GetLastError();
    ::CloseHandle(token);
    return error;
}

struct CloseSearch {
    DWORD pid = 0;
    bool posted = false;
};

BOOL CALLBACK PostClose(HWND window, LPARAM parameter) {
    auto* search = reinterpret_cast<CloseSearch*>(parameter);
    DWORD window_pid = 0;
    ::GetWindowThreadProcessId(window, &window_pid);
    if (window_pid == search->pid) {
        ::PostMessageW(window, WM_CLOSE, 0, 0);
        search->posted = true;
    }
    return TRUE;
}

bool RequestClose(DWORD pid) {
    CloseSearch search;
    search.pid = pid;
    ::EnumWindows(&PostClose, reinterpret_cast<LPARAM>(&search));
    return search.posted;
}

bool WaitUntilUnlisted(DWORD pid, DWORD timeout_ms) {
    const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
    for (;;) {
        if (!PidListed(pid)) {
            return true;
        }
        if (::GetTickCount64() >= deadline) {
            return false;
        }
        ::Sleep(100);
    }
}

bool ShutdownWithRestartManager(MSIHANDLE install, DWORD pid) {
    const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return false;
    }
    FILETIME created{}, exited{}, kernel{}, user{};
    const BOOL times = ::GetProcessTimes(process, &created, &exited, &kernel, &user);
    ::CloseHandle(process);
    if (times == FALSE) {
        return false;
    }
    DWORD session = 0;
    wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
    const DWORD started = ::RmStartSession(&session, 0, key);
    if (started != ERROR_SUCCESS) {
        Log(install, L"RmStartSession failed (" + std::to_wstring(started) + L")");
        return false;
    }
    RM_UNIQUE_PROCESS unique{};
    unique.dwProcessId = pid;
    unique.ProcessStartTime = created;
    const DWORD registered = ::RmRegisterResources(session, 0, nullptr, 1, &unique, 0, nullptr);
    DWORD shutdown = ERROR_GEN_FAILURE;
    if (registered == ERROR_SUCCESS) {
        shutdown = ::RmShutdown(session, RmForceShutdown, nullptr);
    }
    ::RmEndSession(session);
    Log(install, L"RmShutdown pid " + std::to_wstring(pid) + L" (" + std::to_wstring(shutdown) + L")");
    return registered == ERROR_SUCCESS && shutdown == ERROR_SUCCESS;
}

bool TerminatePid(DWORD pid, DWORD* error_out) {
    EnablePrivilege(SE_DEBUG_NAME);
    if (!PidListed(pid)) {
        return true;
    }
    HANDLE process = ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (process == nullptr) {
        process = ::OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    }
    if (process == nullptr) {
        const DWORD error = ::GetLastError();
        if (error_out != nullptr) {
            *error_out = error;
        }
        return error == ERROR_INVALID_PARAMETER;
    }
    const BOOL terminated = ::TerminateProcess(process, 1);
    if (terminated == FALSE && error_out != nullptr) {
        *error_out = ::GetLastError();
    }
    if (terminated != FALSE) {
        ::WaitForSingleObject(process, 3000);
    }
    ::CloseHandle(process);
    return terminated != FALSE;
}

bool RunTaskkill(MSIHANDLE install, const std::wstring& arguments) {
    EnablePrivilege(SE_DEBUG_NAME);
    wchar_t system[MAX_PATH] = {};
    const UINT length = ::GetSystemDirectoryW(system, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return false;
    }
    const std::wstring exe = std::wstring(system) + L"\\taskkill.exe";
    const std::wstring command = L"\"" + exe + L"\" " + arguments;
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    if (::CreateProcessW(exe.c_str(), mutable_command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) == FALSE) {
        Log(install, L"taskkill failed to start (" + std::to_wstring(::GetLastError()) + L")");
        return false;
    }
    ::WaitForSingleObject(process.hProcess, 8000);
    DWORD code = 0;
    ::GetExitCodeProcess(process.hProcess, &code);
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    Log(install, L"taskkill " + arguments + L" exit " + std::to_wstring(code));
    return true;
}

// SYSTEM in session 0 can take the signed-in user's token and end that
// user's process. The wizard process is not SYSTEM, so this is skipped there.
void TerminateAsLoggedOnUsers(MSIHANDLE install, DWORD pid) {
    const DWORD privilege = EnablePrivilege(SE_TCB_NAME);
    if (privilege != ERROR_SUCCESS) {
        Log(install, L"SeTcbPrivilege (" + std::to_wstring(privilege) + L")");
        return;
    }
    PWTS_SESSION_INFOW sessions = nullptr;
    DWORD count = 0;
    if (::WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count) == FALSE) {
        Log(install, L"WTSEnumerateSessions failed (" + std::to_wstring(::GetLastError()) + L")");
        return;
    }
    for (DWORD index = 0; index < count && PidListed(pid); ++index) {
        const WTS_CONNECTSTATE_CLASS state = sessions[index].State;
        if (state != WTSActive && state != WTSConnected) {
            continue;
        }
        HANDLE token = nullptr;
        if (::WTSQueryUserToken(sessions[index].SessionId, &token) == FALSE) {
            Log(install, L"WTSQueryUserToken session " + std::to_wstring(sessions[index].SessionId) + L" failed (" + std::to_wstring(::GetLastError()) + L")");
            continue;
        }
        if (::ImpersonateLoggedOnUser(token) != FALSE) {
            HANDLE process = ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
            if (process == nullptr) {
                process = ::OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            }
            if (process != nullptr) {
                if (::TerminateProcess(process, 1) != FALSE) {
                    ::WaitForSingleObject(process, 3000);
                } else {
                    Log(install, L"TerminateProcess as session user failed (" + std::to_wstring(::GetLastError()) + L")");
                }
                ::CloseHandle(process);
            } else {
                Log(install, L"OpenProcess as session user failed (" + std::to_wstring(::GetLastError()) + L")");
            }
            ::RevertToSelf();
        }
        ::CloseHandle(token);
    }
    ::WTSFreeMemory(sessions);
    ::RevertToSelf();
}

// Window close when this process can see the desktop, then TerminateProcess,
// then the signed-in user, then taskkill. Setup does not ask to reboot.
bool CloseProcess(MSIHANDLE install, const ProcessHit& hit) {
    const std::wstring label = hit.description.empty() ? hit.name : hit.name + L" \"" + hit.description + L"\"";
    Log(install, L"closing " + label + L" pid " + std::to_wstring(hit.pid));
    EnablePrivilege(SE_DEBUG_NAME);
    if (!PidListed(hit.pid)) {
        return true;
    }
    if (RequestClose(hit.pid)) {
        Log(install, L"posted WM_CLOSE to " + hit.name);
        if (WaitUntilUnlisted(hit.pid, 1500)) {
            return true;
        }
    }
    if (ShutdownWithRestartManager(install, hit.pid) && WaitUntilUnlisted(hit.pid, 4000)) {
        return true;
    }
    DWORD open_error = 0;
    if (TerminatePid(hit.pid, &open_error) && WaitUntilUnlisted(hit.pid, 4000)) {
        return true;
    }
    Log(install, L"TerminateProcess did not end " + label + L" (" + std::to_wstring(open_error) + L")");
    TerminateAsLoggedOnUsers(install, hit.pid);
    if (WaitUntilUnlisted(hit.pid, 2000)) {
        return true;
    }
    RunTaskkill(install, L"/F /T /PID " + std::to_wstring(hit.pid));
    if (WaitUntilUnlisted(hit.pid, 3000)) {
        return true;
    }
    RunTaskkill(install, L"/F /T /IM " + hit.name);
    if (WaitUntilUnlisted(hit.pid, 3000)) {
        return true;
    }
    if (hit.rank == mmb::install::ShutdownRank::MediaMonkey || hit.rank == mmb::install::ShutdownRank::Engine) {
        RunTaskkill(install, L"/F /T /IM MediaMonkey.exe");
        RunTaskkill(install, L"/F /T /IM MediaMonkeyEngine.exe");
    }
    return WaitUntilUnlisted(hit.pid, 4000);
}

std::wstring ReadStreamToFile(MSIHANDLE record, const std::filesystem::path& destination) {
    std::error_code error;
    std::filesystem::create_directories(destination.parent_path(), error);
    if (error) {
        return L"could not create " + destination.parent_path().wstring();
    }
    const HANDLE file = ::CreateFileW(
        destination.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return L"could not write " + destination.wstring();
    }
        char buffer[65536];
        for (;;) {
            DWORD read = sizeof(buffer);
            const UINT status = ::MsiRecordReadStream(record, 1, buffer, &read);
            if (status != ERROR_SUCCESS) {
                ::CloseHandle(file);
                return L"could not read the embedded probe program";
            }
            if (read == 0) {
                break;
            }
            DWORD written = 0;
            if (::WriteFile(file, buffer, read, &written, nullptr) == FALSE || written != read) {
                ::CloseHandle(file);
                return L"could not write " + destination.wstring();
            }
        }
    ::CloseHandle(file);
    return {};
}

std::wstring ExtractBinary(MSIHANDLE install, const wchar_t* binary_name, const std::filesystem::path& destination) {
    const MSIHANDLE database = ::MsiGetActiveDatabase(install);
    if (database == 0) {
        return L"the installer database is not open";
    }
    MSIHANDLE view = 0;
    UINT status = ::MsiDatabaseOpenViewW(database, L"SELECT `Data` FROM `Binary` WHERE `Name`=?", &view);
    if (status != ERROR_SUCCESS) {
        ::MsiCloseHandle(database);
        return L"the probe program is not in the installer";
    }
    const MSIHANDLE query = ::MsiCreateRecord(1);
    ::MsiRecordSetStringW(query, 1, binary_name);
    status = ::MsiViewExecute(view, query);
    MSIHANDLE row = 0;
    if (status == ERROR_SUCCESS) {
        status = ::MsiViewFetch(view, &row);
    }
    std::wstring error;
    if (status != ERROR_SUCCESS || row == 0) {
        error = std::wstring(L"the installer is missing ") + binary_name;
    } else {
        error = ReadStreamToFile(row, destination);
    }
    if (row != 0) {
        ::MsiCloseHandle(row);
    }
    ::MsiCloseHandle(query);
    ::MsiViewClose(view);
    ::MsiCloseHandle(view);
    ::MsiCloseHandle(database);
    return error;
}

std::map<std::wstring, std::wstring> ParseFields(const std::wstring& payload) {
    std::map<std::wstring, std::wstring> fields;
    std::size_t cursor = 0;
    while (cursor <= payload.size()) {
        const std::size_t end = payload.find(L'|', cursor);
        const std::wstring part = payload.substr(cursor, end == std::wstring::npos ? std::wstring::npos : end - cursor);
        const std::size_t split = part.find(L'=');
        if (split != std::wstring::npos) {
            fields.emplace(part.substr(0, split), part.substr(split + 1));
        }
        if (end == std::wstring::npos) {
            break;
        }
        cursor = end + 1;
    }
    return fields;
}

std::wstring FieldWide(const std::map<std::wstring, std::wstring>& fields, const wchar_t* key) {
    const auto found = fields.find(key);
    if (found == fields.end()) {
        return {};
    }
    return Trim(found->second);
}

std::string FieldUtf8(const std::map<std::wstring, std::wstring>& fields, const wchar_t* key) {
    return mmb::Utf8FromWide(FieldWide(fields, key));
}

bool CreateDirectories(const std::filesystem::path& directory) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    return !error && std::filesystem::is_directory(directory, error);
}

UINT GrantModify(const std::filesystem::path& path) {
    SID_IDENTIFIER_AUTHORITY authority = SECURITY_NT_AUTHORITY;
    PSID sid = nullptr;
    if (::AllocateAndInitializeSid(&authority, 1, SECURITY_AUTHENTICATED_USER_RID, 0, 0, 0, 0, 0, 0, 0, &sid) == FALSE) {
        return ERROR_INSTALL_FAILURE;
    }
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = kModifyRights;
    entry.grfAccessMode = GRANT_ACCESS;
    entry.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    entry.Trustee.ptstrName = static_cast<LPWCH>(sid);
    PACL old_acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const DWORD current = ::GetNamedSecurityInfoW(
        path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old_acl, nullptr, &descriptor);
    if (current != ERROR_SUCCESS) {
        ::FreeSid(sid);
        return ERROR_INSTALL_FAILURE;
    }
    PACL updated = nullptr;
    const DWORD composed = ::SetEntriesInAclW(1, &entry, old_acl, &updated);
    ::LocalFree(descriptor);
    ::FreeSid(sid);
    if (composed != ERROR_SUCCESS) {
        return ERROR_INSTALL_FAILURE;
    }
    const DWORD applied = ::SetNamedSecurityInfoW(
        const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, updated, nullptr);
    ::LocalFree(updated);
    return applied == ERROR_SUCCESS ? ERROR_SUCCESS : ERROR_INSTALL_FAILURE;
}

void ReplaceCombo(MSIHANDLE install, const std::vector<mmb::AsioDriverEntry>& drivers) {
    const MSIHANDLE database = ::MsiGetActiveDatabase(install);
    if (database == 0) {
        return;
    }
    MSIHANDLE view = 0;
    if (::MsiDatabaseOpenViewW(database, L"SELECT * FROM `ComboBox` WHERE `Property`='ACTIVE_ASIO_CLSID'", &view) == ERROR_SUCCESS) {
        if (::MsiViewExecute(view, 0) == ERROR_SUCCESS) {
            MSIHANDLE row = 0;
            while (::MsiViewFetch(view, &row) == ERROR_SUCCESS) {
                ::MsiViewModify(view, MSIMODIFY_DELETE, row);
                ::MsiCloseHandle(row);
                row = 0;
            }
        }
        ::MsiViewClose(view);
        ::MsiCloseHandle(view);
    }
    MSIHANDLE insert = 0;
    if (::MsiDatabaseOpenViewW(
            database,
            L"INSERT INTO `ComboBox` (`Property`, `Order`, `Value`, `Text`) VALUES (?, ?, ?, ?) TEMPORARY",
            &insert) != ERROR_SUCCESS) {
        ::MsiCloseHandle(database);
        return;
    }
    int order = 1;
    for (const mmb::AsioDriverEntry& driver : drivers) {
        std::wstring text = mmb::WideFromUtf8(driver.description);
        if (text.empty()) {
            text = mmb::WideFromUtf8(driver.clsid);
        }
        if (driver.PreferredBitness() == 32) {
            text += L" (32-bit)";
        }
        if (text.size() > 60) {
            text.resize(60);
        }
        const MSIHANDLE record = ::MsiCreateRecord(4);
        ::MsiRecordSetStringW(record, 1, L"ACTIVE_ASIO_CLSID");
        ::MsiRecordSetInteger(record, 2, order);
        ::MsiRecordSetStringW(record, 3, mmb::WideFromUtf8(driver.clsid).c_str());
        ::MsiRecordSetStringW(record, 4, text.c_str());
        ::MsiViewExecute(insert, record);
        ::MsiCloseHandle(record);
        ++order;
    }
    ::MsiViewClose(insert);
    ::MsiCloseHandle(insert);
    ::MsiCloseHandle(database);
}

std::filesystem::path ProbeDirectory() {
    wchar_t temp[MAX_PATH] = {};
    const DWORD length = ::GetTempPathW(MAX_PATH, temp);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path(temp) / L"mm-asio-dsd-bridge-probe";
}

struct ProbeCapture {
    std::string output;
    bool timed_out = false;
    std::wstring error;
};

ProbeCapture RunProbe(const std::filesystem::path& executable, const std::wstring& clsid) {
    ProbeCapture capture;
    SECURITY_ATTRIBUTES inherit{};
    inherit.nLength = sizeof(inherit);
    inherit.bInheritHandle = TRUE;
    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (::CreatePipe(&read_pipe, &write_pipe, &inherit, 0) == FALSE) {
        capture.error = L"the probe pipe could not be created";
        return capture;
    }
    ::SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = write_pipe;
    startup.hStdError = write_pipe;
    startup.hStdInput = nullptr;
    PROCESS_INFORMATION process{};
    std::wstring command = L"\"" + executable.wstring() + L"\" --probe " + clsid;
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    const BOOL started = ::CreateProcessW(
        executable.c_str(),
        mutable_command.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        executable.parent_path().c_str(),
        &startup,
        &process);
    ::CloseHandle(write_pipe);
    if (started == FALSE) {
        ::CloseHandle(read_pipe);
        capture.error = L"the probe program did not start";
        return capture;
    }
    const ULONGLONG deadline = ::GetTickCount64() + kProbeTimeoutMs;
    bool finished = false;
    while (!finished) {
        DWORD available = 0;
        if (::PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &available, nullptr) != FALSE && available > 0) {
            char buffer[4096];
            DWORD read = 0;
            const DWORD want = available > sizeof(buffer) ? static_cast<DWORD>(sizeof(buffer)) : available;
            if (::ReadFile(read_pipe, buffer, want, &read, nullptr) != FALSE && read > 0) {
                capture.output.append(buffer, buffer + read);
            }
        }
        if (::WaitForSingleObject(process.hProcess, 30) == WAIT_OBJECT_0) {
            finished = true;
        } else if (::GetTickCount64() >= deadline) {
            capture.timed_out = true;
            ::TerminateProcess(process.hProcess, 1);
            ::WaitForSingleObject(process.hProcess, 1000);
            finished = true;
        }
    }
    char buffer[4096];
    DWORD read = 0;
    while (::ReadFile(read_pipe, buffer, sizeof(buffer), &read, nullptr) != FALSE && read > 0) {
        capture.output.append(buffer, buffer + read);
        read = 0;
    }
    ::CloseHandle(read_pipe);
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    return capture;
}

mmb::install::InstallChoiceText ChoicesFromProperties(MSIHANDLE install) {
    mmb::install::InstallChoiceText text;
    text.clsid = mmb::Utf8FromWide(Trim(GetProperty(install, L"ACTIVE_ASIO_CLSID")));
    text.dsd_mode = mmb::Utf8FromWide(Trim(GetProperty(install, L"DSD_MODE")));
    text.bit_order = mmb::Utf8FromWide(Trim(GetProperty(install, L"BIT_ORDER")));
    text.silence_ms = mmb::Utf8FromWide(Trim(GetProperty(install, L"SILENCE_MS")));
    text.wasapi_mode = mmb::Utf8FromWide(Trim(GetProperty(install, L"WASAPI_MODE")));
    text.settle_ms = mmb::Utf8FromWide(Trim(GetProperty(install, L"SETTLE_MS")));
    text.log_level = mmb::Utf8FromWide(Trim(GetProperty(install, L"LOG_LEVEL")));
    text.apply_profile = GetProperty(install, L"APPLY_DRIVER_PROFILE") == L"1";
    text.apply_globals = GetProperty(install, L"APPLY_GLOBALS") == L"1";
    return text;
}

const wchar_t* const kUserAddonFiles[] = {L"info.json", L"icon.svg", L"bridgeClient.js", L"init.js", L"actions_add.js"};

std::filesystem::path RoamingAppData() {
    HANDLE token = nullptr;
    if (::OpenThreadToken(::GetCurrentThread(), TOKEN_QUERY, TRUE, &token) == FALSE) {
        return {};
    }
    PWSTR raw = nullptr;
    const HRESULT result = ::SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DONT_VERIFY, token, &raw);
    ::CloseHandle(token);
    if (FAILED(result) || raw == nullptr) {
        return {};
    }
    std::filesystem::path path(raw);
    ::CoTaskMemFree(raw);
    return path;
}

bool HasPortableDirectory(const std::filesystem::path& mm_dir) {
    if (mm_dir.empty()) {
        return false;
    }
    const std::filesystem::path portable = mm_dir / L"Portable";
    std::error_code error;
    return !mmb::install::PathIsReparsePoint(portable) && std::filesystem::is_directory(portable, error) && !error;
}

std::vector<std::filesystem::path> AddonDestinations(const std::filesystem::path& mm_dir, const std::filesystem::path& property_appdata) {
    std::filesystem::path roaming = RoamingAppData();
    if (roaming.empty()) {
        roaming = property_appdata;
    }
    return mmb::install::UserAddonDirectories(mm_dir, roaming, HasPortableDirectory(mm_dir));
}

bool CopyAddonFile(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (mmb::install::PathIsReparsePoint(from) || mmb::install::PathIsReparsePoint(to)) {
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(to.parent_path(), error);
    if (error || mmb::install::PathIsReparsePoint(to.parent_path())) {
        return false;
    }
    return ::CopyFileW(from.c_str(), to.c_str(), FALSE) != FALSE;
}

bool CopyUserAddon(const std::filesystem::path& source, const std::filesystem::path& destination) {
    if (mmb::install::PathIsReparsePoint(source) || mmb::install::PathIsReparsePoint(destination)) {
        return false;
    }
    for (const wchar_t* name : kUserAddonFiles) {
        if (!CopyAddonFile(source / name, destination / name)) {
            return false;
        }
    }
    return CopyAddonFile(
        source / L"skin" / L"icon" / L"asioDsdBridge.svg", destination / L"skin" / L"icon" / L"asioDsdBridge.svg");
}

void RemoveUserAddonTree(const std::filesystem::path& destination) {
    if (destination.empty() || mmb::install::PathIsReparsePoint(destination)) {
        return;
    }
    std::error_code error;
    for (const wchar_t* name : kUserAddonFiles) {
        std::filesystem::remove(destination / name, error);
    }
    const std::filesystem::path icon = destination / L"skin" / L"icon" / L"asioDsdBridge.svg";
    const std::filesystem::path icon_dir = destination / L"skin" / L"icon";
    const std::filesystem::path skin_dir = destination / L"skin";
    if (!mmb::install::PathIsReparsePoint(icon)) {
        std::filesystem::remove(icon, error);
    }
    if (!mmb::install::PathIsReparsePoint(icon_dir)) {
        ::RemoveDirectoryW(icon_dir.c_str());
    }
    if (!mmb::install::PathIsReparsePoint(skin_dir)) {
        ::RemoveDirectoryW(skin_dir.c_str());
    }
    ::RemoveDirectoryW(destination.c_str());
}

void PublishProbe(MSIHANDLE install, const mmb::install::ProbeSuggestion& suggestion) {
    SetProperty(install, L"PROBE_STATUS_TEXT", mmb::WideFromUtf8(suggestion.status));
    if (!suggestion.apply) {
        return;
    }
    SetProperty(install, L"DSD_MODE", mmb::WideFromUtf8(std::string(mmb::ToString(suggestion.dsd_mode))));
    SetProperty(install, L"BIT_ORDER", mmb::WideFromUtf8(std::string(mmb::ToString(suggestion.bit_order))));
}

}  // namespace

extern "C" UINT __stdcall DetectMediaMonkey(MSIHANDLE install) {
    try {
        const std::vector<std::filesystem::path> candidates = MediaMonkeyCandidates();
        Log(install, L"DetectMediaMonkey checking " + std::to_wstring(candidates.size()) + L" locations");
        const mmb::install::DetectResult result = mmb::install::DetectMediaMonkey(candidates);
        if (!result.found) {
            SetProperty(install, L"MM_DIR_STATUS", result.error);
            Log(install, result.error);
            return ERROR_SUCCESS;
        }
        const std::wstring directory = result.directory.wstring();
        SetProperty(install, L"MM_DIR", directory);
        SetProperty(install, L"MM_DIR_STATUS", L"MediaMonkey: " + directory);
        Log(install, L"DetectMediaMonkey selected " + directory);
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"MediaMonkey could not be detected.");
    }
}

extern "C" UINT __stdcall ValidateMediaMonkeyDir(MSIHANDLE install) {
    try {
        const std::wstring requested = StripTrailingSlash(GetProperty(install, L"MM_DIR"));
        Log(install, L"ValidateMediaMonkeyDir " + requested);
        const mmb::install::ValidateResult result = mmb::install::ValidateMediaMonkeyDir(requested);
        if (!result.ok && !IsPrivilegeLimit(result.error)) {
            SetProperty(install, L"MM_DIR_STATUS", result.error);
            return Fail(install, result.error);
        }
        if (!result.ok) {
            Log(install, result.error + L" The elevated copy will create it.");
        }
        SetProperty(install, L"MM_DIR", requested);
        SetProperty(install, L"MM_DIR_STATUS", L"MediaMonkey: " + requested);
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The MediaMonkey folder could not be checked.");
    }
}

extern "C" UINT __stdcall BrowseMediaMonkeyDir(MSIHANDLE install) {
    try {
        const HRESULT ole = ::OleInitialize(nullptr);
        BROWSEINFOW browse{};
        browse.lpszTitle = L"Select the folder that contains MediaMonkey.exe";
        browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        PIDLIST_ABSOLUTE chosen = ::SHBrowseForFolderW(&browse);
        if (chosen != nullptr) {
            wchar_t path[MAX_PATH] = {};
            if (::SHGetPathFromIDListW(chosen, path) != FALSE) {
                const std::wstring directory = StripTrailingSlash(path);
                SetProperty(install, L"MM_DIR", directory);
                Log(install, L"BrowseMediaMonkeyDir " + directory);
            }
            ::CoTaskMemFree(chosen);
        }
        if (ole == S_OK) {
            ::OleUninitialize();
        }
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The folder browser could not be opened.");
    }
}

std::wstring PlayerRoot(MSIHANDLE install) {
    const std::wstring data = GetProperty(install, L"CustomActionData");
    const std::map<std::wstring, std::wstring> fields = ParseFields(data);
    std::wstring root = StripTrailingSlash(FieldWide(fields, L"m"));
    if (root.empty() && data.find(L'=') == std::wstring::npos) {
        root = StripTrailingSlash(data);
    }
    if (root.empty()) {
        root = StripTrailingSlash(GetProperty(install, L"MM_DIR"));
    }
    return root;
}

bool ServiceStopIsRequired(MSIHANDLE install) {
    const std::map<std::wstring, std::wstring> fields = ParseFields(GetProperty(install, L"CustomActionData"));
    return FieldWide(fields, L"require") == L"1";
}

constexpr DWORD kServiceStartWaitMs = 30000;

struct ServiceHandles {
    SC_HANDLE manager = nullptr;
    SC_HANDLE service = nullptr;

    ServiceHandles() = default;
    ServiceHandles(const ServiceHandles&) = delete;
    ServiceHandles& operator=(const ServiceHandles&) = delete;

    ~ServiceHandles() {
        if (service != nullptr) {
            ::CloseServiceHandle(service);
        }
        if (manager != nullptr) {
            ::CloseServiceHandle(manager);
        }
    }
};

DWORD OpenMediaMonkeyService(DWORD access, ServiceHandles* opened) {
    opened->manager = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (opened->manager == nullptr) {
        return ::GetLastError();
    }
    opened->service = ::OpenServiceW(opened->manager, mmb::install::kMediaMonkeyServiceName, access);
    if (opened->service == nullptr) {
        return ::GetLastError();
    }
    return ERROR_SUCCESS;
}

bool ReadServiceStatus(SC_HANDLE service, SERVICE_STATUS_PROCESS* status) {
    DWORD bytes = 0;
    return ::QueryServiceStatusEx(
               service, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(status), sizeof(*status), &bytes) != FALSE;
}

mmb::install::ServiceState MapServiceState(DWORD state) {
    switch (state) {
    case SERVICE_STOPPED:
        return mmb::install::ServiceState::Stopped;
    case SERVICE_START_PENDING:
        return mmb::install::ServiceState::StartPending;
    case SERVICE_STOP_PENDING:
        return mmb::install::ServiceState::StopPending;
    case SERVICE_RUNNING:
        return mmb::install::ServiceState::Running;
    case SERVICE_CONTINUE_PENDING:
        return mmb::install::ServiceState::ContinuePending;
    case SERVICE_PAUSE_PENDING:
        return mmb::install::ServiceState::PausePending;
    case SERVICE_PAUSED:
        return mmb::install::ServiceState::Paused;
    default:
        return mmb::install::ServiceState::Unknown;
    }
}

// A config read that fails is treated as enabled so a running service is
// started again. StartService reports a disabled service later.
mmb::install::ServiceStartMode ReadStartMode(SC_HANDLE service) {
    DWORD needed = 0;
    ::QueryServiceConfigW(service, nullptr, 0, &needed);
    if (needed < sizeof(QUERY_SERVICE_CONFIGW)) {
        return mmb::install::ServiceStartMode::Enabled;
    }
    std::vector<unsigned char> buffer(needed);
    if (::QueryServiceConfigW(service, reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data()), needed, &needed) == FALSE) {
        return mmb::install::ServiceStartMode::Enabled;
    }
    const DWORD start_type = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data())->dwStartType;
    if (start_type == SERVICE_DISABLED) {
        return mmb::install::ServiceStartMode::Disabled;
    }
    return mmb::install::ServiceStartMode::Enabled;
}

bool WaitForServiceState(SC_HANDLE service, DWORD desired, DWORD timeout_ms, SERVICE_STATUS_PROCESS* last) {
    const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
    for (;;) {
        if (!ReadServiceStatus(service, last)) {
            return false;
        }
        if (last->dwCurrentState == desired) {
            return true;
        }
        if (::GetTickCount64() >= deadline) {
            return false;
        }
        DWORD slice = last->dwWaitHint / 10;
        if (slice < 200) {
            slice = 200;
        }
        if (slice > 1000) {
            slice = 1000;
        }
        ::Sleep(slice);
    }
}

void ShowServiceStopProgress(MSIHANDLE install, DWORD elapsed_seconds) {
    const MSIHANDLE start = ::MsiCreateRecord(3);
    if (start != 0) {
        ::MsiRecordSetStringW(start, 1, L"ConfirmPlayersClosed");
        ::MsiRecordSetStringW(start, 2, L"Stopping the MediaMonkey service");
        ::MsiRecordSetStringW(start, 3, L"Stopping the MediaMonkey service ([1] s)");
        ::MsiProcessMessage(install, INSTALLMESSAGE_ACTIONSTART, start);
        ::MsiCloseHandle(start);
    }
    const MSIHANDLE data = ::MsiCreateRecord(1);
    if (data == 0) {
        return;
    }
    ::MsiRecordSetStringW(data, 1, std::to_wstring(elapsed_seconds).c_str());
    ::MsiProcessMessage(install, INSTALLMESSAGE_ACTIONDATA, data);
    ::MsiCloseHandle(data);
}

// MediaMonkey5Service often stays in STOP_PENDING for much longer than a
// normal service. Keep polling until Stopped or the budget runs out, and
// show the elapsed time on the progress dialog.
bool WaitForServiceStop(MSIHANDLE install, SC_HANDLE service, SERVICE_STATUS_PROCESS* last) {
    if (!ReadServiceStatus(service, last)) {
        return false;
    }
    const DWORD budget = mmb::install::ServiceStopBudgetMs(last->dwWaitHint);
    Log(install, L"MediaMonkey5Service wait hint " + std::to_wstring(last->dwWaitHint) + L" ms, budget " + std::to_wstring(budget) + L" ms");
    const ULONGLONG started = ::GetTickCount64();
    ULONGLONG next_report = started;
    while (last->dwCurrentState != SERVICE_STOPPED) {
        const ULONGLONG now = ::GetTickCount64();
        if (now - started >= budget) {
            return false;
        }
        DWORD slice = 1000;
        const ULONGLONG remain = budget - (now - started);
        if (remain < slice) {
            slice = static_cast<DWORD>(remain);
        }
        ::Sleep(slice);
        if (!ReadServiceStatus(service, last)) {
            return false;
        }
        if (::GetTickCount64() >= next_report) {
            const DWORD elapsed = static_cast<DWORD>((::GetTickCount64() - started) / 1000);
            Log(install,
                L"MediaMonkey5Service stopping state " + std::to_wstring(last->dwCurrentState) + L" checkpoint " +
                    std::to_wstring(last->dwCheckPoint) + L" hint " + std::to_wstring(last->dwWaitHint) + L" elapsed " +
                    std::to_wstring(elapsed) + L" s");
            ShowServiceStopProgress(install, elapsed);
            next_report = ::GetTickCount64() + 5000;
        }
    }
    return true;
}

// True when the caller may go on to close the player. A required stop that
// does not reach Stopped returns false.
bool EnsureServiceStopped(MSIHANDLE install, bool must_stop) {
    ServiceHandles opened;
    const DWORD opened_error = OpenMediaMonkeyService(
        SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG | SERVICE_STOP, &opened);
    if (opened_error == ERROR_SERVICE_DOES_NOT_EXIST) {
        Log(install, L"MediaMonkey5Service is not installed");
        return true;
    }
    if (opened_error != ERROR_SUCCESS) {
        Log(install, L"OpenService MediaMonkey5Service failed (" + std::to_wstring(opened_error) + L")");
        return !must_stop;
    }
    SERVICE_STATUS_PROCESS status{};
    if (!ReadServiceStatus(opened.service, &status)) {
        Log(install, L"QueryServiceStatusEx failed (" + std::to_wstring(::GetLastError()) + L")");
        return !must_stop;
    }
    const mmb::install::ServiceAction plan =
        mmb::install::PlanServiceChange(MapServiceState(status.dwCurrentState), ReadStartMode(opened.service));
    Log(install, L"MediaMonkey5Service state " + std::to_wstring(status.dwCurrentState) + L" pid " + std::to_wstring(status.dwProcessId));
    if (!plan.stop && !plan.wait_until_stopped) {
        Log(install, L"MediaMonkey5Service is already stopped");
        return true;
    }
    if (plan.stop) {
        SERVICE_STATUS control{};
        if (::ControlService(opened.service, SERVICE_CONTROL_STOP, &control) == FALSE) {
            const DWORD stop_error = ::GetLastError();
            if (stop_error != ERROR_SERVICE_NOT_ACTIVE && stop_error != ERROR_SERVICE_CANNOT_ACCEPT_CTRL) {
                Log(install, L"ControlService STOP failed (" + std::to_wstring(stop_error) + L")");
                if (must_stop) {
                    return false;
                }
                return true;
            }
        } else {
            Log(install, L"MediaMonkey5Service stop requested");
        }
    }
    // The Install button only asks the service to stop. The elevated execute
    // action is what waits it out, on the progress dialog.
    if (!must_stop) {
        Log(install, L"MediaMonkey5Service stop will be waited out on the progress dialog");
        return true;
    }
    if (!WaitForServiceStop(install, opened.service, &status)) {
        Log(install, L"MediaMonkey5Service did not stop (state " + std::to_wstring(status.dwCurrentState) + L")");
        return false;
    }
    Log(install, L"MediaMonkey5Service is stopped");
    return true;
}

std::vector<ProcessHit> PlayerHits(const std::wstring& mm_dir, DWORD exclude_pid);

// The service image is MediaMonkeyEngine.exe. After the SCM reports Stopped
// the process can still be running. Setup waits for that process on the
// progress dialog. The Remove button must not fail while it is still there.
bool EngineProcessRemains(const std::wstring& root) {
    for (const ProcessHit& hit : PlayerHits(root, 0)) {
        if (mmb::install::ShutdownRankFor(hit.name) == mmb::install::ShutdownRank::Engine) {
            return true;
        }
    }
    return false;
}

bool WaitForEngineExit(MSIHANDLE install, const std::wstring& root) {
    if (!EngineProcessRemains(root)) {
        return true;
    }
    const DWORD budget = mmb::install::kServiceStopFloorMs;
    Log(install, L"MediaMonkeyEngine.exe is still running; waiting " + std::to_wstring(budget) + L" ms");
    const ULONGLONG started = ::GetTickCount64();
    ULONGLONG next_report = started;
    while (EngineProcessRemains(root)) {
        const ULONGLONG now = ::GetTickCount64();
        if (now - started >= budget) {
            return false;
        }
        ::Sleep(1000);
        if (::GetTickCount64() >= next_report) {
            const DWORD elapsed = static_cast<DWORD>((::GetTickCount64() - started) / 1000);
            Log(install, L"MediaMonkeyEngine.exe still running, elapsed " + std::to_wstring(elapsed) + L" s");
            ShowServiceStopProgress(install, elapsed);
            next_report = ::GetTickCount64() + 5000;
        }
    }
    Log(install, L"MediaMonkeyEngine.exe has exited");
    return true;
}

DWORD MediaMonkeyServicePid() {
    ServiceHandles opened;
    if (OpenMediaMonkeyService(SERVICE_QUERY_STATUS, &opened) != ERROR_SUCCESS) {
        return 0;
    }
    SERVICE_STATUS_PROCESS status{};
    if (!ReadServiceStatus(opened.service, &status) || status.dwCurrentState == SERVICE_STOPPED) {
        return 0;
    }
    return status.dwProcessId;
}

void Warn(MSIHANDLE install, const std::wstring& message) {
    Log(install, message);
    const MSIHANDLE record = ::MsiCreateRecord(1);
    if (record == 0) {
        return;
    }
    ::MsiRecordSetStringW(record, 0, L"[1]");
    ::MsiRecordSetStringW(record, 1, message.c_str());
    ::MsiProcessMessage(install, INSTALLMESSAGE(INSTALLMESSAGE_USER | MB_OK | MB_ICONWARNING), record);
    ::MsiCloseHandle(record);
}

bool IsPlayerHit(const ProcessHit& hit, const std::wstring& mm_dir) {
    if (ContainsInsensitive(hit.name, L"asio-bridge-host") || ContainsInsensitive(hit.path, L"asio-bridge-host")) {
        return false;
    }
    if (mmb::install::IsMediaMonkeyPlayerImage(hit.name)) {
        return true;
    }
    if (mmb::install::IsProcessUnderMediaMonkey(hit.path, mm_dir)) {
        return true;
    }
    return hit.rank == mmb::install::ShutdownRank::MediaMonkey || hit.rank == mmb::install::ShutdownRank::Engine;
}

std::vector<ProcessHit> PlayerHits(const std::wstring& mm_dir, DWORD exclude_pid) {
    std::vector<ProcessHit> players;
    for (const ProcessHit& hit : SnapshotProcesses()) {
        if (exclude_pid != 0 && hit.pid == exclude_pid) {
            continue;
        }
        if (IsPlayerHit(hit, mm_dir)) {
            players.push_back(hit);
        }
    }
    return players;
}

void EndPid(MSIHANDLE install, DWORD pid);
void TaskkillImage(MSIHANDLE install, const std::wstring& image_name);

// End player processes. service_pid is the Wi-Fi sync service; killing that
// image by name lets the Service Control Manager start it again.
bool TerminateMatchingPlayers(MSIHANDLE install, const std::wstring& root, DWORD service_pid) {
    EnablePrivilege(SE_DEBUG_NAME);
    for (int pass = 0; pass < 8; ++pass) {
        const std::vector<ProcessHit> players = PlayerHits(root, service_pid);
        Log(install, L"CloseAllPlayers pass " + std::to_wstring(pass) + L" found " + std::to_wstring(players.size()));
        for (const ProcessHit& hit : players) {
            Log(install, L"closing " + hit.name + L" pid " + std::to_wstring(hit.pid) + (hit.path.empty() ? L"" : L" " + hit.path));
            EndPid(install, hit.pid);
            RunTaskkill(install, L"/F /T /PID " + std::to_wstring(hit.pid));
            const bool engine = mmb::install::ShutdownRankFor(hit.name) == mmb::install::ShutdownRank::Engine;
            if (service_pid == 0 || !engine) {
                TaskkillImage(install, hit.name);
            }
        }
        TaskkillImage(install, L"MediaMonkey.exe");
        TaskkillImage(install, L"MediaMonkeyCOM.exe");
        if (service_pid == 0) {
            TaskkillImage(install, L"MediaMonkeyEngine.exe");
        }
        ::Sleep(300);
        if (PlayerHits(root, service_pid).empty()) {
            Log(install, L"CloseAllPlayers MediaMonkey is not running");
            return true;
        }
    }
    for (const ProcessHit& hit : PlayerHits(root, service_pid)) {
        Log(install, L"still running " + hit.name + L" pid " + std::to_wstring(hit.pid) + (hit.path.empty() ? L"" : L" " + hit.path));
    }
    return false;
}

void EndPid(MSIHANDLE install, DWORD pid) {
    EnablePrivilege(SE_DEBUG_NAME);
    HANDLE process = ::OpenProcess(
        PROCESS_TERMINATE | PROCESS_SUSPEND_RESUME | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (process == nullptr) {
        process = ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    }
    if (process == nullptr) {
        Log(install, L"OpenProcess pid " + std::to_wstring(pid) + L" failed (" + std::to_wstring(::GetLastError()) + L")");
        return;
    }
    using NtSuspendProcessFn = LONG(NTAPI*)(HANDLE);
    const auto suspend = reinterpret_cast<NtSuspendProcessFn>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtSuspendProcess"));
    if (suspend != nullptr) {
        const LONG status = suspend(process);
        Log(install, L"NtSuspendProcess pid " + std::to_wstring(pid) + L" status " + std::to_wstring(static_cast<long long>(status)));
    }
    if (::TerminateProcess(process, 1) == FALSE) {
        Log(install, L"TerminateProcess pid " + std::to_wstring(pid) + L" failed (" + std::to_wstring(::GetLastError()) + L")");
        HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
        if (job != nullptr) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            ::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
            if (::AssignProcessToJobObject(job, process) == FALSE) {
                Log(install, L"AssignProcessToJobObject pid " + std::to_wstring(pid) + L" failed (" + std::to_wstring(::GetLastError()) + L")");
                ::CloseHandle(job);
            } else {
                ::CloseHandle(job);
            }
        }
    } else {
        ::WaitForSingleObject(process, 3000);
    }
    ::CloseHandle(process);
}

void TaskkillImage(MSIHANDLE install, const std::wstring& image_name) {
    if (image_name.empty()) {
        return;
    }
    RunTaskkill(install, L"/F /T /IM \"" + image_name + L"\"");
}

// Stop MediaMonkey5Service first. Then end any player that is still open.
// The service process is left running only when this call is not required to
// stop it (the wizard button, before the elevated execute sequence).
bool CloseAllPlayers(MSIHANDLE install, bool service_stop_must_succeed, bool* service_failed) {
    const std::wstring root = PlayerRoot(install);
    Log(install, L"CloseAllPlayers root " + root);
    *service_failed = false;
    if (!EnsureServiceStopped(install, service_stop_must_succeed)) {
        *service_failed = true;
        return false;
    }
    // 19:50:14 in the uninstall log: the Remove button called this action with
    // no CustomActionData, so it did not wait. It then failed after 5 seconds
    // because MediaMonkeyEngine.exe was still the service process, and the
    // progress-page wait never ran.
    if (!service_stop_must_succeed) {
        Log(install, L"CloseAllPlayers button returned; the progress dialog waits for the service");
        return true;
    }
    if (!WaitForEngineExit(install, root)) {
        *service_failed = true;
        return false;
    }
    return TerminateMatchingPlayers(install, root, 0);
}

extern "C" UINT __stdcall CheckRunningProcesses(MSIHANDLE install) {
    try {
        EnablePrivilege(SE_DEBUG_NAME);
        const DWORD service_pid = MediaMonkeyServicePid();
        const std::vector<ProcessHit> players = PlayerHits(PlayerRoot(install), service_pid);
        for (const ProcessHit& hit : players) {
            Log(install, L"CheckRunningProcesses found " + hit.name + (hit.path.empty() ? L"" : L" " + hit.path));
        }
        SetProperty(install, L"MM_RUNNING", players.empty() ? L"" : L"1");
        Log(install, players.empty() ? L"CheckRunningProcesses MM_RUNNING is clear" : L"CheckRunningProcesses MM_RUNNING=1");
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"Running programs could not be checked.");
    }
}

extern "C" UINT __stdcall ConfirmPlayersClosed(MSIHANDLE install) {
    try {
        const DWORD privilege = EnablePrivilege(SE_DEBUG_NAME);
        if (privilege != ERROR_SUCCESS) {
            Log(install, L"ConfirmPlayersClosed could not enable SeDebugPrivilege (" + std::to_wstring(privilege) + L")");
        }
        DWORD session_id = 0;
        ::ProcessIdToSessionId(::GetCurrentProcessId(), &session_id);
        Log(install, L"ConfirmPlayersClosed session " + std::to_wstring(session_id));
        bool service_failed = false;
        if (!CloseAllPlayers(install, ServiceStopIsRequired(install), &service_failed)) {
            if (service_failed) {
                return Fail(install, L"Setup could not stop the MediaMonkey service.");
            }
            const std::vector<ProcessHit> left = PlayerHits(PlayerRoot(install), MediaMonkeyServicePid());
            const std::wstring shown = left.empty() ? L"MediaMonkey" : left[0].name;
            return Fail(install, L"Setup could not close " + shown + L".");
        }
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"MediaMonkey could not be closed.");
    }
}

extern "C" UINT __stdcall QueryMediaMonkeyService(MSIHANDLE install) {
    try {
        if (GetProperty(install, L"MM_SERVICE_RESTART") == L"1") {
            Log(install, L"QueryMediaMonkeyService kept the restart flag");
            return ERROR_SUCCESS;
        }
        ServiceHandles opened;
        const DWORD opened_error = OpenMediaMonkeyService(SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG, &opened);
        if (opened_error == ERROR_SERVICE_DOES_NOT_EXIST) {
            Log(install, L"QueryMediaMonkeyService MediaMonkey5Service is not installed");
            return ERROR_SUCCESS;
        }
        if (opened_error != ERROR_SUCCESS) {
            Log(install, L"QueryMediaMonkeyService OpenService failed (" + std::to_wstring(opened_error) + L")");
            return ERROR_SUCCESS;
        }
        SERVICE_STATUS_PROCESS status{};
        if (!ReadServiceStatus(opened.service, &status)) {
            Log(install, L"QueryMediaMonkeyService QueryServiceStatusEx failed (" + std::to_wstring(::GetLastError()) + L")");
            return ERROR_SUCCESS;
        }
        const mmb::install::ServiceAction plan =
            mmb::install::PlanServiceChange(MapServiceState(status.dwCurrentState), ReadStartMode(opened.service));
        Log(install, L"QueryMediaMonkeyService state " + std::to_wstring(status.dwCurrentState));
        if (plan.start_when_finished) {
            SetProperty(install, L"MM_SERVICE_RESTART", L"1");
            Log(install, L"QueryMediaMonkeyService will start MediaMonkey5Service again");
        } else {
            Log(install, L"QueryMediaMonkeyService will leave MediaMonkey5Service stopped");
        }
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        Log(install, L"QueryMediaMonkeyService failed");
        return ERROR_SUCCESS;
    }
}

extern "C" UINT __stdcall StartMediaMonkeyService(MSIHANDLE install) {
    try {
        const std::map<std::wstring, std::wstring> fields = ParseFields(GetProperty(install, L"CustomActionData"));
        if (FieldWide(fields, L"restart") != L"1") {
            Log(install, L"StartMediaMonkeyService leaving MediaMonkey5Service stopped");
            return ERROR_SUCCESS;
        }
        ServiceHandles opened;
        const DWORD opened_error = OpenMediaMonkeyService(SERVICE_QUERY_STATUS | SERVICE_START, &opened);
        if (opened_error == ERROR_SERVICE_DOES_NOT_EXIST) {
            Log(install, L"StartMediaMonkeyService MediaMonkey5Service is not installed");
            return ERROR_SUCCESS;
        }
        if (opened_error != ERROR_SUCCESS) {
            Warn(install, L"The MediaMonkey service did not start. Start MediaMonkey5Service from Services.");
            return ERROR_SUCCESS;
        }
        SERVICE_STATUS_PROCESS status{};
        if (!ReadServiceStatus(opened.service, &status)) {
            Warn(install, L"The MediaMonkey service did not start. Start MediaMonkey5Service from Services.");
            return ERROR_SUCCESS;
        }
        if (status.dwCurrentState != SERVICE_RUNNING) {
            if (::StartServiceW(opened.service, 0, nullptr) == FALSE && ::GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
                Log(install, L"StartService failed (" + std::to_wstring(::GetLastError()) + L")");
                Warn(install, L"The MediaMonkey service did not start. Start MediaMonkey5Service from Services.");
                return ERROR_SUCCESS;
            }
            if (!WaitForServiceState(opened.service, SERVICE_RUNNING, kServiceStartWaitMs, &status)) {
                Log(install, L"MediaMonkey5Service did not reach Running (state " + std::to_wstring(status.dwCurrentState) + L")");
                Warn(install, L"The MediaMonkey service did not start. Start MediaMonkey5Service from Services.");
                return ERROR_SUCCESS;
            }
        }
        Log(install, L"StartMediaMonkeyService MediaMonkey5Service is running");
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        Warn(install, L"The MediaMonkey service did not start. Start MediaMonkey5Service from Services.");
        return ERROR_SUCCESS;
    }
}

extern "C" UINT __stdcall TerminateStrayBridgeHosts(MSIHANDLE install) {
    try {
        EnablePrivilege(SE_DEBUG_NAME);
        for (const ProcessHit& hit : SnapshotProcesses()) {
            if (hit.rank != mmb::install::ShutdownRank::Host) {
                continue;
            }
            if (!CloseProcess(install, hit)) {
                Log(install, L"TerminateStrayBridgeHosts left " + hit.name + L" running");
            }
        }
        Log(install, L"TerminateStrayBridgeHosts finished");
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        Log(install, L"TerminateStrayBridgeHosts could not enumerate processes");
        return ERROR_SUCCESS;
    }
}

extern "C" UINT __stdcall EnumerateAsioDrivers(MSIHANDLE install) {
    try {
        const std::vector<mmb::AsioDriverEntry> drivers = mmb::EnumerateAsioDrivers();
        Log(install, L"EnumerateAsioDrivers found " + std::to_wstring(drivers.size()) + L" drivers");
        ReplaceCombo(install, drivers);
        std::wstring current = Trim(GetProperty(install, L"ACTIVE_ASIO_CLSID"));
        if (current == L"{00000000-0000-0000-0000-000000000000}") {
            current.clear();
            SetProperty(install, L"ACTIVE_ASIO_CLSID", L"");
        }
        if (!current.empty()) {
            Log(install, L"EnumerateAsioDrivers kept the selected driver");
            return ERROR_SUCCESS;
        }
        std::string remembered;
        const mmb::ConfigLoadResult loaded = mmb::LoadConfig(mmb::GetConfigPath());
        if (loaded.status == mmb::ConfigLoadStatus::Loaded) {
            remembered = loaded.config.active_driver_clsid;
            Log(install, L"EnumerateAsioDrivers remembered the saved driver");
        }
        const std::string chosen = mmb::install::ChooseDefaultDriver(drivers, remembered, {});
        if (!chosen.empty()) {
            SetProperty(install, L"ACTIVE_ASIO_CLSID", mmb::WideFromUtf8(chosen));
            Log(install, L"EnumerateAsioDrivers selected " + mmb::WideFromUtf8(chosen));
        }
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"ASIO drivers could not be listed.");
    }
}

extern "C" UINT __stdcall ProbeSelectedAsioDriver(MSIHANDLE install) {
    try {
        const std::wstring clsid = Trim(GetProperty(install, L"ACTIVE_ASIO_CLSID"));
        if (!mmb::IsValidClsid(mmb::Utf8FromWide(clsid))) {
            SetProperty(install, L"PROBE_STATUS_TEXT", L"Choose a driver, then Test.");
            Log(install, L"ProbeSelectedAsioDriver has no driver");
            return ERROR_SUCCESS;
        }
        int bitness = 64;
        const std::string clsid_key = mmb::NormalizeClsid(mmb::Utf8FromWide(clsid));
        for (const mmb::AsioDriverEntry& driver : mmb::EnumerateAsioDrivers()) {
            if (driver.clsid == clsid_key) {
                bitness = driver.PreferredBitness();
                break;
            }
        }
        const std::filesystem::path directory = ProbeDirectory();
        const wchar_t* binary_name = bitness == 32 ? L"Host32" : L"Host64";
        const std::filesystem::path executable =
            directory / (bitness == 32 ? L"asio-bridge-host32.exe" : L"asio-bridge-host64.exe");
        Log(install, std::wstring(L"ProbeSelectedAsioDriver extracting ") + binary_name);
        const std::wstring extracted = ExtractBinary(install, binary_name, executable);
        if (!extracted.empty()) {
            SetProperty(install, L"PROBE_STATUS_TEXT", extracted);
            Log(install, extracted);
            return ERROR_SUCCESS;
        }
        const ProbeCapture capture = RunProbe(executable, clsid);
        if (!capture.error.empty()) {
            SetProperty(install, L"PROBE_STATUS_TEXT", mmb::WideFromUtf8(mmb::install::kProbeOfflineStatus));
            Log(install, capture.error);
            return ERROR_SUCCESS;
        }
        const mmb::install::ProbeSuggestion suggestion =
            mmb::install::InterpretProbeOutput(capture.output, capture.timed_out);
        PublishProbe(install, suggestion);
        Log(install, L"ProbeSelectedAsioDriver " + mmb::WideFromUtf8(suggestion.status));
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        SetProperty(install, L"PROBE_STATUS_TEXT", mmb::WideFromUtf8(mmb::install::kProbeOfflineStatus));
        Log(install, L"ProbeSelectedAsioDriver failed");
        return ERROR_SUCCESS;
    }
}

extern "C" UINT __stdcall ValidateInstallChoices(MSIHANDLE install) {
    try {
        std::string error;
        const std::optional<mmb::install::InstallChoices> choices =
            mmb::install::ParseInstallChoices(ChoicesFromProperties(install), &error);
        if (!choices) {
            return Fail(install, mmb::WideFromUtf8(error));
        }
        Log(install, L"ValidateInstallChoices accepted the wizard values");
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The setup choices could not be checked.");
    }
}

extern "C" UINT __stdcall InstallUserAddon(MSIHANDLE install) {
    try {
        const std::map<std::wstring, std::wstring> fields = ParseFields(GetProperty(install, L"CustomActionData"));
        const std::filesystem::path mm_dir = StripTrailingSlash(FieldWide(fields, L"m"));
        const std::filesystem::path appdata = StripTrailingSlash(FieldWide(fields, L"a"));
        const std::filesystem::path source = mm_dir / L"Scripts" / L"mmAsioDsdBridge";
        const std::vector<std::filesystem::path> destinations = AddonDestinations(mm_dir, appdata);
        if (destinations.empty()) {
            Log(install, L"InstallUserAddon has no destination");
            return Fail(install, L"The MediaMonkey addon could not be installed.");
        }
        for (const std::filesystem::path& destination : destinations) {
            Log(install, L"InstallUserAddon " + destination.wstring());
            if (!CopyUserAddon(source, destination)) {
                Log(install, L"InstallUserAddon copy failed for " + destination.wstring());
                return Fail(install, L"The MediaMonkey addon could not be installed.");
            }
        }
        Log(install, L"InstallUserAddon copied the addon");
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The MediaMonkey addon could not be installed.");
    }
}

extern "C" UINT __stdcall RemoveUserAddon(MSIHANDLE install) {
    try {
        const std::map<std::wstring, std::wstring> fields = ParseFields(GetProperty(install, L"CustomActionData"));
        const std::filesystem::path mm_dir = StripTrailingSlash(FieldWide(fields, L"m"));
        const std::filesystem::path appdata = StripTrailingSlash(FieldWide(fields, L"a"));
        const std::vector<std::filesystem::path> destinations = AddonDestinations(mm_dir, appdata);
        for (const std::filesystem::path& destination : destinations) {
            Log(install, L"RemoveUserAddon " + destination.wstring());
            RemoveUserAddonTree(destination);
        }
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        Log(install, L"RemoveUserAddon failed");
        return ERROR_SUCCESS;
    }
}

bool LaunchAsInteractiveUser(MSIHANDLE install, const std::filesystem::path& exe, const std::filesystem::path& mmip, const std::wstring& workdir) {
    std::wstring command = L"\"" + exe.wstring() + L"\" \"" + mmip.wstring() + L"\"";
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION process{};

    DWORD our_session = 0;
    ::ProcessIdToSessionId(::GetCurrentProcessId(), &our_session);
    DWORD explorer = 0;
    for (const ProcessHit& hit : SnapshotProcesses()) {
        if (!mmb::install::IsMediaMonkeyPlayerImage(hit.name) && ContainsInsensitive(hit.name, L"explorer.exe")) {
            DWORD session = 0;
            ::ProcessIdToSessionId(hit.pid, &session);
            if (session == our_session) {
                explorer = hit.pid;
                break;
            }
        }
    }
    if (explorer != 0) {
        HANDLE opened = ::OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, explorer);
        HANDLE token = nullptr;
        HANDLE primary = nullptr;
        const BOOL opened_token = opened != nullptr &&
            ::OpenProcessToken(opened, TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY, &token) != FALSE &&
            ::DuplicateTokenEx(token, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &primary) != FALSE;
        if (opened_token &&
            ::CreateProcessWithTokenW(primary, LOGON_WITH_PROFILE, exe.c_str(), mutable_command.data(), CREATE_UNICODE_ENVIRONMENT, nullptr, workdir.c_str(), &startup, &process) != FALSE) {
            ::CloseHandle(process.hThread);
            ::CloseHandle(process.hProcess);
            ::CloseHandle(primary);
            ::CloseHandle(token);
            ::CloseHandle(opened);
            Log(install, L"OpenMediaMonkeyAddon started MediaMonkey");
            return true;
        }
        const DWORD launch_error = ::GetLastError();
        Log(install, L"CreateProcessWithTokenW failed (" + std::to_wstring(launch_error) + L")");
        if (primary != nullptr) {
            ::CloseHandle(primary);
        }
        if (token != nullptr) {
            ::CloseHandle(token);
        }
        if (opened != nullptr) {
            ::CloseHandle(opened);
        }
    }
    mutable_command.assign(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    if (::CreateProcessW(exe.c_str(), mutable_command.data(), nullptr, nullptr, FALSE, 0, nullptr, workdir.c_str(), &startup, &process) == FALSE) {
        Log(install, L"OpenMediaMonkeyAddon could not start MediaMonkey (" + std::to_wstring(::GetLastError()) + L")");
        return false;
    }
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    Log(install, L"OpenMediaMonkeyAddon started MediaMonkey");
    return true;
}

extern "C" UINT __stdcall OpenMediaMonkeyAddon(MSIHANDLE install) {
    try {
        const std::wstring mm_dir = StripTrailingSlash(GetProperty(install, L"MM_DIR"));
        const std::wstring install_dir = StripTrailingSlash(GetProperty(install, L"INSTALLFOLDER"));
        const std::filesystem::path exe = std::filesystem::path(mm_dir) / L"MediaMonkey.exe";
        const std::filesystem::path mmip = std::filesystem::path(install_dir) / L"mmAsioDsdBridge.mmip";
        Log(install, L"OpenMediaMonkeyAddon " + mmip.wstring());
        std::error_code error;
        if (mm_dir.empty() || install_dir.empty() || !std::filesystem::is_regular_file(exe, error) ||
            !std::filesystem::is_regular_file(mmip, error)) {
            Log(install, L"OpenMediaMonkeyAddon skipped");
            return ERROR_SUCCESS;
        }
        // The program-folder copy runs, and MediaMonkey does not list it.
        // The user-folder copy is what Tools > Addons shows. The service was
        // started again at the end of the execute sequence and stays up.
        const DWORD service_pid = MediaMonkeyServicePid();
        if (!TerminateMatchingPlayers(install, mm_dir, service_pid)) {
            Log(install, L"OpenMediaMonkeyAddon left MediaMonkey running");
            return ERROR_SUCCESS;
        }
        RemoveUserAddonTree(std::filesystem::path(mm_dir) / L"Scripts" / L"mmAsioDsdBridge");
        LaunchAsInteractiveUser(install, exe, mmip, mm_dir);
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return ERROR_SUCCESS;
    }
}

extern "C" UINT __stdcall WriteBridgeConfigAndAcls(MSIHANDLE install) {
    try {
        const std::map<std::wstring, std::wstring> fields = ParseFields(GetProperty(install, L"CustomActionData"));
        // Keys are one letter so the formatted CustomActionData stays inside
        // the 255-character CustomAction.Target column.
        const std::filesystem::path directory = FieldWide(fields, L"d");
        Log(install, L"WriteBridgeConfigAndAcls " + directory.wstring());
        if (directory.empty() || !CreateDirectories(directory)) {
            return Fail(install, L"The configuration folder could not be created.");
        }
        if (GrantModify(directory) != ERROR_SUCCESS) {
            return Fail(install, L"Authenticated Users could not be granted Modify on the configuration folder.");
        }
        mmb::install::InstallChoiceText text;
        text.clsid = FieldUtf8(fields, L"c");
        text.dsd_mode = FieldUtf8(fields, L"m");
        text.bit_order = FieldUtf8(fields, L"b");
        text.silence_ms = FieldUtf8(fields, L"s");
        text.wasapi_mode = FieldUtf8(fields, L"w");
        text.settle_ms = FieldUtf8(fields, L"t");
        text.log_level = FieldUtf8(fields, L"l");
        text.apply_profile = FieldUtf8(fields, L"p") == "1";
        text.apply_globals = FieldUtf8(fields, L"g") == "1";
        std::string error;
        const std::optional<mmb::install::InstallChoices> choices = mmb::install::ParseInstallChoices(text, &error);
        if (!choices) {
            return Fail(install, mmb::WideFromUtf8(error));
        }
        const std::filesystem::path config_path = directory / mmb::kConfigFileName;
        const mmb::ConfigLoadResult loaded = mmb::LoadConfig(config_path);
        if (loaded.status == mmb::ConfigLoadStatus::Invalid) {
            return Fail(install, L"The existing asio-bridge.json could not be read. " + mmb::WideFromUtf8(loaded.error));
        }
        const mmb::BridgeConfig* existing = loaded.status == mmb::ConfigLoadStatus::Loaded ? &loaded.config : nullptr;
        const std::optional<mmb::BridgeConfig> merged = mmb::install::MergeInstalledConfig(existing, *choices, &error);
        if (!merged) {
            return Fail(install, mmb::WideFromUtf8(error));
        }
        if (!mmb::SaveConfigAtomic(config_path, *merged, &error)) {
            return Fail(install, mmb::WideFromUtf8(error.empty() ? "asio-bridge.json could not be saved" : error));
        }
        if (GrantModify(config_path) != ERROR_SUCCESS) {
            return Fail(install, L"Authenticated Users could not be granted Modify on asio-bridge.json.");
        }
        Log(install, L"WriteBridgeConfigAndAcls wrote asio-bridge.json");
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return Fail(install, L"The bridge configuration could not be written.");
    }
}

extern "C" UINT __stdcall CleanupUserRuntime(MSIHANDLE install) {
    try {
        const std::filesystem::path directory = StripTrailingSlash(GetProperty(install, L"CustomActionData"));
        Log(install, L"CleanupUserRuntime " + directory.wstring());
        if (directory.empty()) {
            return ERROR_SUCCESS;
        }
        const mmb::install::CleanupReport report = mmb::install::CleanupUserRuntimeDir(directory);
        for (const std::wstring& note : report.notes) {
            Log(install, note);
        }
        Log(install, L"CleanupUserRuntime deleted " + std::to_wstring(report.deleted.size()) + L" files");
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        Log(install, L"CleanupUserRuntime failed");
        return ERROR_SUCCESS;
    }
}

extern "C" UINT __stdcall CleanupSharedConfig(MSIHANDLE install) {
    try {
        const std::map<std::wstring, std::wstring> fields = ParseFields(GetProperty(install, L"CustomActionData"));
        if (FieldUtf8(fields, L"delete_config") != "1") {
            Log(install, L"CleanupSharedConfig skipped because driver profiles are kept");
            return ERROR_SUCCESS;
        }
        const std::filesystem::path directory = FieldWide(fields, L"config_dir");
        Log(install, L"CleanupSharedConfig " + directory.wstring());
        const mmb::install::CleanupReport report = mmb::install::CleanupSharedConfigDir(directory);
        for (const std::wstring& note : report.notes) {
            Log(install, note);
        }
        if (report.skipped_reparse) {
            Log(install, L"CleanupSharedConfig skipped a reparse point");
        }
        Log(install, report.removed_directory ? L"CleanupSharedConfig removed the configuration folder"
                                              : L"CleanupSharedConfig left the configuration folder");
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        Log(install, L"CleanupSharedConfig failed");
        return ERROR_SUCCESS;
    }
}

extern "C" UINT __stdcall RemoveEmptyAddonDirs(MSIHANDLE install) {
    try {
        const std::filesystem::path root = StripTrailingSlash(GetProperty(install, L"CustomActionData"));
        const std::filesystem::path addon = root / L"Scripts" / L"mmAsioDsdBridge";
        const std::filesystem::path directories[] = {
            addon / L"skin" / L"icon",
            addon / L"skin",
            addon,
        };
        for (const std::filesystem::path& directory : directories) {
            if (mmb::install::PathIsReparsePoint(directory)) {
                Log(install, L"RemoveEmptyAddonDirs skipped reparse point " + directory.wstring());
                continue;
            }
            if (::RemoveDirectoryW(directory.c_str()) != FALSE) {
                Log(install, L"RemoveEmptyAddonDirs removed " + directory.wstring());
            } else {
                Log(install, L"RemoveEmptyAddonDirs left " + directory.wstring());
            }
        }
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        Log(install, L"RemoveEmptyAddonDirs failed");
        return ERROR_SUCCESS;
    }
}
