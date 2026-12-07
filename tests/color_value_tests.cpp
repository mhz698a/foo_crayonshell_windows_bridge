#include "../src/shared/color_value.h"

#include <iostream>
#include <string_view>

using craybridge::windows::RgbColor;
using craybridge::windows::parse_rgb_hex;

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

    return passed;
}
