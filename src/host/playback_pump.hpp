#pragma once

// Turns the prefetched DSD stream into ASIO output buffers. Fill() is called
// from bufferSwitch, so it never allocates, locks, logs or does file I/O: it
// reads atomics, copies from the lock-free stream ring and packs into the
// driver's buffers (docs/asio_dop_spec.md section 8.2).
//
// Transport changes are DSD-safe: playback starts and stops through runs of
// DSD silence (0x69; with DoP the 0x05/0xFA markers keep running) and is never
// scaled or faded.

#include "host/dsd_packer.hpp"
#include "host/dsd_stream.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace mmb::host {

inline constexpr std::size_t kMinDoPMarkerFrames = 32;  // docs/asio_dop_spec.md section 4.2

struct PumpConfig {
    OutputKind kind = OutputKind::NativeLSB1;
    unsigned channels = 2;
    unsigned source_bits_per_sample = 1;  // from the DSF header
    // Silence units emitted before audio starts and after it stops (DoP: at least 32).
    std::size_t lead_silence_units = 0;
    // Silence units emitted after the last audio unit so the driver's own buffers
    // play out before the end of the track is reported.
    std::size_t drain_units = 0;
    // Largest buffer Fill() is asked for; sizes the preallocated scratch space.
    std::size_t max_units_per_buffer = 8192;
};

enum class PumpState : std::uint32_t {
    Idle,      // created; outputs silence until Play()
    LeadIn,    // silence before audio
    Playing,   // audio
    Seeking,   // silence while the stream refills after a seek
    LeadOut,   // silence after audio, before pausing or stopping
    Paused,    // silence
    Draining,  // the stream ended; silence while the driver plays out its buffers
    Stopped,   // Stop() finished its lead-out
    Finished,  // the stream ended and the drain completed
};

struct PumpCounters {
    std::uint64_t audio_units = 0;
    std::uint64_t silence_units = 0;
    std::uint64_t underruns = 0;
    std::uint64_t fills = 0;
};

class PlaybackPump {
public:
    // `stream` must outlive the pump.
    PlaybackPump(DsdStream& stream, const PumpConfig& config);

    // --- Control thread (lock-free, any thread) -------------------------------
    void Play() noexcept;
    void Pause() noexcept;
    void Stop() noexcept;
    // Call after DsdStream::Seek().
    void NotifySeek() noexcept;

    // --- bufferSwitch thread --------------------------------------------------
    // Writes `units` units into buffers[0..channels). noexcept, allocation-free.
    void Fill(void* const* buffers, std::size_t units) noexcept;

    // --- Anything -------------------------------------------------------------
    PumpState state() const noexcept { return static_cast<PumpState>(state_pub_.load(std::memory_order_acquire)); }
    bool finished() const noexcept { return state() == PumpState::Finished; }
    bool stopped() const noexcept { return state() == PumpState::Stopped; }
    PumpCounters counters() const noexcept;
    const PumpConfig& config() const noexcept { return config_; }

private:
    enum class Desired : std::uint32_t { Stop, Run, Pause };

    void ApplyControl() noexcept;
    void SetState(PumpState state) noexcept;
    std::size_t EmitSilence(std::uint8_t* const* out, std::size_t units) noexcept;
    std::size_t EmitAudio(std::uint8_t* const* out, std::size_t units) noexcept;

    DsdStream& stream_;
    PumpConfig config_;
    std::size_t out_bytes_per_unit_ = 1;
    std::size_t src_bytes_per_unit_ = 1;
    std::unique_ptr<std::uint8_t[]> scratch_;
    std::uint8_t* scratch_ptrs_[kMaxDsfChannels] = {};

    // Written by the control thread.
    // A new pump idles (as if paused) until Play(); Stop() ends it from any state.
    std::atomic<std::uint32_t> desired_{static_cast<std::uint32_t>(Desired::Pause)};
    std::atomic<std::uint32_t> seek_gen_{0};

    // Owned by the bufferSwitch thread.
    PumpState state_ = PumpState::Idle;
    PumpState lead_out_target_ = PumpState::Paused;
    std::size_t remaining_ = 0;  // units left in the current silence segment
    std::uint32_t seen_seek_gen_ = 0;
    bool seek_pending_ = false;
    std::uint32_t phase_ = 0;  // DoP marker phase, advances one per unit

    std::atomic<std::uint32_t> state_pub_{static_cast<std::uint32_t>(PumpState::Idle)};
    std::atomic<std::uint64_t> audio_units_{0};
    std::atomic<std::uint64_t> silence_units_{0};
    std::atomic<std::uint64_t> underruns_{0};
    std::atomic<std::uint64_t> fills_{0};
};

}  // namespace mmb::host
