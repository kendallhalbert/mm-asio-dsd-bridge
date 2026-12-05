#include "common/logger.hpp"

#include "common/text.hpp"

#include <windows.h>

#include <cstdio>
#include <system_error>
#include <utility>

namespace mmb {
namespace {

constexpr std::string_view kRedacted = "[REDACTED]";

constexpr std::string_view LevelTag(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Error:
        return "ERROR";
    case LogLevel::Warn:
        return "WARN";
    case LogLevel::Info:
        return "INFO";
    case LogLevel::Debug:
        return "DEBUG";
    case LogLevel::Trace:
        return "TRACE";
    }
    return "INFO";
}

void AppendSanitized(std::string& out, std::string_view text) {
    for (const char ch : text) {
        const auto byte = static_cast<unsigned char>(ch);
        out.push_back((byte < 0x20 || byte == 0x7F) ? ' ' : ch);
    }
}

std::string FormatLine(LogLevel level, std::string_view component, std::string_view message) {
    SYSTEMTIME now{};
    ::GetSystemTime(&now);

    char prefix[96] = {};
    const int prefix_length = std::snprintf(
        prefix,
        sizeof(prefix),
        "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ [%.*s] [%lu:%lu] [",
        static_cast<unsigned>(now.wYear),
        static_cast<unsigned>(now.wMonth),
        static_cast<unsigned>(now.wDay),
        static_cast<unsigned>(now.wHour),
        static_cast<unsigned>(now.wMinute),
        static_cast<unsigned>(now.wSecond),
        static_cast<unsigned>(now.wMilliseconds),
        static_cast<int>(LevelTag(level).size()),
        LevelTag(level).data(),
        static_cast<unsigned long>(::GetCurrentProcessId()),
        static_cast<unsigned long>(::GetCurrentThreadId()));

    std::string line;
    line.reserve(static_cast<std::size_t>(prefix_length > 0 ? prefix_length : 0) + component.size() + message.size() + 4);
    if (prefix_length > 0) {
        line.append(prefix, static_cast<std::size_t>(prefix_length));
    }
    AppendSanitized(line, component);
    line.append("] ");
    AppendSanitized(line, message);
    return line;
}

std::wstring ArchivePath(const std::filesystem::path& path, unsigned index) {
    return path.native() + L"." + std::to_wstring(index);
}

}  // namespace

std::string RedactSecret(std::string_view message, std::string_view secret) {
    if (secret.empty() || message.size() < secret.size()) {
        return std::string(message);
    }
    std::string out;
    out.reserve(message.size());
    std::size_t index = 0;
    while (index < message.size()) {
        if (message.size() - index >= secret.size() &&
            EqualsIgnoreCaseAscii(message.substr(index, secret.size()), secret)) {
            out.append(kRedacted);
            index += secret.size();
        } else {
            out.push_back(message[index]);
            ++index;
        }
    }
    return out;
}

Logger::Logger() : level_(static_cast<int>(kDefaultLogLevel)) {}

Logger::~Logger() {
    Close();
}

bool Logger::Open(const Options& options) {
    std::lock_guard<std::mutex> lock(mutex_);
    CloseFileLocked();
    path_ = options.file;
    max_bytes_ = options.max_bytes;
    max_archives_ = options.max_archives;
    level_.store(static_cast<int>(options.level), std::memory_order_relaxed);
    if (path_.empty()) {
        return false;
    }
    std::error_code ignored;
    std::filesystem::create_directories(path_.parent_path(), ignored);
    return OpenFileLocked();
}

void Logger::Close() {
    std::lock_guard<std::mutex> lock(mutex_);
    CloseFileLocked();
}

bool Logger::IsOpen() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return file_ != nullptr;
}

void Logger::SetLevel(LogLevel level) noexcept {
    level_.store(static_cast<int>(level), std::memory_order_relaxed);
}

LogLevel Logger::GetLevel() const noexcept {
    return static_cast<LogLevel>(level_.load(std::memory_order_relaxed));
}

bool Logger::ShouldLog(LogLevel level) const noexcept {
    return static_cast<int>(level) <= level_.load(std::memory_order_relaxed);
}

void Logger::SetDebugSink(DebugSink sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    sink_ = std::move(sink);
}

void Logger::Log(LogLevel level, std::string_view component, std::string_view message) {
    if (!ShouldLog(level)) {
        return;
    }
    std::string line = FormatLine(level, component, message);

    std::lock_guard<std::mutex> lock(mutex_);
    if (MirrorsToDebugView(GetLevel())) {
        MirrorLocked(line);
    }
    if (file_ == nullptr) {
        return;
    }

    line.append("\r\n");
    if (size_ > 0 && size_ + line.size() > max_bytes_) {
        RotateLocked();
        if (file_ == nullptr) {
            return;
        }
    }
    DWORD written = 0;
    if (::WriteFile(static_cast<HANDLE>(file_), line.data(), static_cast<DWORD>(line.size()), &written, nullptr) != FALSE) {
        size_ += written;
    }
}

bool Logger::OpenFileLocked() {
    const HANDLE handle = ::CreateFileW(
        path_.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        file_ = nullptr;
        size_ = 0;
        return false;
    }
    LARGE_INTEGER size{};
    size_ = (::GetFileSizeEx(handle, &size) != FALSE && size.QuadPart > 0) ? static_cast<std::uint64_t>(size.QuadPart) : 0;
    file_ = handle;
    return true;
}

void Logger::CloseFileLocked() {
    if (file_ != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(file_));
        file_ = nullptr;
    }
    size_ = 0;
}

void Logger::RotateLocked() {
    CloseFileLocked();
    if (max_archives_ == 0) {
        ::DeleteFileW(path_.c_str());
    } else {
        // .2 -> .3 replaces the oldest archive, then .1 -> .2, then the live file -> .1.
        for (unsigned index = max_archives_; index >= 1; --index) {
            const std::wstring target = ArchivePath(path_, index);
            const std::wstring source = (index == 1) ? path_.native() : ArchivePath(path_, index - 1);
            ::MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }
    OpenFileLocked();
}

void Logger::MirrorLocked(std::string_view line) {
    std::wstring wide(kDebugViewPrefix);
    wide.append(WideFromUtf8(line));

    // Leave room for the newline and stay strictly under the limit.
    const std::size_t max_body = kDebugViewMaxChars - 2;
    if (wide.size() > max_body) {
        wide.resize(max_body);
        // Never end on the first half of a surrogate pair.
        if (!wide.empty() && wide.back() >= 0xD800 && wide.back() <= 0xDBFF) {
            wide.pop_back();
        }
    }
    wide.push_back(L'\n');

    if (sink_) {
        sink_(wide);
    } else {
        ::OutputDebugStringW(wide.c_str());
    }
}

}  // namespace mmb
