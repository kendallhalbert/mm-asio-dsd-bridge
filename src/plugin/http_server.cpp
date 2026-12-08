#include "plugin/http_server.hpp"

#include "common/text.hpp"

#include <winsock2.h>

#include <ws2tcpip.h>

#include <algorithm>
#include <cctype>
#include <cstring>

#pragma comment(lib, "ws2_32.lib")

namespace mmb::plugin {
namespace {

constexpr std::size_t kMaxHeaderBytes = 64 * 1024;
constexpr std::size_t kMaxBodyBytes = 1024 * 1024;

}  // namespace

std::string ToLower(std::string_view text) {
    std::string lower(text);
    for (char& ch : lower) {
        ch = mmb::ToLowerAscii(ch);
    }
    return lower;
}

bool ReadSome(SOCKET socket, std::string& data, std::size_t limit) {
    char buffer[4096];
    const int got = ::recv(socket, buffer, static_cast<int>(sizeof(buffer)), 0);
    if (got <= 0) {
        return false;
    }
    if (data.size() + static_cast<std::size_t>(got) > limit) {
        return false;
    }
    data.append(buffer, static_cast<std::size_t>(got));
    return true;
}

bool ReadRequest(SOCKET socket, HttpRequest& request) {
    std::string data;
    std::size_t header_end = std::string::npos;
    while (header_end == std::string::npos) {
        if (!ReadSome(socket, data, kMaxHeaderBytes)) {
            return false;
        }
        header_end = data.find("\r\n\r\n");
    }

    const std::string header(data, 0, header_end);
    std::size_t line_end = header.find("\r\n");
    const std::string start = header.substr(0, line_end);
    const std::size_t method_end = start.find(' ');
    const std::size_t target_end = start.find(' ', method_end == std::string::npos ? 0 : method_end + 1);
    if (method_end == std::string::npos || target_end == std::string::npos) {
        return false;
    }
    request.method = start.substr(0, method_end);
    request.target = start.substr(method_end + 1, target_end - method_end - 1);
    const std::size_t query = request.target.find('?');
    if (query != std::string::npos) {
        request.target.resize(query);
    }

    std::size_t content_length = 0;
    std::size_t cursor = line_end == std::string::npos ? header.size() : line_end + 2;
    while (cursor < header.size()) {
        std::size_t next = header.find("\r\n", cursor);
        if (next == std::string::npos) {
            next = header.size();
        }
        const std::string_view line(header.data() + cursor, next - cursor);
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos) {
            std::string name = ToLower(line.substr(0, colon));
            std::size_t value_begin = colon + 1;
            while (value_begin < line.size() && line[value_begin] == ' ') {
                ++value_begin;
            }
            const std::string value(line.substr(value_begin));
            if (name == "content-length") {
                try {
                    content_length = static_cast<std::size_t>(std::stoul(value));
                } catch (const std::exception&) {
                    return false;
                }
            }
            request.headers.emplace_back(std::move(name), value);
        }
        cursor = next + 2;
    }
    if (content_length > kMaxBodyBytes) {
        return false;
    }

    const std::size_t body_at = header_end + 4;
    request.body = data.substr(std::min(body_at, data.size()));
    while (request.body.size() < content_length) {
        if (!ReadSome(socket, request.body, content_length + 4096)) {
            return false;
        }
    }
    request.body.resize(content_length);
    return true;
}

void WriteResponse(SOCKET socket, const HttpRequest& request, HttpResponse& response) {
    const std::string origin = request.Header("origin");
    const bool allow_origin = origin == "null" || origin.rfind("file://", 0) == 0 || origin.rfind("app://", 0) == 0;
    std::string message = "HTTP/1.1 " + std::to_string(response.status) + " \r\n";
    message += "Content-Type: " + response.content_type + "\r\n";
    message += "Content-Length: " + std::to_string(response.body.size()) + "\r\n";
    message += "Connection: close\r\n";
    message += "Access-Control-Allow-Headers: Content-Type, X-Bridge-Token\r\n";
    message += "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n";
    if (allow_origin) {
        message += "Access-Control-Allow-Origin: " + origin + "\r\n";
    }
    for (const std::string& header : response.headers) {
        message += header;
        message += "\r\n";
    }
    message += "\r\n";
    message += response.body;
    std::size_t sent = 0;
    while (sent < message.size()) {
        const int wrote = ::send(socket, message.data() + sent, static_cast<int>(message.size() - sent), 0);
        if (wrote <= 0) {
            return;
        }
        sent += static_cast<std::size_t>(wrote);
    }
}

std::string HttpRequest::Header(std::string_view name) const {
    const std::string wanted = ToLower(name);
    for (const auto& [key, value] : headers) {
        if (key == wanted) {
            return value;
        }
    }
    return {};
}

HttpServer::~HttpServer() {
    Stop();
}

bool HttpServer::Start(Handler handler, std::string* error) {
    Stop();
    WSADATA wsa{};
    wsa_ = true;
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        wsa_ = false;
        if (error != nullptr) {
            *error = "WSAStartup failed";
        }
        return false;
    }
    handler_ = std::move(handler);

    const SOCKET listen = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen == INVALID_SOCKET) {
        ::WSACleanup();
        wsa_ = false;
        if (error != nullptr) {
            *error = "the loopback socket could not be created";
        }
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(listen, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(listen, 8) != 0) {
        ::closesocket(listen);
        ::WSACleanup();
        wsa_ = false;
        if (error != nullptr) {
            *error = "the loopback socket could not be bound";
        }
        return false;
    }
    sockaddr_in bound{};
    int bound_size = sizeof(bound);
    ::getsockname(listen, reinterpret_cast<sockaddr*>(&bound), &bound_size);
    listen_ = static_cast<std::uintptr_t>(listen);
    port_ = ntohs(bound.sin_port);
    running_ = true;
    thread_ = std::thread([this] { Loop(); });
    return true;
}

void HttpServer::Stop() {
    running_ = false;
    if (listen_ != static_cast<std::uintptr_t>(INVALID_SOCKET)) {
        ::closesocket(static_cast<SOCKET>(listen_));
        listen_ = static_cast<std::uintptr_t>(INVALID_SOCKET);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    handler_ = nullptr;
    port_ = 0;
    if (wsa_) {
        ::WSACleanup();
        wsa_ = false;
    }
}

void HttpServer::Loop() {
    const SOCKET listen = static_cast<SOCKET>(listen_);
    while (running_) {
        const SOCKET client = ::accept(listen, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            break;
        }
        DWORD timeout = 5000;
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        HttpRequest request;
        HttpResponse response;
        if (ReadRequest(client, request)) {
            try {
                if (handler_) {
                    handler_(request, response);
                }
            } catch (const std::exception&) {
                response.status = 400;
                response.body = "{\"ok\":false,\"error\":\"bad request\"}";
            }
            WriteResponse(client, request, response);
        }
        ::closesocket(client);
    }
}

}  // namespace mmb::plugin
