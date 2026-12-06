// Runs the real asio-bridge-host executable. No test here plays audio or loads
// a real ASIO driver: the drivers used are CLSIDs that do not exist, so the
// host's command line, pipe protocol and exit behavior are exercised without
// touching any audio device.

#include "common/ipc_protocol.hpp"
#include "common/text.hpp"
#include "dsf_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <thread>

using namespace mmb;
using namespace mmb_test;

#ifndef MMB_HOST_EXE_PATH
#error "MMB_HOST_EXE_PATH must name the host executable"
#endif

namespace {

constexpr const char* kMissingClsid = "{00000000-0000-0000-0000-00000000DEAD}";

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE h) : value(h) {}
    ~Handle() { Close(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value(other.value) { other.value = nullptr; }
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            Close();
            value = other.value;
            other.value = nullptr;
        }
        return *this;
    }
    void Close() {
        if (value != nullptr && value != INVALID_HANDLE_VALUE) {
            ::CloseHandle(value);
        }
        value = nullptr;
    }
    explicit operator bool() const { return value != nullptr && value != INVALID_HANDLE_VALUE; }
};

struct Spawned {
    Handle process;
    Handle output;  // read end of stdout+stderr, when captured
};

Spawned Spawn(const std::wstring& arguments, bool capture) {
    Spawned spawned;
    std::wstring command = L"\"" + std::wstring(MMB_HOST_EXE_PATH) + L"\" " + arguments;

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    HANDLE read_end = nullptr;
    HANDLE write_end = nullptr;
    if (capture) {
        SECURITY_ATTRIBUTES inherit{};
        inherit.nLength = sizeof(inherit);
        inherit.bInheritHandle = TRUE;
        REQUIRE(::CreatePipe(&read_end, &write_end, &inherit, 0) != FALSE);
        ::SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = write_end;
        startup.hStdError = write_end;
        startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    }

    PROCESS_INFORMATION info{};
    const BOOL created = ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, capture ? TRUE : FALSE,
                                          CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info);
    if (write_end != nullptr) {
        ::CloseHandle(write_end);
    }
    REQUIRE(created != FALSE);
    ::CloseHandle(info.hThread);
    spawned.process = Handle(info.hProcess);
    spawned.output = Handle(read_end);
    return spawned;
}

std::string ReadAll(Handle& pipe) {
    std::string text;
    char buffer[4096];
    DWORD got = 0;
    while (pipe && ::ReadFile(pipe.value, buffer, sizeof(buffer), &got, nullptr) != FALSE && got > 0) {
        text.append(buffer, got);
    }
    return text;
}

bool Wait(Handle& process, DWORD timeout_ms, DWORD* exit_code) {
    if (::WaitForSingleObject(process.value, timeout_ms) != WAIT_OBJECT_0) {
        return false;
    }
    ::GetExitCodeProcess(process.value, exit_code);
    return true;
}

struct RunResult {
    std::string output;
    DWORD exit_code = 0xFFFFFFFF;
};

RunResult Run(const std::wstring& arguments) {
    Spawned spawned = Spawn(arguments, true);
    RunResult result;
    result.output = ReadAll(spawned.output);
    REQUIRE(Wait(spawned.process, 30000, &result.exit_code));
    return result;
}

struct PipeServer {
    Handle pipe;
    std::wstring name;

    PipeServer() {
        static int counter = 0;
        name = L"\\\\.\\pipe\\mm_asio_dsd_bridge_test_" + std::to_wstring(::GetCurrentProcessId()) + L"_" +
               std::to_wstring(++counter);
        pipe = Handle(::CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
                                         65536, 65536, 0, nullptr));
        REQUIRE(pipe);
    }

    // Waits for the host to connect.
    void Accept() {
        const BOOL connected = ::ConnectNamedPipe(pipe.value, nullptr);
        REQUIRE((connected != FALSE || ::GetLastError() == ERROR_PIPE_CONNECTED));
    }

    PipeResponse Call(const PipeRequest& request) {
        std::string error;
        REQUIRE(WritePipeMessage(pipe.value, SerializeRequest(request), &error));
        return ReadResponse();
    }

    PipeResponse ReadResponse() {
        std::string text;
        std::string error;
        REQUIRE(ReadPipeMessage(pipe.value, text, &error));
        const std::optional<PipeResponse> response = ParseResponse(text, &error);
        REQUIRE(response);
        return *response;
    }
};

}  // namespace

TEST_CASE("list-drivers prints a JSON array and exits 0", "[host-process]") {
    const RunResult result = Run(L"--list-drivers");
    CHECK(result.exit_code == 0);
    const nlohmann::json list = nlohmann::json::parse(result.output);
    REQUIRE(list.is_array());
    for (const nlohmann::json& entry : list) {
        CHECK(entry.at("clsid").is_string());
        CHECK(entry.at("description").is_string());
        CHECK(entry.at("has_x64").is_boolean());
        CHECK(entry.at("has_x86").is_boolean());
        const int bitness = entry.at("host_bitness").get<int>();
        CHECK((bitness == 64 || bitness == 32));
    }
}

TEST_CASE("probe of an unregistered driver reports failure as JSON", "[host-process]") {
    const RunResult result = Run(L"--probe {00000000-0000-0000-0000-00000000DEAD}");
    CHECK(result.exit_code == 2);
    const nlohmann::json report = nlohmann::json::parse(result.output);
    CHECK(report.at("ok").get<bool>() == false);
    CHECK(report.at("clsid").get<std::string>() == kMissingClsid);
    CHECK(report.at("error").get<std::string>().find("CoCreateInstance failed") != std::string::npos);
}

TEST_CASE("probe of text that is not a CLSID says so", "[host-process]") {
    const RunResult result = Run(L"--probe nonsense");
    CHECK(result.exit_code == 2);
    const nlohmann::json report = nlohmann::json::parse(result.output);
    CHECK(report.at("error").get<std::string>().find("not a valid CLSID") != std::string::npos);
}

TEST_CASE("bad command lines print usage and exit 64", "[host-process]") {
    for (const wchar_t* arguments : {L"", L"--bogus", L"--pipe", L"--probe", L"--list-drivers --probe {1}",
                                     L"--pipe x --list-drivers", L"--log-level Loud --list-drivers"}) {
        const RunResult result = Run(arguments);
        INFO("arguments: " << Utf8FromWide(arguments));
        CHECK(result.exit_code == 64);
        CHECK(result.output.find("usage:") != std::string::npos);
    }
}

TEST_CASE("the pipe protocol round trips and a stop ends the process", "[host-process]") {
    TempDir dir;
    PipeServer server;
    Spawned host = Spawn(L"--pipe " + server.name + L" --log-file \"" + (dir.path() / L"host.log").wstring() +
                             L"\" --log-level Debug",
                         false);
    server.Accept();

    PipeRequest status;
    status.cmd = PipeCommand::Status;
    PipeResponse response = server.Call(status);
    CHECK(response.ok);
    CHECK(response.mode.empty());
    CHECK_FALSE(response.playing);

    // Play with nothing open is an error, and the host carries on.
    PipeRequest play;
    play.cmd = PipeCommand::Play;
    response = server.Call(play);
    CHECK_FALSE(response.ok);
    CHECK(response.error == "no track is open");

    // A real file and a driver that does not exist: the open is refused with the COM error.
    DsfSpec spec;
    spec.bytes_per_channel = 8192;
    PipeRequest open;
    open.cmd = PipeCommand::Open;
    open.path = Utf8FromWide(WriteDsf(dir, spec).wstring());
    open.clsid = kMissingClsid;
    response = server.Call(open);
    CHECK_FALSE(response.ok);
    CHECK(response.error.find("CoCreateInstance failed") != std::string::npos);

    // A request that does not parse gets an error reply, not a dead host.
    std::string error;
    REQUIRE(WritePipeMessage(server.pipe.value, "{\"cmd\":\"explode\"}", &error));
    response = server.ReadResponse();
    CHECK_FALSE(response.ok);
    CHECK(response.error.find("bad request") != std::string::npos);

    response = server.Call(status);
    CHECK(response.ok);

    PipeRequest stop;
    stop.cmd = PipeCommand::Stop;
    response = server.Call(stop);
    CHECK(response.ok);

    DWORD exit_code = 0xFFFFFFFF;
    REQUIRE(Wait(host.process, 10000, &exit_code));
    CHECK(exit_code == 0);

    const std::string log = ReadFile(dir.path() / L"host.log");
    CHECK(log.find("connected to the control pipe") != std::string::npos);
    CHECK(log.find("open failed") != std::string::npos);
    CHECK(log.find("exiting") != std::string::npos);
}

TEST_CASE("the host exits cleanly when the plugin's pipe disconnects", "[host-process]") {
    // The plugin can die without sending "stop" (MediaMonkey does not always call Quit()).
    // A host that outlived it would hold the DAC open, so it must go away on its own.
    TempDir dir;
    PipeServer server;
    Spawned host = Spawn(L"--pipe " + server.name + L" --log-file \"" + (dir.path() / L"host.log").wstring() + L"\"", false);
    server.Accept();

    PipeRequest status;
    status.cmd = PipeCommand::Status;
    CHECK(server.Call(status).ok);

    server.pipe.Close();  // the plugin "crashes"

    DWORD exit_code = 0xFFFFFFFF;
    REQUIRE(Wait(host.process, 10000, &exit_code));
    CHECK(exit_code == 0);
    const std::string log = ReadFile(dir.path() / L"host.log");
    CHECK(log.find("control pipe closed") != std::string::npos);
    CHECK(log.find("exiting") != std::string::npos);
}

TEST_CASE("the host exits when the pipe closes immediately after connecting", "[host-process]") {
    TempDir dir;
    PipeServer server;
    Spawned host = Spawn(L"--pipe " + server.name + L" --log-file \"" + (dir.path() / L"host.log").wstring() + L"\"", false);
    server.Accept();
    server.pipe.Close();

    DWORD exit_code = 0xFFFFFFFF;
    REQUIRE(Wait(host.process, 10000, &exit_code));
    CHECK(exit_code == 0);
}
