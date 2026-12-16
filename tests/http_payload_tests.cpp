#include "../src/shared/http_payload.h"

#include <iostream>
#include <string_view>

using craybridge::windows::ipc::AppearanceMode;
using craybridge::windows::parse_appearance_apply_body;

namespace {

bool expect(bool condition, std::string_view message) {
    if (condition) return true;
    std::cerr << "FAILED: " << message << '\n';
    return false;
}

} // namespace

bool run_http_payload_tests() {
    bool passed = true;
    AppearanceMode mode = AppearanceMode::Unknown;

    passed &= expect(parse_appearance_apply_body(
        R"json({"mode":"dark"})json", mode)
        && mode == AppearanceMode::Dark,
        "exact dark Appearance body should parse");

    mode = AppearanceMode::Unknown;
    passed &= expect(parse_appearance_apply_body(
        R"json({"mode":"light"})json", mode)
        && mode == AppearanceMode::Light,
        "exact light Appearance body should parse");

    mode = AppearanceMode::Unknown;
    passed &= expect(!parse_appearance_apply_body(
        R"json({"mode":"dark","color":"#112233"})json", mode),
        "extra Appearance properties should be rejected");

    passed &= expect(!parse_appearance_apply_body(
        R"json({"mode":"Dark"})json", mode),
        "Appearance mode values should be case-sensitive");

    passed &= expect(!parse_appearance_apply_body(
        R"json({"mode":"system"})json", mode),
        "unknown Appearance modes should be rejected");

    passed &= expect(!parse_appearance_apply_body(
        R"json( {"mode":"light"})json", mode),
        "non-canonical JSON body should be rejected");

    return passed;
}
