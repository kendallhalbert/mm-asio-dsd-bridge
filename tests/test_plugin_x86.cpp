// Loads out_asio_bridge.dll the way MediaMonkey does and drives the loopback
// HTTP API. It never calls Open(), so no WASAPI stream is started and the
// ASIO host is not spawned.

#include "common/winamp_out.hpp"

#include "test_support.hpp"

#include <catch2/catch_test_macros.hpp>

#include <winsock2.h>

#include <ws2tcpip.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>

using mmb_test::ReadFile;
using mmb_test::TempDir;

namespace {

class SocketInit {
public:
    SocketInit() {
        WSADATA wsa{};
        REQUIRE(::WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    }
    ~SocketInit() { ::WSACleanup(); }
    SocketInit(const SocketInit&) = delete;
    SocketInit& operator=(const SocketInit&) = delete;
};

class LoadedPlugin {
public:
    explicit LoadedPlugin(const TempDir& temp) {
        session_ = temp.path() / L"session.json";
        config_ = temp.path() / L"asio-bridge.json";
        log_ = temp.path() / L"plugin.log";
        REQUIRE(::SetEnvironmentVariableW(L"MMB_SESSION_PATH", session_.c_str()) != FALSE);
        REQUIRE(::SetEnvironmentVariableW(L"MMB_CONFIG_PATH", config_.c_str()) != FALSE);
        REQUIRE(::SetEnvironmentVariableW(L"MMB_LOG_PATH", log_.c_str()) != FALSE);
        const std::filesystem::path dll = std::filesystem::path(MMB_PLUGIN_DLL_PATH).make_preferred();
        library_ = ::LoadLibraryW(dll.c_str());
        REQUIRE(library_ != nullptr);
        const auto entry = reinterpret_cast<WinampGetOutModuleFn>(::GetProcAddress(library_, "winampGetOutModule"));
        REQUIRE(entry != nullptr);
        module_ = entry();
        REQUIRE(module_ != nullptr);
        REQUIRE(module_->version == OUT_VER);
        REQUIRE(module_->description != nullptr);
        REQUIRE(std::string(module_->description) == "ASIO DSD Bridge (Direct DSF / WASAPI PCM)");
        module_->Init();
    }

    ~LoadedPlugin() {
        if (module_ != nullptr && module_->Quit != nullptr) {
            module_->Quit();
        }
        if (library_ != nullptr) {
            ::FreeLibrary(library_);
        }
        ::SetEnvironmentVariableW(L"MMB_SESSION_PATH", nullptr);
        ::SetEnvironmentVariableW(L"MMB_CONFIG_PATH", nullptr);
        ::SetEnvironmentVariableW(L"MMB_LOG_PATH", nullptr);
    }

    LoadedPlugin(const LoadedPlugin&) = delete;
    LoadedPlugin& operator=(const LoadedPlugin&) = delete;

    const std::filesystem::path& session() const { return session_; }
    const std::filesystem::path& log() const { return log_; }

private:
    std::filesystem::path session_;
    std::filesystem::path config_;
    std::filesystem::path log_;
    HMODULE library_ = nullptr;
    Out_Module* module_ = nullptr;
};

struct HttpResult {
    int status = 0;
    std::string body;
};

HttpResult Request(int port, const std::string& method, const std::string& target, const std::string& token, const std::string& body) {
    HttpResult result;
    const SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    REQUIRE(socket != INVALID_SOCKET);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<u_short>(port));
    REQUIRE(::connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);

    std::string message = method + " " + target + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n";
    if (!token.empty()) {
        message += "X-Bridge-Token: " + token + "\r\n";
    }
    if (method == "POST") {
        message += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    }
    message += "\r\n";
    message += body;
    std::size_t sent = 0;
    while (sent < message.size()) {
        const int wrote = ::send(socket, message.data() + sent, static_cast<int>(message.size() - sent), 0);
        REQUIRE(wrote > 0);
        sent += static_cast<std::size_t>(wrote);
    }

    std::string response;
    char buffer[2048];
    for (;;) {
        const int got = ::recv(socket, buffer, static_cast<int>(sizeof(buffer)), 0);
        if (got <= 0) {
            break;
        }
        response.append(buffer, static_cast<std::size_t>(got));
    }
    ::closesocket(socket);

    const std::size_t line_end = response.find("\r\n");
    REQUIRE(line_end != std::string::npos);
    const std::size_t code_at = response.find(' ');
    REQUIRE(code_at != std::string::npos);
    result.status = std::stoi(response.substr(code_at + 1, line_end - code_at - 1));
    const std::size_t split = response.find("\r\n\r\n");
    REQUIRE(split != std::string::npos);
    result.body = response.substr(split + 4);
    return result;
}

}  // namespace

TEST_CASE("the output plugin exports the Winamp entry point and serves loopback HTTP", "[plugin]") {
    SocketInit sockets;
    TempDir temp;
    LoadedPlugin plugin(temp);

    const nlohmann::json session = nlohmann::json::parse(ReadFile(plugin.session()));
    const int port = session.at("port").get<int>();
    const std::string token = session.at("token").get<std::string>();
    REQUIRE(port > 0);
    REQUIRE(token.size() == 64);
    REQUIRE(session.at("pid").get<unsigned long>() == ::GetCurrentProcessId());

    const HttpResult denied = Request(port, "GET", "/v1/state", "", "");
    CHECK(denied.status == 401);
    CHECK(ReadFile(plugin.log()).find(token) == std::string::npos);

    const HttpResult tracked = Request(port, "POST", "/v1/track", token,
                                       R"({"path":"C:\\Music\\Album\\01.dsf","next_path":"C:\\Music\\Album\\02.flac"})");
    CHECK(tracked.status == 200);

    const HttpResult state = Request(port, "GET", "/v1/state", token, "");
    REQUIRE(state.status == 200);
    const nlohmann::json status = nlohmann::json::parse(state.body);
    CHECK(status.at("ok") == true);
    CHECK(status.at("addon_connected") == true);
    CHECK(status.at("route_source") == "none");
    CHECK(status.at("status") == "Idle");
    CHECK(status.at("log_level") == "Info");
    CHECK(status.at("wasapi_device_id") == "");
    CHECK(status.at("wasapi_device_available") == true);
    CHECK(status.at("drivers").is_array());
    CHECK(status.at("wasapi_devices").is_array());

    const std::string leaked = "bearer " + token + " in an addon message";
    const HttpResult logged = Request(port, "POST", "/v1/log", token, nlohmann::json{{"level", "Info"}, {"msg", leaked}}.dump());
    CHECK(logged.status == 200);
    const std::string log_text = ReadFile(plugin.log());
    CHECK(log_text.find(token) == std::string::npos);
    CHECK(log_text.find("[REDACTED]") != std::string::npos);
    CHECK(log_text.find("[addon]") != std::string::npos);

    const std::string device = "{0.0.0.00000000}.{11111111-2222-3333-4444-555555555555}";
    const HttpResult saved = Request(port, "POST", "/v1/wasapi-device", token, nlohmann::json{{"id", device}}.dump());
    CHECK(saved.status == 200);
    const HttpResult saved_state = Request(port, "GET", "/v1/state", token, "");
    REQUIRE(saved_state.status == 200);
    CHECK(nlohmann::json::parse(saved_state.body).at("wasapi_device_id") == device);

    const HttpResult cleared = Request(port, "POST", "/v1/wasapi-device", token, R"({"id":""})");
    CHECK(cleared.status == 200);
    const HttpResult cleared_state = Request(port, "GET", "/v1/state", token, "");
    REQUIRE(cleared_state.status == 200);
    CHECK(nlohmann::json::parse(cleared_state.body).at("wasapi_device_id") == "");

    const HttpResult too_long = Request(port, "POST", "/v1/wasapi-device", token, nlohmann::json{{"id", std::string(201, 'a')}}.dump());
    CHECK(too_long.status == 400);
    const HttpResult control = Request(port, "POST", "/v1/wasapi-device", token, R"({"id":"bad\u0001id"})");
    CHECK(control.status == 400);
    const HttpResult missing = Request(port, "POST", "/v1/wasapi-device", "", R"({"id":""})");
    CHECK(missing.status == 401);
    CHECK(ReadFile(plugin.log()).find(token) == std::string::npos);
}

TEST_CASE("Quit removes the session file only for this process", "[plugin]") {
    SocketInit sockets;
    TempDir temp;
    const std::filesystem::path session = temp.path() / L"session.json";
    {
        LoadedPlugin plugin(temp);
        REQUIRE(std::filesystem::exists(plugin.session()));
    }
    CHECK_FALSE(std::filesystem::exists(session));
}
