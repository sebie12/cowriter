#include "controllers/latex_controller.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <utility>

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
};

inline constexpr LatexParserRules kLatexParserRules{};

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

bool is_ascii_alpha(char character) {
    return std::isalpha(static_cast<unsigned char>(character)) != 0;
}

bool is_ascii_alnum(char character) {
    return std::isalnum(static_cast<unsigned char>(character)) != 0;
}

bool is_ascii_digit(char character) {
    return std::isdigit(static_cast<unsigned char>(character)) != 0;
}

bool is_ascii_space(char character) {
    return std::isspace(static_cast<unsigned char>(character)) != 0;
}

char to_ascii_lower_char(char character) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
}

std::string to_ascii_lower(std::string_view text) {
    std::string lowered;
    lowered.reserve(text.size());
    for (char character : text) {
        lowered.push_back(to_ascii_lower_char(character));
    }
    return lowered;
}

std::string collapse_whitespace(std::string_view text) {
    std::string collapsed;
    collapsed.reserve(text.size());
    bool previous_was_space = true;
    for (char character : text) {
        if (is_ascii_space(character)) {
            if (!previous_was_space) {
                collapsed.push_back(' ');
                previous_was_space = true;
            }
        } else {
            collapsed.push_back(character);
            previous_was_space = false;
        }
    }
    if (!collapsed.empty() && collapsed.back() == ' ') {
        collapsed.pop_back();
    }
    return collapsed;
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
        if (is_ascii_space(current_char)) {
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
        if (current_char == '~' || is_ascii_space(current_char)) {
            cleaned.push_back(' ');
            ++scan_offset;
            continue;
        }
        cleaned.push_back(current_char);
        ++scan_offset;
    }

    return collapse_whitespace(cleaned);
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
                        const std::string environment_name = collapse_whitespace(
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
    return collapse_whitespace(stripped);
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
           entry_body[end_offset] != '#' && !is_ascii_space(entry_body[end_offset])) {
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
        while (probe_offset < entry_body.size() && is_ascii_space(entry_body[probe_offset])) {
            ++probe_offset;
        }
        if (probe_offset >= entry_body.size() || entry_body[probe_offset] != '#') {
            break;
        }
        ++probe_offset;
        while (probe_offset < entry_body.size() && is_ascii_space(entry_body[probe_offset])) {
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
               (is_ascii_space(entry_body[cursor_offset]) || entry_body[cursor_offset] == ',')) {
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

        const std::string field_name =
            to_ascii_lower(entry_body.substr(field_name_start, cursor_offset - field_name_start));

        while (cursor_offset < entry_body.size() && is_ascii_space(entry_body[cursor_offset])) {
            ++cursor_offset;
        }
        if (cursor_offset >= entry_body.size() || entry_body[cursor_offset] != '=') {
            while (cursor_offset < entry_body.size() && entry_body[cursor_offset] != ',') {
                ++cursor_offset;
            }
            continue;
        }
        ++cursor_offset;

        while (cursor_offset < entry_body.size() && is_ascii_space(entry_body[cursor_offset])) {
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
    return to_ascii_lower(file_path.extension().string()) == expected_extension;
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
            const std::string left_lower = to_ascii_lower(left_path);
            const std::string right_lower = to_ascii_lower(right_path);
            if (left_lower != right_lower) {
                return left_lower < right_lower;
            }
            return left_path < right_path;
        });
}

std::size_t count_path_slashes(std::string_view relative_path) {
    return static_cast<std::size_t>(std::count(relative_path.begin(), relative_path.end(), '/'));
}

}  // namespace

std::vector<LatexSectionEntry> LatexController::parse_sections(std::string_view latex_source) {
    std::vector<LatexSectionEntry> sections;
    std::size_t scan_offset = find_document_body_start(latex_source);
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
                const std::string environment_name = collapse_whitespace(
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
            scan_offset = name_end;
            continue;
        }

        if (command_name == "label") {
            const std::size_t brace_offset = skip_whitespace_and_comments(latex_source, name_end);
            const auto argument_span =
                parse_delimited_argument(latex_source, brace_offset, '{', '}');
            if (argument_span.has_value()) {
                const std::string label_key = collapse_whitespace(
                    latex_source.substr(
                        argument_span->content_start,
                        argument_span->content_end - argument_span->content_start));
                if (!label_key.empty() && !sections.empty() &&
                    !sections.back().label.has_value() &&
                    nested_environment_depth == last_section_environment_depth) {
                    sections.back().label = label_key;
                }
                scan_offset = argument_span->next_offset;
                continue;
            }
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
                }
            }

            const auto title_span =
                parse_delimited_argument(latex_source, cursor_offset, '{', '}');
            if (title_span.has_value()) {
                const std::string cleaned_title = clean_heading_title(
                    latex_source.substr(
                        title_span->content_start,
                        title_span->content_end - title_span->content_start));
                if (!cleaned_title.empty()) {
                    const std::size_t heading_line = line_number_at_offset(
                        latex_source, command_start, tracked_offset, tracked_line);
                    sections.push_back(LatexSectionEntry{
                        .level = *section_level,
                        .title = cleaned_title,
                        .label = std::nullopt,
                        .line_number = heading_line,
                    });
                    last_section_environment_depth = nested_environment_depth;
                }
                scan_offset = title_span->next_offset;
                continue;
            }
        }

        scan_offset = name_end;
    }

    return sections;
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
        while (scan_offset < bib_source.size() && is_ascii_space(bib_source[scan_offset])) {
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
            to_ascii_lower(bib_source.substr(type_start, scan_offset - type_start));

        while (scan_offset < bib_source.size() && is_ascii_space(bib_source[scan_offset])) {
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
        while (key_cursor < bib_source.size() && is_ascii_space(bib_source[key_cursor])) {
            ++key_cursor;
        }
        const std::size_t key_start = key_cursor;
        while (key_cursor < bib_source.size() && bib_source[key_cursor] != ',' &&
               bib_source[key_cursor] != close_delimiter &&
               !is_ascii_space(bib_source[key_cursor])) {
            ++key_cursor;
        }
        const std::string cite_key(bib_source.substr(key_start, key_cursor - key_start));

        while (key_cursor < bib_source.size() && is_ascii_space(bib_source[key_cursor])) {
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

bool LatexController::load_project_folder(const std::filesystem::path& folder_path) {
    std::error_code error_code;
    const std::filesystem::path canonical_root =
        std::filesystem::canonical(folder_path, error_code);
    if (error_code || !std::filesystem::is_directory(canonical_root, error_code) || error_code) {
        std::lock_guard<std::mutex> lock(mutex_);
        root_folder_.reset();
        tex_files_.clear();
        bib_files_.clear();
        active_tex_file_.reset();
        source_text_.clear();
        sections_.clear();
        bibliography_.clear();
        error_message_ = "Could not open LaTeX project folder: " + folder_path.string();
        return false;
    }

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
    std::vector<LatexSectionEntry> loaded_sections;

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
            loaded_sections = parse_sections(loaded_source_text);
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    root_folder_ = canonical_root;
    tex_files_ = std::move(discovered_tex_files);
    bib_files_ = std::move(discovered_bib_files);
    active_tex_file_ = std::move(selected_main_tex);
    source_text_ = std::move(loaded_source_text);
    sections_ = std::move(loaded_sections);
    bibliography_ = std::move(loaded_bibliography);
    error_message_.reset();
    return true;
}

bool LatexController::open_tex_file(const std::string& relative_path) {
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

    std::string loaded_source;
    std::string read_error;
    if (!read_utf8_text_file(canonical_candidate, loaded_source, read_error)) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = std::move(read_error);
        return false;
    }

    const std::filesystem::path normalized_relative =
        std::filesystem::relative(canonical_candidate, *current_root, error_code);
    const std::string active_path_string =
        (!error_code && !normalized_relative.empty())
            ? normalized_relative.generic_string()
            : validated_relative_path.generic_string();

    auto parsed_sections = parse_sections(loaded_source);

    std::lock_guard<std::mutex> lock(mutex_);
    active_tex_file_ = active_path_string;
    source_text_ = std::move(loaded_source);
    sections_ = std::move(parsed_sections);
    error_message_.reset();
    return true;
}

void LatexController::set_source_text(std::string updated_source) {
    auto parsed_sections = parse_sections(updated_source);

    std::lock_guard<std::mutex> lock(mutex_);
    source_text_ = std::move(updated_source);
    sections_ = std::move(parsed_sections);
}

LatexWorkspaceSnapshot LatexController::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return LatexWorkspaceSnapshot{
        .root_folder = root_folder_,
        .tex_files = tex_files_,
        .bib_files = bib_files_,
        .active_tex_file = active_tex_file_,
        .source_text = source_text_,
        .sections = sections_,
        .bibliography = bibliography_,
        .error_message = error_message_,
    };
}

}  // namespace cowriter
