#pragma once

#include <filesystem>

namespace mmb {

inline constexpr wchar_t kAppDirName[] = L"mm-asio-dsd-bridge";
inline constexpr wchar_t kConfigFileName[] = L"asio-bridge.json";
inline constexpr wchar_t kConfigTempFileName[] = L"asio-bridge.json.tmp";
inline constexpr wchar_t kSessionFileName[] = L"session.json";
inline constexpr wchar_t kPluginLogFileName[] = L"plugin.log";
inline constexpr wchar_t kHostLogFileName[] = L"host.log";

// Each helper returns an empty path when Windows cannot resolve the folder.

// %LOCALAPPDATA%\mm-asio-dsd-bridge: per-user runtime state.
std::filesystem::path GetLocalDataDirectory();

// %LOCALAPPDATA%\mm-asio-dsd-bridge\logs
std::filesystem::path GetLogsDirectory();

// %LOCALAPPDATA%\mm-asio-dsd-bridge\session.json
std::filesystem::path GetSessionFilePath();

// %ProgramData%\mm-asio-dsd-bridge: configuration shared by every user.
std::filesystem::path GetConfigDirectory();

// %ProgramData%\mm-asio-dsd-bridge\asio-bridge.json
std::filesystem::path GetConfigPath();

}  // namespace mmb
