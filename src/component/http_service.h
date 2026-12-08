#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace craybridge::windows::http {

struct Request {
    std::string method;
    std::string target;
    std::string body;
};

struct Response {
    unsigned int status_code = 200;
    std::string body;
};

struct StartResult {
    bool success = false;
    std::uint16_t port = 0;
    std::string bearer_token;
    unsigned long error_code = 0;
    std::string error_message;
};

using RequestHandler = std::function<Response(const Request&)>;

// Loopback-only HTTP/1.1 server with bounded workers, strict request limits,
// exact origin/host checks and per-instance bearer authentication.
class HttpService final {
public:
    HttpService();
    ~HttpService();

    HttpService(const HttpService&) = delete;
    HttpService& operator=(const HttpService&) = delete;

    [[nodiscard]] StartResult start(
        RequestHandler handler,
        bool allow_vite_dev_origin = false);

    void stop() noexcept;

    [[nodiscard]] bool running() const noexcept;
    [[nodiscard]] std::uint16_t port() const noexcept;
    [[nodiscard]] std::string bearer_token() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace craybridge::windows::http
