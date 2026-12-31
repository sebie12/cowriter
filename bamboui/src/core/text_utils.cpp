#include "core/text_utils.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <ctime>

namespace cowriter {

bool TextUtils::is_ascii_whitespace(char character) noexcept {
    return std::isspace(static_cast<unsigned char>(character)) != 0;
}

char TextUtils::to_lower_ascii_char(char character) noexcept {
    if (character >= 'A' && character <= 'Z') {
        return static_cast<char>(character - 'A' + 'a');
    }
    return character;
}

std::string_view TextUtils::trim_leading_view(std::string_view text) noexcept {
    while (!text.empty() && is_ascii_whitespace(text.front())) {
        text.remove_prefix(1);
    }
    return text;
}

std::string_view TextUtils::trim_trailing_view(std::string_view text) noexcept {
    while (!text.empty() && is_ascii_whitespace(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

std::string_view TextUtils::trim_view(std::string_view text) noexcept {
    return trim_trailing_view(trim_leading_view(text));
}

std::string TextUtils::trim(std::string_view text) {
    return std::string(trim_view(text));
}

bool TextUtils::has_non_whitespace(std::string_view text) noexcept {
    for (char character : text) {
        if (!is_ascii_whitespace(character)) {
            return true;
        }
    }
    return false;
}

std::string TextUtils::to_lower_ascii(std::string_view text) {
    std::string lowercase;
    lowercase.reserve(text.size());
    for (char character : text) {
        lowercase.push_back(to_lower_ascii_char(character));
    }
    return lowercase;
}

bool TextUtils::equals_ignore_case_ascii(
    std::string_view first, std::string_view second) noexcept {
    if (first.size() != second.size()) {
        return false;
    }
    for (std::size_t index = 0; index < first.size(); ++index) {
        if (to_lower_ascii_char(first[index]) != to_lower_ascii_char(second[index])) {
            return false;
        }
    }
    return true;
}

bool TextUtils::contains_ignore_case_ascii(
    std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > haystack.size()) {
        return false;
    }
    const std::size_t max_start = haystack.size() - needle.size();
    for (std::size_t start = 0; start <= max_start; ++start) {
        bool matched = true;
        for (std::size_t offset = 0; offset < needle.size(); ++offset) {
            if (to_lower_ascii_char(haystack[start + offset]) !=
                to_lower_ascii_char(needle[offset])) {
                matched = false;
                break;
            }
        }
        if (matched) {
            return true;
        }
    }
    return false;
}

std::size_t TextUtils::utf8_codepoint_count(std::string_view text) noexcept {
    std::size_t codepoint_count = 0;
    for (unsigned char byte : text) {
        if ((byte & 0xC0u) != 0x80u) {
            ++codepoint_count;
        }
    }
    return codepoint_count;
}

std::string TextUtils::truncate_utf8(std::string_view text, std::size_t max_codepoints) {
    if (max_codepoints == 0 || text.empty()) {
        return {};
    }
    std::size_t seen_codepoints = 0;
    std::size_t byte_index = 0;
    while (byte_index < text.size()) {
        const unsigned char byte = static_cast<unsigned char>(text[byte_index]);
        if ((byte & 0xC0u) != 0x80u) {
            if (seen_codepoints == max_codepoints) {
                break;
            }
            ++seen_codepoints;
        }
        ++byte_index;
    }
    return std::string(text.substr(0, byte_index));
}

std::string TextUtils::collapse_whitespace(std::string_view text) {
    const std::string_view trimmed = trim_view(text);
    std::string collapsed;
    collapsed.reserve(trimmed.size());
    bool previous_was_space = false;
    for (char character : trimmed) {
        if (is_ascii_whitespace(character)) {
            if (!previous_was_space) {
                collapsed.push_back(' ');
                previous_was_space = true;
            }
        } else {
            collapsed.push_back(character);
            previous_was_space = false;
        }
    }
    return collapsed;
}

std::string TextUtils::collapse_and_truncate_utf8(
    std::string_view text, std::size_t max_codepoints, std::string_view ellipsis) {
    const std::string collapsed = collapse_whitespace(text);
    if (utf8_codepoint_count(collapsed) <= max_codepoints) {
        return collapsed;
    }
    const std::size_t ellipsis_length = utf8_codepoint_count(ellipsis);
    if (max_codepoints <= ellipsis_length) {
        return truncate_utf8(collapsed, max_codepoints);
    }
    std::string truncated = truncate_utf8(collapsed, max_codepoints - ellipsis_length);
    truncated = trim(truncated);
    truncated.append(ellipsis);
    return truncated;
}

std::string TextUtils::current_iso_utc_timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm utc_time{};
#if defined(_WIN32)
    gmtime_s(&utc_time, &now);
#else
    gmtime_r(&now, &utc_time);
#endif
    char formatted_buffer[32]{};
    if (std::strftime(
            formatted_buffer, sizeof(formatted_buffer), "%Y-%m-%dT%H:%M:%SZ", &utc_time) == 0) {
        return "1970-01-01T00:00:00Z";
    }
    return std::string(formatted_buffer);
}

std::string TextUtils::format_hex_rgb(std::uint32_t rgb) {
    char hex_buffer[16]{};
    std::snprintf(hex_buffer, sizeof(hex_buffer), "#%06x", rgb & 0xFFFFFFu);
    return std::string(hex_buffer);
}

}  // namespace cowriter
