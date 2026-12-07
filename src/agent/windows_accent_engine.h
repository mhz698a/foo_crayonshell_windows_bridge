#pragma once

#include "../shared/agent_ipc_protocol.h"
#include "../shared/color_value.h"

#include <Windows.h>

#include <cstdint>
#include <string>
#include <string_view>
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

class IWindowsSettingsNotifier {
public:
    virtual ~IWindowsSettingsNotifier() = default;
    virtual bool notify(DWORD& error_code) noexcept = 0;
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
    bool notify(DWORD& error_code) noexcept override;
    bool read_effective_color(std::uint32_t& rgb, DWORD& error_code) noexcept override;
};

[[nodiscard]] WindowsVersionInfo detect_windows_version() noexcept;

class WindowsAccentEngine final {
public:
    WindowsAccentEngine(
        IRegistryStore& registry,
        IWindowsSettingsNotifier& notifier,
        WindowsVersionInfo version) noexcept;

    [[nodiscard]] ipc::AccentCapabilitiesPayload capabilities() noexcept;
    [[nodiscard]] ipc::AccentResultPayload apply(RgbColor color) noexcept;
    [[nodiscard]] ipc::AccentResultPayload restore() noexcept;

private:
    struct SnapshotEntry {
        std::wstring key_path;
        std::wstring value_name;
        RegistryValue value;
    };

    [[nodiscard]] bool capture_snapshot(DWORD& error_code) noexcept;
    [[nodiscard]] bool restore_snapshot(DWORD& error_code) noexcept;
    [[nodiscard]] const RegistryValue* original_value(
        std::wstring_view key_path,
        std::wstring_view value_name) const noexcept;

    IRegistryStore& registry_;
    IWindowsSettingsNotifier& notifier_;
    WindowsVersionInfo version_;
    std::vector<SnapshotEntry> snapshot_;
    bool snapshot_active_ = false;
};

} // namespace craybridge::windows
