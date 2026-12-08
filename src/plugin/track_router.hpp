#pragma once

// Decides whether an Open() is a .dsf track or ordinary PCM.
// Pure: no Win32, no clock of its own. The caller passes the time in
// milliseconds and does the waiting (docs/asio_dop_spec.md section 5.1).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mmb::plugin {

inline constexpr int kHandoffWaitMs = 250;
inline constexpr int kLateCorrectionMs = 2000;

enum class RouteMode { Pcm, Dsd };

enum class RouteSource { None, Notified, Predicted, Corrected };

// What a notification means for the session that is already open.
enum class TrackNotice {
    Queued,       // remembered for a later Open(), or a same-mode path fix
    Confirmed,    // the open session's path, restated
    SwitchToDsd,  // the open session must move to the ASIO host
    SwitchToPcm,  // the open session must move to WASAPI
};

struct OpenDecision {
    RouteMode mode = RouteMode::Pcm;
    RouteSource source = RouteSource::None;
    std::string path;
    int waited_ms = 0;
    // now - arrival of the notification this decision used, or 0 when there was none.
    std::int64_t signal_age_ms = 0;
};

constexpr std::string_view ToString(RouteSource source) noexcept {
    switch (source) {
    case RouteSource::Notified:
        return "notified";
    case RouteSource::Predicted:
        return "predicted";
    case RouteSource::Corrected:
        return "corrected";
    case RouteSource::None:
        return "none";
    }
    return "none";
}

constexpr std::string_view ToString(RouteMode mode) noexcept {
    return mode == RouteMode::Dsd ? "dsd" : "pcm";
}

// True when the path ends in ".dsf" in either case. "song.dsf.bak" does not match.
constexpr bool IsDsfPath(std::string_view path) noexcept {
    constexpr std::string_view kSuffix = ".dsf";
    if (path.size() < kSuffix.size()) {
        return false;
    }
    const std::string_view tail = path.substr(path.size() - kSuffix.size());
    for (std::size_t index = 0; index < kSuffix.size(); ++index) {
        const char left = tail[index] >= 'A' && tail[index] <= 'Z' ? static_cast<char>(tail[index] - 'A' + 'a') : tail[index];
        const char right = kSuffix[index];
        if (left != right) {
            return false;
        }
    }
    return true;
}

class TrackRouter {
public:
    // Records a POST /v1/track. An empty next_path means "no next track".
    // Any call marks the addon connected.
    TrackNotice Notify(std::string path, std::optional<std::string> next_path, std::int64_t now_ms);

    // Marks the addon connected without a track notification (any authenticated request).
    void NoteAddon() noexcept { addon_connected_ = true; }

    // The route for this Open(), or nullopt when the caller should wait up to
    // kHandoffWaitMs for a notification and then call FinishOpen().
    std::optional<OpenDecision> PollOpen(std::int64_t now_ms);

    // The route after that wait. `now_ms` is when the wait ended.
    OpenDecision FinishOpen(std::int64_t now_ms);

    // Closes the session. `drained` is true when IsPlaying() returned 0 first.
    void CloseSession(bool drained) noexcept;

    bool addon_connected() const noexcept { return addon_connected_; }
    bool has_unconsumed() const noexcept { return latest_ && !latest_->consumed; }
    bool has_session() const noexcept { return session_.has_value(); }
    RouteSource route_source() const noexcept { return session_ ? session_->source : RouteSource::None; }
    RouteMode route_mode() const noexcept { return session_ ? session_->mode : RouteMode::Pcm; }
    const std::string& session_path() const noexcept {
        static const std::string kEmpty;
        return session_ ? session_->path : kEmpty;
    }

private:
    struct Note {
        std::string path;
        std::optional<std::string> next_path;
        std::int64_t arrived_ms = 0;
        bool consumed = false;
    };

    struct Session {
        std::string path;
        RouteMode mode = RouteMode::Pcm;
        RouteSource source = RouteSource::None;
        std::int64_t opened_ms = 0;
    };

    OpenDecision Decide(std::int64_t now_ms, int waited_ms);

    std::optional<Note> latest_;
    std::optional<Session> session_;
    bool previous_drained_ = false;
    bool addon_connected_ = false;
    bool waiting_ = false;
    std::int64_t wait_started_ms_ = 0;
};

}  // namespace mmb::plugin
