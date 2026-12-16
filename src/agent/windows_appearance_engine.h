#pragma once

#include "windows_accent_engine.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace craybridge::windows {

struct AppearanceRecoveryEntry {
    std::wstring value_name;
    RegistryValue original;
    RegistryValue expected;
    RegistryValue previous;
    bool restored = false;
};

struct AppearanceRecoveryJournalData {
    bool active = false;
    bool notification_pending = false;
    std::vector<AppearanceRecoveryEntry> entries;
};

class IAppearanceJournalStore {
public:
    virtual ~IAppearanceJournalStore() = default;
    virtual bool load(AppearanceRecoveryJournalData& output, DWORD& error_code) noexcept = 0;
    virtual bool save(const AppearanceRecoveryJournalData& input, DWORD& error_code) noexcept = 0;
    virtual bool clear(DWORD& error_code) noexcept = 0;
};

class WindowsAppearanceJournalStore final : public IAppearanceJournalStore {
public:
    explicit WindowsAppearanceJournalStore(std::filesystem::path file_path) noexcept;

    bool load(AppearanceRecoveryJournalData& output, DWORD& error_code) noexcept override;
    bool save(const AppearanceRecoveryJournalData& input, DWORD& error_code) noexcept override;
    bool clear(DWORD& error_code) noexcept override;

private:
    [[nodiscard]] bool ensure_secure_directory(DWORD& error_code) noexcept;
    std::filesystem::path file_path_;
};

[[nodiscard]] std::filesystem::path default_appearance_recovery_journal_path(
    const std::filesystem::path& accent_journal_path);

[[nodiscard]] bool encode_appearance_journal(
    const AppearanceRecoveryJournalData& data,
    std::vector<std::uint8_t>& output) noexcept;

[[nodiscard]] bool decode_appearance_journal(
    const std::vector<std::uint8_t>& input,
    AppearanceRecoveryJournalData& output) noexcept;

class IWindowsAppearanceNotifier {
public:
    virtual ~IWindowsAppearanceNotifier() = default;
    virtual bool notify(DWORD& error_code) noexcept = 0;
};

class WindowsAppearanceNotifier final : public IWindowsAppearanceNotifier {
public:
    bool notify(DWORD& error_code) noexcept override;
};

class WindowsAppearanceEngine final {
public:
    WindowsAppearanceEngine(
        IRegistryStore& registry,
        IWindowsAppearanceNotifier& notifier,
        IAppearanceJournalStore& journal,
        WindowsVersionInfo version) noexcept;

    [[nodiscard]] bool recover_pending(DWORD& error_code) noexcept;
    [[nodiscard]] ipc::AppearanceCapabilitiesPayload capabilities() noexcept;
    [[nodiscard]] ipc::AppearanceStatusPayload status() noexcept;
    [[nodiscard]] ipc::AppearanceResultPayload apply(ipc::AppearanceMode mode) noexcept;
    [[nodiscard]] ipc::AppearanceResultPayload restore() noexcept;

private:
    [[nodiscard]] bool validate_journal(
        const AppearanceRecoveryJournalData& data) const noexcept;
    [[nodiscard]] bool restore_journal(
        DWORD& error_code, bool& ownership_conflict, bool& changed) noexcept;
    [[nodiscard]] bool read_current(
        AppearanceRecoveryJournalData& data,
        std::array<RegistryValue, 2>& values,
        DWORD& error_code) noexcept;
    [[nodiscard]] ipc::AppearanceResultPayload make_result(
        ipc::AppearanceResultCode result,
        DWORD error_code = ERROR_SUCCESS,
        ipc::AppearanceMode mode = ipc::AppearanceMode::Unknown,
        std::uint32_t flags = 0) const noexcept;

    IRegistryStore& registry_;
    IWindowsAppearanceNotifier& notifier_;
    IAppearanceJournalStore& journal_;
    WindowsVersionInfo version_;
    bool recovery_ready_ = false;
    bool ownership_conflict_ = false;
};

} // namespace craybridge::windows
