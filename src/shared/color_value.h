#pragma once

#include <cstdint>
#include <string_view>

namespace craybridge::windows {

struct RgbColor {
    std::uint8_t red = 0;
    std::uint8_t green = 0;
    std::uint8_t blue = 0;

    friend constexpr bool operator==(const RgbColor&, const RgbColor&) = default;
};

namespace detail {

constexpr int hex_digit(wchar_t value) noexcept {
    if (value >= L'0' && value <= L'9') return static_cast<int>(value - L'0');
    if (value >= L'a' && value <= L'f') return static_cast<int>(value - L'a') + 10;
    if (value >= L'A' && value <= L'F') return static_cast<int>(value - L'A') + 10;
    return -1;
}

constexpr bool parse_channel(
    std::wstring_view value,
    std::size_t offset,
    std::uint8_t& result) noexcept {
    const int high = hex_digit(value[offset]);
    const int low = hex_digit(value[offset + 1]);
    if (high < 0 || low < 0) return false;
    result = static_cast<std::uint8_t>((high << 4) | low);
    return true;
}

} // namespace detail

// Accept only canonical #RRGGBB values. Alpha remains a separate setting so
// the same RGB value can be used by Accent Color and Taskbar Tint providers.
inline constexpr bool parse_rgb_hex(
    std::wstring_view value,
    RgbColor& output) noexcept {
    if (value.size() != 7 || value.front() != L'#') return false;
    RgbColor parsed{};
    if (!detail::parse_channel(value, 1, parsed.red)
        || !detail::parse_channel(value, 3, parsed.green)
        || !detail::parse_channel(value, 5, parsed.blue)) {
        return false;
    }
    output = parsed;
    return true;
}

} // namespace craybridge::windows
