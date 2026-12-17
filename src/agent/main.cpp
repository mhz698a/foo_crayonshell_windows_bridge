#include <Windows.h>

#include <array>
#include <cstring>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "../shared/agent_ipc_protocol.h"
#include "../shared/color_value.h"
#include "../shared/event_log.h"
#include "../shared/version.h"
#include "taskbar_tint_engine.h"
#include "windows_wallpaper_engine.h"
#include "windows_accent_engine.h"

namespace {

constexpr int kInvalidArgumentsExitCode = 2;
constexpr int kPipeFailureExitCode = 3;
constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\CrayonShellWindowsBridge_";

bool read_all(HANDLE pipe, void* destination, DWORD size) noexcept {
    auto* bytes = static_cast<unsigned char*>(destination);
    DWORD offset = 0;
    while (offset < size) {
        DWORD received = 0;
        if (!::ReadFile(pipe, bytes + offset, size - offset, &received, nullptr)
            || received == 0) return false;
        offset += received;
    }
    return true;
}

bool write_all(HANDLE pipe, const void* source, DWORD size) noexcept {
    const auto* bytes = static_cast<const unsigned char*>(source);
    DWORD offset = 0;
    while (offset < size) {
        DWORD written = 0;
        if (!::WriteFile(pipe, bytes + offset, size - offset, &written, nullptr)
            || written == 0) return false;
        offset += written;
    }
    return true;
}

bool send_message(
    HANDLE pipe,
    craybridge::windows::ipc::MessageType type,
    const void* payload = nullptr,
    std::uint32_t payload_size = 0) noexcept {
    using namespace craybridge::windows::ipc;
    if (!is_valid_payload_size(type, payload_size)
        || payload_size > kMaximumPayloadBytes
        || (payload_size != 0 && !payload)) return false;

    const auto frame = make_frame(type, payload_size);
    return write_all(pipe, &frame, sizeof(frame))
        && (payload_size == 0 || write_all(pipe, payload, payload_size));
}

bool is_expected_pipe(std::wstring_view name) noexcept {
    constexpr std::wstring_view prefix{kPipePrefix};
    return name.size() > prefix.size()
        && name.substr(0, prefix.size()) == prefix
        && name.find_first_of(L"\r\n\t") == std::wstring_view::npos;
}

void report_appearance_restore_result(
    const craybridge::windows::ipc::AccentResultPayload& result,
    std::wstring_view operation) noexcept {
    using namespace craybridge::windows;
    const bool failed = result.result != ipc::AccentResultCode::Success;
    const bool external_changes = (result.flags
        & ipc::kAccentResultOwnershipConflict) != 0;
    if (!failed && !external_changes) return;

    const DWORD error = failed && result.win32_error == ERROR_SUCCESS
        ? ERROR_GEN_FAILURE : result.win32_error;
    event_log::report(
        failed ? event_log::Level::Error : event_log::Level::Warning,
        L"WindowsAppearance", operation,
        error,
        failed ? HRESULT_FROM_WIN32(error) : S_OK,
        0,
        failed
            ? L"Appearance restoration did not complete. The durable recovery journal will be inspected before the helper accepts commands again."
            : L"Windows values changed outside the active Bridge session were preserved instead of being overwritten.");
}

void report_windows_appearance_operation(
    const craybridge::windows::ipc::WindowsAppearanceResultPayload& result,
    std::wstring_view operation) noexcept {
    using namespace craybridge::windows;
    using namespace craybridge::windows::ipc;
    const bool failed = result.result != WindowsAppearanceResultCode::Success;
    const bool external_changes =
        (result.flags & kWindowsAppearanceResultOwnershipConflict) != 0;
    const bool readback =
        (result.flags & kWindowsAppearanceResultReadbackVerified) != 0;
    const bool notified =
        (result.flags & kWindowsAppearanceResultNotificationSent) != 0;
    const bool session =
        (result.flags & kWindowsAppearanceResultSnapshotActive) != 0;
    const bool taskbar_suppressed =
        (result.flags & kWindowsAppearanceResultTaskbarAccentSuppressed) != 0;

    std::array<wchar_t, 8> color{};
    _snwprintf_s(color.data(), color.size(), _TRUNCATE, L"#%06X",
        static_cast<unsigned int>(result.requested_rgb & 0x00ffffffu));
    const wchar_t* mode = result.requested_mode == WindowsAppearanceMode::LightTaskbarNeutral
        ? L"light-taskbar" : L"dark-accent";
    std::wstring details =
        std::wstring(L"mode=") + mode
        + L"; accent=" + color.data()
        + L"; result=" + std::to_wstring(static_cast<std::uint32_t>(result.result))
        + L"; appsUseLightTheme=" + std::to_wstring(result.apps_use_light_theme)
        + L"; systemUsesLightTheme=" + std::to_wstring(result.system_uses_light_theme)
        + L"; taskbarAccentVisible=" + (result.taskbar_accent_visible ? L"true" : L"false")
        + L"; readbackVerified=" + (readback ? L"true" : L"false")
        + L"; notificationSent=" + (notified ? L"true" : L"false")
        + L"; sessionActive=" + (session ? L"true" : L"false")
        + L"; taskbarAccentSuppressed=" + (taskbar_suppressed ? L"true" : L"false")
        + L"; externalChangesPreserved=" + (external_changes ? L"true" : L"false")
        + L"; resultFlags=" + std::to_wstring(result.flags);

    const DWORD error = failed && result.win32_error == ERROR_SUCCESS
        ? ERROR_GEN_FAILURE : result.win32_error;
    event_log::report(
        failed ? event_log::Level::Error
            : external_changes ? event_log::Level::Warning : event_log::Level::Information,
        L"WindowsAppearance", operation,
        error,
        failed ? HRESULT_FROM_WIN32(error) : S_OK,
        0,
        details);
}


std::filesystem::path executable_directory() {
    std::array<wchar_t, 32768> path{};
    const DWORD length = ::GetModuleFileNameW(
        nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    return std::filesystem::path(std::wstring_view(path.data(), length)).parent_path();
}

int run_agent(
    std::wstring_view pipe_name,
    const std::filesystem::path& journal_path) {
    using namespace craybridge::windows;
    using ipc::MessageType;

    if (!is_expected_pipe(pipe_name) || journal_path.empty()
        || !journal_path.is_absolute()) {
        std::wcerr << L"Invalid bridge startup arguments.\n";
        return kInvalidArgumentsExitCode;
    }

    const HRESULT apartment_result = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    struct ComApartmentGuard {
        bool initialized = false;
        ~ComApartmentGuard() { if (initialized) ::CoUninitialize(); }
    } com_apartment{SUCCEEDED(apartment_result)};
    if (FAILED(apartment_result)) {
        craybridge::windows::event_log::report(
            craybridge::windows::event_log::Level::Error,
            L"WindowsAgent", L"initialize-com-apartment",
            HRESULT_CODE(apartment_result), apartment_result, 0,
            L"Windows Wallpaper Engine could not initialize its COM apartment.");
    }

    WindowsWallpaperEngine wallpaper(
        default_wallpaper_recovery_journal_path(journal_path));
    DWORD wallpaper_error = ERROR_SUCCESS;
    if (SUCCEEDED(apartment_result)) {
        if (!wallpaper.initialize(wallpaper_error)) {
            craybridge::windows::event_log::report(
                craybridge::windows::event_log::Level::Error,
                L"WindowsAgent", L"initialize-wallpaper-engine", wallpaper_error,
                HRESULT_FROM_WIN32(wallpaper_error), 0,
                L"Windows Wallpaper Engine is unavailable; wallpaper commands will be rejected.");
        } else if (!wallpaper.recover_pending(wallpaper_error)) {
            craybridge::windows::event_log::report(
                craybridge::windows::event_log::Level::Error,
                L"WindowsAgent", L"recover-wallpaper-journal", wallpaper_error,
                HRESULT_FROM_WIN32(wallpaper_error), 0,
                L"Wallpaper commands remain disabled until the durable wallpaper journal is reconciled.");
        }
    }

    WindowsRegistryStore registry;
    WindowsSettingsNotifier notifier;
    WindowsRecoveryJournalStore journal(journal_path);
    WindowsAccentEngine accent(
        registry, notifier, journal, detect_windows_version());
    DWORD recovery_error = ERROR_SUCCESS;
    if (!accent.recover_pending(recovery_error)) {
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"WindowsAgent", L"recover-accent-journal", recovery_error,
            HRESULT_FROM_WIN32(recovery_error), 0,
            L"Accent requests remain disabled until the durable recovery journal can be reconciled.");
    }

    TaskbarTintEngine taskbar_tint;
    unsigned long taskbar_start_error = ERROR_SUCCESS;
    const auto helper_directory = executable_directory();
    if (helper_directory.empty()
        || !taskbar_tint.start(
            helper_directory / L"CrayonShell.ExplorerTAP.dll",
            taskbar_start_error)) {
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"WindowsAgent", L"start-taskbar-tint-engine",
            helper_directory.empty() ? ERROR_PATH_NOT_FOUND : taskbar_start_error,
            S_OK, 0,
            L"Taskbar Tint worker could not start or resolve the adjacent ExplorerTAP DLL.");
    }

    std::wstring name(pipe_name);
    if (!::WaitNamedPipeW(name.c_str(), 5000)) {
        const DWORD error = ::GetLastError();
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"WindowsAgent", L"wait-for-component-pipe", error,
            HRESULT_FROM_WIN32(error), 0,
            L"Windows agent could not find the component's authenticated local IPC pipe.");
        std::wcerr << L"Bridge pipe was not available.\n";
        return kPipeFailureExitCode;
    }

    HANDLE pipe = ::CreateFileW(
        name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        const DWORD error = ::GetLastError();
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"WindowsAgent", L"connect-component-pipe", error,
            HRESULT_FROM_WIN32(error), 0,
            L"CreateFileW could not open the component's authenticated local IPC pipe.");
        std::wcerr << L"Unable to connect to the bridge pipe.\n";
        return kPipeFailureExitCode;
    }

    DWORD mode = PIPE_READMODE_BYTE;
    if (!::SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)
        || !send_message(pipe, MessageType::Hello)) {
        const DWORD error = ::GetLastError();
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"WindowsAgent", L"initialize-component-pipe-session", error,
            HRESULT_FROM_WIN32(error), 0,
            L"Could not configure the component pipe or send the Windows agent HELLO frame.");
        ::CloseHandle(pipe);
        return kPipeFailureExitCode;
    }

    int exit_code = 0;
    bool orderly_shutdown = false;
    for (;;) {
        ipc::FrameHeader request{};
        if (!read_all(pipe, &request, sizeof(request))
            || !ipc::is_valid_frame(request)) {
            exit_code = kPipeFailureExitCode;
            break;
        }

        switch (request.type) {
        case MessageType::Ping:
            if (!send_message(pipe, MessageType::Pong)) exit_code = kPipeFailureExitCode;
            break;

        case MessageType::QueryAccentCapabilities: {
            const auto capabilities = accent.capabilities();
            if (!send_message(pipe, MessageType::AccentCapabilities,
                    &capabilities, sizeof(capabilities))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::ApplyAccent: {
            ipc::AccentApplyPayload payload{};
            if (!read_all(pipe, &payload, sizeof(payload))) {
                exit_code = kPipeFailureExitCode;
                break;
            }
            if ((payload.rgb & 0xFF000000u) != 0) {
                ipc::AccentResultPayload invalid{};
                invalid.result = ipc::AccentResultCode::Unsupported;
                invalid.win32_error = ERROR_INVALID_PARAMETER;
                invalid.windows_build = detect_windows_version().build;
                if (!send_message(pipe, MessageType::AccentResult, &invalid, sizeof(invalid))) {
                    exit_code = kPipeFailureExitCode;
                }
                break;
            }
            const RgbColor color{
                static_cast<std::uint8_t>((payload.rgb >> 16) & 0xff),
                static_cast<std::uint8_t>((payload.rgb >> 8) & 0xff),
                static_cast<std::uint8_t>(payload.rgb & 0xff)
            };
            const auto result = accent.apply(color);
            if (!send_message(pipe, MessageType::AccentResult, &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::RestoreAccent: {
            const auto result = accent.restore();
            if (!send_message(pipe, MessageType::AccentResult, &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::QueryWindowsAppearanceCapabilities: {
            const auto capabilities = accent.appearance_capabilities();
            if (!send_message(pipe, MessageType::WindowsAppearanceCapabilities,
                    &capabilities, sizeof(capabilities))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::QueryWindowsAppearanceStatus: {
            const auto status = accent.appearance_status();
            if (!send_message(pipe, MessageType::WindowsAppearanceStatus,
                    &status, sizeof(status))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::ApplyWindowsAppearance: {
            ipc::WindowsAppearanceApplyPayload payload{};
            if (!read_all(pipe, &payload, sizeof(payload))) {
                exit_code = kPipeFailureExitCode;
                break;
            }
            const auto result = accent.apply_appearance(payload.mode, payload.accent_rgb);
            report_windows_appearance_operation(result, L"apply");
            if (!send_message(pipe, MessageType::WindowsAppearanceResult,
                    &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::RestoreWindowsAppearance: {
            const auto result = accent.restore_appearance();
            report_windows_appearance_operation(result, L"restore");
            if (!send_message(pipe, MessageType::WindowsAppearanceResult,
                    &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::QueryTaskbarCapabilities: {
            const auto capabilities = taskbar_tint.capabilities();
            if (!send_message(pipe, MessageType::TaskbarCapabilities,
                    &capabilities, sizeof(capabilities))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::SetTaskbarTint: {
            ipc::TaskbarApplyPayload payload{};
            if (!read_all(pipe, &payload, sizeof(payload))) {
                exit_code = kPipeFailureExitCode;
                break;
            }
            const auto result = taskbar_tint.apply(payload.rgb, payload.alpha);
            if (!send_message(pipe, MessageType::TaskbarStatus, &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::RestoreTaskbarTint: {
            const auto result = taskbar_tint.restore();
            if (!send_message(pipe, MessageType::TaskbarStatus, &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::QueryTaskbarStatus: {
            const auto result = taskbar_tint.status();
            if (!send_message(pipe, MessageType::TaskbarStatus, &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::QueryWallpaperCapabilities: {
            const auto result = wallpaper.capabilities();
            if (!send_message(pipe, MessageType::WallpaperCapabilities,
                    &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::QueryWallpaperStatus: {
            const auto result = wallpaper.status();
            if (!send_message(pipe, MessageType::WallpaperStatus,
                    &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::ApplyWallpaperImage: {
            std::vector<std::uint8_t> payload;
            try {
                payload.resize(request.payload_size);
            } catch (...) {
                exit_code = kPipeFailureExitCode;
                break;
            }
            if (!read_all(pipe, payload.data(), request.payload_size)) {
                exit_code = kPipeFailureExitCode;
                break;
            }

            ipc::WallpaperImageApplyPrefix prefix{};
            std::memcpy(&prefix, payload.data(), sizeof(prefix));
            const std::size_t expected_size = sizeof(prefix)
                + (static_cast<std::size_t>(prefix.path_chars) + 1u) * sizeof(wchar_t);
            ipc::WallpaperStatusPayload result{};
            if (prefix.path_chars == 0
                || prefix.path_chars > ipc::kMaximumWallpaperPathChars
                || expected_size != payload.size()) {
                result.state = ipc::WallpaperState::Error;
                result.hresult = static_cast<std::uint32_t>(E_INVALIDARG);
                result.win32_error = ERROR_INVALID_DATA;
            } else {
                const auto* path_data = reinterpret_cast<const wchar_t*>(
                    payload.data() + sizeof(prefix));
                if (path_data[prefix.path_chars] != L'\0') {
                    result.state = ipc::WallpaperState::Error;
                    result.hresult = static_cast<std::uint32_t>(E_INVALIDARG);
                    result.win32_error = ERROR_INVALID_DATA;
                } else {
                    try {
                        const std::wstring path(path_data, prefix.path_chars);
                        result = wallpaper.apply_image(path);
                    } catch (...) {
                        result.state = ipc::WallpaperState::Error;
                        result.hresult = static_cast<std::uint32_t>(E_OUTOFMEMORY);
                        result.win32_error = ERROR_NOT_ENOUGH_MEMORY;
                    }
                }
            }
            if (!send_message(pipe, MessageType::WallpaperStatus, &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::ApplyWallpaperSolidColor: {
            ipc::WallpaperSolidColorPayload payload{};
            if (!read_all(pipe, &payload, sizeof(payload))) {
                exit_code = kPipeFailureExitCode;
                break;
            }
            const auto result = wallpaper.apply_solid_color(payload.rgb);
            if (!send_message(pipe, MessageType::WallpaperStatus, &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::RestoreWallpaper: {
            const auto result = wallpaper.restore();
            if (!send_message(pipe, MessageType::WallpaperStatus, &result, sizeof(result))) {
                exit_code = kPipeFailureExitCode;
            }
            break;
        }

        case MessageType::Shutdown: {
            const auto wallpaper_result = wallpaper.restore();
            if (wallpaper_result.state == ipc::WallpaperState::Error) {
                craybridge::windows::event_log::report(
                    craybridge::windows::event_log::Level::Error,
                    L"WindowsAgent", L"restore-wallpaper-on-shutdown",
                    wallpaper_result.win32_error,
                    static_cast<HRESULT>(wallpaper_result.hresult), 0,
                    L"Wallpaper state could not be restored during orderly shutdown.");
            }
            taskbar_tint.stop();
            const auto appearance_restore = accent.restore();
            report_appearance_restore_result(
                appearance_restore, L"restore-appearance-on-shutdown");
            if (!send_message(pipe, MessageType::Acknowledgement)) {
                exit_code = kPipeFailureExitCode;
            }
            orderly_shutdown = true;
            break;
        }

        default:
            exit_code = kPipeFailureExitCode;
            break;
        }

        if (exit_code != 0 || orderly_shutdown) break;
    }

    if (!orderly_shutdown) {
        // Durable wallpaper recovery remains available if restoring here fails.
        (void)wallpaper.restore();
        // The Explorer TAP restores its XAML brushes when this channel closes.
        taskbar_tint.stop();
        const auto appearance_restore = accent.restore();
        report_appearance_restore_result(
            appearance_restore, L"restore-appearance-after-ipc-loss");
    }
    ::CloseHandle(pipe);
    return exit_code;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--version") {
        std::wcout
            << L"CrayonShell.WindowsAgent "
            << CRAYONSHELL_WINDOWS_BRIDGE_VERSION
            << L" (protocol "
            << craybridge::windows::ipc::kProtocolMajor
            << L"."
            << craybridge::windows::ipc::kProtocolMinor
            << L")\n";
        return 0;
    }

    if (argc == 5
        && std::wstring_view(argv[1]) == L"--pipe"
        && std::wstring_view(argv[3]) == L"--journal") {
        return run_agent(argv[2], std::filesystem::path(argv[4]));
    }

    std::wcerr
        << L"Usage: CrayonShell.WindowsAgent.exe --version | "
        << L"--pipe <local-pipe> --journal <absolute-path>\n";
    return kInvalidArgumentsExitCode;
}
