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
            output = it == values.end() ? RegistryValue{} : it->second;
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

class FakeJournal final : public IRecoveryJournalStore {
public:
    RecoveryJournalData data;
    bool fail_load = false;
    bool fail_save = false;
    bool fail_clear = false;

    bool load(RecoveryJournalData& output, DWORD& error_code) noexcept override {
        if (fail_load) {
            error_code = ERROR_CRC;
            return false;
        }
        try {
            output = data;
            error_code = ERROR_SUCCESS;
            return true;
        } catch (...) {
            error_code = ERROR_NOT_ENOUGH_MEMORY;
            return false;
        }
    }

    bool save(const RecoveryJournalData& input, DWORD& error_code) noexcept override {
        if (fail_save) {
            error_code = ERROR_WRITE_FAULT;
            return false;
        }
        try {
            data = input;
            error_code = ERROR_SUCCESS;
            return true;
        } catch (...) {
            error_code = ERROR_NOT_ENOUGH_MEMORY;
            return false;
        }
    }

    bool clear(DWORD& error_code) noexcept override {
        if (fail_clear) {
            error_code = ERROR_ACCESS_DENIED;
            return false;
        }
        data = {};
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
    const std::wstring personalize =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

    registry.values[{dwm, L"AccentColor"}] = dword(0xFF332211u);
    registry.values[{dwm, L"ColorizationColor"}] = dword(0xC4112233u);
    registry.values[{dwm, L"ColorizationAfterglow"}] = dword(0xC4112233u);
    registry.values[{explorer, L"AccentColorMenu"}] = dword(0xFF332211u);
    registry.values[{explorer, L"StartColorMenu"}] = dword(0xFF332211u);
    registry.values[{personalize, L"ColorPrevalence"}] = dword(0);
    registry.values[{personalize, L"AppsUseLightTheme"}] = dword(1);
    registry.values[{personalize, L"SystemUsesLightTheme"}] = dword(1);
    // The separate title-bar/window-border preference must not be altered.
    registry.values[{dwm, L"ColorPrevalence"}] = dword(1);
    registry.values[{dwm, L"EnableWindowColorization"}] = dword(1);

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
    constexpr wchar_t personalize[] =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

    FakeRegistry registry;
    seed_registry(registry);
    const auto original = registry.values;
    const auto palette_original_it = original.find({explorer, L"AccentPalette"});
    const auto palette_original = palette_original_it == original.end()
        ? RegistryValue{} : palette_original_it->second;
    FakeNotifier notifier;
    notifier.effective_rgb = 0x123456;
    FakeJournal journal;
    WindowsAccentEngine engine(
        registry, notifier, journal,
        {10, 0, 26100, VER_NT_WORKSTATION});

    const auto capabilities = engine.capabilities();
    passed &= expect(
        (capabilities.flags & craybridge::windows::ipc::kAccentCapabilitySupported) == 0,
        "Accent provider should remain unavailable until startup recovery has run");

    DWORD recovery_error = ERROR_SUCCESS;
    passed &= expect(engine.recover_pending(recovery_error),
        "empty durable journal should allow Accent provider startup");
    const auto ready_capabilities = engine.capabilities();
    passed &= expect(
        (ready_capabilities.flags & craybridge::windows::ipc::kAccentCapabilitySupported) != 0,
        "Windows 11 workstation should select provider after successful recovery");
    const auto appearance_capabilities = engine.appearance_capabilities();
    passed &= expect(
        (appearance_capabilities.flags
            & craybridge::windows::ipc::kWindowsAppearanceCapabilitySupported) != 0
            && (appearance_capabilities.flags
                & craybridge::windows::ipc::kWindowsAppearanceCapabilityThemeValuesAvailable) != 0,
        "appearance capabilities should require readable Windows mode values and recovery readiness");

    const auto applied = engine.apply_appearance(
        ipc::WindowsAppearanceMode::DarkAccentVisible, 0x00123456u);
    passed &= expect(
        applied.result == ipc::WindowsAppearanceResultCode::Success
            && applied.requested_mode == ipc::WindowsAppearanceMode::DarkAccentVisible
            && applied.requested_rgb == 0x00123456u,
        "explicit dark appearance should apply through the typed Windows Appearance contract");
    passed &= expect(journal.data.accent_active && journal.data.accent_entries.size() == 10,
        "successful apply should journal Accent values, Start/taskbar preference and AccentPalette");
    passed &= expect(
        (applied.flags & ipc::kWindowsAppearanceResultReadbackVerified) != 0
            && (applied.flags & ipc::kWindowsAppearanceResultNotificationSent) != 0
            && (applied.flags & ipc::kWindowsAppearanceResultSnapshotActive) != 0,
        "dark appearance should report registry verification, notification and active recovery snapshot separately");
    passed &= expect(
        applied.apps_use_light_theme == 0
            && applied.system_uses_light_theme == 0
            && applied.taskbar_accent_visible == 1,
        "dark appearance result should report dark app/system modes and visible taskbar Accent");
    const auto dark_status = engine.appearance_status();
    passed &= expect(
        (dark_status.flags & ipc::kWindowsAppearanceStatusAppsLightKnown) != 0
            && (dark_status.flags & ipc::kWindowsAppearanceStatusSystemLightKnown) != 0
            && (dark_status.flags & ipc::kWindowsAppearanceStatusTaskbarAccentKnown) != 0
            && (dark_status.flags & ipc::kWindowsAppearanceStatusAccentColorKnown) != 0
            && dark_status.apps_use_light_theme == 0
            && dark_status.system_uses_light_theme == 0
            && dark_status.taskbar_accent_visible == 1
            && dark_status.accent_rgb == 0x123456u,
        "appearance status should expose the exact dark mode, visible Accent and selected RGB");
    passed &= expect(
        get_dword(registry, dwm, L"AccentColor") == 0xFF563412u,
        "DWM AccentColor should use the Windows ABGR DWORD representation");
    passed &= expect(
        get_dword(registry, dwm, L"ColorizationColor") == 0xC4123456u,
        "DWM ColorizationColor should retain its original alpha channel");
    passed &= expect(
        get_dword(registry, desktop, L"AutoColorization") == 0,
        "manual accent should disable wallpaper auto-colorization while active");
    passed &= expect(
        get_dword(registry, personalize, L"ColorPrevalence") == 1,
        "dark appearance should enable the Start/taskbar accent preference");
    passed &= expect(
        get_dword(registry, personalize, L"AppsUseLightTheme") == 0
            && get_dword(registry, personalize, L"SystemUsesLightTheme") == 0,
        "dark appearance should set both Windows theme preferences to dark");

    const auto palette_applied = registry.values.find({explorer, L"AccentPalette"});
    bool palette_matches = palette_applied != registry.values.end()
        && palette_applied->second.exists
        && palette_applied->second.type == REG_BINARY
        && palette_applied->second.data.size() == 32;
    if (palette_matches) {
        for (std::size_t offset = 0; offset < 32; offset += 4) {
            palette_matches = palette_matches
                && palette_applied->second.data[offset] == 0x12
                && palette_applied->second.data[offset + 1] == 0x34
                && palette_applied->second.data[offset + 2] == 0x56
                && palette_applied->second.data[offset + 3] == 0xff;
        }
    }
    passed &= expect(
        palette_matches,
        "Start/taskbar AccentPalette should contain eight RGBA entries for the selected color");
    passed &= expect(
        get_dword(registry, dwm, L"ColorPrevalence") == 1
            && get_dword(registry, dwm, L"EnableWindowColorization") == 1,
        "native Accent must not alter the separate title-bar/window-border setting");

    // The previous build stored seven entries and never owned AccentPalette.
    // under Themes\Personalize. Its pending recovery remains valid and must
    // leave that new preference untouched.
    FakeRegistry legacy_registry;
    seed_registry(legacy_registry);
    FakeJournal legacy_journal;
    legacy_journal.data = journal.data;
    legacy_journal.data.accent_entries.resize(7);
    for (const auto& entry : legacy_journal.data.accent_entries) {
        legacy_registry.values[{entry.key_path, entry.value_name}] = entry.expected;
    }
    FakeNotifier legacy_notifier;
    WindowsAccentEngine legacy_recovery(
        legacy_registry, legacy_notifier, legacy_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(legacy_recovery.recover_pending(recovery_error),
        "six-entry legacy journal should remain recoverable");
    const auto legacy_palette = legacy_registry.values.find({explorer, L"AccentPalette"});
    passed &= expect(
        legacy_palette != legacy_registry.values.end()
            && legacy_palette->second.data == palette_original.data,
        "seven-entry legacy recovery must not claim the newly managed AccentPalette");
    passed &= expect(!legacy_journal.data.accent_active,
        "seven-entry legacy journal should clear after a successful restore");

    // The oldest six-entry journal predates both the Personalize checkbox and
    // AccentPalette ownership.
    FakeRegistry oldest_registry;
    seed_registry(oldest_registry);
    FakeJournal oldest_journal;
    oldest_journal.data = journal.data;
    oldest_journal.data.accent_entries.resize(6);
    for (const auto& entry : oldest_journal.data.accent_entries) {
        oldest_registry.values[{entry.key_path, entry.value_name}] = entry.expected;
    }
    FakeNotifier oldest_notifier;
    WindowsAccentEngine oldest_recovery(
        oldest_registry, oldest_notifier, oldest_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(oldest_recovery.recover_pending(recovery_error),
        "six-entry oldest journal should remain recoverable");
    passed &= expect(
        get_dword(oldest_registry, personalize, L"ColorPrevalence") == 0,
        "six-entry recovery must not claim the added Start/taskbar checkbox");
    passed &= expect(
        get_dword(oldest_registry, personalize, L"AppsUseLightTheme") == 1
            && get_dword(oldest_registry, personalize, L"SystemUsesLightTheme") == 1,
        "legacy Accent recovery must leave Windows light/dark preferences untouched");
    const auto oldest_palette = oldest_registry.values.find({explorer, L"AccentPalette"});
    passed &= expect(
        oldest_palette != oldest_registry.values.end()
            && oldest_palette->second.data == palette_original.data,
        "six-entry recovery must preserve AccentPalette it never owned");

    // Switching to light mode updates the expected values but must retain
    // the first captured baseline. Accent remains selected while taskbar
    // Accent prevalence is suppressed.
    const auto light_applied = engine.apply_appearance(
        ipc::WindowsAppearanceMode::LightTaskbarNeutral, 0x00456789u);
    passed &= expect(
        light_applied.result == ipc::WindowsAppearanceResultCode::Success
            && light_applied.requested_mode == ipc::WindowsAppearanceMode::LightTaskbarNeutral
            && light_applied.requested_rgb == 0x00456789u,
        "light appearance should apply through the unified session IPC result");
    passed &= expect(
        (light_applied.flags & ipc::kWindowsAppearanceResultReadbackVerified) != 0
            && (light_applied.flags & ipc::kWindowsAppearanceResultTaskbarAccentSuppressed) != 0,
        "light appearance result should distinguish registry verification and taskbar Accent suppression");
    const auto light_status = engine.appearance_status();
    passed &= expect(
        (light_status.flags & ipc::kWindowsAppearanceStatusAccentColorKnown) != 0
            && light_status.accent_rgb == 0x00456789u
            && light_status.taskbar_accent_visible == 0,
        "appearance status should report retained Accent color and suppressed taskbar prevalence");
    passed &= expect(
        get_dword(registry, personalize, L"AppsUseLightTheme") == 1
            && get_dword(registry, personalize, L"SystemUsesLightTheme") == 1,
        "light appearance should set both Windows theme preferences to light");
    passed &= expect(
        get_dword(registry, personalize, L"ColorPrevalence") == 0,
        "light appearance should suppress taskbar Accent without clearing the selected Accent");
    passed &= expect(
        light_applied.apps_use_light_theme == 1
            && light_applied.system_uses_light_theme == 1,
        "light apply result should report both observed Windows theme preferences");
    passed &= expect(
        light_status.apps_use_light_theme == 1
            && light_status.system_uses_light_theme == 1,
        "appearance status should independently report both Windows light-mode values");
    passed &= expect(
        get_dword(registry, dwm, L"AccentColor") == 0xFF896745u
            && get_dword(registry, explorer, L"AccentColorMenu") == 0xFF896745u
            && get_dword(registry, explorer, L"StartColorMenu") == 0xFF896745u,
        "light appearance should retain the selected Accent in DWM and Explorer values");

    const auto light_palette = registry.values.find({explorer, L"AccentPalette"});
    bool light_palette_matches = light_palette != registry.values.end()
        && light_palette->second.exists
        && light_palette->second.type == REG_BINARY
        && light_palette->second.data.size() == 32;
    if (light_palette_matches) {
        for (std::size_t offset = 0; offset < 32; offset += 4) {
            light_palette_matches = light_palette_matches
                && light_palette->second.data[offset] == 0x45
                && light_palette->second.data[offset + 1] == 0x67
                && light_palette->second.data[offset + 2] == 0x89
                && light_palette->second.data[offset + 3] == 0xff;
        }
    }
    passed &= expect(
        light_palette_matches,
        "light appearance should retain the selected Accent in all eight Explorer palette entries");
    passed &= expect(
        get_dword(registry, dwm, L"ColorPrevalence") == 1
            && get_dword(registry, dwm, L"EnableWindowColorization") == 1,
        "light appearance must not alter the independent title-bar/window-border preference");

    // A second transition back to dark mode must still keep the first baseline.
    notifier.effective_rgb = 0xA1B2C3;
    const auto changed_again = engine.apply_appearance(
        ipc::WindowsAppearanceMode::DarkAccentVisible, 0x00A1B2C3u);
    passed &= expect(
        changed_again.result == ipc::WindowsAppearanceResultCode::Success
            && (changed_again.flags & ipc::kWindowsAppearanceResultReadbackVerified) != 0
            && changed_again.apps_use_light_theme == 0
            && changed_again.system_uses_light_theme == 0
            && changed_again.taskbar_accent_visible == 1,
        "returning from light to explicit dark mode should re-enable taskbar Accent and reuse the original baseline");

    const auto restored = engine.restore_appearance();
    passed &= expect(
        restored.result == craybridge::windows::ipc::WindowsAppearanceResultCode::Success,
        "appearance restore should return to the original registry state");
    passed &= expect(
        equal_registry(registry.values, original),
        "restore must preserve exact types, bytes and missing values");
    const auto palette_after_restore = registry.values.find({explorer, L"AccentPalette"});
    passed &= expect(
        palette_after_restore != registry.values.end()
            && palette_after_restore->second.type == palette_original.type
            && palette_after_restore->second.data == palette_original.data,
        "restore must return AccentPalette byte-for-byte to its original value");

    const int notifications_after_restore = notifier.calls;
    const auto restored_again = engine.restore();
    passed &= expect(
        restored_again.result == craybridge::windows::ipc::AccentResultCode::Success,
        "restore should be idempotent when no session is active");
    passed &= expect(
        notifier.calls == notifications_after_restore,
        "idempotent no-op restore should not broadcast redundant notifications");

    // Simulate helper termination after apply: a fresh engine instance must
    // use the persisted journal to recover before accepting Accent requests.
    notifier.effective_rgb = 0x654321;
    const auto crash_applied = engine.apply({0x65, 0x43, 0x21});
    passed &= expect(
        crash_applied.result == craybridge::windows::ipc::AccentResultCode::Success,
        "crash-recovery setup apply should succeed");
    WindowsAccentEngine restarted_engine(
        registry, notifier, journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(
        restarted_engine.recover_pending(recovery_error),
        "new helper instance should recover an unfinished Accent session");
    passed &= expect(
        equal_registry(registry.values, original) && !journal.data.accent_active,
        "startup recovery should restore prior values and clear the journal");

    // If a user changes a value while the bridge is active, restore preserves
    // that value while restoring only registry values still owned by us.
    notifier.effective_rgb = 0x223344;
    const auto ownership_apply = restarted_engine.apply({0x22, 0x33, 0x44});
    passed &= expect(
        ownership_apply.result == craybridge::windows::ipc::AccentResultCode::Success,
        "ownership test apply should succeed");
    const auto externally_owned = dword(0xFFABCDEFu);
    const auto externally_owned_theme = dword(1);
    registry.values[{dwm, L"AccentColor"}] = externally_owned;
    registry.values[{personalize, L"AppsUseLightTheme"}] = externally_owned_theme;
    const auto ownership_restore = restarted_engine.restore();
    passed &= expect(
        ownership_restore.result == craybridge::windows::ipc::AccentResultCode::Success
            && (ownership_restore.flags
                & craybridge::windows::ipc::kAccentResultOwnershipConflict) != 0,
        "restore should report that a registry value was changed externally");
    passed &= expect(
        get_dword(registry, dwm, L"AccentColor") == 0xFFABCDEFu,
        "restore must preserve a value no longer owned by the bridge");
    passed &= expect(
        get_dword(registry, personalize, L"AppsUseLightTheme") == 1,
        "restore must preserve an externally changed Windows theme preference");
    passed &= expect(
        get_dword(registry, dwm, L"ColorizationColor") == 0xC4112233u,
        "restore must still restore untouched values owned by the bridge");

    // On a subsequent apply, an external value becomes the new restore
    // baseline, rather than being overwritten by the old captured snapshot.
    notifier.effective_rgb = 0x345678;
    const auto baseline_update = restarted_engine.apply({0x34, 0x56, 0x78});
    passed &= expect(
        baseline_update.result == craybridge::windows::ipc::AccentResultCode::Success,
        "apply after external registry change should safely adopt the new baseline");
    const auto baseline_restore = restarted_engine.restore();
    passed &= expect(
        baseline_restore.result == craybridge::windows::ipc::AccentResultCode::Success
            && get_dword(registry, dwm, L"AccentColor") == 0xFFABCDEFu,
        "later restore should return to the external value adopted as baseline");

    FakeRegistry unsupported_registry;
    seed_registry(unsupported_registry);
    FakeNotifier unsupported_notifier;
    FakeJournal unsupported_journal;
    WindowsAccentEngine unsupported(
        unsupported_registry, unsupported_notifier, unsupported_journal,
        {10, 0, 19045, VER_NT_WORKSTATION});
    passed &= expect(unsupported.recover_pending(recovery_error),
        "unsupported hosts should still load an empty journal");
    const auto unsupported_result = unsupported.apply({1, 2, 3});
    passed &= expect(
        unsupported_result.result == craybridge::windows::ipc::AccentResultCode::Unsupported,
        "Windows 10 build should be rejected by the Windows 11 provider");

    FakeRegistry write_failure_registry;
    seed_registry(write_failure_registry);
    const auto write_failure_original = write_failure_registry.values;
    FakeNotifier write_failure_notifier;
    FakeJournal write_failure_journal;
    WindowsAccentEngine write_failure(
        write_failure_registry, write_failure_notifier, write_failure_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(write_failure.recover_pending(recovery_error),
        "write-failure test journal should initialize");
    write_failure_registry.fail_next_write = true;
    const auto write_failure_result = write_failure.apply({9, 8, 7});
    passed &= expect(
        write_failure_result.result == craybridge::windows::ipc::AccentResultCode::RegistryWriteFailed,
        "registry write error should be reported after journal rollback");
    passed &= expect(
        equal_registry(write_failure_registry.values, write_failure_original)
            && !write_failure_journal.data.accent_active,
        "failed apply should roll back values and clear the journal");

    FakeRegistry mismatch_registry;
    seed_registry(mismatch_registry);
    const auto mismatch_original = mismatch_registry.values;
    FakeNotifier mismatch_notifier;
    mismatch_notifier.effective_rgb = 0xABCDEF;
    FakeJournal mismatch_journal;
    WindowsAccentEngine mismatch(
        mismatch_registry, mismatch_notifier, mismatch_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(mismatch.recover_pending(recovery_error),
        "DWM mismatch test journal should initialize");
    const auto mismatch_result = mismatch.apply({0x12, 0x34, 0x56});
    passed &= expect(
        mismatch_result.result == craybridge::windows::ipc::AccentResultCode::Success,
        "DWM colorization mismatch must not fail an otherwise verified registry apply");
    passed &= expect(
        mismatch_result.effective_rgb == 0xABCDEF
            && (mismatch_result.flags
                & craybridge::windows::ipc::kAccentResultDwmColorizationMismatch) != 0
            && mismatch_journal.data.accent_active,
        "DWM colorization mismatch should remain available as diagnostic telemetry");
    passed &= expect(
        get_dword(mismatch_registry, dwm, L"AccentColor") == 0xFF563412u,
        "DWM telemetry mismatch must not roll back the verified AccentColor write");
    const auto mismatch_restore = mismatch.restore();
    passed &= expect(
        mismatch_restore.result == craybridge::windows::ipc::AccentResultCode::Success
            && equal_registry(mismatch_registry.values, mismatch_original)
            && !mismatch_journal.data.accent_active,
        "explicit restore should still return all Accent values to their original state");

    FakeNotifier unavailable_notifier;
    unavailable_notifier.effective_query_succeeds = false;
    FakeJournal unavailable_journal;
    WindowsAccentEngine unavailable(
        mismatch_registry, unavailable_notifier, unavailable_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(unavailable.recover_pending(recovery_error),
        "DWM-unavailable test journal should initialize");
    passed &= expect(
        (unavailable.capabilities().flags
            & craybridge::windows::ipc::kAccentCapabilitySupported) != 0,
        "registry-backed Accent provider must not require DWM telemetry");
    const auto unavailable_result = unavailable.apply({0x12, 0x34, 0x56});
    passed &= expect(
        unavailable_result.result == craybridge::windows::ipc::AccentResultCode::Success
            && unavailable_journal.data.accent_active,
        "Accent apply should succeed when the optional DWM colorization query is unavailable");
    const auto unavailable_restore = unavailable.restore();
    passed &= expect(
        unavailable_restore.result == craybridge::windows::ipc::AccentResultCode::Success
            && equal_registry(mismatch_registry.values, mismatch_original),
        "Accent restore should remain available when DWM telemetry cannot be queried");

    // A partial restore must leave the durable journal available so a
    // newly started helper can finish the remaining owned values.
    FakeRegistry interrupted_registry;
    seed_registry(interrupted_registry);
    const auto interrupted_original = interrupted_registry.values;
    FakeNotifier interrupted_notifier;
    FakeJournal interrupted_journal;
    WindowsAccentEngine interrupted_engine(
        interrupted_registry, interrupted_notifier, interrupted_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(interrupted_engine.recover_pending(recovery_error),
        "interrupted restore test should initialize recovery");
    const auto interrupted_apply = interrupted_engine.apply_appearance(
        ipc::WindowsAppearanceMode::LightTaskbarNeutral, 0x00335577u);
    passed &= expect(
        interrupted_apply.result == ipc::WindowsAppearanceResultCode::Success,
        "interrupted restore setup should apply light appearance");
    interrupted_registry.fail_next_write = true;
    const auto partial_restore = interrupted_engine.restore_appearance();
    passed &= expect(
        partial_restore.result == ipc::WindowsAppearanceResultCode::RestoreFailed
            && interrupted_journal.data.accent_active,
        "partial registry restore must report failure and retain the recovery journal");
    WindowsAccentEngine resumed_engine(
        interrupted_registry, interrupted_notifier, interrupted_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(resumed_engine.recover_pending(recovery_error),
        "a restarted helper should finish an interrupted partial restore");
    passed &= expect(
        equal_registry(interrupted_registry.values, interrupted_original)
            && !interrupted_journal.data.accent_active,
        "startup recovery should restore all remaining values and clear the journal");

    // If registry restoration succeeds but shell notification fails, keep
    // the journal active and retry the notification on the next startup.
    FakeRegistry notification_registry;
    seed_registry(notification_registry);
    const auto notification_original = notification_registry.values;
    FakeNotifier notification_notifier;
    FakeJournal notification_journal;
    WindowsAccentEngine notification_engine(
        notification_registry, notification_notifier, notification_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(notification_engine.recover_pending(recovery_error),
        "notification retry test should initialize recovery");
    const auto notification_apply = notification_engine.apply_appearance(
        ipc::WindowsAppearanceMode::DarkAccentVisible, 0x00664422u);
    passed &= expect(
        notification_apply.result == ipc::WindowsAppearanceResultCode::Success,
        "notification retry setup should apply dark appearance");
    notification_notifier.succeeds = false;
    const auto notification_restore = notification_engine.restore_appearance();
    passed &= expect(
        notification_restore.result == ipc::WindowsAppearanceResultCode::RestoreFailed
            && notification_journal.data.accent_active
            && equal_registry(notification_registry.values, notification_original),
        "failed restore notification must retain the journal after registry values are restored");
    const int notification_attempts_after_failure = notification_notifier.calls;
    notification_notifier.succeeds = true;
    WindowsAccentEngine notification_resumed_engine(
        notification_registry, notification_notifier, notification_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(notification_resumed_engine.recover_pending(recovery_error),
        "startup recovery should retry a previously failed shell notification");
    passed &= expect(
        notification_notifier.calls == notification_attempts_after_failure + 1
            && !notification_journal.data.accent_active
            && equal_registry(notification_registry.values, notification_original),
        "retry should notify the shell again before clearing the restored journal");

    FakeJournal corrupt_journal;
    corrupt_journal.fail_load = true;
    WindowsAccentEngine corrupt(
        registry, notifier, corrupt_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(
        !corrupt.recover_pending(recovery_error)
            && (corrupt.capabilities().flags
                & craybridge::windows::ipc::kAccentCapabilitySupported) == 0,
        "corrupt or unreadable journal must fail closed and disable Accent changes");
    const auto corrupt_appearance_capabilities = corrupt.appearance_capabilities();
    passed &= expect(
        (corrupt_appearance_capabilities.flags
            & craybridge::windows::ipc::kWindowsAppearanceCapabilityRecoveryReady) == 0,
        "Appearance capabilities must not report recovery-ready while the durable journal is unreadable");

    FakeRegistry arm_registry;
    seed_registry(arm_registry);
    FakeNotifier arm_notifier;
    FakeJournal arm_journal;
    WindowsAccentEngine arm64(
        arm_registry, arm_notifier, arm_journal,
        {10, 0, 26100, VER_NT_WORKSTATION, PROCESSOR_ARCHITECTURE_ARM64});
    passed &= expect(arm64.recover_pending(recovery_error),
        "ARM64 host should still initialize recovery");
    const auto arm_result = arm64.apply({1, 2, 3});
    passed &= expect(
        arm_result.result == craybridge::windows::ipc::AccentResultCode::Unsupported,
        "ARM64 must remain unsupported until a native provider is validated");

    if (!passed) std::cerr << "Windows Accent Engine tests failed.\n";
    return passed;
}
