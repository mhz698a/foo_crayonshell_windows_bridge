#pragma once

#include <cstdint>

namespace craybridge::windows::ipc {

inline constexpr std::uint32_t kMagic = 0x42575343; // "CSWB" in little endian.
inline constexpr std::uint16_t kProtocolMajor = 1;
inline constexpr std::uint16_t kProtocolMinor = 0;
inline constexpr std::uint32_t kMaximumPayloadBytes = 64;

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
    AccentResult = 10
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

inline constexpr std::uint32_t kAccentProviderNone = 0;
inline constexpr std::uint32_t kAccentProviderWindows11RegistryV1 = 1;

inline constexpr std::uint32_t kAccentCapabilityWindows11 = 1u << 0;
inline constexpr std::uint32_t kAccentCapabilityWorkstation = 1u << 1;
inline constexpr std::uint32_t kAccentCapabilityRegistryAccess = 1u << 2;
inline constexpr std::uint32_t kAccentCapabilityPaletteAvailable = 1u << 3;
inline constexpr std::uint32_t kAccentCapabilitySupported = 1u << 4;
inline constexpr std::uint32_t kAccentCapabilityNativeX64 = 1u << 5;
inline constexpr std::uint32_t kAccentCapabilityDwmQueryAvailable = 1u << 6;

inline constexpr std::uint32_t kAccentResultSnapshotActive = 1u << 0;
inline constexpr std::uint32_t kAccentResultReadbackVerified = 1u << 1;
inline constexpr std::uint32_t kAccentResultNotificationSent = 1u << 2;
inline constexpr std::uint32_t kAccentResultPaletteUpdated = 1u << 3;
inline constexpr std::uint32_t kAccentResultEffectiveStateVerified = 1u << 4;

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
    // RGB packed as 0x00RRGGBB. Alpha is not accepted from the caller.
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
#pragma pack(pop)

static_assert(sizeof(FrameHeader) == 16);
static_assert(sizeof(AccentCapabilitiesPayload) == 20);
static_assert(sizeof(AccentApplyPayload) == 4);
static_assert(sizeof(AccentResultPayload) == 24);

inline constexpr std::uint32_t expected_payload_size(MessageType type) noexcept {
    switch (type) {
    case MessageType::Hello:
    case MessageType::Ping:
    case MessageType::Pong:
    case MessageType::Shutdown:
    case MessageType::Acknowledgement:
    case MessageType::QueryAccentCapabilities:
    case MessageType::RestoreAccent:
        return 0;
    case MessageType::AccentCapabilities:
        return sizeof(AccentCapabilitiesPayload);
    case MessageType::ApplyAccent:
        return sizeof(AccentApplyPayload);
    case MessageType::AccentResult:
        return sizeof(AccentResultPayload);
    default:
        return UINT32_MAX;
    }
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
        && expected_payload_size(frame.type) == frame.payload_size
        && frame.payload_size <= kMaximumPayloadBytes;
}

} // namespace craybridge::windows::ipc
