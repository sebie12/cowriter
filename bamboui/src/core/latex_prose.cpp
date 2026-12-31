#include "core/latex_prose.hpp"

#include "core/text_utils.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>

namespace cowriter::latex_prose {
namespace {

constexpr std::array<std::string_view, 18> kUnwrapCommands = {
    "textbf",
    "textit",
    "emph",
    "underline",
    "texttt",
    "sout",
    "textsc",
    "textrm",
    "textsf",
    "section",
    "subsection",
    "subsubsection",
    "paragraph",
    "subparagraph",
    "chapter",
    "part",
    "title",
    "caption",
};

constexpr std::array<std::string_view, 9> kHeadingCommands = {
    "section",
    "subsection",
    "subsubsection",
    "paragraph",
    "subparagraph",
    "chapter",
    "part",
    "title",
    "caption",
};

constexpr std::array<std::string_view, 8> kCiteCommands = {
    "cite",
    "citep",
    "citet",
    "citealt",
    "citealp",
    "autocite",
    "textcite",
    "parencite",
};

constexpr std::array<std::string_view, 17> kSkipArgCommands = {
    "label",
    "ref",
    "eqref",
    "autoref",
    "pageref",
    "cref",
    "Cref",
    "usepackage",
    "documentclass",
    "begin",
    "end",
    "includegraphics",
    "bibliographystyle",
    "bibliography",
    "addbibresource",
    "input",
    "include",
};

constexpr std::array<std::string_view, 14> kSkipBareCommands = {
    "centering",
    "maketitle",
    "tableofcontents",
    "listoffigures",
    "listoftables",
    "newpage",
    "clearpage",
    "cleardoublepage",
    "noindent",
    "medskip",
    "bigskip",
    "smallskip",
    "hfill",
    "vfill",
};

template <std::size_t Count>
bool contains_command(
    const std::array<std::string_view, Count>& commands, std::string_view command_name) noexcept {
    return std::find(commands.begin(), commands.end(), command_name) != commands.end();
}

bool is_ascii_alpha(unsigned char byte) noexcept {
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z');
}

bool is_command_name_byte(unsigned char byte) noexcept {
    return is_ascii_alpha(byte) || byte == '@';
}

bool is_escaped_literal(unsigned char byte) noexcept {
    switch (byte) {
        case '%':
        case '$':
        case '&':
        case '_':
        case '{':
        case '}':
        case '#':
            return true;
        default:
            return false;
    }
}

bool is_utf8_char_boundary(std::string_view text, std::size_t byte_index) noexcept {
    if (byte_index == 0 || byte_index >= text.size()) {
        return true;
    }
    const auto byte = static_cast<unsigned char>(text[byte_index]);
    return (byte & 0xC0u) != 0x80u;
}

struct DecodedCodepoint {
    char32_t value = 0;
    std::size_t byte_length = 1;
};

DecodedCodepoint decode_utf8_codepoint(std::string_view text, std::size_t byte_index) noexcept {
    if (byte_index >= text.size()) {
        return {0, 0};
    }
    const auto first = static_cast<unsigned char>(text[byte_index]);
    if (first < 0x80u) {
        return {static_cast<char32_t>(first), 1};
    }
    if ((first & 0xE0u) == 0xC0u && byte_index + 1 < text.size()) {
        const auto second = static_cast<unsigned char>(text[byte_index + 1]);
        if ((second & 0xC0u) == 0x80u) {
            const char32_t value =
                (static_cast<char32_t>(first & 0x1Fu) << 6) | static_cast<char32_t>(second & 0x3Fu);
            return {value, 2};
        }
    }
    if ((first & 0xF0u) == 0xE0u && byte_index + 2 < text.size()) {
        const auto second = static_cast<unsigned char>(text[byte_index + 1]);
        const auto third = static_cast<unsigned char>(text[byte_index + 2]);
        if ((second & 0xC0u) == 0x80u && (third & 0xC0u) == 0x80u) {
            const char32_t value = (static_cast<char32_t>(first & 0x0Fu) << 12) |
                                   (static_cast<char32_t>(second & 0x3Fu) << 6) |
                                   static_cast<char32_t>(third & 0x3Fu);
            return {value, 3};
        }
    }
    if ((first & 0xF8u) == 0xF0u && byte_index + 3 < text.size()) {
        const auto second = static_cast<unsigned char>(text[byte_index + 1]);
        const auto third = static_cast<unsigned char>(text[byte_index + 2]);
        const auto fourth = static_cast<unsigned char>(text[byte_index + 3]);
        if ((second & 0xC0u) == 0x80u && (third & 0xC0u) == 0x80u && (fourth & 0xC0u) == 0x80u) {
            const char32_t value = (static_cast<char32_t>(first & 0x07u) << 18) |
                                   (static_cast<char32_t>(second & 0x3Fu) << 12) |
                                   (static_cast<char32_t>(third & 0x3Fu) << 6) |
                                   static_cast<char32_t>(fourth & 0x3Fu);
            return {value, 4};
        }
    }
    return {U'\uFFFD', 1};
}

std::size_t utf16_unit_count(char32_t codepoint) noexcept {
    return codepoint >= 0x10000u ? 2u : 1u;
}

void append_utf8_codepoint(std::string& target, char32_t codepoint) {
    if (codepoint <= 0x7Fu) {
        target.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FFu) {
        target.push_back(static_cast<char>(0xC0u | ((codepoint >> 6) & 0x1Fu)));
        target.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint <= 0xFFFFu) {
        target.push_back(static_cast<char>(0xE0u | ((codepoint >> 12) & 0x0Fu)));
        target.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        target.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else {
        target.push_back(static_cast<char>(0xF0u | ((codepoint >> 18) & 0x07u)));
        target.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
        target.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        target.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
}

bool is_unicode_whitespace(char32_t codepoint) noexcept {
    if (codepoint < 0x80u) {
        return TextUtils::is_ascii_whitespace(static_cast<char>(codepoint));
    }
    return codepoint == 0x0085u || codepoint == 0x00A0u || codepoint == 0x1680u ||
           (codepoint >= 0x2000u && codepoint <= 0x200Au) || codepoint == 0x2028u ||
           codepoint == 0x2029u || codepoint == 0x202Fu || codepoint == 0x205Fu ||
           codepoint == 0x3000u;
}

std::optional<std::size_t> match_delimiter(
    std::string_view source, std::size_t open_position, char open_char, char close_char) noexcept {
    if (open_position >= source.size() || source[open_position] != open_char) {
        return std::nullopt;
    }
    std::size_t depth = 0;
    std::size_t index = open_position;
    while (index < source.size()) {
        if (source[index] == '\\') {
            index += 2;
            continue;
        }
        if (source[index] == open_char) {
            ++depth;
        } else if (source[index] == close_char) {
            --depth;
            if (depth == 0) {
                return index;
            }
        }
        ++index;
    }
    return std::nullopt;
}

std::size_t skip_horizontal_whitespace(
    std::string_view source, std::size_t cursor, std::size_t end) noexcept {
    while (cursor < end && (source[cursor] == ' ' || source[cursor] == '\t')) {
        ++cursor;
    }
    return cursor;
}

std::size_t skip_optional_bracket_args(
    std::string_view source, std::size_t cursor, std::size_t end) noexcept {
    while (cursor < end && source[cursor] == '[') {
        const std::optional<std::size_t> close_bracket =
            match_delimiter(source, cursor, '[', ']');
        if (close_bracket.has_value() && *close_bracket < end) {
            cursor = skip_horizontal_whitespace(source, *close_bracket + 1, end);
        } else {
            break;
        }
    }
    return cursor;
}

ByteRange find_body_range(std::string_view source) noexcept {
    constexpr std::string_view kBeginDocument = "\\begin{document}";
    constexpr std::string_view kEndDocument = "\\end{document}";

    std::size_t body_start = 0;
    std::size_t body_end = source.size();
    std::size_t line_start = 0;

    while (line_start < source.size()) {
        const std::size_t newline_position = source.find('\n', line_start);
        const std::size_t line_end =
            newline_position == std::string_view::npos ? source.size() : newline_position + 1;
        const std::string_view line = source.substr(line_start, line_end - line_start);

        std::size_t comment_offset = line.size();
        std::size_t index = 0;
        while (index < line.size()) {
            if (line[index] == '\\') {
                index += 2;
                continue;
            }
            if (line[index] == '%') {
                comment_offset = index;
                break;
            }
            ++index;
        }

        const std::string_view code = line.substr(0, comment_offset);
        if (body_start == 0) {
            const std::size_t begin_offset = code.find(kBeginDocument);
            if (begin_offset != std::string_view::npos) {
                body_start = line_start + begin_offset + kBeginDocument.size();
            }
        }
        const std::size_t end_offset = code.find(kEndDocument);
        if (end_offset != std::string_view::npos) {
            body_end = std::max(body_start, line_start + end_offset);
            break;
        }

        line_start = line_end;
    }

    return ByteRange{body_start, body_end};
}

void scan(
    std::string_view source,
    std::size_t start,
    std::size_t end,
    bool keep_citations,
    LatexProse& prose) {
    std::size_t index = start;

    while (index < end) {
        const auto current_byte = static_cast<unsigned char>(source[index]);

        if (current_byte == '%') {
            const std::size_t newline_position = source.find('\n', index);
            index = (newline_position == std::string_view::npos || newline_position >= end)
                        ? end
                        : newline_position;
            continue;
        }

        if (current_byte == '\\') {
            if (index + 1 < end) {
                const auto next_byte = static_cast<unsigned char>(source[index + 1]);
                if (is_escaped_literal(next_byte)) {
                    prose.push_codepoint(static_cast<char32_t>(next_byte), index, index + 2);
                    index += 2;
                    continue;
                }
                if (next_byte == '\\') {
                    prose.push_separator("\n", index);
                    index += 2;
                    continue;
                }
                if (is_command_name_byte(next_byte)) {
                    std::size_t name_end = index + 2;
                    while (name_end < end &&
                           is_command_name_byte(static_cast<unsigned char>(source[name_end]))) {
                        ++name_end;
                    }
                    const std::string_view command_name =
                        source.substr(index + 1, name_end - (index + 1));
                    std::size_t after_command = name_end;
                    if (after_command < end && source[after_command] == '*') {
                        ++after_command;
                    }

                    if (command_name == "item") {
                        prose.push_separator("\n", index);
                        std::size_t cursor =
                            skip_horizontal_whitespace(source, after_command, end);
                        if (cursor < end && source[cursor] == '[') {
                            const std::optional<std::size_t> close_bracket =
                                match_delimiter(source, cursor, '[', ']');
                            if (close_bracket.has_value() && *close_bracket < end) {
                                cursor = *close_bracket + 1;
                            }
                        }
                        index = cursor;
                        continue;
                    }

                    if (contains_command(kSkipBareCommands, command_name)) {
                        index = after_command;
                        continue;
                    }

                    if (contains_command(kCiteCommands, command_name)) {
                        std::size_t cursor =
                            skip_horizontal_whitespace(source, after_command, end);
                        cursor = skip_optional_bracket_args(source, cursor, end);
                        if (cursor < end && source[cursor] == '{') {
                            const std::optional<std::size_t> close_brace =
                                match_delimiter(source, cursor, '{', '}');
                            if (close_brace.has_value() && *close_brace < end) {
                                cursor = *close_brace + 1;
                            }
                        }
                        if (keep_citations) {
                            std::size_t citation_pos = index;
                            while (citation_pos < cursor) {
                                const DecodedCodepoint decoded =
                                    decode_utf8_codepoint(source, citation_pos);
                                const std::size_t next_pos =
                                    std::min(cursor, citation_pos + decoded.byte_length);
                                prose.push_codepoint(decoded.value, citation_pos, next_pos);
                                citation_pos = next_pos;
                            }
                        }
                        index = cursor;
                        continue;
                    }

                    if (contains_command(kSkipArgCommands, command_name)) {
                        std::size_t cursor =
                            skip_horizontal_whitespace(source, after_command, end);
                        cursor = skip_optional_bracket_args(source, cursor, end);
                        if (cursor < end && source[cursor] == '{') {
                            const std::optional<std::size_t> close_brace =
                                match_delimiter(source, cursor, '{', '}');
                            if (close_brace.has_value() && *close_brace < end) {
                                cursor = *close_brace + 1;
                            }
                        }
                        if (command_name == "begin" || command_name == "end") {
                            prose.push_separator("\n", index);
                        }
                        index = cursor;
                        continue;
                    }

                    if (contains_command(kUnwrapCommands, command_name)) {
                        std::size_t cursor =
                            skip_horizontal_whitespace(source, after_command, end);
                        if (cursor < end && source[cursor] == '[') {
                            const std::optional<std::size_t> close_bracket =
                                match_delimiter(source, cursor, '[', ']');
                            if (close_bracket.has_value() && *close_bracket < end) {
                                cursor = skip_horizontal_whitespace(
                                    source, *close_bracket + 1, end);
                            }
                        }
                        if (cursor < end && source[cursor] == '{') {
                            const std::optional<std::size_t> close_brace =
                                match_delimiter(source, cursor, '{', '}');
                            if (close_brace.has_value() && *close_brace < end) {
                                const bool is_heading =
                                    contains_command(kHeadingCommands, command_name);
                                if (is_heading) {
                                    prose.push_separator("\n\n", index);
                                }
                                scan(source, cursor + 1, *close_brace, keep_citations, prose);
                                if (is_heading) {
                                    prose.push_separator("\n\n", *close_brace + 1);
                                }
                                index = *close_brace + 1;
                                continue;
                            }
                        }
                    }

                    index = after_command;
                    continue;
                }
            }
            ++index;
            continue;
        }

        if (current_byte == '~') {
            prose.push_codepoint(U' ', index, index + 1);
            ++index;
            continue;
        }

        if (current_byte == '{' || current_byte == '}') {
            ++index;
            continue;
        }

        if (current_byte == '\n') {
            const std::size_t cursor = skip_horizontal_whitespace(source, index + 1, end);
            if (cursor < end && source[cursor] == '\n') {
                prose.push_separator("\n\n", index);
                index = cursor + 1;
                continue;
            }
            if (!prose.text.empty() && prose.text.back() != '\n' && prose.text.back() != ' ') {
                prose.push_codepoint(U' ', index, index + 1);
            }
            ++index;
            continue;
        }

        const DecodedCodepoint decoded = decode_utf8_codepoint(source, index);
        const std::size_t next_index = std::min(end, index + decoded.byte_length);
        prose.push_codepoint(decoded.value, index, next_index);
        index = next_index;
    }
}

LatexProse extract_range_with_mode(
    std::string_view source,
    std::size_t range_start,
    std::size_t range_end,
    bool keep_citations) {
    std::size_t start = std::min(range_start, source.size());
    std::size_t end = std::min(range_end, source.size());
    while (start < end && !is_utf8_char_boundary(source, start)) {
        --start;
    }
    while (end > start && !is_utf8_char_boundary(source, end)) {
        ++end;
    }

    LatexProse prose;
    scan(source, start, end, keep_citations, prose);
    prose.trim_trailing_whitespace();
    return prose;
}

}  // namespace

void LatexProse::push_codepoint(
    char32_t codepoint, std::size_t source_start, std::size_t source_end) {
    append_utf8_codepoint(text, codepoint);
    const std::size_t units = utf16_unit_count(codepoint);
    for (std::size_t unit = 0; unit < units; ++unit) {
        starts.push_back(source_start);
        ends.push_back(source_end);
    }
}

void LatexProse::push_separator(std::string_view separator, std::size_t source_position) {
    if (text.empty() || text.back() == '\n') {
        return;
    }
    std::size_t index = 0;
    while (index < separator.size()) {
        const DecodedCodepoint decoded = decode_utf8_codepoint(separator, index);
        push_codepoint(decoded.value, source_position, source_position);
        index += decoded.byte_length;
    }
}

void LatexProse::trim_trailing_whitespace() {
    while (!text.empty()) {
        std::size_t start_of_last = text.size() - 1;
        while (start_of_last > 0 &&
               (static_cast<unsigned char>(text[start_of_last]) & 0xC0u) == 0x80u) {
            --start_of_last;
        }
        const DecodedCodepoint last_codepoint = decode_utf8_codepoint(text, start_of_last);
        if (!is_unicode_whitespace(last_codepoint.value)) {
            break;
        }
        text.erase(start_of_last);
        const std::size_t units = utf16_unit_count(last_codepoint.value);
        for (std::size_t unit = 0; unit < units && !starts.empty(); ++unit) {
            starts.pop_back();
            ends.pop_back();
        }
    }
}

std::optional<ByteRange> LatexProse::map_utf16_range(
    std::size_t start, std::size_t end) const noexcept {
    if (end <= start || end > starts.size()) {
        return std::nullopt;
    }
    const std::size_t mapped_start = starts[start];
    const std::size_t mapped_end = ends[end - 1];
    if (mapped_start < mapped_end) {
        return ByteRange{mapped_start, mapped_end};
    }
    return std::nullopt;
}

LatexProse extract_document(std::string_view source) {
    const ByteRange body = find_body_range(source);
    return extract_range_with_mode(source, body.start, body.end, false);
}

LatexProse extract_range(
    std::string_view source, std::size_t range_start, std::size_t range_end) {
    return extract_range_with_mode(source, range_start, range_end, false);
}

LatexProse extract_document_for_corroboration(std::string_view source) {
    const ByteRange body = find_body_range(source);
    return extract_range_with_mode(source, body.start, body.end, true);
}

LatexProse extract_range_for_corroboration(
    std::string_view source, std::size_t range_start, std::size_t range_end) {
    return extract_range_with_mode(source, range_start, range_end, true);
}

}  // namespace cowriter::latex_prose
