#include "http_service.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <bcrypt.h>

#include "../shared/event_log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace craybridge::windows::http {
namespace {

constexpr std::size_t kWorkerCount = 3;
constexpr std::size_t kQueueCapacity = 12;
constexpr std::size_t kMaximumHeaderBytes = 16 * 1024;
constexpr std::size_t kMaximumBodyBytes = 4 * 1024;
constexpr std::size_t kMaximumRequestBytes = kMaximumHeaderBytes + kMaximumBodyBytes;
constexpr DWORD kSocketTimeoutMs = 2500;
constexpr DWORD kListenerPollMs = 100;
constexpr char kProductionOrigin[] = "https://foo-ui-webview2.local";
constexpr char kDevelopmentOrigin[] = "http://localhost:5173";
constexpr std::uint64_t kSlowHandlerLogThresholdMs = 1000;

unsigned long response_win32_error(std::string_view body) noexcept {
    constexpr std::string_view key = "\"win32Error\":";
    const auto position = body.find(key);
    if (position == std::string_view::npos) return ERROR_SUCCESS;
    const char* first = body.data() + position + key.size();
    const char* last = body.data() + body.size();
    while (first < last && (*first == ' ' || *first == '\t')) ++first;
    unsigned long value = 0;
    const auto parsed = std::from_chars(first, last, value);
    return parsed.ec == std::errc{} ? value : ERROR_SUCCESS;
}

bool response_reports_taskbar_failure(std::string_view body) noexcept {
    return body.find("\"state\":\"error\"") != std::string_view::npos
        || body.find("\"state\":\"unsupported\"") != std::string_view::npos
        || body.find("\"state\":\"external-conflict\"") != std::string_view::npos
        || body.find("\"state\":\"explorer-unavailable\"") != std::string_view::npos;
}

std::wstring widen_ascii(std::string_view value) {
    std::wstring result;
    result.reserve(value.size());
    for (const unsigned char ch : value) result.push_back(static_cast<wchar_t>(ch));
    return result;
}

struct ParsedRequest {
    Request request;
    std::unordered_map<std::string, std::string> headers;
    std::string origin;
};

bool ascii_equal_ci(std::string_view left, std::string_view right) noexcept {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        char a = left[i];
        char b = right[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

std::string_view trim_ascii(std::string_view value) noexcept {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
        value.remove_suffix(1);
    }
    return value;
}

bool is_token_char(unsigned char ch) noexcept {
    if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z')
        || (ch >= 'a' && ch <= 'z')) return true;
    constexpr std::string_view punctuation = "!#$%&'*+-.^_`|~";
    return punctuation.find(static_cast<char>(ch)) != std::string_view::npos;
}

bool parse_content_length(std::string_view value, std::size_t& result) noexcept {
    value = trim_ascii(value);
    if (value.empty()) return false;
    std::size_t parsed = 0;
    const auto conversion = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (conversion.ec != std::errc{} || conversion.ptr != value.data() + value.size()) {
        return false;
    }
    if (parsed > kMaximumBodyBytes) return false;
    result = parsed;
    return true;
}

bool parse_request(SOCKET socket, ParsedRequest& output,
                   unsigned int& status_code) noexcept {
    status_code = 400;
    std::string raw;
    try {
        raw.reserve(4096);
    } catch (...) {
        status_code = 500;
        return false;
    }

    std::array<char, 4096> buffer{};
    std::size_t delimiter = std::string::npos;
    while (delimiter == std::string::npos) {
        if (raw.size() >= kMaximumHeaderBytes) {
            status_code = 413;
            return false;
        }
        const int received = ::recv(
            socket, buffer.data(),
            static_cast<int>((std::min)(buffer.size(), kMaximumHeaderBytes - raw.size())),
            0);
        if (received == SOCKET_ERROR || received == 0) {
            status_code = ::WSAGetLastError() == WSAETIMEDOUT ? 408 : 400;
            return false;
        }
        try {
            raw.append(buffer.data(), static_cast<std::size_t>(received));
        } catch (...) {
            status_code = 500;
            return false;
        }
        delimiter = raw.find("\r\n\r\n");
    }

    if (delimiter + 4 > kMaximumHeaderBytes) {
        status_code = 413;
        return false;
    }

    const auto header_block = std::string_view(raw).substr(0, delimiter);
    const auto first_end = header_block.find("\r\n");
    if (first_end == std::string_view::npos) return false;

    const auto request_line = header_block.substr(0, first_end);
    const auto first_space = request_line.find(' ');
    if (first_space == std::string_view::npos) return false;
    const auto second_space = request_line.find(' ', first_space + 1);
    if (second_space == std::string_view::npos
        || request_line.find(' ', second_space + 1) != std::string_view::npos) return false;

    const auto method = request_line.substr(0, first_space);
    const auto target = request_line.substr(first_space + 1, second_space - first_space - 1);
    const auto version = request_line.substr(second_space + 1);
    if (method.empty() || method.size() > 16 || target.empty() || target.size() > 2048
        || version != "HTTP/1.1" || target.front() != '/') return false;
    for (const unsigned char ch : method) {
        if (ch < 'A' || ch > 'Z') return false;
    }
    if (target.find_first_of("\r\n#") != std::string_view::npos) return false;

    std::size_t content_length = 0;
    bool has_content_length = false;
    std::size_t offset = first_end + 2;
    try {
        output.request.method.assign(method);
        output.request.target.assign(target);
        while (offset < header_block.size()) {
            const auto line_end = header_block.find("\r\n", offset);
            const auto end = line_end == std::string_view::npos
                ? header_block.size() : line_end;
            const auto line = header_block.substr(offset, end - offset);
            if (line.empty() || line.front() == ' ' || line.front() == '\t') return false;

            const auto colon = line.find(':');
            if (colon == std::string_view::npos || colon == 0) return false;
            const auto name = line.substr(0, colon);
            for (const unsigned char ch : name) {
                if (!is_token_char(ch)) return false;
            }
            const auto value = trim_ascii(line.substr(colon + 1));
            if (value.find_first_of("\r\n") != std::string_view::npos) return false;

            std::string lowered;
            lowered.reserve(name.size());
            for (char ch : name) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                lowered.push_back(ch);
            }
            if (!output.headers.emplace(std::move(lowered), std::string(value)).second) {
                // Duplicate headers are rejected, including security-sensitive ones.
                return false;
            }

            if (line_end == std::string_view::npos) break;
            offset = line_end + 2;
        }
    } catch (...) {
        status_code = 500;
        return false;
    }

    if (output.headers.find("transfer-encoding") != output.headers.end()) return false;
    const auto length_it = output.headers.find("content-length");
    if (length_it != output.headers.end()) {
        has_content_length = parse_content_length(length_it->second, content_length);
        if (!has_content_length) {
            status_code = 413;
            return false;
        }
    }

    const std::size_t body_start = delimiter + 4;
    const std::size_t already_received = raw.size() - body_start;
    if (already_received > content_length) return false;
    const std::size_t target_size = body_start + content_length;
    if (target_size > kMaximumRequestBytes) {
        status_code = 413;
        return false;
    }

    while (raw.size() < target_size) {
        const auto remaining = target_size - raw.size();
        const int received = ::recv(
            socket, buffer.data(),
            static_cast<int>((std::min)(buffer.size(), remaining)), 0);
        if (received == SOCKET_ERROR || received == 0) {
            status_code = ::WSAGetLastError() == WSAETIMEDOUT ? 408 : 400;
            return false;
        }
        try {
            raw.append(buffer.data(), static_cast<std::size_t>(received));
        } catch (...) {
            status_code = 500;
            return false;
        }
    }

    try {
        output.request.body.assign(raw.data() + body_start, content_length);
        const auto origin = output.headers.find("origin");
        if (origin != output.headers.end()) output.origin = origin->second;
    } catch (...) {
        status_code = 500;
        return false;
    }
    status_code = 200;
    return true;
}

bool constant_time_equal(std::string_view left, std::string_view right) noexcept {
    const std::size_t maximum = (std::max)(left.size(), right.size());
    unsigned int difference = static_cast<unsigned int>(left.size() ^ right.size());
    for (std::size_t i = 0; i < maximum; ++i) {
        const unsigned char a = i < left.size() ? static_cast<unsigned char>(left[i]) : 0;
        const unsigned char b = i < right.size() ? static_cast<unsigned char>(right[i]) : 0;
        difference |= static_cast<unsigned int>(a ^ b);
    }
    return difference == 0;
}

std::string base64url_encode(const unsigned char* bytes, std::size_t size) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string result;
    result.reserve((size * 4 + 2) / 3);
    for (std::size_t offset = 0; offset < size; offset += 3) {
        const std::size_t remaining = size - offset;
        const std::uint32_t a = bytes[offset];
        const std::uint32_t b = remaining > 1 ? bytes[offset + 1] : 0;
        const std::uint32_t c = remaining > 2 ? bytes[offset + 2] : 0;
        const std::uint32_t value = (a << 16) | (b << 8) | c;
        result.push_back(alphabet[(value >> 18) & 0x3f]);
        result.push_back(alphabet[(value >> 12) & 0x3f]);
        if (remaining > 1) result.push_back(alphabet[(value >> 6) & 0x3f]);
        if (remaining > 2) result.push_back(alphabet[value & 0x3f]);
    }
    return result;
}

bool generate_token(std::string& output, unsigned long& error_code) noexcept {
    std::array<unsigned char, 32> random{};
    const NTSTATUS status = ::BCryptGenRandom(
        nullptr, random.data(), static_cast<ULONG>(random.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status != 0) {
        error_code = static_cast<unsigned long>(status);
        return false;
    }
    try {
        output = base64url_encode(random.data(), random.size());
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

const char* reason_phrase(unsigned int status) noexcept {
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 413: return "Content Too Large";
    case 415: return "Unsupported Media Type";
    case 422: return "Unprocessable Content";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "Internal Server Error";
    }
}

Response error_response(unsigned int status, std::string_view code,
                        std::string_view message) {
    Response response;
    response.status_code = status;
    response.body = "{\"success\":false,\"error\":{\"code\":\""
        + std::string(code) + "\",\"message\":\"" + std::string(message) + "\"}}";
    return response;
}

bool send_all(SOCKET socket, std::string_view data) noexcept {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto remaining = data.size() - offset;
        const int chunk = static_cast<int>((std::min)(
            remaining, static_cast<std::size_t>((std::numeric_limits<int>::max)())));
        const int sent = ::send(socket, data.data() + offset, chunk, 0);
        if (sent <= 0) return false;
        offset += static_cast<std::size_t>(sent);
    }
    return true;
}

bool send_response(SOCKET socket, const Response& response,
                   std::string_view origin, bool preflight) noexcept {
    try {
        std::string header;
        header.reserve(512);
        header += "HTTP/1.1 ";
        header += std::to_string(response.status_code);
        header += " ";
        header += reason_phrase(response.status_code);
        header += "\r\n";
        header += "Content-Type: application/json; charset=utf-8\r\n";
        header += "Content-Length: ";
        header += std::to_string(response.body.size());
        header += "\r\nConnection: close\r\nCache-Control: no-store\r\n";
        header += "X-Content-Type-Options: nosniff\r\n";
        if (!origin.empty()) {
            header += "Access-Control-Allow-Origin: ";
            header += origin;
            header += "\r\nVary: Origin\r\n";
        }
        if (preflight) {
            header += "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n";
            header += "Access-Control-Allow-Headers: Authorization, Content-Type\r\n";
            header += "Access-Control-Max-Age: 600\r\n";
        }
        header += "\r\n";
        return send_all(socket, header)
            && (response.body.empty() || send_all(socket, response.body));
    } catch (...) {
        return false;
    }
}

bool is_allowed_origin(std::string_view origin, bool allow_dev) noexcept {
    if (origin == kProductionOrigin) return true;
    return allow_dev && origin == kDevelopmentOrigin;
}

bool is_allowed_preflight_headers(std::string_view value) noexcept {
    std::size_t offset = 0;
    while (offset < value.size()) {
        const auto comma = value.find(',', offset);
        const auto end = comma == std::string_view::npos ? value.size() : comma;
        const auto item = trim_ascii(value.substr(offset, end - offset));
        if (!item.empty()
            && !ascii_equal_ci(item, "authorization")
            && !ascii_equal_ci(item, "content-type")) return false;
        if (comma == std::string_view::npos) break;
        offset = comma + 1;
    }
    return true;
}

bool valid_content_type(const std::unordered_map<std::string, std::string>& headers) noexcept {
    const auto found = headers.find("content-type");
    if (found == headers.end()) return false;
    const auto value = trim_ascii(found->second);
    const auto semicolon = value.find(';');
    const auto media_type = trim_ascii(value.substr(0, semicolon));
    return ascii_equal_ci(media_type, "application/json");
}

} // namespace

struct HttpService::Impl {
    RequestHandler handler;
    mutable std::mutex lifecycle_mutex;
    std::atomic<bool> is_running{false};
    std::atomic<bool> stopping{false};
    std::atomic<std::uint16_t> bound_port{0};

    WSADATA winsock_data{};
    bool winsock_started = false;
    SOCKET listen_socket = INVALID_SOCKET;
    std::string token;
    std::string expected_host;
    bool allow_dev_origin = false;

    std::thread listener_thread;
    std::vector<std::thread> workers;
    mutable std::mutex queue_mutex;
    std::condition_variable queue_condition;
    std::deque<SOCKET> pending;
    std::vector<SOCKET> active;

    StartResult start(RequestHandler request_handler, bool allow_dev) {
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex);
        StartResult result{};
        if (is_running.load() || winsock_started || listener_thread.joinable()
            || !workers.empty() || listen_socket != INVALID_SOCKET) {
            result.error_code = ERROR_ALREADY_INITIALIZED;
            result.error_message = "The Windows bridge HTTP service is already running.";
            return result;
        }
        if (!request_handler) {
            result.error_code = ERROR_INVALID_PARAMETER;
            result.error_message = "The Windows bridge request handler is missing.";
            return result;
        }

        const int startup = ::WSAStartup(MAKEWORD(2, 2), &winsock_data);
        if (startup != 0) {
            result.error_code = static_cast<unsigned long>(startup);
            result.error_message = "Winsock initialization failed.";
            return result;
        }
        winsock_started = true;

        listen_socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_socket == INVALID_SOCKET) {
            result.error_code = static_cast<unsigned long>(::WSAGetLastError());
            cleanup_failed_start();
            result.error_message = "Unable to create the loopback socket.";
            return result;
        }

        const BOOL exclusive = TRUE;
        if (::setsockopt(listen_socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
            reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == SOCKET_ERROR) {
            result.error_code = static_cast<unsigned long>(::WSAGetLastError());
            cleanup_failed_start();
            result.error_message = "Unable to reserve the loopback socket exclusively.";
            return result;
        }

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        if (::bind(listen_socket, reinterpret_cast<const sockaddr*>(&address),
                   sizeof(address)) == SOCKET_ERROR
            || ::listen(listen_socket, static_cast<int>(kWorkerCount + kQueueCapacity)) == SOCKET_ERROR) {
            result.error_code = static_cast<unsigned long>(::WSAGetLastError());
            cleanup_failed_start();
            result.error_message = "Unable to bind or listen on IPv4 loopback.";
            return result;
        }

        sockaddr_in bound{};
        int bound_length = sizeof(bound);
        if (::getsockname(listen_socket, reinterpret_cast<sockaddr*>(&bound),
                          &bound_length) == SOCKET_ERROR) {
            result.error_code = static_cast<unsigned long>(::WSAGetLastError());
            cleanup_failed_start();
            result.error_message = "Unable to determine the ephemeral HTTP port.";
            return result;
        }

        unsigned long random_error = ERROR_SUCCESS;
        if (!generate_token(token, random_error)) {
            result.error_code = random_error;
            cleanup_failed_start();
            result.error_message = "Unable to generate the HTTP bearer token.";
            return result;
        }

        try {
            const auto selected_port = ntohs(bound.sin_port);
            expected_host = "127.0.0.1:" + std::to_string(selected_port);
            handler = std::move(request_handler);
            allow_dev_origin = allow_dev;
            stopping.store(false);
            is_running.store(true);
            workers.reserve(kWorkerCount);
            active.reserve(kWorkerCount);
            for (std::size_t i = 0; i < kWorkerCount; ++i) {
                workers.emplace_back([this] { worker_loop(); });
            }
            listener_thread = std::thread([this] { listener_loop(); });

            result.success = true;
            result.port = selected_port;
            result.bearer_token = token;
            result.error_code = ERROR_SUCCESS;
            return result;
        } catch (...) {
            result.error_code = ERROR_NOT_ENOUGH_MEMORY;
            result.error_message = "Unable to create the bounded HTTP service threads.";
            stopping.store(true);
            queue_condition.notify_all();
            for (auto& worker : workers) if (worker.joinable()) worker.join();
            workers.clear();
            cleanup_failed_start();
            return result;
        }
    }

    void cleanup_failed_start() noexcept {
        if (listen_socket != INVALID_SOCKET) {
            ::shutdown(listen_socket, SD_BOTH);
            ::closesocket(listen_socket);
            listen_socket = INVALID_SOCKET;
        }
        if (winsock_started) {
            ::WSACleanup();
            winsock_started = false;
        }
        token.clear();
        expected_host.clear();
        bound_port.store(0);
        is_running.store(false);
        stopping.store(false);
    }

    void listener_loop() noexcept {
        while (!stopping.load()) {
            fd_set read_set;
            FD_ZERO(&read_set);
            FD_SET(listen_socket, &read_set);
            timeval timeout{};
            timeout.tv_sec = 0;
            timeout.tv_usec = static_cast<long>(kListenerPollMs) * 1000L;
            const int ready = ::select(0, &read_set, nullptr, nullptr, &timeout);
            if (stopping.load()) break;
            if (ready == SOCKET_ERROR) {
                stopping.store(true);
                is_running.store(false);
                queue_condition.notify_all();
                break;
            }
            if (ready == 0 || !FD_ISSET(listen_socket, &read_set)) continue;

            sockaddr_in peer{};
            int peer_length = sizeof(peer);
            SOCKET accepted = ::accept(
                listen_socket, reinterpret_cast<sockaddr*>(&peer), &peer_length);
            if (accepted == INVALID_SOCKET) {
                if (stopping.load()) break;
                continue;
            }

            DWORD timeout_ms = kSocketTimeoutMs;
            ::setsockopt(accepted, SOL_SOCKET, SO_RCVTIMEO,
                reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
            ::setsockopt(accepted, SOL_SOCKET, SO_SNDTIMEO,
                reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

            bool queued = false;
            {
                std::lock_guard<std::mutex> lock(queue_mutex);
                if (!stopping.load() && pending.size() < kQueueCapacity) {
                    try {
                        pending.push_back(accepted);
                        queued = true;
                    } catch (...) {
                        queued = false;
                    }
                }
            }
            if (queued) {
                queue_condition.notify_one();
            } else {
                ::shutdown(accepted, SD_BOTH);
                ::closesocket(accepted);
            }
        }
        is_running.store(false);
        queue_condition.notify_all();
    }

    void worker_loop() noexcept {
        for (;;) {
            SOCKET client = INVALID_SOCKET;
            {
                std::unique_lock<std::mutex> lock(queue_mutex);
                queue_condition.wait(lock, [this] {
                    return stopping.load() || !pending.empty();
                });
                if (pending.empty()) {
                    if (stopping.load()) return;
                    continue;
                }
                client = pending.front();
                pending.pop_front();
                try {
                    active.push_back(client);
                } catch (...) {
                    ::shutdown(client, SD_BOTH);
                    ::closesocket(client);
                    continue;
                }
            }

            process_client(client);

            {
                std::lock_guard<std::mutex> lock(queue_mutex);
                const auto found = std::find(active.begin(), active.end(), client);
                if (found != active.end()) active.erase(found);
            }
            ::shutdown(client, SD_BOTH);
            ::closesocket(client);
        }
    }

    void process_client(SOCKET client) noexcept {
        ParsedRequest parsed{};
        unsigned int parse_status = 400;
        if (!parse_request(client, parsed, parse_status)) {
            const auto response = error_response(
                parse_status, parse_status == 413 ? "REQUEST_TOO_LARGE" : "INVALID_HTTP_REQUEST",
                parse_status == 413 ? "The HTTP request exceeds the configured size limit."
                                    : "The HTTP request is malformed or incomplete.");
            (void)send_response(client, response, {}, false);
            return;
        }

        const auto host = parsed.headers.find("host");
        if (host == parsed.headers.end() || host->second != expected_host) {
            (void)send_response(client,
                error_response(403, "INVALID_HOST", "The request Host is not the active loopback endpoint."),
                {}, false);
            return;
        }

        if (!parsed.origin.empty() && !is_allowed_origin(parsed.origin, allow_dev_origin)) {
            (void)send_response(client,
                error_response(403, "ORIGIN_NOT_ALLOWED", "The request origin is not allowed."),
                {}, false);
            return;
        }

        if (parsed.request.method == "OPTIONS") {
            const auto request_method = parsed.headers.find("access-control-request-method");
            const auto request_headers = parsed.headers.find("access-control-request-headers");
            if (parsed.origin.empty() || request_method == parsed.headers.end()
                || (request_method->second != "GET" && request_method->second != "POST")
                || (request_headers != parsed.headers.end()
                    && !is_allowed_preflight_headers(request_headers->second))) {
                (void)send_response(client,
                    error_response(403, "PREFLIGHT_NOT_ALLOWED", "The requested CORS preflight is not allowed."),
                    parsed.origin, false);
                return;
            }
            (void)send_response(client, Response{204, ""}, parsed.origin, true);
            return;
        }

        const auto authorization = parsed.headers.find("authorization");
        if (authorization == parsed.headers.end()
            || authorization->second.size() < 8
            || authorization->second.compare(0, 7, "Bearer ") != 0
            || !constant_time_equal(
                std::string_view(authorization->second).substr(7), token)) {
            (void)send_response(client,
                error_response(401, "UNAUTHORIZED", "A valid bridge bearer token is required."),
                parsed.origin, false);
            return;
        }

        if (parsed.request.method != "GET" && parsed.request.method != "POST") {
            (void)send_response(client,
                error_response(405, "METHOD_NOT_ALLOWED", "The HTTP method is not supported."),
                parsed.origin, false);
            return;
        }
        if (parsed.request.method == "POST" && !valid_content_type(parsed.headers)) {
            (void)send_response(client,
                error_response(415, "CONTENT_TYPE_NOT_SUPPORTED", "POST requests must use application/json."),
                parsed.origin, false);
            return;
        }

        Response response{};
        const auto handler_started = std::chrono::steady_clock::now();
        try {
            response = handler(parsed.request);
        } catch (...) {
            response = error_response(500, "INTERNAL_ERROR", "The Windows bridge request handler failed.");
        }
        const auto handler_elapsed = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - handler_started).count());
        const auto win32_error = response_win32_error(response.body);
        const bool taskbar_failure = response_reports_taskbar_failure(response.body);
        if (response.status_code >= 500 || win32_error != ERROR_SUCCESS
            || taskbar_failure || handler_elapsed >= kSlowHandlerLogThresholdMs) {
            try {
                const auto method = widen_ascii(parsed.request.method);
                const auto endpoint = widen_ascii(parsed.request.target);
                const std::wstring operation = method + L" " + endpoint;
                std::wstring details = L"httpStatus=" + std::to_wstring(response.status_code)
                    + L"; handlerDurationMs=" + std::to_wstring(handler_elapsed);
                if (win32_error != ERROR_SUCCESS) {
                    details += L"; win32Error=" + std::to_wstring(win32_error);
                }
                if (taskbar_failure) details += L"; taskbarState=failed-or-unsupported";
                craybridge::windows::event_log::report(
                    response.status_code >= 500 || win32_error != ERROR_SUCCESS
                        ? craybridge::windows::event_log::Level::Error
                        : craybridge::windows::event_log::Level::Warning,
                    L"HttpService", operation,
                    win32_error,
                    win32_error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(win32_error),
                    0, details);
            } catch (...) {
                ::OutputDebugStringW(L"CrayonShell Windows Bridge: HTTP request diagnostic formatting failed.\n");
            }
        }
        (void)send_response(client, response, parsed.origin, false);
    }

    void stop() noexcept {
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex);
        if (!winsock_started && listen_socket == INVALID_SOCKET
            && !listener_thread.joinable() && workers.empty()) return;

        stopping.store(true);
        queue_condition.notify_all();

        if (listener_thread.joinable()) listener_thread.join();

        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            for (const SOCKET socket : pending) {
                ::shutdown(socket, SD_BOTH);
                ::closesocket(socket);
            }
            pending.clear();
            for (const SOCKET socket : active) ::shutdown(socket, SD_BOTH);
        }
        queue_condition.notify_all();

        for (auto& worker : workers) if (worker.joinable()) worker.join();
        workers.clear();

        if (listen_socket != INVALID_SOCKET) {
            ::shutdown(listen_socket, SD_BOTH);
            ::closesocket(listen_socket);
            listen_socket = INVALID_SOCKET;
        }
        if (winsock_started) {
            ::WSACleanup();
            winsock_started = false;
        }
        {
            std::lock_guard<std::mutex> lock(queue_mutex);
            pending.clear();
            active.clear();
        }
        token.clear();
        expected_host.clear();
        handler = {};
        bound_port.store(0);
        is_running.store(false);
        stopping.store(false);
    }
};

HttpService::HttpService()
    : impl_(std::make_unique<Impl>()) {}

HttpService::~HttpService() {
    stop();
}

StartResult HttpService::start(RequestHandler handler, bool allow_vite_dev_origin) {
    if (!impl_) return {};
    auto result = impl_->start(std::move(handler), allow_vite_dev_origin);
    if (result.success) impl_->bound_port.store(result.port);
    return result;
}

void HttpService::stop() noexcept {
    if (impl_) impl_->stop();
}

bool HttpService::running() const noexcept {
    return impl_ && impl_->is_running.load();
}

std::uint16_t HttpService::port() const noexcept {
    return impl_ ? impl_->bound_port.load() : 0;
}

std::string HttpService::bearer_token() const {
    if (!impl_) return {};
    std::lock_guard<std::mutex> lock(impl_->lifecycle_mutex);
    return impl_->token;
}

} // namespace craybridge::windows::http
