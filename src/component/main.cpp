#include <SDK/foobar2000.h>

#include "agent_process.h"
#include "http_service.h"
#include "service_descriptor.h"
#include "../shared/color_value.h"
#include "../shared/version.h"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

DECLARE_COMPONENT_VERSION(
    "CrayonShell Windows Integration Bridge",
    CRAYONSHELL_WINDOWS_BRIDGE_VERSION,
    "Dedicated Windows 11 accent color and taskbar tint integration for CrayonShell."
);

VALIDATE_COMPONENT_FILENAME("foo_crayonshell_windows_bridge.dll");

namespace craybridge::windows {
namespace {

std::filesystem::path get_profile_root_path() {
    pfc::string8 profile_path;
    filesystem::g_get_display_path(core_api::get_profile_path(), profile_path);
    const char* utf8_path = profile_path.get_ptr();
    if (!utf8_path || *utf8_path == '\0') return {};

    std::string native_path(utf8_path);
    if (native_path.rfind("file://", 0) == 0) {
        native_path.erase(0, 7);
        const bool drive_root = native_path.size() >= 3
            && native_path[0] == '/'
            && ((native_path[1] >= 'A' && native_path[1] <= 'Z')
                || (native_path[1] >= 'a' && native_path[1] <= 'z'))
            && native_path[2] == ':';
        if (drive_root) native_path.erase(0, 1);
    }
    for (char& ch : native_path) if (ch == '/') ch = '\\';

    const auto wide = pfc::stringcvt::string_wide_from_utf8(native_path.c_str());
    if (!wide.get_ptr() || *wide.get_ptr() == L'\0') return {};
    return std::filesystem::path(wide.get_ptr());
}

std::filesystem::path get_component_directory() {
    static int module_anchor = 0;
    HMODULE module = nullptr;
    if (!::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&module_anchor), &module)) {
        return {};
    }

    std::wstring path(32768, L'\0');
    const DWORD length = ::GetModuleFileNameW(
        module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}

std::string error_json(std::string_view code, std::string_view message) {
    return "{\"success\":false,\"error\":{\"code\":\""
        + std::string(code) + "\",\"message\":\"" + std::string(message) + "\"}}";
}

const char* accent_result_name(ipc::AccentResultCode result) noexcept {
    switch (result) {
    case ipc::AccentResultCode::Success: return "success";
    case ipc::AccentResultCode::Unsupported: return "unsupported";
    case ipc::AccentResultCode::RegistryReadFailed: return "registry-read-failed";
    case ipc::AccentResultCode::RegistryWriteFailed: return "registry-write-failed";
    case ipc::AccentResultCode::ReadbackMismatch: return "readback-mismatch";
    case ipc::AccentResultCode::NotificationFailed: return "notification-failed";
    case ipc::AccentResultCode::RestoreFailed: return "restore-failed";
    case ipc::AccentResultCode::EffectiveStateUnavailable: return "effective-state-unavailable";
    case ipc::AccentResultCode::EffectiveStateMismatch: return "effective-state-mismatch";
    default: return "unknown";
    }
}

bool parse_accent_body(std::string_view body, RgbColor& color) noexcept {
    constexpr std::string_view prefix = "{\"color\":\"";
    constexpr std::string_view suffix = "\"}";
    if (body.size() != prefix.size() + 7 + suffix.size()
        || body.substr(0, prefix.size()) != prefix
        || body.substr(body.size() - suffix.size()) != suffix) {
        return false;
    }

    std::wstring wide;
    try {
        wide.reserve(7);
        for (const char ch : body.substr(prefix.size(), 7)) {
            wide.push_back(static_cast<unsigned char>(ch));
        }
    } catch (...) {
        return false;
    }
    return parse_rgb_hex(wide, color);
}

http::Response handle_request(
    const http::Request& request,
    AgentProcess& agent) {
    if (request.method == "GET" && request.target == "/api/v1/system/health") {
        const bool agent_connected = agent.connected();
        return {
            200,
            std::string("{\"success\":true,\"service\":\"crayonshell-windows\",")
                + "\"protocolVersion\":1,\"agentConnected\":"
                + (agent_connected ? "true" : "false") + "}"
        };
    }

    if (request.method == "GET" && request.target == "/api/v1/agent/health") {
        unsigned long error = ERROR_SUCCESS;
        if (!agent.ping(error)) {
            return {503, error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper is not connected or did not answer the IPC request.")};
        }
        return {200, "{\"success\":true,\"agent\":\"connected\",\"protocolVersion\":1}"};
    }

    if (request.method == "POST" && request.target == "/api/v1/agent/ping") {
        if (!request.body.empty() && request.body != "{}") {
            return {400, error_json(
                "INVALID_REQUEST_BODY",
                "The ping endpoint accepts an empty JSON object only.")};
        }
        unsigned long error = ERROR_SUCCESS;
        if (!agent.ping(error)) {
            return {503, error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper is not connected or did not answer the IPC request.")};
        }
        return {200, "{\"success\":true,\"agent\":\"pong\"}"};
    }

    if (request.method == "GET" && request.target == "/api/v1/accent/capabilities") {
        ipc::AccentCapabilitiesPayload capabilities{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.query_accent_capabilities(capabilities, error)) {
            return {503, error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper could not return Accent Color capabilities.")};
        }
        const bool supported =
            (capabilities.flags & ipc::kAccentCapabilitySupported) != 0;
        const bool registry_access =
            (capabilities.flags & ipc::kAccentCapabilityRegistryAccess) != 0;
        const bool palette_available =
            (capabilities.flags & ipc::kAccentCapabilityPaletteAvailable) != 0;
        const bool dwm_query_available =
            (capabilities.flags & ipc::kAccentCapabilityDwmQueryAvailable) != 0;
        const std::string provider = capabilities.provider
            == ipc::kAccentProviderWindows11RegistryV1
            ? "windows11-registry-v1" : "none";
        return {
            200,
            std::string("{\"success\":true,\"supported\":")
                + (supported ? "true" : "false")
                + ",\"provider\":\"" + provider
                + "\",\"windows\":{\"major\":" + std::to_string(capabilities.windows_major)
                + ",\"minor\":" + std::to_string(capabilities.windows_minor)
                + ",\"build\":" + std::to_string(capabilities.windows_build)
                + "},\"registryAccess\":" + (registry_access ? "true" : "false")
                + ",\"dwmQueryAvailable\":" + (dwm_query_available ? "true" : "false")
                + ",\"paletteAvailable\":" + (palette_available ? "true" : "false")
                + "}"
        };
    }

    if (request.method == "POST" && request.target == "/api/v1/accent/apply") {
        RgbColor color{};
        if (!parse_accent_body(request.body, color)) {
            return {400, error_json(
                "INVALID_ACCENT_COLOR",
                "Expected JSON with a single #RRGGBB color property.")};
        }

        ipc::AccentResultPayload result{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.apply_accent(color, result, error)) {
            return {503, error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not complete the Accent Color request.")};
        }
        if (result.result != ipc::AccentResultCode::Success) {
            const unsigned int status =
                result.result == ipc::AccentResultCode::Unsupported ? 409 : 503;
            return {
                status,
                std::string("{\"success\":false,\"status\":\"")
                    + accent_result_name(result.result)
                    + "\",\"win32Error\":" + std::to_string(result.win32_error)
                    + ",\"windowsBuild\":" + std::to_string(result.windows_build)
                    + ",\"appliedRgb\":" + std::to_string(result.applied_rgb)
                    + ",\"effectiveRgb\":" + std::to_string(result.effective_rgb) + "}"
            };
        }

        return {
            200,
            std::string("{\"success\":true,\"status\":\"applied\",")
                + "\"appliedRgb\":" + std::to_string(result.applied_rgb)
                + ",\"windowsBuild\":" + std::to_string(result.windows_build)
                + ",\"effectiveRgb\":" + std::to_string(result.effective_rgb)
                + ",\"effectiveStateVerified\":"
                + ((result.flags & ipc::kAccentResultEffectiveStateVerified) ? "true" : "false")
                + ",\"readbackVerified\":"
                + ((result.flags & ipc::kAccentResultReadbackVerified) ? "true" : "false")
                + ",\"notificationSent\":"
                + ((result.flags & ipc::kAccentResultNotificationSent) ? "true" : "false")
                + "}"
        };
    }

    if (request.method == "POST" && request.target == "/api/v1/accent/restore") {
        if (!request.body.empty() && request.body != "{}") {
            return {400, error_json(
                "INVALID_REQUEST_BODY",
                "The restore endpoint accepts an empty JSON object only.")};
        }

        ipc::AccentResultPayload result{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.restore_accent(result, error)) {
            return {503, error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not complete the Accent Color restore request.")};
        }
        if (result.result != ipc::AccentResultCode::Success) {
            return {
                503,
                std::string("{\"success\":false,\"status\":\"")
                    + accent_result_name(result.result)
                    + "\",\"win32Error\":" + std::to_string(result.win32_error) + "}"
            };
        }
        return {200, "{\"success\":true,\"status\":\"restored\"}"};
    }

    return {404, error_json("NOT_FOUND", "The requested Windows bridge endpoint does not exist.")};
}

} // namespace

class WindowsBridgeRuntime : public initquit {
public:
    void on_init() override {
        shutting_down_.store(false);

        // Resolve the foobar2000 profile while on its SDK callback thread.
        // Process, HTTP, registry, IPC and notification operations run elsewhere.
        const auto profile_root = get_profile_root_path();
        if (profile_root.empty()) {
            OutputDebugStringA(
                "foo_crayonshell_windows_bridge: profile path could not be resolved.\n");
            return;
        }

        try {
            runtime_thread_ = std::thread([this, profile_root] {
                runtime_loop(profile_root);
            });
        } catch (...) {
            OutputDebugStringA(
                "foo_crayonshell_windows_bridge: runtime worker could not be created.\n");
        }
    }

    void on_quit() override {
        shutting_down_.store(true);
        condition_.notify_all();
        if (runtime_thread_.joinable()) runtime_thread_.join();
    }

private:
    void runtime_loop(const std::filesystem::path& profile_root) noexcept {
        AgentProcess agent;
        http::HttpService service;
        ServiceDescriptor descriptor(profile_root);

        const auto component_directory = get_component_directory();
        const auto helper_path = component_directory.empty()
            ? std::filesystem::path{}
            : component_directory / L"tools" / L"CrayonShell.WindowsAgent.exe";

        unsigned long agent_error = ERROR_SUCCESS;
        if (helper_path.empty() || !agent.start(helper_path, agent_error)) {
            OutputDebugStringA(
                "foo_crayonshell_windows_bridge: Windows helper is unavailable; "
                "HTTP health endpoints will report agentDisconnected.\n");
        }

        if (shutting_down_.load()) {
            agent.stop();
            return;
        }

        auto started = service.start(
            [&agent](const http::Request& request) {
                return handle_request(request, agent);
            },
            true);
        if (!started.success) {
            OutputDebugStringA(
                "foo_crayonshell_windows_bridge: local HTTP service startup failed.\n");
            agent.stop();
            return;
        }

        unsigned long descriptor_error = ERROR_SUCCESS;
        if (!descriptor.publish(started.port, started.bearer_token, descriptor_error)) {
            OutputDebugStringA(
                "foo_crayonshell_windows_bridge: service descriptor publication failed.\n");
            service.stop();
            agent.stop();
            return;
        }

        std::unique_lock<std::mutex> lock(mutex_);
        while (!condition_.wait_for(
            lock, std::chrono::hours(6), [this] { return shutting_down_.load(); })) {
            lock.unlock();
            unsigned long refresh_error = ERROR_SUCCESS;
            if (!descriptor.publish(started.port, started.bearer_token, refresh_error)) {
                OutputDebugStringA(
                    "foo_crayonshell_windows_bridge: service descriptor refresh failed.\n");
            }
            lock.lock();
        }
        lock.unlock();

        descriptor.remove_if_owned();
        service.stop();
        agent.stop();
    }

    std::atomic<bool> shutting_down_{false};
    std::thread runtime_thread_;
    std::mutex mutex_;
    std::condition_variable condition_;
};

} // namespace craybridge::windows

static initquit_factory_t<craybridge::windows::WindowsBridgeRuntime>
    g_windows_bridge_runtime_factory;
