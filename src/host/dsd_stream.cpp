#include "host/dsd_stream.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

namespace mmb::host {

DsdStream::~DsdStream() {
    Stop();
}

bool DsdStream::Start(std::unique_ptr<DsfReader> reader, std::uint32_t start_ms, const DsdStreamOptions& options,
                      std::string* error) {
    Stop();
    if (!reader || !reader->IsOpen()) {
        if (error != nullptr) {
            *error = "the DSF reader is not open";
        }
        return false;
    }
    if (options.chunk_bytes == 0 || options.chunk_bytes % 2 != 0 || options.chunk_count < 2) {
        if (error != nullptr) {
            *error = "invalid stream options";
        }
        return false;
    }

    reader_ = std::move(reader);
    info_ = reader_->info();
    options_ = options;

    slots_ = std::make_unique<Slot[]>(options_.chunk_count);
    for (std::size_t index = 0; index < options_.chunk_count; ++index) {
        slots_[index].data = std::make_unique<std::uint8_t[]>(static_cast<std::size_t>(info_.channels) * options_.chunk_bytes);
    }

    write_index_ = 0;
    worker_epoch_ = 0;
    next_byte_ = 0;
    producer_done_ = false;
    producer_done_flag_.store(false, std::memory_order_relaxed);
    read_index_ = 0;
    consumed_ = 0;
    end_reached_ = false;
    seek_target_ms_.store(start_ms, std::memory_order_relaxed);
    epoch_.store(1, std::memory_order_release);
    seen_epoch_ = 1;
    position_bytes_.store(reader_->ByteOffsetForMs(start_ms), std::memory_order_relaxed);
    stop_.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(error_mutex_);
        error_.clear();
    }

    if (options_.start_worker) {
        worker_ = std::thread([this] { WorkerLoop(); });
    }
    return true;
}

void DsdStream::Stop() noexcept {
    stop_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
    slots_.reset();
    reader_.reset();
}

void DsdStream::Seek(std::uint32_t time_ms) {
    if (!running()) {
        return;
    }
    // The target is published before the epoch, so a worker that sees the new
    // epoch also sees (at least) this target.
    seek_target_ms_.store(time_ms, std::memory_order_relaxed);
    position_bytes_.store(reader_->ByteOffsetForMs(time_ms), std::memory_order_relaxed);
    epoch_.fetch_add(1, std::memory_order_release);
}

std::uint32_t DsdStream::position_ms() const noexcept {
    if (info_.sample_frequency == 0) {
        return 0;
    }
    const std::uint64_t ms = position_bytes() * 8ull * 1000ull / info_.sample_frequency;
    return ms > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(ms);
}

std::string DsdStream::TakeError() {
    std::lock_guard<std::mutex> lock(error_mutex_);
    std::string text = std::move(error_);
    error_.clear();
    return text;
}

void DsdStream::RecordError(const std::string& text) {
    std::lock_guard<std::mutex> lock(error_mutex_);
    if (error_.empty()) {
        error_ = text;
    }
}

bool DsdStream::ProduceOne() {
    if (!running()) {
        return false;
    }

    const std::uint64_t epoch = epoch_.load(std::memory_order_acquire);
    if (epoch != worker_epoch_) {
        worker_epoch_ = epoch;
        next_byte_ = reader_->ByteOffsetForMs(seek_target_ms_.load(std::memory_order_relaxed));
        producer_done_ = false;
        producer_done_flag_.store(false, std::memory_order_release);
    }
    if (producer_done_) {
        return false;
    }

    Slot& slot = slots_[write_index_];
    if (slot.state.load(std::memory_order_acquire) != 0) {
        return false;  // ring full
    }

    const std::uint64_t stream_bytes = info_.StreamBytesPerChannel();
    const std::uint64_t remaining = next_byte_ < stream_bytes ? stream_bytes - next_byte_ : 0;
    const std::size_t length = static_cast<std::size_t>(std::min<std::uint64_t>(options_.chunk_bytes, remaining));

    std::uint8_t* channels[kMaxDsfChannels] = {};
    for (std::uint32_t channel = 0; channel < info_.channels; ++channel) {
        channels[channel] = slot.data.get() + static_cast<std::size_t>(channel) * options_.chunk_bytes;
    }
    if (length > 0) {
        std::string error;
        if (!reader_->ReadRange(next_byte_, length, channels, &error)) {
            RecordError(error);
            // Deliver silence for this stretch so playback ends instead of stalling.
            for (std::uint32_t channel = 0; channel < info_.channels; ++channel) {
                std::memset(channels[channel], kDsfPadByte, length);
            }
        }
    }

    slot.epoch = epoch;
    slot.start_byte = next_byte_;
    slot.length = length;
    slot.last = next_byte_ + length >= stream_bytes;
    next_byte_ += length;
    if (slot.last) {
        producer_done_ = true;
        producer_done_flag_.store(true, std::memory_order_release);
    }
    slot.state.store(1, std::memory_order_release);
    write_index_ = (write_index_ + 1) % options_.chunk_count;
    return true;
}

void DsdStream::WorkerLoop() {
    while (!stop_.load(std::memory_order_acquire)) {
        if (!ProduceOne()) {
            ::Sleep(2);
        }
    }
}

std::size_t DsdStream::Prefetch(std::size_t max_chunks) {
    if (options_.start_worker) {
        return 0;
    }
    std::size_t produced = 0;
    while (produced < max_chunks && ProduceOne()) {
        ++produced;
    }
    return produced;
}

bool DsdStream::WaitPrimed(unsigned timeout_ms) const {
    if (!running()) {
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    const std::size_t wanted = std::max<std::size_t>(1, options_.chunk_count / 2);
    for (;;) {
        std::size_t full = 0;
        for (std::size_t index = 0; index < options_.chunk_count; ++index) {
            if (slots_[index].state.load(std::memory_order_acquire) != 0) {
                ++full;
            }
        }
        if (full >= wanted || (producer_done_flag_.load(std::memory_order_acquire) && full > 0)) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        ::Sleep(1);
    }
}

void DsdStream::SkipStale() noexcept {
    const std::uint64_t epoch = epoch_.load(std::memory_order_acquire);
    if (epoch != seen_epoch_) {
        seen_epoch_ = epoch;
        end_reached_ = false;
        consumed_ = 0;
    }
    for (std::size_t guard = 0; guard < options_.chunk_count; ++guard) {
        Slot& slot = slots_[read_index_];
        if (slot.state.load(std::memory_order_acquire) == 0 || slot.epoch == epoch) {
            return;
        }
        slot.state.store(0, std::memory_order_release);
        read_index_ = (read_index_ + 1) % options_.chunk_count;
        consumed_ = 0;
    }
}

bool DsdStream::HasData() noexcept {
    if (!running()) {
        return false;
    }
    SkipStale();
    return slots_[read_index_].state.load(std::memory_order_acquire) != 0;
}

StreamRead DsdStream::Read(std::uint8_t* const* dst, std::size_t bytes_per_channel) noexcept {
    StreamRead result;
    if (!running()) {
        return result;
    }
    SkipStale();
    if (end_reached_) {
        result.end = true;
        return result;
    }

    while (result.bytes < bytes_per_channel) {
        Slot& slot = slots_[read_index_];
        if (slot.state.load(std::memory_order_acquire) == 0) {
            break;  // nothing buffered yet
        }
        if (slot.epoch != seen_epoch_) {
            // A seek landed while we were copying: start over with what is current.
            SkipStale();
            continue;
        }

        const std::size_t take = std::min(bytes_per_channel - result.bytes, slot.length - consumed_);
        if (take > 0) {
            for (std::uint32_t channel = 0; channel < info_.channels; ++channel) {
                std::memcpy(dst[channel] + result.bytes,
                            slot.data.get() + static_cast<std::size_t>(channel) * options_.chunk_bytes + consumed_, take);
            }
            consumed_ += take;
            result.bytes += take;
            position_bytes_.store(slot.start_byte + consumed_, std::memory_order_relaxed);
        }

        if (consumed_ >= slot.length) {
            const bool last = slot.last;
            slot.state.store(0, std::memory_order_release);
            read_index_ = (read_index_ + 1) % options_.chunk_count;
            consumed_ = 0;
            if (last) {
                end_reached_ = true;
                result.end = true;
                break;
            }
        }
    }
    return result;
}

}  // namespace mmb::host
