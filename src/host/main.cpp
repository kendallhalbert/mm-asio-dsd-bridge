// asio-bridge-host64.exe / asio-bridge-host32.exe
//
//   --pipe <\\.\pipe\name>   serve out_asio_bridge.dll: play one .dsf over ASIO
//   --list-drivers           print the registered ASIO drivers as JSON
//   --probe <CLSID>          print what one driver supports as JSON; plays nothing
//   --control-panel <CLSID>  show the driver's own control panel and wait for it
//   --log-level <level>      Error | Warn | Info | Debug | Trace (default Info)
//   --log-file <path>        write the log there instead of %LOCALAPPDATA%\mm-asio-dsd-bridge\logs\host.log
//
// stdout carries JSON only; diagnostics go to host.log. This process is the
// only place an ASIO driver DLL is ever loaded (docs/asio_dop_spec.md section 3).

#include "common/asio_defs.hpp"
#include "common/asio_registry.hpp"
#include "common/ipc_protocol.hpp"
#include "common/logger.hpp"
#include "common/paths.hpp"
#include "common/text.hpp"
#include "host/driver_probe.hpp"
#include "host/host_session.hpp"

#include <objbase.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>
#include <thread>

namespace {

using mmb::LogLevel;

constexpr UINT kMsgRequest = WM_APP + 1;     // lParam: Job*
constexpr UINT kMsgDisconnect = WM_APP + 2;  // the pipe closed
constexpr UINT kMsgExit = WM_APP + 3;        // a "stop" was answered
constexpr UINT_PTR kSummaryTimer = 1;

constexpr int kExitOk = 0;
constexpr int kExitFailed = 2;
constexpr int kExitUsage = 64;

struct Options {
    std::wstring pipe;
    std::wstring probe_clsid;
    std::wstring control_panel_clsid;
    std::wstring log_file;
    bool list_drivers = false;
    LogLevel log_level = mmb::kDefaultLogLevel;
};

void PrintUsage() {
    std::fputs(
        "usage: asio-bridge-host --pipe <name> | --list-drivers | --probe <CLSID> | --control-panel <CLSID>"
        " [--log-level Error|Warn|Info|Debug|Trace] [--log-file <path>]\n",
        stderr);
}

bool ParseArguments(int argc, wchar_t** argv, Options& options) {
    for (int index = 1; index < argc; ++index) {
        const std::wstring argument = argv[index];
        const auto next = [&](std::wstring& target) {
            if (index + 1 >= argc) {
                return false;
            }
            target = argv[++index];
            return true;
        };
        if (argument == L"--pipe") {
            if (!next(options.pipe)) {
                return false;
            }
        } else if (argument == L"--probe") {
            if (!next(options.probe_clsid)) {
                return false;
            }
        } else if (argument == L"--control-panel") {
            if (!next(options.control_panel_clsid)) {
                return false;
            }
        } else if (argument == L"--log-file") {
            if (!next(options.log_file)) {
                return false;
            }
        } else if (argument == L"--list-drivers") {
            options.list_drivers = true;
        } else if (argument == L"--log-level") {
            std::wstring text;
            if (!next(text)) {
                return false;
            }
            const auto level = mmb::ParseLogLevel(mmb::Utf8FromWide(text));
            if (!level) {
                return false;
            }
            options.log_level = *level;
        } else {
            return false;
        }
    }
    const int modes = (options.pipe.empty() ? 0 : 1) + (options.probe_clsid.empty() ? 0 : 1) +
                      (options.control_panel_clsid.empty() ? 0 : 1) + (options.list_drivers ? 1 : 0);
    return modes == 1;
}

void WriteStdout(const std::string& text) {
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

// The production driver factory: Steinberg convention, the driver's CLSID is
// both the class and the interface id.
IASIO* CreateDriver(const std::string& clsid, std::string* error) {
    CLSID id{};
    if (FAILED(::CLSIDFromString(mmb::WideFromUtf8(clsid).c_str(), &id))) {
        *error = "not a valid CLSID: " + clsid;
        return nullptr;
    }
    IASIO* driver = nullptr;
    const HRESULT hr = ::CoCreateInstance(id, nullptr, CLSCTX_INPROC_SERVER, id, reinterpret_cast<void**>(&driver));
    if (FAILED(hr) || driver == nullptr) {
        char code[16] = {};
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
        *error = std::string("CoCreateInstance failed for ") + clsid + " (HRESULT " + code + ")";
        return nullptr;
    }
    return driver;
}

// --- hidden message-only window ---------------------------------------------

struct HostContext {
    mmb::host::HostSession* session = nullptr;
};

struct Job {
    mmb::PipeRequest request;
    mmb::PipeResponse response;
};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* context = reinterpret_cast<HostContext*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
    switch (message) {
    case kMsgRequest:
        if (context != nullptr && context->session != nullptr) {
            auto* job = reinterpret_cast<Job*>(lparam);
            job->response = context->session->Handle(job->request);
        }
        return 0;
    case kMsgDisconnect:
        if (context != nullptr && context->session != nullptr) {
            context->session->Shutdown();
        }
        ::PostQuitMessage(kExitOk);
        return 0;
    case kMsgExit:
        ::PostQuitMessage(kExitOk);
        return 0;
    case WM_TIMER:
        if (wparam == kSummaryTimer && context != nullptr && context->session != nullptr) {
            context->session->LogSummary(LogLevel::Debug);
        }
        return 0;
    default:
        return ::DefWindowProcW(window, message, wparam, lparam);
    }
}

HWND CreateMessageWindow(HostContext* context) {
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = &WindowProc;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"MmAsioBridgeHostWindow";
    ::RegisterClassW(&window_class);
    HWND window = ::CreateWindowExW(0, window_class.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                    window_class.hInstance, nullptr);
    if (window != nullptr) {
        ::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(context));
    }
    return window;
}

void OpenHostLog(mmb::Logger& logger, const Options& options) {
    mmb::Logger::Options log_options;
    log_options.file = options.log_file.empty() ? mmb::GetLogsDirectory() / mmb::kHostLogFileName
                                                : std::filesystem::path(options.log_file);
    log_options.level = options.log_level;
    logger.Open(log_options);
}

// --- modes ---------------------------------------------------------------------

int RunListDrivers() {
    nlohmann::ordered_json list = nlohmann::ordered_json::array();
    for (const mmb::AsioDriverEntry& entry : mmb::EnumerateAsioDrivers()) {
        list.push_back({{"clsid", entry.clsid},
                        {"description", entry.description},
                        {"has_x64", entry.has_x64},
                        {"has_x86", entry.has_x86},
                        {"host_bitness", entry.PreferredBitness()}});
    }
    WriteStdout(list.dump(2, ' ', false, nlohmann::json::error_handler_t::replace));
    return kExitOk;
}

int RunProbe(const std::wstring& clsid) {
    HostContext context;
    HWND window = CreateMessageWindow(&context);
    const mmb::host::ProbeReport report = mmb::host::ProbeDriver(&CreateDriver, mmb::Utf8FromWide(clsid), window);
    WriteStdout(mmb::host::SerializeProbeReport(report));
    if (window != nullptr) {
        ::DestroyWindow(window);
    }
    return report.ok ? kExitOk : kExitFailed;
}

struct WindowSearch {
    DWORD process_id = 0;
    bool found = false;
};

BOOL CALLBACK FindVisibleWindow(HWND window, LPARAM lparam) {
    auto* search = reinterpret_cast<WindowSearch*>(lparam);
    DWORD owner = 0;
    ::GetWindowThreadProcessId(window, &owner);
    if (owner == search->process_id && ::IsWindowVisible(window) != FALSE) {
        search->found = true;
        return FALSE;
    }
    return TRUE;
}

bool HasVisibleWindow() {
    WindowSearch search;
    search.process_id = ::GetCurrentProcessId();
    ::EnumWindows(&FindVisibleWindow, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

int RunControlPanel(const std::wstring& clsid, mmb::Logger& logger) {
    HostContext context;
    HWND window = CreateMessageWindow(&context);
    std::string error;
    IASIO* driver = CreateDriver(mmb::Utf8FromWide(clsid), &error);
    if (driver == nullptr) {
        logger.Log(LogLevel::Error, "control-panel", error);
        std::fprintf(stderr, "%s\n", error.c_str());
        return kExitFailed;
    }
    int result = kExitOk;
    if (driver->init(window) == ASIOFalse) {
        logger.Log(LogLevel::Error, "control-panel", "the ASIO driver failed to initialize");
        result = kExitFailed;
    } else if (driver->controlPanel() != ASE_OK) {
        logger.Log(LogLevel::Warn, "control-panel", "controlPanel() did not return ASE_OK");
    }

    if (result == kExitOk) {
        // The panel is a window of this process. Keep pumping until it is gone;
        // give it a few seconds to appear first.
        const auto started = std::chrono::steady_clock::now();
        bool seen = false;
        for (;;) {
            MSG message;
            while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != FALSE) {
                ::TranslateMessage(&message);
                ::DispatchMessageW(&message);
            }
            const bool visible = HasVisibleWindow();
            seen = seen || visible;
            const auto elapsed = std::chrono::steady_clock::now() - started;
            if ((seen && !visible) || (!seen && elapsed > std::chrono::seconds(3))) {
                break;
            }
            ::Sleep(50);
        }
    }
    driver->Release();
    if (window != nullptr) {
        ::DestroyWindow(window);
    }
    return result;
}

HANDLE ConnectToPipe(const std::wstring& name, mmb::Logger& logger) {
    // The plugin creates the pipe before it spawns this process, but allow for a slow start.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        const HANDLE pipe = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            return pipe;
        }
        const DWORD code = ::GetLastError();
        if (std::chrono::steady_clock::now() >= deadline) {
            logger.Log(LogLevel::Error, "pipe", "could not connect to the control pipe (Win32 error " + std::to_string(code) + ")");
            return INVALID_HANDLE_VALUE;
        }
        if (code == ERROR_PIPE_BUSY) {
            ::WaitNamedPipeW(name.c_str(), 500);
        } else {
            ::Sleep(50);
        }
    }
}

// Reads requests, hands each to the STA thread through the window, writes the reply.
void ServePipe(HANDLE pipe, HWND window, mmb::Logger& logger) {
    for (;;) {
        std::string payload;
        std::string error;
        if (!mmb::ReadPipeMessage(pipe, payload, &error)) {
            logger.Log(LogLevel::Info, "pipe", "control pipe closed: " + error);
            ::PostMessageW(window, kMsgDisconnect, 0, 0);
            break;
        }

        mmb::PipeResponse response;
        bool stop = false;
        std::string parse_error;
        if (const auto request = mmb::ParseRequest(payload, &parse_error)) {
            Job job;
            job.request = *request;
            // Synchronous: returns once the STA thread has handled the request.
            ::SendMessageW(window, kMsgRequest, 0, reinterpret_cast<LPARAM>(&job));
            response = job.response;
            stop = request->cmd == mmb::PipeCommand::Stop;
        } else {
            response.ok = false;
            response.error = "bad request: " + parse_error;
            logger.Log(LogLevel::Warn, "pipe", response.error);
        }

        if (!mmb::WritePipeMessage(pipe, mmb::SerializeResponse(response), &error)) {
            logger.Log(LogLevel::Info, "pipe", "could not answer: " + error);
            ::PostMessageW(window, kMsgDisconnect, 0, 0);
            break;
        }
        if (stop) {
            ::PostMessageW(window, kMsgExit, 0, 0);
            break;
        }
    }
}

int RunPipe(const std::wstring& pipe_name, mmb::Logger& logger) {
    HostContext context;
    HWND window = CreateMessageWindow(&context);
    if (window == nullptr) {
        logger.Log(LogLevel::Error, "host", "could not create the message window");
        return kExitFailed;
    }
    mmb::host::HostSession session(&CreateDriver, window, &logger);
    context.session = &session;

    const HANDLE pipe = ConnectToPipe(pipe_name, logger);
    if (pipe == INVALID_HANDLE_VALUE) {
        ::DestroyWindow(window);
        return kExitFailed;
    }
    logger.Log(LogLevel::Info, "host", "connected to the control pipe");

    ::SetTimer(window, kSummaryTimer, 1000, nullptr);
    std::thread reader([pipe, window, &logger] { ServePipe(pipe, window, logger); });

    MSG message;
    while (::GetMessageW(&message, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&message);
        ::DispatchMessageW(&message);
    }

    // Closing the handle also unblocks a reader that is still waiting.
    ::CancelIoEx(pipe, nullptr);
    ::CloseHandle(pipe);
    reader.join();
    ::KillTimer(window, kSummaryTimer);
    session.Shutdown();
    context.session = nullptr;
    ::DestroyWindow(window);
    logger.Log(LogLevel::Info, "host", "exiting");
    return kExitOk;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Options options;
    if (!ParseArguments(argc, argv, options)) {
        PrintUsage();
        return kExitUsage;
    }

    if (options.list_drivers) {
        return RunListDrivers();
    }

    const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com)) {
        std::fputs("CoInitializeEx failed\n", stderr);
        return kExitFailed;
    }

    int result = kExitFailed;
    if (!options.probe_clsid.empty()) {
        result = RunProbe(options.probe_clsid);
    } else {
        mmb::Logger logger;
        OpenHostLog(logger, options);
        if (!options.control_panel_clsid.empty()) {
            result = RunControlPanel(options.control_panel_clsid, logger);
        } else {
            result = RunPipe(options.pipe, logger);
        }
    }
    ::CoUninitialize();
    return result;
}
