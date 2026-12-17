#pragma once

#include "../shared/agent_ipc_protocol.h"
#include "../shared/color_value.h"

#include <Windows.h>

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace craybridge::windows {

struct RegistryValue {
    bool exists = false;
    DWORD type = REG_NONE;
    std::vector<std::uint8_t> data;
};

class IRegistryStore {
public:
    virtual ~IRegistryStore() = default;
    virtual bool can_access(std::wstring_view key_path) noexcept = 0;
    virtual bool read(
        std::wstring_view key_path,
        std::wstring_view value_name,
        RegistryValue& output,
        DWORD& error_code) noexcept = 0;
    virtual bool write(
        std::wstring_view key_path,
        std::wstring_view value_name,
        DWORD type,
        const std::uint8_t* data,
        std::size_t size,
        DWORD& error_code) noexcept = 0;
    virtual bool erase(
        std::wstring_view key_path,
        std::wstring_view value_name,
        DWORD& error_code) noexcept = 0;
};

struct RecoveryJournalEntry {
    std::wstring key_path;
    std::wstring value_name;
    RegistryValue original;
    RegistryValue expected;
};

struct RecoveryJournalData {
    bool accent_active = false;
    std::vector<RecoveryJournalEntry> accent_entries;
};

class IRecoveryJournalStore {
public:
    virtual ~IRecoveryJournalStore() = default;
    virtual bool load(RecoveryJournalData& output, DWORD& error_code) noexcept = 0;
    virtual bool save(const RecoveryJournalData& input, DWORD& error_code) noexcept = 0;
    virtual bool clear(DWORD& error_code) noexcept = 0;
};

class WindowsRecoveryJournalStore final : public IRecoveryJournalStore {
public:
    explicit WindowsRecoveryJournalStore(std::filesystem::path file_path) noexcept;

    bool load(RecoveryJournalData& output, DWORD& error_code) noexcept override;
    bool save(const RecoveryJournalData& input, DWORD& error_code) noexcept override;
    bool clear(DWORD& error_code) noexcept override;

private:
    [[nodiscard]] bool ensure_secure_directory(DWORD& error_code) noexcept;
    std::filesystem::path file_path_;
};

[[nodiscard]] std::filesystem::path default_recovery_journal_path(
    const std::filesystem::path& profile_root);

class IWindowsSettingsNotifier {
public:
    virtual ~IWindowsSettingsNotifier() = default;
    virtual bool notify(
        std::optional<std::uint32_t> requested_rgb,
        DWORD& error_code,
        std::uint32_t* notification_generation) noexcept = 0;
    virtual bool read_effective_color(std::uint32_t& rgb, DWORD& error_code) noexcept = 0;
};

struct WindowsVersionInfo {
    DWORD major = 0;
    DWORD minor = 0;
    DWORD build = 0;
    BYTE product_type = 0;
    WORD native_architecture = PROCESSOR_ARCHITECTURE_AMD64;
};

class WindowsRegistryStore final : public IRegistryStore {
public:
    bool can_access(std::wstring_view key_path) noexcept override;
    bool read(
        std::wstring_view key_path,
        std::wstring_view value_name,
        RegistryValue& output,
        DWORD& error_code) noexcept override;
    bool write(
        std::wstring_view key_path,
        std::wstring_view value_name,
        DWORD type,
        const std::uint8_t* data,
        std::size_t size,
        DWORD& error_code) noexcept override;
    bool erase(
        std::wstring_view key_path,
        std::wstring_view value_name,
        DWORD& error_code) noexcept override;
};

class WindowsSettingsNotifier final : public IWindowsSettingsNotifier {
public:
    WindowsSettingsNotifier() noexcept;
    ~WindowsSettingsNotifier() override;

    WindowsSettingsNotifier(const WindowsSettingsNotifier&) = delete;
    WindowsSettingsNotifier& operator=(const WindowsSettingsNotifier&) = delete;

    bool notify(
        std::optional<std::uint32_t> requested_rgb,
        DWORD& error_code,
        std::uint32_t* notification_generation) noexcept override;
    [[nodiscard]] ipc::AccentDiagnosticsPayload get_diagnostics() const noexcept;
    bool read_effective_color(std::uint32_t& rgb, DWORD& error_code) noexcept override;

private:
    void notification_worker_loop() noexcept;

    mutable std::mutex notification_mutex_;
    std::condition_variable notification_condition_;
    std::thread notification_worker_;
    std::uint32_t notification_generation_ = 0;
    std::uint32_t completed_generation_ = 0;
    std::uint32_t latest_rgb_ = 0;
    std::uint32_t completed_rgb_ = 0;
    std::uint32_t settings_notification_result_ = 0;
    std::uint32_t theme_notification_result_ = 0;
    std::uint32_t start_menu_host_refresh_attempted_ = 0;
    std::uint32_t start_menu_host_refresh_found_ = 0;
    std::uint32_t immersive_color_policy_refresh_result_ = 0;
    DWORD immersive_color_policy_refresh_error_ = ERROR_SUCCESS;
    std::uint32_t taskbar_window_found_ = 0;
    std::uint32_t taskbar_window_process_id_ = 0;
    std::uint32_t taskbar_settings_notification_result_ = 0;
    DWORD last_notification_error_ = ERROR_SUCCESS;
    bool latest_rgb_valid_ = false;
    bool completed_rgb_valid_ = false;
    std::optional<std::uint32_t> pending_rgb_;
    DWORD worker_start_error_ = ERROR_SUCCESS;
    bool notification_pending_ = false;
    bool stopping_ = false;
};

[[nodiscard]] WindowsVersionInfo detect_windows_version() noexcept;

class WindowsAccentEngine final {
public:
    WindowsAccentEngine(
        IRegistryStore& registry,
        IWindowsSettingsNotifier& notifier,
        IRecoveryJournalStore& journal,
        WindowsVersionInfo version) noexcept;

    // Must run before the helper accepts commands. A failed recovery leaves
    // Accent Color disabled until the journal can be recovered safely.
    [[nodiscard]] bool recover_pending(DWORD& error_code) noexcept;
    [[nodiscard]] ipc::AccentCapabilitiesPayload capabilities() noexcept;
    [[nodiscard]] ipc::AccentResultPayload apply(RgbColor color) noexcept;
    // Applies a selected Accent while keeping it hidden on Start/taskbar.
    [[nodiscard]] ipc::AccentResultPayload disable_start_taskbar_accent(RgbColor color) noexcept;
    [[nodiscard]] ipc::AccentResultPayload restore() noexcept;

private:
    [[nodiscard]] bool restore_journal(
        DWORD& error_code,
        bool& ownership_conflict,
        bool& changed,
        ipc::AccentResultPayload* diagnostics = nullptr) noexcept;
    [[nodiscard]] bool validate_journal(
        const RecoveryJournalData& data) const noexcept;
    [[nodiscard]] ipc::AccentResultPayload apply(
        RgbColor color, bool show_start_taskbar) noexcept;

    IRegistryStore& registry_;
    IWindowsSettingsNotifier& notifier_;
    IRecoveryJournalStore& journal_;
    WindowsVersionInfo version_;
    bool recovery_ready_ = false;
    std::uint32_t last_notification_generation_ = 0;
};

} // namespace craybridge::windows
