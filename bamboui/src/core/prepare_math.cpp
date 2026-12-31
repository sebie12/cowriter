#include "core/prepare_math.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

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
    std::string_view pandoc_subscript_marker = "_(";
    std::string_view double_dollar = "$$";
    std::string_view double_backslash = "\\\\";
    std::string_view math_trigger_chars = "\\$_^";
    std::string_view table_tex_trigger_chars = "\\^_";
    std::size_t bare_tex_word_length_threshold = 3;
};

inline constexpr MathRewriteConfig kMathConfig{};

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

bool has_any_math_trigger(std::string_view text) {
    return text.find_first_of(kMathConfig.math_trigger_chars) != std::string_view::npos;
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

void append_inline_math(
    std::string_view inner_tex,
    bool unescape_backslashes,
    std::string& output) {
    const bool has_newline = inner_tex.find('\n') != std::string_view::npos;
    if (!unescape_backslashes && !has_newline) {
        const std::string_view trimmed_body = trim_whitespace(inner_tex);
        output.append(kMathConfig.double_dollar);
        output.append(trimmed_body);
        output.append(kMathConfig.double_dollar);
        return;
    }

    std::string unescaped_storage;
    std::string_view source_tex = inner_tex;
    if (unescape_backslashes && inner_tex.find(kMathConfig.double_backslash) != std::string_view::npos) {
        unescaped_storage = replace_all_occurrences(inner_tex, kMathConfig.double_backslash, "\\");
        source_tex = unescaped_storage;
    }

    if (!has_newline) {
        const std::string_view trimmed_body = trim_whitespace(source_tex);
        output.append(kMathConfig.double_dollar);
        output.append(trimmed_body);
        output.append(kMathConfig.double_dollar);
        return;
    }

    std::string joined_lines;
    joined_lines.reserve(source_tex.size());
    std::size_t line_start = 0;
    bool has_previous_line = false;

    while (line_start < source_tex.size()) {
        const std::size_t newline_position = source_tex.find('\n', line_start);
        std::string_view raw_line =
            newline_position == std::string_view::npos
                ? source_tex.substr(line_start)
                : source_tex.substr(line_start, newline_position - line_start);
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
    output.append(kMathConfig.double_dollar);
    output.append(trimmed_body);
    output.append(kMathConfig.double_dollar);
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

// Single-pass zero-allocation check matching desktop/src/prepare_math.rs:
// ignores `\+[A-Za-z]+` commands and `{...}` groups, then rejects runs of >= 3 ASCII letters.
bool is_bare_tex_cell(std::string_view cell_text) {
    if (cell_text.empty() || cell_text.find(kMathConfig.double_dollar) != std::string_view::npos ||
        cell_text.find(kMathConfig.open_paren) != std::string_view::npos ||
        !has_tex_command(cell_text)) {
        return false;
    }

    std::size_t alphabetic_run = 0;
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
        if (cell_text[cursor] == '{') {
            const std::size_t close_brace = cell_text.find('}', cursor + 1);
            if (close_brace != std::string_view::npos) {
                cursor = close_brace + 1;
                continue;
            }
        }
        alphabetic_run = is_ascii_alpha(cell_text[cursor]) ? alphabetic_run + 1 : 0;
        if (alphabetic_run >= kMathConfig.bare_tex_word_length_threshold) {
            return false;
        }
        ++cursor;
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

std::optional<std::string> rewrite_table_row_math(std::string_view line) {
    if (line.empty() || line.front() != '|' ||
        line.find_first_of(kMathConfig.table_tex_trigger_chars) == std::string_view::npos ||
        is_table_separator_row(line)) {
        return std::nullopt;
    }

    std::string rewritten_row;
    bool changed = false;
    std::size_t cell_start = 0;

    auto process_cell = [&](std::size_t cell_end, bool trailing_pipe) {
        const std::string_view cell = line.substr(cell_start, cell_end - cell_start);
        const std::string_view trimmed_cell = trim_whitespace(cell);
        if (is_bare_tex_cell(trimmed_cell)) {
            if (!changed) {
                rewritten_row.reserve(line.size() + 16);
                rewritten_row.append(line.substr(0, cell_start));
                changed = true;
            }
            const bool has_escaped_slashes =
                cell.find(kMathConfig.double_backslash) != std::string_view::npos;
            rewritten_row.push_back(' ');
            append_inline_math(trimmed_cell, has_escaped_slashes, rewritten_row);
            rewritten_row.push_back(' ');
            if (trailing_pipe) {
                rewritten_row.push_back('|');
            }
        } else if (changed) {
            rewritten_row.append(cell);
            if (trailing_pipe) {
                rewritten_row.push_back('|');
            }
        }
    };

    for (std::size_t position = 0; position < line.size(); ++position) {
        if (line[position] == '|' && (position == 0 || line[position - 1] != '\\')) {
            process_cell(position, true);
            cell_start = position + 1;
        }
    }
    process_cell(line.size(), false);

    if (!changed) {
        return std::nullopt;
    }
    return rewritten_row;
}

std::optional<std::string> rewrite_all_table_rows(std::string_view text) {
    if (text.find('|') == std::string_view::npos ||
        text.find_first_of(kMathConfig.table_tex_trigger_chars) == std::string_view::npos) {
        return std::nullopt;
    }

    std::string output;
    bool changed = false;
    std::size_t line_start = 0;

    while (true) {
        const std::size_t newline_position = text.find('\n', line_start);
        const bool has_newline = newline_position != std::string_view::npos;
        const std::string_view line =
            has_newline ? text.substr(line_start, newline_position - line_start)
                        : text.substr(line_start);

        if (auto rewritten_line = rewrite_table_row_math(line); rewritten_line.has_value()) {
            if (!changed) {
                output.reserve(text.size() + 16);
                output.append(text.substr(0, line_start));
                changed = true;
            }
            output.append(*rewritten_line);
        } else if (changed) {
            output.append(line);
        }

        if (!has_newline) {
            break;
        }
        if (changed) {
            output.push_back('\n');
        }
        line_start = newline_position + 1;
    }

    if (!changed) {
        return std::nullopt;
    }
    return output;
}

std::optional<std::string> escape_pandoc_subscripts(std::string_view text) {
    std::size_t search_position = text.find(kMathConfig.pandoc_subscript_marker);
    if (search_position == std::string_view::npos) {
        return std::nullopt;
    }

    std::string output;
    std::size_t copied_offset = 0;
    bool changed = false;

    while (search_position != std::string_view::npos) {
        if (search_position == 0 || text[search_position - 1] != '\\') {
            if (!changed) {
                output.reserve(text.size() + 8);
                changed = true;
            }
            output.append(text.substr(copied_offset, search_position - copied_offset));
            output.push_back('\\');
            copied_offset = search_position;
        }
        search_position = text.find(kMathConfig.pandoc_subscript_marker, search_position + 2);
    }

    if (!changed) {
        return std::nullopt;
    }
    output.append(text.substr(copied_offset));
    return output;
}

std::optional<std::string> rewrite_display_brackets(std::string_view text) {
    if (text.find(kMathConfig.open_bracket) == std::string_view::npos) {
        return std::nullopt;
    }

    std::string output;
    bool changed = false;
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
                        if (!changed) {
                            output.reserve(text.size() + 16);
                            changed = true;
                        }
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

    if (!changed) {
        return std::nullopt;
    }
    output.append(remaining);
    return output;
}

std::optional<std::string> rewrite_single_dollars(std::string_view text) {
    if (text.find('$') == std::string_view::npos) {
        return std::nullopt;
    }

    std::string output;
    std::size_t copied_offset = 0;
    std::size_t cursor = 0;
    bool changed = false;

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
                if (!changed) {
                    output.reserve(text.size() + 16);
                    changed = true;
                }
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

    if (!changed) {
        return std::nullopt;
    }
    output.append(text.substr(copied_offset));
    return output;
}

void append_with_inline_parens(std::string_view text, std::string& output) {
    if (text.find(kMathConfig.open_paren) == std::string_view::npos) {
        output.append(text);
        return;
    }

    std::size_t copied_offset = 0;
    std::size_t cursor = 0;

    while (cursor < text.size()) {
        const std::size_t candidate_position = text.find('\\', cursor);
        if (candidate_position == std::string_view::npos) {
            break;
        }

        const std::string_view remaining = text.substr(candidate_position);
        if (remaining.starts_with(kMathConfig.escaped_open_paren)) {
            const std::size_t open_size = kMathConfig.escaped_open_paren.size();
            const std::size_t close_offset =
                remaining.substr(open_size).find(kMathConfig.escaped_close_paren);
            if (close_offset != std::string_view::npos && close_offset > 0) {
                output.append(text.substr(copied_offset, candidate_position - copied_offset));
                append_inline_math(remaining.substr(open_size, close_offset), true, output);
                cursor = candidate_position + open_size + close_offset +
                         kMathConfig.escaped_close_paren.size();
                copied_offset = cursor;
                continue;
            }
        } else if (remaining.starts_with(kMathConfig.open_paren)) {
            const std::size_t open_size = kMathConfig.open_paren.size();
            const std::size_t close_offset =
                remaining.substr(open_size).find(kMathConfig.close_paren);
            if (close_offset != std::string_view::npos && close_offset > 0) {
                output.append(text.substr(copied_offset, candidate_position - copied_offset));
                append_inline_math(remaining.substr(open_size, close_offset), false, output);
                cursor = candidate_position + open_size + close_offset +
                         kMathConfig.close_paren.size();
                copied_offset = cursor;
                continue;
            }
        }

        cursor = candidate_position + 1;
    }

    output.append(text.substr(copied_offset));
}

void apply_stage_if_changed(
    std::optional<std::string> rewritten,
    std::string& stage_buffer,
    std::string_view& current_view) {
    if (rewritten.has_value()) {
        stage_buffer = std::move(*rewritten);
        current_view = stage_buffer;
    }
}

void append_prepared_prose(std::string_view prose_segment, std::string& output) {
    if (prose_segment.empty()) {
        return;
    }
    if (!has_any_math_trigger(prose_segment)) {
        output.append(prose_segment);
        return;
    }

    std::string stage_buffer;
    std::string_view current_view = prose_segment;

    apply_stage_if_changed(escape_pandoc_subscripts(current_view), stage_buffer, current_view);
    apply_stage_if_changed(rewrite_display_brackets(current_view), stage_buffer, current_view);
    apply_stage_if_changed(rewrite_all_table_rows(current_view), stage_buffer, current_view);
    apply_stage_if_changed(rewrite_single_dollars(current_view), stage_buffer, current_view);
    append_with_inline_parens(current_view, output);
}

}  // namespace

std::string prepare_math(std::string_view markdown_content) {
    if (!has_any_math_trigger(markdown_content)) {
        return std::string(markdown_content);
    }

    std::string output;
    output.reserve(markdown_content.size());

    if (markdown_content.find('`') == std::string_view::npos) {
        append_prepared_prose(markdown_content, output);
        return output;
    }

    std::size_t prose_start = 0;
    std::size_t cursor = 0;

    while (cursor < markdown_content.size()) {
        const std::size_t backtick_position = markdown_content.find('`', cursor);
        if (backtick_position == std::string_view::npos) {
            break;
        }

        if (markdown_content.substr(backtick_position).starts_with(kMathConfig.code_fence)) {
            const std::size_t search_start = backtick_position + kMathConfig.code_fence.size();
            const std::size_t closing_fence =
                markdown_content.find(kMathConfig.code_fence, search_start);
            const std::size_t segment_end =
                closing_fence == std::string_view::npos
                    ? markdown_content.size()
                    : closing_fence + kMathConfig.code_fence.size();
            append_prepared_prose(
                markdown_content.substr(prose_start, backtick_position - prose_start), output);
            output.append(markdown_content.substr(backtick_position, segment_end - backtick_position));
            cursor = segment_end;
            prose_start = segment_end;
            continue;
        }

        const std::size_t delimiter_position =
            markdown_content.find_first_of("`\n", backtick_position + 1);
        if (delimiter_position != std::string_view::npos &&
            markdown_content[delimiter_position] == '`') {
            const std::size_t segment_end = delimiter_position + 1;
            append_prepared_prose(
                markdown_content.substr(prose_start, backtick_position - prose_start), output);
            output.append(markdown_content.substr(backtick_position, segment_end - backtick_position));
            cursor = segment_end;
            prose_start = segment_end;
        } else {
            cursor = backtick_position + 1;
        }
    }

    append_prepared_prose(markdown_content.substr(prose_start), output);
    return output;
}

}  // namespace cowriter::math
