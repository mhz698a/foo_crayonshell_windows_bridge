#pragma once

#include <Windows.h>

#include "../shared/agent_ipc_protocol.h"
#include "../shared/color_value.h"

#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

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
    [[nodiscard]] bool query_accent_diagnostics(
        ipc::AccentDiagnosticsPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool query_appearance_capabilities(
        ipc::AppearanceCapabilitiesPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool query_appearance_status(
        ipc::AppearanceStatusPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool apply_appearance(
        ipc::AppearanceMode mode,
        ipc::AppearanceResultPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool restore_appearance(
        ipc::AppearanceResultPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool apply_accent(
        RgbColor color,
        ipc::AccentResultPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool restore_accent(
        ipc::AccentResultPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool disable_accent_start_taskbar(
        RgbColor color,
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
    [[nodiscard]] bool query_wallpaper_capabilities(
        ipc::WallpaperCapabilitiesPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool query_wallpaper_status(
        ipc::WallpaperStatusPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool apply_wallpaper_image(
        std::wstring_view path,
        ipc::WallpaperStatusPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool apply_wallpaper_solid_color(
        std::uint32_t rgb,
        ipc::WallpaperStatusPayload& output,
        unsigned long& error_code) noexcept;
    [[nodiscard]] bool restore_wallpaper(
        ipc::WallpaperStatusPayload& output,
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

    void stop_locked(bool graceful = true) noexcept;

    mutable std::mutex mutex_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE process_ = nullptr;
    DWORD process_id_ = 0;

    bool has_desired_appearance_ = false;
    ipc::AppearanceMode desired_appearance_mode_ = ipc::AppearanceMode::Unknown;
    bool has_desired_accent_ = false;
    RgbColor desired_accent_{};
    bool desired_accent_start_taskbar_visible_ = true;
    bool has_desired_taskbar_ = false;
    std::uint32_t desired_taskbar_rgb_ = 0;
    std::uint32_t desired_taskbar_alpha_ = 255;
    bool has_desired_wallpaper_ = false;
    std::uint32_t desired_wallpaper_kind_ = 0;
    std::uint32_t desired_wallpaper_rgb_ = 0;
    std::wstring desired_wallpaper_path_;
};

} // namespace craybridge::windows
