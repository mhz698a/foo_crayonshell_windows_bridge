#include "../src/agent/windows_accent_engine.h"

#include <Windows.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace craybridge::windows;

namespace {

struct Target {
    const wchar_t* key;
    const wchar_t* name;
};

constexpr std::array<Target, 8> kTargets{{
    {L"Software\\Microsoft\\Windows\\DWM", L"AccentColor"},
    {L"Software\\Microsoft\\Windows\\DWM", L"ColorizationColor"},
    {L"Software\\Microsoft\\Windows\\DWM", L"ColorizationAfterglow"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"AccentColorMenu"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"StartColorMenu"},
    {L"Control Panel\\Desktop", L"AutoColorization"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"ColorPrevalence"},
    {L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"AccentPalette"}
}};

RegistryValue dword(std::uint32_t value) {
    RegistryValue output;
    output.exists = true;
    output.type = REG_DWORD;
    output.data.resize(sizeof(value));
    std::memcpy(output.data.data(), &value, sizeof(value));
    return output;
}

RegistryValue accent_palette(std::uint8_t seed) {
    RegistryValue output;
    output.exists = true;
    output.type = REG_BINARY;
    output.data.resize(32);
    for (std::size_t offset = 0; offset < output.data.size(); offset += 4) {
        output.data[offset] = static_cast<std::uint8_t>(seed + offset);
        output.data[offset + 1] = static_cast<std::uint8_t>(seed + offset + 1);
        output.data[offset + 2] = static_cast<std::uint8_t>(seed + offset + 2);
        output.data[offset + 3] = 0xff;
    }
    return output;
}

bool same_value(const RegistryValue& left, const RegistryValue& right) {
    return left.exists == right.exists
        && left.type == right.type
        && left.data == right.data;
}

bool expect(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << "FAILED: " << message << '\n';
    return false;
}

RecoveryJournalData sample_journal() {
    RecoveryJournalData data;
    data.accent_active = true;
    data.accent_entries.reserve(kTargets.size());
    for (std::size_t i = 0; i < kTargets.size(); ++i) {
        RecoveryJournalEntry entry;
        entry.key_path = kTargets[i].key;
        entry.value_name = kTargets[i].name;
        if (i == kTargets.size() - 2) {
            // Missing DWORD registry values survive a crash/restore exactly.
            entry.original = {};
        } else if (i == kTargets.size() - 1) {
            entry.original = accent_palette(0x10);
        } else {
            entry.original = dword(0x10000000u + static_cast<std::uint32_t>(i));
        }
        entry.expected = i == kTargets.size() - 1
            ? accent_palette(0x80)
            : dword(0xAABBCC00u + static_cast<std::uint32_t>(i));
        data.accent_entries.push_back(std::move(entry));
    }
    return data;
}

bool equal_journal(
    const RecoveryJournalData& left,
    const RecoveryJournalData& right) {
    if (left.accent_active != right.accent_active
        || left.accent_entries.size() != right.accent_entries.size()) return false;
    for (std::size_t i = 0; i < left.accent_entries.size(); ++i) {
        const auto& a = left.accent_entries[i];
        const auto& b = right.accent_entries[i];
        if (a.key_path != b.key_path || a.value_name != b.value_name
            || !same_value(a.original, b.original)
            || !same_value(a.expected, b.expected)) return false;
    }
    return true;
}

} // namespace

bool run_recovery_journal_tests() {
    bool passed = true;
    const auto profile_root = std::filesystem::temp_directory_path()
        / (L"CrayonShellRecoveryJournalTests-" + std::to_wstring(::GetCurrentProcessId()));
    const auto journal_path = default_recovery_journal_path(profile_root);
    std::error_code filesystem_error;
    std::filesystem::remove_all(profile_root, filesystem_error);
    filesystem_error.clear();
    std::filesystem::create_directories(profile_root, filesystem_error);
    if (filesystem_error) {
        std::cerr << "Could not create temporary journal test directory.\n";
        return false;
    }

    WindowsRecoveryJournalStore writer(journal_path);
    const auto expected = sample_journal();
    DWORD error = ERROR_SUCCESS;

    auto previous_expected = expected;
    previous_expected.accent_entries.pop_back();
    passed &= expect(writer.save(previous_expected, error),
        "journal writer should continue accepting the previous seven-entry format");

    // A new store instance simulates a new helper process after a crash.
    WindowsRecoveryJournalStore restarted(journal_path);
    RecoveryJournalData recovered_previous;
    passed &= expect(restarted.load(recovered_previous, error),
        "a fresh helper instance should load a previous seven-entry journal");
    passed &= expect(equal_journal(previous_expected, recovered_previous),
        "previous journal round-trip should preserve all seven old registry entries");

    auto legacy_expected = previous_expected;
    legacy_expected.accent_entries.pop_back();
    passed &= expect(writer.save(legacy_expected, error),
        "journal writer should continue accepting the oldest six-entry format");
    RecoveryJournalData recovered_legacy;
    passed &= expect(restarted.load(recovered_legacy, error),
        "a fresh helper instance should load the oldest six-entry journal");
    passed &= expect(equal_journal(legacy_expected, recovered_legacy),
        "oldest journal round-trip should preserve its six registry entries");

    passed &= expect(writer.save(expected, error),
        "journal save should write the new eight-entry protected journal");
    RecoveryJournalData recovered;
    passed &= expect(restarted.load(recovered, error),
        "a fresh helper instance should load the new journal");
    passed &= expect(equal_journal(expected, recovered),
        "journal round-trip should preserve original and expected registry bytes");

    // Corrupt the checksum and make sure recovery fails closed.
    HANDLE file = ::CreateFileW(
        journal_path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        passed &= expect(false, "journal should be readable for the corruption test");
    } else {
        LARGE_INTEGER offset{};
        offset.QuadPart = 20; // checksum field in the fixed disk header
        std::uint8_t checksum_byte = 0;
        DWORD transferred = 0;
        const bool read_ok = ::SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)
            && ::ReadFile(file, &checksum_byte, 1, &transferred, nullptr)
            && transferred == 1;
        checksum_byte ^= 0x01u;
        transferred = 0;
        const bool write_ok = read_ok
            && ::SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)
            && ::WriteFile(file, &checksum_byte, 1, &transferred, nullptr)
            && transferred == 1
            && ::FlushFileBuffers(file);
        ::CloseHandle(file);
        passed &= expect(write_ok, "journal checksum byte should be mutated");
        RecoveryJournalData invalid;
        passed &= expect(!restarted.load(invalid, error) && error == ERROR_CRC,
            "a corrupt journal must be rejected rather than partially trusted");
    }

    passed &= expect(writer.clear(error), "journal clear should remove a completed session");
    RecoveryJournalData empty;
    passed &= expect(writer.load(empty, error) && !empty.accent_active
            && empty.accent_entries.empty(),
        "a cleared journal should load as an empty recovery state");

    // A journal with an arbitrary registry target must not be serializable.
    auto invalid = sample_journal();
    invalid.accent_entries.front().key_path = L"Software\\Microsoft\\Windows\\Run";
    passed &= expect(!writer.save(invalid, error),
        "journal writer must reject registry paths outside the strict Accent allowlist");

    std::filesystem::remove_all(profile_root, filesystem_error);
    if (!passed) std::cerr << "Recovery journal tests failed.\n";
    return passed;
}
