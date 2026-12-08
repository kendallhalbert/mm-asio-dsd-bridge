#include "plugin/track_router.hpp"

#include "common/text.hpp"

namespace mmb::plugin {
namespace {

std::optional<std::string> Present(std::optional<std::string> next_path) {
    if (next_path && next_path->empty()) {
        return std::nullopt;
    }
    return next_path;
}

}  // namespace

TrackNotice TrackRouter::Notify(std::string path, std::optional<std::string> next_path, std::int64_t now_ms) {
    addon_connected_ = true;
    next_path = Present(std::move(next_path));

    if (!session_) {
        latest_ = Note{std::move(path), std::move(next_path), now_ms, false};
        return TrackNotice::Queued;
    }

    if (mmb::EqualsIgnoreCaseAscii(path, session_->path)) {
        // A restatement of the open track. Keep a next path we already have
        // when this notification does not carry one.
        if (!next_path && latest_) {
            next_path = latest_->next_path;
        }
        latest_ = Note{std::move(path), std::move(next_path), now_ms, true};
        session_->source = RouteSource::Notified;
        return TrackNotice::Confirmed;
    }

    const bool within_window = now_ms >= session_->opened_ms && now_ms - session_->opened_ms <= kLateCorrectionMs;
    if (within_window) {
        const RouteMode mode = IsDsfPath(path) ? RouteMode::Dsd : RouteMode::Pcm;
        const bool mode_change = mode != session_->mode;
        const bool different_dsf = mode == RouteMode::Dsd && session_->mode == RouteMode::Dsd;
        latest_ = Note{path, std::move(next_path), now_ms, true};
        session_->path = std::move(path);
        session_->mode = mode;
        if (mode_change || different_dsf) {
            session_->source = RouteSource::Corrected;
            return mode == RouteMode::Dsd ? TrackNotice::SwitchToDsd : TrackNotice::SwitchToPcm;
        }
        session_->source = RouteSource::Notified;
        return TrackNotice::Queued;
    }

    // It belongs to the next track. Leave it for the next Open().
    latest_ = Note{std::move(path), std::move(next_path), now_ms, false};
    return TrackNotice::Queued;
}

std::optional<OpenDecision> TrackRouter::PollOpen(std::int64_t now_ms) {
    if (latest_ && !latest_->consumed) {
        return Decide(now_ms, 0);
    }
    if (addon_connected_) {
        waiting_ = true;
        wait_started_ms_ = now_ms;
        return std::nullopt;
    }
    return Decide(now_ms, 0);
}

OpenDecision TrackRouter::FinishOpen(std::int64_t now_ms) {
    int waited = 0;
    if (waiting_) {
        const std::int64_t elapsed = now_ms - wait_started_ms_;
        waited = elapsed <= 0 ? 0 : static_cast<int>(elapsed > 60000 ? 60000 : elapsed);
    }
    waiting_ = false;
    return Decide(now_ms, waited);
}

void TrackRouter::CloseSession(bool drained) noexcept {
    if (session_) {
        previous_drained_ = drained;
    }
    session_.reset();
    waiting_ = false;
}

OpenDecision TrackRouter::Decide(std::int64_t now_ms, int waited_ms) {
    OpenDecision decision;
    decision.waited_ms = waited_ms;

    std::string path;
    if (latest_ && !latest_->consumed) {
        path = latest_->path;
        decision.source = RouteSource::Notified;
        decision.signal_age_ms = now_ms - latest_->arrived_ms;
        latest_->consumed = true;
    } else if (latest_) {
        decision.source = RouteSource::Predicted;
        const bool use_next = previous_drained_ && latest_->next_path.has_value();
        path = use_next ? *latest_->next_path : latest_->path;
        decision.signal_age_ms = now_ms - latest_->arrived_ms;
        latest_->consumed = true;
    } else {
        decision.source = RouteSource::None;
        decision.mode = RouteMode::Pcm;
        session_ = Session{"", RouteMode::Pcm, RouteSource::None, now_ms};
        return decision;
    }

    decision.path = path;
    decision.mode = IsDsfPath(path) ? RouteMode::Dsd : RouteMode::Pcm;
    session_ = Session{std::move(path), decision.mode, decision.source, now_ms};
    return decision;
}

}  // namespace mmb::plugin
