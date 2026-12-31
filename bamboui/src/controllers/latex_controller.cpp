#include "controllers/latex_controller.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

#include "core/text_utils.hpp"

namespace cowriter {

namespace {

struct LatexParserRules {
    std::array<std::string_view, 7> ignored_directories = {
        ".git",
        "build",
        "node_modules",
        "target",
        ".venv",
        "__pycache__",
        "dist",
    };
    std::array<std::string_view, 3> ignored_bib_entry_types = {
        "comment",
        "string",
        "preamble",
    };
    std::array<std::string_view, 9> heading_formatting_commands = {
        "textbf",
        "textit",
        "emph",
        "texttt",
        "textrm",
        "textsc",
        "underline",
        "text",
        "mathrm",
    };
    std::array<std::string_view, 6> section_structural_commands = {
        "section",
        "subsection",
        "subsubsection",
        "label",
        "begin",
        "end",
    };
};

inline constexpr LatexParserRules kLatexParserRules{};

inline constexpr std::size_t kMaxBuildLogBytes = 2U * 1024U * 1024U;
inline constexpr std::array<std::string_view, 3> kSupportedCompilers = {
    "latexmk",
    "pdflatex",
    "tectonic",
};

struct DelimitedSpan {
    std::size_t content_start = 0;
    std::size_t content_end = 0;
    std::size_t next_offset = 0;
};

struct MainTexCandidate {
    std::string relative_path;
    bool has_begin_document = false;
    std::uintmax_t file_size = 0;
    std::size_t directory_depth = 0;
};

struct SectionByteSpan {
    std::size_t start_offset = 0;
    std::size_t end_offset = 0;
};

struct ParsedSectionsDetail {
    std::vector<LatexSectionEntry> sections;
    std::vector<LatexLabelEntry> labels;
    std::size_t body_start_offset = 0;
    bool has_unclosed_command = false;
    std::vector<SectionByteSpan> section_command_ranges;
    std::vector<SectionByteSpan> multiline_structural_ranges;
};

bool is_ascii_alpha(char character) {
    return std::isalpha(static_cast<unsigned char>(character)) != 0;
}

bool is_ascii_alnum(char character) {
    return std::isalnum(static_cast<unsigned char>(character)) != 0;
}

bool is_ascii_digit(char character) {
    return std::isdigit(static_cast<unsigned char>(character)) != 0;
}

std::size_t utf8_codepoint_length(std::string_view text, std::size_t byte_offset) {
    if (byte_offset >= text.size()) {
        return 0;
    }
    const unsigned char leading_byte = static_cast<unsigned char>(text[byte_offset]);
    std::size_t expected_length = 1;
    if ((leading_byte & 0x80u) == 0x00u) {
        expected_length = 1;
    } else if ((leading_byte & 0xE0u) == 0xC0u) {
        expected_length = 2;
    } else if ((leading_byte & 0xF0u) == 0xE0u) {
        expected_length = 3;
    } else if ((leading_byte & 0xF8u) == 0xF0u) {
        expected_length = 4;
    }
    return std::min(expected_length, text.size() - byte_offset);
}

std::size_t skip_whitespace_and_comments(std::string_view latex_source, std::size_t cursor_offset) {
    while (cursor_offset < latex_source.size()) {
        const char current_char = latex_source[cursor_offset];
        if (TextUtils::is_ascii_whitespace(current_char)) {
            ++cursor_offset;
        } else if (current_char == '%') {
            while (cursor_offset < latex_source.size() && latex_source[cursor_offset] != '\n') {
                ++cursor_offset;
            }
        } else {
            break;
        }
    }
    return cursor_offset;
}

std::optional<DelimitedSpan> parse_delimited_argument(
    std::string_view latex_source,
    std::size_t start_offset,
    char open_delimiter,
    char close_delimiter) {
    if (start_offset >= latex_source.size() || latex_source[start_offset] != open_delimiter) {
        return std::nullopt;
    }

    std::size_t delimiter_depth = 0;
    std::size_t brace_depth = 0;
    std::size_t scan_offset = start_offset;

    while (scan_offset < latex_source.size()) {
        const char current_char = latex_source[scan_offset];
        if (current_char == '\\') {
            if (scan_offset + 1 < latex_source.size() && latex_source[scan_offset + 1] != '\n') {
                scan_offset += 2;
            } else {
                ++scan_offset;
            }
            continue;
        }
        if (current_char == '%') {
            while (scan_offset < latex_source.size() && latex_source[scan_offset] != '\n') {
                ++scan_offset;
            }
            continue;
        }

        if (open_delimiter != '{' && current_char == '{') {
            ++brace_depth;
        } else if (open_delimiter != '{' && current_char == '}' && brace_depth > 0) {
            --brace_depth;
        } else if (brace_depth == 0 && current_char == open_delimiter) {
            ++delimiter_depth;
        } else if (brace_depth == 0 && current_char == close_delimiter) {
            --delimiter_depth;
            if (delimiter_depth == 0) {
                return DelimitedSpan{
                    .content_start = start_offset + 1,
                    .content_end = scan_offset,
                    .next_offset = scan_offset + 1,
                };
            }
        }
        ++scan_offset;
    }

    return std::nullopt;
}

std::optional<int> section_level_for_command(std::string_view command_name) {
    if (command_name == "section") {
        return kLatexWorkspaceConfig.section_level;
    }
    if (command_name == "subsection") {
        return kLatexWorkspaceConfig.subsection_level;
    }
    if (command_name == "subsubsection") {
        return kLatexWorkspaceConfig.subsubsection_level;
    }
    return std::nullopt;
}

bool is_heading_formatting_command(std::string_view command_name) {
    return std::any_of(
        kLatexParserRules.heading_formatting_commands.begin(),
        kLatexParserRules.heading_formatting_commands.end(),
        [command_name](std::string_view known_command) { return known_command == command_name; });
}

bool is_section_structural_command(std::string_view command_name) {
    return std::any_of(
        kLatexParserRules.section_structural_commands.begin(),
        kLatexParserRules.section_structural_commands.end(),
        [command_name](std::string_view structural_command) {
            return structural_command == command_name;
        });
}

bool span_contains_newline(std::string_view text, std::size_t start_offset, std::size_t end_offset) {
    const std::size_t clamped_end = std::min(end_offset, text.size());
    if (start_offset >= clamped_end) {
        return false;
    }
    return text.substr(start_offset, clamped_end - start_offset).find('\n') != std::string_view::npos;
}

std::size_t count_newlines_in_span(std::string_view text) {
    return static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n'));
}

std::string clean_heading_title(std::string_view raw_title) {
    std::string cleaned;
    cleaned.reserve(raw_title.size());
    std::size_t scan_offset = 0;

    while (scan_offset < raw_title.size()) {
        const char current_char = raw_title[scan_offset];
        if (current_char == '%') {
            while (scan_offset < raw_title.size() && raw_title[scan_offset] != '\n') {
                ++scan_offset;
            }
            cleaned.push_back(' ');
            continue;
        }
        if (current_char == '\\') {
            if (scan_offset + 1 < raw_title.size() && raw_title[scan_offset + 1] == '\\') {
                cleaned.push_back(' ');
                scan_offset += 2;
                continue;
            }
            if (scan_offset + 1 < raw_title.size() && !is_ascii_alpha(raw_title[scan_offset + 1])) {
                const char escaped_char = raw_title[scan_offset + 1];
                if (escaped_char == '%' || escaped_char == '&' || escaped_char == '_' ||
                    escaped_char == '#' || escaped_char == '$' || escaped_char == '{' ||
                    escaped_char == '}') {
                    cleaned.push_back(escaped_char);
                } else {
                    cleaned.push_back(' ');
                }
                scan_offset += 2;
                continue;
            }

            const std::size_t name_start = scan_offset + 1;
            std::size_t name_end = name_start;
            while (name_end < raw_title.size() && is_ascii_alpha(raw_title[name_end])) {
                ++name_end;
            }
            const std::string_view command_name = raw_title.substr(name_start, name_end - name_start);
            scan_offset = name_end;
            while (scan_offset < raw_title.size() && raw_title[scan_offset] == ' ') {
                ++scan_offset;
            }
            if (is_heading_formatting_command(command_name)) {
                continue;
            }
            if (scan_offset < raw_title.size() && raw_title[scan_offset] == '{') {
                continue;
            }
            if (command_name == "LaTeX") {
                cleaned.append("LaTeX");
            } else if (command_name == "TeX") {
                cleaned.append("TeX");
            } else {
                cleaned.push_back(' ');
            }
            continue;
        }
        if (current_char == '{' || current_char == '}') {
            ++scan_offset;
            continue;
        }
        if (current_char == '~' || TextUtils::is_ascii_whitespace(current_char)) {
            cleaned.push_back(' ');
            ++scan_offset;
            continue;
        }
        cleaned.push_back(current_char);
        ++scan_offset;
    }

    return TextUtils::collapse_whitespace(cleaned);
}

std::size_t find_document_body_start(std::string_view latex_source) {
    std::size_t scan_offset = 0;
    bool in_comment = false;

    while (scan_offset < latex_source.size()) {
        const char current_char = latex_source[scan_offset];
        if (in_comment) {
            if (current_char == '\n') {
                in_comment = false;
            }
            ++scan_offset;
            continue;
        }
        if (current_char == '%') {
            in_comment = true;
            ++scan_offset;
            continue;
        }
        if (current_char == '\\') {
            const std::size_t name_start = scan_offset + 1;
            if (name_start < latex_source.size() && is_ascii_alpha(latex_source[name_start])) {
                std::size_t name_end = name_start;
                while (name_end < latex_source.size() && is_ascii_alpha(latex_source[name_end])) {
                    ++name_end;
                }
                const std::string_view command_name =
                    latex_source.substr(name_start, name_end - name_start);
                if (command_name == "begin") {
                    const std::size_t brace_offset =
                        skip_whitespace_and_comments(latex_source, name_end);
                    const auto argument_span =
                        parse_delimited_argument(latex_source, brace_offset, '{', '}');
                    if (argument_span.has_value()) {
                        const std::string environment_name = TextUtils::collapse_whitespace(
                            latex_source.substr(
                                argument_span->content_start,
                                argument_span->content_end - argument_span->content_start));
                        if (environment_name == "document") {
                            return argument_span->next_offset;
                        }
                    }
                }
                scan_offset = name_end;
                continue;
            }
            if (scan_offset + 1 < latex_source.size() && latex_source[scan_offset + 1] != '\n') {
                scan_offset += 2;
            } else {
                ++scan_offset;
            }
            continue;
        }
        ++scan_offset;
    }

    return 0;
}

std::size_t line_number_at_offset(
    std::string_view source_text,
    std::size_t target_offset,
    std::size_t& tracked_offset,
    std::size_t& tracked_line) {
    const std::size_t clamped_target = std::min(target_offset, source_text.size());
    while (tracked_offset < clamped_target) {
        if (source_text[tracked_offset] == '\n') {
            ++tracked_line;
        }
        ++tracked_offset;
    }
    return tracked_line;
}

ParsedSectionsDetail parse_sections_detailed(std::string_view latex_source) {
    ParsedSectionsDetail detail;
    detail.body_start_offset = find_document_body_start(latex_source);

    std::size_t scan_offset = detail.body_start_offset;
    std::size_t tracked_offset = 0;
    std::size_t tracked_line = 1;
    bool in_comment = false;
    std::size_t nested_environment_depth = 0;
    std::size_t last_section_environment_depth = 0;

    while (scan_offset < latex_source.size()) {
        const char current_char = latex_source[scan_offset];
        if (in_comment) {
            if (current_char == '\n') {
                in_comment = false;
            }
            ++scan_offset;
            continue;
        }
        if (current_char == '%') {
            in_comment = true;
            ++scan_offset;
            continue;
        }
        if (current_char != '\\') {
            ++scan_offset;
            continue;
        }

        const std::size_t command_start = scan_offset;
        const std::size_t name_start = scan_offset + 1;
        if (name_start >= latex_source.size() || !is_ascii_alpha(latex_source[name_start])) {
            if (name_start < latex_source.size() && latex_source[name_start] != '\n') {
                scan_offset += 2;
            } else {
                ++scan_offset;
            }
            continue;
        }

        std::size_t name_end = name_start;
        while (name_end < latex_source.size() && is_ascii_alpha(latex_source[name_end])) {
            ++name_end;
        }
        const std::string_view command_name =
            latex_source.substr(name_start, name_end - name_start);

        if (command_name == "begin" || command_name == "end") {
            const std::size_t brace_offset = skip_whitespace_and_comments(latex_source, name_end);
            const auto argument_span =
                parse_delimited_argument(latex_source, brace_offset, '{', '}');
            if (argument_span.has_value()) {
                if (span_contains_newline(latex_source, command_start, argument_span->next_offset)) {
                    detail.multiline_structural_ranges.push_back(SectionByteSpan{
                        .start_offset = command_start,
                        .end_offset = argument_span->next_offset,
                    });
                }
                const std::string environment_name = TextUtils::collapse_whitespace(
                    latex_source.substr(
                        argument_span->content_start,
                        argument_span->content_end - argument_span->content_start));
                if (environment_name != "document") {
                    if (command_name == "begin") {
                        ++nested_environment_depth;
                    } else if (nested_environment_depth > 0) {
                        --nested_environment_depth;
                    }
                }
                scan_offset = argument_span->next_offset;
                continue;
            }
            detail.has_unclosed_command = true;
            scan_offset = name_end;
            continue;
        }

        if (command_name == "label") {
            const std::size_t brace_offset = skip_whitespace_and_comments(latex_source, name_end);
            const auto argument_span =
                parse_delimited_argument(latex_source, brace_offset, '{', '}');
            if (argument_span.has_value()) {
                if (span_contains_newline(latex_source, command_start, argument_span->next_offset)) {
                    detail.multiline_structural_ranges.push_back(SectionByteSpan{
                        .start_offset = command_start,
                        .end_offset = argument_span->next_offset,
                    });
                }
                const std::string label_key = TextUtils::collapse_whitespace(
                    latex_source.substr(
                        argument_span->content_start,
                        argument_span->content_end - argument_span->content_start));
                if (!label_key.empty()) {
                    const std::size_t label_line = line_number_at_offset(
                        latex_source, command_start, tracked_offset, tracked_line);
                    std::optional<std::string> context_title;
                    if (!detail.sections.empty()) {
                        context_title = detail.sections.back().title;
                    }
                    const bool already_recorded = std::any_of(
                        detail.labels.begin(),
                        detail.labels.end(),
                        [&label_key](const LatexLabelEntry& existing) {
                            return existing.label == label_key;
                        });
                    if (!already_recorded) {
                        detail.labels.push_back(LatexLabelEntry{
                            .label = label_key,
                            .context_title = std::move(context_title),
                            .line_number = label_line,
                        });
                    }
                    if (!detail.sections.empty() &&
                        !detail.sections.back().label.has_value() &&
                        nested_environment_depth == last_section_environment_depth) {
                        detail.sections.back().label = label_key;
                    }
                }
                scan_offset = argument_span->next_offset;
                continue;
            }
            detail.has_unclosed_command = true;
            scan_offset = name_end;
            continue;
        }

        const auto section_level = section_level_for_command(command_name);
        if (section_level.has_value()) {
            std::size_t cursor_offset = name_end;
            if (cursor_offset < latex_source.size() && latex_source[cursor_offset] == '*') {
                ++cursor_offset;
            }
            cursor_offset = skip_whitespace_and_comments(latex_source, cursor_offset);

            if (cursor_offset < latex_source.size() && latex_source[cursor_offset] == '[') {
                const auto optional_title_span =
                    parse_delimited_argument(latex_source, cursor_offset, '[', ']');
                if (optional_title_span.has_value()) {
                    cursor_offset =
                        skip_whitespace_and_comments(latex_source, optional_title_span->next_offset);
                } else {
                    detail.has_unclosed_command = true;
                }
            }

            const auto title_span =
                parse_delimited_argument(latex_source, cursor_offset, '{', '}');
            if (title_span.has_value()) {
                if (span_contains_newline(latex_source, command_start, title_span->next_offset)) {
                    detail.multiline_structural_ranges.push_back(SectionByteSpan{
                        .start_offset = command_start,
                        .end_offset = title_span->next_offset,
                    });
                }
                const std::string cleaned_title = clean_heading_title(
                    latex_source.substr(
                        title_span->content_start,
                        title_span->content_end - title_span->content_start));
                if (!cleaned_title.empty()) {
                    const std::size_t heading_line = line_number_at_offset(
                        latex_source, command_start, tracked_offset, tracked_line);
                    detail.sections.push_back(LatexSectionEntry{
                        .level = *section_level,
                        .title = cleaned_title,
                        .label = std::nullopt,
                        .line_number = heading_line,
                    });
                    detail.section_command_ranges.push_back(SectionByteSpan{
                        .start_offset = command_start,
                        .end_offset = title_span->next_offset,
                    });
                    last_section_environment_depth = nested_environment_depth;
                }
                scan_offset = title_span->next_offset;
                continue;
            }
            detail.has_unclosed_command = true;
        }

        scan_offset = name_end;
    }

    return detail;
}

bool single_line_may_affect_sections(std::string_view line_text) {
    int brace_balance = 0;
    int bracket_balance = 0;
    std::size_t scan_offset = 0;

    while (scan_offset < line_text.size()) {
        const char current_char = line_text[scan_offset];
        if (current_char == '%') {
            break;
        }
        if (current_char == '\\') {
            if (scan_offset + 1 >= line_text.size()) {
                return true;
            }
            const char next_char = line_text[scan_offset + 1];
            if (is_ascii_alpha(next_char)) {
                std::size_t name_end = scan_offset + 1;
                while (name_end < line_text.size() && is_ascii_alpha(line_text[name_end])) {
                    ++name_end;
                }
                const std::string_view command_name =
                    line_text.substr(scan_offset + 1, name_end - (scan_offset + 1));
                if (is_section_structural_command(command_name)) {
                    return true;
                }
                scan_offset = name_end;
                continue;
            }
            scan_offset += 2;
            continue;
        }
        if (current_char == '{') {
            ++brace_balance;
        } else if (current_char == '}') {
            --brace_balance;
            if (brace_balance < 0) {
                return true;
            }
        } else if (current_char == '[') {
            ++bracket_balance;
        } else if (current_char == ']') {
            --bracket_balance;
            if (bracket_balance < 0) {
                return true;
            }
        }
        ++scan_offset;
    }

    return brace_balance != 0 || bracket_balance != 0;
}

bool text_lines_may_affect_sections(std::string_view lines_span) {
    std::size_t line_start = 0;
    while (line_start <= lines_span.size()) {
        const std::size_t newline_offset = lines_span.find('\n', line_start);
        const std::size_t line_end =
            (newline_offset == std::string_view::npos) ? lines_span.size() : newline_offset;
        if (single_line_may_affect_sections(lines_span.substr(line_start, line_end - line_start))) {
            return true;
        }
        if (newline_offset == std::string_view::npos) {
            break;
        }
        line_start = newline_offset + 1;
    }
    return false;
}

std::size_t find_enclosing_line_start(std::string_view source_text, std::size_t offset) {
    std::size_t line_start = std::min(offset, source_text.size());
    while (line_start > 0 && source_text[line_start - 1] != '\n') {
        --line_start;
    }
    return line_start;
}

std::size_t find_enclosing_line_end(std::string_view source_text, std::size_t offset) {
    std::size_t line_end = std::min(offset, source_text.size());
    while (line_end < source_text.size() && source_text[line_end] != '\n') {
        ++line_end;
    }
    return line_end;
}

std::size_t apply_signed_delta(std::size_t base_value, std::ptrdiff_t signed_delta) {
    if (signed_delta >= 0) {
        return base_value + static_cast<std::size_t>(signed_delta);
    }
    const std::size_t negative_magnitude = static_cast<std::size_t>(-signed_delta);
    return (base_value >= negative_magnitude) ? (base_value - negative_magnitude) : 0;
}

bool is_ignored_bib_entry_type(std::string_view entry_type_lower) {
    return std::any_of(
        kLatexParserRules.ignored_bib_entry_types.begin(),
        kLatexParserRules.ignored_bib_entry_types.end(),
        [entry_type_lower](std::string_view ignored_type) {
            return ignored_type == entry_type_lower;
        });
}

std::string clean_bib_field_value(std::string_view raw_value) {
    std::string stripped;
    stripped.reserve(raw_value.size());
    for (char character : raw_value) {
        if (character != '{' && character != '}') {
            stripped.push_back(character);
        }
    }
    return TextUtils::collapse_whitespace(stripped);
}

std::pair<std::string, std::size_t> read_bib_value_atom(
    std::string_view entry_body,
    std::size_t start_offset) {
    if (start_offset >= entry_body.size()) {
        return {"", start_offset};
    }

    const char opener = entry_body[start_offset];
    if (opener == '{') {
        std::size_t brace_depth = 0;
        std::size_t scan_offset = start_offset;
        while (scan_offset < entry_body.size()) {
            if (entry_body[scan_offset] == '\\' && scan_offset + 1 < entry_body.size()) {
                scan_offset += 2;
                continue;
            }
            if (entry_body[scan_offset] == '{') {
                ++brace_depth;
            } else if (entry_body[scan_offset] == '}') {
                --brace_depth;
                if (brace_depth == 0) {
                    return {
                        std::string(
                            entry_body.substr(start_offset + 1, scan_offset - (start_offset + 1))),
                        scan_offset + 1,
                    };
                }
            }
            ++scan_offset;
        }
        return {std::string(entry_body.substr(start_offset + 1)), entry_body.size()};
    }

    if (opener == '"') {
        std::size_t brace_depth = 0;
        std::size_t scan_offset = start_offset + 1;
        while (scan_offset < entry_body.size()) {
            if (entry_body[scan_offset] == '\\' && scan_offset + 1 < entry_body.size()) {
                scan_offset += 2;
                continue;
            }
            if (entry_body[scan_offset] == '{') {
                ++brace_depth;
            } else if (entry_body[scan_offset] == '}' && brace_depth > 0) {
                --brace_depth;
            } else if (entry_body[scan_offset] == '"' && brace_depth == 0) {
                return {
                    std::string(
                        entry_body.substr(start_offset + 1, scan_offset - (start_offset + 1))),
                    scan_offset + 1,
                };
            }
            ++scan_offset;
        }
        return {std::string(entry_body.substr(start_offset + 1)), entry_body.size()};
    }

    std::size_t end_offset = start_offset;
    while (end_offset < entry_body.size() && entry_body[end_offset] != ',' &&
           entry_body[end_offset] != '}' && entry_body[end_offset] != ')' &&
           entry_body[end_offset] != '#' &&
           !TextUtils::is_ascii_whitespace(entry_body[end_offset])) {
        ++end_offset;
    }
    return {std::string(entry_body.substr(start_offset, end_offset - start_offset)), end_offset};
}

std::pair<std::string, std::size_t> read_bib_field_value(
    std::string_view entry_body,
    std::size_t start_offset) {
    auto [combined_value, cursor_offset] = read_bib_value_atom(entry_body, start_offset);
    while (cursor_offset < entry_body.size()) {
        std::size_t probe_offset = cursor_offset;
        while (probe_offset < entry_body.size() &&
               TextUtils::is_ascii_whitespace(entry_body[probe_offset])) {
            ++probe_offset;
        }
        if (probe_offset >= entry_body.size() || entry_body[probe_offset] != '#') {
            break;
        }
        ++probe_offset;
        while (probe_offset < entry_body.size() &&
               TextUtils::is_ascii_whitespace(entry_body[probe_offset])) {
            ++probe_offset;
        }
        auto [next_atom, after_atom] = read_bib_value_atom(entry_body, probe_offset);
        combined_value.append(next_atom);
        cursor_offset = after_atom;
    }
    return {combined_value, cursor_offset};
}

std::optional<std::string> extract_four_digit_year(std::string_view field_value) {
    const std::size_t required_digits = kLatexWorkspaceConfig.year_digit_count;
    if (field_value.size() < required_digits) {
        return std::nullopt;
    }
    for (std::size_t start_offset = 0; start_offset + required_digits <= field_value.size();
         ++start_offset) {
        bool all_digits = true;
        for (std::size_t digit_offset = 0; digit_offset < required_digits; ++digit_offset) {
            if (!is_ascii_digit(field_value[start_offset + digit_offset])) {
                all_digits = false;
                break;
            }
        }
        if (all_digits) {
            return std::string(field_value.substr(start_offset, required_digits));
        }
    }
    return std::nullopt;
}

std::vector<std::pair<std::string, std::string>> parse_bib_entry_fields(
    std::string_view entry_body) {
    std::vector<std::pair<std::string, std::string>> parsed_fields;
    std::size_t cursor_offset = 0;

    while (cursor_offset < entry_body.size()) {
        while (cursor_offset < entry_body.size() &&
               (TextUtils::is_ascii_whitespace(entry_body[cursor_offset]) ||
                entry_body[cursor_offset] == ',')) {
            ++cursor_offset;
        }
        if (cursor_offset >= entry_body.size()) {
            break;
        }
        if (entry_body[cursor_offset] == '%') {
            while (cursor_offset < entry_body.size() && entry_body[cursor_offset] != '\n') {
                ++cursor_offset;
            }
            continue;
        }

        const std::size_t field_name_start = cursor_offset;
        while (cursor_offset < entry_body.size() &&
               (is_ascii_alnum(entry_body[cursor_offset]) || entry_body[cursor_offset] == '_' ||
                entry_body[cursor_offset] == '-')) {
            ++cursor_offset;
        }
        if (cursor_offset == field_name_start) {
            while (cursor_offset < entry_body.size() && entry_body[cursor_offset] != ',') {
                ++cursor_offset;
            }
            continue;
        }

        const std::string field_name = TextUtils::to_lower_ascii(
            entry_body.substr(field_name_start, cursor_offset - field_name_start));

        while (cursor_offset < entry_body.size() &&
               TextUtils::is_ascii_whitespace(entry_body[cursor_offset])) {
            ++cursor_offset;
        }
        if (cursor_offset >= entry_body.size() || entry_body[cursor_offset] != '=') {
            while (cursor_offset < entry_body.size() && entry_body[cursor_offset] != ',') {
                ++cursor_offset;
            }
            continue;
        }
        ++cursor_offset;

        while (cursor_offset < entry_body.size() &&
               TextUtils::is_ascii_whitespace(entry_body[cursor_offset])) {
            ++cursor_offset;
        }

        auto [raw_field_value, next_offset] = read_bib_field_value(entry_body, cursor_offset);
        cursor_offset = next_offset;
        parsed_fields.emplace_back(field_name, clean_bib_field_value(raw_field_value));
    }

    return parsed_fields;
}

void append_token(
    std::vector<LatexSyntaxToken>& tokens,
    LatexTokenKind token_kind,
    std::size_t start_offset,
    std::size_t token_length) {
    if (token_length == 0) {
        return;
    }
    if (token_kind == LatexTokenKind::PlainText && !tokens.empty() &&
        tokens.back().kind == LatexTokenKind::PlainText &&
        tokens.back().start + tokens.back().length == start_offset) {
        tokens.back().length += token_length;
        return;
    }
    tokens.push_back(LatexSyntaxToken{
        .kind = token_kind,
        .start = start_offset,
        .length = token_length,
    });
}

bool is_ignored_directory_name(std::string_view directory_name) {
    if (directory_name.empty() || directory_name.front() == '.') {
        return true;
    }
    return std::any_of(
        kLatexParserRules.ignored_directories.begin(),
        kLatexParserRules.ignored_directories.end(),
        [directory_name](std::string_view ignored_name) {
            return ignored_name == directory_name;
        });
}

bool has_extension_case_insensitive(
    const std::filesystem::path& file_path,
    std::string_view expected_extension) {
    return TextUtils::equals_ignore_case_ascii(file_path.extension().string(), expected_extension);
}

bool is_strictly_inside_directory(
    const std::filesystem::path& canonical_root,
    const std::filesystem::path& canonical_candidate) {
    const std::filesystem::path normalized_root = canonical_root.lexically_normal();
    const std::filesystem::path normalized_candidate = canonical_candidate.lexically_normal();

    auto root_component = normalized_root.begin();
    auto candidate_component = normalized_candidate.begin();
    for (; root_component != normalized_root.end(); ++root_component, ++candidate_component) {
        if (candidate_component == normalized_candidate.end() ||
            *candidate_component != *root_component) {
            return false;
        }
    }
    return candidate_component != normalized_candidate.end();
}

bool validate_relative_subpath(
    std::string_view relative_path_text,
    std::filesystem::path& cleaned_relative_out,
    std::string& error_out) {
    if (relative_path_text.empty() || relative_path_text.find('\0') != std::string_view::npos) {
        error_out = "Relative file path cannot be empty or contain NUL characters.";
        return false;
    }
    if (relative_path_text.front() == '/' || relative_path_text.front() == '\\') {
        error_out = "File path must be relative to the project folder.";
        return false;
    }

    const std::filesystem::path raw_path(relative_path_text);
    if (raw_path.is_absolute() || raw_path.has_root_name() || raw_path.has_root_directory()) {
        error_out = "File path must be relative to the project folder.";
        return false;
    }

    std::filesystem::path cleaned_path;
    for (const auto& component : raw_path) {
        const std::string component_text = component.string();
        if (component_text.empty() || component_text == ".") {
            continue;
        }
        if (component_text == "..") {
            error_out = "Path traversal outside the project folder is not allowed.";
            return false;
        }
        cleaned_path /= component;
    }

    if (cleaned_path.empty()) {
        error_out = "Relative file path is empty.";
        return false;
    }

    cleaned_relative_out = std::move(cleaned_path);
    return true;
}

bool read_utf8_text_file(
    const std::filesystem::path& file_path,
    std::string& content_out,
    std::string& error_out) {
    std::error_code error_code;
    if (!std::filesystem::is_regular_file(file_path, error_code) || error_code) {
        error_out = "Target path is not a regular file: " + file_path.filename().string();
        return false;
    }

    const std::uintmax_t file_size = std::filesystem::file_size(file_path, error_code);
    if (error_code) {
        error_out = "Could not inspect file size: " + file_path.filename().string();
        return false;
    }
    if (file_size > kLatexWorkspaceConfig.max_file_bytes) {
        error_out = "File exceeds the maximum editable LaTeX size limit.";
        return false;
    }

    std::ifstream input_stream(file_path, std::ios::binary);
    if (!input_stream.is_open()) {
        error_out = "Could not open file for reading: " + file_path.filename().string();
        return false;
    }

    std::string loaded_bytes(static_cast<std::size_t>(file_size), '\0');
    if (file_size > 0) {
        input_stream.read(loaded_bytes.data(), static_cast<std::streamsize>(file_size));
        if (!input_stream && !input_stream.eof()) {
            error_out = "Failed while reading file: " + file_path.filename().string();
            return false;
        }
        loaded_bytes.resize(static_cast<std::size_t>(input_stream.gcount()));
    }

    if (loaded_bytes.find('\0') != std::string::npos) {
        error_out = "Binary file cannot be loaded as LaTeX text.";
        return false;
    }

    content_out = std::move(loaded_bytes);
    return true;
}

bool contains_uncommented_begin_document(std::string_view latex_source) {
    return find_document_body_start(latex_source) > 0;
}

void scan_workspace_directory(
    const std::filesystem::path& canonical_root,
    const std::filesystem::path& current_directory,
    std::size_t current_depth,
    std::vector<std::string>& tex_files_out,
    std::vector<std::string>& bib_files_out) {
    if (current_depth > kLatexWorkspaceConfig.max_scan_depth) {
        return;
    }

    std::error_code error_code;
    std::filesystem::directory_iterator directory_iterator(
        current_directory,
        std::filesystem::directory_options::skip_permission_denied,
        error_code);
    if (error_code) {
        return;
    }

    for (const auto& directory_entry : directory_iterator) {
        std::error_code entry_error;
        const std::filesystem::file_status symlink_status =
            directory_entry.symlink_status(entry_error);
        if (entry_error || std::filesystem::is_symlink(symlink_status)) {
            continue;
        }

        const std::filesystem::path entry_path = directory_entry.path();
        const std::string entry_name = entry_path.filename().string();

        if (std::filesystem::is_directory(symlink_status)) {
            if (is_ignored_directory_name(entry_name)) {
                continue;
            }
            scan_workspace_directory(
                canonical_root, entry_path, current_depth + 1, tex_files_out, bib_files_out);
            continue;
        }

        if (!std::filesystem::is_regular_file(symlink_status)) {
            continue;
        }

        const bool is_tex_file = has_extension_case_insensitive(entry_path, ".tex");
        const bool is_bib_file = has_extension_case_insensitive(entry_path, ".bib");
        if (!is_tex_file && !is_bib_file) {
            continue;
        }

        const std::filesystem::path canonical_entry =
            std::filesystem::canonical(entry_path, entry_error);
        if (entry_error || !is_strictly_inside_directory(canonical_root, canonical_entry)) {
            continue;
        }

        const std::filesystem::path relative_entry =
            std::filesystem::relative(canonical_entry, canonical_root, entry_error);
        if (entry_error || relative_entry.empty()) {
            continue;
        }

        const std::string generic_relative_path = relative_entry.generic_string();
        if (is_tex_file) {
            tex_files_out.push_back(generic_relative_path);
        } else {
            bib_files_out.push_back(generic_relative_path);
        }
    }
}

void sort_relative_paths(std::vector<std::string>& relative_paths) {
    std::sort(
        relative_paths.begin(),
        relative_paths.end(),
        [](const std::string& left_path, const std::string& right_path) {
            const std::size_t shared_length = std::min(left_path.size(), right_path.size());
            for (std::size_t char_index = 0; char_index < shared_length; ++char_index) {
                const char left_lower = TextUtils::to_lower_ascii_char(left_path[char_index]);
                const char right_lower = TextUtils::to_lower_ascii_char(right_path[char_index]);
                if (left_lower != right_lower) {
                    return left_lower < right_lower;
                }
            }
            if (left_path.size() != right_path.size()) {
                return left_path.size() < right_path.size();
            }
            return left_path < right_path;
        });
}

std::size_t count_path_slashes(std::string_view relative_path) {
    return static_cast<std::size_t>(std::count(relative_path.begin(), relative_path.end(), '/'));
}

std::string normalize_relative_slash_path(std::string_view relative_path) {
    std::string normalized(TextUtils::trim_view(relative_path));
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    while (normalized.starts_with("./")) {
        normalized.erase(0, 2);
    }
    return normalized;
}

bool matches_path_or_descendant(std::string_view candidate_path, std::string_view target_path) {
    if (candidate_path == target_path) {
        return true;
    }
    return candidate_path.size() > target_path.size() &&
           candidate_path.starts_with(target_path) &&
           candidate_path[target_path.size()] == '/';
}

void insert_sorted_unique_path(std::vector<std::string>& relative_paths, const std::string& path) {
    if (std::find(relative_paths.begin(), relative_paths.end(), path) != relative_paths.end()) {
        return;
    }
    relative_paths.push_back(path);
    sort_relative_paths(relative_paths);
}

void remove_matching_paths(std::vector<std::string>& relative_paths, std::string_view target_path) {
    relative_paths.erase(
        std::remove_if(
            relative_paths.begin(),
            relative_paths.end(),
            [target_path](const std::string& entry_path) {
                return matches_path_or_descendant(entry_path, target_path);
            }),
        relative_paths.end());
}

bool rename_matching_paths(
    std::vector<std::string>& relative_paths,
    std::string_view old_path,
    std::string_view new_path) {
    bool changed = false;
    for (std::string& entry_path : relative_paths) {
        if (entry_path == old_path) {
            entry_path = std::string(new_path);
            changed = true;
        } else if (matches_path_or_descendant(entry_path, old_path)) {
            entry_path = std::string(new_path) + entry_path.substr(old_path.size());
            changed = true;
        }
    }
    if (changed) {
        sort_relative_paths(relative_paths);
    }
    return changed;
}

std::optional<std::size_t> parse_positive_line_number(std::string_view digits_text) {
    if (digits_text.empty()) {
        return std::nullopt;
    }
    std::size_t parsed_value = 0;
    for (char character : digits_text) {
        if (!is_ascii_digit(character)) {
            return std::nullopt;
        }
        const std::size_t digit = static_cast<std::size_t>(character - '0');
        if (parsed_value > (std::numeric_limits<std::size_t>::max() - digit) / 10U) {
            return std::nullopt;
        }
        parsed_value = parsed_value * 10U + digit;
    }
    if (parsed_value == 0) {
        return std::nullopt;
    }
    return parsed_value;
}

std::optional<std::size_t> extract_on_input_line(std::string_view message_text) {
    constexpr std::string_view kMarker = "on input line ";
    const std::size_t marker_offset = message_text.rfind(kMarker);
    if (marker_offset == std::string_view::npos) {
        return std::nullopt;
    }
    const std::size_t digits_start = marker_offset + kMarker.size();
    std::size_t digits_end = digits_start;
    while (digits_end < message_text.size() && is_ascii_digit(message_text[digits_end])) {
        ++digits_end;
    }
    return parse_positive_line_number(message_text.substr(digits_start, digits_end - digits_start));
}

bool is_known_tex_extension(std::string_view extension_lower) {
    static constexpr std::array<std::string_view, 8> kKnownExtensions = {
        ".tex", ".bib", ".sty", ".cls", ".ltx", ".dtx", ".def", ".cfg",
    };
    return std::any_of(
        kKnownExtensions.begin(),
        kKnownExtensions.end(),
        [extension_lower](std::string_view known) { return known == extension_lower; });
}

std::string normalize_diagnostic_file_path(std::string_view raw_path) {
    std::string cleaned = normalize_relative_slash_path(raw_path);
    return cleaned;
}

bool is_plausible_diagnostic_file(std::string_view candidate_path) {
    if (candidate_path.empty() || candidate_path.size() > 260) {
        return false;
    }
    if (candidate_path.find(' ') != std::string_view::npos &&
        !candidate_path.starts_with("./") &&
        candidate_path.find('/') == std::string_view::npos) {
        return false;
    }
    const std::string extension_lower =
        TextUtils::to_lower_ascii(std::filesystem::path(candidate_path).extension().string());
    if (is_known_tex_extension(extension_lower)) {
        return true;
    }
    return candidate_path.starts_with("./") && candidate_path.find('.') != std::string_view::npos;
}

bool try_parse_file_line_error(std::string_view line_text, LatexDiagnostic& diagnostic_out) {
    // Match "<file>:<line>: <message>" without confusing URLs or Windows drive letters.
    std::size_t search_offset = 0;
    while (search_offset < line_text.size()) {
        const std::size_t first_colon = line_text.find(':', search_offset);
        if (first_colon == std::string_view::npos) {
            return false;
        }
        const std::size_t second_colon = line_text.find(':', first_colon + 1);
        if (second_colon == std::string_view::npos) {
            return false;
        }
        const std::string_view line_digits =
            line_text.substr(first_colon + 1, second_colon - (first_colon + 1));
        const auto line_number = parse_positive_line_number(line_digits);
        if (!line_number.has_value()) {
            search_offset = first_colon + 1;
            continue;
        }
        if (second_colon + 1 >= line_text.size() || line_text[second_colon + 1] != ' ') {
            search_offset = second_colon + 1;
            continue;
        }
        const std::string_view file_part = TextUtils::trim_view(line_text.substr(0, first_colon));
        if (!is_plausible_diagnostic_file(file_part)) {
            return false;
        }
        const std::string_view message_part =
            TextUtils::trim_view(line_text.substr(second_colon + 2));
        if (message_part.empty()) {
            return false;
        }

        const bool looks_like_warning =
            message_part.starts_with("LaTeX Warning:") ||
            (message_part.starts_with("Package ") &&
             message_part.find(" Warning:") != std::string_view::npos);

        diagnostic_out = LatexDiagnostic{
            .severity = looks_like_warning ? LatexDiagnosticSeverity::Warning
                                           : LatexDiagnosticSeverity::Error,
            .message = std::string(message_part),
            .file = normalize_diagnostic_file_path(file_part),
            .line = *line_number,
        };
        return true;
    }
    return false;
}

std::optional<std::size_t> try_parse_l_dot_line_number(std::string_view trimmed_line) {
    if (!trimmed_line.starts_with("l.")) {
        return std::nullopt;
    }
    std::size_t digits_end = 2;
    while (digits_end < trimmed_line.size() && is_ascii_digit(trimmed_line[digits_end])) {
        ++digits_end;
    }
    if (digits_end == 2) {
        return std::nullopt;
    }
    return parse_positive_line_number(trimmed_line.substr(2, digits_end - 2));
}

bool is_warning_header(std::string_view trimmed_line) {
    if (trimmed_line.starts_with("LaTeX Warning:") ||
        trimmed_line.starts_with("LaTeX Font Warning:")) {
        return true;
    }
    if (trimmed_line.starts_with("Package ") || trimmed_line.starts_with("Class ")) {
        return trimmed_line.find(" Warning:") != std::string_view::npos;
    }
    return false;
}

void update_open_tex_file_stack(
    std::string_view line_text,
    std::vector<std::string>& file_stack) {
    std::size_t scan_offset = 0;
    while (scan_offset < line_text.size()) {
        const char current_char = line_text[scan_offset];
        if (current_char == '(') {
            std::size_t token_end = scan_offset + 1;
            while (token_end < line_text.size() &&
                   line_text[token_end] != ' ' &&
                   line_text[token_end] != '\t' &&
                   line_text[token_end] != ')' &&
                   line_text[token_end] != '(') {
                ++token_end;
            }
            const std::string_view candidate =
                line_text.substr(scan_offset + 1, token_end - (scan_offset + 1));
            if (is_plausible_diagnostic_file(candidate)) {
                file_stack.push_back(normalize_diagnostic_file_path(candidate));
                scan_offset = token_end;
                continue;
            }
        } else if (current_char == ')' && !file_stack.empty()) {
            // Only pop when we are not immediately inside a parenthesized warning tag like "(Font)".
            if (scan_offset + 1 < line_text.size() || file_stack.size() > 1) {
                file_stack.pop_back();
            }
        }
        ++scan_offset;
    }
}

std::vector<std::string> build_compiler_arguments(
    const std::string& compiler_name,
    const std::string& relative_tex_file) {
    std::string safe_target = relative_tex_file;
    if (!safe_target.starts_with('/') && !safe_target.starts_with("./")) {
        safe_target = "./" + safe_target;
    }
    if (compiler_name == "latexmk") {
        return {
            "latexmk",
            "-pdf",
            "-interaction=nonstopmode",
            "-file-line-error",
            "-halt-on-error",
            safe_target,
        };
    }
    if (compiler_name == "pdflatex") {
        return {
            "pdflatex",
            "-interaction=nonstopmode",
            "-file-line-error",
            "-halt-on-error",
            safe_target,
        };
    }
    return {"tectonic", safe_target};
}

bool run_process_capture(
    const std::vector<std::string>& arguments,
    const std::filesystem::path& working_directory,
    int& exit_code_out,
    std::string& output_out) {
    output_out.clear();
    exit_code_out = -1;
    if (arguments.empty()) {
        return false;
    }

    int output_pipe[2] = {-1, -1};
    if (pipe(output_pipe) != 0) {
        output_out = "Failed to create pipe for LaTeX compiler output.";
        return false;
    }

    const pid_t child_pid = fork();
    if (child_pid < 0) {
        close(output_pipe[0]);
        close(output_pipe[1]);
        output_out = "Failed to fork LaTeX compiler process.";
        return false;
    }

    if (child_pid == 0) {
        close(output_pipe[0]);
        dup2(output_pipe[1], STDOUT_FILENO);
        dup2(output_pipe[1], STDERR_FILENO);
        close(output_pipe[1]);

        const int dev_null_fd = open("/dev/null", O_RDONLY);
        if (dev_null_fd >= 0) {
            dup2(dev_null_fd, STDIN_FILENO);
            close(dev_null_fd);
        }

        if (chdir(working_directory.c_str()) != 0) {
            _exit(127);
        }

        std::vector<char*> exec_argv;
        exec_argv.reserve(arguments.size() + 1);
        for (const std::string& argument : arguments) {
            exec_argv.push_back(const_cast<char*>(argument.c_str()));
        }
        exec_argv.push_back(nullptr);

        execvp(exec_argv[0], exec_argv.data());
        _exit(127);
    }

    close(output_pipe[1]);
    std::array<char, 4096> read_buffer{};
    while (true) {
        const ssize_t bytes_read = read(output_pipe[0], read_buffer.data(), read_buffer.size());
        if (bytes_read > 0) {
            const std::size_t chunk_size = static_cast<std::size_t>(bytes_read);
            if (output_out.size() < kMaxBuildLogBytes) {
                const std::size_t remaining = kMaxBuildLogBytes - output_out.size();
                output_out.append(read_buffer.data(), std::min(chunk_size, remaining));
            }
        } else if (bytes_read == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    close(output_pipe[0]);

    int wait_status = 0;
    while (waitpid(child_pid, &wait_status, 0) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }

    if (WIFEXITED(wait_status)) {
        exit_code_out = WEXITSTATUS(wait_status);
        return true;
    }
    if (WIFSIGNALED(wait_status)) {
        exit_code_out = 128 + WTERMSIG(wait_status);
        return true;
    }
    return false;
}

}  // namespace

LatexController::~LatexController() {
    if (build_thread_.joinable()) {
        build_thread_.join();
    }
}

std::vector<LatexSectionEntry> LatexController::parse_sections(std::string_view latex_source) {
    return parse_sections_detailed(latex_source).sections;
}

std::vector<BibEntry> LatexController::parse_bibtex(std::string_view bib_source) {
    std::vector<BibEntry> entries;
    std::size_t scan_offset = 0;

    while (scan_offset < bib_source.size()) {
        if (bib_source[scan_offset] == '%') {
            while (scan_offset < bib_source.size() && bib_source[scan_offset] != '\n') {
                ++scan_offset;
            }
            continue;
        }
        if (bib_source[scan_offset] != '@') {
            ++scan_offset;
            continue;
        }

        ++scan_offset;
        while (scan_offset < bib_source.size() &&
               TextUtils::is_ascii_whitespace(bib_source[scan_offset])) {
            ++scan_offset;
        }

        const std::size_t type_start = scan_offset;
        while (scan_offset < bib_source.size() && is_ascii_alpha(bib_source[scan_offset])) {
            ++scan_offset;
        }
        if (scan_offset == type_start) {
            continue;
        }
        const std::string entry_type =
            TextUtils::to_lower_ascii(bib_source.substr(type_start, scan_offset - type_start));

        while (scan_offset < bib_source.size() &&
               TextUtils::is_ascii_whitespace(bib_source[scan_offset])) {
            ++scan_offset;
        }
        if (scan_offset >= bib_source.size() ||
            (bib_source[scan_offset] != '{' && bib_source[scan_offset] != '(')) {
            continue;
        }

        const std::size_t open_offset = scan_offset;
        const char open_delimiter = bib_source[open_offset];
        const char close_delimiter = (open_delimiter == '{') ? '}' : ')';

        std::size_t key_cursor = open_offset + 1;
        while (key_cursor < bib_source.size() &&
               TextUtils::is_ascii_whitespace(bib_source[key_cursor])) {
            ++key_cursor;
        }
        const std::size_t key_start = key_cursor;
        while (key_cursor < bib_source.size() && bib_source[key_cursor] != ',' &&
               bib_source[key_cursor] != close_delimiter &&
               !TextUtils::is_ascii_whitespace(bib_source[key_cursor])) {
            ++key_cursor;
        }
        const std::string cite_key(bib_source.substr(key_start, key_cursor - key_start));

        while (key_cursor < bib_source.size() &&
               TextUtils::is_ascii_whitespace(bib_source[key_cursor])) {
            ++key_cursor;
        }
        const bool has_key_comma =
            (key_cursor < bib_source.size() && bib_source[key_cursor] == ',');

        std::size_t brace_depth = (open_delimiter == '{') ? 1U : 0U;
        std::size_t paren_depth = (open_delimiter == '(') ? 1U : 0U;
        bool in_quotes = false;
        std::size_t entry_scan = open_offset + 1;

        while (entry_scan < bib_source.size() && (brace_depth > 0 || paren_depth > 0)) {
            const char current_char = bib_source[entry_scan];
            if (current_char == '\\' && entry_scan + 1 < bib_source.size()) {
                entry_scan += 2;
                continue;
            }
            if (current_char == '"' && brace_depth == (open_delimiter == '{' ? 1U : 0U)) {
                in_quotes = !in_quotes;
                ++entry_scan;
                continue;
            }
            if (current_char == '{') {
                ++brace_depth;
            } else if (current_char == '}' && brace_depth > 0) {
                --brace_depth;
            } else if (!in_quotes && open_delimiter == '(' && brace_depth == 0) {
                if (current_char == '(') {
                    ++paren_depth;
                } else if (current_char == ')' && paren_depth > 0) {
                    --paren_depth;
                }
            }
            ++entry_scan;
        }

        const bool closed_cleanly = (brace_depth == 0 && paren_depth == 0);
        const std::size_t entry_end = closed_cleanly ? (entry_scan - 1) : bib_source.size();
        scan_offset = entry_scan;

        if (!has_key_comma || cite_key.empty() || is_ignored_bib_entry_type(entry_type)) {
            continue;
        }

        const std::size_t fields_start = key_cursor + 1;
        if (fields_start > entry_end) {
            continue;
        }

        const auto parsed_fields =
            parse_bib_entry_fields(bib_source.substr(fields_start, entry_end - fields_start));

        BibEntry entry;
        entry.entry_type = entry_type;
        entry.cite_key = cite_key;

        std::optional<std::string> fallback_date_year;
        for (const auto& [field_name, field_value] : parsed_fields) {
            if (field_value.empty()) {
                continue;
            }
            if (field_name == "title" && !entry.title.has_value()) {
                entry.title = field_value;
            } else if (field_name == "author" && !entry.author.has_value()) {
                entry.author = field_value;
            } else if (field_name == "year" && !entry.year.has_value()) {
                entry.year = field_value;
            } else if (field_name == "date" && !fallback_date_year.has_value()) {
                fallback_date_year = extract_four_digit_year(field_value);
            }
        }

        if (!entry.year.has_value() && fallback_date_year.has_value()) {
            entry.year = std::move(fallback_date_year);
        }

        entries.push_back(std::move(entry));
    }

    return entries;
}

std::vector<LatexSyntaxToken> LatexController::tokenize_line(std::string_view line_text) {
    std::vector<LatexSyntaxToken> tokens;
    std::size_t cursor_offset = 0;

    while (cursor_offset < line_text.size()) {
        const char current_char = line_text[cursor_offset];

        if (current_char == '%') {
            append_token(
                tokens,
                LatexTokenKind::Comment,
                cursor_offset,
                line_text.size() - cursor_offset);
            break;
        }

        if (current_char == '$') {
            if (cursor_offset + 1 < line_text.size() && line_text[cursor_offset + 1] == '$') {
                append_token(tokens, LatexTokenKind::MathDelimiter, cursor_offset, 2);
                cursor_offset += 2;
            } else {
                append_token(tokens, LatexTokenKind::MathDelimiter, cursor_offset, 1);
                ++cursor_offset;
            }
            continue;
        }

        if (current_char == '{' || current_char == '}' || current_char == '[' ||
            current_char == ']') {
            append_token(tokens, LatexTokenKind::Brace, cursor_offset, 1);
            ++cursor_offset;
            continue;
        }

        if (current_char == '\\') {
            if (cursor_offset + 1 >= line_text.size()) {
                append_token(tokens, LatexTokenKind::Command, cursor_offset, 1);
                break;
            }

            const char next_char = line_text[cursor_offset + 1];
            if (next_char == '(' || next_char == ')' || next_char == '[' || next_char == ']') {
                append_token(tokens, LatexTokenKind::MathDelimiter, cursor_offset, 2);
                cursor_offset += 2;
                continue;
            }

            if (is_ascii_alpha(next_char) || next_char == '@') {
                std::size_t command_end = cursor_offset + 2;
                while (command_end < line_text.size() &&
                       (is_ascii_alpha(line_text[command_end]) || line_text[command_end] == '@')) {
                    ++command_end;
                }
                if (command_end < line_text.size() && line_text[command_end] == '*') {
                    ++command_end;
                }
                append_token(
                    tokens, LatexTokenKind::Command, cursor_offset, command_end - cursor_offset);
                cursor_offset = command_end;
                continue;
            }

            const std::size_t escaped_length = utf8_codepoint_length(line_text, cursor_offset + 1);
            append_token(tokens, LatexTokenKind::Command, cursor_offset, 1 + escaped_length);
            cursor_offset += 1 + escaped_length;
            continue;
        }

        const std::size_t plain_step = utf8_codepoint_length(line_text, cursor_offset);
        append_token(tokens, LatexTokenKind::PlainText, cursor_offset, plain_step);
        cursor_offset += plain_step;
    }

    return tokens;
}

std::vector<LatexDiagnostic> LatexController::parse_compile_log(std::string_view log_output) {
    std::vector<LatexDiagnostic> diagnostics;
    std::vector<std::string> file_stack;
    std::optional<std::size_t> pending_error_index;
    std::optional<std::size_t> active_warning_index;

    auto current_file = [&file_stack]() -> std::optional<std::string> {
        if (file_stack.empty()) {
            return std::nullopt;
        }
        return file_stack.back();
    };

    std::size_t line_start = 0;
    while (line_start <= log_output.size()) {
        const std::size_t newline_offset = log_output.find('\n', line_start);
        const std::size_t line_end =
            (newline_offset == std::string_view::npos) ? log_output.size() : newline_offset;
        std::string_view raw_line = log_output.substr(line_start, line_end - line_start);
        if (!raw_line.empty() && raw_line.back() == '\r') {
            raw_line.remove_suffix(1);
        }
        const std::string_view trimmed_line = TextUtils::trim_view(raw_line);

        if (trimmed_line.empty()) {
            active_warning_index.reset();
        } else if (trimmed_line.starts_with("! ")) {
            active_warning_index.reset();
            const std::string message = TextUtils::trim(trimmed_line.substr(2));
            if (!message.empty()) {
                diagnostics.push_back(LatexDiagnostic{
                    .severity = LatexDiagnosticSeverity::Error,
                    .message = message,
                    .file = current_file(),
                    .line = std::nullopt,
                });
                pending_error_index = diagnostics.size() - 1;
            }
        } else if (const auto l_dot_line = try_parse_l_dot_line_number(trimmed_line);
                   l_dot_line.has_value()) {
            active_warning_index.reset();
            if (pending_error_index.has_value() && *pending_error_index < diagnostics.size() &&
                !diagnostics[*pending_error_index].line.has_value()) {
                diagnostics[*pending_error_index].line = *l_dot_line;
            }
            pending_error_index.reset();
        } else {
            LatexDiagnostic file_line_diagnostic;
            if (try_parse_file_line_error(trimmed_line, file_line_diagnostic)) {
                active_warning_index.reset();
                if (file_line_diagnostic.severity == LatexDiagnosticSeverity::Error) {
                    diagnostics.push_back(std::move(file_line_diagnostic));
                    pending_error_index = diagnostics.size() - 1;
                } else {
                    pending_error_index.reset();
                    diagnostics.push_back(std::move(file_line_diagnostic));
                    active_warning_index = diagnostics.size() - 1;
                }
            } else if (is_warning_header(trimmed_line)) {
                pending_error_index.reset();
                LatexDiagnostic warning_diagnostic{
                    .severity = LatexDiagnosticSeverity::Warning,
                    .message = std::string(trimmed_line),
                    .file = current_file(),
                    .line = extract_on_input_line(trimmed_line),
                };
                diagnostics.push_back(std::move(warning_diagnostic));
                active_warning_index = diagnostics.size() - 1;
            } else if (active_warning_index.has_value() &&
                       *active_warning_index < diagnostics.size() &&
                       (raw_line.starts_with(' ') || raw_line.starts_with('\t') ||
                        trimmed_line.starts_with("on input line ") ||
                        trimmed_line.starts_with("("))) {
                std::string continuation(trimmed_line);
                if (continuation.starts_with('(')) {
                    const std::size_t close_paren = continuation.find(')');
                    if (close_paren != std::string::npos) {
                        continuation = TextUtils::trim(continuation.substr(close_paren + 1));
                    }
                }
                if (!continuation.empty()) {
                    LatexDiagnostic& active_warning = diagnostics[*active_warning_index];
                    active_warning.message.push_back(' ');
                    active_warning.message.append(continuation);
                    if (!active_warning.line.has_value()) {
                        active_warning.line = extract_on_input_line(active_warning.message);
                    }
                }
            } else {
                active_warning_index.reset();
                update_open_tex_file_stack(raw_line, file_stack);
            }
        }

        if (newline_offset == std::string_view::npos) {
            break;
        }
        line_start = newline_offset + 1;
    }

    return diagnostics;
}

std::optional<std::string> LatexController::detect_compiler() {
    const char* path_env = std::getenv("PATH");
    if (path_env == nullptr || path_env[0] == '\0') {
        return std::nullopt;
    }
    const std::string_view path_value(path_env);

    for (std::string_view compiler_name : kSupportedCompilers) {
        std::size_t entry_start = 0;
        while (entry_start <= path_value.size()) {
            const std::size_t colon_offset = path_value.find(':', entry_start);
            const std::size_t entry_end =
                (colon_offset == std::string_view::npos) ? path_value.size() : colon_offset;
            const std::string_view directory_entry =
                path_value.substr(entry_start, entry_end - entry_start);

            if (!directory_entry.empty()) {
                const std::filesystem::path candidate =
                    std::filesystem::path(directory_entry) / compiler_name;
                std::error_code status_error;
                if (std::filesystem::is_regular_file(candidate, status_error) && !status_error &&
                    access(candidate.c_str(), X_OK) == 0) {
                    return std::string(compiler_name);
                }
            }

            if (colon_offset == std::string_view::npos) {
                break;
            }
            entry_start = colon_offset + 1;
        }
    }

    return std::nullopt;
}

bool LatexController::open_pdf_file(const std::filesystem::path& pdf_path) {
    std::error_code error_code;
    const std::filesystem::path canonical_pdf = std::filesystem::canonical(pdf_path, error_code);
    if (error_code || !std::filesystem::is_regular_file(canonical_pdf, error_code) || error_code) {
        return false;
    }
    if (!has_extension_case_insensitive(canonical_pdf, ".pdf")) {
        return false;
    }

    // Double-fork so xdg-open runs detached without blocking or leaving a zombie process.
    const pid_t first_child = fork();
    if (first_child < 0) {
        return false;
    }
    if (first_child == 0) {
        const pid_t second_child = fork();
        if (second_child == 0) {
            setsid();
            const int dev_null_fd = open("/dev/null", O_RDWR);
            if (dev_null_fd >= 0) {
                dup2(dev_null_fd, STDIN_FILENO);
                dup2(dev_null_fd, STDOUT_FILENO);
                dup2(dev_null_fd, STDERR_FILENO);
                close(dev_null_fd);
            }
            const std::string path_arg = canonical_pdf.string();
            char* const argv[] = {
                const_cast<char*>("xdg-open"),
                const_cast<char*>(path_arg.c_str()),
                nullptr,
            };
            execvp("xdg-open", argv);
            _exit(127);
        }
        _exit(second_child < 0 ? 1 : 0);
    }

    int wait_status = 0;
    while (waitpid(first_child, &wait_status, 0) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }
    return WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0;
}

bool LatexController::build_project_async() {
    std::optional<std::filesystem::path> project_root;
    std::optional<std::string> target_tex_file;
    bool needs_save = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (is_compiling_) {
            return false;
        }
        if (!root_folder_.has_value()) {
            error_message_ = "No LaTeX project folder is loaded.";
            last_build_ok_ = false;
            return false;
        }
        project_root = *root_folder_;
        if (active_tex_file_.has_value() &&
            has_extension_case_insensitive(std::filesystem::path(*active_tex_file_), ".tex")) {
            target_tex_file = *active_tex_file_;
            needs_save = is_dirty_;
        } else if (!tex_files_.empty()) {
            target_tex_file = tex_files_.front();
        } else {
            error_message_ = "No .tex file available to compile.";
            last_build_ok_ = false;
            return false;
        }
    }

    if (needs_save && !save_active_file()) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_build_ok_ = false;
        return false;
    }

    const std::optional<std::string> detected_compiler = detect_compiler();
    if (!detected_compiler.has_value()) {
        const std::string missing_message =
            "No LaTeX compiler found in PATH (tried: latexmk, pdflatex, tectonic).";
        std::lock_guard<std::mutex> lock(mutex_);
        is_compiling_ = false;
        last_build_ok_ = false;
        last_build_log_ = missing_message;
        last_pdf_path_.reset();
        diagnostics_ = {
            LatexDiagnostic{
                .severity = LatexDiagnosticSeverity::Error,
                .message = missing_message,
                .file = std::nullopt,
                .line = std::nullopt,
            },
        };
        error_message_ = missing_message;
        return false;
    }

    if (build_thread_.joinable()) {
        build_thread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (is_compiling_) {
            return false;
        }
        is_compiling_ = true;
        last_build_ok_.reset();
        last_build_log_.clear();
        diagnostics_.clear();
        error_message_.reset();
    }

    const std::string compiler_name = *detected_compiler;
    const std::filesystem::path root_copy = *project_root;
    const std::string target_copy = *target_tex_file;

    build_thread_ = std::thread([this, compiler_name, root_copy, target_copy]() {
        const std::vector<std::string> command_args =
            build_compiler_arguments(compiler_name, target_copy);
        int exit_code = -1;
        std::string captured_log;
        const bool process_ran =
            run_process_capture(command_args, root_copy, exit_code, captured_log);

        std::vector<LatexDiagnostic> parsed_diagnostics = parse_compile_log(captured_log);
        const bool build_succeeded = process_ran && exit_code == 0;

        if (!build_succeeded && parsed_diagnostics.empty()) {
            const std::string fallback_message =
                process_ran
                    ? (compiler_name + " exited with status " + std::to_string(exit_code) + ".")
                    : ("Failed to execute " + compiler_name + ".");
            parsed_diagnostics.push_back(LatexDiagnostic{
                .severity = LatexDiagnosticSeverity::Error,
                .message = fallback_message,
                .file = target_copy,
                .line = std::nullopt,
            });
        }

        std::optional<std::filesystem::path> output_pdf_path;
        if (build_succeeded) {
            std::filesystem::path expected_pdf = root_copy / target_copy;
            expected_pdf.replace_extension(".pdf");
            std::error_code pdf_error;
            const std::filesystem::path canonical_pdf =
                std::filesystem::canonical(expected_pdf, pdf_error);
            if (!pdf_error && std::filesystem::is_regular_file(canonical_pdf, pdf_error) &&
                !pdf_error) {
                output_pdf_path = canonical_pdf;
            }
        }

        std::lock_guard<std::mutex> lock(mutex_);
        is_compiling_ = false;
        last_build_ok_ = build_succeeded;
        last_build_log_ = std::move(captured_log);
        last_pdf_path_ = std::move(output_pdf_path);
        diagnostics_ = std::move(parsed_diagnostics);
        if (!build_succeeded) {
            const auto first_error = std::find_if(
                diagnostics_.begin(),
                diagnostics_.end(),
                [](const LatexDiagnostic& entry) {
                    return entry.severity == LatexDiagnosticSeverity::Error;
                });
            error_message_ = (first_error != diagnostics_.end())
                                 ? first_error->message
                                 : ("LaTeX build failed with " + compiler_name + ".");
        } else {
            error_message_.reset();
        }
    });

    return true;
}

void LatexController::hydrate_source_locked(std::string loaded_source) {
    source_text_ = std::move(loaded_source);
    saved_source_text_ = source_text_;
    is_dirty_ = false;
    ++source_revision_;

    line_cache_.clear();
    if (!source_text_.empty()) {
        std::size_t line_start = 0;
        while (line_start <= source_text_.size()) {
            const std::size_t newline_offset = source_text_.find('\n', line_start);
            const std::size_t line_end =
                (newline_offset == std::string::npos) ? source_text_.size() : newline_offset;
            line_cache_.push_back(CachedLineEntry{
                .start_offset = line_start,
                .length = line_end - line_start,
                .tokens = std::nullopt,
            });
            if (newline_offset == std::string::npos) {
                break;
            }
            line_start = newline_offset + 1;
        }
    }

    if (source_text_.empty()) {
        sections_.clear();
        labels_.clear();
        section_metadata_ = SectionParseMetadata{};
        return;
    }

    reparse_sections_locked();
}

void LatexController::refresh_tree_locked() {
    if (!root_folder_.has_value()) {
        file_tree_.clear();
        return;
    }
    const auto tree_result = project_fs::list_project_tree(root_folder_->string());
    if (tree_result.ok()) {
        file_tree_ = std::move(*tree_result.value);
    }
}

void LatexController::refresh_bibliography_locked() {
    bibliography_.clear();
    if (!root_folder_.has_value()) {
        return;
    }
    for (const std::string& bib_relative_path : bib_files_) {
        const std::filesystem::path bib_full_path = *root_folder_ / bib_relative_path;
        std::string bib_content;
        std::string read_error;
        if (read_utf8_text_file(bib_full_path, bib_content, read_error)) {
            auto parsed_entries = parse_bibtex(bib_content);
            bibliography_.insert(
                bibliography_.end(),
                std::make_move_iterator(parsed_entries.begin()),
                std::make_move_iterator(parsed_entries.end()));
        }
    }
}

void LatexController::reparse_sections_locked() {
    ParsedSectionsDetail parsed_detail = parse_sections_detailed(source_text_);
    ++section_parse_count_;
    sections_ = std::move(parsed_detail.sections);
    labels_ = std::move(parsed_detail.labels);
    section_metadata_.body_start_offset = parsed_detail.body_start_offset;
    section_metadata_.has_unclosed_command = parsed_detail.has_unclosed_command;

    section_metadata_.section_command_ranges.clear();
    section_metadata_.section_command_ranges.reserve(parsed_detail.section_command_ranges.size());
    for (const SectionByteSpan& range : parsed_detail.section_command_ranges) {
        section_metadata_.section_command_ranges.push_back(ByteRange{
            .start_offset = range.start_offset,
            .end_offset = range.end_offset,
        });
    }

    section_metadata_.multiline_structural_ranges.clear();
    section_metadata_.multiline_structural_ranges.reserve(
        parsed_detail.multiline_structural_ranges.size());
    for (const SectionByteSpan& range : parsed_detail.multiline_structural_ranges) {
        section_metadata_.multiline_structural_ranges.push_back(ByteRange{
            .start_offset = range.start_offset,
            .end_offset = range.end_offset,
        });
    }
}

void LatexController::patch_line_cache_locked(
    std::size_t old_line_start,
    std::size_t old_line_end,
    std::size_t new_line_start,
    std::size_t new_line_end,
    std::ptrdiff_t byte_delta) {
    if (source_text_.empty()) {
        line_cache_.clear();
        return;
    }

    const auto first_entry = std::lower_bound(
        line_cache_.begin(),
        line_cache_.end(),
        old_line_start,
        [](const CachedLineEntry& entry, std::size_t target_offset) {
            return entry.start_offset < target_offset;
        });

    auto last_entry = first_entry;
    while (last_entry != line_cache_.end() &&
           last_entry->start_offset + last_entry->length < old_line_end) {
        ++last_entry;
    }

    if (first_entry == line_cache_.end() || last_entry == line_cache_.end() ||
        first_entry->start_offset != old_line_start ||
        last_entry->start_offset + last_entry->length != old_line_end) {
        line_cache_.clear();
        std::size_t line_start = 0;
        while (line_start <= source_text_.size()) {
            const std::size_t newline_offset = source_text_.find('\n', line_start);
            const std::size_t line_end =
                (newline_offset == std::string::npos) ? source_text_.size() : newline_offset;
            line_cache_.push_back(CachedLineEntry{
                .start_offset = line_start,
                .length = line_end - line_start,
                .tokens = std::nullopt,
            });
            if (newline_offset == std::string::npos) {
                break;
            }
            line_start = newline_offset + 1;
        }
        return;
    }

    std::vector<CachedLineEntry> replacement_entries;
    std::size_t cursor_offset = new_line_start;
    while (cursor_offset <= new_line_end) {
        const std::size_t newline_offset = source_text_.find('\n', cursor_offset);
        const std::size_t segment_end =
            (newline_offset == std::string::npos || newline_offset > new_line_end)
                ? new_line_end
                : newline_offset;
        replacement_entries.push_back(CachedLineEntry{
            .start_offset = cursor_offset,
            .length = segment_end - cursor_offset,
            .tokens = std::nullopt,
        });
        if (segment_end == new_line_end) {
            break;
        }
        cursor_offset = segment_end + 1;
    }

    const std::size_t first_index = static_cast<std::size_t>(first_entry - line_cache_.begin());
    const std::size_t after_last_index =
        static_cast<std::size_t>(last_entry - line_cache_.begin()) + 1;

    for (std::size_t trailing_index = after_last_index; trailing_index < line_cache_.size();
         ++trailing_index) {
        line_cache_[trailing_index].start_offset =
            apply_signed_delta(line_cache_[trailing_index].start_offset, byte_delta);
    }

    line_cache_.erase(
        line_cache_.begin() + static_cast<std::ptrdiff_t>(first_index),
        line_cache_.begin() + static_cast<std::ptrdiff_t>(after_last_index));
    line_cache_.insert(
        line_cache_.begin() + static_cast<std::ptrdiff_t>(first_index),
        std::make_move_iterator(replacement_entries.begin()),
        std::make_move_iterator(replacement_entries.end()));
}

void LatexController::apply_source_update_locked(std::string updated_source) {
    if (updated_source == source_text_) {
        return;
    }

    if (source_text_.empty() || updated_source.empty()) {
        const std::string previous_saved = saved_source_text_;
        hydrate_source_locked(std::move(updated_source));
        saved_source_text_ = previous_saved;
        is_dirty_ = (source_text_ != saved_source_text_);
        return;
    }

    const std::size_t old_size = source_text_.size();
    const std::size_t new_size = updated_source.size();
    const std::size_t min_size = std::min(old_size, new_size);

    std::size_t prefix_length = 0;
    while (prefix_length < min_size && source_text_[prefix_length] == updated_source[prefix_length]) {
        ++prefix_length;
    }

    std::size_t suffix_length = 0;
    const std::size_t max_suffix_length = min_size - prefix_length;
    while (suffix_length < max_suffix_length &&
           source_text_[old_size - 1 - suffix_length] ==
               updated_source[new_size - 1 - suffix_length]) {
        ++suffix_length;
    }

    const std::size_t old_changed_end = old_size - suffix_length;
    const std::size_t new_changed_end = new_size - suffix_length;

    const std::size_t old_line_start = find_enclosing_line_start(source_text_, prefix_length);
    const std::size_t old_line_end = find_enclosing_line_end(source_text_, old_changed_end);
    const std::size_t new_line_start = find_enclosing_line_start(updated_source, prefix_length);
    const std::size_t new_line_end = find_enclosing_line_end(updated_source, new_changed_end);

    const std::string_view old_lines_span =
        std::string_view(source_text_).substr(old_line_start, old_line_end - old_line_start);
    const std::string_view new_lines_span =
        std::string_view(updated_source).substr(new_line_start, new_line_end - new_line_start);

    const std::ptrdiff_t byte_delta =
        static_cast<std::ptrdiff_t>(new_size) - static_cast<std::ptrdiff_t>(old_size);
    const std::ptrdiff_t line_delta =
        static_cast<std::ptrdiff_t>(count_newlines_in_span(new_lines_span)) -
        static_cast<std::ptrdiff_t>(count_newlines_in_span(old_lines_span));
    const std::size_t old_edit_end_line =
        (line_delta != 0)
            ? (1U + count_newlines_in_span(std::string_view(source_text_).substr(0, old_line_end)))
            : 0U;

    bool overlaps_multiline_structural_span = false;
    for (const ByteRange& structural_range : section_metadata_.multiline_structural_ranges) {
        if (old_line_start < structural_range.end_offset &&
            old_line_end >= structural_range.start_offset) {
            overlaps_multiline_structural_span = true;
            break;
        }
    }

    const bool can_skip_section_reparse =
        !section_metadata_.has_unclosed_command &&
        old_line_start >= section_metadata_.body_start_offset &&
        !overlaps_multiline_structural_span &&
        !text_lines_may_affect_sections(old_lines_span) &&
        !text_lines_may_affect_sections(new_lines_span);

    source_text_ = std::move(updated_source);
    is_dirty_ = (source_text_ != saved_source_text_);
    ++source_revision_;
    patch_line_cache_locked(old_line_start, old_line_end, new_line_start, new_line_end, byte_delta);

    if (can_skip_section_reparse) {
        for (std::size_t section_index = 0; section_index < sections_.size(); ++section_index) {
            ByteRange& command_range = section_metadata_.section_command_ranges[section_index];
            if (command_range.start_offset >= old_line_end) {
                command_range.start_offset =
                    apply_signed_delta(command_range.start_offset, byte_delta);
                command_range.end_offset =
                    apply_signed_delta(command_range.end_offset, byte_delta);
                if (line_delta != 0) {
                    sections_[section_index].line_number =
                        apply_signed_delta(sections_[section_index].line_number, line_delta);
                }
            }
        }
        for (ByteRange& structural_range : section_metadata_.multiline_structural_ranges) {
            if (structural_range.start_offset >= old_line_end) {
                structural_range.start_offset =
                    apply_signed_delta(structural_range.start_offset, byte_delta);
                structural_range.end_offset =
                    apply_signed_delta(structural_range.end_offset, byte_delta);
            }
        }
        if (line_delta != 0) {
            for (LatexLabelEntry& label_entry : labels_) {
                if (label_entry.line_number > old_edit_end_line) {
                    label_entry.line_number =
                        apply_signed_delta(label_entry.line_number, line_delta);
                }
            }
        }
        return;
    }

    reparse_sections_locked();
}

bool LatexController::load_project_folder(const std::filesystem::path& folder_path) {
    std::error_code error_code;
    const std::filesystem::path canonical_root =
        std::filesystem::canonical(folder_path, error_code);
    if (error_code || !std::filesystem::is_directory(canonical_root, error_code) || error_code) {
        std::lock_guard<std::mutex> lock(mutex_);
        root_folder_.reset();
        file_tree_.clear();
        file_index_.clear();
        tex_files_.clear();
        bib_files_.clear();
        active_tex_file_.reset();
        hydrate_source_locked("");
        bibliography_.clear();
        error_message_ = "Could not open LaTeX project folder: " + folder_path.string();
        return false;
    }

    std::vector<project_fs::FileTreeNode> loaded_file_tree;
    const auto tree_result = project_fs::list_project_tree(canonical_root.string());
    if (tree_result.ok()) {
        loaded_file_tree = std::move(*tree_result.value);
    }
    project_fs::ProjectFileIndex loaded_file_index =
        project_fs::ProjectFileIndex::from_tree(loaded_file_tree);

    std::vector<std::string> discovered_tex_files;
    std::vector<std::string> discovered_bib_files;
    scan_workspace_directory(
        canonical_root, canonical_root, 0, discovered_tex_files, discovered_bib_files);
    sort_relative_paths(discovered_tex_files);
    sort_relative_paths(discovered_bib_files);

    std::vector<BibEntry> loaded_bibliography;
    for (const std::string& bib_relative_path : discovered_bib_files) {
        const std::filesystem::path bib_full_path = canonical_root / bib_relative_path;
        std::string bib_content;
        std::string read_error;
        if (read_utf8_text_file(bib_full_path, bib_content, read_error)) {
            auto parsed_entries = parse_bibtex(bib_content);
            loaded_bibliography.insert(
                loaded_bibliography.end(),
                std::make_move_iterator(parsed_entries.begin()),
                std::make_move_iterator(parsed_entries.end()));
        }
    }

    std::optional<std::string> selected_main_tex;
    std::string loaded_source_text;

    if (!discovered_tex_files.empty()) {
        std::optional<MainTexCandidate> best_candidate;
        std::string best_source_text;

        auto is_better_candidate = [](const MainTexCandidate& candidate,
                                      const MainTexCandidate& current_best) {
            if (candidate.has_begin_document != current_best.has_begin_document) {
                return candidate.has_begin_document;
            }
            if (candidate.file_size != current_best.file_size) {
                return candidate.file_size > current_best.file_size;
            }
            if (candidate.directory_depth != current_best.directory_depth) {
                return candidate.directory_depth < current_best.directory_depth;
            }
            return candidate.relative_path < current_best.relative_path;
        };

        for (const std::string& tex_relative_path : discovered_tex_files) {
            const std::filesystem::path tex_full_path = canonical_root / tex_relative_path;
            std::error_code size_error;
            const std::uintmax_t file_size = std::filesystem::file_size(tex_full_path, size_error);
            if (size_error) {
                continue;
            }
            std::string tex_content;
            std::string read_error;
            if (!read_utf8_text_file(tex_full_path, tex_content, read_error)) {
                continue;
            }
            MainTexCandidate candidate{
                .relative_path = tex_relative_path,
                .has_begin_document = contains_uncommented_begin_document(tex_content),
                .file_size = file_size,
                .directory_depth = count_path_slashes(tex_relative_path),
            };
            if (!best_candidate.has_value() || is_better_candidate(candidate, *best_candidate)) {
                best_candidate = std::move(candidate);
                best_source_text = std::move(tex_content);
            }
        }

        if (best_candidate.has_value()) {
            selected_main_tex = best_candidate->relative_path;
            loaded_source_text = std::move(best_source_text);
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const bool root_changed = !root_folder_.has_value() || *root_folder_ != canonical_root;
    root_folder_ = canonical_root;
    file_tree_ = std::move(loaded_file_tree);
    file_index_ = std::move(loaded_file_index);
    tex_files_ = std::move(discovered_tex_files);
    bib_files_ = std::move(discovered_bib_files);
    active_tex_file_ = std::move(selected_main_tex);
    selected_relative_path_ = active_tex_file_;
    active_image_preview_path_.reset();
    open_error_.reset();
    is_binary_file_ = false;
    autosave_pending_ = false;
    last_edit_ms_ = 0;
    if (root_changed) {
        file_feedback_by_path_.clear();
    }
    hydrate_source_locked(std::move(loaded_source_text));
    bibliography_ = std::move(loaded_bibliography);
    error_message_.reset();
    return true;
}

bool LatexController::open_tex_file(const std::string& relative_path) {
    std::optional<std::filesystem::path> current_root;
    std::optional<std::string> previous_active_file;
    bool should_flush_previous = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_root = root_folder_;
        previous_active_file = active_tex_file_;
        should_flush_previous = autosave_pending_ && is_dirty_ && active_tex_file_.has_value();
    }

    if (!current_root.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "No LaTeX project folder is loaded.";
        return false;
    }

    std::filesystem::path validated_relative_path;
    std::string validation_error;
    if (!validate_relative_subpath(relative_path, validated_relative_path, validation_error)) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = std::move(validation_error);
        return false;
    }

    std::error_code error_code;
    const std::filesystem::path candidate_path = *current_root / validated_relative_path;
    const std::filesystem::path canonical_candidate =
        std::filesystem::canonical(candidate_path, error_code);
    if (error_code) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "Could not resolve LaTeX file: " + relative_path;
        return false;
    }

    if (!is_strictly_inside_directory(*current_root, canonical_candidate)) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "Path escapes the loaded LaTeX project folder.";
        return false;
    }

    const std::filesystem::path normalized_relative =
        std::filesystem::relative(canonical_candidate, *current_root, error_code);
    const std::string active_path_string =
        (!error_code && !normalized_relative.empty())
            ? normalized_relative.generic_string()
            : validated_relative_path.generic_string();

    if (should_flush_previous && previous_active_file != active_path_string) {
        save_active_file();
    }

    if (project_fs::is_image_file(active_path_string)) {
        std::lock_guard<std::mutex> lock(mutex_);
        active_tex_file_.reset();
        selected_relative_path_ = active_path_string;
        active_image_preview_path_ = canonical_candidate;
        open_error_.reset();
        is_binary_file_ = false;
        autosave_pending_ = false;
        last_edit_ms_ = 0;
        hydrate_source_locked("");
        error_message_.reset();
        return true;
    }

    std::string loaded_source;
    std::string read_error;
    if (!read_utf8_text_file(canonical_candidate, loaded_source, read_error)) {
        const bool binary_failure =
            read_error.find("Binary") != std::string::npos ||
            read_error.find("UTF-8") != std::string::npos;
        std::lock_guard<std::mutex> lock(mutex_);
        active_tex_file_.reset();
        selected_relative_path_ = active_path_string;
        active_image_preview_path_.reset();
        open_error_ = read_error;
        is_binary_file_ = binary_failure;
        autosave_pending_ = false;
        last_edit_ms_ = 0;
        hydrate_source_locked("");
        error_message_ = std::move(read_error);
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    active_tex_file_ = active_path_string;
    selected_relative_path_ = active_path_string;
    active_image_preview_path_.reset();
    open_error_.reset();
    is_binary_file_ = false;
    autosave_pending_ = false;
    last_edit_ms_ = 0;
    hydrate_source_locked(std::move(loaded_source));
    error_message_.reset();
    return true;
}

bool LatexController::save_active_file() {
    std::optional<std::filesystem::path> current_root;
    std::optional<std::string> current_file;
    std::string content_to_save;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_root = root_folder_;
        current_file = active_tex_file_;
        content_to_save = source_text_;
    }

    if (!current_root.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "No LaTeX project folder is loaded.";
        return false;
    }
    if (!current_file.has_value() || current_file->empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "No active file to save.";
        return false;
    }

    const project_fs::FsStatus write_status =
        project_fs::write_project_file(current_root->string(), *current_file, content_to_save);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!write_status.ok()) {
        error_message_ = write_status.error;
        return false;
    }

    saved_source_text_ = content_to_save;
    is_dirty_ = (source_text_ != saved_source_text_);
    if (!is_dirty_) {
        autosave_pending_ = false;
        last_edit_ms_ = 0;
    }
    if (has_extension_case_insensitive(std::filesystem::path(*current_file), ".bib")) {
        refresh_bibliography_locked();
    }
    error_message_.reset();
    return true;
}

bool LatexController::create_file(const std::string& relative_path) {
    const std::string normalized_path = normalize_relative_slash_path(relative_path);
    std::optional<std::filesystem::path> current_root;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_root = root_folder_;
    }
    if (!current_root.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "No LaTeX project folder is loaded.";
        return false;
    }

    const project_fs::FsStatus create_status =
        project_fs::create_project_file(current_root->string(), normalized_path);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!create_status.ok()) {
        error_message_ = create_status.error;
        return false;
    }

    file_index_.upsert(normalized_path);
    refresh_tree_locked();

    const std::filesystem::path created_fs_path(normalized_path);
    if (has_extension_case_insensitive(created_fs_path, ".tex")) {
        insert_sorted_unique_path(tex_files_, normalized_path);
    } else if (has_extension_case_insensitive(created_fs_path, ".bib")) {
        insert_sorted_unique_path(bib_files_, normalized_path);
    }

    if (project_fs::is_text_editable(normalized_path)) {
        active_tex_file_ = normalized_path;
        hydrate_source_locked("");
    }
    error_message_.reset();
    return true;
}

bool LatexController::rename_entry(
    const std::string& old_relative_path, const std::string& new_relative_path) {
    const std::string normalized_old = normalize_relative_slash_path(old_relative_path);
    const std::string normalized_new = normalize_relative_slash_path(new_relative_path);
    std::optional<std::filesystem::path> current_root;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_root = root_folder_;
    }
    if (!current_root.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "No LaTeX project folder is loaded.";
        return false;
    }

    const project_fs::FsStatus rename_status = project_fs::rename_project_entry(
        current_root->string(), normalized_old, normalized_new);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!rename_status.ok()) {
        error_message_ = rename_status.error;
        return false;
    }

    file_index_.rename(normalized_old, normalized_new);
    refresh_tree_locked();

    const bool tex_changed = rename_matching_paths(tex_files_, normalized_old, normalized_new);
    const bool bib_changed = rename_matching_paths(bib_files_, normalized_old, normalized_new);

    if (active_tex_file_.has_value()) {
        if (*active_tex_file_ == normalized_old) {
            active_tex_file_ = normalized_new;
        } else if (matches_path_or_descendant(*active_tex_file_, normalized_old)) {
            active_tex_file_ =
                normalized_new + active_tex_file_->substr(normalized_old.size());
        }
    }

    // Reclassify if a renamed file changed extension across .tex / .bib / other.
    const std::filesystem::path renamed_fs_path(normalized_new);
    const bool new_is_tex = has_extension_case_insensitive(renamed_fs_path, ".tex");
    const bool new_is_bib = has_extension_case_insensitive(renamed_fs_path, ".bib");
    bool bibliography_needs_refresh = bib_changed;
    if (tex_changed && !new_is_tex) {
        remove_matching_paths(tex_files_, normalized_new);
        if (new_is_bib) {
            insert_sorted_unique_path(bib_files_, normalized_new);
            bibliography_needs_refresh = true;
        }
    } else if (bib_changed && !new_is_bib) {
        remove_matching_paths(bib_files_, normalized_new);
        bibliography_needs_refresh = true;
        if (new_is_tex) {
            insert_sorted_unique_path(tex_files_, normalized_new);
        }
    } else if (!tex_changed && !bib_changed) {
        if (new_is_tex) {
            insert_sorted_unique_path(tex_files_, normalized_new);
        } else if (new_is_bib) {
            insert_sorted_unique_path(bib_files_, normalized_new);
            bibliography_needs_refresh = true;
        }
    }
    if (bibliography_needs_refresh) {
        refresh_bibliography_locked();
    }

    error_message_.reset();
    return true;
}

bool LatexController::delete_entry(const std::string& relative_path) {
    const std::string normalized_path = normalize_relative_slash_path(relative_path);
    std::optional<std::filesystem::path> current_root;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_root = root_folder_;
    }
    if (!current_root.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "No LaTeX project folder is loaded.";
        return false;
    }

    const project_fs::FsStatus delete_status =
        project_fs::delete_project_entry(current_root->string(), normalized_path);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!delete_status.ok()) {
        error_message_ = delete_status.error;
        return false;
    }

    file_index_.remove(normalized_path);
    refresh_tree_locked();

    const std::size_t previous_bib_count = bib_files_.size();
    remove_matching_paths(tex_files_, normalized_path);
    remove_matching_paths(bib_files_, normalized_path);
    if (bib_files_.size() != previous_bib_count) {
        refresh_bibliography_locked();
    }

    if (active_tex_file_.has_value() &&
        matches_path_or_descendant(*active_tex_file_, normalized_path)) {
        active_tex_file_.reset();
        hydrate_source_locked("");
    }

    error_message_.reset();
    return true;
}

std::vector<project_fs::QuickOpenEntry> LatexController::search_files(
    std::string_view query, std::size_t max_results) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return file_index_.search(query, max_results);
}

std::string LatexController::format_cite_command(std::string_view cite_key) {
    const std::string_view trimmed_key = TextUtils::trim_view(cite_key);
    if (trimmed_key.empty()) {
        return {};
    }
    std::string command = "\\cite{";
    command.append(trimmed_key);
    command.push_back('}');
    return command;
}

std::string LatexController::format_ref_command(std::string_view label_key) {
    const std::string_view trimmed_label = TextUtils::trim_view(label_key);
    if (trimmed_label.empty()) {
        return {};
    }
    std::string command = "\\ref{";
    command.append(trimmed_label);
    command.push_back('}');
    return command;
}

std::vector<BibEntry> LatexController::filter_bib_entries(
    std::string_view query, std::size_t max_results) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (max_results == 0 || bibliography_.empty()) {
        return {};
    }

    const std::string_view trimmed_query = TextUtils::trim_view(query);
    if (trimmed_query.empty()) {
        const std::size_t count = std::min(max_results, bibliography_.size());
        return std::vector<BibEntry>(
            bibliography_.begin(), bibliography_.begin() + static_cast<std::ptrdiff_t>(count));
    }

    const std::string lowered_query = TextUtils::to_lower_ascii(trimmed_query);

    struct RankedBibMatch {
        int rank = 3;
        std::size_t original_index = 0;
    };

    std::vector<RankedBibMatch> ranked_matches;
    ranked_matches.reserve(bibliography_.size());
    for (std::size_t entry_index = 0; entry_index < bibliography_.size(); ++entry_index) {
        const BibEntry& bib_entry = bibliography_[entry_index];
        const std::string lowered_key = TextUtils::to_lower_ascii(bib_entry.cite_key);
        int match_rank = -1;

        if (lowered_key == lowered_query) {
            match_rank = 0;
        } else if (lowered_key.find(lowered_query) == 0) {
            match_rank = 1;
        } else if (lowered_key.find(lowered_query) != std::string::npos) {
            match_rank = 2;
        } else if (
            (bib_entry.author.has_value() &&
             TextUtils::contains_ignore_case_ascii(*bib_entry.author, lowered_query)) ||
            (bib_entry.title.has_value() &&
             TextUtils::contains_ignore_case_ascii(*bib_entry.title, lowered_query)) ||
            (bib_entry.year.has_value() &&
             TextUtils::contains_ignore_case_ascii(*bib_entry.year, lowered_query))) {
            match_rank = 3;
        }

        if (match_rank >= 0) {
            ranked_matches.push_back(RankedBibMatch{
                .rank = match_rank,
                .original_index = entry_index,
            });
        }
    }

    std::stable_sort(
        ranked_matches.begin(),
        ranked_matches.end(),
        [](const RankedBibMatch& left, const RankedBibMatch& right) {
            if (left.rank != right.rank) {
                return left.rank < right.rank;
            }
            return left.original_index < right.original_index;
        });

    const std::size_t result_count = std::min(max_results, ranked_matches.size());
    std::vector<BibEntry> results;
    results.reserve(result_count);
    for (std::size_t match_index = 0; match_index < result_count; ++match_index) {
        results.push_back(bibliography_[ranked_matches[match_index].original_index]);
    }
    return results;
}

std::vector<LatexLabelEntry> LatexController::collect_labels() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return labels_;
}

std::vector<LatexLabelEntry> LatexController::filter_labels(
    std::string_view query, std::size_t max_results) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (max_results == 0 || labels_.empty()) {
        return {};
    }

    const std::string_view trimmed_query = TextUtils::trim_view(query);
    if (trimmed_query.empty()) {
        const std::size_t count = std::min(max_results, labels_.size());
        return std::vector<LatexLabelEntry>(
            labels_.begin(), labels_.begin() + static_cast<std::ptrdiff_t>(count));
    }

    const std::string lowered_query = TextUtils::to_lower_ascii(trimmed_query);

    struct RankedLabelMatch {
        int rank = 3;
        std::size_t original_index = 0;
    };

    std::vector<RankedLabelMatch> ranked_matches;
    ranked_matches.reserve(labels_.size());
    for (std::size_t entry_index = 0; entry_index < labels_.size(); ++entry_index) {
        const LatexLabelEntry& label_entry = labels_[entry_index];
        const std::string lowered_label = TextUtils::to_lower_ascii(label_entry.label);
        int match_rank = -1;

        if (lowered_label == lowered_query) {
            match_rank = 0;
        } else if (lowered_label.find(lowered_query) == 0) {
            match_rank = 1;
        } else if (lowered_label.find(lowered_query) != std::string::npos) {
            match_rank = 2;
        } else if (
            label_entry.context_title.has_value() &&
            TextUtils::contains_ignore_case_ascii(*label_entry.context_title, lowered_query)) {
            match_rank = 3;
        }

        if (match_rank >= 0) {
            ranked_matches.push_back(RankedLabelMatch{
                .rank = match_rank,
                .original_index = entry_index,
            });
        }
    }

    std::stable_sort(
        ranked_matches.begin(),
        ranked_matches.end(),
        [](const RankedLabelMatch& left, const RankedLabelMatch& right) {
            if (left.rank != right.rank) {
                return left.rank < right.rank;
            }
            return left.original_index < right.original_index;
        });

    const std::size_t result_count = std::min(max_results, ranked_matches.size());
    std::vector<LatexLabelEntry> results;
    results.reserve(result_count);
    for (std::size_t match_index = 0; match_index < result_count; ++match_index) {
        results.push_back(labels_[ranked_matches[match_index].original_index]);
    }
    return results;
}

bool LatexController::insert_cite_key(std::string_view cite_key) {
    const std::string command = format_cite_command(cite_key);
    if (command.empty()) {
        return false;
    }
    return insert_snippet_at_end(command);
}

bool LatexController::insert_ref_label(std::string_view label_key) {
    const std::string command = format_ref_command(label_key);
    if (command.empty()) {
        return false;
    }
    return insert_snippet_at_end(command);
}

bool LatexController::insert_snippet_at_end(std::string_view snippet) {
    const std::string_view trimmed_snippet = TextUtils::trim_view(snippet);
    if (trimmed_snippet.empty()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    std::string updated_source = source_text_;
    if (!updated_source.empty() && !TextUtils::is_ascii_whitespace(updated_source.back())) {
        updated_source.push_back(' ');
    }
    updated_source.append(trimmed_snippet);
    apply_source_update_locked(std::move(updated_source));
    return true;
}

std::int64_t LatexController::current_monotonic_ms() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

void LatexController::set_source_text(std::string updated_source) {
    set_source_text_at(std::move(updated_source), current_monotonic_ms());
}

void LatexController::set_source_text_at(std::string updated_source, std::int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::uint64_t revision_before = source_revision_;
    apply_source_update_locked(std::move(updated_source));
    if (source_revision_ != revision_before) {
        if (is_dirty_) {
            autosave_pending_ = true;
            last_edit_ms_ = now_ms;
        } else {
            autosave_pending_ = false;
            last_edit_ms_ = 0;
        }
    }
}

bool LatexController::has_pending_autosave() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return autosave_pending_ && is_dirty_ && active_tex_file_.has_value();
}

bool LatexController::tick_autosave(std::int64_t now_ms) {
    bool due = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (autosave_pending_ && is_dirty_ && active_tex_file_.has_value()) {
            const std::int64_t elapsed_ms = now_ms - last_edit_ms_;
            if (elapsed_ms >= kLatexWorkspaceConfig.autosave_delay_ms) {
                due = true;
            }
        }
    }
    if (!due) {
        return false;
    }
    return save_active_file();
}

bool LatexController::flush_autosave() {
    bool needs_flush = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        needs_flush = autosave_pending_ && is_dirty_ && active_tex_file_.has_value();
    }
    if (!needs_flush) {
        return false;
    }
    return save_active_file();
}

void LatexController::save_file_feedback(
    const std::string& relative_path, SavedFileFeedback feedback) {
    if (relative_path.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    file_feedback_by_path_[relative_path] = std::move(feedback);
}

std::optional<SavedFileFeedback> LatexController::load_file_feedback(
    const std::string& relative_path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = file_feedback_by_path_.find(relative_path);
    if (entry == file_feedback_by_path_.end()) {
        return std::nullopt;
    }
    return entry->second;
}

bool LatexController::has_file_feedback(const std::string& relative_path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return file_feedback_by_path_.find(relative_path) != file_feedback_by_path_.end();
}

bool LatexController::update_line(std::size_t line_number, std::string_view updated_line) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (line_number == 0 || line_number > line_cache_.size()) {
        return false;
    }

    const std::size_t line_index = line_number - 1;
    const CachedLineEntry& target_entry = line_cache_[line_index];
    const std::string_view existing_line =
        std::string_view(source_text_).substr(target_entry.start_offset, target_entry.length);
    if (existing_line == updated_line) {
        return true;
    }

    if (updated_line.find('\n') != std::string_view::npos) {
        std::string rebuilt_source;
        rebuilt_source.reserve(source_text_.size() - target_entry.length + updated_line.size());
        rebuilt_source.append(source_text_, 0, target_entry.start_offset);
        rebuilt_source.append(updated_line);
        rebuilt_source.append(
            source_text_,
            target_entry.start_offset + target_entry.length,
            std::string::npos);
        apply_source_update_locked(std::move(rebuilt_source));
        return true;
    }

    const std::size_t old_line_start = target_entry.start_offset;
    const std::size_t old_line_end = target_entry.start_offset + target_entry.length;
    const std::ptrdiff_t byte_delta =
        static_cast<std::ptrdiff_t>(updated_line.size()) -
        static_cast<std::ptrdiff_t>(target_entry.length);

    bool overlaps_multiline_structural_span = false;
    for (const ByteRange& structural_range : section_metadata_.multiline_structural_ranges) {
        if (old_line_start < structural_range.end_offset &&
            old_line_end >= structural_range.start_offset) {
            overlaps_multiline_structural_span = true;
            break;
        }
    }

    const bool can_skip_section_reparse =
        !section_metadata_.has_unclosed_command &&
        old_line_start >= section_metadata_.body_start_offset &&
        !overlaps_multiline_structural_span &&
        !single_line_may_affect_sections(existing_line) &&
        !single_line_may_affect_sections(updated_line);

    source_text_.replace(old_line_start, target_entry.length, updated_line);
    is_dirty_ = (source_text_ != saved_source_text_);
    ++source_revision_;

    line_cache_[line_index].length = updated_line.size();
    line_cache_[line_index].tokens.reset();
    if (byte_delta != 0) {
        for (std::size_t trailing_index = line_index + 1; trailing_index < line_cache_.size();
             ++trailing_index) {
            line_cache_[trailing_index].start_offset =
                apply_signed_delta(line_cache_[trailing_index].start_offset, byte_delta);
        }
    }

    if (can_skip_section_reparse) {
        if (byte_delta != 0) {
            for (ByteRange& command_range : section_metadata_.section_command_ranges) {
                if (command_range.start_offset >= old_line_end) {
                    command_range.start_offset =
                        apply_signed_delta(command_range.start_offset, byte_delta);
                    command_range.end_offset =
                        apply_signed_delta(command_range.end_offset, byte_delta);
                }
            }
            for (ByteRange& structural_range : section_metadata_.multiline_structural_ranges) {
                if (structural_range.start_offset >= old_line_end) {
                    structural_range.start_offset =
                        apply_signed_delta(structural_range.start_offset, byte_delta);
                    structural_range.end_offset =
                        apply_signed_delta(structural_range.end_offset, byte_delta);
                }
            }
        }
        return true;
    }

    reparse_sections_locked();
    return true;
}

bool LatexController::is_dirty() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return is_dirty_;
}

std::size_t LatexController::line_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return line_cache_.size();
}

std::vector<LatexSyntaxToken> LatexController::tokenized_line(std::size_t line_number) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (line_number == 0 || line_number > line_cache_.size()) {
        return {};
    }

    CachedLineEntry& line_entry = line_cache_[line_number - 1];
    if (!line_entry.tokens.has_value()) {
        const std::string_view line_slice =
            std::string_view(source_text_).substr(line_entry.start_offset, line_entry.length);
        line_entry.tokens = tokenize_line(line_slice);
        ++line_tokenize_count_;
    }
    return *line_entry.tokens;
}

std::uint64_t LatexController::source_revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return source_revision_;
}

std::uint64_t LatexController::section_parse_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return section_parse_count_;
}

std::uint64_t LatexController::line_tokenize_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return line_tokenize_count_;
}

LatexWorkspaceSnapshot LatexController::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::int64_t remaining_ms = 0;
    if (autosave_pending_ && is_dirty_ && active_tex_file_.has_value()) {
        const std::int64_t elapsed_ms = current_monotonic_ms() - last_edit_ms_;
        remaining_ms =
            std::max<std::int64_t>(0, kLatexWorkspaceConfig.autosave_delay_ms - elapsed_ms);
    }
    return LatexWorkspaceSnapshot{
        .root_folder = root_folder_,
        .file_tree = file_tree_,
        .tex_files = tex_files_,
        .bib_files = bib_files_,
        .active_tex_file = active_tex_file_,
        .selected_relative_path = selected_relative_path_,
        .active_image_preview_path = active_image_preview_path_,
        .open_error = open_error_,
        .is_binary_file = is_binary_file_,
        .source_text = source_text_,
        .is_dirty = is_dirty_,
        .autosave_pending = autosave_pending_ && is_dirty_ && active_tex_file_.has_value(),
        .autosave_remaining_ms = remaining_ms,
        .sections = sections_,
        .bibliography = bibliography_,
        .is_compiling = is_compiling_,
        .last_build_ok = last_build_ok_,
        .last_build_log = last_build_log_,
        .last_pdf_path = last_pdf_path_,
        .diagnostics = diagnostics_,
        .error_message = error_message_,
    };
}

}  // namespace cowriter
