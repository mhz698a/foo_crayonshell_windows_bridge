#pragma once

#include <cstdint>
#include <limits>

namespace craybridge::windows::ipc {

inline constexpr std::uint32_t kMagic = 0x42575343; // "CSWB" in little endian.
inline constexpr std::uint16_t kProtocolMajor = 1;
inline constexpr std::uint16_t kProtocolMinor = 3;
inline constexpr std::uint32_t kMaximumPayloadBytes = 64u * 1024u;
inline constexpr std::uint32_t kVariablePayloadSize =
    (std::numeric_limits<std::uint32_t>::max)();
inline constexpr std::uint32_t kMaximumWallpaperPathChars = 32760;

enum class MessageType : std::uint16_t {
    Hello = 1,
    Ping = 2,
    Pong = 3,
    Shutdown = 4,
    Acknowledgement = 5,
    QueryAccentCapabilities = 6,
    AccentCapabilities = 7,
    ApplyAccent = 8,
    RestoreAccent = 9,
    AccentResult = 10,
    QueryTaskbarCapabilities = 11,
    TaskbarCapabilities = 12,
    SetTaskbarTint = 13,
    RestoreTaskbarTint = 14,
    QueryTaskbarStatus = 15,
    TaskbarStatus = 16,
    QueryWallpaperCapabilities = 17,
    WallpaperCapabilities = 18,
    QueryWallpaperStatus = 19,
    WallpaperStatus = 20,
    ApplyWallpaperImage = 21,
    ApplyWallpaperSolidColor = 22,
    RestoreWallpaper = 23,
    QueryWindowsAppearanceCapabilities = 24,
    WindowsAppearanceCapabilities = 25,
    QueryWindowsAppearanceStatus = 26,
    WindowsAppearanceStatus = 27,
    ApplyWindowsAppearance = 28,
    RestoreWindowsAppearance = 29,
    WindowsAppearanceResult = 30
};

enum class AccentResultCode : std::uint32_t {
    Success = 0,
    Unsupported = 1,
    RegistryReadFailed = 2,
    RegistryWriteFailed = 3,
    ReadbackMismatch = 4,
    NotificationFailed = 5,
    RestoreFailed = 6,
    EffectiveStateUnavailable = 7,
    EffectiveStateMismatch = 8
};

enum class TaskbarTintState : std::uint32_t {
    Disabled = 0,
    Unsupported = 1,
    ExplorerUnavailable = 2,
    ExternalConflict = 3,
    Injecting = 4,
    WaitingForTaskbar = 5,
    Applied = 6,
    Restoring = 7,
    Error = 8
};

enum class WindowsAppearanceMode : std::uint32_t {
    DarkAccentVisible = 1,
    LightTaskbarNeutral = 2
};

enum class WindowsAppearanceResultCode : std::uint32_t {
    Success = 0,
    Unsupported = 1,
    RegistryReadFailed = 2,
    RegistryWriteFailed = 3,
    ReadbackMismatch = 4,
    NotificationFailed = 5,
    RestoreFailed = 6,
    RecoveryUnavailable = 7,
    OwnershipConflict = 8
};

enum class WallpaperState : std::uint32_t {
    Unknown = 0,
    ImageApplied = 1,
    SolidColorApplied = 2,
    Restored = 3,
    Unsupported = 4,
    ExternalChangesPreserved = 5,
    Error = 6
};

inline constexpr std::uint32_t kAccentProviderNone = 0;
inline constexpr std::uint32_t kAccentProviderWindows11RegistryV1 = 1;

inline constexpr std::uint32_t kAccentCapabilityWindows11 = 1u << 0;
inline constexpr std::uint32_t kAccentCapabilityWorkstation = 1u << 1;
inline constexpr std::uint32_t kAccentCapabilityRegistryAccess = 1u << 2;
inline constexpr std::uint32_t kAccentCapabilityPaletteAvailable = 1u << 3;
inline constexpr std::uint32_t kAccentCapabilitySupported = 1u << 4;
inline constexpr std::uint32_t kAccentCapabilityNativeX64 = 1u << 5;
inline constexpr std::uint32_t kAccentCapabilityDwmQueryAvailable = 1u << 6;
inline constexpr std::uint32_t kAccentCapabilityRecoveryReady = 1u << 7;

inline constexpr std::uint32_t kTaskbarTintProviderNone = 0;
inline constexpr std::uint32_t kTaskbarTintProviderTranslucentTbXaml = 1;
inline constexpr std::uint32_t kTaskbarCapabilityWindows11 = 1u << 0;
inline constexpr std::uint32_t kTaskbarCapabilityNativeX64 = 1u << 1;
inline constexpr std::uint32_t kTaskbarCapabilityExplorerFound = 1u << 2;
inline constexpr std::uint32_t kTaskbarCapabilityTapPayloadAvailable = 1u << 3;
inline constexpr std::uint32_t kTaskbarCapabilityExternalConflict = 1u << 4;
inline constexpr std::uint32_t kTaskbarCapabilitySupported = 1u << 5;
inline constexpr std::uint32_t kTaskbarCapabilityWorkstation = 1u << 6;

inline constexpr std::uint32_t kWindowsAppearanceProviderNone = 0;
inline constexpr std::uint32_t kWindowsAppearanceProviderWindows11RegistryV1 = 1;

inline constexpr std::uint32_t kWindowsAppearanceCapabilitySupported = 1u << 0;
inline constexpr std::uint32_t kWindowsAppearanceCapabilityNativeX64 = 1u << 1;
inline constexpr std::uint32_t kWindowsAppearanceCapabilityRegistryAccess = 1u << 2;
inline constexpr std::uint32_t kWindowsAppearanceCapabilityThemeValuesAvailable = 1u << 3;
inline constexpr std::uint32_t kWindowsAppearanceCapabilityAccentValuesAvailable = 1u << 4;
inline constexpr std::uint32_t kWindowsAppearanceCapabilityRecoveryReady = 1u << 5;

inline constexpr std::uint32_t kWindowsAppearanceStatusAppsLightKnown = 1u << 0;
inline constexpr std::uint32_t kWindowsAppearanceStatusSystemLightKnown = 1u << 1;
inline constexpr std::uint32_t kWindowsAppearanceStatusTaskbarAccentKnown = 1u << 2;
inline constexpr std::uint32_t kWindowsAppearanceStatusAccentColorKnown = 1u << 3;

inline constexpr std::uint32_t kWindowsAppearanceResultReadbackVerified = 1u << 0;
inline constexpr std::uint32_t kWindowsAppearanceResultNotificationSent = 1u << 1;
inline constexpr std::uint32_t kWindowsAppearanceResultSnapshotActive = 1u << 2;
inline constexpr std::uint32_t kWindowsAppearanceResultTaskbarAccentSuppressed = 1u << 3;
inline constexpr std::uint32_t kWindowsAppearanceResultOwnershipConflict = 1u << 4;

inline constexpr std::uint32_t kWallpaperCapabilitySupported = 1u << 0;
inline constexpr std::uint32_t kWallpaperCapabilityRecoveryReady = 1u << 1;
inline constexpr std::uint32_t kWallpaperCapabilityPerMonitor = 1u << 2;
inline constexpr std::uint32_t kWallpaperStatusExternalChangesPreserved = 1u << 0;
inline constexpr std::uint32_t kWallpaperStatusSlideshowCaptured = 1u << 1;

inline constexpr std::uint32_t kAccentResultSnapshotActive = 1u << 0;
inline constexpr std::uint32_t kAccentResultReadbackVerified = 1u << 1;
inline constexpr std::uint32_t kAccentResultNotificationSent = 1u << 2;
inline constexpr std::uint32_t kAccentResultPaletteUpdated = 1u << 3;
inline constexpr std::uint32_t kAccentResultEffectiveStateVerified = 1u << 4;
inline constexpr std::uint32_t kAccentResultOwnershipConflict = 1u << 5;
inline constexpr std::uint32_t kAccentResultDeferredByFocus = 1u << 6;
// DWM glass-composition RGB differs from the requested shell Accent RGB.
// This is diagnostic telemetry and does not make the registry-backed apply fail.
inline constexpr std::uint32_t kAccentResultDwmColorizationMismatch = 1u << 7;

#pragma pack(push, 1)
struct FrameHeader {
    std::uint32_t magic = kMagic;
    std::uint16_t protocol_major = kProtocolMajor;
    std::uint16_t protocol_minor = kProtocolMinor;
    MessageType type = MessageType::Hello;
    std::uint16_t flags = 0;
    std::uint32_t payload_size = 0;
};

struct AccentCapabilitiesPayload {
    std::uint32_t windows_major = 0;
    std::uint32_t windows_minor = 0;
    std::uint32_t windows_build = 0;
    std::uint32_t provider = kAccentProviderNone;
    std::uint32_t flags = 0;
};

struct AccentApplyPayload {
    std::uint32_t rgb = 0;
};

struct AccentResultPayload {
    AccentResultCode result = AccentResultCode::Unsupported;
    std::uint32_t win32_error = 0;
    std::uint32_t windows_build = 0;
    std::uint32_t applied_rgb = 0;
    std::uint32_t effective_rgb = 0;
    std::uint32_t flags = 0;
};

struct TaskbarCapabilitiesPayload {
    std::uint32_t windows_build = 0;
    std::uint32_t provider = kTaskbarTintProviderNone;
    std::uint32_t flags = 0;
    std::uint32_t state = static_cast<std::uint32_t>(TaskbarTintState::Unsupported);
    std::uint32_t explorer_pid = 0;
};

struct TaskbarApplyPayload {
    std::uint32_t rgb = 0;
    std::uint32_t alpha = 255;
};

struct TaskbarStatusPayload {
    TaskbarTintState state = TaskbarTintState::Disabled;
    std::uint32_t win32_error = 0;
    std::uint32_t explorer_pid = 0;
    std::uint32_t applied_rgb = 0;
    std::uint32_t alpha = 255;
    std::uint32_t taskbar_count = 0;
    std::uint32_t job_id = 0;
};

struct WindowsAppearanceCapabilitiesPayload {
    std::uint32_t windows_major = 0;
    std::uint32_t windows_minor = 0;
    std::uint32_t windows_build = 0;
    std::uint32_t provider = kWindowsAppearanceProviderNone;
    std::uint32_t flags = 0;
};

struct WindowsAppearanceStatusPayload {
    std::uint32_t flags = 0;
    std::uint32_t apps_use_light_theme = 0;
    std::uint32_t system_uses_light_theme = 0;
    std::uint32_t taskbar_accent_visible = 0;
    std::uint32_t accent_rgb = 0;
};

struct WindowsAppearanceApplyPayload {
    WindowsAppearanceMode mode = WindowsAppearanceMode::DarkAccentVisible;
    std::uint32_t accent_rgb = 0;
};

struct WindowsAppearanceResultPayload {
    WindowsAppearanceResultCode result = WindowsAppearanceResultCode::Unsupported;
    std::uint32_t win32_error = 0;
    WindowsAppearanceMode requested_mode = WindowsAppearanceMode::DarkAccentVisible;
    std::uint32_t requested_rgb = 0;
    std::uint32_t apps_use_light_theme = 0;
    std::uint32_t system_uses_light_theme = 0;
    std::uint32_t taskbar_accent_visible = 0;
    std::uint32_t flags = 0;
};

struct WallpaperCapabilitiesPayload {
    std::uint32_t windows_build = 0;
    std::uint32_t monitor_count = 0;
    std::uint32_t flags = 0;
    std::uint32_t hresult = 0;
};

struct WallpaperStatusPayload {
    WallpaperState state = WallpaperState::Unknown;
    std::uint32_t hresult = 0;
    std::uint32_t win32_error = 0;
    std::uint32_t monitor_count = 0;
    std::uint32_t color_rgb = 0;
    std::uint32_t flags = 0;
};

struct WallpaperSolidColorPayload {
    std::uint32_t rgb = 0;
};

struct WallpaperImageApplyPrefix {
    std::uint32_t path_chars = 0;
};
#pragma pack(pop)

static_assert(sizeof(FrameHeader) == 16);
static_assert(sizeof(AccentCapabilitiesPayload) == 20);
static_assert(sizeof(AccentApplyPayload) == 4);
static_assert(sizeof(AccentResultPayload) == 24);
static_assert(sizeof(TaskbarCapabilitiesPayload) == 20);
static_assert(sizeof(TaskbarApplyPayload) == 8);
static_assert(sizeof(TaskbarStatusPayload) == 28);
static_assert(sizeof(WindowsAppearanceCapabilitiesPayload) == 20);
static_assert(sizeof(WindowsAppearanceStatusPayload) == 20);
static_assert(sizeof(WindowsAppearanceApplyPayload) == 8);
static_assert(sizeof(WindowsAppearanceResultPayload) == 32);
static_assert(sizeof(WallpaperCapabilitiesPayload) == 16);
static_assert(sizeof(WallpaperStatusPayload) == 24);
static_assert(sizeof(WallpaperSolidColorPayload) == 4);
static_assert(sizeof(WallpaperImageApplyPrefix) == 4);
static_assert(sizeof(wchar_t) == 2);

inline constexpr std::uint32_t expected_payload_size(MessageType type) noexcept {
    switch (type) {
    case MessageType::Hello:
    case MessageType::Ping:
    case MessageType::Pong:
    case MessageType::Shutdown:
    case MessageType::Acknowledgement:
    case MessageType::QueryAccentCapabilities:
    case MessageType::RestoreAccent:
    case MessageType::QueryTaskbarCapabilities:
    case MessageType::RestoreTaskbarTint:
    case MessageType::QueryTaskbarStatus:
    case MessageType::QueryWallpaperCapabilities:
    case MessageType::QueryWallpaperStatus:
    case MessageType::RestoreWallpaper:
    case MessageType::QueryWindowsAppearanceCapabilities:
    case MessageType::QueryWindowsAppearanceStatus:
    case MessageType::RestoreWindowsAppearance:
        return 0;
    case MessageType::AccentCapabilities:
        return sizeof(AccentCapabilitiesPayload);
    case MessageType::ApplyAccent:
        return sizeof(AccentApplyPayload);
    case MessageType::AccentResult:
        return sizeof(AccentResultPayload);
    case MessageType::TaskbarCapabilities:
        return sizeof(TaskbarCapabilitiesPayload);
    case MessageType::SetTaskbarTint:
        return sizeof(TaskbarApplyPayload);
    case MessageType::TaskbarStatus:
        return sizeof(TaskbarStatusPayload);
    case MessageType::WindowsAppearanceCapabilities:
        return sizeof(WindowsAppearanceCapabilitiesPayload);
    case MessageType::WindowsAppearanceStatus:
        return sizeof(WindowsAppearanceStatusPayload);
    case MessageType::ApplyWindowsAppearance:
        return sizeof(WindowsAppearanceApplyPayload);
    case MessageType::WindowsAppearanceResult:
        return sizeof(WindowsAppearanceResultPayload);
    case MessageType::WallpaperCapabilities:
        return sizeof(WallpaperCapabilitiesPayload);
    case MessageType::WallpaperStatus:
        return sizeof(WallpaperStatusPayload);
    case MessageType::ApplyWallpaperSolidColor:
        return sizeof(WallpaperSolidColorPayload);
    case MessageType::ApplyWallpaperImage:
        return kVariablePayloadSize;
    default:
        return (std::numeric_limits<std::uint32_t>::max)();
    }
}

inline constexpr bool is_valid_payload_size(
    MessageType type, std::uint32_t payload_size) noexcept {
    if (type == MessageType::ApplyWallpaperImage) {
        if (payload_size < sizeof(WallpaperImageApplyPrefix) + 2u
            || payload_size > kMaximumPayloadBytes) return false;
        const std::uint32_t path_bytes = payload_size - sizeof(WallpaperImageApplyPrefix);
        return (path_bytes % sizeof(wchar_t)) == 0
            && (path_bytes / sizeof(wchar_t)) >= 2u
            && (path_bytes / sizeof(wchar_t)) <= kMaximumWallpaperPathChars + 1u;
    }
    return expected_payload_size(type) == payload_size
        && payload_size <= kMaximumPayloadBytes;
}

inline constexpr FrameHeader make_frame(
    MessageType type, std::uint32_t payload_size = 0) noexcept {
    FrameHeader frame{};
    frame.type = type;
    frame.payload_size = payload_size;
    return frame;
}

inline constexpr bool is_valid_frame(const FrameHeader& frame) noexcept {
    return frame.magic == kMagic
        && frame.protocol_major == kProtocolMajor
        && frame.protocol_minor <= kProtocolMinor
        && frame.flags == 0
        && is_valid_payload_size(frame.type, frame.payload_size);
}

} // namespace craybridge::windows::ipc
