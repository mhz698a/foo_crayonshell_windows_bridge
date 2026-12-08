#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <array>
#include <stdio.h>
#include <string>
#include <string_view>

namespace craybridge::windows::event_log {

inline constexpr wchar_t kSourceName[] = L"CrayonShell.WindowsBridge";
inline constexpr DWORD kErrorMessageId = 0xC0011001u;
inline constexpr DWORD kWarningMessageId = 0x80011002u;
inline constexpr DWORD kInformationMessageId = 0x40011003u;

enum class Level { Error, Warning, Information };

inline void report(Level level, std::wstring_view subsystem, std::wstring_view operation,
    DWORD win32_error, HRESULT hresult, DWORD explorer_pid, std::wstring_view details) noexcept {
    HANDLE source = ::RegisterEventSourceW(nullptr, kSourceName);
    if (!source) {
        ::OutputDebugStringW(L"CrayonShell Windows Bridge: RegisterEventSourceW failed.\n");
        return;
    }
    try {
        std::wstring subsystem_text(subsystem);
        std::wstring operation_text(operation);
        std::wstring detail_text(details);
        if (subsystem_text.empty()) subsystem_text = L"Unknown";
        if (operation_text.empty()) operation_text = L"Unknown";
        if (detail_text.empty()) detail_text = L"No additional details.";
        constexpr std::size_t maximum_detail_chars = 32000;
        if (detail_text.size() > maximum_detail_chars) detail_text.resize(maximum_detail_chars);
        std::array<wchar_t, 768> win32_text{};
        std::array<wchar_t, 32> hresult_text{};
        std::array<wchar_t, 32> pid_text{};
        if (win32_error == ERROR_SUCCESS) {
            _snwprintf_s(win32_text.data(), win32_text.size(), _TRUNCATE, L"0 (0x00000000)");
        } else {
            std::array<wchar_t, 512> system_buffer{};
            const DWORD length = ::FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                nullptr, win32_error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                system_buffer.data(), static_cast<DWORD>(system_buffer.size()), nullptr);
            std::wstring system_text(system_buffer.data());
            while (!system_text.empty() && (system_text.back() == L'\r' || system_text.back() == L'\n' || system_text.back() == L' ')) system_text.pop_back();
            if (length != 0 && !system_text.empty()) {
                _snwprintf_s(win32_text.data(), win32_text.size(), _TRUNCATE, L"%lu (0x%08lX): %s", win32_error, win32_error, system_text.c_str());
            } else {
                _snwprintf_s(win32_text.data(), win32_text.size(), _TRUNCATE, L"%lu (0x%08lX)", win32_error, win32_error);
            }
        }
        _snwprintf_s(hresult_text.data(), hresult_text.size(), _TRUNCATE, L"0x%08lX", static_cast<DWORD>(hresult));
        _snwprintf_s(pid_text.data(), pid_text.size(), _TRUNCATE, L"%lu", explorer_pid);
        LPCWSTR insertion_strings[] = { L"CrayonShell Windows Bridge", subsystem_text.c_str(),
            operation_text.c_str(), win32_text.data(), hresult_text.data(), pid_text.data(), detail_text.c_str() };
        DWORD message_id = kErrorMessageId;
        WORD event_type = EVENTLOG_ERROR_TYPE;
        if (level == Level::Warning) { message_id = kWarningMessageId; event_type = EVENTLOG_WARNING_TYPE; }
        else if (level == Level::Information) { message_id = kInformationMessageId; event_type = EVENTLOG_INFORMATION_TYPE; }
        if (!::ReportEventW(source, event_type, 0, message_id, nullptr,
            static_cast<WORD>(_countof(insertion_strings)), 0, insertion_strings, nullptr)) {
            ::OutputDebugStringW(L"CrayonShell Windows Bridge: ReportEventW failed.\n");
        }
    } catch (...) {
        ::OutputDebugStringW(L"CrayonShell Windows Bridge: Event Log formatting failed.\n");
    }
    (void)::DeregisterEventSource(source);
}

} // namespace craybridge::windows::event_log
