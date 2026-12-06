#pragma once

// Prefetching DSD stream: a worker thread reads the .dsf into a ring of
// preallocated chunks, and the real-time ASIO callback copies out of the ring.
//
// The consumer side (Read, HasData) takes no lock, allocates nothing and never
// touches the disk, so it is safe inside bufferSwitch (docs/asio_dop_spec.md
// section 8.2). A seek is an epoch change: chunks read for an older epoch are
// dropped by the consumer, so no lock or flush handshake is needed.

#include "host/dsf_reader.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace mmb::host {

struct DsdStreamOptions {
    std::size_t chunk_bytes = 32768;  // bytes per channel in one chunk (about 93 ms of DSD64)
    std::size_t chunk_count = 16;
    // false: no worker thread; the caller fills the ring with Prefetch().
    // Tests use this to control exactly what is buffered.
    bool start_worker = true;
};

struct StreamRead {
    std::size_t bytes = 0;  // bytes per channel copied out
    bool end = false;       // the last byte of the stream has been consumed
};

class DsdStream {
public:
    DsdStream() = default;
    ~DsdStream();
    DsdStream(const DsdStream&) = delete;
    DsdStream& operator=(const DsdStream&) = delete;

    // Takes an open reader and starts delivering from start_ms.
    bool Start(std::unique_ptr<DsfReader> reader, std::uint32_t start_ms, const DsdStreamOptions& options,
               std::string* error);
    void Stop() noexcept;
    bool running() const noexcept { return slots_ != nullptr; }

    const DsfInfo& info() const noexcept { return info_; }

    // --- Control thread ------------------------------------------------------

    // Repositions the stream. The consumer discards everything buffered before this call.
    void Seek(std::uint32_t time_ms);
    std::uint64_t epoch() const noexcept { return epoch_.load(std::memory_order_acquire); }

    // Fills up to max_chunks ring slots on the calling thread. Only valid with
    // start_worker == false. Returns the number of chunks produced.
    std::size_t Prefetch(std::size_t max_chunks);

    // Blocks until at least half the ring is full (or the whole remaining
    // stream is), so playback does not start into an underrun.
    bool WaitPrimed(unsigned timeout_ms) const;

    // Takes and clears the first read error the worker met; empty when none.
    std::string TakeError();

    // Playback position (consumed so far) in bytes per channel and in ms.
    std::uint64_t position_bytes() const noexcept { return position_bytes_.load(std::memory_order_relaxed); }
    std::uint32_t position_ms() const noexcept;

    // --- Real-time consumer (one thread only) ---------------------------------

    // Copies up to bytes_per_channel bytes of every channel into dst[channel].
    // Returns what was available without waiting; fewer bytes than asked means
    // the ring ran dry or the stream ended.
    StreamRead Read(std::uint8_t* const* dst, std::size_t bytes_per_channel) noexcept;

    // True when the next Read would return data of the current epoch.
    bool HasData() noexcept;

private:
    struct Slot {
        std::atomic<std::uint32_t> state{0};  // 0 empty (producer owns), 1 full (consumer owns)
        std::uint64_t epoch = 0;
        std::uint64_t start_byte = 0;
        std::size_t length = 0;
        bool last = false;
        std::unique_ptr<std::uint8_t[]> data;  // channels * chunk_bytes, planar
    };

    bool ProduceOne();
    void WorkerLoop();
    void SkipStale() noexcept;
    void RecordError(const std::string& text);

    DsfInfo info_;
    std::unique_ptr<DsfReader> reader_;
    DsdStreamOptions options_;
    std::unique_ptr<Slot[]> slots_;

    std::atomic<std::uint64_t> epoch_{0};
    std::atomic<std::uint32_t> seek_target_ms_{0};

    // Producer state.
    std::size_t write_index_ = 0;
    std::uint64_t worker_epoch_ = 0;
    std::uint64_t next_byte_ = 0;
    bool producer_done_ = false;  // the last chunk of this epoch has been produced
    std::atomic<bool> producer_done_flag_{false};

    // Consumer state.
    std::size_t read_index_ = 0;
    std::size_t consumed_ = 0;
    std::uint64_t seen_epoch_ = 0;
    bool end_reached_ = false;
    std::atomic<std::uint64_t> position_bytes_{0};

    std::atomic<bool> stop_{false};
    std::thread worker_;

    std::mutex error_mutex_;
    std::string error_;
};

}  // namespace mmb::host
