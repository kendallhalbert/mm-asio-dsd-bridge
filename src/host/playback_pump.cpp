#include "host/playback_pump.hpp"

#include <algorithm>

namespace mmb::host {

PlaybackPump::PlaybackPump(DsdStream& stream, const PumpConfig& config)
    : stream_(stream), config_(config) {
    config_.channels = std::clamp<unsigned>(config_.channels, 1u, static_cast<unsigned>(kMaxDsfChannels));
    config_.max_units_per_buffer = std::max<std::size_t>(config_.max_units_per_buffer, 1);
    if (IsDoP(config_.kind)) {
        config_.lead_silence_units = std::max(config_.lead_silence_units, kMinDoPMarkerFrames);
    }
    out_bytes_per_unit_ = OutputBytesPerUnit(config_.kind);
    src_bytes_per_unit_ = SourceBytesPerUnit(config_.kind);

    const std::size_t per_channel = config_.max_units_per_buffer * src_bytes_per_unit_;
    scratch_ = std::make_unique<std::uint8_t[]>(per_channel * config_.channels);
    for (unsigned channel = 0; channel < config_.channels; ++channel) {
        scratch_ptrs_[channel] = scratch_.get() + static_cast<std::size_t>(channel) * per_channel;
    }
}

void PlaybackPump::Play() noexcept {
    desired_.store(static_cast<std::uint32_t>(Desired::Run), std::memory_order_release);
}

void PlaybackPump::Pause() noexcept {
    desired_.store(static_cast<std::uint32_t>(Desired::Pause), std::memory_order_release);
}

void PlaybackPump::Stop() noexcept {
    desired_.store(static_cast<std::uint32_t>(Desired::Stop), std::memory_order_release);
}

void PlaybackPump::NotifySeek() noexcept {
    seek_gen_.fetch_add(1, std::memory_order_acq_rel);
}

PumpCounters PlaybackPump::counters() const noexcept {
    PumpCounters counters;
    counters.audio_units = audio_units_.load(std::memory_order_relaxed);
    counters.silence_units = silence_units_.load(std::memory_order_relaxed);
    counters.underruns = underruns_.load(std::memory_order_relaxed);
    counters.fills = fills_.load(std::memory_order_relaxed);
    return counters;
}

void PlaybackPump::SetState(PumpState state) noexcept {
    state_ = state;
    state_pub_.store(static_cast<std::uint32_t>(state), std::memory_order_release);
}

void PlaybackPump::ApplyControl() noexcept {
    const Desired desired = static_cast<Desired>(desired_.load(std::memory_order_acquire));
    const std::uint32_t generation = seek_gen_.load(std::memory_order_acquire);
    if (generation != seen_seek_gen_) {
        seen_seek_gen_ = generation;
        seek_pending_ = true;
    }

    switch (state_) {
    case PumpState::Idle:
        if (desired == Desired::Run) {
            if (seek_pending_) {
                SetState(PumpState::Seeking);
            } else {
                remaining_ = config_.lead_silence_units;
                SetState(PumpState::LeadIn);
            }
        } else if (desired == Desired::Stop) {
            SetState(PumpState::Stopped);
        }
        break;
    case PumpState::Paused:
        if (desired == Desired::Run) {
            if (seek_pending_) {
                SetState(PumpState::Seeking);
            } else {
                remaining_ = config_.lead_silence_units;
                SetState(PumpState::LeadIn);
            }
        } else if (desired == Desired::Stop) {
            SetState(PumpState::Stopped);
        }
        break;
    case PumpState::LeadIn:
    case PumpState::Playing:
    case PumpState::Seeking:
        if (desired == Desired::Pause) {
            lead_out_target_ = PumpState::Paused;
            remaining_ = config_.lead_silence_units;
            SetState(PumpState::LeadOut);
        } else if (desired == Desired::Stop) {
            lead_out_target_ = PumpState::Stopped;
            remaining_ = config_.lead_silence_units;
            SetState(PumpState::LeadOut);
        } else if (seek_pending_ && state_ != PumpState::Seeking) {
            SetState(PumpState::Seeking);
        }
        break;
    case PumpState::LeadOut:
        if (desired == Desired::Stop) {
            lead_out_target_ = PumpState::Stopped;
        }
        break;
    case PumpState::Draining:
        if (desired == Desired::Stop) {
            SetState(PumpState::Stopped);
        }
        break;
    case PumpState::Stopped:
    case PumpState::Finished:
        break;
    }
}

std::size_t PlaybackPump::EmitSilence(std::uint8_t* const* out, std::size_t units) noexcept {
    for (unsigned channel = 0; channel < config_.channels; ++channel) {
        FillSilence(config_.kind, out[channel], units, phase_);
    }
    phase_ += static_cast<std::uint32_t>(units);
    silence_units_.fetch_add(units, std::memory_order_relaxed);
    return units;
}

// Emits up to `units` units of audio. A short read (the ring ran dry or the
// stream ended) is topped up with silence, so the caller always gets `units`.
std::size_t PlaybackPump::EmitAudio(std::uint8_t* const* out, std::size_t units) noexcept {
    const std::size_t want_bytes = units * src_bytes_per_unit_;
    const StreamRead read = stream_.Read(scratch_ptrs_, want_bytes);
    const std::size_t got_units = read.bytes / src_bytes_per_unit_;

    if (got_units > 0) {
        for (unsigned channel = 0; channel < config_.channels; ++channel) {
            PackUnits(config_.kind, config_.source_bits_per_sample, scratch_ptrs_[channel], got_units, out[channel], phase_);
        }
        audio_units_.fetch_add(got_units, std::memory_order_relaxed);
    }

    std::size_t silent = units - got_units;
    if (silent > 0) {
        std::uint8_t* tail[kMaxDsfChannels] = {};
        for (unsigned channel = 0; channel < config_.channels; ++channel) {
            tail[channel] = out[channel] + got_units * out_bytes_per_unit_;
        }
        const std::uint32_t tail_phase = phase_ + static_cast<std::uint32_t>(got_units);
        for (unsigned channel = 0; channel < config_.channels; ++channel) {
            FillSilence(config_.kind, tail[channel], silent, tail_phase);
        }
        silence_units_.fetch_add(silent, std::memory_order_relaxed);
    }
    phase_ += static_cast<std::uint32_t>(units);

    if (read.end) {
        remaining_ = config_.drain_units;
        SetState(PumpState::Draining);
    } else if (got_units < units) {
        underruns_.fetch_add(1, std::memory_order_relaxed);
    }
    return units;
}

void PlaybackPump::Fill(void* const* buffers, std::size_t units) noexcept {
    fills_.fetch_add(1, std::memory_order_relaxed);
    ApplyControl();

    std::uint8_t* out[kMaxDsfChannels] = {};
    for (unsigned channel = 0; channel < config_.channels; ++channel) {
        out[channel] = static_cast<std::uint8_t*>(buffers[channel]);
    }

    std::size_t done = 0;
    // Every pass produces at least one unit or changes state, and a state change
    // either ends in a terminal state or consumes a bounded silence segment.
    while (done < units) {
        const std::size_t left = units - done;
        std::uint8_t* cursor[kMaxDsfChannels] = {};
        for (unsigned channel = 0; channel < config_.channels; ++channel) {
            cursor[channel] = out[channel] + done * out_bytes_per_unit_;
        }

        switch (state_) {
        case PumpState::Idle:
        case PumpState::Paused:
        case PumpState::Stopped:
        case PumpState::Finished:
            done += EmitSilence(cursor, left);
            break;

        case PumpState::Seeking:
            if (stream_.HasData()) {
                seek_pending_ = false;
                remaining_ = config_.lead_silence_units;
                SetState(PumpState::LeadIn);
                break;
            }
            done += EmitSilence(cursor, left);
            break;

        case PumpState::LeadIn: {
            const std::size_t take = std::min(left, remaining_);
            if (take > 0) {
                done += EmitSilence(cursor, take);
                remaining_ -= take;
            }
            if (remaining_ == 0) {
                SetState(PumpState::Playing);
            }
            break;
        }

        case PumpState::LeadOut: {
            const std::size_t take = std::min(left, remaining_);
            if (take > 0) {
                done += EmitSilence(cursor, take);
                remaining_ -= take;
            }
            if (remaining_ == 0) {
                SetState(lead_out_target_);
            }
            break;
        }

        case PumpState::Draining: {
            const std::size_t take = std::min(left, remaining_);
            if (take > 0) {
                done += EmitSilence(cursor, take);
                remaining_ -= take;
            }
            if (remaining_ == 0) {
                SetState(PumpState::Finished);
            }
            break;
        }

        case PumpState::Playing: {
            const std::size_t take = std::min(left, config_.max_units_per_buffer);
            done += EmitAudio(cursor, take);
            break;
        }
        }
    }
}

}  // namespace mmb::host
