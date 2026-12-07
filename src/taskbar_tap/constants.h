#pragma once

#include <Windows.h>

namespace craybridge::taskbar_tap {

// Independent identifiers: never reuse TranslucentTB's event, payload, CLSID,
// or connection names. The DLL is loaded only into the Explorer taskbar thread.
inline constexpr CLSID kTapSiteClsid{
    0xD2A46E11, 0x7A8C, 0x4C4B, {0x95, 0xBA, 0x1D, 0xC4, 0xF0, 0xD8, 0x5C, 0x21}
};

inline constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\CrayonShellTaskbarTint_";
inline constexpr wchar_t kDllPrefix[] = L"CrayonShell.ExplorerTAP_";
inline constexpr wchar_t kTaskbarWindowClass[] = L"Shell_TrayWnd";

} // namespace craybridge::taskbar_tap
