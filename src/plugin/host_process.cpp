#include "plugin/host_process.hpp"

#include "common/log_level.hpp"
#include "common/text.hpp"

#include <windows.h>

#include <aclapi.h>

#include <chrono>
#include <vector>

namespace mmb::plugin {
namespace {

std::string Win32(const char* action, DWORD code) {
    return std::string(action) + " failed (Win32 error " + std::to_string(code) + ")";
}

// A security descriptor whose DACL grants the current user access and nobody else.
class UserSecurity {
public:
    UserSecurity() {
        HANDLE token = nullptr;
        if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE) {
            return;
        }
        DWORD bytes = 0;
        ::GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
        user_.resize(bytes);
        const BOOL read = ::GetTokenInformation(token, TokenUser, user_.data(), bytes, &bytes);
        ::CloseHandle(token);
        if (read == FALSE || user_.empty()) {
            return;
        }
        auto* token_user = reinterpret_cast<TOKEN_USER*>(user_.data());
        const DWORD sid_length = ::GetLengthSid(token_user->User.Sid);
        acl_.resize(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + sid_length);
        auto* acl = reinterpret_cast<ACL*>(acl_.data());
        if (::InitializeAcl(acl, static_cast<DWORD>(acl_.size()), ACL_REVISION) == FALSE) {
            return;
        }
        if (::AddAccessAllowedAce(acl, ACL_REVISION, FILE_GENERIC_READ | FILE_GENERIC_WRITE | SYNCHRONIZE,
                                  token_user->User.Sid) == FALSE) {
            return;
        }
        if (::InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) == FALSE) {
            return;
        }
        if (::SetSecurityDescriptorDacl(&descriptor_, TRUE, acl, FALSE) == FALSE) {
            return;
        }
        attributes_.nLength = sizeof(attributes_);
        attributes_.lpSecurityDescriptor = &descriptor_;
        attributes_.bInheritHandle = FALSE;
        ok_ = true;
    }

    SECURITY_ATTRIBUTES* get() noexcept { return ok_ ? &attributes_ : nullptr; }

private:
    bool ok_ = false;
    SECURITY_ATTRIBUTES attributes_{};
    SECURITY_DESCRIPTOR descriptor_{};
    std::vector<std::uint8_t> user_;
    std::vector<std::uint8_t> acl_;
};

std::int64_t QpcNow() {
    LARGE_INTEGER now{};
    ::QueryPerformanceCounter(&now);
    return now.QuadPart;
}

}  // namespace

HostProcess::~HostProcess() {
    Stop();
}

std::string HostProcess::file() const {
    std::lock_guard<std::recursive_mutex> life(life_mu_);
    return file_;
}

bool HostProcess::Transact(const PipeRequest& request, PipeResponse* response, std::string* error) {
    std::lock_guard<std::mutex> lock(pipe_mu_);
    if (pipe_ == nullptr) {
        if (error != nullptr) {
            *error = "the host is not running";
        }
        return false;
    }
    if (!WritePipeMessage(pipe_, SerializeRequest(request), error)) {
        return false;
    }
    std::string payload;
    if (!ReadPipeMessage(pipe_, payload, error)) {
        return false;
    }
    const std::optional<PipeResponse> parsed = ParseResponse(payload, error);
    if (!parsed) {
        return false;
    }
    if (response != nullptr) {
        *response = *parsed;
    }
    return true;
}

void HostProcess::Publish(const PipeResponse& response) {
    std::lock_guard<std::mutex> lock(view_mu_);
    view_.valid = true;
    view_.position_ms = response.position_ms;
    view_.duration_ms = response.duration_ms;
    view_.playing = response.playing;
    view_.eof = response.eof;
    view_.mode = response.mode;
    view_.error = response.error;
    view_.qpc = QpcNow();
}

HostView HostProcess::View() const {
    std::lock_guard<std::mutex> lock(view_mu_);
    return view_;
}

void HostProcess::StatusLoop() {
    while (!stop_status_.load(std::memory_order_acquire)) {
        PipeRequest request;
        request.cmd = PipeCommand::Status;
        PipeResponse response;
        std::string error;
        if (Transact(request, &response, &error) && response.ok) {
            Publish(response);
        }
        for (int step = 0; step < 10 && !stop_status_.load(std::memory_order_acquire); ++step) {
            ::Sleep(10);
        }
    }
}

void HostProcess::ClosePipe() noexcept {
    if (pipe_ != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(pipe_));
        pipe_ = nullptr;
    }
}

bool HostProcess::Start(const HostLaunch& launch, std::string* error) {
    std::lock_guard<std::recursive_mutex> life(life_mu_);
    Stop();
    if (launch.executable.empty() || !std::filesystem::exists(launch.executable)) {
        if (error != nullptr) {
            *error = "the ASIO host executable was not found";
        }
        return false;
    }

    UserSecurity security;
    const std::wstring pipe_name = PipeNameForProcess(::GetCurrentProcessId());
    HANDLE pipe = ::CreateNamedPipeW(pipe_name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
                                     65536, 65536, 0, security.get());
    if (pipe == INVALID_HANDLE_VALUE) {
        if (error != nullptr) {
            *error = Win32("creating the control pipe", ::GetLastError());
        }
        return false;
    }
    pipe_ = pipe;

    std::wstring command = L"\"" + launch.executable.wstring() + L"\" --pipe " + pipe_name + L" --log-level ";
    command.append(mmb::WideFromUtf8(mmb::ToString(launch.log_level)));
    std::vector<wchar_t> command_buffer(command.begin(), command.end());
    command_buffer.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    const BOOL created = ::CreateProcessW(launch.executable.c_str(), command_buffer.data(), nullptr, nullptr, FALSE,
                                          CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info);
    if (created == FALSE) {
        if (error != nullptr) {
            *error = Win32("starting the ASIO host", ::GetLastError());
        }
        ClosePipe();
        return false;
    }
    ::CloseHandle(info.hThread);
    process_ = info.hProcess;

    // ConnectNamedPipe blocks until the host connects. The host retries for 5 s;
    // give up on the same budget so a host that exits immediately cannot stall Open().
    std::atomic<bool> connected{false};
    std::atomic<bool> failed{false};
    std::thread connector([&] {
        const BOOL ok = ::ConnectNamedPipe(pipe, nullptr);
        if (ok != FALSE || ::GetLastError() == ERROR_PIPE_CONNECTED) {
            connected.store(true);
        } else {
            failed.store(true);
        }
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!connected.load() && !failed.load() && std::chrono::steady_clock::now() < deadline) {
        if (::WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0) {
            break;  // the host exited before connecting
        }
        ::Sleep(10);
    }
    if (!connected.load()) {
        ::CancelSynchronousIo(connector.native_handle());
        connector.join();
        if (error != nullptr) {
            *error = "the ASIO host did not connect";
        }
        Stop();
        return false;
    }
    connector.join();
    connected_ = true;

    PipeRequest open;
    open.cmd = PipeCommand::Open;
    open.path = launch.file;
    open.clsid = launch.clsid;
    open.profile = launch.profile;
    open.log_level = launch.log_level;
    PipeResponse response;
    if (!Transact(open, &response, error) || !response.ok) {
        if (error != nullptr && error->empty()) {
            *error = response.error.empty() ? "the host rejected the file" : response.error;
        }
        Stop();
        return false;
    }
    Publish(response);

    if (launch.start_ms > 0) {
        PipeRequest seek;
        seek.cmd = PipeCommand::Seek;
        seek.time_ms = launch.start_ms;
        if (!Transact(seek, &response, error) || !response.ok) {
            Stop();
            return false;
        }
    }

    PipeRequest transport;
    transport.cmd = launch.start_paused ? PipeCommand::Pause : PipeCommand::Play;
    transport.paused = launch.start_paused;
    if (!Transact(transport, &response, error) || !response.ok) {
        if (error != nullptr && error->empty()) {
            *error = response.error.empty() ? "the host did not start" : response.error;
        }
        Stop();
        return false;
    }
    Publish(response);

    file_ = launch.file;
    stop_status_.store(false);
    running_.store(true);
    status_ = std::thread([this] { StatusLoop(); });
    return true;
}

void HostProcess::Stop() {
    std::lock_guard<std::recursive_mutex> life(life_mu_);
    stop_status_.store(true, std::memory_order_release);
    if (status_.joinable()) {
        ::CancelSynchronousIo(status_.native_handle());
        status_.join();
    }

    if (connected_ && pipe_ != nullptr) {
        PipeRequest stop;
        stop.cmd = PipeCommand::Stop;
        PipeResponse response;
        std::string ignored;
        Transact(stop, &response, &ignored);
    }
    connected_ = false;

    if (process_ != nullptr) {
        const DWORD wait = ::WaitForSingleObject(static_cast<HANDLE>(process_), 2000);
        if (wait != WAIT_OBJECT_0) {
            ::TerminateProcess(static_cast<HANDLE>(process_), 1);
            ::WaitForSingleObject(static_cast<HANDLE>(process_), 1000);
        }
        ::CloseHandle(static_cast<HANDLE>(process_));
        process_ = nullptr;
    }
    ClosePipe();
    running_.store(false);
    file_.clear();
    std::lock_guard<std::mutex> lock(view_mu_);
    view_ = HostView{};
}

bool HostProcess::Play(std::string* error) {
    std::lock_guard<std::recursive_mutex> life(life_mu_);
    PipeRequest request;
    request.cmd = PipeCommand::Play;
    PipeResponse response;
    const bool ok = Transact(request, &response, error) && response.ok;
    if (ok) {
        Publish(response);
    } else if (error != nullptr && error->empty()) {
        *error = response.error;
    }
    return ok;
}

bool HostProcess::Pause(bool paused, std::string* error) {
    std::lock_guard<std::recursive_mutex> life(life_mu_);
    PipeRequest request;
    request.cmd = PipeCommand::Pause;
    request.paused = paused;
    PipeResponse response;
    const bool ok = Transact(request, &response, error) && response.ok;
    if (ok) {
        Publish(response);
    }
    return ok;
}

bool HostProcess::Seek(std::uint32_t time_ms, std::string* error) {
    std::lock_guard<std::recursive_mutex> life(life_mu_);
    PipeRequest request;
    request.cmd = PipeCommand::Seek;
    request.time_ms = time_ms;
    PipeResponse response;
    const bool ok = Transact(request, &response, error) && response.ok;
    if (ok) {
        Publish(response);
    }
    return ok;
}

}  // namespace mmb::plugin
