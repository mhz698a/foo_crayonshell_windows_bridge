#include "../src/shared/color_value.h"
#include "../src/shared/http_payload.h"

#include <iostream>
#include <string_view>

using craybridge::windows::RgbColor;
using craybridge::windows::parse_rgb_hex;
using craybridge::windows::parse_taskbar_apply_body;

namespace {
bool expect(bool condition, std::string_view message) {
    if (condition) return true;
    std::cerr << "FAILED: " << message << '\n';
    return false;
}
}

bool run_color_value_tests() {
    bool passed = true;
    RgbColor color{1, 2, 3};

    passed &= expect(parse_rgb_hex(L"#6554D9", color),
                    "uppercase RGB hex should parse");
    passed &= expect(color == RgbColor{0x65, 0x54, 0xD9},
                    "uppercase RGB channels should be decoded");

    passed &= expect(parse_rgb_hex(L"#a0b1c2", color),
                    "lowercase RGB hex should parse");
    passed &= expect(color == RgbColor{0xA0, 0xB1, 0xC2},
                    "lowercase RGB channels should be decoded");

    const RgbColor previous = color;
    passed &= expect(!parse_rgb_hex(L"6554D9", color), "missing # must fail");
    passed &= expect(!parse_rgb_hex(L"#6554D", color), "short RGB must fail");
    passed &= expect(!parse_rgb_hex(L"#6554D99", color), "long RGB must fail");
    passed &= expect(!parse_rgb_hex(L"#65G4D9", color), "invalid hex digit must fail");
    passed &= expect(color == previous, "failed parse must not mutate output");

    std::uint32_t taskbar_rgb = 0;
    std::uint32_t taskbar_alpha = 999;
    passed &= expect(parse_taskbar_apply_body(
        R"({"color":"#123456","alpha":0})", taskbar_rgb, taskbar_alpha),
        "taskbar alpha zero should parse");
    passed &= expect(taskbar_rgb == 0x123456 && taskbar_alpha == 0,
        "taskbar alpha zero should be preserved");
    passed &= expect(parse_taskbar_apply_body(
        R"({"color":"#abcdef","alpha":9})", taskbar_rgb, taskbar_alpha),
        "single-digit taskbar alpha should parse");
    passed &= expect(taskbar_rgb == 0xabcdef && taskbar_alpha == 9,
        "single-digit taskbar alpha should be preserved");
    passed &= expect(parse_taskbar_apply_body(
        R"({"color":"#a0b1c2","alpha":10})", taskbar_rgb, taskbar_alpha),
        "two-digit taskbar alpha should parse");
    passed &= expect(taskbar_rgb == 0xa0b1c2 && taskbar_alpha == 10,
        "two-digit taskbar alpha should be preserved");
    passed &= expect(parse_taskbar_apply_body(
        R"({"color":"#ffffff","alpha":255})", taskbar_rgb, taskbar_alpha),
        "maximum taskbar alpha should parse");
    passed &= expect(taskbar_alpha == 255, "maximum taskbar alpha should be preserved");
    passed &= expect(!parse_taskbar_apply_body(
        R"({"color":"#ffffff","alpha":256})", taskbar_rgb, taskbar_alpha),
        "taskbar alpha above 255 must fail");
    passed &= expect(!parse_taskbar_apply_body(
        R"({"color":"#ffffff","alpha":-1})", taskbar_rgb, taskbar_alpha),
        "negative taskbar alpha must fail");
    passed &= expect(!parse_taskbar_apply_body(
        R"({"color":"#fffffG","alpha":9})", taskbar_rgb, taskbar_alpha),
        "invalid taskbar hex digit must fail");

    return passed;
}
