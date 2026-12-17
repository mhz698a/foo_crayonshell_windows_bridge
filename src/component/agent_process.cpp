#include "agent_process.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <bcrypt.h>
#include "../shared/event_log.h"
#include <sddl.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace craybridge::windows {
namespace {

// The helper must recover the durable journal before it sends HELLO.
constexpr DWORD kPipeConnectTimeoutMs = 15000;
constexpr DWORD kPipeIoTimeoutMs = 10000;
constexpr DWORD kAgentShutdownTimeoutMs = 5000;
constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\CrayonShellWindowsBridge_";

const wchar_t* ipc_operation_name(ipc::MessageType type) noexcept {
    switch (type) {
    case ipc::MessageType::Ping: return L"ping";
    case ipc::MessageType::QueryAccentCapabilities: return L"accent.capabilities";
    case ipc::MessageType::QueryAppearanceCapabilities: return L"appearance.capabilities";
    case ipc::MessageType::QueryAppearanceStatus: return L"appearance.status";
    case ipc::MessageType::ApplyAppearance: return L"appearance.apply";
    case ipc::MessageType::RestoreAppearance: return L"appearance.restore";
    case ipc::MessageType::ApplyAccent: return L"accent.apply";
    case ipc::MessageType::RestoreAccent: return L"accent.restore";
    case ipc::MessageType::DisableAccentStartTaskbar: return L"accent.disable-start-taskbar";
    case ipc::MessageType::QueryTaskbarCapabilities: return L"taskbar.capabilities";
    case ipc::MessageType::SetTaskbarTint: return L"taskbar.apply";
    case ipc::MessageType::RestoreTaskbarTint: return L"taskbar.restore";
    case ipc::MessageType::QueryTaskbarStatus: return L"taskbar.status";
    case ipc::MessageType::QueryWallpaperCapabilities: return L"wallpaper.capabilities";
    case ipc::MessageType::QueryWallpaperStatus: return L"wallpaper.status";
    case ipc::MessageType::ApplyWallpaperImage: return L"wallpaper.apply-image";
    case ipc::MessageType::ApplyWallpaperSolidColor: return L"wallpaper.apply-solid-color";
    case ipc::MessageType::RestoreWallpaper: return L"wallpaper.restore";
    case ipc::MessageType::Shutdown: return L"shutdown";
    default: return L"unknown";
    }
}


bool current_user_security_descriptor(
    PSECURITY_DESCRIPTOR& output,
    unsigned long& error_code) noexcept {
    output = nullptr;
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) {
        error_code = ::GetLastError();
        return false;
    }

    DWORD required = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &required);
    if (required == 0) {
        error_code = ::GetLastError();
        ::CloseHandle(token);
        return false;
    }

    std::vector<std::byte> storage;
    try {
        storage.resize(required);
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        ::CloseHandle(token);
        return false;
    }

    if (!::GetTokenInformation(
            token, TokenUser, storage.data(), required, &required)) {
        error_code = ::GetLastError();
        ::CloseHandle(token);
        return false;
    }
    ::CloseHandle(token);

    const auto* user = reinterpret_cast<const TOKEN_USER*>(storage.data());
    LPWSTR sid = nullptr;
    if (!::ConvertSidToStringSidW(user->User.Sid, &sid)) {
        error_code = ::GetLastError();
        return false;
    }

    std::wstring sddl;
    try {
        sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;";
        sddl += sid;
        sddl += L")";
    } catch (...) {
        ::LocalFree(sid);
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    ::LocalFree(sid);

    if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &output, nullptr)) {
        error_code = ::GetLastError();
        return false;
    }

    error_code = ERROR_SUCCESS;
    return true;
}

bool make_pipe_name(std::wstring& output, unsigned long& error_code) noexcept {
    std::array<unsigned char, 16> random{};
    const NTSTATUS status = ::BCryptGenRandom(
        nullptr, random.data(), static_cast<ULONG>(random.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status != 0) {
        error_code = static_cast<unsigned long>(status);
        return false;
    }

    constexpr wchar_t digits[] = L"0123456789abcdef";
    try {
        output = kPipePrefix;
        output.reserve(output.size() + random.size() * 2);
        for (const unsigned char byte : random) {
            output.push_back(digits[(byte >> 4) & 0x0f]);
            output.push_back(digits[byte & 0x0f]);
        }
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    error_code = ERROR_SUCCESS;
    return true;
}

bool write_all(HANDLE pipe, const void* source, DWORD size,
               unsigned long& error_code) noexcept {
    const auto* bytes = static_cast<const unsigned char*>(source);
    DWORD offset = 0;
    while (offset < size) {
        OVERLAPPED operation{};
        operation.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!operation.hEvent) {
            error_code = ::GetLastError();
            return false;
        }

        DWORD written = 0;
        const BOOL started = ::WriteFile(
            pipe, bytes + offset, size - offset, &written, &operation);
        if (!started && ::GetLastError() == ERROR_IO_PENDING) {
            const DWORD wait = ::WaitForSingleObject(operation.hEvent, kPipeIoTimeoutMs);
            if (wait == WAIT_OBJECT_0) {
                if (!::GetOverlappedResult(pipe, &operation, &written, FALSE)) {
                    error_code = ::GetLastError();
                    ::CloseHandle(operation.hEvent);
                    return false;
                }
            } else {
                error_code = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ::GetLastError();
                ::CancelIoEx(pipe, &operation);
                ::CloseHandle(operation.hEvent);
                return false;
            }
        } else if (!started) {
            error_code = ::GetLastError();
            ::CloseHandle(operation.hEvent);
            return false;
        }
        ::CloseHandle(operation.hEvent);
        if (written == 0) {
            error_code = ERROR_WRITE_FAULT;
            return false;
        }
        offset += written;
    }

    error_code = ERROR_SUCCESS;
    return true;
}

bool read_all(HANDLE pipe, void* destination, DWORD size,
              unsigned long& error_code) noexcept {
    auto* bytes = static_cast<unsigned char*>(destination);
    DWORD offset = 0;
    while (offset < size) {
        OVERLAPPED operation{};
        operation.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!operation.hEvent) {
            error_code = ::GetLastError();
            return false;
        }

        DWORD received = 0;
        const BOOL started = ::ReadFile(
            pipe, bytes + offset, size - offset, &received, &operation);
        if (!started && ::GetLastError() == ERROR_IO_PENDING) {
            const DWORD wait = ::WaitForSingleObject(operation.hEvent, kPipeIoTimeoutMs);
            if (wait == WAIT_OBJECT_0) {
                if (!::GetOverlappedResult(pipe, &operation, &received, FALSE)) {
                    error_code = ::GetLastError();
                    ::CloseHandle(operation.hEvent);
                    return false;
                }
            } else {
                error_code = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ::GetLastError();
                ::CancelIoEx(pipe, &operation);
                ::CloseHandle(operation.hEvent);
                return false;
            }
        } else if (!started) {
            error_code = ::GetLastError();
            ::CloseHandle(operation.hEvent);
            return false;
        }
        ::CloseHandle(operation.hEvent);
        if (received == 0) {
            error_code = ERROR_BROKEN_PIPE;
            return false;
        }
        offset += received;
    }

    error_code = ERROR_SUCCESS;
    return true;
}

bool build_wallpaper_image_payload(
    std::wstring_view path,
    std::vector<std::uint8_t>& output) noexcept {
    if (path.empty() || path.size() > ipc::kMaximumWallpaperPathChars
        || path.find(L'\0') != std::wstring_view::npos) return false;
    try {
        const auto path_chars = static_cast<std::uint32_t>(path.size());
        const std::size_t total = sizeof(ipc::WallpaperImageApplyPrefix)
            + (path.size() + 1) * sizeof(wchar_t);
        if (total > ipc::kMaximumPayloadBytes) return false;
        output.resize(total);
        const ipc::WallpaperImageApplyPrefix prefix{path_chars};
        std::memcpy(output.data(), &prefix, sizeof(prefix));
        std::memcpy(output.data() + sizeof(prefix), path.data(),
            path.size() * sizeof(wchar_t));
        const wchar_t terminator = L'\0';
        std::memcpy(output.data() + sizeof(prefix) + path.size() * sizeof(wchar_t),
            &terminator, sizeof(terminator));
        return true;
    } catch (...) {
        output.clear();
        return false;
    }
}

bool send_frame(
    HANDLE pipe,
    ipc::MessageType type,
    const void* payload,
    std::uint32_t payload_size,
    unsigned long& error_code) noexcept {
    if (!ipc::is_valid_payload_size(type, payload_size)
        || payload_size > ipc::kMaximumPayloadBytes
        || (payload_size != 0 && !payload)) {
        error_code = ERROR_INVALID_PARAMETER;
        return false;
    }
    const auto frame = ipc::make_frame(type, payload_size);
    if (!write_all(pipe, &frame, sizeof(frame), error_code)) return false;
    return payload_size == 0
        || write_all(pipe, payload, payload_size, error_code);
}

bool receive_frame(HANDLE pipe, ipc::FrameHeader& frame,
                   unsigned long& error_code) noexcept {
    if (!read_all(pipe, &frame, sizeof(frame), error_code)) return false;
    if (!ipc::is_valid_frame(frame)) {
        error_code = ERROR_INVALID_DATA;
        return false;
    }
    return true;
}

} // namespace

AgentProcess::~AgentProcess() {
    stop();
}

bool AgentProcess::start(
    const std::filesystem::path& executable,
    const std::filesystem::path& recovery_journal,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pipe_ != INVALID_HANDLE_VALUE || process_ != nullptr) {
        error_code = ERROR_ALREADY_INITIALIZED;
        return false;
    }

    try {
        if (recovery_journal.empty() || !recovery_journal.is_absolute()) {
            error_code = ERROR_INVALID_NAME;
            return false;
        }
        const DWORD attributes = ::GetFileAttributesW(executable.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES
            || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
            || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            error_code = ERROR_FILE_NOT_FOUND;
            return false;
        }

        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!current_user_security_descriptor(descriptor, error_code)) return false;

        SECURITY_ATTRIBUTES security{};
        security.nLength = sizeof(security);
        security.lpSecurityDescriptor = descriptor;
        security.bInheritHandle = FALSE;

        std::wstring pipe_name;
        if (!make_pipe_name(pipe_name, error_code)) {
            ::LocalFree(descriptor);
            return false;
        }

        pipe_ = ::CreateNamedPipeW(
            pipe_name.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1, 4096, 4096, 0, &security);
        ::LocalFree(descriptor);
        if (pipe_ == INVALID_HANDLE_VALUE) {
            error_code = ::GetLastError();
            return false;
        }

        std::wstring command;
        command.reserve(executable.native().size() + pipe_name.size()
            + recovery_journal.native().size() + 64);
        command = L"\"";
        command += executable.native();
        command += L"\" --pipe \"";
        command += pipe_name;
        command += L"\" --journal \"";
        command += recovery_journal.native();
        command += L"\"";

        std::vector<wchar_t> mutable_command;
        mutable_command.assign(command.begin(), command.end());
        mutable_command.push_back(L'\0');

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process_info{};
        const auto working_directory = executable.parent_path().wstring();
        if (!::CreateProcessW(
                executable.c_str(), mutable_command.data(), nullptr, nullptr,
                FALSE, CREATE_NO_WINDOW, nullptr,
                working_directory.empty() ? nullptr : working_directory.c_str(),
                &startup, &process_info)) {
            error_code = ::GetLastError();
            stop_locked();
            return false;
        }
        process_ = process_info.hProcess;
        process_id_ = process_info.dwProcessId;
        ::CloseHandle(process_info.hThread);

        OVERLAPPED connect{};
        connect.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!connect.hEvent) {
            error_code = ::GetLastError();
            stop_locked();
            return false;
        }

        BOOL connected = ::ConnectNamedPipe(pipe_, &connect);
        if (!connected) {
            const DWORD connect_error = ::GetLastError();
            if (connect_error == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (connect_error == ERROR_IO_PENDING) {
                const DWORD wait = ::WaitForSingleObject(connect.hEvent, kPipeConnectTimeoutMs);
                if (wait == WAIT_OBJECT_0) {
                    DWORD ignored = 0;
                    connected = ::GetOverlappedResult(pipe_, &connect, &ignored, FALSE);
                } else {
                    error_code = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ::GetLastError();
                }
            } else {
                error_code = connect_error;
            }
        }
        ::CloseHandle(connect.hEvent);

        if (!connected) {
            if (error_code == ERROR_SUCCESS) error_code = ERROR_PIPE_NOT_CONNECTED;
            stop_locked();
            return false;
        }

        ULONG client_process_id = 0;
        if (!::GetNamedPipeClientProcessId(pipe_, &client_process_id)
            || client_process_id != process_id_) {
            error_code = ::GetLastError();
            if (error_code == ERROR_SUCCESS) error_code = ERROR_ACCESS_DENIED;
            stop_locked();
            return false;
        }

        ipc::FrameHeader hello{};
        if (!receive_frame(pipe_, hello, error_code)
            || hello.type != ipc::MessageType::Hello || hello.payload_size != 0) {
            if (error_code == ERROR_SUCCESS) error_code = ERROR_INVALID_DATA;
            stop_locked();
            return false;
        }

        // Restore the desired system mode before Accent so Custom Color is
        // replayed against the intended dark appearance.
        if (has_desired_appearance_) {
            ipc::AppearanceApplyPayload appearance_request{};
            appearance_request.mode = desired_appearance_mode_;
            ipc::AppearanceResultPayload appearance_response{};
            if (!exchange_locked(
                    ipc::MessageType::ApplyAppearance,
                    &appearance_request, sizeof(appearance_request),
                    ipc::MessageType::AppearanceResult,
                    &appearance_response, sizeof(appearance_response), error_code)
                || appearance_response.result != ipc::AppearanceResultCode::Success) {
                if (error_code == ERROR_SUCCESS) {
                    error_code = appearance_response.win32_error != ERROR_SUCCESS
                        ? appearance_response.win32_error : ERROR_INVALID_STATE;
                }
                stop_locked();
                return false;
            }
        }

        // Native Windows Accent is persistent system personalization and must
        // be re-applied after helper restart regardless of foreground focus.
        if (has_desired_accent_) {
            ipc::AccentApplyPayload accent_request{};
            accent_request.rgb =
                (static_cast<std::uint32_t>(desired_accent_.red) << 16)
                | (static_cast<std::uint32_t>(desired_accent_.green) << 8)
                | static_cast<std::uint32_t>(desired_accent_.blue);
            ipc::AccentResultPayload accent_response{};
            const auto accent_request_type = desired_accent_start_taskbar_visible_
                ? ipc::MessageType::ApplyAccent
                : ipc::MessageType::DisableAccentStartTaskbar;
            if (!exchange_locked(
                    accent_request_type, &accent_request, sizeof(accent_request),
                    ipc::MessageType::AccentResult, &accent_response,
                    sizeof(accent_response), error_code)
                || (!desired_accent_start_taskbar_visible_
                    && accent_response.result != ipc::AccentResultCode::Success)) {
                if (error_code == ERROR_SUCCESS) {
                    error_code = accent_response.win32_error != ERROR_SUCCESS
                        ? accent_response.win32_error : ERROR_INVALID_STATE;
                }
                stop_locked();
                return false;
            }
        }
        if (has_desired_taskbar_) {
            ipc::TaskbarApplyPayload taskbar_request{
                desired_taskbar_rgb_, desired_taskbar_alpha_};
            ipc::TaskbarStatusPayload taskbar_response{};
            if (!exchange_locked(
                    ipc::MessageType::SetTaskbarTint, &taskbar_request,
                    sizeof(taskbar_request), ipc::MessageType::TaskbarStatus,
                    &taskbar_response, sizeof(taskbar_response), error_code)) {
                stop_locked();
                return false;
            }
        }
        if (has_desired_wallpaper_) {
            ipc::WallpaperStatusPayload wallpaper_response{};
            if (!exchange_locked(
                    ipc::MessageType::QueryWallpaperStatus, nullptr, 0,
                    ipc::MessageType::WallpaperStatus, &wallpaper_response,
                    sizeof(wallpaper_response), error_code)) {
                stop_locked();
                return false;
            }
            if ((wallpaper_response.flags
                    & ipc::kWallpaperStatusExternalChangesPreserved) != 0) {
                has_desired_wallpaper_ = false;
                desired_wallpaper_path_.clear();
            } else if (desired_wallpaper_kind_ == 1) {
                std::vector<std::uint8_t> payload;
                if (!build_wallpaper_image_payload(desired_wallpaper_path_, payload)
                    || !exchange_locked(
                        ipc::MessageType::ApplyWallpaperImage, payload.data(),
                        static_cast<std::uint32_t>(payload.size()),
                        ipc::MessageType::WallpaperStatus, &wallpaper_response,
                        sizeof(wallpaper_response), error_code)) {
                    stop_locked();
                    return false;
                }
            } else {
                const ipc::WallpaperSolidColorPayload payload{desired_wallpaper_rgb_};
                if (!exchange_locked(
                        ipc::MessageType::ApplyWallpaperSolidColor, &payload,
                        sizeof(payload), ipc::MessageType::WallpaperStatus,
                        &wallpaper_response, sizeof(wallpaper_response), error_code)) {
                    stop_locked();
                    return false;
                }
            }
        }

        error_code = ERROR_SUCCESS;
        return true;
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        stop_locked();
        return false;
    }
}

bool AgentProcess::exchange_locked(
    ipc::MessageType request_type,
    const void* request_payload,
    std::uint32_t request_size,
    ipc::MessageType expected_response_type,
    void* response_payload,
    std::uint32_t response_size,
    unsigned long& error_code) noexcept {
    if (pipe_ == INVALID_HANDLE_VALUE || process_ == nullptr) {
        error_code = ERROR_NOT_CONNECTED;
        return false;
    }
    if (!ipc::is_valid_payload_size(request_type, request_size)
        || response_size != ipc::expected_payload_size(expected_response_type)
        || (request_size != 0 && !request_payload)
        || (response_size != 0 && !response_payload)) {
        error_code = ERROR_INVALID_PARAMETER;
        return false;
    }

    const auto started_at = std::chrono::steady_clock::now();
    const auto report_failure = [&](std::wstring_view phase) noexcept {
        try {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started_at).count();
            const std::wstring details = L"ipcOperation="
                + std::wstring(ipc_operation_name(request_type))
                + L"; phase=" + std::wstring(phase)
                + L"; durationMs=" + std::to_wstring(elapsed)
                + L"; expectedResponse=" + std::to_wstring(
                    static_cast<unsigned int>(expected_response_type))
                + L"; agentPid=" + std::to_wstring(process_id_);
            craybridge::windows::event_log::report(
                error_code == ERROR_CANCELLED
                    ? craybridge::windows::event_log::Level::Information
                    : craybridge::windows::event_log::Level::Error,
                L"AgentProcess", ipc_operation_name(request_type),
                error_code,
                error_code == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error_code),
                process_id_, details);
        } catch (...) {
            ::OutputDebugStringW(L"CrayonShell Windows Bridge: agent IPC diagnostic formatting failed.\n");
        }
        // A timeout or invalid response leaves the byte stream at an unknown
        // frame boundary. Never reuse it for Ping/Shutdown; close it and
        // terminate the helper without sending another IPC frame.
        if (request_type != ipc::MessageType::Shutdown) {
            stop_locked(false);
        }
        return false;
    };

    if (!send_frame(pipe_, request_type, request_payload, request_size, error_code)) {
        return report_failure(L"write-request");
    }

    ipc::FrameHeader response{};
    if (!receive_frame(pipe_, response, error_code)) {
        return report_failure(L"read-response-header");
    }
    if (response.type != expected_response_type || response.payload_size != response_size) {
        error_code = ERROR_INVALID_DATA;
        return report_failure(L"validate-response-header");
    }
    if (response_size != 0
        && !read_all(pipe_, response_payload, response_size, error_code)) {
        return report_failure(L"read-response-payload");
    }

    error_code = ERROR_SUCCESS;
    return true;
}

bool AgentProcess::ping(unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return exchange_locked(
        ipc::MessageType::Ping, nullptr, 0,
        ipc::MessageType::Pong, nullptr, 0, error_code);
}

bool AgentProcess::set_foreground_active(
    bool active, unsigned long& error_code) noexcept {
    // Kept as a compatibility hook for the foreground monitor. Native Windows
    // Accent follows the active theme, not whether foobar2000 owns focus.
    (void)active;
    error_code = ERROR_SUCCESS;
    return true;
}

bool AgentProcess::query_accent_capabilities(
    ipc::AccentCapabilitiesPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return exchange_locked(
        ipc::MessageType::QueryAccentCapabilities, nullptr, 0,
        ipc::MessageType::AccentCapabilities, &output, sizeof(output), error_code);
}

bool AgentProcess::query_accent_diagnostics(
    ipc::AccentDiagnosticsPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return exchange_locked(
        ipc::MessageType::QueryAccentDiagnostics, nullptr, 0,
        ipc::MessageType::AccentDiagnostics, &output, sizeof(output), error_code);
}

bool AgentProcess::apply_accent(
    RgbColor color,
    ipc::AccentResultPayload& output,
    unsigned long& error_code) noexcept {
    ipc::AccentApplyPayload request{};
    request.rgb =
        (static_cast<std::uint32_t>(color.red) << 16)
        | (static_cast<std::uint32_t>(color.green) << 8)
        | static_cast<std::uint32_t>(color.blue);
    std::lock_guard<std::mutex> lock(mutex_);
    desired_accent_ = color;
    has_desired_accent_ = true;
    desired_accent_start_taskbar_visible_ = true;
    return exchange_locked(
        ipc::MessageType::ApplyAccent, &request, sizeof(request),
        ipc::MessageType::AccentResult, &output, sizeof(output), error_code);
}

bool AgentProcess::restore_accent(
    ipc::AccentResultPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    has_desired_accent_ = false;
    desired_accent_start_taskbar_visible_ = true;
    return exchange_locked(
        ipc::MessageType::RestoreAccent, nullptr, 0,
        ipc::MessageType::AccentResult, &output, sizeof(output), error_code);
}

bool AgentProcess::disable_accent_start_taskbar(
    RgbColor color,
    ipc::AccentResultPayload& output,
    unsigned long& error_code) noexcept {
    ipc::AccentApplyPayload request{};
    request.rgb =
        (static_cast<std::uint32_t>(color.red) << 16)
        | (static_cast<std::uint32_t>(color.green) << 8)
        | static_cast<std::uint32_t>(color.blue);
    std::lock_guard<std::mutex> lock(mutex_);
    desired_accent_ = color;
    has_desired_accent_ = true;
    desired_accent_start_taskbar_visible_ = false;
    const bool exchanged = exchange_locked(
        ipc::MessageType::DisableAccentStartTaskbar, &request, sizeof(request),
        ipc::MessageType::AccentResult, &output, sizeof(output), error_code);
    if (exchanged && output.result != ipc::AccentResultCode::Success) {
        // An ownership conflict or rejected write must not become a replay
        // instruction after helper restart.
        has_desired_accent_ = false;
        desired_accent_start_taskbar_visible_ = true;
    }
    return exchanged;
}

bool AgentProcess::query_appearance_capabilities(
    ipc::AppearanceCapabilitiesPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return exchange_locked(
        ipc::MessageType::QueryAppearanceCapabilities, nullptr, 0,
        ipc::MessageType::AppearanceCapabilities,
        &output, sizeof(output), error_code);
}

bool AgentProcess::query_appearance_status(
    ipc::AppearanceStatusPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return exchange_locked(
        ipc::MessageType::QueryAppearanceStatus, nullptr, 0,
        ipc::MessageType::AppearanceStatus,
        &output, sizeof(output), error_code);
}

bool AgentProcess::apply_appearance(
    ipc::AppearanceMode mode,
    ipc::AppearanceResultPayload& output,
    unsigned long& error_code) noexcept {
    if (mode != ipc::AppearanceMode::Dark && mode != ipc::AppearanceMode::Light) {
        error_code = ERROR_INVALID_PARAMETER;
        return false;
    }
    const ipc::AppearanceApplyPayload request{mode};
    std::lock_guard<std::mutex> lock(mutex_);
    const bool exchanged = exchange_locked(
        ipc::MessageType::ApplyAppearance, &request, sizeof(request),
        ipc::MessageType::AppearanceResult, &output, sizeof(output), error_code);
    if (exchanged && output.result == ipc::AppearanceResultCode::Success) {
        desired_appearance_mode_ = mode;
        has_desired_appearance_ = true;
    }
    return exchanged;
}

bool AgentProcess::restore_appearance(
    ipc::AppearanceResultPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    has_desired_appearance_ = false;
    desired_appearance_mode_ = ipc::AppearanceMode::Unknown;
    return exchange_locked(
        ipc::MessageType::RestoreAppearance, nullptr, 0,
        ipc::MessageType::AppearanceResult, &output, sizeof(output), error_code);
}

bool AgentProcess::query_taskbar_capabilities(
    ipc::TaskbarCapabilitiesPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return exchange_locked(
        ipc::MessageType::QueryTaskbarCapabilities, nullptr, 0,
        ipc::MessageType::TaskbarCapabilities, &output, sizeof(output), error_code);
}

bool AgentProcess::apply_taskbar_tint(
    std::uint32_t rgb, std::uint32_t alpha,
    ipc::TaskbarStatusPayload& output,
    unsigned long& error_code) noexcept {
    if ((rgb & 0xff000000u) != 0 || alpha > 255) {
        error_code = ERROR_INVALID_PARAMETER;
        return false;
    }
    ipc::TaskbarApplyPayload request{rgb, alpha};
    std::lock_guard<std::mutex> lock(mutex_);
    desired_taskbar_rgb_ = rgb;
    desired_taskbar_alpha_ = alpha;
    has_desired_taskbar_ = true;
    return exchange_locked(
        ipc::MessageType::SetTaskbarTint, &request, sizeof(request),
        ipc::MessageType::TaskbarStatus, &output, sizeof(output), error_code);
}

bool AgentProcess::restore_taskbar_tint(
    ipc::TaskbarStatusPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    has_desired_taskbar_ = false;
    return exchange_locked(
        ipc::MessageType::RestoreTaskbarTint, nullptr, 0,
        ipc::MessageType::TaskbarStatus, &output, sizeof(output), error_code);
}

bool AgentProcess::query_taskbar_status(
    ipc::TaskbarStatusPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return exchange_locked(
        ipc::MessageType::QueryTaskbarStatus, nullptr, 0,
        ipc::MessageType::TaskbarStatus, &output, sizeof(output), error_code);
}

bool AgentProcess::query_wallpaper_capabilities(
    ipc::WallpaperCapabilitiesPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return exchange_locked(
        ipc::MessageType::QueryWallpaperCapabilities, nullptr, 0,
        ipc::MessageType::WallpaperCapabilities, &output, sizeof(output), error_code);
}

bool AgentProcess::query_wallpaper_status(
    ipc::WallpaperStatusPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool exchanged = exchange_locked(
        ipc::MessageType::QueryWallpaperStatus, nullptr, 0,
        ipc::MessageType::WallpaperStatus, &output, sizeof(output), error_code);
    if (exchanged
        && (output.flags & ipc::kWallpaperStatusExternalChangesPreserved) != 0) {
        has_desired_wallpaper_ = false;
        desired_wallpaper_path_.clear();
    }
    return exchanged;
}

bool AgentProcess::apply_wallpaper_image(
    std::wstring_view path,
    ipc::WallpaperStatusPayload& output,
    unsigned long& error_code) noexcept {
    std::vector<std::uint8_t> payload;
    std::wstring desired_path;
    if (!build_wallpaper_image_payload(path, payload)) {
        error_code = ERROR_INVALID_PARAMETER;
        return false;
    }
    try {
        desired_path.assign(path);
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    desired_wallpaper_kind_ = 1;
    desired_wallpaper_path_ = std::move(desired_path);
    has_desired_wallpaper_ = true;
    const bool exchanged = exchange_locked(
        ipc::MessageType::ApplyWallpaperImage, payload.data(),
        static_cast<std::uint32_t>(payload.size()),
        ipc::MessageType::WallpaperStatus, &output, sizeof(output), error_code);
    if (exchanged && (output.state != ipc::WallpaperState::ImageApplied
        || (output.flags & ipc::kWallpaperStatusExternalChangesPreserved) != 0)) {
        has_desired_wallpaper_ = false;
        desired_wallpaper_path_.clear();
    }
    return exchanged;
}

bool AgentProcess::apply_wallpaper_solid_color(
    std::uint32_t rgb,
    ipc::WallpaperStatusPayload& output,
    unsigned long& error_code) noexcept {
    if ((rgb & 0xff000000u) != 0) {
        error_code = ERROR_INVALID_PARAMETER;
        return false;
    }
    const ipc::WallpaperSolidColorPayload payload{rgb};
    std::lock_guard<std::mutex> lock(mutex_);
    desired_wallpaper_kind_ = 2;
    desired_wallpaper_rgb_ = rgb;
    desired_wallpaper_path_.clear();
    has_desired_wallpaper_ = true;
    const bool exchanged = exchange_locked(
        ipc::MessageType::ApplyWallpaperSolidColor, &payload, sizeof(payload),
        ipc::MessageType::WallpaperStatus, &output, sizeof(output), error_code);
    if (exchanged && (output.state != ipc::WallpaperState::SolidColorApplied
        || (output.flags & ipc::kWallpaperStatusExternalChangesPreserved) != 0)) {
        has_desired_wallpaper_ = false;
    }
    return exchanged;
}

bool AgentProcess::restore_wallpaper(
    ipc::WallpaperStatusPayload& output,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    has_desired_wallpaper_ = false;
    desired_wallpaper_path_.clear();
    desired_wallpaper_kind_ = 0;
    return exchange_locked(
        ipc::MessageType::RestoreWallpaper, nullptr, 0,
        ipc::MessageType::WallpaperStatus, &output, sizeof(output), error_code);
}

void AgentProcess::stop_locked(bool graceful) noexcept {
    if (pipe_ != INVALID_HANDLE_VALUE) {
        // Only send Shutdown when the stream is known to be synchronized.
        if (graceful && process_ != nullptr
            && ::WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) {
            unsigned long ignored = ERROR_SUCCESS;
            (void)exchange_locked(
                ipc::MessageType::Shutdown, nullptr, 0,
                ipc::MessageType::Acknowledgement, nullptr, 0, ignored);
        }
        ::CancelIoEx(pipe_, nullptr);
        ::DisconnectNamedPipe(pipe_);
        ::CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }

    if (process_ != nullptr) {
        const DWORD wait = ::WaitForSingleObject(
            process_, graceful ? kAgentShutdownTimeoutMs : 250u);
        if (wait == WAIT_TIMEOUT) {
            ::TerminateProcess(process_, ERROR_PROCESS_ABORTED);
            (void)::WaitForSingleObject(process_, kAgentShutdownTimeoutMs);
        }
        ::CloseHandle(process_);
        process_ = nullptr;
    }
    process_id_ = 0;
}

void AgentProcess::stop() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_locked();
}

bool AgentProcess::connected() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return pipe_ != INVALID_HANDLE_VALUE && process_ != nullptr
        && ::WaitForSingleObject(process_, 0) == WAIT_TIMEOUT;
}

DWORD AgentProcess::process_id() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return process_id_;
}

} // namespace craybridge::windows
