#include "windows_accent_engine.h"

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
constexpr std::size_t kAccentOnlyTargetCount = 8;
constexpr std::array<ValueSpec, 10> kAccentTargets{{
    {kDwmKey, L"AccentColor"},
    {kDwmKey, L"ColorizationColor"},
    {kDwmKey, L"ColorizationAfterglow"},
    {kExplorerAccentKey, L"AccentColorMenu"},
    {kExplorerAccentKey, L"StartColorMenu"},
    {kDesktopKey, L"AutoColorization"},
    {kPersonalizeKey, L"ColorPrevalence"},
    {kExplorerAccentKey, L"AccentPalette"},
    {kPersonalizeKey, L"AppsUseLightTheme"},
    {kPersonalizeKey, L"SystemUsesLightTheme"}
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

bool send_nonblocking_notification(
    UINT message,
    const wchar_t* section,
    DWORD& error_code) noexcept {
    ::SetLastError(ERROR_SUCCESS);
    const LPARAM payload = section ? reinterpret_cast<LPARAM>(section) : 0;
    if (!::SendNotifyMessageW(HWND_BROADCAST, message, 0, payload)) {
        error_code = ::GetLastError();
        if (error_code == ERROR_SUCCESS) error_code = ERROR_GEN_FAILURE;
        return false;
    }
    return true;
}

void restart_start_menu_host() noexcept {
    DWORD current_session = 0;
    (void)::ProcessIdToSessionId(::GetCurrentProcessId(), &current_session);

    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return;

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
            (void)::TerminateProcess(process, ERROR_SUCCESS);
            ::CloseHandle(process);
        } while (::Process32NextW(snapshot, &entry));
    }
    ::CloseHandle(snapshot);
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

bool WindowsSettingsNotifier::notify(DWORD& error_code) noexcept {
    // Settings notifies the shell with ImmersiveColorSet. SendNotifyMessage is
    // asynchronous for other threads, avoiding one-second waits per window
    // while the agent holds its single-request IPC pipe.
    bool success = send_nonblocking_notification(
        WM_SETTINGCHANGE, L"ImmersiveColorSet", error_code);
    DWORD first_error = success ? ERROR_SUCCESS : error_code;

    DWORD theme_error = ERROR_SUCCESS;
    if (!send_nonblocking_notification(WM_THEMECHANGED, nullptr, theme_error)) {
        success = false;
        if (first_error == ERROR_SUCCESS) first_error = theme_error;
    }

    // StartMenuExperienceHost caches AccentPalette separately from registry
    // values. Refresh only that host; never restart explorer.exe.
    restart_start_menu_host();

    error_code = success ? ERROR_SUCCESS : first_error;
    return success;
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
            && entry_count != kAccentOnlyTargetCount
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
        const bool expected_valid = palette_entry
            ? entry.expected.type == REG_BINARY && entry.expected.data.size() == 32
            : entry.expected.type == REG_DWORD
                && entry.expected.data.size() == sizeof(std::uint32_t);
        if (entry.original.data.size() > 64 * 1024
            || !entry.expected.exists || !expected_valid) {
            return false;
        }
    }
    return true;
}

bool WindowsAccentEngine::restore_journal(
    DWORD& error_code,
    bool& ownership_conflict,
    bool& changed) noexcept {
    ownership_conflict = false;
    changed = false;

    RecoveryJournalData data;
    if (!journal_.load(data, error_code)) return false;
    if (!data.accent_active) {
        error_code = ERROR_SUCCESS;
        return true;
    }
    if (!validate_journal(data)) {
        error_code = ERROR_INVALID_DATA;
        return false;
    }

    bool success = true;
    DWORD first_error = ERROR_SUCCESS;
    for (const auto& entry : data.accent_entries) {
        RegistryValue current;
        DWORD current_error = ERROR_SUCCESS;
        if (!registry_.read(
                entry.key_path, entry.value_name, current, current_error)) {
            success = false;
            if (first_error == ERROR_SUCCESS) first_error = current_error;
            continue;
        }

        if (same_value(current, entry.expected)) {
            if (same_value(current, entry.original)) continue;

            const bool restored = entry.original.exists
                ? registry_.write(
                    entry.key_path, entry.value_name, entry.original.type,
                    entry.original.data.empty() ? nullptr : entry.original.data.data(),
                    entry.original.data.size(), current_error)
                : registry_.erase(entry.key_path, entry.value_name, current_error);
            if (!restored) {
                success = false;
                if (first_error == ERROR_SUCCESS) first_error = current_error;
                continue;
            }

            RegistryValue readback;
            if (!registry_.read(
                    entry.key_path, entry.value_name, readback, current_error)
                || !same_value(readback, entry.original)) {
                success = false;
                if (first_error == ERROR_SUCCESS) {
                    first_error = current_error == ERROR_SUCCESS
                        ? ERROR_INVALID_DATA : current_error;
                }
                continue;
            }
            changed = true;
        } else if (!same_value(current, entry.original)) {
            // Windows or the user changed this value after our last write.
            // It no longer belongs to the bridge, so preserve it.
            ownership_conflict = true;
        }
    }

    if (!success) {
        error_code = first_error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : first_error;
        return false;
    }

    // An active journal can represent a previous restore that already wrote
    // the original registry values but failed while notifying the shell or
    // clearing the journal. Retry the notification on every recovery attempt,
    // even when this pass did not need another registry write.
    if (!notifier_.notify(first_error)) {
        error_code = first_error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : first_error;
        return false;
    }

    if (!journal_.clear(error_code)) return false;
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
    return apply(color, ipc::WindowsAppearanceMode::DarkAccentVisible);
}

ipc::AccentResultPayload WindowsAccentEngine::apply(
    RgbColor color, ipc::WindowsAppearanceMode mode) noexcept {
    ipc::AccentResultPayload result{};
    result.windows_build = version_.build;
    result.applied_rgb =
        (static_cast<std::uint32_t>(color.red) << 16)
        | (static_cast<std::uint32_t>(color.green) << 8)
        | static_cast<std::uint32_t>(color.blue);

    if (mode != ipc::WindowsAppearanceMode::DarkAccentVisible
        && mode != ipc::WindowsAppearanceMode::LightTaskbarNeutral) {
        result.result = ipc::AccentResultCode::Unsupported;
        result.win32_error = ERROR_INVALID_PARAMETER;
        return result;
    }

    if (!recovery_ready_) {
        result.result = ipc::AccentResultCode::RestoreFailed;
        result.win32_error = ERROR_INVALID_STATE;
        return result;
    }

    const auto capability = capabilities();
    if ((capability.flags & ipc::kAccentCapabilitySupported) == 0) {
        result.result = ipc::AccentResultCode::Unsupported;
        result.win32_error = ERROR_NOT_SUPPORTED;
        return result;
    }

    DWORD error = ERROR_SUCCESS;
    RecoveryJournalData journal_data;
    if (!journal_.load(journal_data, error)) {
        result.result = ipc::AccentResultCode::RestoreFailed;
        result.win32_error = error;
        return result;
    }

    try {
        if (journal_data.accent_active) {
            if (!validate_journal(journal_data)) {
                result.result = ipc::AccentResultCode::RestoreFailed;
                result.win32_error = ERROR_INVALID_DATA;
                return result;
            }

            // A mismatch means Windows or the user changed this value since
            // the previous apply. Adopt that value as the new restore baseline.
            for (auto& entry : journal_data.accent_entries) {
                RegistryValue current;
                if (!registry_.read(
                        entry.key_path, entry.value_name, current, error)) {
                    result.result = ipc::AccentResultCode::RegistryReadFailed;
                    result.win32_error = error;
                    return result;
                }
                if (!same_value(current, entry.expected)) {
                    entry.original = std::move(current);
                }
            }
        } else {
            journal_data.accent_entries.clear();
            journal_data.accent_entries.reserve(kAccentTargets.size());
            for (const auto& target : kAccentTargets) {
                RecoveryJournalEntry entry;
                entry.key_path = target.key;
                entry.value_name = target.name;
                if (!registry_.read(
                        entry.key_path, entry.value_name, entry.original, error)) {
                    result.result = ipc::AccentResultCode::RegistryReadFailed;
                    result.win32_error = error;
                    return result;
                }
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
            if (!registry_.read(
                    entry.key_path, entry.value_name, entry.original, error)) {
                result.result = ipc::AccentResultCode::RegistryReadFailed;
                result.win32_error = error;
                return result;
            }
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

        const std::uint32_t light_mode =
            mode == ipc::WindowsAppearanceMode::LightTaskbarNeutral ? 1u : 0u;
        const std::uint32_t show_taskbar_accent = light_mode == 0u ? 1u : 0u;
        const std::array<RecoveryJournalEntry, 10> targets{{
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
            // Personalize\\ColorPrevalence controls the Start/taskbar Accent checkbox.
            // DWM\\ColorPrevalence is deliberately not included: it controls
            // the separate title-bar/window-border preference.
            {kPersonalizeKey, L"ColorPrevalence", {},
                make_dword_value(show_taskbar_accent)},
            // Start surfaces consume this independent eight-entry RGBA palette.
            {kExplorerAccentKey, L"AccentPalette", {},
                make_accent_palette(color)},
            // Keep the user's selected Accent while selecting the system-wide
            // app appearance. In light mode the taskbar stays neutral because
            // Personalize\\ColorPrevalence is zero.
            {kPersonalizeKey, L"AppsUseLightTheme", {},
                make_dword_value(light_mode)},
            {kPersonalizeKey, L"SystemUsesLightTheme", {},
                make_dword_value(light_mode)}
        }};

        for (const auto& target : targets) {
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
            found->expected = target.expected;
        }

        journal_data.accent_active = true;
        if (!journal_.save(journal_data, error)) {
            result.result = ipc::AccentResultCode::RestoreFailed;
            result.win32_error = error;
            return result;
        }

        const auto rollback = [this, &result](ipc::AccentResultCode failure,
                                               DWORD original_error) {
            DWORD restore_error = ERROR_SUCCESS;
            bool conflict = false;
            bool changed = false;
            if (!restore_journal(restore_error, conflict, changed)) {
                recovery_ready_ = false;
                result.result = ipc::AccentResultCode::RestoreFailed;
                result.win32_error = restore_error;
                return;
            }
            recovery_ready_ = true;
            result.result = failure;
            result.win32_error = original_error;
            if (conflict) result.flags |= ipc::kAccentResultOwnershipConflict;
        };

        for (const auto& target : targets) {
            if (!registry_.write(
                    target.key_path, target.value_name, target.expected.type,
                    target.expected.data.data(), target.expected.data.size(), error)) {
                rollback(ipc::AccentResultCode::RegistryWriteFailed, error);
                return result;
            }
        }

        for (const auto& target : targets) {
            RegistryValue actual;
            if (!registry_.read(
                    target.key_path, target.value_name, actual, error)
                || !same_value(actual, target.expected)) {
                const DWORD readback_error = error == ERROR_SUCCESS
                    ? ERROR_INVALID_DATA : error;
                rollback(ipc::AccentResultCode::ReadbackMismatch, readback_error);
                return result;
            }
        }
        result.flags |= ipc::kAccentResultReadbackVerified;

        if (!notifier_.notify(error)) {
            rollback(ipc::AccentResultCode::NotificationFailed, error);
            return result;
        }
        result.flags |= ipc::kAccentResultNotificationSent;

        // DwmGetColorizationColor reports the DWM glass-composition color.
        // Windows may expose a colorization value that differs from the
        // requested shell Accent RGB, so treat it as telemetry rather than
        // requiring an exact match for a successful registry-backed apply.
        std::uint32_t effective_rgb = 0;
        DWORD effective_error = ERROR_SUCCESS;
        if (notifier_.read_effective_color(effective_rgb, effective_error)) {
            result.effective_rgb = effective_rgb;
            if (effective_rgb == result.applied_rgb) {
                result.flags |= ipc::kAccentResultEffectiveStateVerified;
            } else {
                result.flags |= ipc::kAccentResultDwmColorizationMismatch;
            }
        }
        result.flags |= ipc::kAccentResultSnapshotActive;
        result.result = ipc::AccentResultCode::Success;
        result.win32_error = ERROR_SUCCESS;
        return result;
    } catch (...) {
        // A journal may already be committed when allocation or a registry
        // wrapper throws. Require recovery before accepting another apply.
        recovery_ready_ = false;
        result.result = ipc::AccentResultCode::RegistryWriteFailed;
        result.win32_error = ERROR_NOT_ENOUGH_MEMORY;
        return result;
    }
}

ipc::AccentResultPayload WindowsAccentEngine::restore() noexcept {
    ipc::AccentResultPayload result{};
    result.windows_build = version_.build;
    RecoveryJournalData data;
    DWORD error = ERROR_SUCCESS;
    if (!journal_.load(data, error)) {
        result.result = ipc::AccentResultCode::RestoreFailed;
        result.win32_error = error;
        return result;
    }
    const bool had_active_journal = data.accent_active;

    bool ownership_conflict = false;
    bool changed = false;
    if (!restore_journal(error, ownership_conflict, changed)) {
        recovery_ready_ = false;
        result.result = ipc::AccentResultCode::RestoreFailed;
        result.win32_error = error;
        return result;
    }

    result.result = ipc::AccentResultCode::Success;
    result.win32_error = ERROR_SUCCESS;
    if (had_active_journal) {
        // restore_journal also retries notifications when registry values
        // were restored by an earlier attempt and no further write was needed.
        result.flags |= ipc::kAccentResultNotificationSent;
    }
    if (ownership_conflict) {
        result.flags |= ipc::kAccentResultOwnershipConflict;
    }
    recovery_ready_ = true;
    return result;
}

ipc::WindowsAppearanceCapabilitiesPayload WindowsAccentEngine::appearance_capabilities() noexcept {
    ipc::WindowsAppearanceCapabilitiesPayload output{};
    output.windows_major = version_.major;
    output.windows_minor = version_.minor;
    output.windows_build = version_.build;

    const auto accent = capabilities();
    if ((accent.flags & ipc::kAccentCapabilityNativeX64) != 0) {
        output.flags |= ipc::kWindowsAppearanceCapabilityNativeX64;
    }
    if ((accent.flags & ipc::kAccentCapabilityRegistryAccess) != 0) {
        output.flags |= ipc::kWindowsAppearanceCapabilityRegistryAccess;
    }
    if ((accent.flags & ipc::kAccentCapabilityRecoveryReady) != 0) {
        output.flags |= ipc::kWindowsAppearanceCapabilityRecoveryReady;
    }
    if ((accent.flags & ipc::kAccentCapabilityPaletteAvailable) != 0) {
        output.flags |= ipc::kWindowsAppearanceCapabilityAccentValuesAvailable;
    }

    const auto read_dword_value = [this](std::wstring_view name) noexcept {
        RegistryValue value;
        DWORD error = ERROR_SUCCESS;
        if (!registry_.read(kPersonalizeKey, name, value, error)
            || !value.exists || value.type != REG_DWORD
            || value.data.size() != sizeof(std::uint32_t)) return false;
        return true;
    };
    if (read_dword_value(L"AppsUseLightTheme")
        && read_dword_value(L"SystemUsesLightTheme")) {
        output.flags |= ipc::kWindowsAppearanceCapabilityThemeValuesAvailable;
    }

    const bool windows_11 = version_.major == 10 && version_.build >= 22000;
    const bool workstation = version_.product_type == VER_NT_WORKSTATION;
    const bool native_x64 = version_.native_architecture == PROCESSOR_ARCHITECTURE_AMD64;
    const bool registry_ready =
        (accent.flags & ipc::kAccentCapabilityRegistryAccess) != 0;
    if (recovery_ready_ && windows_11 && workstation && native_x64
        && registry_ready
        && (output.flags & ipc::kWindowsAppearanceCapabilityThemeValuesAvailable) != 0) {
        output.flags |= ipc::kWindowsAppearanceCapabilitySupported;
        output.provider = ipc::kWindowsAppearanceProviderWindows11RegistryV1;
    }
    return output;
}

ipc::WindowsAppearanceStatusPayload WindowsAccentEngine::appearance_status() noexcept {
    ipc::WindowsAppearanceStatusPayload output{};
    const auto read_dword_value = [this](
        std::wstring_view key, std::wstring_view name,
        std::uint32_t& result) noexcept {
        RegistryValue value;
        DWORD error = ERROR_SUCCESS;
        if (!registry_.read(key, name, value, error)
            || !value.exists || value.type != REG_DWORD
            || value.data.size() != sizeof(std::uint32_t)) return false;
        result = read_dword(&value, 0);
        return true;
    };

    if (read_dword_value(kPersonalizeKey, L"AppsUseLightTheme",
            output.apps_use_light_theme)) {
        output.flags |= ipc::kWindowsAppearanceStatusAppsLightKnown;
    }
    if (read_dword_value(kPersonalizeKey, L"SystemUsesLightTheme",
            output.system_uses_light_theme)) {
        output.flags |= ipc::kWindowsAppearanceStatusSystemLightKnown;
    }
    if (read_dword_value(kPersonalizeKey, L"ColorPrevalence",
            output.taskbar_accent_visible)) {
        output.flags |= ipc::kWindowsAppearanceStatusTaskbarAccentKnown;
    }

    std::uint32_t accent_abgr = 0;
    if (read_dword_value(kDwmKey, L"AccentColor", accent_abgr)) {
        output.accent_rgb = ((accent_abgr & 0xffu) << 16)
            | (accent_abgr & 0xff00u)
            | ((accent_abgr >> 16) & 0xffu);
        output.flags |= ipc::kWindowsAppearanceStatusAccentColorKnown;
    }
    return output;
}

ipc::WindowsAppearanceResultPayload WindowsAccentEngine::apply_appearance(
    ipc::WindowsAppearanceMode mode, std::uint32_t accent_rgb) noexcept {
    ipc::WindowsAppearanceResultPayload output{};
    output.requested_mode = mode;
    output.requested_rgb = accent_rgb & 0x00ffffffu;

    if ((accent_rgb & 0xff000000u) != 0
        || (mode != ipc::WindowsAppearanceMode::DarkAccentVisible
            && mode != ipc::WindowsAppearanceMode::LightTaskbarNeutral)) {
        output.result = ipc::WindowsAppearanceResultCode::Unsupported;
        output.win32_error = ERROR_INVALID_PARAMETER;
        return output;
    }

    const RgbColor color{
        static_cast<std::uint8_t>((accent_rgb >> 16) & 0xffu),
        static_cast<std::uint8_t>((accent_rgb >> 8) & 0xffu),
        static_cast<std::uint8_t>(accent_rgb & 0xffu)
    };
    const auto applied = apply(color, mode);
    switch (applied.result) {
    case ipc::AccentResultCode::Success:
        output.result = ipc::WindowsAppearanceResultCode::Success;
        break;
    case ipc::AccentResultCode::Unsupported:
        output.result = ipc::WindowsAppearanceResultCode::Unsupported;
        break;
    case ipc::AccentResultCode::RegistryReadFailed:
        output.result = ipc::WindowsAppearanceResultCode::RegistryReadFailed;
        break;
    case ipc::AccentResultCode::RegistryWriteFailed:
        output.result = ipc::WindowsAppearanceResultCode::RegistryWriteFailed;
        break;
    case ipc::AccentResultCode::ReadbackMismatch:
        output.result = ipc::WindowsAppearanceResultCode::ReadbackMismatch;
        break;
    case ipc::AccentResultCode::NotificationFailed:
        output.result = ipc::WindowsAppearanceResultCode::NotificationFailed;
        break;
    default:
        output.result = ipc::WindowsAppearanceResultCode::RestoreFailed;
        break;
    }
    output.win32_error = applied.win32_error;
    if ((applied.flags & ipc::kAccentResultReadbackVerified) != 0) {
        output.flags |= ipc::kWindowsAppearanceResultReadbackVerified;
    }
    if ((applied.flags & ipc::kAccentResultNotificationSent) != 0) {
        output.flags |= ipc::kWindowsAppearanceResultNotificationSent;
    }
    if ((applied.flags & ipc::kAccentResultSnapshotActive) != 0) {
        output.flags |= ipc::kWindowsAppearanceResultSnapshotActive;
    }
    if ((applied.flags & ipc::kAccentResultOwnershipConflict) != 0) {
        output.flags |= ipc::kWindowsAppearanceResultOwnershipConflict;
    }
    const auto observed = appearance_status();
    output.apps_use_light_theme = observed.apps_use_light_theme;
    output.system_uses_light_theme = observed.system_uses_light_theme;
    output.taskbar_accent_visible = observed.taskbar_accent_visible;
    if (mode == ipc::WindowsAppearanceMode::LightTaskbarNeutral
        && (observed.flags & ipc::kWindowsAppearanceStatusTaskbarAccentKnown) != 0
        && observed.taskbar_accent_visible == 0) {
        output.flags |= ipc::kWindowsAppearanceResultTaskbarAccentSuppressed;
    }
    return output;
}

ipc::WindowsAppearanceResultPayload WindowsAccentEngine::restore_appearance() noexcept {
    ipc::WindowsAppearanceResultPayload output{};
    const auto restored = restore();
    output.result = restored.result == ipc::AccentResultCode::Success
        ? ipc::WindowsAppearanceResultCode::Success
        : ipc::WindowsAppearanceResultCode::RestoreFailed;
    output.win32_error = restored.win32_error;
    if ((restored.flags & ipc::kAccentResultNotificationSent) != 0) {
        output.flags |= ipc::kWindowsAppearanceResultNotificationSent;
    }
    if ((restored.flags & ipc::kAccentResultOwnershipConflict) != 0) {
        output.flags |= ipc::kWindowsAppearanceResultOwnershipConflict;
    }
    const auto observed = appearance_status();
    output.apps_use_light_theme = observed.apps_use_light_theme;
    output.system_uses_light_theme = observed.system_uses_light_theme;
    output.taskbar_accent_visible = observed.taskbar_accent_visible;
    return output;
}

} // namespace craybridge::windows
