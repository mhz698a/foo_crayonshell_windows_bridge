#include "taskbar_tint_engine.h"

#include "../shared/event_log.h"
#include "../taskbar_tap/constants.h"
#include "../taskbar_tap/taskbar_tap_protocol.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <winternl.h>
#include <bcrypt.h>
#include <sddl.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <shlobj.h>

#include <array>
#include <chrono>
#include <cwchar>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace craybridge::windows {
namespace {

// Explorer's TAP can spend up to 30 seconds retrying XAML Diagnostics and
// another 35 seconds waiting for AdviseVisualTreeChange before it opens the
// named pipe. Keep the host side alive for the complete initialization window.
constexpr DWORD kConnectTimeoutMs = 90000;
constexpr DWORD kPipeIoTimeoutMs = 4000;
constexpr DWORD kRetryIntervalMs = 250;
constexpr DWORD kTaskbarDiscoveryTimeoutMs = 30000;
constexpr wchar_t kExternalExecutable[] = L"TranslucentTB.exe";

bool overlapped_transfer(HANDLE pipe, void* bytes, DWORD size,
                          bool writing, unsigned long& error_code) noexcept {
    DWORD offset = 0;
    auto* buffer = static_cast<std::uint8_t*>(bytes);
    while (offset < size) {
        OVERLAPPED operation{};
        operation.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!operation.hEvent) { error_code = ::GetLastError(); return false; }

        DWORD transferred = 0;
        const BOOL started = writing
            ? ::WriteFile(pipe, buffer + offset, size - offset, &transferred, &operation)
            : ::ReadFile(pipe, buffer + offset, size - offset, &transferred, &operation);

        if (!started && ::GetLastError() == ERROR_IO_PENDING) {
            const DWORD wait = ::WaitForSingleObject(operation.hEvent, kPipeIoTimeoutMs);
            if (wait != WAIT_OBJECT_0) {
                error_code = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ::GetLastError();
                ::CancelIoEx(pipe, &operation);
                ::CloseHandle(operation.hEvent);
                return false;
            }
            if (!::GetOverlappedResult(pipe, &operation, &transferred, FALSE)) {
                error_code = ::GetLastError();
                ::CloseHandle(operation.hEvent);
                return false;
            }
        } else if (!started) {
            error_code = ::GetLastError();
            ::CloseHandle(operation.hEvent);
            return false;
        }
        ::CloseHandle(operation.hEvent);
        if (transferred == 0) {
            error_code = writing ? ERROR_WRITE_FAULT : ERROR_BROKEN_PIPE;
            return false;
        }
        offset += transferred;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool write_all(HANDLE pipe, const void* source, DWORD size,
               unsigned long& error_code) noexcept {
    return overlapped_transfer(pipe, const_cast<void*>(source), size, true, error_code);
}

bool read_all(HANDLE pipe, void* destination, DWORD size,
              unsigned long& error_code) noexcept {
    return overlapped_transfer(pipe, destination, size, false, error_code);
}

bool current_user_pipe_security(PSECURITY_DESCRIPTOR& output,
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
        ::CloseHandle(token);
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    if (!::GetTokenInformation(token, TokenUser, storage.data(), required, &required)) {
        error_code = ::GetLastError();
        ::CloseHandle(token);
        return false;
    }
    ::CloseHandle(token);

    LPWSTR sid = nullptr;
    const auto* user = reinterpret_cast<const TOKEN_USER*>(storage.data());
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

bool random_token(std::wstring& output, unsigned long& error_code) noexcept {
    std::array<std::uint8_t, 16> random{};
    const NTSTATUS status = ::BCryptGenRandom(
        nullptr, random.data(), static_cast<ULONG>(random.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status != 0) {
        error_code = static_cast<unsigned long>(status);
        return false;
    }
    constexpr wchar_t digits[] = L"0123456789abcdef";
    try {
        output.clear();
        output.reserve(random.size() * 2);
        for (const auto byte : random) {
            output.push_back(digits[(byte >> 4) & 0xf]);
            output.push_back(digits[byte & 0xf]);
        }
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

bool process_image_path(DWORD pid, std::wstring& output) noexcept {
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    std::wstring path(32768, L'\0');
    DWORD chars = static_cast<DWORD>(path.size());
    const BOOL ok = ::QueryFullProcessImageNameW(process, 0, path.data(), &chars);
    const DWORD error = ok ? ERROR_SUCCESS : ::GetLastError();
    ::CloseHandle(process);
    if (!ok) {
        SetLastError(error);
        return false;
    }
    path.resize(chars);
    try { output = std::move(path); } catch (...) { ::SetLastError(ERROR_NOT_ENOUGH_MEMORY); return false; }
    return true;
}

bool is_system_explorer_path(std::wstring_view path) noexcept {
    std::array<wchar_t, 32768> windows_directory{};
    const UINT length = ::GetWindowsDirectoryW(
        windows_directory.data(), static_cast<UINT>(windows_directory.size()));
    if (length == 0 || length >= windows_directory.size()) return false;
    constexpr std::wstring_view suffix = L"\\explorer.exe";
    if (path.size() != length + suffix.size()) return false;
    return _wcsnicmp(windows_directory.data(), path.data(), length) == 0
        && _wcsnicmp(suffix.data(), path.data() + length, suffix.size()) == 0;
}

bool get_local_app_data(std::filesystem::path& output) noexcept {
    PWSTR raw = nullptr;
    const HRESULT hr = ::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT,
        nullptr, &raw);
    if (FAILED(hr)) return false;
    try {
        output = raw;
    } catch (...) {
        ::CoTaskMemFree(raw);
        return false;
    }
    ::CoTaskMemFree(raw);
    return true;
}

bool read_tap_result(HANDLE pipe, taskbar_tap::ResultPayload& response,
                     unsigned long& error_code) noexcept {
    taskbar_tap::FrameHeader header{};
    if (!read_all(pipe, &header, sizeof(header), error_code)
        || !taskbar_tap::valid_frame(header)
        || header.type != taskbar_tap::MessageType::Result) {
        if (error_code == ERROR_SUCCESS) error_code = ERROR_INVALID_DATA;
        return false;
    }
    return read_all(pipe, &response, sizeof(response), error_code);
}

} // namespace

TaskbarTintEngine::~TaskbarTintEngine() {
    stop();
}

bool TaskbarTintEngine::start(
    const std::filesystem::path& tap_dll,
    unsigned long& error_code) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) {
        error_code = ERROR_ALREADY_INITIALIZED;
        return false;
    }
    const DWORD attributes = ::GetFileAttributesW(tap_dll.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES
        || (attributes & FILE_ATTRIBUTE_DIRECTORY)
        || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        error_code = ERROR_FILE_NOT_FOUND;
        return false;
    }
    try {
        tap_dll_path_ = tap_dll;
        stopping_ = false;
        started_ = true;
        worker_ = std::thread([this] { worker_loop(); });
    } catch (...) {
        started_ = false;
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    error_code = ERROR_SUCCESS;
    return true;
}

void TaskbarTintEngine::stop() noexcept {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_) return;
        stopping_ = true;
        condition_.notify_all();
    }
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = false;
    stopping_ = false;
}

ipc::TaskbarCapabilitiesPayload TaskbarTintEngine::capabilities() noexcept {
    ipc::TaskbarCapabilitiesPayload result{};
    // The helper is built x64 and the provider is explicitly native x64 only.
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    auto get_version = ntdll ? reinterpret_cast<RtlGetVersionFn>(
        ::GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    bool workstation = false;
    if (get_version) {
        OSVERSIONINFOEXW info{};
        info.dwOSVersionInfoSize = sizeof(info);
        if (get_version(reinterpret_cast<PRTL_OSVERSIONINFOW>(&info)) == 0) {
            result.windows_build = info.dwBuildNumber;
            workstation = info.wProductType == VER_NT_WORKSTATION;
        }
    }

    result.provider = ipc::kTaskbarTintProviderTranslucentTbXaml;
    if (result.windows_build >= 22000) result.flags |= ipc::kTaskbarCapabilityWindows11;
    if (workstation) result.flags |= ipc::kTaskbarCapabilityWorkstation;
    if (workstation) result.flags |= ipc::kTaskbarCapabilityWorkstation;
    SYSTEM_INFO system{};
    ::GetNativeSystemInfo(&system);
    if (system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) {
        result.flags |= ipc::kTaskbarCapabilityNativeX64;
    }
    ExplorerTarget explorer{};
    unsigned long ignored = ERROR_SUCCESS;
    if (find_explorer(explorer, ignored)) {
        result.flags |= ipc::kTaskbarCapabilityExplorerFound;
        result.explorer_pid = explorer.process_id;
    }
    const DWORD tap_attributes = ::GetFileAttributesW(tap_dll_path_.c_str());
    if (tap_attributes != INVALID_FILE_ATTRIBUTES
        && !(tap_attributes & FILE_ATTRIBUTE_DIRECTORY)
        && !(tap_attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        result.flags |= ipc::kTaskbarCapabilityTapPayloadAvailable;
    }
    if (external_translucent_tb_running()) {
        result.flags |= ipc::kTaskbarCapabilityExternalConflict;
    }
    if ((result.flags & (ipc::kTaskbarCapabilityWindows11
            | ipc::kTaskbarCapabilityWorkstation
            | ipc::kTaskbarCapabilityNativeX64
            | ipc::kTaskbarCapabilityTapPayloadAvailable))
        == (ipc::kTaskbarCapabilityWindows11
            | ipc::kTaskbarCapabilityWorkstation
            | ipc::kTaskbarCapabilityNativeX64
            | ipc::kTaskbarCapabilityTapPayloadAvailable)
        && !(result.flags & ipc::kTaskbarCapabilityExternalConflict)) {
        result.flags |= ipc::kTaskbarCapabilitySupported;
    }

    const auto current = status();
    result.state = static_cast<std::uint32_t>(current.state);
    if (current.explorer_pid != 0) result.explorer_pid = current.explorer_pid;
    return result;
}

ipc::TaskbarStatusPayload TaskbarTintEngine::status() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

ipc::TaskbarStatusPayload TaskbarTintEngine::apply(
    std::uint32_t rgb, std::uint32_t alpha) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if ((rgb & 0xff000000u) != 0 || alpha > 255) {
        auto result = status_;
        result.state = ipc::TaskbarTintState::Error;
        result.win32_error = ERROR_INVALID_PARAMETER;
        return result;
    }
    if (!started_) {
        auto result = status_;
        result.state = ipc::TaskbarTintState::Unsupported;
        result.win32_error = ERROR_NOT_READY;
        return result;
    }

    // A matching request must not create a new job while the existing Explorer
    // hook is injecting, waiting for the taskbar tree, or already applied.
    // Advancing desired_job_id_ during injection cancels the current pipe
    // handshake and can cause repeated hook injection into Explorer.
    const bool same_active_request = desired_active_
        && desired_rgb_ == rgb
        && desired_alpha_ == alpha;
    const bool request_in_progress_or_applied =
        status_.state == ipc::TaskbarTintState::Injecting
        || status_.state == ipc::TaskbarTintState::WaitingForTaskbar
        || status_.state == ipc::TaskbarTintState::Applied;
    if (same_active_request && request_in_progress_or_applied) {
        return status_;
    }

    desired_active_ = true;
    desired_rgb_ = rgb;
    desired_alpha_ = alpha;
    ++desired_job_id_;
    status_.job_id = desired_job_id_;
    status_.applied_rgb = rgb;
    status_.alpha = alpha;
    status_.state = ipc::TaskbarTintState::Injecting;
    status_.win32_error = ERROR_SUCCESS;
    condition_.notify_all();
    return status_;
}

ipc::TaskbarStatusPayload TaskbarTintEngine::restore() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!desired_active_
        && (status_.state == ipc::TaskbarTintState::Disabled
            || status_.state == ipc::TaskbarTintState::Restoring)) {
        return status_;
    }
    desired_active_ = false;
    ++desired_job_id_;
    status_.job_id = desired_job_id_;
    status_.state = ipc::TaskbarTintState::Restoring;
    status_.win32_error = ERROR_SUCCESS;
    condition_.notify_all();
    return status_;
}

bool TaskbarTintEngine::find_explorer(
    ExplorerTarget& output, unsigned long& error_code) noexcept {
    output = {};
    HWND taskbar = ::FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!taskbar) {
        error_code = ERROR_NOT_FOUND;
        return false;
    }
    DWORD pid = 0;
    const DWORD tid = ::GetWindowThreadProcessId(taskbar, &pid);
    if (!tid || !pid) {
        error_code = ::GetLastError();
        return false;
    }
    std::wstring image;
    if (!process_image_path(pid, image) || !is_system_explorer_path(image)) {
        error_code = ERROR_ACCESS_DENIED;
        return false;
    }
    HANDLE process = ::OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_QUERY_INFORMATION | SYNCHRONIZE,
        FALSE, pid);
    if (!process) {
        error_code = ::GetLastError();
        return false;
    }

    USHORT process_machine = IMAGE_FILE_MACHINE_UNKNOWN;
    USHORT native_machine = IMAGE_FILE_MACHINE_UNKNOWN;
    if (!::IsWow64Process2(process, &process_machine, &native_machine)
        || process_machine != IMAGE_FILE_MACHINE_UNKNOWN
        || native_machine != IMAGE_FILE_MACHINE_AMD64) {
        const DWORD architecture_error = ::GetLastError();
        ::CloseHandle(process);
        error_code = architecture_error == ERROR_SUCCESS
            ? ERROR_NOT_SUPPORTED : architecture_error;
        return false;
    }

    output.taskbar = taskbar;
    output.thread_id = tid;
    output.process_id = pid;
    try { output.image_path = std::move(image); } catch (...) {
        ::CloseHandle(process);
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    ::CloseHandle(process);
    error_code = ERROR_SUCCESS;
    return true;
}

bool TaskbarTintEngine::external_translucent_tb_running() noexcept {
    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return true; // Fail closed if process enumeration is unavailable.
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    bool enumerated = ::Process32FirstW(snapshot, &entry) != FALSE;
    if (enumerated) {
        do {
            if (_wcsicmp(entry.szExeFile, kExternalExecutable) == 0
                && entry.th32ProcessID != ::GetCurrentProcessId()) {
                found = true;
                break;
            }
        } while (::Process32NextW(snapshot, &entry));
    }
    const DWORD enumeration_error = ::GetLastError();
    ::CloseHandle(snapshot);
    return found || (!enumerated && enumeration_error != ERROR_NO_MORE_FILES);
}

bool TaskbarTintEngine::connect_to_explorer(
    const ExplorerTarget& target,
    std::uint32_t expected_job_id,
    unsigned long& error_code) noexcept {
    const auto operation_started = std::chrono::steady_clock::now();
    auto stage_started = operation_started;
    std::wstring_view stage = L"generate-session-token";
    const auto enter_stage = [&](std::wstring_view next) noexcept {
        stage = next;
        stage_started = std::chrono::steady_clock::now();
    };
    const auto report_failure = [&]() noexcept {
        try {
            const auto now = std::chrono::steady_clock::now();
            const auto stage_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - stage_started).count();
            const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - operation_started).count();
            const std::wstring details = L"stage=" + std::wstring(stage)
                + L"; stageDurationMs=" + std::to_wstring(stage_ms)
                + L"; totalDurationMs=" + std::to_wstring(total_ms)
                + L"; connectTimeoutMs=" + std::to_wstring(kConnectTimeoutMs)
                + L"; explorerThreadId=" + std::to_wstring(target.thread_id);
            craybridge::windows::event_log::report(
                error_code == ERROR_CANCELLED
                    ? craybridge::windows::event_log::Level::Information
                    : craybridge::windows::event_log::Level::Error,
                L"TaskbarTintEngine", L"connect-explorer-session",
                error_code,
                error_code == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error_code),
                target.process_id, details);
        } catch (...) {
            ::OutputDebugStringW(L"CrayonShell Windows Bridge: Explorer connection diagnostic formatting failed.\n");
        }
        return false;
    };

    try {
    std::wstring token;
    enter_stage(L"generate-session-token");
    if (!random_token(token, error_code)) return report_failure();

    std::filesystem::path local_app_data;
    enter_stage(L"resolve-local-app-data");
    if (!get_local_app_data(local_app_data)) {
        error_code = ERROR_PATH_NOT_FOUND;
        return report_failure();
    }
    enter_stage(L"create-private-session-directory");
    const auto session_directory = local_app_data
        / L"CrayonShell" / L"WindowsBridge" / L"TaskbarTint" / token;
    try {
        std::filesystem::create_directories(session_directory);
    } catch (...) {
        error_code = ERROR_ACCESS_DENIED;
        return report_failure();
    }
    // Keep the copied TAP payload inside a user/SYSTEM-only private session directory.
    enter_stage(L"secure-private-session-directory");
    PSECURITY_DESCRIPTOR directory_descriptor = nullptr;
    if (!current_user_pipe_security(directory_descriptor, error_code)) return report_failure();
    const BOOL secured = ::SetFileSecurityW(session_directory.c_str(),
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        directory_descriptor);
    const DWORD security_error = secured ? ERROR_SUCCESS : ::GetLastError();
    ::LocalFree(directory_descriptor);
    if (!secured) {
        error_code = security_error;
        return report_failure();
    }

    const DWORD directory_attributes = ::GetFileAttributesW(session_directory.c_str());
    if (directory_attributes == INVALID_FILE_ATTRIBUTES
        || !(directory_attributes & FILE_ATTRIBUTE_DIRECTORY)
        || (directory_attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        error_code = ERROR_ACCESS_DENIED;
        return report_failure();
    }

    enter_stage(L"copy-explorer-tap-payload");
    injected_dll_path_ = session_directory
        / (std::wstring(taskbar_tap::kDllPrefix) + token + L".dll");
    if (!::CopyFileW(tap_dll_path_.c_str(), injected_dll_path_.c_str(), FALSE)) {
        error_code = ::GetLastError();
        return report_failure();
    }

    enter_stage(L"create-explorer-tap-pipe");
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!current_user_pipe_security(descriptor, error_code)) return report_failure();

    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;
    attributes.bInheritHandle = FALSE;

    const std::wstring pipe_name = std::wstring(taskbar_tap::kPipePrefix) + token;
    pipe_ = ::CreateNamedPipeW(
        pipe_name.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 4096, 4096, 0, &attributes);
    ::LocalFree(descriptor);
    if (pipe_ == INVALID_HANDLE_VALUE) {
        error_code = ::GetLastError();
        return report_failure();
    }

    enter_stage(L"load-explorer-tap-module");
    tap_module_ = ::LoadLibraryExW(
        injected_dll_path_.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR
            | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!tap_module_) {
        error_code = ::GetLastError();
        return report_failure();
    }
    enter_stage(L"resolve-explorer-tap-hook");
    using HookProc = LRESULT(CALLBACK*)(int, WPARAM, LPARAM);
    auto hook_proc = reinterpret_cast<HookProc>(
        ::GetProcAddress(tap_module_, "CrayonShellTaskbarTintHookProc"));
    if (!hook_proc) {
        error_code = ::GetLastError();
        return report_failure();
    }

    enter_stage(L"install-explorer-thread-hook");
    hook_ = ::SetWindowsHookExW(
        WH_CALLWNDPROC, hook_proc, tap_module_, target.thread_id);
    if (!hook_) {
        error_code = ::GetLastError();
        return report_failure();
    }

    (void)::SendNotifyMessageW(target.taskbar, WM_NULL, 0, 0);

    enter_stage(L"wait-for-explorer-tap-named-pipe");
    OVERLAPPED connect{};
    connect.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!connect.hEvent) {
        error_code = ::GetLastError();
        return report_failure();
    }

    BOOL connected = ::ConnectNamedPipe(pipe_, &connect);
    if (!connected) {
        const DWORD connect_error = ::GetLastError();
        if (connect_error == ERROR_PIPE_CONNECTED) {
            connected = TRUE;
        } else if (connect_error == ERROR_IO_PENDING) {
            const auto deadline = std::chrono::steady_clock::now()
                + std::chrono::milliseconds(kConnectTimeoutMs);
            while (std::chrono::steady_clock::now() < deadline) {
                const DWORD wait = ::WaitForSingleObject(connect.hEvent, 250);
                if (wait == WAIT_OBJECT_0) {
                    DWORD ignored = 0;
                    connected = ::GetOverlappedResult(pipe_, &connect, &ignored, FALSE);
                    if (!connected) error_code = ::GetLastError();
                    break;
                }
                if (wait != WAIT_TIMEOUT) {
                    error_code = ::GetLastError();
                    break;
                }
                bool stopping = false;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    stopping = stopping_ || !desired_active_
                        || desired_job_id_ != expected_job_id;
                }
                if (stopping) {
                    error_code = ERROR_CANCELLED;
                    ::CancelIoEx(pipe_, &connect);
                    (void)::WaitForSingleObject(connect.hEvent, 1000);
                    break;
                }
            }
            if (!connected && error_code == ERROR_SUCCESS) {
                error_code = ERROR_TIMEOUT;
                ::CancelIoEx(pipe_, &connect);
                (void)::WaitForSingleObject(connect.hEvent, 1000);
            }
        } else {
            error_code = connect_error;
        }
    }
    ::CloseHandle(connect.hEvent);

    if (!connected) return report_failure();

    enter_stage(L"validate-explorer-tap-client");
    ULONG client_pid = 0;
    if (!::GetNamedPipeClientProcessId(pipe_, &client_pid)
        || client_pid != target.process_id) {
        error_code = ERROR_ACCESS_DENIED;
        return report_failure();
    }
    std::wstring client_image;
    if (!process_image_path(client_pid, client_image)
        || !is_system_explorer_path(client_image)) {
        error_code = ERROR_ACCESS_DENIED;
        return report_failure();
    }

    enter_stage(L"read-explorer-tap-hello");
    taskbar_tap::FrameHeader hello{};
    if (!read_all(pipe_, &hello, sizeof(hello), error_code)
        || !taskbar_tap::valid_frame(hello)
        || hello.type != taskbar_tap::MessageType::Hello) {
        error_code = ERROR_INVALID_DATA;
        return report_failure();
    }

    // XAML Diagnostics holds the injected module for the lifetime of Explorer.
    if (hook_) {
        ::UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
    if (tap_module_) {
        ::FreeLibrary(tap_module_);
        tap_module_ = nullptr;
    }

    enter_stage(L"open-explorer-process");
    explorer_process_ = ::OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
        FALSE, target.process_id);
    if (!explorer_process_) {
        error_code = ::GetLastError();
        return report_failure();
    }
    connected_explorer_pid_ = target.process_id;
    error_code = ERROR_SUCCESS;
    return true;
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return report_failure();
    }
}

bool TaskbarTintEngine::send_command(
    ipc::MessageType type,
    const ipc::TaskbarApplyPayload* request,
    ipc::TaskbarStatusPayload& response,
    unsigned long& error_code) noexcept {
    if (pipe_ == INVALID_HANDLE_VALUE) {
        error_code = ERROR_NOT_CONNECTED;
        return false;
    }

    taskbar_tap::FrameHeader frame{};
    if (type == ipc::MessageType::SetTaskbarTint) {
        const auto tap_frame = taskbar_tap::make_frame(
            taskbar_tap::MessageType::Apply, sizeof(taskbar_tap::ApplyPayload));
        taskbar_tap::ApplyPayload payload{request->rgb, request->alpha};
        if (!write_all(pipe_, &tap_frame, sizeof(tap_frame), error_code)
            || !write_all(pipe_, &payload, sizeof(payload), error_code)) return false;
    } else {
        const auto tap_type = type == ipc::MessageType::RestoreTaskbarTint
            ? taskbar_tap::MessageType::Restore
            : taskbar_tap::MessageType::Shutdown;
        const auto tap_frame = taskbar_tap::make_frame(tap_type);
        if (!write_all(pipe_, &tap_frame, sizeof(tap_frame), error_code)) return false;
    }

    taskbar_tap::ResultPayload tap_response{};
    if (!read_tap_result(pipe_, tap_response, error_code)) return false;

    response.explorer_pid = connected_explorer_pid_;
    response.taskbar_count = tap_response.taskbar_count;
    response.win32_error = tap_response.win32_error;
    if (tap_response.code == taskbar_tap::ResultCode::Success) {
        response.state = type == ipc::MessageType::RestoreTaskbarTint
            ? ipc::TaskbarTintState::Disabled : ipc::TaskbarTintState::Applied;
        error_code = ERROR_SUCCESS;
        return true;
    }
    if (tap_response.code == taskbar_tap::ResultCode::WaitingForTaskbar) {
        response.state = ipc::TaskbarTintState::WaitingForTaskbar;
        error_code = ERROR_IO_PENDING;
        return true;
    }
    response.state = tap_response.code == taskbar_tap::ResultCode::Unsupported
        ? ipc::TaskbarTintState::Unsupported : ipc::TaskbarTintState::Error;
    error_code = tap_response.win32_error == ERROR_SUCCESS
        ? ERROR_GEN_FAILURE : tap_response.win32_error;
    return false;
}

void TaskbarTintEngine::disconnect_explorer(bool restore_taskbar) noexcept {
    if (pipe_ != INVALID_HANDLE_VALUE) {
        if (restore_taskbar) {
            ipc::TaskbarStatusPayload ignored{};
            unsigned long error = ERROR_SUCCESS;
            if (!send_command(ipc::MessageType::RestoreTaskbarTint, nullptr, ignored, error)) {
                craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                    L"TaskbarTintEngine", L"restore-before-disconnect", error,
                    HRESULT_FROM_WIN32(error), connected_explorer_pid_,
                    L"Could not restore the original taskbar Brush before closing the Explorer TAP pipe.");
            }
            taskbar_tap::FrameHeader shutdown =
                taskbar_tap::make_frame(taskbar_tap::MessageType::Shutdown);
            (void)write_all(pipe_, &shutdown, sizeof(shutdown), error);
        }
        ::CancelIoEx(pipe_, nullptr);
        ::DisconnectNamedPipe(pipe_);
        ::CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }
    if (hook_) {
        ::UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
    if (tap_module_) {
        ::FreeLibrary(tap_module_);
        tap_module_ = nullptr;
    }
    if (explorer_process_) {
        ::CloseHandle(explorer_process_);
        explorer_process_ = nullptr;
    }
    connected_explorer_pid_ = 0;
}

void TaskbarTintEngine::publish_state(
    ipc::TaskbarTintState state, unsigned long error_code,
    DWORD taskbar_count) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    status_.state = state;
    status_.win32_error = error_code;
    status_.taskbar_count = taskbar_count;
    status_.explorer_pid = connected_explorer_pid_;
    status_.job_id = desired_job_id_;
    if (desired_active_) {
        status_.applied_rgb = desired_rgb_;
        status_.alpha = desired_alpha_;
    }
}

void TaskbarTintEngine::worker_loop() noexcept {
    auto taskbar_wait_started = std::chrono::steady_clock::time_point{};
    std::uint32_t taskbar_wait_job = 0;
    for (;;) {
        bool stopping = false;
        bool desired = false;
        std::uint32_t rgb = 0;
        std::uint32_t alpha = 255;
        std::uint32_t job_id = 0;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            condition_.wait_for(lock, std::chrono::milliseconds(kRetryIntervalMs),
                [this] { return stopping_ || desired_job_id_ != applied_job_id_; });
            stopping = stopping_;
            desired = desired_active_;
            rgb = desired_rgb_;
            alpha = desired_alpha_;
            job_id = desired_job_id_;
        }

        if (stopping) {
            disconnect_explorer(true);
            publish_state(ipc::TaskbarTintState::Disabled);
            return;
        }

        if (!desired) {
            taskbar_wait_started = {};
            taskbar_wait_job = 0;
            if (pipe_ != INVALID_HANDLE_VALUE) disconnect_explorer(true);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                applied_job_id_ = job_id;
            }
            publish_state(ipc::TaskbarTintState::Disabled);
            continue;
        }

        const auto host_capabilities = capabilities();
        constexpr std::uint32_t required_capabilities =
            ipc::kTaskbarCapabilityWindows11
            | ipc::kTaskbarCapabilityNativeX64
            | ipc::kTaskbarCapabilityTapPayloadAvailable
            | ipc::kTaskbarCapabilityWorkstation;
        if ((host_capabilities.flags & required_capabilities) != required_capabilities) {
            if (pipe_ != INVALID_HANDLE_VALUE) disconnect_explorer(true);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                applied_job_id_ = job_id;
            }
            publish_state(ipc::TaskbarTintState::Unsupported, ERROR_NOT_SUPPORTED);
            continue;
        }

        if (external_translucent_tb_running()) {
            if (pipe_ != INVALID_HANDLE_VALUE) disconnect_explorer(true);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                applied_job_id_ = job_id;
            }
            publish_state(ipc::TaskbarTintState::ExternalConflict, ERROR_ALREADY_EXISTS);
            continue;
        }

        ExplorerTarget target{};
        unsigned long error = ERROR_SUCCESS;
        if (!find_explorer(target, error)) {
            if (pipe_ != INVALID_HANDLE_VALUE) disconnect_explorer(true);
            publish_state(ipc::TaskbarTintState::ExplorerUnavailable, error);
            continue;
        }

        if (unsupported_explorer_pid_ == target.process_id
            && unsupported_job_id_ == job_id) {
            publish_state(ipc::TaskbarTintState::Unsupported, ERROR_NOT_SUPPORTED);
            continue;
        }

        if (failed_explorer_pid_ == target.process_id && failed_job_id_ == job_id) {
            publish_state(ipc::TaskbarTintState::Error, status().win32_error);
            continue;
        }

        const bool explorer_changed =
            connected_explorer_pid_ != target.process_id
            || (explorer_process_
                && ::WaitForSingleObject(explorer_process_, 0) != WAIT_TIMEOUT);
        if (pipe_ == INVALID_HANDLE_VALUE || explorer_changed) {
            if (pipe_ != INVALID_HANDLE_VALUE) disconnect_explorer(true);
            publish_state(ipc::TaskbarTintState::Injecting);
            if (!connect_to_explorer(target, job_id, error)) {
                craybridge::windows::event_log::report(
                    error == ERROR_CANCELLED
                        ? craybridge::windows::event_log::Level::Information
                        : craybridge::windows::event_log::Level::Error,
                    L"TaskbarTintEngine", L"connect-explorer-session", error,
                    error == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(error), target.process_id,
                    L"Explorer XAML Diagnostics session setup failed. See stage-specific TaskbarTintEngine and ExplorerTAP events for timing details.");
                disconnect_explorer(false);
                failed_explorer_pid_ = target.process_id;
                failed_job_id_ = job_id;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    applied_job_id_ = job_id;
                }
                publish_state(ipc::TaskbarTintState::Error, error);
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                applied_job_id_ = 0;
            }
            publish_state(ipc::TaskbarTintState::WaitingForTaskbar);
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || !desired_active_ || desired_job_id_ != job_id) {
                continue;
            }
            if (applied_job_id_ == job_id && pipe_ != INVALID_HANDLE_VALUE
                && explorer_process_
                && ::WaitForSingleObject(explorer_process_, 0) == WAIT_TIMEOUT) {
                continue;
            }
        }

        ipc::TaskbarApplyPayload request{rgb, alpha};
        ipc::TaskbarStatusPayload response{};
        if (!send_command(ipc::MessageType::SetTaskbarTint, &request, response, error)) {
            if (error == ERROR_IO_PENDING) {
                publish_state(ipc::TaskbarTintState::WaitingForTaskbar, error,
                    response.taskbar_count);
                continue;
            }
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"TaskbarTintEngine", L"send-taskbar-apply-command", error,
                HRESULT_FROM_WIN32(error), target.process_id,
                L"Explorer TAP did not accept the requested RGB/alpha taskbar brush operation.");
            disconnect_explorer(false);
            failed_explorer_pid_ = target.process_id;
            failed_job_id_ = job_id;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                applied_job_id_ = job_id;
            }
            publish_state(ipc::TaskbarTintState::Error, error);
            continue;
        }

        if (response.state == ipc::TaskbarTintState::WaitingForTaskbar) {
            if (taskbar_wait_job != job_id) {
                taskbar_wait_job = job_id;
                taskbar_wait_started = std::chrono::steady_clock::now();
            } else if (std::chrono::steady_clock::now() - taskbar_wait_started
                       > std::chrono::milliseconds(kTaskbarDiscoveryTimeoutMs)) {
                const DWORD unsupported_pid = target.process_id;
                craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Warning,
                    L"TaskbarTintEngine", L"discover-taskbar-background-fill", ERROR_TIMEOUT,
                    HRESULT_FROM_WIN32(ERROR_TIMEOUT), unsupported_pid,
                    L"Explorer TAP did not report Taskbar.TaskbarFrame/BackgroundFill within 30 seconds. This Explorer PID and request will be cached as unsupported to prevent repeated injection.");
                disconnect_explorer(true);
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    applied_job_id_ = job_id;
                }
                unsupported_explorer_pid_ = unsupported_pid;
                unsupported_job_id_ = job_id;
                publish_state(ipc::TaskbarTintState::Unsupported, ERROR_NOT_SUPPORTED);
                continue;
            }
            publish_state(ipc::TaskbarTintState::WaitingForTaskbar,
                ERROR_IO_PENDING, response.taskbar_count);
            continue;
        }

        taskbar_wait_started = {};
        taskbar_wait_job = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            applied_job_id_ = job_id;
            status_.applied_rgb = rgb;
            status_.alpha = alpha;
        }
        publish_state(ipc::TaskbarTintState::Applied, ERROR_SUCCESS,
            response.taskbar_count);
    }
}

} // namespace craybridge::windows
