#pragma once

// Maps the pipe commands of docs/asio_dop_spec.md section 6.1 onto an
// AsioEngine. Not thread-safe: the host calls Handle() from the COM STA
// thread only, the thread that owns the ASIO driver.

#include "common/ipc_protocol.hpp"
#include "host/asio_engine.hpp"

#include <atomic>

namespace mmb::host {

class HostSession {
public:
    HostSession(DriverFactory factory, void* window, Logger* logger, EngineTuning tuning = {});

    PipeResponse Handle(const PipeRequest& request);

    // True once the host should exit: after "stop", or after Shutdown().
    bool exit_requested() const noexcept { return exit_requested_.load(std::memory_order_acquire); }

    // Stops and releases the driver. Used when the pipe closes without a "stop".
    void Shutdown();

    // Logs the real-time counters. Call from the control thread, never from a callback.
    void LogSummary(LogLevel level);

    bool engine_open() const noexcept { return engine_.is_open(); }

private:
    PipeResponse Snapshot(bool ok, std::string error);

    AsioEngine engine_;
    Logger* logger_ = nullptr;
    std::atomic<bool> exit_requested_{false};
};

}  // namespace mmb::host
