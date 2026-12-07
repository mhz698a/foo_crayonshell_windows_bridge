// This TAP is adapted from the ExplorerTAP/XAML Diagnostics architecture in
// TranslucentTB 2026.4 (GPL-3.0); see third_party/TranslucentTB-2026.4/.
#include "tap_site.h"

#include <Windows.h>

#include <array>
#include <atomic>
#include <cwchar>
#include <string>

namespace {

volatile LONG g_install_started = 0;

bool is_explorer_process() noexcept {
    std::array<wchar_t, 32768> path{};
    const DWORD length = ::GetModuleFileNameW(nullptr, path.data(),
        static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return false;
    const wchar_t* filename = std::wcsrchr(path.data(), L'\\');
    filename = filename ? filename + 1 : path.data();
    return _wcsicmp(filename, L"explorer.exe") == 0;
}

}

extern "C" __declspec(dllexport) LRESULT CALLBACK
CrayonShellTaskbarTintHookProc(int code, WPARAM wparam, LPARAM lparam) noexcept {
    if (code >= 0 && ::InterlockedCompareExchange(&g_install_started, 1, 0) == 0) {
        // The hook callback runs after DLL_PROCESS_ATTACH has returned, so the
        // XAML diagnostics setup never blocks the loader lock.
        HANDLE thread = ::CreateThread(nullptr, 0,
            craybridge::taskbar_tap::TapSite::install, nullptr, 0, nullptr);
        if (thread) {
            ::CloseHandle(thread);
        } else {
            ::InterlockedExchange(&g_install_started, 0);
        }
    }
    return ::CallNextHookEx(nullptr, code, wparam, lparam);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) noexcept {
    if (reason == DLL_PROCESS_ATTACH) {
        ::DisableThreadLibraryCalls(instance);
        if (is_explorer_process()) {
            craybridge::taskbar_tap::TapSite::set_module(instance);
        }
    }
    return TRUE;
}
