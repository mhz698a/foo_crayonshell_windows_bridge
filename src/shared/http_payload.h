#pragma once

#include "agent_ipc_protocol.h"

#include <charconv>
#include <cstdint>
#include <string_view>
#include <system_error>

namespace craybridge::windows {

inline bool parse_appearance_apply_body(
    std::string_view body,
    ipc::AppearanceMode& mode) noexcept {
    if (body == R"json({"mode":"dark"})json") {
        mode = ipc::AppearanceMode::Dark;
        return true;
    }
    if (body == R"json({"mode":"light"})json") {
        mode = ipc::AppearanceMode::Light;
        return true;
    }
    return false;
}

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


inline bool parse_wallpaper_image_body(
    std::string_view body,
    std::wstring& path) noexcept {
    constexpr std::string_view prefix = "{\"path\":\"";
    constexpr std::string_view suffix = "\"}";
    if (!body.starts_with(prefix) || body.size() < prefix.size() + suffix.size()
        || body.substr(body.size() - suffix.size()) != suffix) return false;

    const auto json_text = body.substr(prefix.size(),
        body.size() - prefix.size() - suffix.size());
    std::string utf8;
    try {
        utf8.reserve(json_text.size());
        const auto append_codepoint = [&utf8](std::uint32_t codepoint) {
            if (codepoint <= 0x7fu) {
                utf8.push_back(static_cast<char>(codepoint));
            } else if (codepoint <= 0x7ffu) {
                utf8.push_back(static_cast<char>(0xc0u | (codepoint >> 6)));
                utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3fu)));
            } else if (codepoint <= 0xffffu) {
                utf8.push_back(static_cast<char>(0xe0u | (codepoint >> 12)));
                utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3fu)));
                utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3fu)));
            } else {
                utf8.push_back(static_cast<char>(0xf0u | (codepoint >> 18)));
                utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3fu)));
                utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3fu)));
                utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3fu)));
            }
        };
        const auto hex_value = [](char ch) noexcept -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
            if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
            return -1;
        };
        const auto parse_hex4 = [&](std::size_t& offset, std::uint32_t& value) {
            if (offset + 4 > json_text.size()) return false;
            value = 0;
            for (int index = 0; index < 4; ++index) {
                const int nibble = hex_value(json_text[offset++]);
                if (nibble < 0) return false;
                value = (value << 4) | static_cast<std::uint32_t>(nibble);
            }
            return true;
        };

        for (std::size_t offset = 0; offset < json_text.size();) {
            const unsigned char ch = static_cast<unsigned char>(json_text[offset++]);
            if (ch < 0x20u || ch == '"') return false;
            if (ch != '\\') {
                utf8.push_back(static_cast<char>(ch));
                continue;
            }
            if (offset >= json_text.size()) return false;
            const char escaped = json_text[offset++];
            switch (escaped) {
            case '"': utf8.push_back('"'); break;
            case '\\': utf8.push_back('\\'); break;
            case '/': utf8.push_back('/'); break;
            case 'b': utf8.push_back('\b'); break;
            case 'f': utf8.push_back('\f'); break;
            case 'n': utf8.push_back('\n'); break;
            case 'r': utf8.push_back('\r'); break;
            case 't': utf8.push_back('\t'); break;
            case 'u': {
                std::uint32_t codepoint = 0;
                if (!parse_hex4(offset, codepoint)) return false;
                if (codepoint >= 0xd800u && codepoint <= 0xdbffu) {
                    if (offset + 2 > json_text.size()
                        || json_text[offset] != '\\'
                        || json_text[offset + 1] != 'u') return false;
                    offset += 2;
                    std::uint32_t low = 0;
                    if (!parse_hex4(offset, low) || low < 0xdc00u || low > 0xdfffu) return false;
                    codepoint = 0x10000u + ((codepoint - 0xd800u) << 10)
                        + (low - 0xdc00u);
                } else if (codepoint >= 0xdc00u && codepoint <= 0xdfffu) {
                    return false;
                }
                append_codepoint(codepoint);
                break;
            }
            default: return false;
            }
        }
    } catch (...) {
        return false;
    }

    path.clear();
    try {
        path.reserve(utf8.size());
        for (std::size_t offset = 0; offset < utf8.size();) {
            const auto first = static_cast<unsigned char>(utf8[offset++]);
            std::uint32_t codepoint = 0;
            std::size_t continuation_count = 0;
            if (first <= 0x7fu) {
                codepoint = first;
            } else if (first >= 0xc2u && first <= 0xdfu) {
                codepoint = first & 0x1fu;
                continuation_count = 1;
            } else if (first >= 0xe0u && first <= 0xefu) {
                codepoint = first & 0x0fu;
                continuation_count = 2;
            } else if (first >= 0xf0u && first <= 0xf4u) {
                codepoint = first & 0x07u;
                continuation_count = 3;
            } else {
                path.clear();
                return false;
            }

            if (offset + continuation_count > utf8.size()) {
                path.clear();
                return false;
            }
            for (std::size_t index = 0; index < continuation_count; ++index) {
                const auto next = static_cast<unsigned char>(utf8[offset++]);
                if ((next & 0xc0u) != 0x80u) {
                    path.clear();
                    return false;
                }
                codepoint = (codepoint << 6) | (next & 0x3fu);
            }

            if ((continuation_count == 1 && codepoint < 0x80u)
                || (continuation_count == 2 && codepoint < 0x800u)
                || (continuation_count == 3 && codepoint < 0x10000u)
                || codepoint > 0x10ffffu
                || (codepoint >= 0xd800u && codepoint <= 0xdfffu)
                || codepoint == 0) {
                path.clear();
                return false;
            }

            if (codepoint <= 0xffffu) {
                path.push_back(static_cast<wchar_t>(codepoint));
            } else {
                codepoint -= 0x10000u;
                path.push_back(static_cast<wchar_t>(0xd800u + (codepoint >> 10)));
                path.push_back(static_cast<wchar_t>(0xdc00u + (codepoint & 0x3ffu)));
            }
        }
    } catch (...) {
        path.clear();
        return false;
    }

    const bool drive_path = path.size() >= 3
        && ((path[0] >= L'a' && path[0] <= L'z')
            || (path[0] >= L'A' && path[0] <= L'Z'))
        && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    const bool unc_path = path.size() >= 5
        && path[0] == L'\\' && path[1] == L'\\'
        && path[2] != L'\\' && path[2] != L'/';
    return drive_path || unc_path;
}

inline bool parse_wallpaper_color_body(
    std::string_view body,
    std::uint32_t& rgb) noexcept {
    constexpr std::string_view prefix = "{\"color\":\"#";
    constexpr std::string_view suffix = "\"}";
    if (body.size() != prefix.size() + 6 + suffix.size()
        || body.substr(0, prefix.size()) != prefix
        || body.substr(body.size() - suffix.size()) != suffix) return false;

    std::uint32_t parsed = 0;
    for (const char digit : body.substr(prefix.size(), 6)) {
        std::uint32_t nibble = 0;
        if (digit >= '0' && digit <= '9') nibble = static_cast<std::uint32_t>(digit - '0');
        else if (digit >= 'a' && digit <= 'f') nibble = static_cast<std::uint32_t>(digit - 'a' + 10);
        else if (digit >= 'A' && digit <= 'F') nibble = static_cast<std::uint32_t>(digit - 'A' + 10);
        else return false;
        parsed = (parsed << 4) | nibble;
    }
    rgb = parsed;
    return true;
}

} // namespace craybridge::windows
