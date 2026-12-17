#pragma once

#include <cstdint>
#include <limits>

namespace craybridge::windows::ipc {

inline constexpr std::uint32_t kMagic = 0x42575343; // "CSWB" in little endian.
inline constexpr std::uint16_t kProtocolMajor = 1;
inline constexpr std::uint16_t kProtocolMinor = 8;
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
    QueryAppearanceCapabilities = 24,
    AppearanceCapabilities = 25,
    QueryAppearanceStatus = 26,
    AppearanceStatus = 27,
    ApplyAppearance = 28,
    RestoreAppearance = 29,
    AppearanceResult = 30,
    DisableAccentStartTaskbar = 31,
    QueryAccentDiagnostics = 32,
    AccentDiagnostics = 33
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

enum class WallpaperState : std::uint32_t {
    Unknown = 0,
    ImageApplied = 1,
    SolidColorApplied = 2,
    Restored = 3,
    Unsupported = 4,
    ExternalChangesPreserved = 5,
    Error = 6
};

enum class AppearanceMode : std::uint32_t {
    Unknown = 0,
    Dark = 1,
    Light = 2,
    Mixed = 3
};

enum class AppearanceState : std::uint32_t {
    Unknown = 0,
    Restored = 1,
    DarkApplied = 2,
    LightApplied = 3,
    OwnershipConflict = 4,
    RecoveryPending = 5,
    Unsupported = 6,
    Error = 7
};

enum class AppearanceResultCode : std::uint32_t {
    Success = 0,
    Unsupported = 1,
    RegistryReadFailed = 2,
    RegistryWriteFailed = 3,
    ReadbackMismatch = 4,
    NotificationFailed = 5,
    RestoreFailed = 6,
    OwnershipConflict = 7,
    RecoveryPending = 8,
    JournalFailure = 9,
    JournalCorrupt = 10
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

inline constexpr std::uint32_t kWallpaperCapabilitySupported = 1u << 0;
inline constexpr std::uint32_t kWallpaperCapabilityRecoveryReady = 1u << 1;
inline constexpr std::uint32_t kWallpaperCapabilityPerMonitor = 1u << 2;
inline constexpr std::uint32_t kWallpaperStatusExternalChangesPreserved = 1u << 0;
inline constexpr std::uint32_t kWallpaperStatusSlideshowCaptured = 1u << 1;

inline constexpr std::uint32_t kAppearanceProviderNone = 0;
inline constexpr std::uint32_t kAppearanceProviderWindowsRegistryV1 = 1;
inline constexpr std::uint32_t kAppearanceCapabilityWorkstation = 1u << 0;
inline constexpr std::uint32_t kAppearanceCapabilityRegistryAccess = 1u << 1;
inline constexpr std::uint32_t kAppearanceCapabilitySupported = 1u << 2;
inline constexpr std::uint32_t kAppearanceCapabilityRecoveryReady = 1u << 3;
inline constexpr std::uint32_t kAppearanceStatusSnapshotActive = 1u << 0;
inline constexpr std::uint32_t kAppearanceStatusRecoveryReady = 1u << 1;
inline constexpr std::uint32_t kAppearanceStatusOwnershipConflict = 1u << 2;
inline constexpr std::uint32_t kAppearanceResultSnapshotActive = 1u << 0;
inline constexpr std::uint32_t kAppearanceResultReadbackVerified = 1u << 1;
inline constexpr std::uint32_t kAppearanceResultNotificationSent = 1u << 2;
inline constexpr std::uint32_t kAppearanceResultOwnershipConflict = 1u << 3;

inline constexpr std::uint32_t kAccentResultSnapshotActive = 1u << 0;
inline constexpr std::uint32_t kAccentResultReadbackVerified = 1u << 1;
inline constexpr std::uint32_t kAccentResultNotificationQueued = 1u << 2;
// Backward-compatible name: the bit now means the background refresh was queued.
inline constexpr std::uint32_t kAccentResultNotificationSent =
    kAccentResultNotificationQueued;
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

enum class AccentDiagnosticStage : std::uint32_t {
    Unknown = 0,
    Preflight = 1,
    CapabilityCheck = 2,
    JournalLoad = 3,
    JournalValidation = 4,
    BaselineRead = 5,
    OwnershipCheck = 6,
    JournalSave = 7,
    JournalExpectedSave = 8,
    RegistryWrite = 9,
    RegistryReadback = 10,
    FinalReadback = 11,
    NotificationQueue = 12,
    EffectiveColorRead = 13,
    Rollback = 14,
    RestoreJournal = 15,
    OperationCompleted = 16
};

enum class AccentDiagnosticStatus : std::uint32_t {
    NotRun = 0,
    Succeeded = 1,
    Failed = 2,
    Skipped = 3
};

inline constexpr std::uint32_t kAccentDiagnosticStepCapacity = 96;
inline constexpr std::uint32_t kAccentDiagnosticNoTarget = 0xFFFFFFFFu;

struct AccentDiagnosticStepPayload {
    std::uint32_t stage = static_cast<std::uint32_t>(AccentDiagnosticStage::Unknown);
    std::uint32_t target_index = kAccentDiagnosticNoTarget;
    std::uint32_t status = static_cast<std::uint32_t>(AccentDiagnosticStatus::NotRun);
    std::uint32_t win32_error = 0;
    std::uint32_t elapsed_ms = 0;
    std::uint32_t expected_exists = 0;
    std::uint32_t expected_type = 0;
    std::uint32_t expected_size = 0;
    std::uint32_t expected_dword = 0;
    std::uint32_t actual_exists = 0;
    std::uint32_t actual_type = 0;
    std::uint32_t actual_size = 0;
    std::uint32_t actual_dword = 0;
    char expected_hex[65]{};
    char actual_hex[65]{};
};

struct AccentResultPayload {
    AccentResultCode result = AccentResultCode::Unsupported;
    std::uint32_t win32_error = 0;
    std::uint32_t windows_build = 0;
    std::uint32_t applied_rgb = 0;
    std::uint32_t effective_rgb = 0;
    std::uint32_t flags = 0;
    std::uint32_t notification_generation = 0;
    std::uint32_t diagnostic_step_count = 0;
    AccentDiagnosticStepPayload diagnostic_steps[kAccentDiagnosticStepCapacity]{};
};

struct AccentDiagnosticsPayload {
    std::uint32_t worker_running = 0;
    std::uint32_t notification_pending = 0;
    std::uint32_t latest_generation = 0;
    std::uint32_t completed_generation = 0;
    std::uint32_t requested_rgb = 0;
    std::uint32_t completed_rgb = 0;
    std::uint32_t requested_rgb_valid = 0;
    std::uint32_t completed_rgb_valid = 0;
    std::uint32_t settings_notification_result = 0;
    std::uint32_t theme_notification_result = 0;
    std::uint32_t start_menu_host_refresh_attempted = 0;
    std::uint32_t start_menu_host_refresh_found = 0;
    std::uint32_t last_win32_error = 0;
    std::uint32_t immersive_color_policy_refresh_result = 0;
    std::uint32_t immersive_color_policy_refresh_error = 0;
    std::uint32_t taskbar_window_found = 0;
    std::uint32_t taskbar_window_process_id = 0;
    std::uint32_t taskbar_settings_notification_result = 0;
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

struct AppearanceCapabilitiesPayload {
    std::uint32_t windows_major = 0;
    std::uint32_t windows_minor = 0;
    std::uint32_t windows_build = 0;
    std::uint32_t provider = kAppearanceProviderNone;
    std::uint32_t flags = 0;
};

struct AppearanceApplyPayload {
    AppearanceMode mode = AppearanceMode::Unknown;
};

struct AppearanceResultPayload {
    AppearanceResultCode result = AppearanceResultCode::Unsupported;
    std::uint32_t win32_error = 0;
    std::uint32_t windows_build = 0;
    AppearanceMode mode = AppearanceMode::Unknown;
    std::uint32_t flags = 0;
};

struct AppearanceStatusPayload {
    AppearanceState state = AppearanceState::Unknown;
    AppearanceMode mode = AppearanceMode::Unknown;
    std::uint32_t win32_error = 0;
    std::uint32_t flags = 0;
};
#pragma pack(pop)

static_assert(sizeof(FrameHeader) == 16);
static_assert(sizeof(AccentCapabilitiesPayload) == 20);
static_assert(sizeof(AccentApplyPayload) == 4);
static_assert(sizeof(AccentDiagnosticStepPayload) == 13u * sizeof(std::uint32_t) + 2u * 65u);
static_assert(sizeof(AccentResultPayload) == 32u
    + kAccentDiagnosticStepCapacity * sizeof(AccentDiagnosticStepPayload));
static_assert(sizeof(AccentDiagnosticsPayload) == 72);
static_assert(sizeof(TaskbarCapabilitiesPayload) == 20);
static_assert(sizeof(TaskbarApplyPayload) == 8);
static_assert(sizeof(TaskbarStatusPayload) == 28);
static_assert(sizeof(WallpaperCapabilitiesPayload) == 16);
static_assert(sizeof(WallpaperStatusPayload) == 24);
static_assert(sizeof(WallpaperSolidColorPayload) == 4);
static_assert(sizeof(WallpaperImageApplyPrefix) == 4);
static_assert(sizeof(AppearanceCapabilitiesPayload) == 20);
static_assert(sizeof(AppearanceApplyPayload) == 4);
static_assert(sizeof(AppearanceResultPayload) == 20);
static_assert(sizeof(AppearanceStatusPayload) == 16);
static_assert(sizeof(wchar_t) == 2);

inline constexpr std::uint32_t expected_payload_size(MessageType type) noexcept {
    switch (type) {
    case MessageType::Hello:
    case MessageType::Ping:
    case MessageType::Pong:
    case MessageType::Shutdown:
    case MessageType::Acknowledgement:
    case MessageType::QueryAccentCapabilities:
    case MessageType::QueryAccentDiagnostics:
    case MessageType::RestoreAccent:
    case MessageType::QueryTaskbarCapabilities:
    case MessageType::RestoreTaskbarTint:
    case MessageType::QueryTaskbarStatus:
    case MessageType::QueryWallpaperCapabilities:
    case MessageType::QueryWallpaperStatus:
    case MessageType::RestoreWallpaper:
    case MessageType::QueryAppearanceCapabilities:
    case MessageType::QueryAppearanceStatus:
    case MessageType::RestoreAppearance:
        return 0;
    case MessageType::AccentCapabilities:
        return sizeof(AccentCapabilitiesPayload);
    case MessageType::AccentDiagnostics:
        return sizeof(AccentDiagnosticsPayload);
    case MessageType::ApplyAccent:
    case MessageType::DisableAccentStartTaskbar:
        return sizeof(AccentApplyPayload);
    case MessageType::AccentResult:
        return sizeof(AccentResultPayload);
    case MessageType::TaskbarCapabilities:
        return sizeof(TaskbarCapabilitiesPayload);
    case MessageType::SetTaskbarTint:
        return sizeof(TaskbarApplyPayload);
    case MessageType::TaskbarStatus:
        return sizeof(TaskbarStatusPayload);
    case MessageType::WallpaperCapabilities:
        return sizeof(WallpaperCapabilitiesPayload);
    case MessageType::WallpaperStatus:
        return sizeof(WallpaperStatusPayload);
    case MessageType::AppearanceCapabilities:
        return sizeof(AppearanceCapabilitiesPayload);
    case MessageType::ApplyAppearance:
        return sizeof(AppearanceApplyPayload);
    case MessageType::AppearanceStatus:
        return sizeof(AppearanceStatusPayload);
    case MessageType::AppearanceResult:
        return sizeof(AppearanceResultPayload);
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
