#pragma once

// A single-threaded HTTP/1.1 listener bound to 127.0.0.1 on an ephemeral port.
// One request per connection. The handler runs on the server thread.

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace mmb::plugin {

struct HttpRequest {
    std::string method;
    std::string target;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;

    // Header lookup, ASCII case-insensitive. Empty when absent.
    std::string Header(std::string_view name) const;
};

struct HttpResponse {
    int status = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
    // Extra header lines, each without the trailing CRLF.
    std::vector<std::string> headers;
};

class HttpServer {
public:
    using Handler = std::function<void(const HttpRequest&, HttpResponse&)>;

    HttpServer() = default;
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    bool Start(Handler handler, std::string* error);
    void Stop();
    bool running() const noexcept { return running_; }
    int port() const noexcept { return port_; }

private:
    void Loop();

    Handler handler_;
    std::uintptr_t listen_ = ~std::uintptr_t{0};  // INVALID_SOCKET
    int port_ = 0;
    bool running_ = false;
    bool wsa_ = false;
    std::thread thread_;
};

}  // namespace mmb::plugin
