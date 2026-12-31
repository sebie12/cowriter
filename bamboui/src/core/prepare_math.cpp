#include "core/prepare_math.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cowriter::math {

namespace {

struct MathRewriteConfig {
    std::string_view code_fence = "```";
    std::string_view escaped_open_paren = "\\\\(";
    std::string_view escaped_close_paren = "\\\\)";
    std::string_view open_paren = "\\(";
    std::string_view close_paren = "\\)";
    std::string_view open_bracket = "\\[";
    std::string_view close_bracket = "\\]";
    std::string_view double_dollar = "$$";
    std::string_view double_backslash = "\\\\";
    std::size_t bare_tex_word_length_threshold = 3;
};

inline constexpr MathRewriteConfig kMathConfig{};

struct CodeSegment {
    std::string_view text;
    bool is_code = false;
};

bool is_ascii_alpha(char character) {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
}

bool is_ascii_digit(char character) {
    return character >= '0' && character <= '9';
}

bool is_ascii_whitespace(char character) {
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' ||
           character == '\f';
}

bool is_horizontal_blank(char character) {
    return character == ' ' || character == '\t';
}

std::string_view trim_whitespace(std::string_view text) {
    std::size_t first_non_space = 0;
    while (first_non_space < text.size() && is_ascii_whitespace(text[first_non_space])) {
        ++first_non_space;
    }
    std::size_t last_non_space = text.size();
    while (last_non_space > first_non_space && is_ascii_whitespace(text[last_non_space - 1])) {
        --last_non_space;
    }
    return text.substr(first_non_space, last_non_space - first_non_space);
}

std::string_view trim_trailing_whitespace(std::string_view text) {
    std::size_t last_non_space = text.size();
    while (last_non_space > 0 && is_ascii_whitespace(text[last_non_space - 1])) {
        --last_non_space;
    }
    return text.substr(0, last_non_space);
}

std::string replace_all_occurrences(
    std::string_view text,
    std::string_view pattern,
    std::string_view replacement) {
    std::string output;
    output.reserve(text.size());
    std::size_t cursor = 0;
    while (cursor < text.size()) {
        const std::size_t match_position = text.find(pattern, cursor);
        if (match_position == std::string_view::npos) {
            output.append(text.substr(cursor));
            break;
        }
        output.append(text.substr(cursor, match_position - cursor));
        output.append(replacement);
        cursor = match_position + pattern.size();
    }
    return output;
}

std::vector<CodeSegment> split_code_segments(std::string_view content) {
    std::vector<CodeSegment> segments;
    std::size_t prose_start = 0;
    std::size_t cursor = 0;

    while (cursor < content.size()) {
        if (content.substr(cursor).starts_with(kMathConfig.code_fence)) {
            const std::size_t search_start = cursor + kMathConfig.code_fence.size();
            const std::size_t closing_fence = content.find(kMathConfig.code_fence, search_start);
            const std::size_t segment_end =
                closing_fence == std::string_view::npos
                    ? content.size()
                    : closing_fence + kMathConfig.code_fence.size();
            segments.push_back(CodeSegment{content.substr(prose_start, cursor - prose_start), false});
            segments.push_back(CodeSegment{content.substr(cursor, segment_end - cursor), true});
            cursor = segment_end;
            prose_start = segment_end;
        } else if (content[cursor] == '`') {
            const std::size_t delimiter_position = content.find_first_of("`\n", cursor + 1);
            if (delimiter_position != std::string_view::npos &&
                content[delimiter_position] == '`') {
                const std::size_t segment_end = delimiter_position + 1;
                segments.push_back(
                    CodeSegment{content.substr(prose_start, cursor - prose_start), false});
                segments.push_back(CodeSegment{content.substr(cursor, segment_end - cursor), true});
                cursor = segment_end;
                prose_start = segment_end;
            } else {
                ++cursor;
            }
        } else {
            ++cursor;
        }
    }

    segments.push_back(CodeSegment{content.substr(prose_start), false});
    return segments;
}

std::string format_inline_math(std::string_view inner_tex, bool unescape_backslashes) {
    const std::string normalized_tex =
        unescape_backslashes
            ? replace_all_occurrences(inner_tex, kMathConfig.double_backslash, "\\")
            : std::string(inner_tex);

    std::string joined_lines;
    joined_lines.reserve(normalized_tex.size());
    std::size_t line_start = 0;
    bool has_previous_line = false;

    while (line_start < normalized_tex.size()) {
        const std::size_t newline_position = normalized_tex.find('\n', line_start);
        std::string_view raw_line =
            newline_position == std::string_view::npos
                ? std::string_view(normalized_tex).substr(line_start)
                : std::string_view(normalized_tex).substr(line_start, newline_position - line_start);
        if (!raw_line.empty() && raw_line.back() == '\r') {
            raw_line.remove_suffix(1);
        }
        if (has_previous_line) {
            joined_lines.push_back(' ');
        }
        joined_lines.append(trim_whitespace(raw_line));
        has_previous_line = true;
        if (newline_position == std::string_view::npos) {
            break;
        }
        line_start = newline_position + 1;
    }

    const std::string_view trimmed_body = trim_whitespace(joined_lines);
    std::string formatted;
    formatted.reserve(trimmed_body.size() + 4);
    formatted.append(kMathConfig.double_dollar);
    formatted.append(trimmed_body);
    formatted.append(kMathConfig.double_dollar);
    return formatted;
}

bool has_tex_command(std::string_view cell_text) {
    if (cell_text.size() < 2) {
        return false;
    }
    for (std::size_t position = 0; position + 1 < cell_text.size(); ++position) {
        const char current_char = cell_text[position];
        const char next_char = cell_text[position + 1];
        if ((current_char == '\\' && is_ascii_alpha(next_char)) ||
            ((current_char == '^' || current_char == '_') && next_char == '{')) {
            return true;
        }
    }
    return false;
}

bool is_bare_tex_cell(std::string_view cell_text) {
    if (cell_text.empty() || cell_text.find(kMathConfig.double_dollar) != std::string_view::npos ||
        cell_text.find(kMathConfig.open_paren) != std::string_view::npos ||
        !has_tex_command(cell_text)) {
        return false;
    }

    std::string without_commands;
    without_commands.reserve(cell_text.size());
    std::size_t cursor = 0;
    while (cursor < cell_text.size()) {
        if (cell_text[cursor] == '\\') {
            std::size_t slash_end = cursor;
            while (slash_end < cell_text.size() && cell_text[slash_end] == '\\') {
                ++slash_end;
            }
            std::size_t command_end = slash_end;
            while (command_end < cell_text.size() && is_ascii_alpha(cell_text[command_end])) {
                ++command_end;
            }
            if (command_end > slash_end) {
                cursor = command_end;
                continue;
            }
        }
        without_commands.push_back(cell_text[cursor]);
        ++cursor;
    }

    std::string without_groups;
    without_groups.reserve(without_commands.size());
    std::string_view remaining = without_commands;
    while (true) {
        const std::size_t open_brace = remaining.find('{');
        if (open_brace == std::string_view::npos) {
            break;
        }
        const std::size_t close_offset = remaining.substr(open_brace).find('}');
        if (close_offset == std::string_view::npos) {
            break;
        }
        without_groups.append(remaining.substr(0, open_brace));
        remaining.remove_prefix(open_brace + close_offset + 1);
    }
    without_groups.append(remaining);

    std::size_t alphabetic_run = 0;
    for (const char character : without_groups) {
        alphabetic_run = is_ascii_alpha(character) ? alphabetic_run + 1 : 0;
        if (alphabetic_run >= kMathConfig.bare_tex_word_length_threshold) {
            return false;
        }
    }
    return true;
}

bool is_table_separator_row(std::string_view line) {
    const std::string_view trimmed_end = trim_trailing_whitespace(line);
    if (trimmed_end.size() <= 1 || trimmed_end.front() != '|') {
        return false;
    }
    for (std::size_t position = 1; position < trimmed_end.size(); ++position) {
        const char character = trimmed_end[position];
        if (character != ' ' && character != '\t' && character != ':' && character != '|' &&
            character != '-') {
            return false;
        }
    }
    return true;
}

std::vector<std::string_view> split_table_cells(std::string_view line) {
    std::vector<std::string_view> cells;
    std::size_t cell_start = 0;
    for (std::size_t position = 0; position < line.size(); ++position) {
        if (line[position] == '|' && (position == 0 || line[position - 1] != '\\')) {
            cells.push_back(line.substr(cell_start, position - cell_start));
            cell_start = position + 1;
        }
    }
    cells.push_back(line.substr(cell_start));
    return cells;
}

std::string rewrite_table_row_math(std::string_view line) {
    if (line.empty() || line.front() != '|' || is_table_separator_row(line)) {
        return std::string(line);
    }

    const std::vector<std::string_view> cells = split_table_cells(line);
    std::string rewritten_row;
    rewritten_row.reserve(line.size() + 16);

    for (std::size_t cell_index = 0; cell_index < cells.size(); ++cell_index) {
        if (cell_index > 0) {
            rewritten_row.push_back('|');
        }
        const std::string_view cell = cells[cell_index];
        const std::string_view trimmed_cell = trim_whitespace(cell);
        if (is_bare_tex_cell(trimmed_cell)) {
            const bool has_escaped_slashes =
                cell.find(kMathConfig.double_backslash) != std::string_view::npos;
            rewritten_row.push_back(' ');
            rewritten_row.append(format_inline_math(trimmed_cell, has_escaped_slashes));
            rewritten_row.push_back(' ');
        } else {
            rewritten_row.append(cell);
        }
    }

    return rewritten_row;
}

std::string rewrite_all_table_rows(std::string_view text) {
    std::string output;
    output.reserve(text.size());
    std::size_t line_start = 0;
    while (true) {
        const std::size_t newline_position = text.find('\n', line_start);
        if (newline_position == std::string_view::npos) {
            output.append(rewrite_table_row_math(text.substr(line_start)));
            break;
        }
        output.append(rewrite_table_row_math(text.substr(line_start, newline_position - line_start)));
        output.push_back('\n');
        line_start = newline_position + 1;
    }
    return output;
}

std::string escape_pandoc_subscripts(std::string_view text) {
    std::string output;
    output.reserve(text.size());
    for (std::size_t position = 0; position < text.size(); ++position) {
        if (text[position] == '_' && position + 1 < text.size() && text[position + 1] == '(' &&
            (position == 0 || text[position - 1] != '\\')) {
            output.push_back('\\');
        }
        output.push_back(text[position]);
    }
    return output;
}

std::string rewrite_display_brackets(std::string_view text) {
    std::string output;
    output.reserve(text.size());
    std::string_view remaining = text;

    while (true) {
        std::size_t line_start = 0;
        bool matched_block = false;

        while (true) {
            const std::string_view line_tail = remaining.substr(line_start);
            std::size_t indent_length = 0;
            while (indent_length < line_tail.size() &&
                   is_horizontal_blank(line_tail[indent_length])) {
                ++indent_length;
            }

            if (line_tail.substr(indent_length).starts_with(kMathConfig.open_bracket)) {
                const std::size_t math_start =
                    line_start + indent_length + kMathConfig.open_bracket.size();
                std::size_t search_cursor = math_start;

                while (true) {
                    const std::size_t close_position =
                        remaining.find(kMathConfig.close_bracket, search_cursor);
                    if (close_position == std::string_view::npos) {
                        break;
                    }
                    const std::size_t after_close =
                        close_position + kMathConfig.close_bracket.size();
                    std::size_t trailing_blanks = 0;
                    while (after_close + trailing_blanks < remaining.size() &&
                           is_horizontal_blank(remaining[after_close + trailing_blanks])) {
                        ++trailing_blanks;
                    }
                    std::size_t line_end = after_close + trailing_blanks;
                    if (line_end < remaining.size() && remaining[line_end] == '\r' &&
                        line_end + 1 < remaining.size() && remaining[line_end + 1] == '\n') {
                        ++line_end;
                    }

                    if (close_position > math_start &&
                        (line_end == remaining.size() || remaining[line_end] == '\n')) {
                        output.append(remaining.substr(0, line_start));
                        output.append("\n$$\n");
                        output.append(trim_whitespace(
                            remaining.substr(math_start, close_position - math_start)));
                        output.append("\n$$\n");
                        remaining.remove_prefix(line_end);
                        matched_block = true;
                        break;
                    }
                    search_cursor = after_close;
                }

                if (matched_block) {
                    break;
                }
            }

            const std::size_t next_newline = remaining.find('\n', line_start);
            if (next_newline == std::string_view::npos) {
                break;
            }
            line_start = next_newline + 1;
        }

        if (!matched_block) {
            break;
        }
    }

    output.append(remaining);
    return output;
}

std::string rewrite_inline_parens(std::string_view text) {
    std::string output;
    output.reserve(text.size());
    std::size_t cursor = 0;

    while (cursor < text.size()) {
        const std::string_view remaining = text.substr(cursor);

        if (remaining.starts_with(kMathConfig.escaped_open_paren)) {
            const std::size_t open_size = kMathConfig.escaped_open_paren.size();
            const std::size_t close_offset =
                remaining.substr(open_size).find(kMathConfig.escaped_close_paren);
            if (close_offset != std::string_view::npos && close_offset > 0) {
                output.append(format_inline_math(remaining.substr(open_size, close_offset), true));
                cursor += open_size + close_offset + kMathConfig.escaped_close_paren.size();
                continue;
            }
        } else if (remaining.starts_with(kMathConfig.open_paren)) {
            const std::size_t open_size = kMathConfig.open_paren.size();
            const std::size_t close_offset =
                remaining.substr(open_size).find(kMathConfig.close_paren);
            if (close_offset != std::string_view::npos && close_offset > 0) {
                output.append(format_inline_math(remaining.substr(open_size, close_offset), false));
                cursor += open_size + close_offset + kMathConfig.close_paren.size();
                continue;
            }
        }

        output.push_back(text[cursor]);
        ++cursor;
    }

    return output;
}

std::string rewrite_single_dollars(std::string_view text) {
    std::string output;
    output.reserve(text.size());
    std::size_t copied_offset = 0;
    std::size_t cursor = 0;

    while (cursor < text.size()) {
        if (text[cursor] == '\\') {
            cursor += 2;
            continue;
        }
        if (text[cursor] == '$' && cursor + 1 < text.size() && text[cursor + 1] == '$') {
            const std::size_t closing_double = text.find(kMathConfig.double_dollar, cursor + 2);
            cursor = closing_double == std::string_view::npos
                         ? text.size()
                         : closing_double + kMathConfig.double_dollar.size();
            continue;
        }
        if (text[cursor] == '$') {
            const std::size_t open_position = cursor;
            std::optional<std::size_t> close_position;

            if (open_position + 1 < text.size() &&
                !is_ascii_whitespace(text[open_position + 1])) {
                std::size_t scan_position = open_position + 1;
                while (scan_position < text.size() && text[scan_position] != '\n') {
                    if (text[scan_position] == '\\') {
                        scan_position += 2;
                        continue;
                    }
                    if (text[scan_position] == '$' &&
                        !is_ascii_whitespace(text[scan_position - 1]) &&
                        !(scan_position + 1 < text.size() &&
                          is_ascii_digit(text[scan_position + 1]))) {
                        close_position = scan_position;
                        break;
                    }
                    ++scan_position;
                }
            }

            if (close_position.has_value()) {
                output.append(text.substr(copied_offset, open_position - copied_offset));
                output.append(kMathConfig.double_dollar);
                output.append(
                    text.substr(open_position + 1, *close_position - (open_position + 1)));
                output.append(kMathConfig.double_dollar);
                cursor = *close_position + 1;
                copied_offset = cursor;
            } else {
                ++cursor;
            }
            continue;
        }
        ++cursor;
    }

    output.append(text.substr(copied_offset));
    return output;
}

}  // namespace

std::string prepare_math(std::string_view markdown_content) {
    const std::vector<CodeSegment> segments = split_code_segments(markdown_content);
    std::string output;
    output.reserve(markdown_content.size());

    for (const CodeSegment& segment : segments) {
        if (segment.is_code) {
            output.append(segment.text);
            continue;
        }
        const std::string escaped_subscripts = escape_pandoc_subscripts(segment.text);
        const std::string with_display_blocks = rewrite_display_brackets(escaped_subscripts);
        const std::string with_table_math = rewrite_all_table_rows(with_display_blocks);
        const std::string with_single_dollars = rewrite_single_dollars(with_table_math);
        output.append(rewrite_inline_parens(with_single_dollars));
    }

    return output;
}

}  // namespace cowriter::math
