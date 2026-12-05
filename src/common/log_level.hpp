#pragma once

#include <initializer_list>
#include <optional>
#include <string_view>

namespace mmb {

// Ordered from least to most verbose. A message is emitted when its level is
// less than or equal to the active level.
enum class LogLevel {
    Error = 0,
    Warn = 1,
    Info = 2,
    Debug = 3,
    Trace = 4,
};

inline constexpr LogLevel kDefaultLogLevel = LogLevel::Info;

// Spelling used in asio-bridge.json, the pipe protocol and the HTTP API.
constexpr std::string_view ToString(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Error:
        return "Error";
    case LogLevel::Warn:
        return "Warn";
    case LogLevel::Info:
        return "Info";
    case LogLevel::Debug:
        return "Debug";
    case LogLevel::Trace:
        return "Trace";
    }
    return "Info";
}

// Exact, case-sensitive match of the five documented names.
constexpr std::optional<LogLevel> ParseLogLevel(std::string_view text) noexcept {
    for (const LogLevel level : {LogLevel::Error, LogLevel::Warn, LogLevel::Info, LogLevel::Debug, LogLevel::Trace}) {
        if (text == ToString(level)) {
            return level;
        }
    }
    return std::nullopt;
}

// Debug and Trace are the levels that mirror to OutputDebugStringW.
constexpr bool MirrorsToDebugView(LogLevel level) noexcept {
    return level == LogLevel::Debug || level == LogLevel::Trace;
}

}  // namespace mmb
