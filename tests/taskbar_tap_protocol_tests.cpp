#include "../src/taskbar_tap/taskbar_tap_protocol.h"

#include <iostream>

using namespace craybridge::taskbar_tap;

namespace {
bool expect(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << "FAILED: " << message << '\n';
    return false;
}
}

bool run_taskbar_tap_protocol_tests() {
    bool passed = true;

    auto frame = make_frame(MessageType::Hello);
    passed &= expect(valid_frame(frame), "valid TAP hello must pass");

    frame = make_frame(MessageType::Apply, sizeof(ApplyPayload));
    passed &= expect(valid_frame(frame), "valid TAP apply payload size must pass");

    frame = make_frame(MessageType::Result, sizeof(ResultPayload));
    passed &= expect(valid_frame(frame), "valid TAP result payload size must pass");

    frame = make_frame(MessageType::Apply, sizeof(ApplyPayload) + 1);
    passed &= expect(!valid_frame(frame), "incorrect TAP apply payload size must fail");

    frame = make_frame(MessageType::Result);
    passed &= expect(!valid_frame(frame), "TAP result without payload must fail");

    frame = make_frame(MessageType::Restore);
    frame.version = 2;
    passed &= expect(!valid_frame(frame), "unknown TAP protocol version must fail");

    frame = make_frame(MessageType::Shutdown);
    frame.reserved = 1;
    passed &= expect(!valid_frame(frame), "unknown TAP flags must fail");

    frame = make_frame(static_cast<MessageType>(0x7777));
    passed &= expect(!valid_frame(frame), "unknown TAP message must fail");

    frame = make_frame(MessageType::Hello);
    frame.magic ^= 1;
    passed &= expect(!valid_frame(frame), "invalid TAP magic must fail");
    return passed;
}
