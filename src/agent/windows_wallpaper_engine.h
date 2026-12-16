#pragma once

#include "../shared/agent_ipc_protocol.h"

#include <Windows.h>
#include <Shobjidl.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace craybridge::windows {

struct WallpaperMonitorSnapshot {
    std::wstring monitor_id;
    std::wstring wallpaper_path;
};

struct WallpaperJournalData {
    bool active = false;
    bool applied_confirmed = false;
    bool slideshow_configured = false;
    bool desktop_enabled = false;
    std::uint32_t slideshow_options = 0;
    std::uint32_t slideshow_tick = 0;
    COLORREF background_color = RGB(0, 0, 0);
    DESKTOP_WALLPAPER_POSITION position = DWPOS_FILL;
    std::vector<WallpaperMonitorSnapshot> monitors;
    std::vector<std::wstring> slideshow_items;
    std::uint32_t applied_kind = 0;
    COLORREF applied_color = RGB(0, 0, 0);
    std::wstring applied_path;
    std::vector<std::wstring> owned_paths;
    std::vector<COLORREF> owned_colors;
};

[[nodiscard]] bool encode_wallpaper_journal(
    const WallpaperJournalData& data,
    std::vector<std::uint8_t>& output);

[[nodiscard]] bool decode_wallpaper_journal(
    const std::vector<std::uint8_t>& input,
    WallpaperJournalData& output);

class WindowsWallpaperEngine final {
public:
    explicit WindowsWallpaperEngine(std::filesystem::path journal_path) noexcept;
    ~WindowsWallpaperEngine();

    WindowsWallpaperEngine(const WindowsWallpaperEngine&) = delete;
    WindowsWallpaperEngine& operator=(const WindowsWallpaperEngine&) = delete;

    [[nodiscard]] bool initialize(DWORD& error_code) noexcept;
    [[nodiscard]] bool recover_pending(DWORD& error_code) noexcept;

    [[nodiscard]] ipc::WallpaperCapabilitiesPayload capabilities() noexcept;
    [[nodiscard]] ipc::WallpaperStatusPayload status() noexcept;
    [[nodiscard]] ipc::WallpaperStatusPayload apply_image(std::wstring_view path) noexcept;
    [[nodiscard]] ipc::WallpaperStatusPayload apply_solid_color(std::uint32_t rgb) noexcept;
    [[nodiscard]] ipc::WallpaperStatusPayload restore() noexcept;

private:
    [[nodiscard]] bool capture_original(WallpaperJournalData& data, DWORD& error_code) noexcept;
    [[nodiscard]] bool load_journal(WallpaperJournalData& data, DWORD& error_code) noexcept;
    [[nodiscard]] bool save_journal(const WallpaperJournalData& data, DWORD& error_code) noexcept;
    [[nodiscard]] bool clear_journal(DWORD& error_code) noexcept;
    [[nodiscard]] bool ensure_journal_directory(DWORD& error_code) noexcept;
    [[nodiscard]] bool restore_snapshot(const WallpaperJournalData& data, bool& external_changes,
                                        DWORD& error_code) noexcept;
    [[nodiscard]] bool current_state_is_owned(const WallpaperJournalData& data,
                                               bool& wallpaper_external,
                                               bool& color_external,
                                               DWORD& error_code) noexcept;
    [[nodiscard]] ipc::WallpaperStatusPayload make_status(
        ipc::WallpaperState state, HRESULT result, DWORD error_code = ERROR_SUCCESS) noexcept;

    IDesktopWallpaper* wallpaper_ = nullptr;
    std::filesystem::path journal_path_;
    bool recovery_ready_ = false;
    bool external_changes_preserved_ = false;
    bool initialized_ = false;
    ipc::WallpaperState state_ = ipc::WallpaperState::Unknown;
    DWORD last_error_ = ERROR_SUCCESS;
};

[[nodiscard]] std::filesystem::path default_wallpaper_recovery_journal_path(
    const std::filesystem::path& accent_journal_path);

} // namespace craybridge::windows
