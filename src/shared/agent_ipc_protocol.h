#pragma once

#include <cstdint>

namespace craybridge::windows::ipc {

inline constexpr std::uint32_t kMagic = 0x42575343; // "CSWB" in little endian.
inline constexpr std::uint16_t kProtocolMajor = 1;
inline constexpr std::uint16_t kProtocolMinor = 0;
inline constexpr std::uint32_t kMaximumPayloadBytes = 4096;

enum class MessageType : std::uint16_t {
    Hello = 1,
    Ping = 2,
    Pong = 3,
    Shutdown = 4,
    Acknowledgement = 5
};

#pragma pack(push, 1)
struct FrameHeader {
    std::uint32_t magic = kMagic;
    std::uint16_t protocol_major = kProtocolMajor;
    std::uint16_t protocol_minor = kProtocolMinor;
    MessageType type = MessageType::Hello;
    std::uint16_t flags = 0;
    std::uint32_t payload_size = 0;
};
#pragma pack(pop)

static_assert(sizeof(FrameHeader) == 16);

inline constexpr FrameHeader make_frame(MessageType type) noexcept {
    FrameHeader frame{};
    frame.type = type;
    return frame;
}

inline constexpr bool is_valid_frame(const FrameHeader& frame) noexcept {
    if (frame.magic != kMagic
        || frame.protocol_major != kProtocolMajor
        || frame.protocol_minor > kProtocolMinor
        || frame.flags != 0
        || frame.payload_size > kMaximumPayloadBytes) {
        return false;
    }

    switch (frame.type) {
    case MessageType::Hello:
    case MessageType::Ping:
    case MessageType::Pong:
    case MessageType::Shutdown:
    case MessageType::Acknowledgement:
        return frame.payload_size == 0;
    default:
        return false;
    }
}

} // namespace craybridge::windows::ipc
