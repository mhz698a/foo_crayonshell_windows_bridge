#include <Windows.h>

#include <array>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

#include "../shared/agent_ipc_protocol.h"
#include "../shared/color_value.h"
#include "../shared/event_log.h"
#include "../shared/version.h"
#include "taskbar_tint_engine.h"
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
    if (payload_size != expected_payload_size(type)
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

        case MessageType::Shutdown: {
            taskbar_tint.stop();
            (void)accent.restore();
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
        // The Explorer TAP restores its XAML brushes when this channel closes.
        taskbar_tint.stop();
        (void)accent.restore();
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
