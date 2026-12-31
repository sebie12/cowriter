#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace cowriter {

// Unified pure text, UTF-8, ASCII case-folding, and UTC timestamp utility object.
// Shared across core modules, controllers, and views to avoid helper duplication.
class TextUtils {
public:
    TextUtils() = delete;

    static bool is_ascii_whitespace(char character) noexcept;
    static char to_lower_ascii_char(char character) noexcept;

    static std::string_view trim_leading_view(std::string_view text) noexcept;
    static std::string_view trim_trailing_view(std::string_view text) noexcept;
    static std::string_view trim_view(std::string_view text) noexcept;
    static std::string trim(std::string_view text);
    static bool has_non_whitespace(std::string_view text) noexcept;

    static std::string to_lower_ascii(std::string_view text);
    static bool equals_ignore_case_ascii(std::string_view first, std::string_view second) noexcept;
    static bool contains_ignore_case_ascii(
        std::string_view haystack, std::string_view needle) noexcept;

    static std::size_t utf8_codepoint_count(std::string_view text) noexcept;
    static std::string truncate_utf8(std::string_view text, std::size_t max_codepoints);
    static std::string collapse_whitespace(std::string_view text);
    static std::string collapse_and_truncate_utf8(
        std::string_view text, std::size_t max_codepoints, std::string_view ellipsis = "...");

    static std::string current_iso_utc_timestamp();
    static std::string format_hex_rgb(std::uint32_t rgb);
};

}  // namespace cowriter
