#pragma once

// How many of f_dsd.dll's discarded PCM bytes to accept so the decoder stays
// a short way ahead of the DAC and no further. Pure, so the pacing rule is
// testable without a driver.

#include <algorithm>
#include <cstdint>

namespace mmb::plugin {

inline constexpr int kDefaultLeadMs = 500;
inline constexpr int kMinLeadMs = 200;
inline constexpr int kMaxLeadMs = 2000;
inline constexpr int kMaxWriteBytes = 65536;

// bufferlenms from Open(). A negative value means MediaMonkey did not say.
inline int LeadMs(int bufferlenms) noexcept {
    if (bufferlenms <= 0) {
        return kDefaultLeadMs;
    }
    return std::clamp(bufferlenms, kMinLeadMs, kMaxLeadMs);
}

// Bytes that may be accepted right now. `written_ms` is how far into the file
// the decoder has been allowed to run; `heard_ms` is where the DAC is.
// While paused, `heard_ms` stands still, so acceptance stops once the lead is full.
inline int PaceCanWrite(std::int64_t written_ms, std::int64_t heard_ms, int lead_ms, int bytes_per_second) noexcept {
    if (bytes_per_second <= 0 || lead_ms <= 0) {
        return 0;
    }
    const std::int64_t room_ms = heard_ms + lead_ms - written_ms;
    if (room_ms <= 0) {
        return 0;
    }
    const std::int64_t bytes = room_ms * bytes_per_second / 1000;
    if (bytes <= 0) {
        return 0;
    }
    return static_cast<int>(std::min<std::int64_t>(bytes, kMaxWriteBytes));
}

}  // namespace mmb::plugin
