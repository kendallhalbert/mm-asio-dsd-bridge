#include "host/host_session.hpp"

#include "common/text.hpp"

#include <utility>

namespace mmb::host {

HostSession::HostSession(DriverFactory factory, void* window, Logger* logger, EngineTuning tuning)
    : engine_(std::move(factory), window, logger, tuning), logger_(logger) {}

PipeResponse HostSession::Snapshot(bool ok, std::string error) {
    const EngineSnapshot snapshot = engine_.Snapshot();
    PipeResponse response;
    response.ok = ok;
    response.mode = snapshot.mode;
    response.position_ms = snapshot.position_ms;
    response.duration_ms = snapshot.duration_ms;
    response.playing = snapshot.playing;
    response.eof = snapshot.eof;
    // A command failure wins; otherwise report a runtime problem (a read
    // error, a driver reset request) so the plugin can react.
    response.error = error.empty() ? snapshot.error : std::move(error);
    return response;
}

PipeResponse HostSession::Handle(const PipeRequest& request) {
    std::string error;
    switch (request.cmd) {
    case PipeCommand::Open: {
        if (logger_ != nullptr) {
            logger_->SetLevel(request.log_level);
        }
        EngineOpenParams params;
        params.path = std::filesystem::path(WideFromUtf8(request.path));
        params.clsid = request.clsid;
        params.profile = request.profile;
        const bool opened = engine_.Open(params, &error);
        if (!opened && logger_ != nullptr) {
            logger_->Log(LogLevel::Error, "session", "open failed: " + error);
        }
        return Snapshot(opened, opened ? std::string() : error);
    }
    case PipeCommand::Play: {
        const bool played = engine_.Play(&error);
        return Snapshot(played, error);
    }
    case PipeCommand::Pause: {
        if (!engine_.is_open()) {
            return Snapshot(false, "no track is open");
        }
        if (request.paused) {
            engine_.Pause();
            return Snapshot(true, {});
        }
        const bool resumed = engine_.Play(&error);
        return Snapshot(resumed, error);
    }
    case PipeCommand::Seek: {
        const bool sought = engine_.Seek(request.time_ms);
        return Snapshot(sought, sought ? std::string() : "no track is open");
    }
    case PipeCommand::Stop: {
        engine_.Stop();
        PipeResponse response = Snapshot(true, {});
        response.playing = false;
        LogSummary(LogLevel::Info);
        engine_.Close();
        exit_requested_.store(true, std::memory_order_release);
        return response;
    }
    case PipeCommand::Status:
        return Snapshot(true, {});
    }
    return Snapshot(false, "unknown command");
}

void HostSession::Shutdown() {
    if (engine_.is_open()) {
        engine_.Stop();
        LogSummary(LogLevel::Info);
        engine_.Close();
    }
    exit_requested_.store(true, std::memory_order_release);
}

void HostSession::LogSummary(LogLevel level) {
    if (logger_ == nullptr || !logger_->ShouldLog(level) || !engine_.is_open()) {
        return;
    }
    logger_->Log(level, "summary", engine_.SummaryLine());
}

}  // namespace mmb::host
