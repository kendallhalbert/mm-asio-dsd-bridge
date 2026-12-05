#pragma once

#include "common/log_level.hpp"
#include "common/paths.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

namespace mmb {

inline constexpr std::uint64_t kDefaultMaxLogBytes = 5ull * 1024ull * 1024ull;
inline constexpr unsigned kDefaultMaxLogArchives = 3;

// Prefix of every line mirrored to OutputDebugStringW.
inline constexpr std::wstring_view kDebugViewPrefix = L"[MM-ASIO-BRIDGE] ";

// A mirrored line, prefix and trailing newline included, stays under this
// many UTF-16 units (DBWIN_BUFFER is 4 KB in total).
inline constexpr std::size_t kDebugViewMaxChars = 1024;

// Replaces every occurrence of `secret` (ASCII case-insensitive) with
// "[REDACTED]". Use it on any text that may carry the session bearer token
// before the text reaches a log. An empty secret leaves the text unchanged.
std::string RedactSecret(std::string_view message, std::string_view secret);

// Rotating file logger with a DebugView mirror (docs/asio_dop_spec.md section 8).
//
// Thread-safe. Log() takes a mutex and performs file I/O, so it must never be
// called from the ASIO bufferSwitch / bufferSwitchTimeInfo callback: count
// with atomics there and log the totals from a control thread.
class Logger {
public:
    struct Options {
        // Full path of the active log file, e.g. <logs>\plugin.log.
        std::filesystem::path file;
        LogLevel level = kDefaultLogLevel;
        // The file is rotated before a line would take it past this size.
        std::uint64_t max_bytes = kDefaultMaxLogBytes;
        // Archives kept as <file>.1 (newest) to <file>.<max_archives> (oldest).
        unsigned max_archives = kDefaultMaxLogArchives;
    };

    // Receives each mirrored line: prefix, text, trailing '\n'.
    using DebugSink = std::function<void(std::wstring_view)>;

    Logger();
    ~Logger();
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    // Creates the parent directory and opens the file for append. Returns
    // false when the file cannot be opened; the DebugView mirror still works.
    bool Open(const Options& options);
    void Close();
    bool IsOpen() const;

    void SetLevel(LogLevel level) noexcept;
    LogLevel GetLevel() const noexcept;
    bool ShouldLog(LogLevel level) const noexcept;

    // Writes one line:
    //   YYYY-MM-DDTHH:MM:SS.mmmZ [LEVEL] [pid:tid] [component] message
    // Control characters in component and message become spaces, so one call
    // is always one line.
    void Log(LogLevel level, std::string_view component, std::string_view message);

    // Replaces OutputDebugStringW as the mirror target. Pass an empty function
    // to restore it. Tests use this to observe the mirror.
    void SetDebugSink(DebugSink sink);

private:
    bool OpenFileLocked();
    void CloseFileLocked();
    void RotateLocked();
    void MirrorLocked(std::string_view line);

    mutable std::mutex mutex_;
    std::atomic<int> level_;
    std::filesystem::path path_;
    void* file_ = nullptr;
    std::uint64_t size_ = 0;
    std::uint64_t max_bytes_ = kDefaultMaxLogBytes;
    unsigned max_archives_ = kDefaultMaxLogArchives;
    DebugSink sink_;
};

}  // namespace mmb
