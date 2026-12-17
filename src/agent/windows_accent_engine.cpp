#include "windows_accent_engine.h"
#include "../shared/event_log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <TlHelp32.h>
#include <dwmapi.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <chrono>
#include <limits>
#include <string>
#include <utility>

namespace craybridge::windows {
namespace {

constexpr wchar_t kDwmKey[] = L"Software\\Microsoft\\Windows\\DWM";
constexpr wchar_t kExplorerAccentKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent";
constexpr wchar_t kDesktopKey[] = L"Control Panel\\Desktop";
constexpr wchar_t kPersonalizeKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

struct ValueSpec {
    const wchar_t* key;
    const wchar_t* name;
};

// DWM\ColorPrevalence and DWM\EnableWindowColorization are deliberately
// excluded: they control the separate title-bar/window-border preference.
constexpr std::size_t kLegacyAccentTargetCount = 6;
constexpr std::size_t kPreviousAccentTargetCount = 7;
constexpr std::array<ValueSpec, 8> kAccentTargets{{
    {kDwmKey, L"AccentColor"},
    {kDwmKey, L"ColorizationColor"},
    {kDwmKey, L"ColorizationAfterglow"},
    {kExplorerAccentKey, L"AccentColorMenu"},
    {kExplorerAccentKey, L"StartColorMenu"},
    {kDesktopKey, L"AutoColorization"},
    {kPersonalizeKey, L"ColorPrevalence"},
    {kExplorerAccentKey, L"AccentPalette"}
}};


std::uint32_t read_dword(const RegistryValue* value, std::uint32_t fallback) noexcept {
    if (!value || !value->exists || value->type != REG_DWORD
        || value->data.size() != sizeof(std::uint32_t)) {
        return fallback;
    }
    std::uint32_t result = 0;
    std::memcpy(&result, value->data.data(), sizeof(result));
    return result;
}

RegistryValue make_dword_value(std::uint32_t value) {
    RegistryValue result;
    result.exists = true;
    result.type = REG_DWORD;
    result.data.resize(sizeof(value));
    std::memcpy(result.data.data(), &value, sizeof(value));
    return result;
}

RegistryValue make_accent_palette(RgbColor color) {
    // Explorer\\Accent\\AccentPalette is a binary set of eight RGBA entries.
    // Windows does not regenerate this palette from AccentColorMenu.
    RegistryValue result;
    result.exists = true;
    result.type = REG_BINARY;
    result.data.resize(8u * 4u);
    for (std::size_t slot = 0; slot < 8; ++slot) {
        const auto offset = slot * 4u;
        result.data[offset] = color.red;
        result.data[offset + 1] = color.green;
        result.data[offset + 2] = color.blue;
        result.data[offset + 3] = 0xffu;
    }
    return result;
}

std::uint32_t to_abgr(RgbColor color) noexcept {
    return 0xFF000000u
        | (static_cast<std::uint32_t>(color.blue) << 16)
        | (static_cast<std::uint32_t>(color.green) << 8)
        | static_cast<std::uint32_t>(color.red);
}

std::uint32_t to_argb(RgbColor color, std::uint8_t alpha) noexcept {
    return (static_cast<std::uint32_t>(alpha) << 24)
        | (static_cast<std::uint32_t>(color.red) << 16)
        | (static_cast<std::uint32_t>(color.green) << 8)
        | static_cast<std::uint32_t>(color.blue);
}

bool same_value(const RegistryValue& left, const RegistryValue& right) noexcept {
    return left.exists == right.exists
        && (!left.exists
            || (left.type == right.type && left.data == right.data));
}

using AccentDiagnosticClock = std::chrono::steady_clock;

std::uint32_t accent_target_index(
    std::wstring_view key_path,
    std::wstring_view value_name) noexcept {
    for (std::size_t index = 0; index < kAccentTargets.size(); ++index) {
        if (key_path == kAccentTargets[index].key
            && value_name == kAccentTargets[index].name) {
            return static_cast<std::uint32_t>(index);
        }
    }
    return ipc::kAccentDiagnosticNoTarget;
}

void append_accent_diagnostic_step(
    ipc::AccentResultPayload& result,
    ipc::AccentDiagnosticStage stage,
    std::uint32_t target_index,
    ipc::AccentDiagnosticStatus status,
    DWORD win32_error,
    AccentDiagnosticClock::time_point started,
    const RegistryValue* expected = nullptr,
    const RegistryValue* actual = nullptr) noexcept {
    if (result.diagnostic_step_count >= ipc::kAccentDiagnosticStepCapacity) return;

    auto& step = result.diagnostic_steps[result.diagnostic_step_count++];
    step.stage = static_cast<std::uint32_t>(stage);
    step.target_index = target_index;
    step.status = static_cast<std::uint32_t>(status);
    step.win32_error = win32_error;
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        AccentDiagnosticClock::now() - started).count();
    const auto max_elapsed = static_cast<std::uint64_t>(
        (std::numeric_limits<std::uint32_t>::max)());
    step.elapsed_ms = elapsed <= 0 ? 0u
        : static_cast<std::uint64_t>(elapsed) > max_elapsed
            ? (std::numeric_limits<std::uint32_t>::max)()
            : static_cast<std::uint32_t>(elapsed);

    const auto copy_value = [](const RegistryValue* value,
                               std::uint32_t& exists,
                               std::uint32_t& type,
                               std::uint32_t& size,
                               std::uint32_t& dword,
                               char (&hex)[65]) noexcept {
        if (!value) return;
        exists = value->exists ? 1u : 0u;
        type = value->type;
        size = value->data.size() > (std::numeric_limits<std::uint32_t>::max)()
            ? (std::numeric_limits<std::uint32_t>::max)()
            : static_cast<std::uint32_t>(value->data.size());
        if (value->exists && value->type == REG_DWORD
            && value->data.size() == sizeof(std::uint32_t)) {
            std::memcpy(&dword, value->data.data(), sizeof(dword));
        }
        // Registry values managed by this engine are at most 32 bytes. Include
        // their exact bytes so AccentPalette can be inspected, not just sized.
        if (value->data.size() <= 32u) {
            constexpr char digits[] = "0123456789ABCDEF";
            for (std::size_t index = 0; index < value->data.size(); ++index) {
                const auto byte = value->data[index];
                hex[index * 2u] = digits[(byte >> 4) & 0x0Fu];
                hex[index * 2u + 1u] = digits[byte & 0x0Fu];
            }
        }
    };

    copy_value(expected, step.expected_exists, step.expected_type,
        step.expected_size, step.expected_dword, step.expected_hex);
    copy_value(actual, step.actual_exists, step.actual_type,
        step.actual_size, step.actual_dword, step.actual_hex);
}

DWORD open_current_user_key(
    std::wstring_view path,
    REGSAM access,
    HKEY& key) noexcept {
    key = nullptr;
    std::wstring path_copy;
    try {
        path_copy.assign(path);
    } catch (...) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    return ::RegOpenKeyExW(HKEY_CURRENT_USER, path_copy.c_str(), 0, access, &key);
}

constexpr UINT kShellSettingsBroadcastTimeoutMs = 5000;

bool send_settings_notification(
    UINT message,
    WPARAM wparam,
    LPARAM lparam,
    DWORD& error_code) noexcept {
    if (message == WM_SETTINGCHANGE && lparam != 0) {
        // WM_SETTINGCHANGE carries the "ImmersiveColorSet" string pointer.
        // It must be sent synchronously so USER32 can marshal that pointer
        // safely across processes. Microsoft documents HWND_BROADCAST with
        // SendMessageTimeout for this message; sending only to Shell_TrayWnd
        // is not equivalent and can miss other top-level shell participants.
        // This function runs on the dedicated notifier worker, not the IPC
        // request thread. Give responsive windows enough time and skip hung
        // windows rather than freezing Accent requests in foobar2000.
        DWORD_PTR ignored_result = 0;
        ::SetLastError(ERROR_SUCCESS);
        if (!::SendMessageTimeoutW(
                HWND_BROADCAST, message, wparam, lparam,
                SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT,
                kShellSettingsBroadcastTimeoutMs, &ignored_result)) {
            error_code = ::GetLastError();
            if (error_code == ERROR_SUCCESS) error_code = ERROR_GEN_FAILURE;
            return false;
        }
        error_code = ERROR_SUCCESS;
        return true;
    }

    // WM_THEMECHANGED has no pointer payload, so the asynchronous broadcast
    // is safe and does not wait for every top-level window procedure.
    ::SetLastError(ERROR_SUCCESS);
    if (!::SendNotifyMessageW(HWND_BROADCAST, message, wparam, lparam)) {
        error_code = ::GetLastError();
        if (error_code == ERROR_SUCCESS) error_code = ERROR_GEN_FAILURE;
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

// uxtheme.dll ordinal 104 is the private RefreshImmersiveColorPolicyState
// routine used by Windows shell/theme integrations to invalidate immersive
// color policy caches. It is optional: the normal message broadcasts remain
// the supported fallback when this export is absent.
bool refresh_immersive_color_policy_state(DWORD& error_code) noexcept {
    HMODULE uxtheme = ::LoadLibraryExW(
        L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!uxtheme) {
        error_code = ::GetLastError();
        if (error_code == ERROR_SUCCESS) error_code = ERROR_MOD_NOT_FOUND;
        return false;
    }

    using RefreshImmersiveColorPolicyStateFn = void (WINAPI*)();
    const auto refresh = reinterpret_cast<RefreshImmersiveColorPolicyStateFn>(
        ::GetProcAddress(uxtheme, MAKEINTRESOURCEA(104)));
    if (!refresh) {
        error_code = ::GetLastError();
        if (error_code == ERROR_SUCCESS) error_code = ERROR_PROC_NOT_FOUND;
        ::FreeLibrary(uxtheme);
        return false;
    }

    // This undocumented function returns void. "Invoked" only confirms that
    // the export existed and was called; it does not claim Explorer repainted.
    refresh();
    ::FreeLibrary(uxtheme);
    error_code = ERROR_SUCCESS;
    return true;
}

bool send_taskbar_settings_notification(HWND taskbar_window, DWORD& error_code) noexcept {
    DWORD_PTR ignored_result = 0;
    ::SetLastError(ERROR_SUCCESS);
    if (!::SendMessageTimeoutW(
            taskbar_window,
            WM_SETTINGCHANGE,
            0,
            reinterpret_cast<LPARAM>(L"ImmersiveColorSet"),
            SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT,
            kShellSettingsBroadcastTimeoutMs,
            &ignored_result)) {
        error_code = ::GetLastError();
        if (error_code == ERROR_SUCCESS) error_code = ERROR_GEN_FAILURE;
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool restart_start_menu_host() noexcept {
    bool restarted = false;
    DWORD current_session = 0;
    (void)::ProcessIdToSessionId(::GetCurrentProcessId(), &current_session);

    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (::Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"StartMenuExperienceHost.exe") != 0) {
                continue;
            }

            DWORD process_session = 0;
            if (!::ProcessIdToSessionId(entry.th32ProcessID, &process_session)
                || process_session != current_session) {
                continue;
            }

            HANDLE process = ::OpenProcess(PROCESS_TERMINATE, FALSE, entry.th32ProcessID);
            if (!process) continue;
            // Windows launches this host again on demand. Explorer itself is
            // deliberately left running.
            if (::TerminateProcess(process, ERROR_SUCCESS)) restarted = true;
            ::CloseHandle(process);
        } while (::Process32NextW(snapshot, &entry));
    }
    ::CloseHandle(snapshot);
    return restarted;
}

} // namespace

bool WindowsRegistryStore::can_access(std::wstring_view key_path) noexcept {
    HKEY key = nullptr;
    const DWORD result = open_current_user_key(
        key_path, KEY_QUERY_VALUE | KEY_SET_VALUE, key);
    if (key) ::RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

bool WindowsRegistryStore::read(
    std::wstring_view key_path,
    std::wstring_view value_name,
    RegistryValue& output,
    DWORD& error_code) noexcept {
    output = {};
    HKEY key = nullptr;
    DWORD opened = open_current_user_key(key_path, KEY_QUERY_VALUE, key);
    if (opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND) {
        error_code = ERROR_SUCCESS;
        return true;
    }
    if (opened != ERROR_SUCCESS) {
        error_code = opened;
        return false;
    }

    std::wstring name;
    try {
        name.assign(value_name);
    } catch (...) {
        ::RegCloseKey(key);
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    DWORD type = REG_NONE;
    DWORD size = 0;
    LONG result = ::RegQueryValueExW(key, name.c_str(), nullptr, &type, nullptr, &size);
    if (result == ERROR_FILE_NOT_FOUND) {
        ::RegCloseKey(key);
        error_code = ERROR_SUCCESS;
        return true;
    }
    if (result != ERROR_SUCCESS || size > 64 * 1024) {
        ::RegCloseKey(key);
        error_code = result == ERROR_SUCCESS ? ERROR_INVALID_DATA : static_cast<DWORD>(result);
        return false;
    }

    try {
        output.data.resize(size);
    } catch (...) {
        ::RegCloseKey(key);
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    DWORD actual_size = size;
    result = ::RegQueryValueExW(
        key, name.c_str(), nullptr, &type,
        output.data.empty() ? nullptr : output.data.data(), &actual_size);
    ::RegCloseKey(key);
    if (result != ERROR_SUCCESS || actual_size != size) {
        output = {};
        error_code = result == ERROR_SUCCESS ? ERROR_INVALID_DATA : static_cast<DWORD>(result);
        return false;
    }

    output.exists = true;
    output.type = type;
    error_code = ERROR_SUCCESS;
    return true;
}

bool WindowsRegistryStore::write(
    std::wstring_view key_path,
    std::wstring_view value_name,
    DWORD type,
    const std::uint8_t* data,
    std::size_t size,
    DWORD& error_code) noexcept {
    if ((!data && size != 0) || size > (std::numeric_limits<DWORD>::max)()) {
        error_code = ERROR_INVALID_PARAMETER;
        return false;
    }

    std::wstring path;
    std::wstring name;
    try {
        path.assign(key_path);
        name.assign(value_name);
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    HKEY key = nullptr;
    DWORD disposition = 0;
    const LONG opened = ::RegCreateKeyExW(
        HKEY_CURRENT_USER, path.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_SET_VALUE, nullptr, &key, &disposition);
    if (opened != ERROR_SUCCESS) {
        error_code = static_cast<DWORD>(opened);
        return false;
    }

    const LONG result = ::RegSetValueExW(
        key, name.c_str(), 0, type, data, static_cast<DWORD>(size));
    ::RegCloseKey(key);
    error_code = static_cast<DWORD>(result);
    return result == ERROR_SUCCESS;
}

bool WindowsRegistryStore::erase(
    std::wstring_view key_path,
    std::wstring_view value_name,
    DWORD& error_code) noexcept {
    std::wstring name;
    try {
        name.assign(value_name);
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    HKEY key = nullptr;
    const DWORD opened = open_current_user_key(key_path, KEY_SET_VALUE, key);
    if (opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND) {
        error_code = ERROR_SUCCESS;
        return true;
    }
    if (opened != ERROR_SUCCESS) {
        error_code = opened;
        return false;
    }

    const LONG result = ::RegDeleteValueW(key, name.c_str());
    ::RegCloseKey(key);
    error_code = result == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : static_cast<DWORD>(result);
    return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND;
}

WindowsSettingsNotifier::WindowsSettingsNotifier() noexcept {
    try {
        notification_worker_ = std::thread(
            &WindowsSettingsNotifier::notification_worker_loop, this);
    } catch (...) {
        worker_start_error_ = ERROR_NOT_ENOUGH_MEMORY;
    }
}

WindowsSettingsNotifier::~WindowsSettingsNotifier() {
    {
        std::lock_guard<std::mutex> lock(notification_mutex_);
        stopping_ = true;
    }
    notification_condition_.notify_all();

    // Drain the final coalesced refresh before the helper tears down.
    if (notification_worker_.joinable()) notification_worker_.join();
}

bool WindowsSettingsNotifier::notify(
    std::optional<std::uint32_t> requested_rgb,
    DWORD& error_code,
    std::uint32_t* notification_generation) noexcept {
    {
        std::lock_guard<std::mutex> lock(notification_mutex_);
        if (!notification_worker_.joinable() || stopping_) {
            error_code = worker_start_error_ == ERROR_SUCCESS
                ? ERROR_OPERATION_ABORTED : worker_start_error_;
            return false;
        }

        // Only the newest pending RGB and generation are retained. The worker
        // broadcasts a refresh signal, so Windows reads the latest committed
        // registry values rather than replaying intermediate colors.
        pending_rgb_ = requested_rgb;
        ++notification_generation_;
        if (notification_generation_ == 0) ++notification_generation_;
        latest_rgb_ = requested_rgb.value_or(0);
        latest_rgb_valid_ = requested_rgb.has_value();
        settings_notification_result_ = 0;
        theme_notification_result_ = 0;
        start_menu_host_refresh_attempted_ = 0;
        start_menu_host_refresh_found_ = 0;
        immersive_color_policy_refresh_result_ = 0;
        immersive_color_policy_refresh_error_ = ERROR_SUCCESS;
        taskbar_window_found_ = 0;
        taskbar_window_process_id_ = 0;
        taskbar_settings_notification_result_ = 0;
        last_notification_error_ = ERROR_SUCCESS;
        notification_pending_ = true;
        if (notification_generation) *notification_generation = notification_generation_;
    }
    notification_condition_.notify_one();
    error_code = ERROR_SUCCESS;
    return true;
}

void WindowsSettingsNotifier::notification_worker_loop() noexcept {
    using namespace std::chrono_literals;
    std::unique_lock<std::mutex> lock(notification_mutex_);

    for (;;) {
        notification_condition_.wait(lock, [this] {
            return stopping_ || notification_pending_;
        });
        if (stopping_ && !notification_pending_) return;

        // A short quiet period collapses bursts of Accent updates into one
        // shell refresh. Every new request restarts the quiet-period deadline.
        auto batch_generation = notification_generation_;
        auto quiet_deadline = std::chrono::steady_clock::now() + 35ms;
        while (!stopping_) {
            const bool superseded = notification_condition_.wait_until(
                lock, quiet_deadline, [this, batch_generation] {
                    return stopping_ || notification_generation_ != batch_generation;
                });
            if (stopping_ || !superseded) break;
            batch_generation = notification_generation_;
            quiet_deadline = std::chrono::steady_clock::now() + 35ms;
        }

        const auto requested_rgb = pending_rgb_;
        notification_pending_ = false;
        lock.unlock();

        // Refresh this helper's immersive color policy cache before notifying
        // the shell. The ordinal is private and optional; its availability and
        // error are surfaced independently from the documented broadcasts.
        DWORD immersive_refresh_error = ERROR_SUCCESS;
        const bool immersive_refresh_invoked =
            refresh_immersive_color_policy_state(immersive_refresh_error);

        DWORD settings_error = ERROR_SUCCESS;
        DWORD theme_error = ERROR_SUCCESS;
        const bool settings_dispatched = send_settings_notification(
            WM_SETTINGCHANGE, 0,
            reinterpret_cast<LPARAM>(L"ImmersiveColorSet"), settings_error);
        const bool theme_queued = send_settings_notification(
            WM_THEMECHANGED, 0, 0, theme_error);

        // HWND_BROADCAST can report success while a hung window is skipped.
        // Probe the primary taskbar window directly so diagnostics distinguish
        // a successful broadcast from Explorer actually processing the update.
        HWND taskbar_window = ::FindWindowW(L"Shell_TrayWnd", nullptr);
        DWORD taskbar_process_id = 0;
        DWORD taskbar_settings_error = ERROR_SUCCESS;
        const bool taskbar_window_found = taskbar_window != nullptr;
        const bool taskbar_settings_dispatched = taskbar_window_found
            && send_taskbar_settings_notification(
                taskbar_window, taskbar_settings_error);
        if (!taskbar_window_found) taskbar_settings_error = ERROR_FILE_NOT_FOUND;

        bool superseded_by_newer_request = false;
        {
            std::lock_guard<std::mutex> state_lock(notification_mutex_);
            superseded_by_newer_request =
                notification_pending_ || notification_generation_ != batch_generation;
        }

        bool host_refresh_attempted = false;
        bool host_refresh_found = false;
        if (theme_queued && !superseded_by_newer_request) {
            // StartMenuExperienceHost caches AccentPalette separately from
            // registry values. Refresh it off the IPC thread, never Explorer.
            // Keep this fallback even when WM_SETTINGCHANGE times out: the
            // registry palette has already been committed and verified.
            host_refresh_attempted = true;
            host_refresh_found = restart_start_menu_host();
        }

        const DWORD dispatch_error = !settings_dispatched ? settings_error
            : !theme_queued ? theme_error
            : taskbar_window_found && !taskbar_settings_dispatched
                ? taskbar_settings_error : ERROR_SUCCESS;
        if (dispatch_error != ERROR_SUCCESS) {
            std::array<wchar_t, 160> details{};
            if (requested_rgb.has_value()) {
                _snwprintf_s(details.data(), details.size(), _TRUNCATE,
                    L"Could not dispatch shell refresh for Accent 0x%06X.",
                    static_cast<unsigned>(*requested_rgb & 0x00FFFFFFu));
            } else {
                _snwprintf_s(details.data(), details.size(), _TRUNCATE,
                    L"Could not dispatch shell refresh after Accent restoration.");
            }
            event_log::report(
                event_log::Level::Warning,
                L"WindowsAgent", L"queue-accent-shell-refresh",
                dispatch_error, HRESULT_FROM_WIN32(dispatch_error), 0, details.data());
        }

        lock.lock();
        completed_generation_ = batch_generation;
        completed_rgb_ = requested_rgb.value_or(0);
        completed_rgb_valid_ = requested_rgb.has_value();
        settings_notification_result_ = settings_dispatched ? 1u : 2u;
        theme_notification_result_ = theme_queued ? 1u : 2u;
        start_menu_host_refresh_attempted_ = host_refresh_attempted ? 1u : 0u;
        start_menu_host_refresh_found_ = host_refresh_found ? 1u : 0u;
        immersive_color_policy_refresh_result_ = immersive_refresh_invoked ? 1u : 2u;
        immersive_color_policy_refresh_error_ = immersive_refresh_error;
        taskbar_window_found_ = taskbar_window_found ? 1u : 0u;
        if (taskbar_window_found) {
            (void)::GetWindowThreadProcessId(taskbar_window, &taskbar_process_id);
        }
        taskbar_window_process_id_ = taskbar_process_id;
        taskbar_settings_notification_result_ = !taskbar_window_found ? 3u
            : taskbar_settings_dispatched ? 1u : 2u;
        last_notification_error_ = dispatch_error;
        if (stopping_ && !notification_pending_) return;
    }
}

ipc::AccentDiagnosticsPayload WindowsSettingsNotifier::get_diagnostics() const noexcept {
    std::lock_guard<std::mutex> lock(notification_mutex_);
    ipc::AccentDiagnosticsPayload result{};
    result.worker_running = notification_worker_.joinable() && !stopping_ ? 1u : 0u;
    result.notification_pending = notification_pending_ ? 1u : 0u;
    result.latest_generation = notification_generation_;
    result.completed_generation = completed_generation_;
    result.requested_rgb = latest_rgb_;
    result.completed_rgb = completed_rgb_;
    result.requested_rgb_valid = latest_rgb_valid_ ? 1u : 0u;
    result.completed_rgb_valid = completed_rgb_valid_ ? 1u : 0u;
    result.settings_notification_result = settings_notification_result_;
    result.theme_notification_result = theme_notification_result_;
    result.start_menu_host_refresh_attempted = start_menu_host_refresh_attempted_;
    result.start_menu_host_refresh_found = start_menu_host_refresh_found_;
    result.last_win32_error = last_notification_error_;
    result.immersive_color_policy_refresh_result =
        immersive_color_policy_refresh_result_;
    result.immersive_color_policy_refresh_error =
        immersive_color_policy_refresh_error_;
    result.taskbar_window_found = taskbar_window_found_;
    result.taskbar_window_process_id = taskbar_window_process_id_;
    result.taskbar_settings_notification_result =
        taskbar_settings_notification_result_;
    return result;
}

bool WindowsSettingsNotifier::read_effective_color(
    std::uint32_t& rgb,
    DWORD& error_code) noexcept {
    DWORD argb = 0;
    BOOL opaque_blend = FALSE;
    const HRESULT status = ::DwmGetColorizationColor(&argb, &opaque_blend);
    if (FAILED(status)) {
        error_code = static_cast<DWORD>(status);
        return false;
    }

    // DwmGetColorizationColor returns 0xAARRGGBB. Normalize to 0xRRGGBB.
    rgb = ((argb >> 16) & 0xffu) << 16
        | ((argb >> 8) & 0xffu) << 8
        | (argb & 0xffu);
    error_code = ERROR_SUCCESS;
    return true;
}

WindowsVersionInfo detect_windows_version() noexcept {
    struct ExtendedVersionInfo {
        ULONG size = sizeof(ExtendedVersionInfo);
        ULONG major = 0;
        ULONG minor = 0;
        ULONG build = 0;
        ULONG platform = 0;
        WCHAR service_pack[128]{};
        USHORT service_pack_major = 0;
        USHORT service_pack_minor = 0;
        USHORT suite_mask = 0;
        BYTE product_type = 0;
        BYTE reserved = 0;
    } info;

    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return {};
    auto* function = reinterpret_cast<RtlGetVersionFn>(
        ::GetProcAddress(ntdll, "RtlGetVersion"));
    if (!function) return {};

    if (function(reinterpret_cast<PRTL_OSVERSIONINFOW>(&info)) != 0) return {};
    SYSTEM_INFO system_info{};
    ::GetNativeSystemInfo(&system_info);
    return {info.major, info.minor, info.build, info.product_type,
        system_info.wProcessorArchitecture};
}

WindowsAccentEngine::WindowsAccentEngine(
    IRegistryStore& registry,
    IWindowsSettingsNotifier& notifier,
    IRecoveryJournalStore& journal,
    WindowsVersionInfo version) noexcept
    : registry_(registry), notifier_(notifier), journal_(journal),
      version_(version) {}

bool WindowsAccentEngine::validate_journal(
    const RecoveryJournalData& data) const noexcept {
    const auto entry_count = data.accent_entries.size();
    if (!data.accent_active
        || (entry_count != kLegacyAccentTargetCount
            && entry_count != kPreviousAccentTargetCount
            && entry_count != kAccentTargets.size())) {
        return false;
    }

    // Six- and seven-entry journals from older builds remain recoverable.
    // New sessions also own the independent binary AccentPalette value.
    for (std::size_t i = 0; i < entry_count; ++i) {
        const auto& target = kAccentTargets[i];
        const auto matches = std::count_if(
            data.accent_entries.begin(), data.accent_entries.end(),
            [&target](const RecoveryJournalEntry& entry) {
                return entry.key_path == target.key
                    && entry.value_name == target.name;
            });
        if (matches != 1) return false;
    }

    for (const auto& entry : data.accent_entries) {
        if (!entry.original.exists
            && (entry.original.type != REG_NONE || !entry.original.data.empty())) {
            return false;
        }
        const bool palette_entry = entry.key_path == kExplorerAccentKey
            && entry.value_name == L"AccentPalette";
        const bool expected_is_original = same_value(entry.expected, entry.original);
        const bool expected_valid = expected_is_original || (entry.expected.exists
            && (palette_entry
                ? entry.expected.type == REG_BINARY && entry.expected.data.size() == 32
                : entry.expected.type == REG_DWORD
                    && entry.expected.data.size() == sizeof(std::uint32_t)));
        if (entry.original.data.size() > 64 * 1024
            || entry.expected.data.size() > 64 * 1024
            || !expected_valid) {
            return false;
        }
    }
    return true;
}

bool WindowsAccentEngine::restore_journal(
    DWORD& error_code,
    bool& ownership_conflict,
    bool& changed,
    ipc::AccentResultPayload* diagnostics) noexcept {
    ownership_conflict = false;
    changed = false;

    const auto record = [diagnostics](
        ipc::AccentDiagnosticStage stage,
        std::uint32_t target_index,
        ipc::AccentDiagnosticStatus status,
        DWORD step_error,
        AccentDiagnosticClock::time_point started,
        const RegistryValue* expected = nullptr,
        const RegistryValue* actual = nullptr) noexcept {
        if (diagnostics) {
            append_accent_diagnostic_step(*diagnostics, stage, target_index,
                status, step_error, started, expected, actual);
        }
    };

    RecoveryJournalData data;
    auto step_started = AccentDiagnosticClock::now();
    if (!journal_.load(data, error_code)) {
        record(ipc::AccentDiagnosticStage::JournalLoad,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            error_code, step_started);
        return false;
    }
    record(ipc::AccentDiagnosticStage::JournalLoad,
        ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
        ERROR_SUCCESS, step_started);

    if (!data.accent_active) {
        record(ipc::AccentDiagnosticStage::RestoreJournal,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Skipped,
            ERROR_SUCCESS, AccentDiagnosticClock::now());
        error_code = ERROR_SUCCESS;
        return true;
    }

    step_started = AccentDiagnosticClock::now();
    if (!validate_journal(data)) {
        record(ipc::AccentDiagnosticStage::JournalValidation,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            ERROR_INVALID_DATA, step_started);
        error_code = ERROR_INVALID_DATA;
        return false;
    }
    record(ipc::AccentDiagnosticStage::JournalValidation,
        ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
        ERROR_SUCCESS, step_started);

    bool success = true;
    DWORD first_error = ERROR_SUCCESS;
    for (const auto& entry : data.accent_entries) {
        const auto target_index = accent_target_index(entry.key_path, entry.value_name);
        RegistryValue current;
        DWORD current_error = ERROR_SUCCESS;
        step_started = AccentDiagnosticClock::now();
        if (!registry_.read(
                entry.key_path, entry.value_name, current, current_error)) {
            record(ipc::AccentDiagnosticStage::OwnershipCheck,
                target_index, ipc::AccentDiagnosticStatus::Failed,
                current_error, step_started, &entry.expected, &current);
            success = false;
            if (first_error == ERROR_SUCCESS) first_error = current_error;
            continue;
        }

        if (same_value(current, entry.expected)) {
            record(ipc::AccentDiagnosticStage::OwnershipCheck,
                target_index, ipc::AccentDiagnosticStatus::Succeeded,
                ERROR_SUCCESS, step_started, &entry.expected, &current);
            if (same_value(current, entry.original)) {
                record(ipc::AccentDiagnosticStage::RegistryWrite,
                    target_index, ipc::AccentDiagnosticStatus::Skipped,
                    ERROR_SUCCESS, AccentDiagnosticClock::now(),
                    &entry.original, &current);
                continue;
            }

            step_started = AccentDiagnosticClock::now();
            const bool restored = entry.original.exists
                ? registry_.write(
                    entry.key_path, entry.value_name, entry.original.type,
                    entry.original.data.empty() ? nullptr : entry.original.data.data(),
                    entry.original.data.size(), current_error)
                : registry_.erase(entry.key_path, entry.value_name, current_error);
            record(ipc::AccentDiagnosticStage::RegistryWrite,
                target_index,
                restored ? ipc::AccentDiagnosticStatus::Succeeded
                    : ipc::AccentDiagnosticStatus::Failed,
                restored ? ERROR_SUCCESS : current_error,
                step_started, &entry.original, &current);
            if (!restored) {
                success = false;
                if (first_error == ERROR_SUCCESS) first_error = current_error;
                continue;
            }

            RegistryValue readback;
            step_started = AccentDiagnosticClock::now();
            const bool readback_ok = registry_.read(
                entry.key_path, entry.value_name, readback, current_error);
            const bool readback_matches = readback_ok
                && same_value(readback, entry.original);
            const DWORD readback_error = readback_matches ? ERROR_SUCCESS
                : current_error == ERROR_SUCCESS ? ERROR_INVALID_DATA : current_error;
            record(ipc::AccentDiagnosticStage::RegistryReadback,
                target_index,
                readback_matches ? ipc::AccentDiagnosticStatus::Succeeded
                    : ipc::AccentDiagnosticStatus::Failed,
                readback_error, step_started, &entry.original, &readback);
            if (!readback_matches) {
                success = false;
                if (first_error == ERROR_SUCCESS) first_error = readback_error;
                continue;
            }
            changed = true;
        } else if (!same_value(current, entry.original)) {
            // Windows or the user changed this value after our last write.
            // It no longer belongs to the bridge, so preserve it.
            ownership_conflict = true;
            record(ipc::AccentDiagnosticStage::OwnershipCheck,
                target_index, ipc::AccentDiagnosticStatus::Skipped,
                ERROR_SUCCESS, step_started, &entry.expected, &current);
        } else {
            record(ipc::AccentDiagnosticStage::OwnershipCheck,
                target_index, ipc::AccentDiagnosticStatus::Succeeded,
                ERROR_SUCCESS, step_started, &entry.expected, &current);
            record(ipc::AccentDiagnosticStage::RegistryWrite,
                target_index, ipc::AccentDiagnosticStatus::Skipped,
                ERROR_SUCCESS, AccentDiagnosticClock::now(),
                &entry.original, &current);
        }
    }

    if (!success) {
        error_code = first_error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : first_error;
        return false;
    }

    if (changed) {
        step_started = AccentDiagnosticClock::now();
        const bool notified = notifier_.notify(
            std::nullopt, first_error, &last_notification_generation_);
        record(ipc::AccentDiagnosticStage::NotificationQueue,
            ipc::kAccentDiagnosticNoTarget,
            notified ? ipc::AccentDiagnosticStatus::Succeeded
                : ipc::AccentDiagnosticStatus::Failed,
            notified ? ERROR_SUCCESS
                : first_error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : first_error,
            step_started);
        if (!notified) {
            error_code = first_error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : first_error;
            return false;
        }
    }

    step_started = AccentDiagnosticClock::now();
    if (!journal_.clear(error_code)) {
        record(ipc::AccentDiagnosticStage::JournalSave,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            error_code, step_started);
        return false;
    }
    record(ipc::AccentDiagnosticStage::JournalSave,
        ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
        ERROR_SUCCESS, step_started);
    error_code = ERROR_SUCCESS;
    return true;
}

bool WindowsAccentEngine::recover_pending(DWORD& error_code) noexcept {
    bool ownership_conflict = false;
    bool changed = false;
    if (!restore_journal(error_code, ownership_conflict, changed)) {
        recovery_ready_ = false;
        return false;
    }
    recovery_ready_ = true;
    error_code = ERROR_SUCCESS;
    return true;
}

ipc::AccentCapabilitiesPayload WindowsAccentEngine::capabilities() noexcept {
    ipc::AccentCapabilitiesPayload output{};
    output.windows_major = version_.major;
    output.windows_minor = version_.minor;
    output.windows_build = version_.build;

    const bool workstation = version_.product_type == VER_NT_WORKSTATION;
    const bool native_x64 = version_.native_architecture == PROCESSOR_ARCHITECTURE_AMD64;
    const bool windows_11 = version_.major == 10 && version_.build >= 22000;
    if (windows_11) output.flags |= ipc::kAccentCapabilityWindows11;
    if (recovery_ready_) output.flags |= ipc::kAccentCapabilityRecoveryReady;
    if (workstation) output.flags |= ipc::kAccentCapabilityWorkstation;
    if (native_x64) output.flags |= ipc::kAccentCapabilityNativeX64;

    const bool registry_access =
        registry_.can_access(kDwmKey)
        && registry_.can_access(kExplorerAccentKey)
        && registry_.can_access(kDesktopKey)
        && registry_.can_access(kPersonalizeKey);
    if (registry_access) output.flags |= ipc::kAccentCapabilityRegistryAccess;

    std::uint32_t effective_color = 0;
    DWORD dwm_error = ERROR_SUCCESS;
    const bool dwm_query_available =
        notifier_.read_effective_color(effective_color, dwm_error);
    if (dwm_query_available) {
        output.flags |= ipc::kAccentCapabilityDwmQueryAvailable;
    }

    RegistryValue palette;
    DWORD ignored = ERROR_SUCCESS;
    if (registry_.read(kExplorerAccentKey, L"AccentPalette", palette, ignored)
        && palette.exists && palette.type == REG_BINARY && palette.data.size() == 32) {
        output.flags |= ipc::kAccentCapabilityPaletteAvailable;
    }

    if (recovery_ready_ && windows_11 && workstation && native_x64
        && registry_access) {
        output.flags |= ipc::kAccentCapabilitySupported;
        output.provider = ipc::kAccentProviderWindows11RegistryV1;
    }
    return output;
}

ipc::AccentResultPayload WindowsAccentEngine::apply(RgbColor color) noexcept {
    return apply(color, true);
}

ipc::AccentResultPayload WindowsAccentEngine::apply(
    RgbColor color, bool show_start_taskbar) noexcept {
    ipc::AccentResultPayload result{};
    result.windows_build = version_.build;
    result.applied_rgb =
        (static_cast<std::uint32_t>(color.red) << 16)
        | (static_cast<std::uint32_t>(color.green) << 8)
        | static_cast<std::uint32_t>(color.blue);

    auto diagnostic_started = AccentDiagnosticClock::now();
    if (!recovery_ready_) {
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::Preflight,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            ERROR_INVALID_STATE, diagnostic_started);
        result.result = ipc::AccentResultCode::RestoreFailed;
        result.win32_error = ERROR_INVALID_STATE;
        return result;
    }
    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::Preflight,
        ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
        ERROR_SUCCESS, diagnostic_started);

    diagnostic_started = AccentDiagnosticClock::now();
    const auto capability = capabilities();
    if ((capability.flags & ipc::kAccentCapabilitySupported) == 0) {
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::CapabilityCheck,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            ERROR_NOT_SUPPORTED, diagnostic_started);
        result.result = ipc::AccentResultCode::Unsupported;
        result.win32_error = ERROR_NOT_SUPPORTED;
        return result;
    }
    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::CapabilityCheck,
        ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
        ERROR_SUCCESS, diagnostic_started);

    DWORD error = ERROR_SUCCESS;
    RecoveryJournalData journal_data;
    diagnostic_started = AccentDiagnosticClock::now();
    if (!journal_.load(journal_data, error)) {
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalLoad,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            error, diagnostic_started);
        result.result = ipc::AccentResultCode::RestoreFailed;
        result.win32_error = error;
        return result;
    }
    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalLoad,
        ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
        ERROR_SUCCESS, diagnostic_started);

    const bool had_active_session = journal_data.accent_active;
    try {
        if (journal_data.accent_active) {
            diagnostic_started = AccentDiagnosticClock::now();
            if (!validate_journal(journal_data)) {
                append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalValidation,
                    ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
                    ERROR_INVALID_DATA, diagnostic_started);
                result.result = ipc::AccentResultCode::RestoreFailed;
                result.win32_error = ERROR_INVALID_DATA;
                return result;
            }
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalValidation,
                ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
                ERROR_SUCCESS, diagnostic_started);

            // A mismatch means Windows or the user changed this value since
            // the previous apply. Adopt that value as the new restore baseline.
            for (auto& entry : journal_data.accent_entries) {
                RegistryValue current;
                diagnostic_started = AccentDiagnosticClock::now();
                const bool read_ok = registry_.read(
                    entry.key_path, entry.value_name, current, error);
                const auto target_index = accent_target_index(entry.key_path, entry.value_name);
                if (!read_ok) {
                    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OwnershipCheck,
                        target_index, ipc::AccentDiagnosticStatus::Failed, error,
                        diagnostic_started, &entry.expected, &current);
                    result.result = ipc::AccentResultCode::RegistryReadFailed;
                    result.win32_error = error;
                    return result;
                }
                if (!same_value(current, entry.expected)) {
                    // A Light-mode neutralization must not replace values
                    // changed externally during the active Accent session.
                    // Ordinary custom-color updates retain the established
                    // behavior of adopting a newly observed restore baseline.
                    if (!show_start_taskbar
                        && !same_value(current, entry.original)) {
                        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OwnershipCheck,
                            target_index, ipc::AccentDiagnosticStatus::Failed, ERROR_REVISION_MISMATCH,
                            diagnostic_started, &entry.expected, &current);
                        result.result = ipc::AccentResultCode::RestoreFailed;
                        result.win32_error = ERROR_REVISION_MISMATCH;
                        result.flags |= ipc::kAccentResultOwnershipConflict;
                        return result;
                    }
                    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OwnershipCheck,
                        target_index, ipc::AccentDiagnosticStatus::Succeeded,
                        ERROR_SUCCESS, diagnostic_started, &entry.expected, &current);
                    entry.original = std::move(current);
                    continue;
                }
                append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OwnershipCheck,
                    target_index, ipc::AccentDiagnosticStatus::Succeeded,
                    ERROR_SUCCESS, diagnostic_started, &entry.expected, &current);
            }
        } else {
            journal_data.accent_entries.clear();
            journal_data.accent_entries.reserve(kAccentTargets.size());
            for (std::size_t target_index = 0; target_index < kAccentTargets.size(); ++target_index) {
                const auto& target = kAccentTargets[target_index];
                RecoveryJournalEntry entry;
                entry.key_path = target.key;
                entry.value_name = target.name;
                diagnostic_started = AccentDiagnosticClock::now();
                const bool read_ok = registry_.read(
                    entry.key_path, entry.value_name, entry.original, error);
                if (!read_ok) {
                    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::BaselineRead,
                        static_cast<std::uint32_t>(target_index), ipc::AccentDiagnosticStatus::Failed,
                        error, diagnostic_started, nullptr, &entry.original);
                    result.result = ipc::AccentResultCode::RegistryReadFailed;
                    result.win32_error = error;
                    return result;
                }
                append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::BaselineRead,
                    static_cast<std::uint32_t>(target_index), ipc::AccentDiagnosticStatus::Succeeded,
                    ERROR_SUCCESS, diagnostic_started, nullptr, &entry.original);
                journal_data.accent_entries.push_back(std::move(entry));
            }
        }

        // Upgrade six/seven-entry journals to the latest target set. Capture
        // missing baselines for Start/taskbar prevalence and AccentPalette.
        for (const auto& target : kAccentTargets) {
            const auto existing = std::find_if(
                journal_data.accent_entries.begin(), journal_data.accent_entries.end(),
                [&target](const RecoveryJournalEntry& entry) {
                    return entry.key_path == target.key
                        && entry.value_name == target.name;
                });
            if (existing != journal_data.accent_entries.end()) continue;

            RecoveryJournalEntry entry;
            entry.key_path = target.key;
            entry.value_name = target.name;
            diagnostic_started = AccentDiagnosticClock::now();
            const bool read_ok = registry_.read(
                entry.key_path, entry.value_name, entry.original, error);
            const auto target_index = accent_target_index(entry.key_path, entry.value_name);
            if (!read_ok) {
                append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::BaselineRead,
                    target_index, ipc::AccentDiagnosticStatus::Failed,
                    error, diagnostic_started, nullptr, &entry.original);
                result.result = ipc::AccentResultCode::RegistryReadFailed;
                result.win32_error = error;
                return result;
            }
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::BaselineRead,
                target_index, ipc::AccentDiagnosticStatus::Succeeded,
                ERROR_SUCCESS, diagnostic_started, nullptr, &entry.original);
            entry.expected = entry.original;
            journal_data.accent_entries.push_back(std::move(entry));
        }

        const auto find_baseline = [&journal_data](
            std::wstring_view key, std::wstring_view name) -> const RegistryValue* {
            for (const auto& entry : journal_data.accent_entries) {
                if (entry.key_path == key && entry.value_name == name) {
                    return &entry.original;
                }
            }
            return nullptr;
        };

        const auto* colorization = find_baseline(kDwmKey, L"ColorizationColor");
        const auto* afterglow = find_baseline(kDwmKey, L"ColorizationAfterglow");
        const auto colorization_alpha = static_cast<std::uint8_t>(
            read_dword(colorization, 0xC4000000u) >> 24);
        const auto afterglow_alpha = static_cast<std::uint8_t>(
            read_dword(afterglow, 0xC4000000u) >> 24);

        const std::array<RecoveryJournalEntry, 8> targets{{
            {kDwmKey, L"AccentColor", {},
                make_dword_value(to_abgr(color))},
            {kDwmKey, L"ColorizationColor", {},
                make_dword_value(to_argb(color, colorization_alpha))},
            {kDwmKey, L"ColorizationAfterglow", {},
                make_dword_value(to_argb(color, afterglow_alpha))},
            {kExplorerAccentKey, L"AccentColorMenu", {},
                make_dword_value(to_abgr(color))},
            {kExplorerAccentKey, L"StartColorMenu", {},
                make_dword_value(to_abgr(color))},
            {kDesktopKey, L"AutoColorization", {},
                make_dword_value(0)},
            // Windows 11 "Show accent color on Start and taskbar".
            // Do not change DWM\\ColorPrevalence (title bars/window borders).
            {kPersonalizeKey, L"ColorPrevalence", {},
                make_dword_value(show_start_taskbar ? 1u : 0u)},
            // Start surfaces consume this independent eight-entry RGBA palette.
            {kExplorerAccentKey, L"AccentPalette", {},
                make_accent_palette(color)}
        }};

        auto write_targets = targets;
        if (!show_start_taskbar) {
            // Hide the current Accent before changing any of its RGB values,
            // so neither Start nor the taskbar can briefly display the baseline.
            std::size_t write_index = 1;
            write_targets[0] = targets[6];
            for (std::size_t index = 0; index < targets.size(); ++index) {
                if (index == 6) continue;
                write_targets[write_index++] = targets[index];
            }
        }

        // For a new session, initialize every expected value to its original
        // baseline before enabling recovery. This makes the journal valid even
        // if the first target write has not started yet.
        if (!had_active_session) {
            for (auto& entry : journal_data.accent_entries) {
                entry.expected = entry.original;
            }
        }
        journal_data.accent_active = true;
        diagnostic_started = AccentDiagnosticClock::now();
        if (!journal_.save(journal_data, error)) {
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalSave,
                ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
                error, diagnostic_started);
            result.result = ipc::AccentResultCode::RestoreFailed;
            result.win32_error = error;
            return result;
        }
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalSave,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
            ERROR_SUCCESS, diagnostic_started);

        const auto rollback = [this, &result](ipc::AccentResultCode failure,
                                               DWORD original_error) {
            const auto rollback_started = AccentDiagnosticClock::now();
            DWORD restore_error = ERROR_SUCCESS;
            bool conflict = false;
            bool changed = false;
            if (!restore_journal(restore_error, conflict, changed, &result)) {
                append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::Rollback,
                    ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
                    restore_error, rollback_started);
                recovery_ready_ = false;
                result.result = ipc::AccentResultCode::RestoreFailed;
                result.win32_error = restore_error;
                return;
            }
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::Rollback,
                ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
                ERROR_SUCCESS, rollback_started);
            recovery_ready_ = true;
            result.result = failure;
            result.win32_error = original_error;
            if (conflict) result.flags |= ipc::kAccentResultOwnershipConflict;
        };

        for (const auto& target : write_targets) {
            auto found = std::find_if(
                journal_data.accent_entries.begin(), journal_data.accent_entries.end(),
                [&target](const RecoveryJournalEntry& entry) {
                    return entry.key_path == target.key_path
                        && entry.value_name == target.value_name;
                });
            if (found == journal_data.accent_entries.end()) {
                result.result = ipc::AccentResultCode::RestoreFailed;
                result.win32_error = ERROR_INVALID_DATA;
                return result;
            }

            const RegistryValue previous_expected = found->expected;
            const auto target_index = accent_target_index(target.key_path, target.value_name);
            if (!show_start_taskbar) {
                RegistryValue current;
                diagnostic_started = AccentDiagnosticClock::now();
                const bool read_ok = registry_.read(
                    target.key_path, target.value_name, current, error);
                if (!read_ok) {
                    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OwnershipCheck,
                        target_index, ipc::AccentDiagnosticStatus::Failed,
                        error, diagnostic_started, &previous_expected, &current);
                    rollback(ipc::AccentResultCode::RegistryReadFailed, error);
                    return result;
                }
                if (!same_value(current, previous_expected)
                    && !same_value(current, found->original)) {
                    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OwnershipCheck,
                        target_index, ipc::AccentDiagnosticStatus::Failed,
                        ERROR_REVISION_MISMATCH, diagnostic_started, &previous_expected, &current);
                    rollback(
                        ipc::AccentResultCode::RestoreFailed,
                        ERROR_REVISION_MISMATCH);
                    result.flags |= ipc::kAccentResultOwnershipConflict;
                    return result;
                }
                append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OwnershipCheck,
                    target_index, ipc::AccentDiagnosticStatus::Succeeded,
                    ERROR_SUCCESS, diagnostic_started, &previous_expected, &current);
            }

            // Commit only the next target's expected value before writing it.
            // If a later target fails, recovery still knows which earlier
            // Accent values reached the new color and which retained the old one.
            found->expected = target.expected;
            diagnostic_started = AccentDiagnosticClock::now();
            if (!journal_.save(journal_data, error)) {
                append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalExpectedSave,
                    target_index, ipc::AccentDiagnosticStatus::Failed,
                    error, diagnostic_started, &target.expected);
                rollback(ipc::AccentResultCode::RestoreFailed, error);
                return result;
            }
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalExpectedSave,
                target_index, ipc::AccentDiagnosticStatus::Succeeded,
                ERROR_SUCCESS, diagnostic_started, &target.expected);

            diagnostic_started = AccentDiagnosticClock::now();
            if (!registry_.write(
                    target.key_path, target.value_name, target.expected.type,
                    target.expected.data.data(), target.expected.data.size(), error)) {
                const DWORD write_error = error;
                append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::RegistryWrite,
                    target_index, ipc::AccentDiagnosticStatus::Failed,
                    write_error, diagnostic_started, &target.expected);
                RegistryValue observed;
                DWORD read_error = ERROR_SUCCESS;
                const auto read_started = AccentDiagnosticClock::now();
                if (!registry_.read(
                        target.key_path, target.value_name, observed, read_error)) {
                    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::RegistryReadback,
                        target_index, ipc::AccentDiagnosticStatus::Failed,
                        read_error, read_started, &target.expected, &observed);
                    recovery_ready_ = false;
                    result.result = ipc::AccentResultCode::RestoreFailed;
                    result.win32_error = read_error;
                    return result;
                }
                append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::RegistryReadback,
                    target_index, same_value(observed, previous_expected)
                        ? ipc::AccentDiagnosticStatus::Succeeded
                        : ipc::AccentDiagnosticStatus::Failed,
                    same_value(observed, previous_expected) ? ERROR_SUCCESS : ERROR_INVALID_DATA,
                    read_started, &previous_expected, &observed);
                if (same_value(observed, previous_expected)) {
                    found->expected = previous_expected;
                    const auto save_started = AccentDiagnosticClock::now();
                    if (!journal_.save(journal_data, read_error)) {
                        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalExpectedSave,
                            target_index, ipc::AccentDiagnosticStatus::Failed,
                            read_error, save_started, &previous_expected);
                        recovery_ready_ = false;
                        result.result = ipc::AccentResultCode::RestoreFailed;
                        result.win32_error = read_error;
                        return result;
                    }
                    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalExpectedSave,
                        target_index, ipc::AccentDiagnosticStatus::Succeeded,
                        ERROR_SUCCESS, save_started, &previous_expected);
                }
                rollback(ipc::AccentResultCode::RegistryWriteFailed, write_error);
                return result;
            }
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::RegistryWrite,
                target_index, ipc::AccentDiagnosticStatus::Succeeded,
                ERROR_SUCCESS, diagnostic_started, &target.expected);

            RegistryValue actual;
            diagnostic_started = AccentDiagnosticClock::now();
            const bool readback_ok = registry_.read(
                target.key_path, target.value_name, actual, error);
            const bool readback_matches = readback_ok && same_value(actual, target.expected);
            const DWORD readback_error = readback_matches ? ERROR_SUCCESS
                : error == ERROR_SUCCESS ? ERROR_INVALID_DATA : error;
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::RegistryReadback,
                target_index, readback_matches
                    ? ipc::AccentDiagnosticStatus::Succeeded : ipc::AccentDiagnosticStatus::Failed,
                readback_error, diagnostic_started, &target.expected, &actual);
            if (!readback_matches) {
                rollback(ipc::AccentResultCode::ReadbackMismatch, readback_error);
                return result;
            }
        }

        for (const auto& target : targets) {
            RegistryValue actual;
            diagnostic_started = AccentDiagnosticClock::now();
            const bool readback_ok = registry_.read(
                target.key_path, target.value_name, actual, error);
            const bool readback_matches = readback_ok && same_value(actual, target.expected);
            const DWORD readback_error = readback_matches ? ERROR_SUCCESS
                : error == ERROR_SUCCESS ? ERROR_INVALID_DATA : error;
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::FinalReadback,
                accent_target_index(target.key_path, target.value_name),
                readback_matches
                    ? ipc::AccentDiagnosticStatus::Succeeded : ipc::AccentDiagnosticStatus::Failed,
                readback_error, diagnostic_started, &target.expected, &actual);
            if (!readback_matches) {
                rollback(ipc::AccentResultCode::ReadbackMismatch, readback_error);
                return result;
            }
            if (target.key_path == kExplorerAccentKey
                && target.value_name == L"AccentPalette") {
                // Report paletteUpdated only after its exact registry bytes
                // have passed the final readback verification.
                result.flags |= ipc::kAccentResultPaletteUpdated;
            }
        }
        result.flags |= ipc::kAccentResultReadbackVerified;

        diagnostic_started = AccentDiagnosticClock::now();
        if (!notifier_.notify(result.applied_rgb, error, &result.notification_generation)) {
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::NotificationQueue,
                ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
                error, diagnostic_started);
            rollback(ipc::AccentResultCode::NotificationFailed, error);
            return result;
        }
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::NotificationQueue,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
            ERROR_SUCCESS, diagnostic_started);
        last_notification_generation_ = result.notification_generation;
        result.flags |= ipc::kAccentResultNotificationQueued;

        // DwmGetColorizationColor reports the DWM glass-composition color.
        // Windows may expose a colorization value that differs from the
        // requested shell Accent RGB, so treat it as telemetry rather than
        // requiring an exact match for a successful registry-backed apply.
        std::uint32_t effective_rgb = 0;
        DWORD effective_error = ERROR_SUCCESS;
        diagnostic_started = AccentDiagnosticClock::now();
        if (notifier_.read_effective_color(effective_rgb, effective_error)) {
            result.effective_rgb = effective_rgb;
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::EffectiveColorRead,
                ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
                ERROR_SUCCESS, diagnostic_started);
            if (effective_rgb == result.applied_rgb) {
                result.flags |= ipc::kAccentResultEffectiveStateVerified;
            } else {
                result.flags |= ipc::kAccentResultDwmColorizationMismatch;
            }
        } else {
            append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::EffectiveColorRead,
                ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
                effective_error, diagnostic_started);
        }
        result.flags |= ipc::kAccentResultSnapshotActive;
        result.result = ipc::AccentResultCode::Success;
        result.win32_error = ERROR_SUCCESS;
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OperationCompleted,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
            ERROR_SUCCESS, AccentDiagnosticClock::now());
        return result;
    } catch (...) {
        // A journal may already be committed when allocation or a registry
        // wrapper throws. Require recovery before accepting another apply.
        recovery_ready_ = false;
        result.result = ipc::AccentResultCode::RegistryWriteFailed;
        result.win32_error = ERROR_NOT_ENOUGH_MEMORY;
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OperationCompleted,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            ERROR_NOT_ENOUGH_MEMORY, AccentDiagnosticClock::now());
        return result;
    }
}

ipc::AccentResultPayload WindowsAccentEngine::disable_start_taskbar_accent(
    RgbColor color) noexcept {
    // Preserve the selected Accent values while ColorPrevalence remains
    // disabled for Start/taskbar in Windows Light.
    return apply(color, false);
}

ipc::AccentResultPayload WindowsAccentEngine::restore() noexcept {
    ipc::AccentResultPayload result{};
    result.windows_build = version_.build;
    RecoveryJournalData data;
    DWORD error = ERROR_SUCCESS;
    auto diagnostic_started = AccentDiagnosticClock::now();
    if (!journal_.load(data, error)) {
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalLoad,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            error, diagnostic_started);
        result.result = ipc::AccentResultCode::RestoreFailed;
        result.win32_error = error;
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OperationCompleted,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            error, AccentDiagnosticClock::now());
        return result;
    }
    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::JournalLoad,
        ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
        ERROR_SUCCESS, diagnostic_started);
    const bool had_active_journal = data.accent_active;

    bool ownership_conflict = false;
    bool changed = false;
    diagnostic_started = AccentDiagnosticClock::now();
    if (!restore_journal(error, ownership_conflict, changed, &result)) {
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::RestoreJournal,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            error, diagnostic_started);
        recovery_ready_ = false;
        result.result = ipc::AccentResultCode::RestoreFailed;
        result.win32_error = error;
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OperationCompleted,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Failed,
            error, AccentDiagnosticClock::now());
        return result;
    }
    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::RestoreJournal,
        ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
        ERROR_SUCCESS, diagnostic_started);
    if (had_active_journal && changed) {
        append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::NotificationQueue,
            ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
            ERROR_SUCCESS, AccentDiagnosticClock::now());
    }

    result.result = ipc::AccentResultCode::Success;
    result.win32_error = ERROR_SUCCESS;
    result.notification_generation = last_notification_generation_;
    if (had_active_journal && changed) {
        result.flags |= ipc::kAccentResultNotificationQueued;
    }
    if (ownership_conflict) {
        result.flags |= ipc::kAccentResultOwnershipConflict;
    }
    recovery_ready_ = true;
    append_accent_diagnostic_step(result, ipc::AccentDiagnosticStage::OperationCompleted,
        ipc::kAccentDiagnosticNoTarget, ipc::AccentDiagnosticStatus::Succeeded,
        ERROR_SUCCESS, AccentDiagnosticClock::now());
    return result;
}

} // namespace craybridge::windows
