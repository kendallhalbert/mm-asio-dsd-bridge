#pragma once

// The plugin's side of the named pipe: it creates the pipe, starts
// asio-bridge-host, and sends the Section 6.1 commands. A background thread
// polls status so GetOutputTime never waits on the pipe.

#include "common/config.hpp"
#include "common/ipc_protocol.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

namespace mmb::plugin {

struct HostLaunch {
    std::filesystem::path executable;
    std::string file;
    std::string clsid;
    DriverProfile profile;
    LogLevel log_level = kDefaultLogLevel;
    std::uint32_t start_ms = 0;
    bool start_paused = false;
};

struct HostView {
    bool valid = false;
    std::uint64_t position_ms = 0;
    std::uint64_t duration_ms = 0;
    bool playing = false;
    bool eof = false;
    std::string mode;
    std::string error;
    std::int64_t qpc = 0;
};

class HostProcess {
public:
    HostProcess() = default;
    ~HostProcess();
    HostProcess(const HostProcess&) = delete;
    HostProcess& operator=(const HostProcess&) = delete;

    bool running() const noexcept { return running_.load(std::memory_order_acquire); }
    // A copy: the path is guarded by the same lock as Start and Stop.
    std::string file() const;

    bool Start(const HostLaunch& launch, std::string* error);
    // Sends stop, waits up to 2 s, then terminates the process. Closes the pipe either way.
    void Stop();

    bool Play(std::string* error);
    bool Pause(bool paused, std::string* error);
    bool Seek(std::uint32_t time_ms, std::string* error);

    HostView View() const;

private:
    bool Transact(const PipeRequest& request, PipeResponse* response, std::string* error);
    void StatusLoop();
    void Publish(const PipeResponse& response);
    void ClosePipe() noexcept;

    // Start, Stop, Play, Pause and Seek take this. It is recursive because
    // Start calls Stop to clear a previous host before creating the pipe.
    mutable std::recursive_mutex life_mu_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_status_{false};
    bool connected_ = false;
    std::string file_;

    void* process_ = nullptr;
    void* pipe_ = nullptr;
    std::thread status_;
    std::mutex pipe_mu_;

    mutable std::mutex view_mu_;
    HostView view_;
};

}  // namespace mmb::plugin
