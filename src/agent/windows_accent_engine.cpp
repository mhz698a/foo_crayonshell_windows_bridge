#include "windows_accent_engine.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <dwmapi.h>
#include <winternl.h>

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

struct ValueSpec {
    const wchar_t* key;
    const wchar_t* name;
};

constexpr std::array<ValueSpec, 7> kCapturedValues{{
    {kDwmKey, L"AccentColor"},
    {kDwmKey, L"ColorizationColor"},
    {kDwmKey, L"ColorizationAfterglow"},
    {kExplorerAccentKey, L"AccentColorMenu"},
    {kExplorerAccentKey, L"StartColorMenu"},
    {kExplorerAccentKey, L"AccentPalette"},
    {kDesktopKey, L"AutoColorization"}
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

bool send_setting_change(const wchar_t* section, DWORD& error_code) noexcept {
    DWORD_PTR ignored = 0;
    const LRESULT result = ::SendMessageTimeoutW(
        HWND_BROADCAST,
        WM_SETTINGCHANGE,
        0,
        reinterpret_cast<LPARAM>(section),
        SMTO_ABORTIFHUNG | SMTO_BLOCK,
        1000,
        &ignored);
    if (result == 0) {
        error_code = ::GetLastError();
        if (error_code == ERROR_SUCCESS) error_code = ERROR_TIMEOUT;
        return false;
    }
    return true;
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
    bool success = true;
    DWORD first_error = ERROR_SUCCESS;

    if (!send_setting_change(kDwmKey, error_code)) {
        success = false;
        first_error = error_code;
    }
    if (!send_setting_change(kExplorerAccentKey, error_code)) {
        success = false;
        if (first_error == ERROR_SUCCESS) first_error = error_code;
    }

    DWORD_PTR ignored = 0;
    if (::SendMessageTimeoutW(
            HWND_BROADCAST, WM_THEMECHANGED, 0, 0,
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &ignored) == 0) {
        success = false;
        if (first_error == ERROR_SUCCESS) {
            first_error = ::GetLastError();
            if (first_error == ERROR_SUCCESS) first_error = ERROR_TIMEOUT;
        }
    }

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
    WindowsVersionInfo version) noexcept
    : registry_(registry), notifier_(notifier), version_(version) {}

ipc::AccentCapabilitiesPayload WindowsAccentEngine::capabilities() noexcept {
    ipc::AccentCapabilitiesPayload output{};
    output.windows_major = version_.major;
    output.windows_minor = version_.minor;
    output.windows_build = version_.build;

    const bool workstation = version_.product_type == VER_NT_WORKSTATION;
    const bool native_x64 = version_.native_architecture == PROCESSOR_ARCHITECTURE_AMD64;
    const bool windows_11 = version_.major == 10 && version_.build >= 22000;
    if (windows_11) output.flags |= ipc::kAccentCapabilityWindows11;
    if (workstation) output.flags |= ipc::kAccentCapabilityWorkstation;
    if (native_x64) output.flags |= ipc::kAccentCapabilityNativeX64;

    const bool registry_access =
        registry_.can_access(kDwmKey)
        && registry_.can_access(kExplorerAccentKey)
        && registry_.can_access(kDesktopKey);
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

    if (windows_11 && workstation && native_x64 && registry_access
        && dwm_query_available) {
        output.flags |= ipc::kAccentCapabilitySupported;
        output.provider = ipc::kAccentProviderWindows11RegistryV1;
    }
    return output;
}

const RegistryValue* WindowsAccentEngine::original_value(
    std::wstring_view key_path,
    std::wstring_view value_name) const noexcept {
    for (const auto& item : snapshot_) {
        if (item.key_path == key_path && item.value_name == value_name) {
            return &item.value;
        }
    }
    return nullptr;
}

bool WindowsAccentEngine::capture_snapshot(DWORD& error_code) noexcept {
    if (snapshot_active_) {
        error_code = ERROR_SUCCESS;
        return true;
    }

    std::vector<SnapshotEntry> captured;
    try {
        captured.reserve(kCapturedValues.size());
        for (const auto& spec : kCapturedValues) {
            SnapshotEntry entry;
            entry.key_path = spec.key;
            entry.value_name = spec.name;
            if (!registry_.read(entry.key_path, entry.value_name, entry.value, error_code)) {
                return false;
            }
            captured.push_back(std::move(entry));
        }
    } catch (...) {
        error_code = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    snapshot_ = std::move(captured);
    snapshot_active_ = true;
    error_code = ERROR_SUCCESS;
    return true;
}

bool WindowsAccentEngine::restore_snapshot(DWORD& error_code) noexcept {
    if (!snapshot_active_) {
        error_code = ERROR_SUCCESS;
        return true;
    }

    bool success = true;
    DWORD first_error = ERROR_SUCCESS;
    for (const auto& entry : snapshot_) {
        DWORD current_error = ERROR_SUCCESS;
        const bool restored = entry.value.exists
            ? registry_.write(
                entry.key_path, entry.value_name, entry.value.type,
                entry.value.data.empty() ? nullptr : entry.value.data.data(),
                entry.value.data.size(), current_error)
            : registry_.erase(entry.key_path, entry.value_name, current_error);
        if (!restored) {
            success = false;
            if (first_error == ERROR_SUCCESS) first_error = current_error;
        }
    }

    if (success && !notifier_.notify(first_error)) success = false;
    if (success) {
        snapshot_.clear();
        snapshot_active_ = false;
        error_code = ERROR_SUCCESS;
        return true;
    }

    error_code = first_error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : first_error;
    return false;
}

ipc::AccentResultPayload WindowsAccentEngine::apply(RgbColor color) noexcept {
    ipc::AccentResultPayload result{};
    result.windows_build = version_.build;
    result.applied_rgb =
        (static_cast<std::uint32_t>(color.red) << 16)
        | (static_cast<std::uint32_t>(color.green) << 8)
        | static_cast<std::uint32_t>(color.blue);

    const auto capability = capabilities();
    if ((capability.flags & ipc::kAccentCapabilitySupported) == 0) {
        result.result = ipc::AccentResultCode::Unsupported;
        result.win32_error = ERROR_NOT_SUPPORTED;
        return result;
    }

    DWORD error = ERROR_SUCCESS;
    if (!capture_snapshot(error)) {
        result.result = ipc::AccentResultCode::RegistryReadFailed;
        result.win32_error = error;
        return result;
    }

    std::vector<SnapshotEntry> targets;
    try {
        const auto* colorization = original_value(kDwmKey, L"ColorizationColor");
        const auto* afterglow = original_value(kDwmKey, L"ColorizationAfterglow");
        const auto colorization_alpha = static_cast<std::uint8_t>(
            read_dword(colorization, 0xC4000000u) >> 24);
        const auto afterglow_alpha = static_cast<std::uint8_t>(
            read_dword(afterglow, 0xC4000000u) >> 24);

        targets.reserve(6);
        targets.push_back({kDwmKey, L"AccentColor",
            make_dword_value(to_abgr(color))});
        targets.push_back({kDwmKey, L"ColorizationColor",
            make_dword_value(to_argb(color, colorization_alpha))});
        targets.push_back({kDwmKey, L"ColorizationAfterglow",
            make_dword_value(to_argb(color, afterglow_alpha))});
        targets.push_back({kExplorerAccentKey, L"AccentColorMenu",
            make_dword_value(to_abgr(color))});
        targets.push_back({kExplorerAccentKey, L"StartColorMenu",
            make_dword_value(to_abgr(color))});

        targets.push_back({kDesktopKey, L"AutoColorization", make_dword_value(0)});
    } catch (...) {
        result.result = ipc::AccentResultCode::RegistryWriteFailed;
        result.win32_error = ERROR_NOT_ENOUGH_MEMORY;
        return result;
    }

    for (const auto& target : targets) {
        if (!registry_.write(
                target.key_path, target.value_name, target.value.type,
                target.value.data.empty() ? nullptr : target.value.data.data(),
                target.value.data.size(), error)) {
            DWORD restore_error = ERROR_SUCCESS;
            if (!restore_snapshot(restore_error)) {
                result.result = ipc::AccentResultCode::RestoreFailed;
                result.win32_error = restore_error;
            } else {
                result.result = ipc::AccentResultCode::RegistryWriteFailed;
                result.win32_error = error;
            }
            return result;
        }
    }

    bool readback_matches = true;
    for (const auto& target : targets) {
        RegistryValue actual;
        if (!registry_.read(target.key_path, target.value_name, actual, error)
            || !same_value(actual, target.value)) {
            readback_matches = false;
            break;
        }
    }
    if (!readback_matches) {
        DWORD restore_error = ERROR_SUCCESS;
        const bool restored = restore_snapshot(restore_error);
        result.result = restored
            ? ipc::AccentResultCode::ReadbackMismatch
            : ipc::AccentResultCode::RestoreFailed;
        result.win32_error = restored ? ERROR_INVALID_DATA : restore_error;
        return result;
    }
    result.flags |= ipc::kAccentResultReadbackVerified;

    if (!notifier_.notify(error)) {
        DWORD restore_error = ERROR_SUCCESS;
        const bool restored = restore_snapshot(restore_error);
        result.result = restored
            ? ipc::AccentResultCode::NotificationFailed
            : ipc::AccentResultCode::RestoreFailed;
        result.win32_error = restored ? error : restore_error;
        return result;
    }

    result.flags |= ipc::kAccentResultNotificationSent;

    std::uint32_t effective_rgb = 0;
    bool effective_match = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (!notifier_.read_effective_color(effective_rgb, error)) {
            DWORD restore_error = ERROR_SUCCESS;
            const bool restored = restore_snapshot(restore_error);
            result.result = restored
                ? ipc::AccentResultCode::EffectiveStateUnavailable
                : ipc::AccentResultCode::RestoreFailed;
            result.win32_error = restored ? error : restore_error;
            result.effective_rgb = effective_rgb;
            return result;
        }
        if (effective_rgb == result.applied_rgb) {
            effective_match = true;
            break;
        }
        if (attempt != 4) ::Sleep(50);
    }

    result.effective_rgb = effective_rgb;
    if (!effective_match) {
        DWORD restore_error = ERROR_SUCCESS;
        const bool restored = restore_snapshot(restore_error);
        result.result = restored
            ? ipc::AccentResultCode::EffectiveStateMismatch
            : ipc::AccentResultCode::RestoreFailed;
        result.win32_error = restored ? ERROR_INVALID_DATA : restore_error;
        return result;
    }
    result.flags |= ipc::kAccentResultEffectiveStateVerified;
    result.flags |= ipc::kAccentResultSnapshotActive;
    result.result = ipc::AccentResultCode::Success;
    result.win32_error = ERROR_SUCCESS;
    return result;
}

ipc::AccentResultPayload WindowsAccentEngine::restore() noexcept {
    ipc::AccentResultPayload result{};
    result.windows_build = version_.build;
    const bool had_active_snapshot = snapshot_active_;

    DWORD error = ERROR_SUCCESS;
    if (!restore_snapshot(error)) {
        result.result = ipc::AccentResultCode::RestoreFailed;
        result.win32_error = error;
        return result;
    }

    result.result = ipc::AccentResultCode::Success;
    result.win32_error = ERROR_SUCCESS;
    if (had_active_snapshot) result.flags |= ipc::kAccentResultNotificationSent;
    return result;
}

} // namespace craybridge::windows
