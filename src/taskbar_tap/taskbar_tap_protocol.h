#pragma once

#include <cstdint>
#include <limits>

namespace craybridge::taskbar_tap {

inline constexpr std::uint32_t kMagic = 0x54575343; // "CSWT"
inline constexpr std::uint16_t kVersion = 1;
inline constexpr std::uint32_t kMaximumPayload = 16;

enum class MessageType : std::uint16_t {
    Hello = 1,
    Apply = 2,
    Restore = 3,
    Shutdown = 4,
    Result = 5
};

enum class ResultCode : std::uint32_t {
    Success = 0,
    WaitingForTaskbar = 1,
    Unsupported = 2,
    InvalidRequest = 3,
    Failed = 4
};

#pragma pack(push, 1)
struct FrameHeader {
    std::uint32_t magic = kMagic;
    std::uint16_t version = kVersion;
    MessageType type = MessageType::Hello;
    std::uint32_t payload_size = 0;
    std::uint32_t reserved = 0;
};

struct ApplyPayload {
    std::uint32_t rgb = 0;   // 0x00RRGGBB
    std::uint32_t alpha = 255;
};

struct ResultPayload {
    ResultCode code = ResultCode::Failed;
    std::uint32_t taskbar_count = 0;
    std::uint32_t win32_error = 0;
};
#pragma pack(pop)

static_assert(sizeof(FrameHeader) == 16);
static_assert(sizeof(ApplyPayload) == 8);
static_assert(sizeof(ResultPayload) == 12);

constexpr std::uint32_t expected_payload_size(MessageType type) noexcept {
    switch (type) {
    case MessageType::Hello:
    case MessageType::Restore:
    case MessageType::Shutdown:
        return 0;
    case MessageType::Apply:
        return sizeof(ApplyPayload);
    case MessageType::Result:
        return sizeof(ResultPayload);
    default:
        return (std::numeric_limits<std::uint32_t>::max)();
    }
}

constexpr FrameHeader make_frame(MessageType type, std::uint32_t payload_size = 0) noexcept {
    FrameHeader result{};
    result.type = type;
    result.payload_size = payload_size;
    return result;
}

constexpr bool valid_frame(const FrameHeader& frame) noexcept {
    return frame.magic == kMagic
        && frame.version == kVersion
        && frame.reserved == 0
        && frame.payload_size == expected_payload_size(frame.type)
        && frame.payload_size <= kMaximumPayload;
}

} // namespace craybridge::taskbar_tap
