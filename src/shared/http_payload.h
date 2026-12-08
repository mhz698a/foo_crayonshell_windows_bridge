#pragma once

#include <charconv>
#include <cstdint>
#include <string_view>
#include <system_error>

namespace craybridge::windows {

inline bool parse_taskbar_apply_body(
    std::string_view body,
    std::uint32_t& rgb,
    std::uint32_t& alpha) noexcept {
    constexpr std::string_view prefix = "{\"color\":\"#";
    constexpr std::string_view separator = "\",\"alpha\":";

    if (!body.starts_with(prefix)
        || body.size() < prefix.size() + 6 + separator.size() + 1 + 1
        || body.back() != '}') {
        return false;
    }

    const auto color_text = body.substr(prefix.size(), 6);
    const auto separator_offset = prefix.size() + 6;
    if (body.substr(separator_offset, separator.size()) != separator) return false;

    const auto alpha_text = body.substr(
        separator_offset + separator.size(),
        body.size() - separator_offset - separator.size() - 1);
    if (alpha_text.empty() || alpha_text.size() > 3) return false;

    std::uint32_t parsed_alpha = 0;
    for (const char digit : alpha_text) {
        if (digit < '0' || digit > '9') return false;
    }
    const auto conversion = std::from_chars(
        alpha_text.data(), alpha_text.data() + alpha_text.size(), parsed_alpha);
    if (conversion.ec != std::errc{}
        || conversion.ptr != alpha_text.data() + alpha_text.size()
        || parsed_alpha > 255) {
        return false;
    }

    const auto nibble = [](char digit) noexcept -> std::uint32_t {
        if (digit >= '0' && digit <= '9') return static_cast<std::uint32_t>(digit - '0');
        if (digit >= 'a' && digit <= 'f') return static_cast<std::uint32_t>(digit - 'a' + 10);
        if (digit >= 'A' && digit <= 'F') return static_cast<std::uint32_t>(digit - 'A' + 10);
        return 0xffffffffu;
    };

    std::uint32_t parsed_rgb = 0;
    for (const char digit : color_text) {
        const auto value = nibble(digit);
        if (value > 15) return false;
        parsed_rgb = (parsed_rgb << 4) | value;
    }

    rgb = parsed_rgb;
    alpha = parsed_alpha;
    return true;
}

} // namespace craybridge::windows
