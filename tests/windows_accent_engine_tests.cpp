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
    std::vector<RegistryKey> writes;
    bool accessible = true;
    bool fail_next_write = false;
    int write_calls = 0;
    int fail_on_write_number = 0;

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
        ++write_calls;
        if (fail_next_write || (fail_on_write_number > 0
                && write_calls == fail_on_write_number)) {
            fail_next_write = false;
            error_code = ERROR_ACCESS_DENIED;
            return false;
        }
        try {
            RegistryValue value;
            value.exists = true;
            value.type = type;
            if (size != 0) value.data.assign(data, data + size);
            const RegistryKey key{std::wstring(key_path), std::wstring(value_name)};
            values[key] = std::move(value);
            writes.push_back(key);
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
    std::uint32_t next_notification_generation = 1;
    std::optional<std::uint32_t> last_requested_rgb;
    bool notify(
        std::optional<std::uint32_t> requested_rgb,
        DWORD& error_code,
        std::uint32_t* notification_generation) noexcept override {
        ++calls;
        last_requested_rgb = requested_rgb;
        if (notification_generation) *notification_generation = next_notification_generation++;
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

    const auto applied = engine.apply({0x12, 0x34, 0x56});
    passed &= expect(
        applied.result == craybridge::windows::ipc::AccentResultCode::Success,
        "apply should commit a recovery journal before writing registry values");
    passed &= expect(
        (applied.flags & craybridge::windows::ipc::kAccentResultPaletteUpdated) != 0,
        "AccentPalette should be reported updated only after its exact final registry readback succeeds");
    passed &= expect(
        applied.notification_generation == 1,
        "apply should expose the native notification generation for diagnostics");
    passed &= expect(
        notifier.last_requested_rgb.has_value()
            && *notifier.last_requested_rgb == 0x123456u,
        "apply should queue the latest requested Accent RGB for background coalescing");

    bool traced_accent_color_write = false;
    bool traced_accent_color_readback = false;
    bool traced_palette_final_readback = false;
    bool traced_notification_queue = false;
    bool traced_completion = false;
    const auto diagnostic_success = static_cast<std::uint32_t>(
        craybridge::windows::ipc::AccentDiagnosticStatus::Succeeded);
    for (std::uint32_t index = 0; index < applied.diagnostic_step_count
            && index < craybridge::windows::ipc::kAccentDiagnosticStepCapacity; ++index) {
        const auto& step = applied.diagnostic_steps[index];
        const auto stage = static_cast<craybridge::windows::ipc::AccentDiagnosticStage>(
            step.stage);
        if (stage == craybridge::windows::ipc::AccentDiagnosticStage::RegistryWrite
            && step.target_index == 0u && step.status == diagnostic_success
            && step.expected_dword == 0xFF563412u) {
            traced_accent_color_write = true;
        }
        if (stage == craybridge::windows::ipc::AccentDiagnosticStage::RegistryReadback
            && step.target_index == 0u && step.status == diagnostic_success
            && step.actual_dword == 0xFF563412u) {
            traced_accent_color_readback = true;
        }
        if (stage == craybridge::windows::ipc::AccentDiagnosticStage::FinalReadback
            && step.target_index == 7u && step.status == diagnostic_success
            && step.expected_type == REG_BINARY && step.actual_type == REG_BINARY
            && step.expected_size == 32u && step.actual_size == 32u
            && std::strcmp(step.expected_hex,
                "123456FF123456FF123456FF123456FF123456FF123456FF123456FF123456FF") == 0
            && std::strcmp(step.actual_hex, step.expected_hex) == 0) {
            traced_palette_final_readback = true;
        }
        if (stage == craybridge::windows::ipc::AccentDiagnosticStage::NotificationQueue
            && step.status == diagnostic_success) {
            traced_notification_queue = true;
        }
        if (stage == craybridge::windows::ipc::AccentDiagnosticStage::OperationCompleted
            && step.status == diagnostic_success) {
            traced_completion = true;
        }
    }
    passed &= expect(
        applied.diagnostic_step_count > 0
            && applied.diagnostic_step_count <= craybridge::windows::ipc::kAccentDiagnosticStepCapacity,
        "Accent apply should return a bounded ordered diagnostic trace");
    passed &= expect(traced_accent_color_write,
        "diagnostic trace should identify the AccentColor registry write and expected DWORD");
    passed &= expect(traced_accent_color_readback,
        "diagnostic trace should expose the observed AccentColor readback DWORD");
    passed &= expect(traced_palette_final_readback,
        "diagnostic trace should expose the final AccentPalette byte count and type");
    passed &= expect(traced_notification_queue,
        "diagnostic trace should identify when the native notification was queued");
    passed &= expect(traced_completion,
        "diagnostic trace should mark completion of the Accent operation");
    passed &= expect(journal.data.accent_active && journal.data.accent_entries.size() == 8,
        "successful apply should journal Accent values, Start/taskbar preference and AccentPalette");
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
    passed &= expect(
        get_dword(registry, personalize, L"ColorPrevalence") == 1,
        "native accent apply should enable the Start/taskbar accent preference");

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
    legacy_journal.data.accent_entries.pop_back();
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
    oldest_journal.data.accent_entries.pop_back();
    oldest_journal.data.accent_entries.pop_back();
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
    const auto oldest_palette = oldest_registry.values.find({explorer, L"AccentPalette"});
    passed &= expect(
        oldest_palette != oldest_registry.values.end()
            && oldest_palette->second.data == palette_original.data,
        "six-entry recovery must preserve AccentPalette it never owned");

    // A second apply must keep the first baseline while updating the expected
    // owned values written by the bridge.
    notifier.effective_rgb = 0xA1B2C3;
    const auto changed_again = engine.apply({0xA1, 0xB2, 0xC3});
    passed &= expect(
        changed_again.result == craybridge::windows::ipc::AccentResultCode::Success,
        "subsequent color updates should reuse the durable original baseline");

    const auto suspended_for_light = engine.disable_start_taskbar_accent({0x12, 0x34, 0x56});
    passed &= expect(
        suspended_for_light.result == craybridge::windows::ipc::AccentResultCode::Success
            && suspended_for_light.applied_rgb == 0x00123456u
            && (suspended_for_light.flags
                & craybridge::windows::ipc::kAccentResultReadbackVerified) != 0
            && (suspended_for_light.flags
                & craybridge::windows::ipc::kAccentResultPaletteUpdated) != 0
            && (suspended_for_light.flags
                & craybridge::windows::ipc::kAccentResultNotificationSent) != 0,
        "Light transition should apply and verify the hidden AccentPalette, then queue the native refresh");
    passed &= expect(
        get_dword(registry, personalize, L"ColorPrevalence") == 0,
        "Light transition must keep the Start/taskbar Accent preference disabled");
    passed &= expect(
        get_dword(registry, dwm, L"AccentColor") == 0xFF563412u
            && get_dword(registry, dwm, L"ColorizationColor") == 0xC4123456u
            && get_dword(registry, dwm, L"ColorizationAfterglow") == 0xC4123456u
            && get_dword(registry, explorer, L"AccentColorMenu") == 0xFF563412u
            && get_dword(registry, explorer, L"StartColorMenu") == 0xFF563412u
            && get_dword(registry, desktop, L"AutoColorization") == 0,
        "Light transition must apply the selected Accent to every internal color value");
    const auto light_palette = registry.values.find({explorer, L"AccentPalette"});
    bool light_palette_matches = light_palette != registry.values.end()
        && light_palette->second.type == REG_BINARY
        && light_palette->second.data.size() == 32;
    if (light_palette_matches) {
        for (std::size_t offset = 0; offset < 32; offset += 4) {
            light_palette_matches = light_palette_matches
                && light_palette->second.data[offset] == 0x12
                && light_palette->second.data[offset + 1] == 0x34
                && light_palette->second.data[offset + 2] == 0x56
                && light_palette->second.data[offset + 3] == 0xff;
        }
    }
    passed &= expect(light_palette_matches,
        "Light transition must apply the selected color to all AccentPalette entries");
    passed &= expect(
        get_dword(registry, dwm, L"ColorPrevalence") == 1
            && get_dword(registry, dwm, L"EnableWindowColorization") == 1,
        "temporary Start/taskbar Accent suspension must preserve title-bar preferences");
    const auto disabled_session_color = get_dword(registry, dwm, L"AccentColor");
    const auto resumed_dark = engine.apply({0x10, 0x20, 0x30});
    passed &= expect(
        resumed_dark.result == craybridge::windows::ipc::AccentResultCode::Success
            && get_dword(registry, personalize, L"ColorPrevalence") == 1
            && get_dword(registry, dwm, L"AccentColor") != disabled_session_color,
        "returning to custom color should re-enable Accent without replacing the original baseline");

    const auto restored = engine.restore();
    passed &= expect(
        restored.result == craybridge::windows::ipc::AccentResultCode::Success,
        "restore should return to the original registry state");
    passed &= expect(
        equal_registry(registry.values, original),
        "restore must preserve exact types, bytes and missing values");
    passed &= expect(
        !notifier.last_requested_rgb.has_value(),
        "restore should queue a refresh of the restored registry state, not replay an Accent RGB");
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

    // A Light preset may be the first rule applied. It still needs to snapshot
    // the prior checkbox value so the original user preference can be restored.
    FakeRegistry light_only_registry;
    seed_registry(light_only_registry);
    light_only_registry.values[{personalize, L"ColorPrevalence"}] = dword(1);
    const auto light_only_original = light_only_registry.values;
    FakeNotifier light_only_notifier;
    FakeJournal light_only_journal;
    WindowsAccentEngine light_only_engine(
        light_only_registry, light_only_notifier, light_only_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(light_only_engine.recover_pending(recovery_error),
        "Light-only session should initialize Accent recovery");
    const auto light_only_result = light_only_engine.disable_start_taskbar_accent({0x12, 0x34, 0x56});
    passed &= expect(
        light_only_result.result == craybridge::windows::ipc::AccentResultCode::Success
            && light_only_result.applied_rgb == 0x00123456u
            && get_dword(light_only_registry, personalize, L"ColorPrevalence") == 0
            && get_dword(light_only_registry, dwm, L"AccentColor") == 0xFF563412u
            && get_dword(light_only_registry, explorer, L"AccentColorMenu") == 0xFF563412u
            && get_dword(light_only_registry, desktop, L"AutoColorization") == 0
            && !light_only_registry.writes.empty()
            && light_only_registry.writes.front()
                == RegistryKey{personalize, L"ColorPrevalence"}
            && light_only_journal.data.accent_active,
        "Light-only session should journal and apply the selected Accent while keeping it hidden");
    const auto light_only_restore = light_only_engine.restore();
    passed &= expect(
        light_only_restore.result == craybridge::windows::ipc::AccentResultCode::Success
            && equal_registry(light_only_registry.values, light_only_original),
        "leaving a Light-only session must restore the original checkbox value and registry bytes");

    FakeRegistry missing_preference_registry;
    seed_registry(missing_preference_registry);
    missing_preference_registry.values.erase({personalize, L"ColorPrevalence"});
    const auto missing_preference_original = missing_preference_registry.values;
    FakeNotifier missing_preference_notifier;
    FakeJournal missing_preference_journal;
    WindowsAccentEngine missing_preference_engine(
        missing_preference_registry, missing_preference_notifier,
        missing_preference_journal, {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(missing_preference_engine.recover_pending(recovery_error),
        "missing Start/taskbar preference journal should initialize");
    const auto missing_preference_apply =
        missing_preference_engine.disable_start_taskbar_accent({0x12, 0x34, 0x56});
    passed &= expect(
        missing_preference_apply.result == craybridge::windows::ipc::AccentResultCode::Success
            && missing_preference_apply.applied_rgb == 0x00123456u
            && get_dword(missing_preference_registry, personalize, L"ColorPrevalence") == 0
            && get_dword(missing_preference_registry, dwm, L"AccentColor") == 0xFF563412u,
        "Light-only session should create a temporary DWORD and install the selected hidden Accent when the preference was absent");
    const auto missing_preference_restore = missing_preference_engine.restore();
    passed &= expect(
        missing_preference_restore.result == craybridge::windows::ipc::AccentResultCode::Success
            && equal_registry(missing_preference_registry.values, missing_preference_original)
            && missing_preference_registry.values.find({personalize, L"ColorPrevalence"})
                == missing_preference_registry.values.end(),
        "leaving Light should remove ColorPrevalence when it was originally absent");

    FakeRegistry suspension_conflict_registry;
    seed_registry(suspension_conflict_registry);
    FakeNotifier suspension_conflict_notifier;
    FakeJournal suspension_conflict_journal;
    WindowsAccentEngine suspension_conflict_engine(
        suspension_conflict_registry, suspension_conflict_notifier,
        suspension_conflict_journal, {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(suspension_conflict_engine.recover_pending(recovery_error),
        "Accent suspension conflict test journal should initialize");
    const auto conflict_setup = suspension_conflict_engine.apply({0x22, 0x33, 0x44});
    passed &= expect(
        conflict_setup.result == craybridge::windows::ipc::AccentResultCode::Success,
        "Accent suspension conflict setup should apply a custom Accent");
    suspension_conflict_registry.values[{personalize, L"ColorPrevalence"}] = dword(2);
    const auto suspension_conflict = suspension_conflict_engine.disable_start_taskbar_accent({0x12, 0x34, 0x56});
    passed &= expect(
        suspension_conflict.result == craybridge::windows::ipc::AccentResultCode::RestoreFailed
            && (suspension_conflict.flags
                & craybridge::windows::ipc::kAccentResultOwnershipConflict) != 0
            && get_dword(suspension_conflict_registry, personalize, L"ColorPrevalence") == 2
            && suspension_conflict_journal.data.accent_active,
        "Light suspension must preserve an externally changed Start/taskbar preference and retain its journal");

    FakeRegistry accent_rgb_conflict_registry;
    seed_registry(accent_rgb_conflict_registry);
    FakeNotifier accent_rgb_conflict_notifier;
    FakeJournal accent_rgb_conflict_journal;
    WindowsAccentEngine accent_rgb_conflict_engine(
        accent_rgb_conflict_registry, accent_rgb_conflict_notifier,
        accent_rgb_conflict_journal, {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(accent_rgb_conflict_engine.recover_pending(recovery_error),
        "Accent RGB conflict test journal should initialize");
    const auto accent_rgb_conflict_setup =
        accent_rgb_conflict_engine.apply({0x22, 0x33, 0x44});
    passed &= expect(
        accent_rgb_conflict_setup.result == craybridge::windows::ipc::AccentResultCode::Success,
        "Accent RGB conflict setup should apply a custom color");
    accent_rgb_conflict_registry.values[{dwm, L"AccentColor"}] = dword(0xFFABCDEFu);
    const auto accent_rgb_conflict =
        accent_rgb_conflict_engine.disable_start_taskbar_accent({0x12, 0x34, 0x56});
    passed &= expect(
        accent_rgb_conflict.result == craybridge::windows::ipc::AccentResultCode::RestoreFailed
            && (accent_rgb_conflict.flags
                & craybridge::windows::ipc::kAccentResultOwnershipConflict) != 0
            && get_dword(accent_rgb_conflict_registry, dwm, L"AccentColor") == 0xFFABCDEFu
            && get_dword(accent_rgb_conflict_registry, personalize, L"ColorPrevalence") == 1
            && accent_rgb_conflict_journal.data.accent_active,
        "Light suspension must not overwrite an externally modified Accent RGB value");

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
    registry.values[{dwm, L"AccentColor"}] = externally_owned;
    const auto ownership_restore = restarted_engine.restore();
    passed &= expect(
        ownership_restore.result == craybridge::windows::ipc::AccentResultCode::Success
            && (ownership_restore.flags
                & craybridge::windows::ipc::kAccentResultOwnershipConflict) != 0,
        "restore should report that a registry value was changed externally");

    bool trace_preserved_external_value = false;
    bool trace_restored_registry_value = false;
    for (std::uint32_t index = 0;
         index < ownership_restore.diagnostic_step_count
             && index < craybridge::windows::ipc::kAccentDiagnosticStepCapacity;
         ++index) {
        const auto& step = ownership_restore.diagnostic_steps[index];
        const auto stage = static_cast<craybridge::windows::ipc::AccentDiagnosticStage>(
            step.stage);
        if (stage == craybridge::windows::ipc::AccentDiagnosticStage::OwnershipCheck
            && step.target_index == 0u
            && step.status == static_cast<std::uint32_t>(
                craybridge::windows::ipc::AccentDiagnosticStatus::Skipped)
            && step.actual_dword == 0xFFABCDEFu) {
            trace_preserved_external_value = true;
        }
        if (stage == craybridge::windows::ipc::AccentDiagnosticStage::RegistryReadback
            && step.target_index == 1u
            && step.status == static_cast<std::uint32_t>(
                craybridge::windows::ipc::AccentDiagnosticStatus::Succeeded)
            && step.actual_dword == 0xC4112233u) {
            trace_restored_registry_value = true;
        }
    }
    passed &= expect(trace_preserved_external_value,
        "restore trace should identify an externally changed registry value that was preserved");
    passed &= expect(trace_restored_registry_value,
        "restore trace should identify another registry value restored and read back successfully");
    passed &= expect(
        get_dword(registry, dwm, L"AccentColor") == 0xFFABCDEFu,
        "restore must preserve a value no longer owned by the bridge");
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

    bool trace_identified_failed_write = false;
    bool trace_identified_rollback = false;
    for (std::uint32_t index = 0;
         index < write_failure_result.diagnostic_step_count
             && index < craybridge::windows::ipc::kAccentDiagnosticStepCapacity;
         ++index) {
        const auto& step = write_failure_result.diagnostic_steps[index];
        const auto stage = static_cast<craybridge::windows::ipc::AccentDiagnosticStage>(
            step.stage);
        if (stage == craybridge::windows::ipc::AccentDiagnosticStage::RegistryWrite
            && step.target_index == 0u
            && step.status == static_cast<std::uint32_t>(
                craybridge::windows::ipc::AccentDiagnosticStatus::Failed)
            && step.win32_error == ERROR_ACCESS_DENIED) {
            trace_identified_failed_write = true;
        }
        if (stage == craybridge::windows::ipc::AccentDiagnosticStage::Rollback
            && step.status == static_cast<std::uint32_t>(
                craybridge::windows::ipc::AccentDiagnosticStatus::Succeeded)) {
            trace_identified_rollback = true;
        }
    }
    passed &= expect(trace_identified_failed_write,
        "failed registry write trace should expose its target and Win32 error");
    passed &= expect(trace_identified_rollback,
        "failed Accent apply trace should report its rollback result");
    passed &= expect(
        equal_registry(write_failure_registry.values, write_failure_original)
            && !write_failure_journal.data.accent_active,
        "failed apply should roll back values and clear the journal");

    // A later target write failure during Light must restore the previous
    // Accent session to the original baseline without losing its journal.
    FakeRegistry light_write_failure_registry;
    seed_registry(light_write_failure_registry);
    light_write_failure_registry.values[{personalize, L"ColorPrevalence"}] = dword(1);
    const auto light_write_failure_original = light_write_failure_registry.values;
    FakeNotifier light_write_failure_notifier;
    FakeJournal light_write_failure_journal;
    WindowsAccentEngine light_write_failure_engine(
        light_write_failure_registry, light_write_failure_notifier,
        light_write_failure_journal, {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(light_write_failure_engine.recover_pending(recovery_error),
        "Light write-failure test journal should initialize");
    const auto light_write_failure_setup =
        light_write_failure_engine.apply({0x23, 0x45, 0x67});
    passed &= expect(
        light_write_failure_setup.result == craybridge::windows::ipc::AccentResultCode::Success,
        "Light write-failure test should start with a custom Accent session");
    light_write_failure_registry.fail_on_write_number =
        light_write_failure_registry.write_calls + 4;
    const auto light_write_failure =
        light_write_failure_engine.disable_start_taskbar_accent({0x12, 0x34, 0x56});
    passed &= expect(
        light_write_failure.result == craybridge::windows::ipc::AccentResultCode::RegistryWriteFailed
            && equal_registry(
                light_write_failure_registry.values, light_write_failure_original)
            && !light_write_failure_journal.data.accent_active,
        "a later Accent write failure must roll back the partial hidden-color update and preserve the original baseline");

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
