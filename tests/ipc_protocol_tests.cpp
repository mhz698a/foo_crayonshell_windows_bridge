#include "../src/shared/agent_ipc_protocol.h"

#include <iostream>
#include <string_view>

using namespace craybridge::windows::ipc;

namespace {

bool expect(bool condition, std::string_view message) {
    if (condition) return true;
    std::cerr << "FAILED: " << message << '\n';
    return false;
}

}

bool run_ipc_protocol_tests() {
    bool passed = true;
    auto frame = make_frame(MessageType::Ping);
    passed &= expect(is_valid_frame(frame), "valid ping frame should pass");

    frame.protocol_major = 2;
    passed &= expect(!is_valid_frame(frame), "unknown protocol major must fail");

    frame = make_frame(MessageType::Ping);
    frame.protocol_minor = static_cast<std::uint16_t>(kProtocolMinor + 1u);
    passed &= expect(!is_valid_frame(frame), "newer protocol minor must fail");

    frame = make_frame(MessageType::Ping);
    frame.protocol_minor = static_cast<std::uint16_t>(kProtocolMinor - 1u);
    passed &= expect(is_valid_frame(frame), "older compatible protocol minor should pass");

    frame = make_frame(MessageType::Ping);
    frame.payload_size = 1;
    passed &= expect(!is_valid_frame(frame), "unexpected ping payload must fail");

    frame = make_frame(MessageType::ApplyAccent, sizeof(AccentApplyPayload));
    passed &= expect(is_valid_frame(frame), "accent apply payload size should pass");

    frame = make_frame(MessageType::AccentCapabilities, sizeof(AccentCapabilitiesPayload));
    passed &= expect(is_valid_frame(frame), "accent capabilities response size should pass");

    frame = make_frame(MessageType::AccentResult, sizeof(AccentResultPayload));
    passed &= expect(is_valid_frame(frame), "accent result response size should pass");

    frame = make_frame(MessageType::DisableAccentStartTaskbar, sizeof(AccentApplyPayload));
    passed &= expect(is_valid_frame(frame),
        "hidden Start/taskbar Accent request should carry the selected RGB color");
    frame = make_frame(MessageType::DisableAccentStartTaskbar);
    passed &= expect(!is_valid_frame(frame),
        "hidden Start/taskbar Accent request must reject an empty payload");

    frame = make_frame(MessageType::AccentResult, sizeof(AccentResultPayload) + 1);
    passed &= expect(!is_valid_frame(frame), "incorrect accent result payload size must fail");

    frame = make_frame(MessageType::SetTaskbarTint, sizeof(TaskbarApplyPayload));
    passed &= expect(is_valid_frame(frame), "taskbar tint request payload size should pass");

    frame = make_frame(MessageType::TaskbarCapabilities, sizeof(TaskbarCapabilitiesPayload));
    passed &= expect(is_valid_frame(frame), "taskbar capabilities response payload size should pass");

    frame = make_frame(MessageType::TaskbarStatus, sizeof(TaskbarStatusPayload));
    passed &= expect(is_valid_frame(frame), "taskbar status response payload size should pass");

    frame = make_frame(MessageType::SetTaskbarTint, sizeof(TaskbarApplyPayload) + 1);
    passed &= expect(!is_valid_frame(frame), "incorrect taskbar tint payload size must fail");

    frame = make_frame(MessageType::QueryAppearanceCapabilities);
    passed &= expect(is_valid_frame(frame),
        "Appearance capability query should use an empty request");

    frame = make_frame(MessageType::AppearanceCapabilities,
        sizeof(AppearanceCapabilitiesPayload));
    passed &= expect(is_valid_frame(frame),
        "Appearance capability response payload size should pass");

    frame = make_frame(MessageType::QueryAppearanceStatus);
    passed &= expect(is_valid_frame(frame),
        "Appearance status query should use an empty request");

    frame = make_frame(MessageType::AppearanceStatus,
        sizeof(AppearanceStatusPayload));
    passed &= expect(is_valid_frame(frame),
        "Appearance status payload size should pass");

    frame = make_frame(MessageType::ApplyAppearance,
        sizeof(AppearanceApplyPayload));
    passed &= expect(is_valid_frame(frame),
        "Appearance apply payload size should pass");

    frame = make_frame(MessageType::AppearanceResult,
        sizeof(AppearanceResultPayload));
    passed &= expect(is_valid_frame(frame),
        "Appearance result payload size should pass");

    frame = make_frame(MessageType::AppearanceResult,
        sizeof(AppearanceResultPayload) + 1);
    passed &= expect(!is_valid_frame(frame),
        "incorrect Appearance result payload size must fail");

    frame = make_frame(MessageType::Ping);
    frame.flags = 1;
    passed &= expect(!is_valid_frame(frame), "unknown flags must fail");

    frame = make_frame(static_cast<MessageType>(0x7777));
    passed &= expect(!is_valid_frame(frame), "unknown message type must fail");

    frame = make_frame(MessageType::Hello);
    frame.magic ^= 0x01000000;
    passed &= expect(!is_valid_frame(frame), "invalid magic must fail");
    return passed;
}
