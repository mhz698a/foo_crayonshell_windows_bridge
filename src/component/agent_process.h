#pragma once

#include <Windows.h>

#include "../shared/agent_ipc_protocol.h"
#include "../shared/color_value.h"

#include <filesystem>
#include <mutex>
#include <string>

namespace craybridge::windows {

class AgentProcess final {
public:
    AgentProcess() = default;
    ~AgentProcess();

    AgentProcess(const AgentProcess&) = delete;
    AgentProcess& operator=(const AgentProcess&) = delete;

    [[nodiscard]] bool start(
        const std::filesystem::path& executable,
        const std::filesystem::path& recovery_journal,
        unsigned long& error_code) noexcept;

    [[nodiscard]] bool ping(unsigned long& error_code) noexcept;
    [[nodiscard]] bool set_foreground_active(
        bool active, unsigned long& error_code) noexcept;
    [[nodiscard]] bool query_accent_capabilities(
        ipc::AccentCapabilitiesPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool apply_accent(
        RgbColor color,
        ipc::AccentResultPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool restore_accent(
        ipc::AccentResultPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool query_taskbar_capabilities(
        ipc::TaskbarCapabilitiesPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool apply_taskbar_tint(
        std::uint32_t rgb, std::uint32_t alpha,
        ipc::TaskbarStatusPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool restore_taskbar_tint(
        ipc::TaskbarStatusPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool query_taskbar_status(
        ipc::TaskbarStatusPayload& output,
        unsigned long& error_code) noexcept;

    void stop() noexcept;

    [[nodiscard]] bool connected() const noexcept;
    [[nodiscard]] DWORD process_id() const noexcept;

private:
    [[nodiscard]] bool exchange_locked(
        ipc::MessageType request_type,
        const void* request_payload,
        std::uint32_t request_size,
        ipc::MessageType expected_response_type,
        void* response_payload,
        std::uint32_t response_size,
        unsigned long& error_code) noexcept;

    void stop_locked() noexcept;

    mutable std::mutex mutex_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE process_ = nullptr;
    DWORD process_id_ = 0;

    bool foreground_active_ = false;
    bool has_desired_accent_ = false;
    RgbColor desired_accent_{};
    bool has_desired_taskbar_ = false;
    std::uint32_t desired_taskbar_rgb_ = 0;
    std::uint32_t desired_taskbar_alpha_ = 255;
};

} // namespace craybridge::windows
