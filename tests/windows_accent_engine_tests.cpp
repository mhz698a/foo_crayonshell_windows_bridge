#include "../src/agent/windows_accent_engine.h"

#include <Windows.h>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace craybridge::windows;

namespace {

using RegistryKey = std::pair<std::wstring, std::wstring>;

class FakeRegistry final : public IRegistryStore {
public:
    std::map<RegistryKey, RegistryValue> values;
    bool accessible = true;
    bool fail_next_write = false;

    bool can_access(std::wstring_view) noexcept override {
        return accessible;
    }

    bool read(
        std::wstring_view key_path,
        std::wstring_view value_name,
        RegistryValue& output,
        DWORD& error_code) noexcept override {
        try {
            const auto it = values.find({std::wstring(key_path), std::wstring(value_name)});
            if (it == values.end()) {
                output = {};
            } else {
                output = it->second;
            }
            error_code = ERROR_SUCCESS;
            return true;
        } catch (...) {
            error_code = ERROR_NOT_ENOUGH_MEMORY;
            return false;
        }
    }

    bool write(
        std::wstring_view key_path,
        std::wstring_view value_name,
        DWORD type,
        const std::uint8_t* data,
        std::size_t size,
        DWORD& error_code) noexcept override {
        if (fail_next_write) {
            fail_next_write = false;
            error_code = ERROR_ACCESS_DENIED;
            return false;
        }
        try {
            RegistryValue value;
            value.exists = true;
            value.type = type;
            if (size != 0) value.data.assign(data, data + size);
            values[{std::wstring(key_path), std::wstring(value_name)}] = std::move(value);
            error_code = ERROR_SUCCESS;
            return true;
        } catch (...) {
            error_code = ERROR_NOT_ENOUGH_MEMORY;
            return false;
        }
    }

    bool erase(
        std::wstring_view key_path,
        std::wstring_view value_name,
        DWORD& error_code) noexcept override {
        values.erase({std::wstring(key_path), std::wstring(value_name)});
        error_code = ERROR_SUCCESS;
        return true;
    }
};

class FakeNotifier final : public IWindowsSettingsNotifier {
public:
    int calls = 0;
    bool succeeds = true;
    bool effective_query_succeeds = true;
    std::uint32_t effective_rgb = 0;

    bool notify(DWORD& error_code) noexcept override {
        ++calls;
        error_code = succeeds ? ERROR_SUCCESS : ERROR_TIMEOUT;
        return succeeds;
    }

    bool read_effective_color(std::uint32_t& rgb, DWORD& error_code) noexcept override {
        rgb = effective_rgb;
        error_code = effective_query_succeeds ? ERROR_SUCCESS : ERROR_GEN_FAILURE;
        return effective_query_succeeds;
    }
};

RegistryValue dword(std::uint32_t value) {
    RegistryValue result;
    result.exists = true;
    result.type = REG_DWORD;
    result.data.resize(sizeof(value));
    std::memcpy(result.data.data(), &value, sizeof(value));
    return result;
}

void seed_registry(FakeRegistry& registry) {
    const std::wstring dwm = L"Software\\Microsoft\\Windows\\DWM";
    const std::wstring explorer =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent";
    const std::wstring desktop = L"Control Panel\\Desktop";

    registry.values[{dwm, L"AccentColor"}] = dword(0xFF332211u);
    registry.values[{dwm, L"ColorizationColor"}] = dword(0xC4112233u);
    registry.values[{dwm, L"ColorizationAfterglow"}] = dword(0xC4112233u);
    registry.values[{explorer, L"AccentColorMenu"}] = dword(0xFF332211u);
    registry.values[{explorer, L"StartColorMenu"}] = dword(0xFF332211u);

    RegistryValue palette;
    palette.exists = true;
    palette.type = REG_BINARY;
    palette.data.resize(32);
    for (std::size_t i = 0; i < palette.data.size(); i += 4) {
        palette.data[i] = static_cast<std::uint8_t>(i);
        palette.data[i + 1] = static_cast<std::uint8_t>(i + 1);
        palette.data[i + 2] = static_cast<std::uint8_t>(i + 2);
        palette.data[i + 3] = 0;
    }
    registry.values[{explorer, L"AccentPalette"}] = palette;

    // AutoColorization is intentionally absent to verify absence restoration.
    (void)desktop;
}

bool equal_registry(
    const std::map<RegistryKey, RegistryValue>& left,
    const std::map<RegistryKey, RegistryValue>& right) {
    if (left.size() != right.size()) return false;
    auto a = left.begin();
    auto b = right.begin();
    for (; a != left.end(); ++a, ++b) {
        if (a->first != b->first || a->second.exists != b->second.exists
            || a->second.type != b->second.type || a->second.data != b->second.data) {
            return false;
        }
    }
    return true;
}

bool expect(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << "FAILED: " << message << '\n';
    return false;
}

std::uint32_t get_dword(
    const FakeRegistry& registry,
    const std::wstring& key,
    const std::wstring& name) {
    const auto it = registry.values.find({key, name});
    if (it == registry.values.end() || it->second.data.size() != 4) return 0;
    std::uint32_t value = 0;
    std::memcpy(&value, it->second.data.data(), sizeof(value));
    return value;
}

} // namespace

bool run_windows_accent_engine_tests() {
    bool passed = true;
    constexpr wchar_t dwm[] = L"Software\\Microsoft\\Windows\\DWM";
    constexpr wchar_t explorer[] =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent";
    constexpr wchar_t desktop[] = L"Control Panel\\Desktop";

    FakeRegistry registry;
    seed_registry(registry);
    const auto original = registry.values;
    FakeNotifier notifier;
    notifier.effective_rgb = 0x123456;
    WindowsAccentEngine engine(registry, notifier, {10, 0, 26100, VER_NT_WORKSTATION});

    const auto capabilities = engine.capabilities();
    passed &= expect(
        (capabilities.flags & craybridge::windows::ipc::kAccentCapabilitySupported) != 0,
        "Windows 11 workstation with writable registry should select a provider");
    passed &= expect(
        capabilities.provider == craybridge::windows::ipc::kAccentProviderWindows11RegistryV1,
        "supported host should select registry provider v1");
    passed &= expect(
        (capabilities.flags & craybridge::windows::ipc::kAccentCapabilityPaletteAvailable) != 0,
        "32-byte accent palette should be detected");

    const auto applied = engine.apply({0x12, 0x34, 0x56});
    passed &= expect(
        applied.result == craybridge::windows::ipc::AccentResultCode::Success,
        "apply should complete after registry readback, notification and DWM verification");
    passed &= expect(
        applied.effective_rgb == 0x123456
            && (applied.flags & craybridge::windows::ipc::kAccentResultEffectiveStateVerified) != 0,
        "apply should return the DWM-reported effective RGB color");
    passed &= expect(
        get_dword(registry, dwm, L"AccentColor") == 0xFF563412u,
        "DWM AccentColor should use the Windows ABGR DWORD representation");
    passed &= expect(
        get_dword(registry, dwm, L"ColorizationColor") == 0xC4123456u,
        "DWM ColorizationColor should retain its original alpha channel");
    passed &= expect(
        get_dword(registry, desktop, L"AutoColorization") == 0,
        "manual accent should disable wallpaper auto-colorization while active");

    const auto palette = registry.values.find({explorer, L"AccentPalette"});
    passed &= expect(
        palette != registry.values.end()
            && palette->second.data[12] == 0x12
            && palette->second.data[13] == 0x34
            && palette->second.data[14] == 0x56
            && palette->second.data[15] == 0,
        "AccentPalette should remain unchanged until its per-surface slots are mapped");

    passed &= expect(
        palette != registry.values.end()
            && palette->second.data == original.find({explorer, L"AccentPalette"})->second.data,
        "AccentPalette should be preserved byte-for-byte by the Accent Engine");

    // A second theme color must continue to use the first captured baseline.
    notifier.effective_rgb = 0xA1B2C3;
    const auto changed_again = engine.apply({0xA1, 0xB2, 0xC3});
    passed &= expect(
        changed_again.result == craybridge::windows::ipc::AccentResultCode::Success,
        "subsequent color updates should reuse the original snapshot");
    const auto restored = engine.restore();
    passed &= expect(
        restored.result == craybridge::windows::ipc::AccentResultCode::Success,
        "restore should return to the original registry state");
    passed &= expect(
        equal_registry(registry.values, original),
        "restore must preserve exact types, bytes and missing values");
    const int notifications_after_restore = notifier.calls;

    const auto restored_again = engine.restore();
    passed &= expect(
        restored_again.result == craybridge::windows::ipc::AccentResultCode::Success,
        "restore should be idempotent when no session is active");
    passed &= expect(
        notifier.calls == notifications_after_restore,
        "idempotent no-op restore should not broadcast redundant notifications");

    FakeRegistry unsupported_registry;
    seed_registry(unsupported_registry);
    const auto unsupported_original = unsupported_registry.values;
    FakeNotifier unsupported_notifier;
    WindowsAccentEngine unsupported(
        unsupported_registry, unsupported_notifier, {10, 0, 19045, VER_NT_WORKSTATION});
    const auto unsupported_result = unsupported.apply({1, 2, 3});
    passed &= expect(
        unsupported_result.result == craybridge::windows::ipc::AccentResultCode::Unsupported,
        "Windows 10 build should be rejected by the Windows 11 provider");
    passed &= expect(
        equal_registry(unsupported_registry.values, unsupported_original),
        "unsupported OS must not modify the registry");

    FakeRegistry write_failure_registry;
    seed_registry(write_failure_registry);
    const auto write_failure_original = write_failure_registry.values;
    write_failure_registry.fail_next_write = true;
    FakeNotifier write_failure_notifier;
    WindowsAccentEngine write_failure(
        write_failure_registry, write_failure_notifier, {10, 0, 26100, VER_NT_WORKSTATION});
    const auto write_failure_result = write_failure.apply({9, 8, 7});
    passed &= expect(
        write_failure_result.result == craybridge::windows::ipc::AccentResultCode::RegistryWriteFailed,
        "registry write error should be reported");
    passed &= expect(
        equal_registry(write_failure_registry.values, write_failure_original),
        "failed apply should roll back captured values");

    FakeRegistry mismatch_registry;
    seed_registry(mismatch_registry);
    const auto mismatch_original = mismatch_registry.values;
    FakeNotifier mismatch_notifier;
    mismatch_notifier.effective_rgb = 0xABCDEF;
    WindowsAccentEngine mismatch(
        mismatch_registry, mismatch_notifier, {10, 0, 26100, VER_NT_WORKSTATION});
    const auto mismatch_result = mismatch.apply({0x12, 0x34, 0x56});
    passed &= expect(
        mismatch_result.result == craybridge::windows::ipc::AccentResultCode::EffectiveStateMismatch,
        "DWM mismatch must return a distinct diagnostic");
    passed &= expect(
        mismatch_result.effective_rgb == 0xABCDEF,
        "DWM mismatch diagnostic should include the observed effective color");
    passed &= expect(
        equal_registry(mismatch_registry.values, mismatch_original),
        "DWM mismatch must roll back the original registry state");

    FakeRegistry unavailable_registry;
    seed_registry(unavailable_registry);
    const auto unavailable_original = unavailable_registry.values;
    FakeNotifier unavailable_notifier;
    unavailable_notifier.effective_query_succeeds = false;
    WindowsAccentEngine unavailable(
        unavailable_registry, unavailable_notifier, {10, 0, 26100, VER_NT_WORKSTATION});
    const auto unavailable_result = unavailable.apply({0x12, 0x34, 0x56});
    passed &= expect(
        unavailable_result.result == craybridge::windows::ipc::AccentResultCode::Unsupported,
        "provider should be unavailable when DWM effective-color query is unavailable");
    passed &= expect(
        equal_registry(unavailable_registry.values, unavailable_original),
        "DWM query unavailability must be detected before any registry write");

    FakeRegistry arm_registry;
    seed_registry(arm_registry);
    const auto arm_original = arm_registry.values;
    FakeNotifier arm_notifier;
    WindowsAccentEngine arm64(
        arm_registry, arm_notifier,
        {10, 0, 26100, VER_NT_WORKSTATION, PROCESSOR_ARCHITECTURE_ARM64});
    const auto arm_result = arm64.apply({1, 2, 3});
    passed &= expect(
        arm_result.result == craybridge::windows::ipc::AccentResultCode::Unsupported,
        "ARM64 must remain unsupported until a native provider is validated");
    passed &= expect(
        equal_registry(arm_registry.values, arm_original),
        "unsupported ARM64 host must not modify registry values");

    if (!passed) std::cerr << "Windows Accent Engine tests failed.\n";
    return passed;
}
