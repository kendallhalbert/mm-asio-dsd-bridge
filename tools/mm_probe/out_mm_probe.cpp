// out_mm_probe.dll: a silent Winamp output plugin that records how MediaMonkey
// drives its output (docs/asio_dop_spec.md section 9.1). It plays nothing. It
// accepts audio at real-time rate, as a sound card would, and writes every
// call to probe_out.log.
//
// Transport calls (Open, Close, Flush, Pause, ...) are logged one line each.
// The calls MediaMonkey makes hundreds of times a second (Write, CanWrite,
// IsPlaying, GetOutputTime, GetWrittenTime) are logged when their answer
// changes meaning and otherwise as one summary line per second.

#include "common/logger.hpp"
#include "common/text.hpp"
#include "common/winamp_out.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>

namespace {

constexpr wchar_t kLogFileName[] = L"probe_out.log";
constexpr wchar_t kLogDirOverrideVariable[] = L"MM_PROBE_LOG_DIR";
constexpr char kComponent[] = "probe";
constexpr int kDefaultBufferMs = 500;
constexpr int kMinBufferMs = 200;
constexpr int kMaxBufferMs = 2000;
// Winamp inputs write at most 8192 bytes at a time; never model a buffer
// too small to take a few such writes.
constexpr std::int64_t kMinCapacityBytes = 65536;

char g_description[] = "MM Probe (silent, logs calls)";

struct Counters {
    unsigned write_calls = 0;
    unsigned write_busy = 0;
    std::uint64_t write_bytes = 0;
    unsigned can_write_calls = 0;
    int can_write_last = 0;
    unsigned is_playing_calls = 0;
    int is_playing_last = 0;
    unsigned output_time_calls = 0;
    int output_time_last = 0;
    unsigned written_time_calls = 0;
    int written_time_last = 0;

    bool Any() const {
        return write_calls != 0 || can_write_calls != 0 || is_playing_calls != 0 || output_time_calls != 0 ||
               written_time_calls != 0;
    }
};

struct Probe {
    std::mutex mutex;
    mmb::Logger log;
    std::filesystem::path log_path;

    bool open = false;
    int samplerate = 0;
    int channels = 0;
    int bits = 0;
    std::int64_t bytes_per_second = 0;
    std::int64_t capacity_bytes = 0;
    int buffer_ms = kDefaultBufferMs;

    // Position model. `played` trails `written` and advances with the wall
    // clock while not paused; it never passes `written` (an underrun stalls).
    std::int64_t base_ms = 0;
    std::uint64_t written_bytes = 0;
    double played_bytes = 0.0;
    std::int64_t last_tick = 0;
    bool paused = false;

    // Totals for the Close line.
    std::uint64_t session_written_bytes = 0;

    bool first_write_pending = false;
    int last_is_playing = -1;
    int last_volume = -1000;
    int last_pan = -1000;

    Counters counters;
    std::int64_t summary_tick = 0;
    std::int64_t qpc_frequency = 1;
};

Probe g_probe;

std::int64_t Now() {
    LARGE_INTEGER counter{};
    ::QueryPerformanceCounter(&counter);
    return counter.QuadPart;
}

std::string Format(const char* format, ...) {
    char buffer[512] = {};
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return buffer;
}

std::filesystem::path ResolveLogDirectory() {
    wchar_t override_dir[MAX_PATH] = {};
    const DWORD length = ::GetEnvironmentVariableW(kLogDirOverrideVariable, override_dir, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        return override_dir;
    }
    return mmb::GetLogsDirectory();
}

// --- Everything below is called with g_probe.mutex held ---------------------

void Advance() {
    const std::int64_t now = Now();
    if (g_probe.open && !g_probe.paused && g_probe.bytes_per_second > 0) {
        const double seconds = static_cast<double>(now - g_probe.last_tick) / static_cast<double>(g_probe.qpc_frequency);
        g_probe.played_bytes = std::min(
            static_cast<double>(g_probe.written_bytes),
            g_probe.played_bytes + seconds * static_cast<double>(g_probe.bytes_per_second));
    }
    g_probe.last_tick = now;
}

int BytesToMs(double bytes) {
    if (g_probe.bytes_per_second <= 0) {
        return 0;
    }
    return static_cast<int>(bytes * 1000.0 / static_cast<double>(g_probe.bytes_per_second));
}

int OutputMs() {
    return static_cast<int>(g_probe.base_ms) + BytesToMs(g_probe.played_bytes);
}

int WrittenMs() {
    return static_cast<int>(g_probe.base_ms) + BytesToMs(static_cast<double>(g_probe.written_bytes));
}

std::int64_t FreeBytes() {
    const std::int64_t pending = static_cast<std::int64_t>(g_probe.written_bytes) - static_cast<std::int64_t>(g_probe.played_bytes);
    return std::max<std::int64_t>(0, g_probe.capacity_bytes - pending);
}

void FlushSummary() {
    Counters& c = g_probe.counters;
    if (c.Any()) {
        g_probe.log.Log(
            mmb::LogLevel::Info,
            kComponent,
            Format(
                "calls: Write n=%u bytes=%llu busy=%u | CanWrite n=%u last=%d | IsPlaying n=%u last=%d | "
                "GetOutputTime n=%u last=%d | GetWrittenTime n=%u last=%d",
                c.write_calls,
                static_cast<unsigned long long>(c.write_bytes),
                c.write_busy,
                c.can_write_calls,
                c.can_write_last,
                c.is_playing_calls,
                c.is_playing_last,
                c.output_time_calls,
                c.output_time_last,
                c.written_time_calls,
                c.written_time_last));
    }
    c = Counters{};
    g_probe.summary_tick = Now();
}

// Called on every high-frequency call: one summary line per second at most.
void MaybeFlushSummary() {
    if (Now() - g_probe.summary_tick >= g_probe.qpc_frequency) {
        FlushSummary();
    }
}

// Transport events flush the pending summary first, so the log reads in order.
void LogEvent(const std::string& text) {
    FlushSummary();
    g_probe.log.Log(mmb::LogLevel::Info, kComponent, text);
}

// --- Out_Module callbacks ----------------------------------------------------

void __cdecl ProbeConfig(HWND parent) {
    std::wstring path;
    {
        std::lock_guard<std::mutex> lock(g_probe.mutex);
        LogEvent("Config");
        path = g_probe.log_path.wstring();
    }
    const std::wstring text =
        L"MM Probe plays no sound. It records how MediaMonkey drives its audio output.\n\nLog file:\n" + path;
    ::MessageBoxW(parent, text.c_str(), L"MM Probe", MB_OK | MB_ICONINFORMATION);
}

void __cdecl ProbeAbout(HWND parent) {
    {
        std::lock_guard<std::mutex> lock(g_probe.mutex);
        LogEvent("About");
    }
    ::MessageBoxW(
        parent,
        L"MM Probe: diagnostic output plugin of mm-asio-dsd-bridge.\nSilent. Logs every output call.",
        L"MM Probe",
        MB_OK | MB_ICONINFORMATION);
}

void __cdecl ProbeInit() {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    LARGE_INTEGER frequency{};
    ::QueryPerformanceFrequency(&frequency);
    g_probe.qpc_frequency = frequency.QuadPart > 0 ? frequency.QuadPart : 1;
    g_probe.summary_tick = Now();

    const std::filesystem::path directory = ResolveLogDirectory();
    g_probe.log_path = directory.empty() ? std::filesystem::path() : directory / kLogFileName;

    mmb::Logger::Options options;
    options.file = g_probe.log_path;
    options.level = mmb::LogLevel::Info;
    g_probe.log.Open(options);

    wchar_t host[MAX_PATH] = {};
    ::GetModuleFileNameW(nullptr, host, MAX_PATH);
    LogEvent(Format("Init host=\"%s\" pointer_bits=%u", mmb::Utf8FromWide(host).c_str(), static_cast<unsigned>(sizeof(void*) * 8)));
}

void __cdecl ProbeQuit() {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    LogEvent("Quit");
    g_probe.open = false;
    g_probe.log.Close();
}

int __cdecl ProbeOpen(int samplerate, int numchannels, int bitspersamp, int bufferlenms, int prebufferms) {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    const bool was_open = g_probe.open;

    const std::int64_t bytes_per_frame = static_cast<std::int64_t>(numchannels) * ((static_cast<std::int64_t>(bitspersamp) + 7) / 8);
    const std::int64_t bytes_per_second = static_cast<std::int64_t>(samplerate) * bytes_per_frame;
    if (samplerate <= 0 || numchannels <= 0 || bitspersamp <= 0 || bytes_per_second <= 0) {
        LogEvent(Format(
            "Open samplerate=%d numchannels=%d bitspersamp=%d bufferlenms=%d prebufferms=%d -> -1 (invalid format)%s",
            samplerate,
            numchannels,
            bitspersamp,
            bufferlenms,
            prebufferms,
            was_open ? " [output was already open]" : ""));
        return -1;
    }

    g_probe.buffer_ms = bufferlenms > 0 ? std::clamp(bufferlenms, kMinBufferMs, kMaxBufferMs) : kDefaultBufferMs;
    g_probe.samplerate = samplerate;
    g_probe.channels = numchannels;
    g_probe.bits = bitspersamp;
    g_probe.bytes_per_second = bytes_per_second;
    g_probe.capacity_bytes = std::max(kMinCapacityBytes, bytes_per_second * g_probe.buffer_ms / 1000);
    g_probe.capacity_bytes -= g_probe.capacity_bytes % bytes_per_frame;
    g_probe.base_ms = 0;
    g_probe.written_bytes = 0;
    g_probe.played_bytes = 0.0;
    g_probe.session_written_bytes = 0;
    g_probe.paused = false;
    g_probe.open = true;
    g_probe.first_write_pending = true;
    g_probe.last_is_playing = -1;
    g_probe.last_tick = Now();

    LogEvent(Format(
        "Open samplerate=%d numchannels=%d bitspersamp=%d bufferlenms=%d prebufferms=%d -> %d%s",
        samplerate,
        numchannels,
        bitspersamp,
        bufferlenms,
        prebufferms,
        g_probe.buffer_ms,
        was_open ? " [output was already open]" : ""));
    return g_probe.buffer_ms;
}

void __cdecl ProbeClose() {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    Advance();
    LogEvent(Format(
        "Close was_open=%d session_written_bytes=%llu written_ms=%d output_ms=%d unplayed_ms=%d",
        g_probe.open ? 1 : 0,
        static_cast<unsigned long long>(g_probe.session_written_bytes),
        WrittenMs(),
        OutputMs(),
        WrittenMs() - OutputMs()));
    g_probe.open = false;
}

int __cdecl ProbeWrite(char* /*buf*/, int len) {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    Advance();
    int result = 0;
    if (!g_probe.open) {
        result = 1;
    } else if (len > 0) {
        if (static_cast<std::int64_t>(len) > FreeBytes()) {
            result = 1;
        } else {
            g_probe.written_bytes += static_cast<std::uint64_t>(len);
            g_probe.session_written_bytes += static_cast<std::uint64_t>(len);
        }
    }

    if (g_probe.first_write_pending && g_probe.open) {
        g_probe.first_write_pending = false;
        LogEvent(Format("Write (first after Open/Flush) len=%d -> %d", len, result));
    }
    g_probe.counters.write_calls += 1;
    if (result == 0 && len > 0) {
        g_probe.counters.write_bytes += static_cast<std::uint64_t>(len);
    } else if (result != 0) {
        g_probe.counters.write_busy += 1;
    }
    MaybeFlushSummary();
    return result;
}

int __cdecl ProbeCanWrite() {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    Advance();
    // Like a real device buffer: it keeps accepting data while paused until it is full.
    const int result = g_probe.open ? static_cast<int>(std::min<std::int64_t>(FreeBytes(), INT32_MAX)) : 0;
    g_probe.counters.can_write_calls += 1;
    g_probe.counters.can_write_last = result;
    MaybeFlushSummary();
    return result;
}

int __cdecl ProbeIsPlaying() {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    Advance();
    const int result = (g_probe.open && static_cast<double>(g_probe.written_bytes) - g_probe.played_bytes >= 1.0) ? 1 : 0;
    if (result != g_probe.last_is_playing) {
        LogEvent(Format(
            "IsPlaying -> %d (was %d) written_ms=%d output_ms=%d", result, g_probe.last_is_playing, WrittenMs(), OutputMs()));
        g_probe.last_is_playing = result;
    }
    g_probe.counters.is_playing_calls += 1;
    g_probe.counters.is_playing_last = result;
    MaybeFlushSummary();
    return result;
}

int __cdecl ProbePause(int pause) {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    Advance();
    const int previous = g_probe.paused ? 1 : 0;
    g_probe.paused = pause != 0;
    LogEvent(Format("Pause pause=%d -> %d output_ms=%d written_ms=%d", pause, previous, OutputMs(), WrittenMs()));
    return previous;
}

void __cdecl ProbeSetVolume(int volume) {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    if (volume != g_probe.last_volume) {
        g_probe.last_volume = volume;
        LogEvent(Format("SetVolume volume=%d", volume));
    }
}

void __cdecl ProbeSetPan(int pan) {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    if (pan != g_probe.last_pan) {
        g_probe.last_pan = pan;
        LogEvent(Format("SetPan pan=%d", pan));
    }
}

void __cdecl ProbeFlush(int t) {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    Advance();
    LogEvent(Format("Flush t=%d output_ms_before=%d written_ms_before=%d paused=%d", t, OutputMs(), WrittenMs(), g_probe.paused ? 1 : 0));
    g_probe.base_ms = t;
    g_probe.written_bytes = 0;
    g_probe.played_bytes = 0.0;
    g_probe.first_write_pending = true;
    g_probe.last_is_playing = -1;
}

int __cdecl ProbeGetOutputTime() {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    Advance();
    const int result = OutputMs();
    g_probe.counters.output_time_calls += 1;
    g_probe.counters.output_time_last = result;
    MaybeFlushSummary();
    return result;
}

int __cdecl ProbeGetWrittenTime() {
    std::lock_guard<std::mutex> lock(g_probe.mutex);
    Advance();
    const int result = WrittenMs();
    g_probe.counters.written_time_calls += 1;
    g_probe.counters.written_time_last = result;
    MaybeFlushSummary();
    return result;
}

Out_Module g_module = {
    OUT_VER,
    g_description,
    0x4D4D5042,  // 'MMPB': any id >= 65536 marks a third-party plugin
    nullptr,
    nullptr,
    ProbeConfig,
    ProbeAbout,
    ProbeInit,
    ProbeQuit,
    ProbeOpen,
    ProbeClose,
    ProbeWrite,
    ProbeCanWrite,
    ProbeIsPlaying,
    ProbePause,
    ProbeSetVolume,
    ProbeSetPan,
    ProbeFlush,
    ProbeGetOutputTime,
    ProbeGetWrittenTime,
};

}  // namespace

// Exported undecorated through out_mm_probe.def.
extern "C" Out_Module* __cdecl winampGetOutModule() {
    return &g_module;
}
