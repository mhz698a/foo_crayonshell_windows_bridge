#include <SDK/foobar2000.h>

#include "agent_process.h"
#include "http_service.h"
#include "service_descriptor.h"
#include "../shared/color_value.h"
#include "../shared/http_payload.h"
#include "../shared/event_log.h"
#include "../shared/version.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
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

std::string agent_error_json(
    std::string_view code,
    std::string_view message,
    unsigned long win32_error) {
    return "{\"success\":false,\"error\":{\"code\":\""
        + std::string(code) + "\",\"message\":\""
        + std::string(message) + "\",\"win32Error\":"
        + std::to_string(win32_error) + "}}";
}

std::string agent_health_error_json(
    std::string_view code,
    std::string_view message,
    unsigned long win32_error,
    unsigned long start_error,
    DWORD process_id) {
    return "{\"success\":false,\"error\":{\"code\":\""
        + std::string(code) + "\",\"message\":\""
        + std::string(message) + "\",\"win32Error\":"
        + std::to_string(win32_error) + "},\"agentStartError\":"
        + std::to_string(start_error) + ",\"agentProcessId\":"
        + std::to_string(process_id) + "}";
}


std::atomic<std::uint64_t> g_bridge_operation_sequence{0};

std::string bridge_operation_trace_json(
    std::string_view operation,
    DWORD agent_process_id,
    std::uint64_t elapsed_ms) {
    const auto operation_id = ++g_bridge_operation_sequence;
    return "{\"operationId\":" + std::to_string(operation_id)
        + ",\"operation\":\"" + std::string(operation)
        + "\",\"agentProcessId\":" + std::to_string(agent_process_id)
        + ",\"agentIpcDurationMs\":" + std::to_string(elapsed_ms) + "}";
}

std::string append_bridge_trace(std::string body, std::string_view trace) {
    if (!body.empty() && body.back() == '}') body.pop_back();
    body += ",\"bridgeTrace\":";
    body += trace;
    body += '}';
    return body;
}

std::string accent_diagnostics_json(const ipc::AccentDiagnosticsPayload& value) {
    const auto notification_result_name = [](std::uint32_t code) {
        switch (code) {
        case 1u: return "dispatched";
        case 2u: return "failed";
        case 3u: return "not-found";
        default: return "not-run";
        }
    };
    return std::string("{\"success\":true,\"workerRunning\":")
        + (value.worker_running ? "true" : "false")
        + ",\"notificationPending\":"
        + (value.notification_pending ? "true" : "false")
        + ",\"latestGeneration\":" + std::to_string(value.latest_generation)
        + ",\"completedGeneration\":" + std::to_string(value.completed_generation)
        + ",\"requestedRgb\":"
        + (value.requested_rgb_valid ? std::to_string(value.requested_rgb) : "null")
        + ",\"completedRgb\":"
        + (value.completed_rgb_valid ? std::to_string(value.completed_rgb) : "null")
        + ",\"settingsNotification\":\""
        + notification_result_name(value.settings_notification_result)
        + "\",\"themeNotification\":\""
        + notification_result_name(value.theme_notification_result)
        + "\",\"startMenuHostRefreshAttempted\":"
        + (value.start_menu_host_refresh_attempted ? "true" : "false")
        + ",\"startMenuHostRefreshFound\":"
        + (value.start_menu_host_refresh_found ? "true" : "false")
        + ",\"immersiveColorPolicyRefresh\":\""
        + (value.immersive_color_policy_refresh_result == 1u ? "invoked"
            : value.immersive_color_policy_refresh_result == 2u ? "unavailable"
            : "not-run")
        + "\",\"immersiveColorPolicyRefreshWin32Error\":"
        + std::to_string(value.immersive_color_policy_refresh_error)
        + ",\"taskbarWindowFound\":"
        + (value.taskbar_window_found ? "true" : "false")
        + ",\"taskbarWindowProcessId\":"
        + (value.taskbar_window_process_id
            ? std::to_string(value.taskbar_window_process_id) : "null")
        + ",\"taskbarSettingsNotification\":\""
        + notification_result_name(value.taskbar_settings_notification_result)
        + "\",\"win32Error\":" + std::to_string(value.last_win32_error) + "}";
}


const char* accent_diagnostic_stage_name(std::uint32_t stage) noexcept {
    using ipc::AccentDiagnosticStage;
    switch (static_cast<AccentDiagnosticStage>(stage)) {
    case AccentDiagnosticStage::Preflight: return "preflight";
    case AccentDiagnosticStage::CapabilityCheck: return "capability-check";
    case AccentDiagnosticStage::JournalLoad: return "journal-load";
    case AccentDiagnosticStage::JournalValidation: return "journal-validation";
    case AccentDiagnosticStage::BaselineRead: return "baseline-read";
    case AccentDiagnosticStage::OwnershipCheck: return "ownership-check";
    case AccentDiagnosticStage::JournalSave: return "journal-save";
    case AccentDiagnosticStage::JournalExpectedSave: return "journal-expected-save";
    case AccentDiagnosticStage::RegistryWrite: return "registry-write";
    case AccentDiagnosticStage::RegistryReadback: return "registry-readback";
    case AccentDiagnosticStage::FinalReadback: return "final-readback";
    case AccentDiagnosticStage::NotificationQueue: return "notification-queue";
    case AccentDiagnosticStage::EffectiveColorRead: return "effective-color-read";
    case AccentDiagnosticStage::Rollback: return "rollback";
    case AccentDiagnosticStage::RestoreJournal: return "restore-journal";
    case AccentDiagnosticStage::OperationCompleted: return "operation-completed";
    default: return "unknown";
    }
}

const char* accent_diagnostic_status_name(std::uint32_t status) noexcept {
    using ipc::AccentDiagnosticStatus;
    switch (static_cast<AccentDiagnosticStatus>(status)) {
    case AccentDiagnosticStatus::Succeeded: return "succeeded";
    case AccentDiagnosticStatus::Failed: return "failed";
    case AccentDiagnosticStatus::Skipped: return "skipped";
    default: return "not-run";
    }
}

const char* accent_diagnostic_target_name(std::uint32_t target) noexcept {
    switch (target) {
    case 0u: return "HKCU\\Software\\Microsoft\\Windows\\DWM\\AccentColor";
    case 1u: return "HKCU\\Software\\Microsoft\\Windows\\DWM\\ColorizationColor";
    case 2u: return "HKCU\\Software\\Microsoft\\Windows\\DWM\\ColorizationAfterglow";
    case 3u: return "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent\\AccentColorMenu";
    case 4u: return "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent\\StartColorMenu";
    case 5u: return "HKCU\\Control Panel\\Desktop\\AutoColorization";
    case 6u: return "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize\\ColorPrevalence";
    case 7u: return "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent\\AccentPalette";
    default: return "";
    }
}

std::string accent_diagnostic_value_json(
    std::uint32_t exists,
    std::uint32_t type,
    std::uint32_t size,
    std::uint32_t dword,
    const char* hex) {
    return std::string("{\"exists\":") + (exists ? "true" : "false")
        + ",\"type\":" + std::to_string(type)
        + ",\"size\":" + std::to_string(size)
        + ",\"dword\":"
        + ((exists && type == REG_DWORD && size == sizeof(std::uint32_t))
            ? std::to_string(dword) : "null")
        + ",\"hex\":\"" + (hex ? hex : "") + "\"}";
}

std::string accent_operation_trace_json(const ipc::AccentResultPayload& result) {
    const auto step_count = (std::min)(
        result.diagnostic_step_count, ipc::kAccentDiagnosticStepCapacity);
    std::string output = "{\"stepCount\":" + std::to_string(step_count)
        + ",\"steps\":[";
    for (std::uint32_t index = 0; index < step_count; ++index) {
        if (index != 0) output.push_back(',');
        const auto& step = result.diagnostic_steps[index];
        output += "{\"stage\":\"";
        output += accent_diagnostic_stage_name(step.stage);
        output += "\",\"target\":";
        if (step.target_index == ipc::kAccentDiagnosticNoTarget) {
            output += "null";
        } else {
            output += "\"";
            const char* target_path = accent_diagnostic_target_name(step.target_index);
            for (const char* character = target_path; *character != '\0'; ++character) {
                if (*character == '\\') output += "\\\\";
                else output.push_back(*character);
            }
            output += "\"";
        }
        output += ",\"targetIndex\":";
        output += step.target_index == ipc::kAccentDiagnosticNoTarget
            ? "null" : std::to_string(step.target_index);
        output += ",\"status\":\"";
        output += accent_diagnostic_status_name(step.status);
        output += "\",\"win32Error\":" + std::to_string(step.win32_error)
            + ",\"elapsedMs\":" + std::to_string(step.elapsed_ms)
            + ",\"expected\":"
            + accent_diagnostic_value_json(step.expected_exists, step.expected_type,
                step.expected_size, step.expected_dword, step.expected_hex)
            + ",\"actual\":"
            + accent_diagnostic_value_json(step.actual_exists, step.actual_type,
                step.actual_size, step.actual_dword, step.actual_hex) + "}";
    }
    output += "]}";
    return output;
}

std::string append_accent_operation_trace(
    std::string body,
    const ipc::AccentResultPayload& result) {
    if (!body.empty() && body.back() == '}') body.pop_back();
    body += ",\"operationTrace\":";
    body += accent_operation_trace_json(result);
    body += '}';
    return body;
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


const char* taskbar_state_name(ipc::TaskbarTintState state) noexcept {
    switch (state) {
    case ipc::TaskbarTintState::Disabled: return "disabled";
    case ipc::TaskbarTintState::Unsupported: return "unsupported";
    case ipc::TaskbarTintState::ExplorerUnavailable: return "explorer-unavailable";
    case ipc::TaskbarTintState::ExternalConflict: return "external-conflict";
    case ipc::TaskbarTintState::Injecting: return "injecting";
    case ipc::TaskbarTintState::WaitingForTaskbar: return "waiting-for-taskbar";
    case ipc::TaskbarTintState::Applied: return "applied";
    case ipc::TaskbarTintState::Restoring: return "restoring";
    case ipc::TaskbarTintState::Error: return "error";
    default: return "unknown";
    }
}

std::string taskbar_status_json(const ipc::TaskbarStatusPayload& status) {
    char color[8]{};
    std::snprintf(color, sizeof(color), "#%06X",
        static_cast<unsigned int>(status.applied_rgb & 0x00ffffffu));
    const bool success = status.state != ipc::TaskbarTintState::Unsupported
        && status.state != ipc::TaskbarTintState::ExternalConflict
        && status.state != ipc::TaskbarTintState::Error;
    return std::string("{\"success\":") + (success ? "true" : "false")
        + ",\"state\":\""
        + taskbar_state_name(status.state)
        + "\",\"win32Error\":" + std::to_string(status.win32_error)
        + ",\"explorerPid\":" + std::to_string(status.explorer_pid)
        + ",\"requestedColor\":\"" + color
        + "\",\"alpha\":" + std::to_string(status.alpha)
        + ",\"taskbarCount\":" + std::to_string(status.taskbar_count)
        + ",\"jobId\":" + std::to_string(status.job_id) + "}";
}



const char* wallpaper_state_name(ipc::WallpaperState state) noexcept {
    switch (state) {
    case ipc::WallpaperState::Unknown: return "unknown";
    case ipc::WallpaperState::ImageApplied: return "image-applied";
    case ipc::WallpaperState::SolidColorApplied: return "solid-color-applied";
    case ipc::WallpaperState::Restored: return "restored";
    case ipc::WallpaperState::Unsupported: return "unsupported";
    case ipc::WallpaperState::ExternalChangesPreserved: return "external-changes-preserved";
    case ipc::WallpaperState::Error: return "error";
    default: return "unknown";
    }
}

std::string wallpaper_status_json(const ipc::WallpaperStatusPayload& status) {
    char color[8]{};
    std::snprintf(color, sizeof(color), "#%06X",
        static_cast<unsigned int>(status.color_rgb & 0x00ffffffu));
    const bool success = status.state != ipc::WallpaperState::Unsupported
        && status.state != ipc::WallpaperState::Error;
    const bool external_changes =
        (status.flags & ipc::kWallpaperStatusExternalChangesPreserved) != 0;
    return std::string(R"json({"success":)json") + (success ? "true" : "false")
        + R"json(,"state":")json" + wallpaper_state_name(status.state)
        + R"json(","hresult":)json" + std::to_string(status.hresult)
        + R"json(,"win32Error":)json" + std::to_string(status.win32_error)
        + R"json(,"monitorCount":)json" + std::to_string(status.monitor_count)
        + R"json(,"color":")json" + color
        + R"json(","externalChangesPreserved":)json"
        + (external_changes ? "true" : "false") + "}";
}

const char* appearance_mode_name(ipc::AppearanceMode mode) noexcept {
    switch (mode) {
    case ipc::AppearanceMode::Dark: return "dark";
    case ipc::AppearanceMode::Light: return "light";
    case ipc::AppearanceMode::Mixed: return "mixed";
    default: return "unknown";
    }
}

const char* appearance_state_name(ipc::AppearanceState state) noexcept {
    switch (state) {
    case ipc::AppearanceState::Unknown: return "unknown";
    case ipc::AppearanceState::Restored: return "restored";
    case ipc::AppearanceState::DarkApplied: return "dark-applied";
    case ipc::AppearanceState::LightApplied: return "light-applied";
    case ipc::AppearanceState::OwnershipConflict: return "ownership-conflict";
    case ipc::AppearanceState::RecoveryPending: return "recovery-pending";
    case ipc::AppearanceState::Unsupported: return "unsupported";
    case ipc::AppearanceState::Error: return "error";
    default: return "unknown";
    }
}

const char* appearance_result_name(ipc::AppearanceResultCode result) noexcept {
    switch (result) {
    case ipc::AppearanceResultCode::Success: return "success";
    case ipc::AppearanceResultCode::Unsupported: return "unsupported";
    case ipc::AppearanceResultCode::RegistryReadFailed: return "registry-read-failed";
    case ipc::AppearanceResultCode::RegistryWriteFailed: return "registry-write-failed";
    case ipc::AppearanceResultCode::ReadbackMismatch: return "readback-mismatch";
    case ipc::AppearanceResultCode::NotificationFailed: return "notification-failed";
    case ipc::AppearanceResultCode::RestoreFailed: return "restore-failed";
    case ipc::AppearanceResultCode::OwnershipConflict: return "ownership-conflict";
    case ipc::AppearanceResultCode::RecoveryPending: return "recovery-pending";
    case ipc::AppearanceResultCode::JournalFailure: return "journal-failure";
    case ipc::AppearanceResultCode::JournalCorrupt: return "journal-corrupt";
    default: return "unknown";
    }
}

std::string appearance_status_json(const ipc::AppearanceStatusPayload& status) {
    const bool snapshot_active =
        (status.flags & ipc::kAppearanceStatusSnapshotActive) != 0;
    const bool recovery_ready =
        (status.flags & ipc::kAppearanceStatusRecoveryReady) != 0;
    const bool external_changes =
        (status.flags & ipc::kAppearanceStatusOwnershipConflict) != 0;
    const bool success = status.state != ipc::AppearanceState::Error
        && status.state != ipc::AppearanceState::RecoveryPending
        && status.state != ipc::AppearanceState::OwnershipConflict;
    return std::string("{\"success\":")
        + (success ? "true" : "false")
        + ",\"state\":\"" + appearance_state_name(status.state)
        + "\",\"mode\":\"" + appearance_mode_name(status.mode)
        + "\",\"win32Error\":" + std::to_string(status.win32_error)
        + ",\"snapshotActive\":" + (snapshot_active ? "true" : "false")
        + ",\"recoveryReady\":" + (recovery_ready ? "true" : "false")
        + ",\"externalChangesPreserved\":" + (external_changes ? "true" : "false")
        + "}";
}

std::string appearance_result_json(const ipc::AppearanceResultPayload& result) {
    const bool snapshot_active =
        (result.flags & ipc::kAppearanceResultSnapshotActive) != 0;
    const bool readback_verified =
        (result.flags & ipc::kAppearanceResultReadbackVerified) != 0;
    const bool notification_sent =
        (result.flags & ipc::kAppearanceResultNotificationSent) != 0;
    const bool external_changes =
        (result.flags & ipc::kAppearanceResultOwnershipConflict) != 0;
    const bool success = result.result == ipc::AppearanceResultCode::Success;
    return std::string("{\"success\":")
        + (success ? "true" : "false")
        + ",\"status\":\"" + appearance_result_name(result.result)
        + "\",\"mode\":\"" + appearance_mode_name(result.mode)
        + "\",\"win32Error\":" + std::to_string(result.win32_error)
        + ",\"windowsBuild\":" + std::to_string(result.windows_build)
        + ",\"snapshotActive\":" + (snapshot_active ? "true" : "false")
        + ",\"readbackVerified\":" + (readback_verified ? "true" : "false")
        + ",\"notificationSent\":" + (notification_sent ? "true" : "false")
        + ",\"externalChangesPreserved\":" + (external_changes ? "true" : "false")
        + "}";
}

class ForegroundMonitor;

std::atomic<ForegroundMonitor*> g_foreground_monitor{nullptr};

class ForegroundMonitor final {
public:
    ForegroundMonitor() = default;
    ~ForegroundMonitor() { stop(); }

    ForegroundMonitor(const ForegroundMonitor&) = delete;
    ForegroundMonitor& operator=(const ForegroundMonitor&) = delete;

    [[nodiscard]] bool start() noexcept {
        stop_requested_.store(false);
        try {
            thread_ = std::thread([this] { run(); });
        } catch (...) {
            return false;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        return condition_.wait_for(
            lock, std::chrono::seconds(2), [this] { return initialized_; })
            && hook_available_.load();
    }

    void stop() noexcept {
        stop_requested_.store(true);
        const DWORD id = thread_id_.load();
        if (id != 0) (void)::PostThreadMessageW(id, WM_QUIT, 0, 0);
        if (thread_.joinable()) thread_.join();
    }

    [[nodiscard]] bool is_foreground() const noexcept {
        return foreground_.load();
    }

    [[nodiscard]] bool hook_available() const noexcept {
        return hook_available_.load();
    }

    void refresh_now() noexcept {
        const HWND foreground_window = ::GetForegroundWindow();
        const DWORD host_process_id = ::GetCurrentProcessId();
        if (!foreground_window) {
            foreground_.store(false);
            return;
        }

        // WebView2 can focus a child or owned HWND whose immediate process/window
        // is not the foobar2000 frame. Resolve the complete root-owner chain before
        // deciding that CrayonShell has lost foreground focus.
        const HWND candidates[]{
            foreground_window,
            ::GetAncestor(foreground_window, GA_ROOT),
            ::GetAncestor(foreground_window, GA_ROOTOWNER)
        };
        bool belongs_to_host = false;
        for (const HWND candidate : candidates) {
            if (!candidate) continue;
            DWORD candidate_process_id = 0;
            if (::GetWindowThreadProcessId(candidate, &candidate_process_id) != 0
                && candidate_process_id == host_process_id) {
                belongs_to_host = true;
                break;
            }
        }
        foreground_.store(belongs_to_host);
    }

private:
    static void CALLBACK on_foreground_event(
        HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) noexcept {
        if (auto* monitor = g_foreground_monitor.load()) {
            monitor->refresh_now();
        }
    }

    void run() noexcept {
        MSG message{};
        (void)::PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        thread_id_.store(::GetCurrentThreadId());
        g_foreground_monitor.store(this);
        hook_ = ::SetWinEventHook(
            EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
            &ForegroundMonitor::on_foreground_event, 0, 0, WINEVENT_OUTOFCONTEXT);
        hook_available_.store(hook_ != nullptr);
        refresh_now();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            initialized_ = true;
        }
        condition_.notify_all();

        while (!stop_requested_.load()
            && ::GetMessageW(&message, nullptr, 0, 0) > 0) {
            ::TranslateMessage(&message);
            ::DispatchMessageW(&message);
        }

        if (hook_) {
            ::UnhookWinEvent(hook_);
            hook_ = nullptr;
        }
        ForegroundMonitor* expected = this;
        (void)g_foreground_monitor.compare_exchange_strong(expected, nullptr);
        thread_id_.store(0);
    }

    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::thread thread_;
    std::atomic<bool> foreground_{false};
    std::atomic<bool> hook_available_{false};
    std::atomic<DWORD> thread_id_{0};
    std::atomic<bool> stop_requested_{false};
    bool initialized_ = false;
    HWINEVENTHOOK hook_ = nullptr;
};

http::Response handle_request(
    const http::Request& request,
    AgentProcess& agent,
    const std::atomic<unsigned long>& agent_start_error) {
    if (request.method == "GET" && request.target == "/api/v1/system/health") {
        const bool agent_connected = agent.connected();
        return {
            200,
            std::string("{\"success\":true,\"service\":\"crayonshell-windows\",")
                + "\"protocolVersion\":1,\"agentConnected\":"
                + (agent_connected ? "true" : "false")
                + ",\"agentProcessId\":" + std::to_string(agent.process_id())
                + ",\"agentStartError\":" + std::to_string(agent_start_error.load()) + "}"
        };
    }

    if (request.method == "GET" && request.target == "/api/v1/agent/health") {
        unsigned long error = ERROR_SUCCESS;
        if (!agent.ping(error)) {
            return {503, agent_health_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper is not connected or did not answer the IPC request.",
                error, agent_start_error.load(), agent.process_id())};
        }
        return {
            200,
            std::string("{\"success\":true,\"agent\":\"connected\",\"protocolVersion\":1,")
                + "\"agentProcessId\":" + std::to_string(agent.process_id()) + "}"
        };
    }

    if (request.method == "POST" && request.target == "/api/v1/agent/ping") {
        if (!request.body.empty() && request.body != "{}") {
            return {400, error_json(
                "INVALID_REQUEST_BODY",
                "The ping endpoint accepts an empty JSON object only.")};
        }
        unsigned long error = ERROR_SUCCESS;
        if (!agent.ping(error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper is not connected or did not answer the IPC request.",
                error)};
        }
        return {200, "{\"success\":true,\"agent\":\"pong\"}"};
    }

    if (request.method == "GET" && request.target == "/api/v1/accent/capabilities") {
        ipc::AccentCapabilitiesPayload capabilities{};
        unsigned long error = ERROR_SUCCESS;
        const DWORD agent_pid = agent.process_id();
        const auto ipc_started = std::chrono::steady_clock::now();
        const bool queried = agent.query_accent_capabilities(capabilities, error);
        const auto elapsed_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - ipc_started).count());
        const auto trace = bridge_operation_trace_json("accent.capabilities", agent_pid, elapsed_ms);
        if (!queried) {
            return {503, append_bridge_trace(agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper could not return Accent Color capabilities.",
                error), trace)};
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
        auto body = std::string("{\"success\":true,\"supported\":")
            + (supported ? "true" : "false")
            + ",\"provider\":\"" + provider
            + "\",\"windows\":{\"major\":" + std::to_string(capabilities.windows_major)
            + ",\"minor\":" + std::to_string(capabilities.windows_minor)
            + ",\"build\":" + std::to_string(capabilities.windows_build)
            + "},\"registryAccess\":" + (registry_access ? "true" : "false")
            + ",\"dwmQueryAvailable\":" + (dwm_query_available ? "true" : "false")
            + ",\"paletteAvailable\":" + (palette_available ? "true" : "false")
            + ",\"recoveryReady\":"
            + ((capabilities.flags & ipc::kAccentCapabilityRecoveryReady) ? "true" : "false")
            + "}";
        return {200, append_bridge_trace(std::move(body), trace)};
    }

    if (request.method == "GET" && request.target == "/api/v1/accent/diagnostics") {
        ipc::AccentDiagnosticsPayload diagnostics{};
        unsigned long error = ERROR_SUCCESS;
        const DWORD agent_pid = agent.process_id();
        const auto ipc_started = std::chrono::steady_clock::now();
        const bool queried = agent.query_accent_diagnostics(diagnostics, error);
        const auto elapsed_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - ipc_started).count());
        const auto trace = bridge_operation_trace_json("accent.diagnostics", agent_pid, elapsed_ms);
        if (!queried) {
            return {503, append_bridge_trace(agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper could not return Accent notification diagnostics.",
                error), trace)};
        }
        return {200, append_bridge_trace(accent_diagnostics_json(diagnostics), trace)};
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
        const DWORD agent_pid = agent.process_id();
        const auto ipc_started = std::chrono::steady_clock::now();
        const bool exchanged = agent.apply_accent(color, result, error);
        const auto elapsed_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - ipc_started).count());
        const auto trace = bridge_operation_trace_json("accent.apply", agent_pid, elapsed_ms);
        if (!exchanged) {
            return {503, append_bridge_trace(agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not complete the Accent Color request.",
                error), trace)};
        }
        if (result.result != ipc::AccentResultCode::Success) {
            const unsigned int status =
                result.result == ipc::AccentResultCode::Unsupported ? 409 : 503;
            auto body = std::string("{\"success\":false,\"status\":\"")
                + accent_result_name(result.result)
                + "\",\"win32Error\":" + std::to_string(result.win32_error)
                + ",\"windowsBuild\":" + std::to_string(result.windows_build)
                + ",\"notificationGeneration\":" + std::to_string(result.notification_generation) + "}";
            return {status, append_bridge_trace(append_accent_operation_trace(std::move(body), result), trace)};
        }

        const bool deferred_by_focus =
            (result.flags & ipc::kAccentResultDeferredByFocus) != 0;
        auto body = std::string("{\"success\":true,\"status\":\"")
            + (deferred_by_focus ? "deferred-by-focus" : "applied")
            + "\",\"applied\":" + (deferred_by_focus ? "false" : "true")
            + ",\"appliedRgb\":" + std::to_string(result.applied_rgb)
            + ",\"windowsBuild\":" + std::to_string(result.windows_build)
            + ",\"effectiveRgb\":" + std::to_string(result.effective_rgb)
            + ",\"effectiveStateVerified\":"
            + ((result.flags & ipc::kAccentResultEffectiveStateVerified) ? "true" : "false")
            + ",\"readbackVerified\":"
            + ((result.flags & ipc::kAccentResultReadbackVerified) ? "true" : "false")
            + ",\"notificationSent\":"
            + ((result.flags & ipc::kAccentResultNotificationQueued) ? "true" : "false")
            + ",\"notificationQueued\":"
            + ((result.flags & ipc::kAccentResultNotificationQueued) ? "true" : "false")
            + ",\"notificationGeneration\":" + std::to_string(result.notification_generation)
            + ",\"paletteUpdated\":"
            + ((result.flags & ipc::kAccentResultPaletteUpdated) ? "true" : "false") + "}";
        return {200, append_bridge_trace(append_accent_operation_trace(std::move(body), result), trace)};
    }

    if (request.method == "POST" && request.target == "/api/v1/accent/restore") {
        if (!request.body.empty() && request.body != "{}") {
            return {400, error_json(
                "INVALID_REQUEST_BODY",
                "The restore endpoint accepts an empty JSON object only.")};
        }

        ipc::AccentResultPayload result{};
        unsigned long error = ERROR_SUCCESS;
        const DWORD agent_pid = agent.process_id();
        const auto ipc_started = std::chrono::steady_clock::now();
        const bool exchanged = agent.restore_accent(result, error);
        const auto elapsed_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - ipc_started).count());
        const auto trace = bridge_operation_trace_json("accent.restore", agent_pid, elapsed_ms);
        if (!exchanged) {
            return {503, append_bridge_trace(agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not complete the Accent Color restore request.",
                error), trace)};
        }
        if (result.result != ipc::AccentResultCode::Success) {
            auto body = std::string("{\"success\":false,\"status\":\"")
                + accent_result_name(result.result)
                + "\",\"win32Error\":" + std::to_string(result.win32_error) + "}";
            return {503, append_bridge_trace(append_accent_operation_trace(std::move(body), result), trace)};
        }
        const bool external_changes_preserved =
            (result.flags & ipc::kAccentResultOwnershipConflict) != 0;
        auto body = std::string("{\"success\":true,\"status\":\"")
            + (external_changes_preserved
                ? "restored-with-external-changes" : "restored")
            + "\",\"externalChangesPreserved\":"
            + (external_changes_preserved ? "true" : "false")
            + ",\"notificationQueued\":"
            + ((result.flags & ipc::kAccentResultNotificationQueued) ? "true" : "false")
            + ",\"notificationGeneration\":" + std::to_string(result.notification_generation) + "}";
        return {200, append_bridge_trace(append_accent_operation_trace(std::move(body), result), trace)};
    }

    if (request.method == "POST"
        && request.target == "/api/v1/accent/disable-start-taskbar") {
        RgbColor color{};
        if (!parse_accent_body(request.body, color)) {
            return {400, error_json(
                "INVALID_REQUEST_BODY",
                "The Accent visibility endpoint requires a solid #RRGGBB color.")};
        }

        ipc::AccentResultPayload result{};
        unsigned long error = ERROR_SUCCESS;
        const DWORD agent_pid = agent.process_id();
        const auto ipc_started = std::chrono::steady_clock::now();
        const bool exchanged = agent.disable_accent_start_taskbar(color, result, error);
        const auto elapsed_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - ipc_started).count());
        const auto trace = bridge_operation_trace_json(
            "accent.disable-start-taskbar", agent_pid, elapsed_ms);
        if (!exchanged) {
            return {503, append_bridge_trace(agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not complete the Start/taskbar Accent suspension request.",
                error), trace)};
        }
        if (result.result != ipc::AccentResultCode::Success) {
            const bool ownership_conflict =
                (result.flags & ipc::kAccentResultOwnershipConflict) != 0;
            auto body = std::string("{\"success\":false,\"status\":\"")
                + (ownership_conflict ? "ownership-conflict" : accent_result_name(result.result))
                + "\",\"win32Error\":" + std::to_string(result.win32_error)
                + ",\"externalChangesPreserved\":"
                + (ownership_conflict ? "true" : "false") + "}";
            return {ownership_conflict ? 409u : 503u, append_bridge_trace(append_accent_operation_trace(std::move(body), result), trace)};
        }
        auto body = std::string("{\"success\":true,\"status\":\"disabled-for-light"
            "\",\"readbackVerified\":")
            + ((result.flags & ipc::kAccentResultReadbackVerified) ? "true" : "false")
            + ",\"notificationSent\":"
            + ((result.flags & ipc::kAccentResultNotificationQueued) ? "true" : "false")
            + ",\"notificationQueued\":"
            + ((result.flags & ipc::kAccentResultNotificationQueued) ? "true" : "false")
            + ",\"notificationGeneration\":" + std::to_string(result.notification_generation)
            + ",\"snapshotActive\":"
            + ((result.flags & ipc::kAccentResultSnapshotActive) ? "true" : "false")
            + ",\"appliedRgb\":" + std::to_string(result.applied_rgb)
            + ",\"win32Error\":0}";
        return {200, append_bridge_trace(append_accent_operation_trace(std::move(body), result), trace)};
    }

    if (request.method == "GET" && request.target == "/api/v1/appearance/capabilities") {
        ipc::AppearanceCapabilitiesPayload capabilities{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.query_appearance_capabilities(capabilities, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper could not return Appearance capabilities.",
                error)};
        }
        const bool supported =
            (capabilities.flags & ipc::kAppearanceCapabilitySupported) != 0;
        const bool registry_access =
            (capabilities.flags & ipc::kAppearanceCapabilityRegistryAccess) != 0;
        const bool workstation =
            (capabilities.flags & ipc::kAppearanceCapabilityWorkstation) != 0;
        const bool recovery_ready =
            (capabilities.flags & ipc::kAppearanceCapabilityRecoveryReady) != 0;
        const std::string provider =
            capabilities.provider == ipc::kAppearanceProviderWindowsRegistryV1
                ? "windows-registry-v1" : "none";
        return {
            200,
            std::string("{\"success\":true,\"supported\":")
                + (supported ? "true" : "false")
                + ",\"provider\":\"" + provider
                + "\",\"windows\":{\"major\":"
                + std::to_string(capabilities.windows_major)
                + ",\"minor\":" + std::to_string(capabilities.windows_minor)
                + ",\"build\":" + std::to_string(capabilities.windows_build)
                + "},\"workstation\":" + (workstation ? "true" : "false")
                + ",\"registryAccess\":" + (registry_access ? "true" : "false")
                + ",\"recoveryReady\":" + (recovery_ready ? "true" : "false")
                + "}"
        };
    }

    if (request.method == "GET" && request.target == "/api/v1/appearance/status") {
        ipc::AppearanceStatusPayload status{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.query_appearance_status(status, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper could not return the Appearance state.",
                error)};
        }
        const unsigned int http_status =
            status.state == ipc::AppearanceState::Unsupported
                || status.state == ipc::AppearanceState::OwnershipConflict ? 409
            : status.state == ipc::AppearanceState::Error
                || status.state == ipc::AppearanceState::RecoveryPending ? 503 : 200;
        return {http_status, appearance_status_json(status)};
    }

    if (request.method == "POST" && request.target == "/api/v1/appearance/apply") {
        ipc::AppearanceMode mode = ipc::AppearanceMode::Unknown;
        if (!parse_appearance_apply_body(request.body, mode)) {
            return {400, error_json(
                "INVALID_APPEARANCE_MODE",
                "Expected exactly a JSON object with mode set to dark or light.")};
        }
        ipc::AppearanceResultPayload result{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.apply_appearance(mode, result, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not complete the Appearance request.",
                error)};
        }
        const unsigned int http_status =
            result.result == ipc::AppearanceResultCode::Success ? 200
            : result.result == ipc::AppearanceResultCode::Unsupported
                || result.result == ipc::AppearanceResultCode::OwnershipConflict
                || result.result == ipc::AppearanceResultCode::RecoveryPending ? 409 : 503;
        return {http_status, appearance_result_json(result)};
    }

    if (request.method == "POST" && request.target == "/api/v1/appearance/restore") {
        if (!request.body.empty() && request.body != "{}") {
            return {400, error_json(
                "INVALID_REQUEST_BODY",
                "The Appearance restore endpoint accepts an empty body or {} only.")};
        }
        ipc::AppearanceResultPayload result{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.restore_appearance(result, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not complete the Appearance restore request.",
                error)};
        }
        const unsigned int http_status =
            result.result == ipc::AppearanceResultCode::Success ? 200
            : result.result == ipc::AppearanceResultCode::OwnershipConflict ? 409 : 503;
        return {http_status, appearance_result_json(result)};
    }

    if (request.method == "GET" && request.target == "/api/v1/taskbar/capabilities") {
        ipc::TaskbarCapabilitiesPayload capabilities{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.query_taskbar_capabilities(capabilities, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper could not return Taskbar Tint capabilities.",
                error)};
        }
        const bool supported =
            (capabilities.flags & ipc::kTaskbarCapabilitySupported) != 0;
        const bool explorer_found =
            (capabilities.flags & ipc::kTaskbarCapabilityExplorerFound) != 0;
        const bool tap_available =
            (capabilities.flags & ipc::kTaskbarCapabilityTapPayloadAvailable) != 0;
        const bool workstation =
            (capabilities.flags & ipc::kTaskbarCapabilityWorkstation) != 0;
        const bool external_conflict =
            (capabilities.flags & ipc::kTaskbarCapabilityExternalConflict) != 0;
        const std::string provider = capabilities.provider
            == ipc::kTaskbarTintProviderTranslucentTbXaml
            ? "translucenttb-xaml-tap-2026.4" : "none";
        return {
            200,
            std::string("{\"success\":true,\"supported\":")
                + (supported ? "true" : "false")
                + ",\"provider\":\"" + provider
                + "\",\"windowsBuild\":" + std::to_string(capabilities.windows_build)
                + ",\"explorerFound\":" + (explorer_found ? "true" : "false")
                + ",\"tapPayloadAvailable\":" + (tap_available ? "true" : "false")
                + ",\"workstation\":" + (workstation ? "true" : "false")
                + ",\"externalTranslucentTbConflict\":"
                + (external_conflict ? "true" : "false")
                + ",\"state\":\"" + taskbar_state_name(
                    static_cast<ipc::TaskbarTintState>(capabilities.state)) + "\"}"
        };
    }

    if (request.method == "GET" && request.target == "/api/v1/taskbar/status") {
        ipc::TaskbarStatusPayload status{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.query_taskbar_status(status, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper could not return the Taskbar Tint state.",
                error)};
        }
        return {200, taskbar_status_json(status)};
    }

    if (request.method == "POST" && request.target == "/api/v1/taskbar/apply") {
        std::uint32_t rgb = 0;
        std::uint32_t alpha = 255;
        if (!parse_taskbar_apply_body(request.body, rgb, alpha)) {
            return {400, error_json(
                "INVALID_TASKBAR_TINT",
                "Expected exactly a #RRGGBB color and an alpha value from 0 to 255.")};
        }
        ipc::TaskbarStatusPayload status{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.apply_taskbar_tint(rgb, alpha, status, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not accept the Taskbar Tint request.",
                error)};
        }
        const unsigned int http_status =
            status.state == ipc::TaskbarTintState::Unsupported
                || status.state == ipc::TaskbarTintState::ExternalConflict
            ? 409
            : status.state == ipc::TaskbarTintState::Error ? 503 : 200;
        return {http_status, taskbar_status_json(status)};
    }

    if (request.method == "POST" && request.target == "/api/v1/taskbar/restore") {
        if (!request.body.empty() && request.body != "{}") {
            return {400, error_json(
                "INVALID_REQUEST_BODY",
                "The taskbar restore endpoint accepts an empty body or {} only.")};
        }
        ipc::TaskbarStatusPayload status{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.restore_taskbar_tint(status, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not accept the Taskbar Tint restore request.",
                error)};
        }
        return {200, taskbar_status_json(status)};
    }


    if (request.method == "GET" && request.target == "/api/v1/wallpaper/capabilities") {
        ipc::WallpaperCapabilitiesPayload capabilities{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.query_wallpaper_capabilities(capabilities, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper could not return Wallpaper capabilities.",
                error)};
        }
        const bool supported =
            (capabilities.flags & ipc::kWallpaperCapabilitySupported) != 0;
        const bool recovery_ready =
            (capabilities.flags & ipc::kWallpaperCapabilityRecoveryReady) != 0;
        const bool per_monitor =
            (capabilities.flags & ipc::kWallpaperCapabilityPerMonitor) != 0;
        return {
            200,
            std::string(R"json({"success":true,"supported":)json")
                + (supported ? "true" : "false")
                + R"json(,"recoveryReady":)json" + (recovery_ready ? "true" : "false")
                + R"json(,"perMonitor":)json" + (per_monitor ? "true" : "false")
                + R"json(,"monitorCount":)json" + std::to_string(capabilities.monitor_count)
                + R"json(,"hresult":)json" + std::to_string(capabilities.hresult) + "}"
        };
    }

    if (request.method == "GET" && request.target == "/api/v1/wallpaper/status") {
        ipc::WallpaperStatusPayload status{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.query_wallpaper_status(status, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper could not return the Wallpaper state.",
                error)};
        }
        const unsigned int http_status =
            status.state == ipc::WallpaperState::Unsupported ? 409
            : status.state == ipc::WallpaperState::Error ? 503 : 200;
        return {http_status, wallpaper_status_json(status)};
    }

    if (request.method == "POST" && request.target == "/api/v1/wallpaper/apply") {
        std::wstring image_path;
        std::uint32_t rgb = 0;
        ipc::WallpaperStatusPayload status{};
        unsigned long error = ERROR_SUCCESS;
        if (parse_wallpaper_image_body(request.body, image_path)) {
            if (!agent.apply_wallpaper_image(image_path, status, error)) {
                return {503, agent_error_json(
                    "WINDOWS_AGENT_UNAVAILABLE",
                    "The Windows helper did not accept the Wallpaper image request.",
                    error)};
            }
        } else if (parse_wallpaper_color_body(request.body, rgb)) {
            if (!agent.apply_wallpaper_solid_color(rgb, status, error)) {
                return {503, agent_error_json(
                    "WINDOWS_AGENT_UNAVAILABLE",
                    "The Windows helper did not accept the Wallpaper solid-color request.",
                    error)};
            }
        } else {
            return {400, error_json(
                "INVALID_WALLPAPER_REQUEST",
                "Expected exactly a {path} with an absolute Windows path or a {color} with #RRGGBB.")};
        }

        const unsigned int http_status =
            status.state == ipc::WallpaperState::Unsupported ? 409
            : status.state == ipc::WallpaperState::Error ? 503 : 200;
        return {http_status, wallpaper_status_json(status)};
    }

    if (request.method == "POST" && request.target == "/api/v1/wallpaper/restore") {
        if (!request.body.empty() && request.body != "{}") {
            return {400, error_json(
                "INVALID_REQUEST_BODY",
                "The Wallpaper restore endpoint accepts an empty JSON object only.")};
        }
        ipc::WallpaperStatusPayload status{};
        unsigned long error = ERROR_SUCCESS;
        if (!agent.restore_wallpaper(status, error)) {
            return {503, agent_error_json(
                "WINDOWS_AGENT_UNAVAILABLE",
                "The Windows helper did not complete the Wallpaper restore request.",
                error)};
        }
        const unsigned int http_status =
            status.state == ipc::WallpaperState::Unsupported ? 409
            : status.state == ipc::WallpaperState::Error ? 503 : 200;
        return {http_status, wallpaper_status_json(status)};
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
        ForegroundMonitor foreground_monitor;
        if (!foreground_monitor.start()) {
            OutputDebugStringA(
                "foo_crayonshell_windows_bridge: foreground event hook is unavailable; "
                "native foreground polling will be used.\n");
            foreground_monitor.refresh_now();
        }

        AgentProcess agent;
        bool last_foreground_state = foreground_monitor.is_foreground();
        unsigned long focus_error = ERROR_SUCCESS;
        (void)agent.set_foreground_active(last_foreground_state, focus_error);
        http::HttpService service;
        ServiceDescriptor descriptor(profile_root);

        const auto component_directory = get_component_directory();
        const auto helper_path = component_directory.empty()
            ? std::filesystem::path{}
            : component_directory / L"tools" / L"CrayonShell.WindowsAgent.exe";

        const auto recovery_journal = profile_root
            / L"foo_crayonshell_windows_bridge" / L"recovery.bin";
        std::atomic<unsigned long> agent_start_error{ERROR_SUCCESS};
        unsigned long agent_error = ERROR_SUCCESS;
        const bool initial_agent_started = !helper_path.empty()
            && agent.start(helper_path, recovery_journal, agent_error);
        if (!initial_agent_started) {
            if (helper_path.empty()) agent_error = ERROR_PATH_NOT_FOUND;
            agent_start_error.store(agent_error);
            OutputDebugStringA(
                "foo_crayonshell_windows_bridge: Windows helper is unavailable; "
                "the supervisor will retry while the local service remains available.\n");
            event_log::report(
                event_log::Level::Error, L"WindowsAgent", L"initial-helper-start",
                agent_error, HRESULT_FROM_WIN32(agent_error), agent.process_id(),
                helper_path.empty()
                    ? L"phase=resolve-helper-path; helperPathResolved=false"
                    : L"phase=start-helper; helperPathResolved=true");
        } else {
            agent_start_error.store(ERROR_SUCCESS);
        }

        // Reconcile a focus transition that may have occurred while the helper
        // recovered the journal and completed its startup handshake.
        const bool post_start_foreground = foreground_monitor.is_foreground();
        if (post_start_foreground != last_foreground_state) {
            last_foreground_state = post_start_foreground;
            unsigned long post_start_focus_error = ERROR_SUCCESS;
            (void)agent.set_foreground_active(
                post_start_foreground, post_start_focus_error);
        }

        if (shutting_down_.load()) {
            agent.stop();
            foreground_monitor.stop();
            return;
        }

        auto started = service.start(
            [&agent, &agent_start_error](const http::Request& request) {
                return handle_request(request, agent, agent_start_error);
            },
            true);
        if (!started.success) {
            OutputDebugStringA(
                "foo_crayonshell_windows_bridge: local HTTP service startup failed.\n");
            agent.stop();
            foreground_monitor.stop();
            return;
        }

        unsigned long descriptor_error = ERROR_SUCCESS;
        if (!descriptor.publish(started.port, started.bearer_token, descriptor_error)) {
            OutputDebugStringA(
                "foo_crayonshell_windows_bridge: service descriptor publication failed.\n");
            service.stop();
            agent.stop();
            foreground_monitor.stop();
            return;
        }

        auto next_descriptor_refresh =
            std::chrono::steady_clock::now() + std::chrono::hours(6);
        auto next_agent_health_check =
            std::chrono::steady_clock::now() + std::chrono::seconds(2);
        std::unique_lock<std::mutex> lock(mutex_);
        while (!condition_.wait_for(
            lock, std::chrono::milliseconds(100),
            [this] { return shutting_down_.load(); })) {
            lock.unlock();

            if (!foreground_monitor.hook_available()) {
                foreground_monitor.refresh_now();
            }
            const bool is_foreground = foreground_monitor.is_foreground();
            if (is_foreground != last_foreground_state) {
                last_foreground_state = is_foreground;
                unsigned long focus_update_error = ERROR_SUCCESS;
                if (!agent.set_foreground_active(is_foreground, focus_update_error)) {
                    OutputDebugStringA(
                        "foo_crayonshell_windows_bridge: native foreground transition "
                        "could not be delivered to the Windows helper.\n");
                }
            }

            const auto now = std::chrono::steady_clock::now();
            if (now >= next_agent_health_check) {
                bool agent_healthy = agent.connected();
                if (agent_healthy) {
                    unsigned long ping_error = ERROR_SUCCESS;
                    agent_healthy = agent.ping(ping_error);
                }
                if (!agent_healthy && !shutting_down_.load()) {
                    agent.stop();
                    unsigned long restart_error = ERROR_SUCCESS;
                    const bool restarted = !helper_path.empty()
                        && agent.start(helper_path, recovery_journal, restart_error);
                    if (!restarted) {
                        if (helper_path.empty()) restart_error = ERROR_PATH_NOT_FOUND;
                        agent_start_error.store(restart_error);
                        OutputDebugStringA(
                            "foo_crayonshell_windows_bridge: Windows helper restart failed; "
                            "the supervisor will retry.\n");
                        event_log::report(
                            event_log::Level::Error, L"WindowsAgent", L"supervisor-helper-restart",
                            restart_error, HRESULT_FROM_WIN32(restart_error), agent.process_id(),
                            helper_path.empty()
                                ? L"phase=resolve-helper-path; helperPathResolved=false"
                                : L"phase=start-helper; helperPathResolved=true");
                    } else {
                        agent_start_error.store(ERROR_SUCCESS);
                    }
                }
                next_agent_health_check =
                    std::chrono::steady_clock::now() + std::chrono::seconds(2);
            }

            if (!shutting_down_.load()
                && now >= next_descriptor_refresh) {
                unsigned long refresh_error = ERROR_SUCCESS;
                if (!descriptor.publish(
                        started.port, started.bearer_token, refresh_error)) {
                    OutputDebugStringA(
                        "foo_crayonshell_windows_bridge: service descriptor refresh failed.\n");
                }
                next_descriptor_refresh =
                    std::chrono::steady_clock::now() + std::chrono::hours(6);
            }
            lock.lock();
        }
        lock.unlock();

        descriptor.remove_if_owned();
        service.stop();
        agent.stop();
        foreground_monitor.stop();
    }

    std::atomic<bool> shutting_down_{false};
    std::thread runtime_thread_;
    std::mutex mutex_;
    std::condition_variable condition_;
};

} // namespace craybridge::windows

static initquit_factory_t<craybridge::windows::WindowsBridgeRuntime>
    g_windows_bridge_runtime_factory;
