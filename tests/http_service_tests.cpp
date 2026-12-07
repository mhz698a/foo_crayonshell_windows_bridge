#include "../src/component/http_service.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>

#include <array>
#include <iostream>
#include <string>
#include <string_view>

using namespace craybridge::windows::http;

namespace {

bool send_all(SOCKET socket, std::string_view data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const int sent = ::send(
            socket, data.data() + offset,
            static_cast<int>(data.size() - offset), 0);
        if (sent <= 0) return false;
        offset += static_cast<std::size_t>(sent);
    }
    return true;
}

std::string request(
    std::uint16_t port,
    std::string_view token,
    std::string_view method,
    std::string_view path,
    std::string_view extra_headers = {},
    std::string_view body = "",
    bool include_default_host = true) {
    SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket == INVALID_SOCKET) return {};

    DWORD timeout = 3000;
    ::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO,
        reinterpret_cast<const char*>(&timeout), sizeof(timeout));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    ::InetPtonA(AF_INET, "127.0.0.1", &address.sin_addr);
    if (::connect(socket, reinterpret_cast<const sockaddr*>(&address),
                  sizeof(address)) == SOCKET_ERROR) {
        ::closesocket(socket);
        return {};
    }

    std::string raw;
    raw.reserve(512 + extra_headers.size() + body.size());
    raw += method;
    raw += " ";
    raw += path;
    raw += " HTTP/1.1\r\n";
    if (include_default_host) {
        raw += "Host: 127.0.0.1:";
        raw += std::to_string(port);
        raw += "\r\n";
    }
    if (!token.empty()) {
        raw += "Authorization: Bearer ";
        raw += token;
        raw += "\r\n";
    }
    raw += extra_headers;
    if (!body.empty() || method == "POST") {
        raw += "Content-Type: application/json\r\nContent-Length: ";
        raw += std::to_string(body.size());
        raw += "\r\n";
    }
    raw += "Connection: close\r\n\r\n";
    raw += body;

    std::string response;
    if (send_all(socket, raw)) {
        std::array<char, 2048> buffer{};
        for (;;) {
            const int received = ::recv(socket, buffer.data(),
                static_cast<int>(buffer.size()), 0);
            if (received <= 0) break;
            response.append(buffer.data(), static_cast<std::size_t>(received));
            if (response.size() > 16 * 1024) break;
        }
    }
    ::shutdown(socket, SD_BOTH);
    ::closesocket(socket);
    return response;
}

bool starts_with_status(const std::string& response, std::string_view status) {
    return response.rfind(status, 0) == 0;
}

bool contains(const std::string& value, std::string_view expected) {
    return value.find(expected) != std::string::npos;
}

} // namespace

bool run_http_service_tests() {
    WSADATA winsock{};
    if (::WSAStartup(MAKEWORD(2, 2), &winsock) != 0) {
        std::cerr << "Test Winsock startup failed.\n";
        return false;
    }

    HttpService service;
    const auto started = service.start(
        [](const Request& incoming) -> Response {
            if (incoming.method == "GET" && incoming.target == "/health") {
                return {200, "{\"success\":true}"};
            }
            if (incoming.method == "POST" && incoming.target == "/echo") {
                return {200, incoming.body};
            }
            return {404, "{\"success\":false}"};
        },
        true);

    if (!started.success) {
        std::cerr << "HttpService startup failed with Win32 error "
                  << started.error_code << ".\n";
        ::WSACleanup();
        return false;
    }

    const std::string origin = "Origin: https://foo-ui-webview2.local\r\n";
    bool passed = true;

    const auto valid = request(
        started.port, started.bearer_token, "GET", "/health", origin);
    passed &= starts_with_status(valid, "HTTP/1.1 200");
    passed &= contains(valid, "Access-Control-Allow-Origin: https://foo-ui-webview2.local");
    passed &= contains(valid, "{\"success\":true}");

    const auto unauthorized = request(
        started.port, "invalid-token", "GET", "/health", origin);
    passed &= starts_with_status(unauthorized, "HTTP/1.1 401");

    const auto bad_host = request(
        started.port, started.bearer_token, "GET", "/health",
        "Host: 127.0.0.1:1\r\n" + origin, "", false);
    passed &= starts_with_status(bad_host, "HTTP/1.1 403");

    const auto bad_origin = request(
        started.port, started.bearer_token, "GET", "/health",
        "Origin: https://untrusted.example\r\n");
    passed &= starts_with_status(bad_origin, "HTTP/1.1 403");

    const auto preflight = request(
        started.port, "", "OPTIONS", "/health",
        origin
            + "Access-Control-Request-Method: POST\r\n"
            + "Access-Control-Request-Headers: authorization, content-type\r\n");
    passed &= starts_with_status(preflight, "HTTP/1.1 204");
    passed &= contains(preflight, "Access-Control-Allow-Methods: GET, POST, OPTIONS");

    const auto post = request(
        started.port, started.bearer_token, "POST", "/echo", origin, "{}");
    passed &= starts_with_status(post, "HTTP/1.1 200");
    passed &= contains(post, "{}");

    const auto untrusted_preflight = request(
        started.port, "", "OPTIONS", "/health",
        "Origin: https://untrusted.example\r\n"
        "Access-Control-Request-Method: POST\r\n");
    passed &= starts_with_status(untrusted_preflight, "HTTP/1.1 403");

    service.stop();
    ::WSACleanup();

    if (!passed) std::cerr << "HTTP service security integration tests failed.\n";
    return passed;
}
