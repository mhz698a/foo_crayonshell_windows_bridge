#include "../src/agent/windows_appearance_engine.h"

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace craybridge::windows;

namespace {

class FakeRegistry final : public IRegistryStore {
public:
    using Key = std::pair<std::wstring, std::wstring>;
    std::map<Key, RegistryValue> values;
    std::wstring fail_write_name;

    bool can_access(std::wstring_view) noexcept override { return true; }

    bool read(
        std::wstring_view key_path,
        std::wstring_view value_name,
        RegistryValue& output,
        DWORD& error_code) noexcept override {
        const auto found = values.find({std::wstring(key_path), std::wstring(value_name)});
        output = found == values.end() ? RegistryValue{} : found->second;
        error_code = ERROR_SUCCESS;
        return true;
    }

    bool write(
        std::wstring_view key_path,
        std::wstring_view value_name,
        DWORD type,
        const std::uint8_t* data,
        std::size_t size,
        DWORD& error_code) noexcept override {
        if (value_name == fail_write_name) {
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

    RegistryValue get(std::wstring_view name) const {
        const auto found = values.find({
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            std::wstring(name)});
        return found == values.end() ? RegistryValue{} : found->second;
    }
};

class FakeJournal final : public IAppearanceJournalStore {
public:
    AppearanceRecoveryJournalData data;
    bool fail_load = false;
    bool fail_save = false;
    bool fail_clear = false;

    bool load(AppearanceRecoveryJournalData& output, DWORD& error_code) noexcept override {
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

    bool save(const AppearanceRecoveryJournalData& input, DWORD& error_code) noexcept override {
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

class FakeNotifier final : public IWindowsAppearanceNotifier {
public:
    std::uint32_t notifications = 0;
    bool fail = false;

    bool notify(DWORD& error_code) noexcept override {
        ++notifications;
        error_code = fail ? ERROR_GEN_FAILURE : ERROR_SUCCESS;
        return !fail;
    }
};

RegistryValue dword(std::uint32_t value) {
    RegistryValue output;
    output.exists = true;
    output.type = REG_DWORD;
    output.data.resize(sizeof(value));
    std::memcpy(output.data.data(), &value, sizeof(value));
    return output;
}

bool equal(const RegistryValue& left, const RegistryValue& right) {
    return left.exists == right.exists
        && (!left.exists || (left.type == right.type && left.data == right.data));
}

bool expect(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << "FAILED: " << message << '\n';
    return false;
}

} // namespace

bool run_windows_appearance_engine_tests() {
    constexpr wchar_t kApps[] = L"AppsUseLightTheme";
    constexpr wchar_t kSystem[] = L"SystemUsesLightTheme";
    bool passed = true;

    FakeRegistry registry;
    registry.values[{
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", kApps}]
        = dword(1);
    FakeNotifier notifier;
    FakeJournal journal;
    WindowsAppearanceEngine engine(
        registry, notifier, journal, {10, 0, 26100, VER_NT_WORKSTATION});

    DWORD error = ERROR_SUCCESS;
    passed &= expect(engine.recover_pending(error),
        "clean journal should permit Appearance startup");
    passed &= expect(
        (engine.capabilities().flags & ipc::kAppearanceCapabilityRecoveryReady) != 0,
        "recovery-ready capability should be set after startup recovery");

    const auto dark = engine.apply(ipc::AppearanceMode::Dark);
    passed &= expect(dark.result == ipc::AppearanceResultCode::Success,
        "Dark should apply successfully");
    passed &= expect(equal(registry.get(kApps), dword(0))
        && equal(registry.get(kSystem), dword(0)),
        "Dark should set both Windows appearance DWORDs to zero");
    passed &= expect(journal.data.active && journal.data.entries.size() == 2,
        "Dark should persist a two-entry recovery journal");

    const auto original_apps = std::find_if(
        journal.data.entries.begin(), journal.data.entries.end(),
        [](const AppearanceRecoveryEntry& entry) { return entry.value_name == kApps; });
    const auto original_system = std::find_if(
        journal.data.entries.begin(), journal.data.entries.end(),
        [](const AppearanceRecoveryEntry& entry) { return entry.value_name == kSystem; });
    passed &= expect(original_apps != journal.data.entries.end()
        && equal(original_apps->original, dword(1)),
        "the first AppsUseLightTheme snapshot must remain unchanged");
    passed &= expect(original_system != journal.data.entries.end()
        && !original_system->original.exists,
        "the missing original SystemUsesLightTheme must be recorded as absent");

    const auto light = engine.apply(ipc::AppearanceMode::Light);
    passed &= expect(light.result == ipc::AppearanceResultCode::Success,
        "Light transition should apply successfully");
    passed &= expect(equal(registry.get(kApps), dword(1))
        && equal(registry.get(kSystem), dword(1)),
        "Light should set both Windows appearance DWORDs to one");

    const auto restore = engine.restore();
    passed &= expect(restore.result == ipc::AppearanceResultCode::Success,
        "Restore should complete after Dark/Light transitions");
    passed &= expect(equal(registry.get(kApps), dword(1)),
        "Restore should recover original AppsUseLightTheme bytes");
    passed &= expect(!registry.get(kSystem).exists,
        "Restore should delete SystemUseLightTheme when originally absent");
    passed &= expect(!journal.data.active,
        "successful Restore should clear the Appearance journal");
    passed &= expect(
        engine.restore().result == ipc::AppearanceResultCode::Success,
        "Restore should be idempotent when no session is active");

    FakeRegistry conflict_registry;
    conflict_registry.values[{
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", kApps}]
        = dword(1);
    conflict_registry.values[{
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", kSystem}]
        = dword(1);
    FakeNotifier conflict_notifier;
    FakeJournal conflict_journal;
    WindowsAppearanceEngine conflict_engine(
        conflict_registry, conflict_notifier, conflict_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(conflict_engine.recover_pending(error),
        "ownership-conflict scenario should initialize");
    passed &= expect(conflict_engine.apply(ipc::AppearanceMode::Dark).result
        == ipc::AppearanceResultCode::Success,
        "ownership-conflict scenario should first apply Dark");
    passed &= expect(conflict_registry.write(
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        kSystem, REG_DWORD,
        dword(42).data.data(), sizeof(std::uint32_t), error),
        "simulated external user edit should succeed");
    const auto conflict_restore = conflict_engine.restore();
    passed &= expect(conflict_restore.result == ipc::AppearanceResultCode::OwnershipConflict,
        "Restore should report an ownership conflict after an external edit");
    passed &= expect(equal(conflict_registry.get(kApps), dword(1)),
        "Restore should still recover the Appearance value it continues to own");
    passed &= expect(equal(conflict_registry.get(kSystem), dword(42)),
        "Restore must preserve an externally modified Appearance value");
    passed &= expect(conflict_journal.data.active,
        "journal must remain available while an ownership conflict needs reconciliation");

    FakeRegistry corrupt_registry;
    FakeNotifier corrupt_notifier;
    FakeJournal corrupt_journal;
    corrupt_journal.fail_load = true;
    WindowsAppearanceEngine corrupt_engine(
        corrupt_registry, corrupt_notifier, corrupt_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(!corrupt_engine.recover_pending(error),
        "unreadable recovery journal must fail closed");
    passed &= expect(
        (corrupt_engine.capabilities().flags
            & ipc::kAppearanceCapabilityRecoveryReady) == 0,
        "recovery-ready must remain unset when journal loading fails");

    FakeRegistry failure_registry;
    failure_registry.values[{
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", kApps}]
        = dword(1);
    FakeNotifier failure_notifier;
    FakeJournal failure_journal;
    WindowsAppearanceEngine failure_engine(
        failure_registry, failure_notifier, failure_journal,
        {10, 0, 26100, VER_NT_WORKSTATION});
    passed &= expect(failure_engine.recover_pending(error),
        "write-failure scenario should initialize");
    failure_registry.fail_write_name = kSystem;
    const auto failed_apply = failure_engine.apply(ipc::AppearanceMode::Dark);
    passed &= expect(failed_apply.result == ipc::AppearanceResultCode::RegistryWriteFailed,
        "registry write errors should be surfaced to the caller");
    passed &= expect(failure_journal.data.active,
        "journal must survive partial writes for later recovery");
    passed &= expect(failure_engine.apply(ipc::AppearanceMode::Light).result
        == ipc::AppearanceResultCode::RecoveryPending,
        "a new Appearance mode must be blocked while partial-write recovery is pending");
    failure_registry.fail_write_name.clear();
    passed &= expect(failure_engine.restore().result == ipc::AppearanceResultCode::Success,
        "Restore should reconcile a partial application after the write fault is cleared");
    passed &= expect(!failure_journal.data.active
        && equal(failure_registry.get(kApps), dword(1))
        && !failure_registry.get(kSystem).exists,
        "partial application recovery should return both values to their exact originals");

    AppearanceRecoveryJournalData serialized;
    serialized.active = true;
    AppearanceRecoveryEntry saved_apps;
    saved_apps.value_name = kApps;
    saved_apps.original = dword(1);
    saved_apps.previous = dword(1);
    saved_apps.expected = dword(0);
    AppearanceRecoveryEntry saved_system;
    saved_system.value_name = kSystem;
    saved_system.original = {};
    saved_system.previous = {};
    saved_system.expected = dword(0);
    serialized.entries = {saved_apps, saved_system};
    std::vector<std::uint8_t> encoded;
    AppearanceRecoveryJournalData decoded;
    passed &= expect(encode_appearance_journal(serialized, encoded)
        && decode_appearance_journal(encoded, decoded)
        && decoded.entries.size() == 2
        && !decoded.entries[1].original.exists,
        "journal encoding should preserve absent originals and expected values");

    if (!passed) std::cerr << "Windows Appearance Engine tests failed.\n";
    return passed;
}
