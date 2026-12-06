#pragma once

// Drives one ASIO driver for one .dsf track (docs/asio_dop_spec.md section 3):
// negotiates native DSD or DoP, creates the buffers, and feeds them from a
// PlaybackPump. All driver calls come from the thread that created the
// engine (the host's COM STA thread); only the ASIO callbacks run elsewhere,
// and they touch nothing but atomics, the pump and the stream ring.

#include "common/asio_defs.hpp"
#include "common/config.hpp"
#include "common/logger.hpp"
#include "host/dsd_packer.hpp"
#include "host/dsd_stream.hpp"
#include "host/playback_pump.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace mmb::host {

// Returns a driver with one reference that the engine releases, or null with `error` set.
using DriverFactory = std::function<IASIO*(const std::string& clsid, std::string* error)>;

// Picks the buffer size to create, in the units getBufferSize reports (PCM
// frames, or 1-bit DSD samples in native DSD mode). Honors the driver's
// granularity (-1: powers of two from min, 0: min only, n: min + k*n), keeps
// the result a multiple of `multiple_of`, and prefers the value closest to
// `preferred` (the larger one on a tie). Returns 0 when nothing fits.
long ChooseBufferSize(long min_size, long max_size, long preferred, long granularity, long multiple_of) noexcept;

// "Int32LSB", "DSDInt8LSB1", ... or "other".
const char* AsioSampleTypeName(long type) noexcept;

struct EngineTuning {
    DsdStreamOptions stream;
    unsigned prime_timeout_ms = 3000;  // how long Start waits for the prefetch ring
    unsigned stop_timeout_ms = 2000;   // bound on each wait inside Stop
};

struct EngineOpenParams {
    std::filesystem::path path;
    std::string clsid;
    DriverProfile profile;
    std::uint32_t start_ms = 0;
};

struct EngineSnapshot {
    bool open = false;
    bool started = false;
    bool paused = false;
    bool playing = false;  // audio is flowing: started, not paused, not finished
    bool eof = false;      // the whole track has played out
    std::uint64_t position_ms = 0;
    std::uint64_t duration_ms = 0;
    std::string mode;   // "DSD64 Native (LSB1)", "DSD128 DoP", ...
    std::string error;  // a stream read error or a driver reset request; empty when healthy
};

struct EngineCounters {
    std::uint64_t callbacks = 0;
    std::uint64_t audio_units = 0;
    std::uint64_t silence_units = 0;
    std::uint64_t underruns = 0;
    std::uint64_t overloads = 0;
};

class AsioEngine {
public:
    AsioEngine(DriverFactory factory, void* window, Logger* logger, EngineTuning tuning = {});
    ~AsioEngine();
    AsioEngine(const AsioEngine&) = delete;
    AsioEngine& operator=(const AsioEngine&) = delete;

    // Loads the driver, negotiates the format and prepares the stream. Nothing
    // plays until Play(). On failure everything is released and `error` says why.
    bool Open(const EngineOpenParams& params, std::string* error);

    // The first call starts the driver (lead-in silence, then audio); later
    // calls resume from Pause.
    bool Play(std::string* error);
    void Pause();
    bool Seek(std::uint32_t time_ms);

    // Plays out the lead-out silence, then stops the driver. The engine stays
    // open until Close().
    void Stop();
    void Close();

    bool is_open() const noexcept { return driver_ != nullptr; }
    EngineSnapshot Snapshot();
    EngineCounters Counters() const noexcept;
    // One compact line of the real-time counters, for the control-thread summary.
    std::string SummaryLine();

    // Negotiated values, valid while open.
    OutputKind output_kind() const noexcept { return kind_; }
    bool native_dsd() const noexcept { return !IsDoP(kind_); }
    double sample_rate() const noexcept { return sample_rate_; }
    long buffer_size() const noexcept { return buffer_size_; }
    std::size_t buffer_units() const noexcept { return buffer_units_; }
    std::size_t lead_silence_units() const noexcept { return lead_units_; }
    const std::string& mode() const noexcept { return mode_; }

    // Called by the ASIO callbacks. Public only so the C trampolines can reach them.
    void OnBufferSwitch(long index) noexcept;
    long OnAsioMessage(long selector, long value) noexcept;
    void OnSampleRateChanged(double rate) noexcept;

private:
    bool Negotiate(const EngineOpenParams& params, const DsfInfo& info, std::string* error);
    bool TryNative(const EngineOpenParams& params, const DsfInfo& info, std::string* reason);
    bool SetupDoP(const EngineOpenParams& params, const DsfInfo& info, std::string* error);
    bool QueryOutputTypes(unsigned channels, ASIOSampleType* type, std::string* error);
    bool SetRate(double rate, std::string* error);
    void RevertToPcm() noexcept;
    void Log(LogLevel level, const std::string& message);
    std::string DriverMessage();
    void ReleaseAll() noexcept;
    bool WaitSilence(std::uint64_t units, unsigned timeout_ms) const;

    DriverFactory factory_;
    void* window_ = nullptr;
    Logger* logger_ = nullptr;
    EngineTuning tuning_;

    IASIO* driver_ = nullptr;
    bool buffers_created_ = false;
    bool driver_started_ = false;
    bool dsd_format_set_ = false;
    bool paused_ = false;
    std::string clsid_;

    DsfInfo info_;
    OutputKind kind_ = OutputKind::NativeLSB1;
    std::string mode_;
    double sample_rate_ = 0;
    long buffer_size_ = 0;
    std::size_t buffer_units_ = 0;
    std::size_t lead_units_ = 0;
    std::size_t ahead_units_ = 0;  // output latency, in units
    std::uint32_t seek_floor_ms_ = 0;
    bool output_ready_ = false;
    std::string sticky_error_;

    ASIOBufferInfo buffer_infos_[kMaxDsfChannels] = {};
    void* channel_ptrs_[2][kMaxDsfChannels] = {};
    ASIOCallbacks callbacks_ = {};

    std::unique_ptr<DsdStream> stream_;
    std::unique_ptr<PlaybackPump> pump_;

    std::atomic<bool> ready_{false};  // the callback may feed the pump
    std::atomic<std::uint64_t> callback_count_{0};
    std::atomic<std::uint64_t> overload_count_{0};
    std::atomic<bool> reset_requested_{false};
    std::atomic<bool> rate_changed_{false};
};

}  // namespace mmb::host
