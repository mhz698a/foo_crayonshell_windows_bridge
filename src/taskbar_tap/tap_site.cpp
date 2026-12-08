// This TAP is adapted from the ExplorerTAP/XAML Diagnostics architecture in
// TranslucentTB 2026.4 (GPL-3.0); see third_party/TranslucentTB-2026.4/.
#include "tap_site.h"

#include "constants.h"
#include "taskbar_tap_protocol.h"

#include <Windows.h>
#include <xamlOM.h>

#include <array>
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
    if (!watcher) return;

    const auto hello = make_frame(MessageType::Hello);
    if (!write_all(pipe, &hello, sizeof(hello))) return;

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
                result.win32_error = static_cast<DWORD>(hr);
            }
            break;
        }
        case MessageType::Restore: {
            std::uint32_t count = 0;
            const HRESULT hr = watcher->restore(count);
            result.taskbar_count = count;
            result.code = SUCCEEDED(hr) ? ResultCode::Success : ResultCode::Failed;
            result.win32_error = FAILED(hr) ? static_cast<DWORD>(hr) : ERROR_SUCCESS;
            break;
        }
        case MessageType::Shutdown: {
            std::uint32_t count = 0;
            const HRESULT hr = watcher->restore(count);
            result.taskbar_count = count;
            result.code = SUCCEEDED(hr) ? ResultCode::Success : ResultCode::Failed;
            result.win32_error = FAILED(hr) ? static_cast<DWORD>(hr) : ERROR_SUCCESS;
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
    (void)watcher->restore(ignored);
}

} // namespace

HINSTANCE TapSite::s_module = nullptr;
winrt::weak_ref<VisualTreeWatcher> TapSite::s_watcher;

void TapSite::set_module(HINSTANCE module) noexcept {
    s_module = module;
}

winrt::com_ptr<VisualTreeWatcher> TapSite::get_watcher() noexcept {
    try {
        return s_watcher.get();
    } catch (...) {
        return nullptr;
    }
}

DWORD WINAPI TapSite::install(void*) noexcept {
    try {
        if (!s_module) return ERROR_INVALID_HANDLE;

        std::wstring token;
        if (!parse_module_token(s_module, token)) return ERROR_INVALID_NAME;
        const std::wstring pipe_name = std::wstring(kPipePrefix) + token;

        std::array<wchar_t, 32768> module_path{};
        const DWORD module_length = ::GetModuleFileNameW(
            s_module, module_path.data(), static_cast<DWORD>(module_path.size()));
        if (module_length == 0 || module_length >= module_path.size()) {
            return ::GetLastError();
        }

        HMODULE xaml = ::LoadLibraryExW(
            L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!xaml) {
            return ::GetLastError();
        }

        const auto initialize = reinterpret_cast<InitXamlDiagnosticsFn>(
            ::GetProcAddress(xaml, "InitializeXamlDiagnosticsEx"));
        if (!initialize) {
            const DWORD error = ::GetLastError();
            ::FreeLibrary(xaml);
            return error;
        }

        HRESULT hr = E_FAIL;
        for (DWORD attempt = 1; attempt <= kXamlDiagnosticsAttempts; ++attempt) {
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

        if (FAILED(hr)) {
            return static_cast<DWORD>(hr);
        }

        // AdviseVisualTreeChange is invoked from a worker because XAML
        // Diagnostics marshals its callback to the XAML thread. The installer
        // owns that worker and joins it before returning. Its enclosing hook
        // thread retains a module reference until TapSite::install completes,
        // so a slow diagnostics call can never outlive the TAP image.
        auto watcher = get_watcher();
        if (!watcher) return ERROR_NOT_READY;

        HANDLE advise_completed = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!advise_completed) return ::GetLastError();

        HRESULT advise_result = E_FAIL;
        std::thread advise_thread([watcher, advise_completed, &advise_result] {
            advise_result = watcher->advise();
            ::SetEvent(advise_completed);
        });

        const DWORD advise_wait = ::WaitForSingleObject(advise_completed, 35000);
        if (advise_wait != WAIT_OBJECT_0) {
            // Do not unload the DLL underneath a diagnostics call that has
            // exceeded its expected startup window. A slow call is preferable
            // to another Explorer access violation from executing unloaded code.
            ::OutputDebugStringW(
                L"CrayonShell Explorer TAP: AdviseVisualTreeChange exceeded 35 seconds; waiting for its worker before releasing the module.\n");
            (void)::WaitForSingleObject(advise_completed, INFINITE);
        }

        advise_thread.join();
        ::CloseHandle(advise_completed);

        if (FAILED(advise_result)) {
            return static_cast<DWORD>(advise_result);
        }

        HANDLE pipe = INVALID_HANDLE_VALUE;
        if (!connect_pipe(pipe_name, pipe)) return ::GetLastError();
        pipe_loop(pipe);
        ::CloseHandle(pipe);
        return ERROR_SUCCESS;
    } catch (...) {
        return ERROR_UNHANDLED_EXCEPTION;
    }
}

HRESULT STDMETHODCALLTYPE TapSite::SetSite(IUnknown* site) {
    try {
        if (s_watcher.get()) return E_UNEXPECTED;
        m_site.copy_from(site);
        if (m_site) {
            s_watcher = winrt::make_self<VisualTreeWatcher>(m_site);
        }
        return S_OK;
    } catch (...) {
        return winrt::to_hresult();
    }
}

HRESULT STDMETHODCALLTYPE TapSite::GetSite(REFIID iid, void** site) noexcept {
    return m_site.as(iid, site);
}

} // namespace craybridge::taskbar_tap
