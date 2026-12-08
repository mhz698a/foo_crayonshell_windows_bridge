// This TAP is adapted from the ExplorerTAP/XAML Diagnostics architecture in
// TranslucentTB 2026.4 (GPL-3.0); see third_party/TranslucentTB-2026.4/.
#include "tap_site.h"

#include "constants.h"
#include "taskbar_tap_protocol.h"
#include "../shared/event_log.h"

#include <Windows.h>
#include <xamlOM.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <iterator>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>

namespace craybridge::taskbar_tap {
namespace {

using InitXamlDiagnosticsFn = decltype(&InitializeXamlDiagnosticsEx);

constexpr DWORD kXamlDiagnosticsAttempts = 60;
constexpr DWORD kXamlDiagnosticsDelayMs = 500;
constexpr DWORD kPipeConnectTimeoutMs = 15000;

DWORD win32_error_from_hresult(HRESULT result) noexcept {
    if (HRESULT_FACILITY(result) == FACILITY_WIN32) return HRESULT_CODE(result);
    return ERROR_GEN_FAILURE;
}

bool read_all(HANDLE pipe, void* destination, DWORD size) noexcept {
    auto* bytes = static_cast<std::uint8_t*>(destination);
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
    const auto* bytes = static_cast<const std::uint8_t*>(source);
    DWORD offset = 0;
    while (offset < size) {
        DWORD written = 0;
        if (!::WriteFile(pipe, bytes + offset, size - offset, &written, nullptr)
            || written == 0) return false;
        offset += written;
    }
    return true;
}

bool send_result(HANDLE pipe, const ResultPayload& payload) noexcept {
    const auto frame = make_frame(MessageType::Result, sizeof(payload));
    return write_all(pipe, &frame, sizeof(frame))
        && write_all(pipe, &payload, sizeof(payload));
}

bool receive_frame(HANDLE pipe, FrameHeader& frame) noexcept {
    return read_all(pipe, &frame, sizeof(frame)) && valid_frame(frame);
}

bool parse_module_token(HINSTANCE module, std::wstring& token) noexcept {
    std::array<wchar_t, 32768> path{};
    const DWORD length = ::GetModuleFileNameW(
        module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return false;

    const std::wstring filename =
        std::filesystem::path(path.data()).filename().native();
    const std::wstring_view view(filename);
    constexpr std::size_t prefix_length = std::size(kDllPrefix) - 1;
    constexpr std::size_t suffix_length = 4; // ".dll"
    if (!view.starts_with(kDllPrefix)
        || !view.ends_with(L".dll")
        || view.size() != prefix_length + 32 + suffix_length) {
        return false;
    }

    const auto suffix = view.substr(prefix_length, 32);
    for (const wchar_t ch : suffix) {
        if (!((ch >= L'0' && ch <= L'9')
            || (ch >= L'a' && ch <= L'f'))) {
            return false;
        }
    }

    try {
        token.assign(suffix);
    } catch (...) {
        return false;
    }
    return true;
}

bool connect_pipe(std::wstring_view name, HANDLE& pipe) noexcept {
    std::wstring owned;
    try {
        owned.assign(name);
    } catch (...) {
        return false;
    }

    if (!::WaitNamedPipeW(owned.c_str(), kPipeConnectTimeoutMs)) return false;
    pipe = ::CreateFileW(
        owned.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    return pipe != INVALID_HANDLE_VALUE;
}

void pipe_loop(HANDLE pipe) noexcept {
    auto watcher = TapSite::get_watcher();
    if (!watcher) {
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"ExplorerTAP", L"resolve-visual-tree-watcher", ERROR_NOT_READY, E_FAIL,
            ::GetCurrentProcessId(), L"XAML Diagnostics initialized without a live VisualTreeWatcher.");
        return;
    }

    const auto hello = make_frame(MessageType::Hello);
    if (!write_all(pipe, &hello, sizeof(hello))) {
        const DWORD error = ::GetLastError();
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"ExplorerTAP", L"send-pipe-hello", error, HRESULT_FROM_WIN32(error),
            ::GetCurrentProcessId(), L"Could not send the TAP HELLO frame to the Windows agent.");
        return;
    }

    for (;;) {
        FrameHeader frame{};
        if (!receive_frame(pipe, frame)) break;

        ResultPayload result{};
        switch (frame.type) {
        case MessageType::Apply: {
            ApplyPayload request{};
            if (!read_all(pipe, &request, sizeof(request))
                || (request.rgb & 0xff000000u) != 0
                || request.alpha > 255) {
                result.code = ResultCode::InvalidRequest;
                result.win32_error = ERROR_INVALID_PARAMETER;
                break;
            }
            std::uint32_t count = 0;
            const HRESULT hr = watcher->apply(
                request.rgb, static_cast<std::uint8_t>(request.alpha), count);
            result.taskbar_count = count;
            if (hr == S_OK && count != 0) {
                result.code = ResultCode::Success;
            } else if (hr == HRESULT_FROM_WIN32(ERROR_IO_PENDING) && count == 0) {
                result.code = ResultCode::WaitingForTaskbar;
                result.win32_error = ERROR_IO_PENDING;
            } else {
                result.code = ResultCode::Failed;
                result.win32_error = win32_error_from_hresult(hr);
                craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                    L"ExplorerTAP", L"apply-taskbar-brush", result.win32_error, hr,
                    ::GetCurrentProcessId(), L"DispatcherQueue failed to apply the requested BackgroundFill brush.");
            }
            break;
        }
        case MessageType::Restore: {
            std::uint32_t count = 0;
            const HRESULT hr = watcher->restore(count);
            result.taskbar_count = count;
            result.code = SUCCEEDED(hr) ? ResultCode::Success : ResultCode::Failed;
            result.win32_error = FAILED(hr) ? win32_error_from_hresult(hr) : ERROR_SUCCESS;
            if (FAILED(hr)) {
                craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                    L"ExplorerTAP", L"restore-taskbar-brush", result.win32_error, hr,
                    ::GetCurrentProcessId(), L"Could not restore the original XAML BackgroundFill brush.");
            }
            break;
        }
        case MessageType::Shutdown: {
            std::uint32_t count = 0;
            const HRESULT hr = watcher->restore(count);
            result.taskbar_count = count;
            result.code = SUCCEEDED(hr) ? ResultCode::Success : ResultCode::Failed;
            result.win32_error = FAILED(hr) ? win32_error_from_hresult(hr) : ERROR_SUCCESS;
            if (FAILED(hr)) {
                craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                    L"ExplorerTAP", L"shutdown-restore-taskbar-brush", result.win32_error, hr,
                    ::GetCurrentProcessId(), L"Shutdown could not restore the original XAML brush.");
            }
            (void)send_result(pipe, result);
            return;
        }
        default:
            result.code = ResultCode::InvalidRequest;
            result.win32_error = ERROR_INVALID_FUNCTION;
            break;
        }

        if (!send_result(pipe, result)) break;
    }

    // The helper disappeared. Restore every captured brush on the XAML thread.
    std::uint32_t ignored = 0;
    const HRESULT restore_result = watcher->restore(ignored);
    if (FAILED(restore_result)) {
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"ExplorerTAP", L"pipe-disconnect-restore", ERROR_BROKEN_PIPE,
            restore_result, ::GetCurrentProcessId(),
            L"Private agent pipe closed; restoring the taskbar brush after disconnect failed.");
    }
}

} // namespace

HINSTANCE TapSite::s_module = nullptr;
std::mutex TapSite::s_watcher_mutex;
winrt::com_ptr<VisualTreeWatcher> TapSite::s_watcher;

void TapSite::set_module(HINSTANCE module) noexcept {
    s_module = module;
}

winrt::com_ptr<VisualTreeWatcher> TapSite::get_watcher() noexcept {
    std::lock_guard<std::mutex> lock(s_watcher_mutex);
    return s_watcher;
}

DWORD WINAPI TapSite::install(void*) noexcept {
    try {
        if (!s_module) {
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"install-check-module", ERROR_INVALID_HANDLE, E_HANDLE,
                ::GetCurrentProcessId(), L"TAP installer was invoked without a module handle.");
            return ERROR_INVALID_HANDLE;
        }

        std::wstring token;
        if (!parse_module_token(s_module, token)) {
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"parse-session-module-name", ERROR_INVALID_NAME,
                HRESULT_FROM_WIN32(ERROR_INVALID_NAME), ::GetCurrentProcessId(),
                L"Injected TAP DLL name did not contain the expected 32-character session token.");
            return ERROR_INVALID_NAME;
        }
        const std::wstring pipe_name = std::wstring(kPipePrefix) + token;

        std::array<wchar_t, 32768> module_path{};
        const DWORD module_length = ::GetModuleFileNameW(
            s_module, module_path.data(), static_cast<DWORD>(module_path.size()));
        if (module_length == 0 || module_length >= module_path.size()) {
            const DWORD error = ::GetLastError();
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"resolve-injected-module-path", error,
                HRESULT_FROM_WIN32(error), ::GetCurrentProcessId(),
                L"GetModuleFileNameW could not resolve the injected TAP DLL path.");
            return error;
        }

        HMODULE xaml = ::LoadLibraryExW(
            L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!xaml) {
            const DWORD error = ::GetLastError();
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"load-windows-ui-xaml", error,
                HRESULT_FROM_WIN32(error), ::GetCurrentProcessId(),
                L"Could not load Windows.UI.Xaml.dll from the System32 directory.");
            return error;
        }

        const auto initialize = reinterpret_cast<InitXamlDiagnosticsFn>(
            ::GetProcAddress(xaml, "InitializeXamlDiagnosticsEx"));
        if (!initialize) {
            const DWORD error = ::GetLastError();
            ::FreeLibrary(xaml);
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"resolve-xaml-diagnostics-export", error,
                HRESULT_FROM_WIN32(error), ::GetCurrentProcessId(),
                L"InitializeXamlDiagnosticsEx was not exported by Windows.UI.Xaml.dll.");
            return error;
        }

        const auto initialize_started = std::chrono::steady_clock::now();
        DWORD initialize_attempts = 0;
        HRESULT hr = E_FAIL;
        for (DWORD attempt = 1; attempt <= kXamlDiagnosticsAttempts; ++attempt) {
            initialize_attempts = attempt;
            const std::wstring connection =
                L"CrayonShellTaskbarTint_" + token + L"_" + std::to_wstring(attempt);
            std::thread call([&] {
                hr = initialize(connection.c_str(), ::GetCurrentProcessId(),
                    nullptr, module_path.data(), kTapSiteClsid, nullptr);
            });
            call.join();

            if (SUCCEEDED(hr)) break;
            ::Sleep(kXamlDiagnosticsDelayMs);
        }
        ::FreeLibrary(xaml);

        const auto initialize_elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - initialize_started).count();
        if (FAILED(hr)) {
            const std::wstring details = L"attempts=" + std::to_wstring(initialize_attempts)
                + L"; retryDelayMs=" + std::to_wstring(kXamlDiagnosticsDelayMs)
                + L"; elapsedMs=" + std::to_wstring(initialize_elapsed_ms);
            const DWORD native_error = win32_error_from_hresult(hr);
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"initialize-xaml-diagnostics", native_error, hr,
                ::GetCurrentProcessId(), details);
            return static_cast<DWORD>(hr);
        }
        if (initialize_elapsed_ms >= 1000) {
            const std::wstring details = L"attempts=" + std::to_wstring(initialize_attempts)
                + L"; elapsedMs=" + std::to_wstring(initialize_elapsed_ms);
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Information,
                L"ExplorerTAP", L"initialize-xaml-diagnostics", ERROR_SUCCESS, hr,
                ::GetCurrentProcessId(), details);
        }

        // AdviseVisualTreeChange is invoked from a worker because XAML
        // Diagnostics marshals its callback to the XAML thread. The installer
        // owns that worker and joins it before returning. Its enclosing hook
        // thread retains a module reference until TapSite::install completes,
        // so a slow diagnostics call can never outlive the TAP image.
        auto watcher = get_watcher();
        if (!watcher) {
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"resolve-created-visual-tree-watcher", ERROR_NOT_READY, E_FAIL,
                ::GetCurrentProcessId(),
                L"XAML Diagnostics returned success but TapSite::SetSite did not retain a VisualTreeWatcher.");
            return ERROR_NOT_READY;
        }

        HANDLE advise_completed = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!advise_completed) {
            const DWORD error = ::GetLastError();
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"create-advise-completion-event", error,
                HRESULT_FROM_WIN32(error), ::GetCurrentProcessId(),
                L"Could not create the XAML diagnostics completion event.");
            return error;
        }

        HRESULT advise_result = E_FAIL;
        std::thread advise_thread;
        try {
            advise_thread = std::thread([watcher, advise_completed, &advise_result] {
                advise_result = watcher->advise();
                ::SetEvent(advise_completed);
            });
        } catch (...) {
            ::CloseHandle(advise_completed);
            throw;
        }

        const auto advise_started = std::chrono::steady_clock::now();
        constexpr DWORD kAdviseTimeoutMs = 35000;
        const DWORD advise_wait = ::WaitForSingleObject(advise_completed, kAdviseTimeoutMs);
        if (advise_wait != WAIT_OBJECT_0) {
            const DWORD advise_error = advise_wait == WAIT_TIMEOUT
                ? ERROR_TIMEOUT : ::GetLastError();
            // Do not unload the DLL underneath a diagnostics call that has
            // exceeded its expected startup window. A slow call is preferable
            // to another Explorer access violation from executing unloaded code.
            const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - advise_started).count();
            const std::wstring details = L"waitDurationMs=" + std::to_wstring(elapsed_ms)
                + L"; warningThresholdMs=" + std::to_wstring(kAdviseTimeoutMs)
                + L"; nextAction=wait-for-XAML-callback";
            craybridge::windows::event_log::report(
                advise_wait == WAIT_TIMEOUT
                    ? craybridge::windows::event_log::Level::Warning
                    : craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"advise-visual-tree-change-slow", advise_error,
                HRESULT_FROM_WIN32(advise_error), ::GetCurrentProcessId(), details);
            (void)::WaitForSingleObject(advise_completed, INFINITE);
        }

        advise_thread.join();
        const auto advise_elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - advise_started).count();
        if (advise_elapsed_ms >= 1000) {
            const std::wstring details = L"elapsedMs=" + std::to_wstring(advise_elapsed_ms)
                + L"; warningThresholdMs=" + std::to_wstring(kAdviseTimeoutMs);
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Information,
                L"ExplorerTAP", L"advise-visual-tree-change-completed", ERROR_SUCCESS,
                S_OK, ::GetCurrentProcessId(), details);
        }
        ::CloseHandle(advise_completed);

        if (FAILED(advise_result)) {
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"advise-visual-tree-change", ERROR_SUCCESS,
                advise_result, ::GetCurrentProcessId(),
                L"IVisualTreeService3::AdviseVisualTreeChange failed.");
            return static_cast<DWORD>(advise_result);
        }

        HANDLE pipe = INVALID_HANDLE_VALUE;
        const auto pipe_connect_started = std::chrono::steady_clock::now();
        if (!connect_pipe(pipe_name, pipe)) {
            const DWORD error = ::GetLastError();
            const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - pipe_connect_started).count();
            const std::wstring details = L"waitedMs=" + std::to_wstring(elapsed_ms)
                + L"; timeoutMs=" + std::to_wstring(kPipeConnectTimeoutMs);
            craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
                L"ExplorerTAP", L"connect-private-agent-pipe", error,
                HRESULT_FROM_WIN32(error), ::GetCurrentProcessId(), details);
            return error;
        }
        pipe_loop(pipe);
        ::CloseHandle(pipe);
        return ERROR_SUCCESS;
    } catch (...) {
        const HRESULT error = winrt::to_hresult();
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"ExplorerTAP", L"install-unhandled-exception", ERROR_UNHANDLED_EXCEPTION,
            error, ::GetCurrentProcessId(),
            L"An unexpected exception occurred in the TAP installer.");
        return ERROR_UNHANDLED_EXCEPTION;
    }
}

HRESULT STDMETHODCALLTYPE TapSite::SetSite(IUnknown* site) {
    try {
        std::lock_guard<std::mutex> lock(s_watcher_mutex);
        if (s_watcher) return E_UNEXPECTED;
        m_site.copy_from(site);
        if (m_site) {
            s_watcher = winrt::make_self<VisualTreeWatcher>(m_site);
        }
        return S_OK;
    } catch (...) {
        const HRESULT error = winrt::to_hresult();
        craybridge::windows::event_log::report(craybridge::windows::event_log::Level::Error,
            L"ExplorerTAP", L"set-xaml-diagnostics-site", ERROR_SUCCESS, error,
            ::GetCurrentProcessId(),
            L"IObjectWithSite::SetSite could not create or retain the VisualTreeWatcher.");
        return error;
    }
}

HRESULT STDMETHODCALLTYPE TapSite::GetSite(REFIID iid, void** site) noexcept {
    return m_site.as(iid, site);
}

} // namespace craybridge::taskbar_tap
