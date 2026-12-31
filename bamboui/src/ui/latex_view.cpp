#include "ui/latex_view.hpp"

#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/project_fs.hpp"
#include "core/text_utils.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct LatexViewLayoutConfig {
    float default_window_height = 800.0f;
    float source_top_padding = 52.0f;
    float source_padding_x = 24.0f;
    float source_font_size = 13.5f;
    float source_min_width = 240.0f;
    float source_min_height = 240.0f;
    float source_vertical_overhead = 80.0f;
    float visual_top_padding = 56.0f;
    float visual_bottom_padding = 80.0f;
    float visual_padding_x = 28.0f;
    float visual_max_width = 740.0f;
    float toolbar_top_offset = 8.0f;
    float toolbar_left_offset = 10.0f;
    int toolbar_layer_index = 10;
    const char* loaded_folder_state_key = "cowriter.latex.loaded_folder";
    const char* editor_reload_epoch_key = "cowriter.latex.editor_reload_epoch";
    const char* active_file_state_key = "cowriter.latex.active_file";
    const char* visual_mode_state_key = "cowriter.latex.visual_mode";
    const char* visual_scroll_key = "cowriter.latex.visual_scroll";
    const char* autosave_poll_armed_key = "cowriter.latex.autosave_poll_armed";
};

inline constexpr LatexViewLayoutConfig kLatexViewLayoutConfig{};

enum class VisualBlockKind {
    Heading,
    Paragraph,
    Abstract,
    ListItem,
    Quote,
    DisplayMath,
    Code,
    InputLink,
};

struct VisualInlineSegment {
    std::string text;
    bool bold = false;
    bool italic = false;
    bool monospace = false;
    bool accent = false;
};

struct VisualBlock {
    VisualBlockKind kind = VisualBlockKind::Paragraph;
    int heading_level = 1;
    bool ordered_list = false;
    int list_ordinal = 1;
    std::vector<VisualInlineSegment> segments;
    std::string raw_text;
    std::string include_target;
    std::string resolved_path;
    std::string resolved_title;
};

struct ParsedVisualDocument {
    std::optional<std::string> title;
    std::optional<std::string> author;
    std::optional<std::string> date;
    std::vector<VisualBlock> blocks;
    std::size_t word_count = 0;
};

struct CachedVisualEntry {
    std::string root_folder;
    std::string active_file_path;
    std::uint64_t source_revision = 0;
    bool valid = false;
    ParsedVisualDocument document;
};

std::mutex& visual_cache_mutex() {
    static std::mutex cache_mutex;
    return cache_mutex;
}

CachedVisualEntry& visual_cache_entry() {
    static CachedVisualEntry cached_entry;
    return cached_entry;
}

bool is_ascii_alpha(unsigned char character) noexcept {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
}

std::size_t count_whitespace_separated_words(std::string_view text) noexcept {
    std::size_t count = 0;
    bool inside_word = false;
    for (const char character : text) {
        if (TextUtils::is_ascii_whitespace(character)) {
            inside_word = false;
        } else if (!inside_word) {
            inside_word = true;
            ++count;
        }
    }
    return count;
}

std::string strip_latex_line_comments(std::string_view source) {
    std::string stripped;
    stripped.reserve(source.size());
    std::size_t line_start = 0;
    while (line_start < source.size()) {
        const std::size_t newline_position = source.find('\n', line_start);
        const std::size_t line_end =
            newline_position == std::string_view::npos ? source.size() : newline_position;
        const std::string_view line = source.substr(line_start, line_end - line_start);
        std::size_t cut_position = line.size();
        for (std::size_t index = 0; index < line.size(); ++index) {
            if (line[index] == '\\') {
                ++index;
                continue;
            }
            if (line[index] == '%') {
                cut_position = index;
                break;
            }
        }
        stripped.append(line.substr(0, cut_position));
        if (newline_position != std::string_view::npos) {
            stripped.push_back('\n');
            line_start = newline_position + 1;
        } else {
            break;
        }
    }
    return stripped;
}

void append_utf8_accented_letter(std::string& output, char accent_kind, char base_letter) {
    if (accent_kind == 'c') {
        if (base_letter == 'c') { output.append("\xC3\xA7"); return; }
        if (base_letter == 'C') { output.append("\xC3\x87"); return; }
    } else if (accent_kind == '~') {
        if (base_letter == 'a') { output.append("\xC3\xA3"); return; }
        if (base_letter == 'A') { output.append("\xC3\x83"); return; }
        if (base_letter == 'o') { output.append("\xC3\xB5"); return; }
        if (base_letter == 'O') { output.append("\xC3\x95"); return; }
        if (base_letter == 'n') { output.append("\xC3\xB1"); return; }
        if (base_letter == 'N') { output.append("\xC3\x91"); return; }
    } else if (accent_kind == '\'') {
        if (base_letter == 'a') { output.append("\xC3\xA1"); return; }
        if (base_letter == 'A') { output.append("\xC3\x81"); return; }
        if (base_letter == 'e') { output.append("\xC3\xA9"); return; }
        if (base_letter == 'E') { output.append("\xC3\x89"); return; }
        if (base_letter == 'i') { output.append("\xC3\xAD"); return; }
        if (base_letter == 'I') { output.append("\xC3\x8D"); return; }
        if (base_letter == 'o') { output.append("\xC3\xB3"); return; }
        if (base_letter == 'O') { output.append("\xC3\x93"); return; }
        if (base_letter == 'u') { output.append("\xC3\xBA"); return; }
        if (base_letter == 'U') { output.append("\xC3\x9A"); return; }
    } else if (accent_kind == '`') {
        if (base_letter == 'a') { output.append("\xC3\xA0"); return; }
        if (base_letter == 'A') { output.append("\xC3\x80"); return; }
        if (base_letter == 'e') { output.append("\xC3\xA8"); return; }
        if (base_letter == 'E') { output.append("\xC3\x88"); return; }
        if (base_letter == 'i') { output.append("\xC3\xAC"); return; }
        if (base_letter == 'I') { output.append("\xC3\x8C"); return; }
        if (base_letter == 'o') { output.append("\xC3\xB2"); return; }
        if (base_letter == 'O') { output.append("\xC3\x92"); return; }
        if (base_letter == 'u') { output.append("\xC3\xB9"); return; }
        if (base_letter == 'U') { output.append("\xC3\x99"); return; }
    } else if (accent_kind == '^') {
        if (base_letter == 'a') { output.append("\xC3\xA2"); return; }
        if (base_letter == 'A') { output.append("\xC3\x82"); return; }
        if (base_letter == 'e') { output.append("\xC3\xAA"); return; }
        if (base_letter == 'E') { output.append("\xC3\x8A"); return; }
        if (base_letter == 'i') { output.append("\xC3\xAE"); return; }
        if (base_letter == 'I') { output.append("\xC3\x8E"); return; }
        if (base_letter == 'o') { output.append("\xC3\xB4"); return; }
        if (base_letter == 'O') { output.append("\xC3\x94"); return; }
        if (base_letter == 'u') { output.append("\xC3\xBB"); return; }
        if (base_letter == 'U') { output.append("\xC3\x9B"); return; }
    } else if (accent_kind == '"') {
        if (base_letter == 'a') { output.append("\xC3\xA4"); return; }
        if (base_letter == 'A') { output.append("\xC3\x84"); return; }
        if (base_letter == 'e') { output.append("\xC3\xAB"); return; }
        if (base_letter == 'E') { output.append("\xC3\x8B"); return; }
        if (base_letter == 'i') { output.append("\xC3\xAF"); return; }
        if (base_letter == 'I') { output.append("\xC3\x8F"); return; }
        if (base_letter == 'o') { output.append("\xC3\xB6"); return; }
        if (base_letter == 'O') { output.append("\xC3\x96"); return; }
        if (base_letter == 'u') { output.append("\xC3\xBC"); return; }
        if (base_letter == 'U') { output.append("\xC3\x9C"); return; }
    }
    output.push_back(base_letter);
}

std::optional<std::size_t> find_matching_brace(
    std::string_view source, std::size_t open_brace_index) noexcept {
    if (open_brace_index >= source.size() || source[open_brace_index] != '{') {
        return std::nullopt;
    }
    std::size_t depth = 0;
    for (std::size_t index = open_brace_index; index < source.size(); ++index) {
        if (source[index] == '\\') {
            ++index;
            continue;
        }
        if (source[index] == '{') {
            ++depth;
        } else if (source[index] == '}') {
            --depth;
            if (depth == 0) {
                return index;
            }
        }
    }
    return std::nullopt;
}

std::size_t skip_optional_bracket_arg(std::string_view source, std::size_t position) noexcept {
    std::size_t cursor = position;
    while (cursor < source.size() && TextUtils::is_ascii_whitespace(source[cursor])) {
        ++cursor;
    }
    if (cursor >= source.size() || source[cursor] != '[') {
        return position;
    }
    std::size_t depth = 0;
    for (std::size_t index = cursor; index < source.size(); ++index) {
        if (source[index] == '\\') {
            ++index;
            continue;
        }
        if (source[index] == '[') {
            ++depth;
        } else if (source[index] == ']') {
            --depth;
            if (depth == 0) {
                return index + 1;
            }
        }
    }
    return position;
}

struct CommandArgResult {
    std::string argument;
    std::size_t next_position = 0;
};

std::optional<CommandArgResult> read_command_braced_arg(
    std::string_view source, std::size_t after_command) {
    std::size_t cursor = after_command;
    if (cursor < source.size() && source[cursor] == '*') {
        ++cursor;
    }
    cursor = skip_optional_bracket_arg(source, cursor);
    while (cursor < source.size() && TextUtils::is_ascii_whitespace(source[cursor])) {
        ++cursor;
    }
    if (cursor >= source.size() || source[cursor] != '{') {
        return std::nullopt;
    }
    const std::optional<std::size_t> close_index = find_matching_brace(source, cursor);
    if (!close_index.has_value()) {
        return std::nullopt;
    }
    return CommandArgResult{
        std::string(source.substr(cursor + 1, *close_index - (cursor + 1))),
        *close_index + 1,
    };
}

void push_styled_segment(
    std::vector<VisualInlineSegment>& segments,
    std::string_view piece,
    bool bold,
    bool italic,
    bool monospace,
    bool accent) {
    if (piece.empty()) {
        return;
    }
    if (!segments.empty()) {
        VisualInlineSegment& previous = segments.back();
        if (previous.bold == bold && previous.italic == italic &&
            previous.monospace == monospace && previous.accent == accent) {
            previous.text.append(piece);
            return;
        }
    }
    segments.push_back(VisualInlineSegment{
        std::string(piece),
        bold,
        italic,
        monospace,
        accent,
    });
}

void parse_inline_latex_recursive(
    std::string_view raw_text,
    bool bold,
    bool italic,
    bool monospace,
    bool accent,
    std::vector<VisualInlineSegment>& output_segments) {
    std::string buffer;
    auto flush_buffer = [&]() {
        if (!buffer.empty()) {
            push_styled_segment(output_segments, buffer, bold, italic, monospace, accent);
            buffer.clear();
        }
    };

    std::size_t index = 0;
    while (index < raw_text.size()) {
        const char current = raw_text[index];
        if (current == '~') {
            buffer.push_back(' ');
            ++index;
            continue;
        }
        if (current == '$' && (index == 0 || raw_text[index - 1] != '\\')) {
            const std::size_t closing = raw_text.find('$', index + 1);
            if (closing != std::string_view::npos && closing > index + 1) {
                flush_buffer();
                const std::string_view math_body =
                    TextUtils::trim_view(raw_text.substr(index + 1, closing - (index + 1)));
                push_styled_segment(output_segments, math_body, bold, true, true, false);
                index = closing + 1;
                continue;
            }
        }
        if (current == '\\' && index + 1 < raw_text.size()) {
            const char next = raw_text[index + 1];
            if (next == '\\') {
                buffer.push_back(' ');
                index += 2;
                continue;
            }
            if (next == '{' || next == '}' || next == '%' || next == '&' ||
                next == '_' || next == '#' || next == '$') {
                buffer.push_back(next);
                index += 2;
                continue;
            }
            if (next == ' ' || next == ',' || next == ';' || next == ':') {
                buffer.push_back(' ');
                index += 2;
                continue;
            }
            const bool is_accent_symbol =
                next == '\'' || next == '`' || next == '^' || next == '~' || next == '"';
            const bool is_cedilla =
                next == 'c' && index + 2 < raw_text.size() && raw_text[index + 2] == '{';
            if (is_accent_symbol || is_cedilla) {
                std::size_t arg_index = index + 2;
                while (arg_index < raw_text.size() &&
                       TextUtils::is_ascii_whitespace(raw_text[arg_index])) {
                    ++arg_index;
                }
                if (arg_index < raw_text.size() && raw_text[arg_index] == '{' &&
                    arg_index + 2 < raw_text.size() && raw_text[arg_index + 2] == '}') {
                    append_utf8_accented_letter(buffer, next, raw_text[arg_index + 1]);
                    index = arg_index + 3;
                    continue;
                }
                if (arg_index < raw_text.size() && is_accent_symbol) {
                    append_utf8_accented_letter(buffer, next, raw_text[arg_index]);
                    index = arg_index + 1;
                    continue;
                }
            }
            if (is_ascii_alpha(static_cast<unsigned char>(next))) {
                std::size_t command_end = index + 1;
                while (command_end < raw_text.size() &&
                       is_ascii_alpha(static_cast<unsigned char>(raw_text[command_end]))) {
                    ++command_end;
                }
                const std::string_view command =
                    raw_text.substr(index + 1, command_end - (index + 1));

                if (command == "textbf" || command == "bf") {
                    if (const auto arg = read_command_braced_arg(raw_text, command_end);
                        arg.has_value()) {
                        flush_buffer();
                        parse_inline_latex_recursive(
                            arg->argument, true, italic, monospace, accent, output_segments);
                        index = arg->next_position;
                        continue;
                    }
                }
                if (command == "textit" || command == "emph" || command == "textsl") {
                    if (const auto arg = read_command_braced_arg(raw_text, command_end);
                        arg.has_value()) {
                        flush_buffer();
                        parse_inline_latex_recursive(
                            arg->argument, bold, true, monospace, accent, output_segments);
                        index = arg->next_position;
                        continue;
                    }
                }
                if (command == "texttt" || command == "verb" || command == "code") {
                    if (const auto arg = read_command_braced_arg(raw_text, command_end);
                        arg.has_value()) {
                        flush_buffer();
                        parse_inline_latex_recursive(
                            arg->argument, bold, italic, true, accent, output_segments);
                        index = arg->next_position;
                        continue;
                    }
                }
                if (command == "cite" || command == "citep" || command == "citet" ||
                    command == "autocite" || command == "parencite" || command == "textcite") {
                    if (const auto arg = read_command_braced_arg(raw_text, command_end);
                        arg.has_value()) {
                        flush_buffer();
                        push_styled_segment(
                            output_segments,
                            "[" + TextUtils::trim(arg->argument) + "]",
                            false,
                            false,
                            false,
                            true);
                        index = arg->next_position;
                        continue;
                    }
                }
                if (command == "ref" || command == "eqref" || command == "autoref" ||
                    command == "cref" || command == "pageref") {
                    if (const auto arg = read_command_braced_arg(raw_text, command_end);
                        arg.has_value()) {
                        flush_buffer();
                        push_styled_segment(
                            output_segments,
                            "\xC2\xA7" + TextUtils::trim(arg->argument),
                            false,
                            false,
                            false,
                            true);
                        index = arg->next_position;
                        continue;
                    }
                }
                if (command == "label" || command == "index" || command == "vspace" ||
                    command == "hspace" || command == "noindent" || command == "clearpage" ||
                    command == "newpage" || command == "centering" || command == "raggedright") {
                    if (const auto arg = read_command_braced_arg(raw_text, command_end);
                        arg.has_value() && command != "noindent" && command != "clearpage" &&
                        command != "newpage" && command != "centering" &&
                        command != "raggedright") {
                        index = arg->next_position;
                    } else {
                        index = command_end;
                    }
                    continue;
                }
                if (command == "footnote") {
                    if (const auto arg = read_command_braced_arg(raw_text, command_end);
                        arg.has_value()) {
                        flush_buffer();
                        push_styled_segment(output_segments, " (", false, true, false, false);
                        parse_inline_latex_recursive(
                            arg->argument, false, true, false, false, output_segments);
                        push_styled_segment(output_segments, ")", false, true, false, false);
                        index = arg->next_position;
                        continue;
                    }
                }
                if (command == "href") {
                    if (const auto url_arg = read_command_braced_arg(raw_text, command_end);
                        url_arg.has_value()) {
                        if (const auto text_arg =
                                read_command_braced_arg(raw_text, url_arg->next_position);
                            text_arg.has_value()) {
                            flush_buffer();
                            parse_inline_latex_recursive(
                                text_arg->argument, bold, italic, monospace, true, output_segments);
                            index = text_arg->next_position;
                            continue;
                        }
                        index = url_arg->next_position;
                        continue;
                    }
                }
                if (command == "url") {
                    if (const auto arg = read_command_braced_arg(raw_text, command_end);
                        arg.has_value()) {
                        flush_buffer();
                        push_styled_segment(
                            output_segments,
                            TextUtils::trim_view(arg->argument),
                            false,
                            false,
                            true,
                            true);
                        index = arg->next_position;
                        continue;
                    }
                }
                if (command == "textsc" || command == "textrm" || command == "textsf" ||
                    command == "underline" || command == "gls" || command == "acrshort" ||
                    command == "acrlong" || command == "acrfull") {
                    if (const auto arg = read_command_braced_arg(raw_text, command_end);
                        arg.has_value()) {
                        flush_buffer();
                        parse_inline_latex_recursive(
                            arg->argument, bold, italic, monospace, accent, output_segments);
                        index = arg->next_position;
                        continue;
                    }
                }
                // Unknown inline command: drop command name, keep any braced content as plain text.
                index = command_end;
                continue;
            }
            index += 2;
            continue;
        }
        if (current == '{' || current == '}') {
            ++index;
            continue;
        }
        if (current == '\r' || current == '\n' || current == '\t') {
            if (!buffer.empty() && buffer.back() != ' ') {
                buffer.push_back(' ');
            }
            ++index;
            continue;
        }
        buffer.push_back(current);
        ++index;
    }
    flush_buffer();
}

std::vector<VisualInlineSegment> normalize_inline_segments(
    std::vector<VisualInlineSegment> raw_segments) {
    std::vector<VisualInlineSegment> cleaned;
    cleaned.reserve(raw_segments.size());
    bool last_ended_with_space = true;
    for (VisualInlineSegment& segment : raw_segments) {
        std::string collapsed;
        collapsed.reserve(segment.text.size());
        for (const char character : segment.text) {
            if (TextUtils::is_ascii_whitespace(character)) {
                if (!last_ended_with_space) {
                    collapsed.push_back(' ');
                    last_ended_with_space = true;
                }
            } else {
                collapsed.push_back(character);
                last_ended_with_space = false;
            }
        }
        if (!collapsed.empty()) {
            segment.text = std::move(collapsed);
            cleaned.push_back(std::move(segment));
        }
    }
    while (!cleaned.empty()) {
        std::string& tail = cleaned.back().text;
        while (!tail.empty() && TextUtils::is_ascii_whitespace(tail.back())) {
            tail.pop_back();
        }
        if (tail.empty()) {
            cleaned.pop_back();
        } else {
            break;
        }
    }
    return cleaned;
}

std::string flatten_inline_latex(std::string_view raw_text) {
    std::vector<VisualInlineSegment> segments;
    parse_inline_latex_recursive(raw_text, false, false, false, false, segments);
    segments = normalize_inline_segments(std::move(segments));
    std::string combined;
    for (const VisualInlineSegment& segment : segments) {
        combined.append(segment.text);
    }
    return combined;
}

std::optional<std::string> extract_preamble_command_value(
    std::string_view source, std::string_view command_name) {
    std::size_t search_position = 0;
    while (search_position < source.size()) {
        const std::size_t hit = source.find(command_name, search_position);
        if (hit == std::string_view::npos) {
            return std::nullopt;
        }
        const std::size_t after = hit + command_name.size();
        if (after < source.size() && is_ascii_alpha(static_cast<unsigned char>(source[after]))) {
            search_position = after;
            continue;
        }
        if (const auto arg = read_command_braced_arg(source, after); arg.has_value()) {
            const std::string flattened = flatten_inline_latex(arg->argument);
            if (!flattened.empty()) {
                return flattened;
            }
        }
        search_position = after;
    }
    return std::nullopt;
}

int heading_level_for_command(std::string_view command) noexcept {
    if (command == "part" || command == "chapter") return 0;
    if (command == "section") return 1;
    if (command == "subsection") return 2;
    if (command == "subsubsection") return 3;
    if (command == "paragraph") return 4;
    return -1;
}

bool is_display_math_environment(std::string_view env_name) noexcept {
    return env_name == "equation" || env_name == "equation*" || env_name == "align" ||
           env_name == "align*" || env_name == "gather" || env_name == "gather*" ||
           env_name == "multline" || env_name == "multline*" || env_name == "displaymath";
}

bool is_code_environment(std::string_view env_name) noexcept {
    return env_name == "verbatim" || env_name == "lstlisting" || env_name == "minted";
}

bool is_skipped_preamble_or_meta_command(std::string_view command) noexcept {
    return command == "documentclass" || command == "usepackage" || command == "newcommand" ||
           command == "renewcommand" || command == "providecommand" || command == "setlength" ||
           command == "setcounter" || command == "pagestyle" || command == "thispagestyle" ||
           command == "bibliographystyle" || command == "bibliography" ||
           command == "addbibresource" || command == "printbibliography" ||
           command == "tableofcontents" || command == "listoffigures" ||
           command == "listoftables" || command == "maketitle" || command == "frontmatter" ||
           command == "mainmatter" || command == "backmatter" || command == "appendix" ||
           command == "title" || command == "author" || command == "date" ||
           command == "graphicspath" || command == "hypersetup" || command == "geometry" ||
           command == "lstset" || command == "pagenumbering" || command == "cleardoublepage" ||
           command == "clearpage" || command == "newpage" || command == "phantomsection" ||
           command == "addcontentsline" || command == "markboth";
}

ParsedVisualDocument parse_visual_latex_document(
    std::string_view raw_source,
    std::string_view root_folder,
    std::string_view active_relative_path) {
    ParsedVisualDocument parsed;
    parsed.word_count = count_whitespace_separated_words(raw_source);

    const std::string stripped = strip_latex_line_comments(raw_source);
    const std::string_view source(stripped);

    parsed.title = extract_preamble_command_value(source, "\\title");
    parsed.author = extract_preamble_command_value(source, "\\author");
    parsed.date = extract_preamble_command_value(source, "\\date");

    std::size_t body_start = 0;
    std::size_t body_end = source.size();
    const std::size_t begin_document_pos = source.find("\\begin{document}");
    if (begin_document_pos != std::string_view::npos) {
        body_start = begin_document_pos + std::string_view("\\begin{document}").size();
        const std::size_t end_document_pos = source.find("\\end{document}", body_start);
        if (end_document_pos != std::string_view::npos) {
            body_end = end_document_pos;
        }
    }

    const std::string_view body = source.substr(body_start, body_end - body_start);
    std::string paragraph_accumulator;

    auto flush_paragraph = [&]() {
        if (!TextUtils::has_non_whitespace(paragraph_accumulator)) {
            paragraph_accumulator.clear();
            return;
        }
        std::vector<VisualInlineSegment> segments;
        parse_inline_latex_recursive(
            paragraph_accumulator, false, false, false, false, segments);
        segments = normalize_inline_segments(std::move(segments));
        if (!segments.empty()) {
            VisualBlock paragraph_block;
            paragraph_block.kind = VisualBlockKind::Paragraph;
            paragraph_block.segments = std::move(segments);
            parsed.blocks.push_back(std::move(paragraph_block));
        }
        paragraph_accumulator.clear();
    };

    std::size_t cursor = 0;
    while (cursor < body.size()) {
        // Blank line terminates paragraph.
        if (body[cursor] == '\n') {
            std::size_t probe = cursor + 1;
            while (probe < body.size() &&
                   (body[probe] == ' ' || body[probe] == '\t' || body[probe] == '\r')) {
                ++probe;
            }
            if (probe < body.size() && body[probe] == '\n') {
                flush_paragraph();
                cursor = probe + 1;
                continue;
            }
            paragraph_accumulator.push_back('\n');
            ++cursor;
            continue;
        }

        // Display math: $$ ... $$
        if (cursor + 1 < body.size() && body[cursor] == '$' && body[cursor + 1] == '$') {
            const std::size_t close_pos = body.find("$$", cursor + 2);
            if (close_pos != std::string_view::npos) {
                flush_paragraph();
                const std::string math_text =
                    TextUtils::trim(body.substr(cursor + 2, close_pos - (cursor + 2)));
                if (!math_text.empty()) {
                    VisualBlock math_block;
                    math_block.kind = VisualBlockKind::DisplayMath;
                    math_block.raw_text = math_text;
                    parsed.blocks.push_back(std::move(math_block));
                }
                cursor = close_pos + 2;
                continue;
            }
        }

        // Display math: \[ ... \]
        if (cursor + 1 < body.size() && body[cursor] == '\\' && body[cursor + 1] == '[') {
            const std::size_t close_pos = body.find("\\]", cursor + 2);
            if (close_pos != std::string_view::npos) {
                flush_paragraph();
                const std::string math_text =
                    TextUtils::trim(body.substr(cursor + 2, close_pos - (cursor + 2)));
                if (!math_text.empty()) {
                    VisualBlock math_block;
                    math_block.kind = VisualBlockKind::DisplayMath;
                    math_block.raw_text = math_text;
                    parsed.blocks.push_back(std::move(math_block));
                }
                cursor = close_pos + 2;
                continue;
            }
        }

        // Commands at block level
        if (body[cursor] == '\\' && cursor + 1 < body.size() &&
            is_ascii_alpha(static_cast<unsigned char>(body[cursor + 1]))) {
            std::size_t command_end = cursor + 1;
            while (command_end < body.size() &&
                   is_ascii_alpha(static_cast<unsigned char>(body[command_end]))) {
                ++command_end;
            }
            const std::string_view command = body.substr(cursor + 1, command_end - (cursor + 1));

            // Headings
            const int heading_level = heading_level_for_command(command);
            if (heading_level >= 0) {
                if (const auto arg = read_command_braced_arg(body, command_end); arg.has_value()) {
                    flush_paragraph();
                    std::vector<VisualInlineSegment> segments;
                    parse_inline_latex_recursive(
                        arg->argument, true, false, false, false, segments);
                    segments = normalize_inline_segments(std::move(segments));
                    if (!segments.empty()) {
                        VisualBlock heading_block;
                        heading_block.kind = VisualBlockKind::Heading;
                        heading_block.heading_level = heading_level;
                        heading_block.segments = std::move(segments);
                        parsed.blocks.push_back(std::move(heading_block));
                    }
                    cursor = arg->next_position;
                    continue;
                }
            }

            // \input{...} / \include{...}
            if (command == "input" || command == "include") {
                if (const auto arg = read_command_braced_arg(body, command_end); arg.has_value()) {
                    flush_paragraph();
                    const std::string target = TextUtils::trim(arg->argument);
                    if (!target.empty()) {
                        std::optional<std::string> resolved;
                        if (!root_folder.empty() && !active_relative_path.empty()) {
                            resolved = project_fs::resolve_included_tex(
                                root_folder, active_relative_path, target);
                        }
                        if (resolved.has_value()) {
                            std::optional<std::string> heading =
                                project_fs::first_heading_title(root_folder, *resolved);
                            std::string display_title =
                                heading.value_or(std::filesystem::path(target).filename().string());
                            VisualBlock link_block;
                            link_block.kind = VisualBlockKind::InputLink;
                            link_block.include_target = target;
                            link_block.resolved_path = *resolved;
                            link_block.resolved_title = std::move(display_title);
                            parsed.blocks.push_back(std::move(link_block));
                        }
                    }
                    cursor = arg->next_position;
                    continue;
                }
            }

            // \begin{env} ... \end{env}
            if (command == "begin") {
                if (const auto env_arg = read_command_braced_arg(body, command_end);
                    env_arg.has_value()) {
                    const std::string env_name = TextUtils::trim(env_arg->argument);
                    const std::string end_marker = "\\end{" + env_name + "}";
                    const std::size_t end_pos = body.find(end_marker, env_arg->next_position);
                    if (end_pos != std::string_view::npos) {
                        const std::string_view inner_content = body.substr(
                            env_arg->next_position, end_pos - env_arg->next_position);
                        if (env_name == "abstract") {
                            flush_paragraph();
                            std::vector<VisualInlineSegment> segments;
                            parse_inline_latex_recursive(
                                inner_content, false, false, false, false, segments);
                            segments = normalize_inline_segments(std::move(segments));
                            if (!segments.empty()) {
                                VisualBlock abstract_block;
                                abstract_block.kind = VisualBlockKind::Abstract;
                                abstract_block.segments = std::move(segments);
                                parsed.blocks.push_back(std::move(abstract_block));
                            }
                            cursor = end_pos + end_marker.size();
                            continue;
                        }
                        if (env_name == "quote" || env_name == "quotation") {
                            flush_paragraph();
                            std::vector<VisualInlineSegment> segments;
                            parse_inline_latex_recursive(
                                inner_content, false, true, false, false, segments);
                            segments = normalize_inline_segments(std::move(segments));
                            if (!segments.empty()) {
                                VisualBlock quote_block;
                                quote_block.kind = VisualBlockKind::Quote;
                                quote_block.segments = std::move(segments);
                                parsed.blocks.push_back(std::move(quote_block));
                            }
                            cursor = end_pos + end_marker.size();
                            continue;
                        }
                        if (is_display_math_environment(env_name)) {
                            flush_paragraph();
                            const std::string trimmed_math = TextUtils::trim(inner_content);
                            if (!trimmed_math.empty()) {
                                VisualBlock math_block;
                                math_block.kind = VisualBlockKind::DisplayMath;
                                math_block.raw_text = trimmed_math;
                                parsed.blocks.push_back(std::move(math_block));
                            }
                            cursor = end_pos + end_marker.size();
                            continue;
                        }
                        if (is_code_environment(env_name)) {
                            flush_paragraph();
                            const std::string trimmed_code = TextUtils::trim(inner_content);
                            if (!trimmed_code.empty()) {
                                VisualBlock code_block;
                                code_block.kind = VisualBlockKind::Code;
                                code_block.raw_text = trimmed_code;
                                parsed.blocks.push_back(std::move(code_block));
                            }
                            cursor = end_pos + end_marker.size();
                            continue;
                        }
                        if (env_name == "itemize" || env_name == "enumerate") {
                            flush_paragraph();
                            const bool is_ordered = (env_name == "enumerate");
                            int ordinal = 0;
                            std::size_t item_search = 0;
                            while (item_search < inner_content.size()) {
                                const std::size_t item_pos =
                                    inner_content.find("\\item", item_search);
                                if (item_pos == std::string_view::npos) {
                                    break;
                                }
                                std::size_t item_body_start = item_pos + 5;
                                item_body_start =
                                    skip_optional_bracket_arg(inner_content, item_body_start);
                                const std::size_t next_item_pos =
                                    inner_content.find("\\item", item_body_start);
                                const std::size_t item_body_end =
                                    next_item_pos == std::string_view::npos
                                        ? inner_content.size()
                                        : next_item_pos;
                                const std::string_view item_text = inner_content.substr(
                                    item_body_start, item_body_end - item_body_start);
                                std::vector<VisualInlineSegment> segments;
                                parse_inline_latex_recursive(
                                    item_text, false, false, false, false, segments);
                                segments = normalize_inline_segments(std::move(segments));
                                if (!segments.empty()) {
                                    ++ordinal;
                                    VisualBlock item_block;
                                    item_block.kind = VisualBlockKind::ListItem;
                                    item_block.ordered_list = is_ordered;
                                    item_block.list_ordinal = ordinal;
                                    item_block.segments = std::move(segments);
                                    parsed.blocks.push_back(std::move(item_block));
                                }
                                item_search = item_body_end;
                            }
                            cursor = end_pos + end_marker.size();
                            continue;
                        }
                    }
                }
            }

            // Skip preamble / layout-only commands cleanly so raw syntax doesn't leak into Visual mode.
            if (is_skipped_preamble_or_meta_command(command)) {
                std::size_t skip_cursor = command_end;
                if (skip_cursor < body.size() && body[skip_cursor] == '*') {
                    ++skip_cursor;
                }
                skip_cursor = skip_optional_bracket_arg(body, skip_cursor);
                while (const auto arg = read_command_braced_arg(body, skip_cursor)) {
                    skip_cursor = arg->next_position;
                    if (command != "newcommand" && command != "renewcommand" &&
                        command != "providecommand" && command != "setlength" &&
                        command != "setcounter" && command != "addcontentsline" &&
                        command != "markboth") {
                        break;
                    }
                }
                cursor = skip_cursor;
                continue;
            }
        }

        paragraph_accumulator.push_back(body[cursor]);
        ++cursor;
    }

    flush_paragraph();
    return parsed;
}

ParsedVisualDocument get_or_parse_visual_document(
    std::string_view raw_source,
    const std::string& root_folder,
    const std::string& active_file_path,
    std::uint64_t source_revision) {
    std::lock_guard<std::mutex> lock(visual_cache_mutex());
    CachedVisualEntry& cached = visual_cache_entry();
    if (cached.valid && cached.root_folder == root_folder &&
        cached.active_file_path == active_file_path &&
        cached.source_revision == source_revision) {
        return cached.document;
    }

    cached.root_folder = root_folder;
    cached.active_file_path = active_file_path;
    cached.source_revision = source_revision;
    cached.document = parse_visual_latex_document(raw_source, root_folder, active_file_path);
    cached.valid = true;
    return cached.document;
}

std::vector<bamboo::TextRun> build_visual_text_runs(
    const std::vector<VisualInlineSegment>& segments,
    const Palette& palette,
    bamboo::Color default_color,
    bool default_bold = false) {
    using namespace bamboo;
    std::vector<TextRun> runs;
    runs.reserve(segments.size());
    for (const VisualInlineSegment& segment : segments) {
        TextRun run;
        run.text = segment.text;
        run.color = segment.accent ? to_bamboo_color(palette.accent) : default_color;
        if (segment.bold || default_bold) {
            run.weight = FontWeight::Bold;
        }
        run.italic = segment.italic;
        if (segment.monospace) {
            run.font_family = "monospace";
        }
        runs.push_back(std::move(run));
    }
    return runs;
}

}  // namespace

LatexView::LatexView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element LatexView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    std::optional<Project> active_project;
    std::shared_ptr<LatexController> latex_controller;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        latex_controller = app_state_.latex_controller;
        if (const Project* selected_project = app_state_.selected_project_locked()) {
            active_project = *selected_project;
        }
    }

    Element pane = div()
                       .flex_col()
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .min_h(px(0.0f))
                       .min_w(px(0.0f))
                       .full_width()
                       .h(pct(100.0f))
                       .rounded(metrics::kRadiusPane)
                       .border(1.0f, to_bamboo_color(palette.border_soft))
                       .bg(to_bamboo_color(palette.bg));

    if (!active_project.has_value() || !latex_controller) {
        pane.child(render_empty_state(
            "No project selected",
            "Select a project from the sidebar to open its manuscript.",
            palette));
        return pane;
    }

    if (!active_project->path.has_value() || active_project->path->empty()) {
        pane.child(render_empty_state(
            "No project folder linked",
            "Link a local folder containing .tex or .bib files to open the LaTeX workspace.",
            palette));
        return pane;
    }

    const std::filesystem::path project_folder(*active_project->path);
    const std::string folder_key = project_folder.string();
    const std::string last_loaded_folder =
        ui.state().get_string(kLatexViewLayoutConfig.loaded_folder_state_key, "");
    if (last_loaded_folder != folder_key) {
        latex_controller->load_project_folder(project_folder);
        ui.state().set_string(kLatexViewLayoutConfig.loaded_folder_state_key, folder_key);
        ui.state().set_string(
            kLatexViewLayoutConfig.editor_reload_epoch_key,
            std::to_string(latex_controller->source_revision()));
    }

    const LatexWorkspaceSnapshot workspace_snapshot = latex_controller->snapshot();

    // 800ms debounced auto-save polling.
    if (workspace_snapshot.autosave_pending) {
        const bool saved_now = latex_controller->tick_autosave();
        if (saved_now) {
            ui.request_repaint();
        } else if (!ui.state().get_bool(kLatexViewLayoutConfig.autosave_poll_armed_key, false)) {
            const float delay_seconds = std::clamp(
                static_cast<float>(workspace_snapshot.autosave_remaining_ms) / 1000.0f,
                0.05f,
                0.85f);
            ui.state().set_bool(kLatexViewLayoutConfig.autosave_poll_armed_key, true);
            const std::uint64_t timer_id = ui.schedule_after(delay_seconds, [&ui]() {
                ui.state().set_bool(kLatexViewLayoutConfig.autosave_poll_armed_key, false);
                ui.request_repaint();
            });
            if (timer_id == 0) {
                ui.state().set_bool(kLatexViewLayoutConfig.autosave_poll_armed_key, false);
            }
        }
    }

    // Non-text states: image preview, binary/error state, or empty selection.
    if (!workspace_snapshot.active_tex_file.has_value()) {
        if (workspace_snapshot.active_image_preview_path.has_value()) {
            const std::string relative_path =
                workspace_snapshot.selected_relative_path.value_or("");
            const std::string image_file_path =
                workspace_snapshot.active_image_preview_path->string();
            Element image_body = div()
                                     .flex_col()
                                     .items_center()
                                     .justify_center()
                                     .grow(1.0f)
                                     .basis(px(0.0f))
                                     .min_h(px(0.0f))
                                     .full_width()
                                     .p(24.0f)
                                     .gap(12.0f);
            Element image_element = div()
                                        .grow(1.0f)
                                        .basis(px(0.0f))
                                        .min_h(px(0.0f))
                                        .max_w(pct(100.0f))
                                        .max_h(pct(100.0f))
                                        .full_width()
                                        .rounded(8.0f)
                                        .image_path(image_file_path)
                                        .image_key(image_file_path)
                                        .image_fit(ImageFit::Contain);
            image_body.child(image_element);
            Element path_caption = ui_label(
                relative_path, 12.0f, to_bamboo_color(palette.text_3), FontWeight::Regular);
            path_caption.font_family("monospace").shrink(0.0f);
            image_body.child(path_caption);
            pane.child(image_body);
            return pane;
        }

        if (workspace_snapshot.open_error.has_value()) {
            const std::string relative_path =
                workspace_snapshot.selected_relative_path.value_or("");
            const bool is_binary = workspace_snapshot.is_binary_file;
            Element error_body = div()
                                     .flex_col()
                                     .items_center()
                                     .justify_center()
                                     .grow(1.0f)
                                     .basis(px(0.0f))
                                     .full_width()
                                     .px(24.0f)
                                     .gap(8.0f);
            Element path_heading = ui_label(
                relative_path, 13.0f, to_bamboo_color(palette.text), FontWeight::SemiBold);
            path_heading.font_family("monospace");
            error_body.child(path_heading);
            error_body.child(
                text(*workspace_snapshot.open_error)
                    .text_size(12.5f)
                    .text_color(to_bamboo_color(is_binary ? palette.text_3 : palette.danger))
                    .text_align(TextAlign::Center)
                    .text_wrap(TextWrap::Wrap));
            pane.child(error_body);
            return pane;
        }

        pane.child(
            div()
                .flex_col()
                .items_center()
                .justify_center()
                .grow(1.0f)
                .basis(px(0.0f))
                .full_width()
                .child(text("Select a file from the Manuscript sidebar to edit.")
                           .text_size(13.0f)
                           .text_color(to_bamboo_color(palette.text_3))
                           .text_align(TextAlign::Center)));
        return pane;
    }

    const std::uint64_t source_revision = latex_controller->source_revision();
    const bool is_tex_file = project_fs::is_tex_file(*workspace_snapshot.active_tex_file);
    const bool requested_visual_mode =
        ui.state().get_bool(kLatexViewLayoutConfig.visual_mode_state_key, true);
    const bool is_visual_mode = is_tex_file && requested_visual_mode;

    const ParsedVisualDocument cached_document = get_or_parse_visual_document(
        workspace_snapshot.source_text,
        folder_key,
        *workspace_snapshot.active_tex_file,
        source_revision);

    if (is_visual_mode) {
        pane.child(render_visual_document(
            ui, latex_controller, workspace_snapshot, source_revision, palette));
    } else {
        pane.child(render_source_editor(ui, latex_controller, workspace_snapshot, palette));
    }

    pane.child(render_floating_toolbar(
        ui, is_visual_mode, is_tex_file, cached_document.word_count, palette));

    return pane;
}

bamboo::Element LatexView::render_empty_state(
    const std::string& heading,
    const std::string& description,
    const Palette& palette) const {
    using namespace bamboo;
    return div()
        .flex_col()
        .items_center()
        .justify_center()
        .grow(1.0f)
        .basis(px(0.0f))
        .full_width()
        .p(28.0f)
        .gap(10.0f)
        .bg(to_bamboo_color(palette.bg))
        .child(svg_icon(icons::kFile, 24.0f, to_bamboo_color(palette.text_3)))
        .child(ui_label(heading, 17.0f, to_bamboo_color(palette.text), FontWeight::SemiBold))
        .child(text(description)
                   .text_size(13.0f)
                   .leading(1.5f)
                   .text_color(to_bamboo_color(palette.text_3))
                   .text_align(TextAlign::Center)
                   .text_wrap(TextWrap::Wrap)
                   .max_w(px(440.0f))
                   .text_selectable(false));
}

bamboo::Element LatexView::render_floating_toolbar(
    bamboo::Ui& ui,
    bool is_visual_mode,
    bool is_tex_file,
    std::size_t word_count,
    const Palette& palette) const {
    using namespace bamboo;

    auto build_mode_button = [&](const std::string& label, bool active, bool enabled,
                                 bool target_visual_mode) -> Element {
        Element mode_button = div()
                                  .flex()
                                  .items_center()
                                  .h(px(24.0f))
                                  .px(10.0f)
                                  .rounded(metrics::kRadiusSm)
                                  .shrink(0.0f);
        if (active) {
            mode_button.bg(to_bamboo_color(palette.elevated))
                .border(1.0f, to_bamboo_color(palette.border_soft));
        } else if (!enabled) {
            mode_button.opacity(0.5f);
        } else {
            mode_button.cursor(Cursor::Hand);
            Style hover_style = mode_button.style();
            hover_style.bg = to_bamboo_color(palette.hover);
            mode_button.hover_style(hover_style);
        }

        const RgbHex label_color =
            active ? palette.text : (enabled ? palette.text_2 : palette.text_3);
        mode_button.child(ui_label(
            label,
            11.5f,
            to_bamboo_color(label_color),
            active ? FontWeight::SemiBold : FontWeight::Medium));

        if (enabled) {
            mode_button.on_click([&ui, target_visual_mode]() {
                ui.state().set_bool(
                    kLatexViewLayoutConfig.visual_mode_state_key, target_visual_mode);
                ui.request_repaint();
            });
        }
        return mode_button;
    };

    Element mode_toggle = div()
                              .flex()
                              .items_center()
                              .gap(2.0f)
                              .p(2.0f)
                              .rounded(metrics::kRadiusMd)
                              .border(1.0f, to_bamboo_color(palette.border_soft))
                              .bg(to_bamboo_color(palette.sidebar))
                              .shrink(0.0f);
    mode_toggle.child(build_mode_button("Source", !is_visual_mode, true, false));
    mode_toggle.child(build_mode_button("Visual", is_visual_mode, is_tex_file, true));

    const std::string word_label =
        std::to_string(word_count) + (word_count == 1 ? " word" : " words");

    Element floating_pill = div()
                                .absolute()
                                .top(kLatexViewLayoutConfig.toolbar_top_offset)
                                .left(kLatexViewLayoutConfig.toolbar_left_offset)
                                .index(kLatexViewLayoutConfig.toolbar_layer_index)
                                .allow_overlap(true)
                                .flex()
                                .items_center()
                                .gap(8.0f)
                                .px(6.0f)
                                .py(4.0f)
                                .rounded(metrics::kRadiusMd)
                                .border(1.0f, to_bamboo_color(palette.border_soft))
                                .bg(to_bamboo_color(palette.elevated))
                                .shadow_sm()
                                .fit_content();

    floating_pill.child(mode_toggle);
    floating_pill.child(
        div()
            .pr(6.0f)
            .shrink(0.0f)
            .child(ui_label(word_label, 12.0f, to_bamboo_color(palette.text_3))));

    return floating_pill;
}

bamboo::Element LatexView::render_source_editor(
    bamboo::Ui& ui,
    const std::shared_ptr<LatexController>& latex_controller,
    const LatexWorkspaceSnapshot& workspace_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    const float window_height =
        ui.height() > 0.0f ? ui.height() : kLatexViewLayoutConfig.default_window_height;
    const float computed_height = std::max(
        kLatexViewLayoutConfig.source_min_height,
        window_height - kLatexViewLayoutConfig.source_vertical_overhead);
    const std::string reload_epoch =
        ui.state().get_string(kLatexViewLayoutConfig.editor_reload_epoch_key, "0");

    Element source_container = div()
                                   .flex_col()
                                   .grow(1.0f)
                                   .basis(px(0.0f))
                                   .min_h(px(0.0f))
                                   .min_w(px(0.0f))
                                   .full_width()
                                   .pt(kLatexViewLayoutConfig.source_top_padding)
                                   .bg(to_bamboo_color(palette.bg));

    multilineinput::MultilineInputProps source_props;
    source_props.name =
        "cowriter_latex_editor_" + *workspace_snapshot.active_tex_file + "_" + reload_epoch;
    source_props.value = workspace_snapshot.source_text;
    source_props.placeholder = "\\documentclass{article}\n\\begin{document}\n...\n\\end{document}";
    source_props.size = kLatexViewLayoutConfig.source_font_size;
    source_props.height = computed_height;
    source_props.min_width = kLatexViewLayoutConfig.source_min_width;
    source_props.min_height = kLatexViewLayoutConfig.source_min_height;
    source_props.padding_x = kLatexViewLayoutConfig.source_padding_x;
    source_props.radius = 0.0f;
    source_props.border_width = 0.0f;
    source_props.border_color = TextUtils::format_hex_rgb(palette.bg.rgb);
    source_props.background = TextUtils::format_hex_rgb(palette.bg.rgb);
    source_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    source_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);

    Element source_input = multilineinput::build(source_props);
    source_input.full_width().grow(1.0f);
    source_input.on_text_change(
        [&ui, latex_controller](const std::string& updated_source) {
            latex_controller->set_source_text(updated_source);
            ui.request_repaint();
        });

    source_container.child(source_input);
    return source_container;
}

bamboo::Element LatexView::render_visual_document(
    bamboo::Ui& ui,
    const std::shared_ptr<LatexController>& latex_controller,
    const LatexWorkspaceSnapshot& workspace_snapshot,
    std::uint64_t source_revision,
    const Palette& palette) const {
    using namespace bamboo;

    const std::string root_folder =
        workspace_snapshot.root_folder.has_value() ? workspace_snapshot.root_folder->string() : "";
    const std::string active_file_path = workspace_snapshot.active_tex_file.value_or("");
    const ParsedVisualDocument document = get_or_parse_visual_document(
        workspace_snapshot.source_text, root_folder, active_file_path, source_revision);

    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.axis = ScrollAxis::Vertical;
    scroll_options.mode = ScrollbarMode::Auto;

    Element scroll_surface = div()
                                 .flex_col()
                                 .grow(1.0f)
                                 .basis(px(0.0f))
                                 .min_h(px(0.0f))
                                 .min_w(px(0.0f))
                                 .full_width()
                                 .bg(to_bamboo_color(palette.bg))
                                 .scroll_enabled(true)
                                 .scroll_options(scroll_options)
                                 .scroll_key(kLatexViewLayoutConfig.visual_scroll_key);

    Element prose_column = div()
                               .flex_col()
                               .full_width()
                               .max_w(px(kLatexViewLayoutConfig.visual_max_width))
                               .margin_auto_x()
                               .pt(kLatexViewLayoutConfig.visual_top_padding)
                               .pb(kLatexViewLayoutConfig.visual_bottom_padding)
                               .px(kLatexViewLayoutConfig.visual_padding_x)
                               .gap(4.0f)
                               .shrink(0.0f);

    if (document.title.has_value() || document.author.has_value() || document.date.has_value()) {
        Element title_header = div()
                                   .flex_col()
                                   .full_width()
                                   .gap(6.0f)
                                   .pb(16.0f)
                                   .shrink(0.0f);
        if (document.title.has_value()) {
            title_header.child(text(*document.title)
                                   .text_size(28.0f)
                                   .leading(1.25f)
                                   .font_weight(FontWeight::Bold)
                                   .text_color(to_bamboo_color(palette.text))
                                   .text_wrap(TextWrap::Wrap));
        }
        if (document.author.has_value()) {
            title_header.child(text(*document.author)
                                   .text_size(14.5f)
                                   .leading(1.4f)
                                   .text_color(to_bamboo_color(palette.text_2))
                                   .text_wrap(TextWrap::Wrap));
        }
        if (document.date.has_value()) {
            title_header.child(text(*document.date)
                                   .text_size(12.5f)
                                   .text_color(to_bamboo_color(palette.text_3))
                                   .text_wrap(TextWrap::Wrap));
        }
        prose_column.child(title_header);
        prose_column.child(
            div().full_width().pb(14.0f).shrink(0.0f).child(
                div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft))));
    }

    if (document.blocks.empty()) {
        prose_column.child(
            div()
                .py(24.0f)
                .child(text("Start writing in Source mode or open an included chapter.")
                           .text_size(14.5f)
                           .text_color(to_bamboo_color(palette.text_3))
                           .text_wrap(TextWrap::Wrap)));
    } else {
        for (const VisualBlock& block : document.blocks) {
            switch (block.kind) {
                case VisualBlockKind::Heading: {
                    float font_size = 15.0f;
                    float top_pad = 12.0f;
                    float bottom_pad = 4.0f;
                    if (block.heading_level == 0) {
                        font_size = 25.0f;
                        top_pad = 24.0f;
                        bottom_pad = 10.0f;
                    } else if (block.heading_level == 1) {
                        font_size = 20.5f;
                        top_pad = 20.0f;
                        bottom_pad = 8.0f;
                    } else if (block.heading_level == 2) {
                        font_size = 17.5f;
                        top_pad = 16.0f;
                        bottom_pad = 6.0f;
                    } else if (block.heading_level == 3) {
                        font_size = 15.5f;
                        top_pad = 12.0f;
                        bottom_pad = 4.0f;
                    }
                    const std::vector<TextRun> runs = build_visual_text_runs(
                        block.segments, palette, to_bamboo_color(palette.text), true);
                    prose_column.child(
                        div()
                            .full_width()
                            .pt(top_pad)
                            .pb(bottom_pad)
                            .shrink(0.0f)
                            .child(text("")
                                       .text_runs(runs)
                                       .text_size(font_size)
                                       .leading(1.3f)
                                       .text_wrap(TextWrap::Wrap)));
                    break;
                }
                case VisualBlockKind::Paragraph: {
                    const std::vector<TextRun> runs = build_visual_text_runs(
                        block.segments, palette, to_bamboo_color(palette.text), false);
                    prose_column.child(
                        div()
                            .full_width()
                            .pb(12.0f)
                            .shrink(0.0f)
                            .child(text("")
                                       .text_runs(runs)
                                       .text_size(15.5f)
                                       .leading(1.65f)
                                       .text_wrap(TextWrap::Wrap)));
                    break;
                }
                case VisualBlockKind::Abstract: {
                    const std::vector<TextRun> runs = build_visual_text_runs(
                        block.segments, palette, to_bamboo_color(palette.text_2), false);
                    Element abstract_box = div()
                                               .flex_col()
                                               .full_width()
                                               .my(12.0f)
                                               .px(18.0f)
                                               .py(14.0f)
                                               .gap(8.0f)
                                               .rounded(metrics::kRadiusMd)
                                               .bg(to_bamboo_color(palette.sidebar))
                                               .shrink(0.0f);
                    abstract_box.child(ui_label(
                        "ABSTRACT", 11.0f, to_bamboo_color(palette.text_3), FontWeight::Bold));
                    abstract_box.child(text("")
                                           .text_runs(runs)
                                           .text_size(14.5f)
                                           .leading(1.6f)
                                           .text_wrap(TextWrap::Wrap));
                    prose_column.child(abstract_box);
                    break;
                }
                case VisualBlockKind::ListItem: {
                    const std::string marker =
                        block.ordered_list ? (std::to_string(block.list_ordinal) + ".") : "\xE2\x80\xA2";
                    const std::vector<TextRun> runs = build_visual_text_runs(
                        block.segments, palette, to_bamboo_color(palette.text), false);
                    Element list_row = div()
                                           .flex()
                                           .items_start()
                                           .full_width()
                                           .pl(18.0f)
                                           .pb(6.0f)
                                           .gap(8.0f)
                                           .shrink(0.0f);
                    list_row.child(
                        div()
                            .w(px(18.0f))
                            .shrink(0.0f)
                            .child(ui_label(marker, 15.0f, to_bamboo_color(palette.text_2))));
                    list_row.child(
                        div()
                            .grow(1.0f)
                            .basis(px(0.0f))
                            .min_w(px(0.0f))
                            .child(text("")
                                       .text_runs(runs)
                                       .text_size(15.5f)
                                       .leading(1.6f)
                                       .text_wrap(TextWrap::Wrap)));
                    prose_column.child(list_row);
                    break;
                }
                case VisualBlockKind::Quote: {
                    const std::vector<TextRun> runs = build_visual_text_runs(
                        block.segments, palette, to_bamboo_color(palette.text_2), false);
                    Element quote_row = div()
                                            .flex()
                                            .items_stretch()
                                            .full_width()
                                            .my(10.0f)
                                            .gap(14.0f)
                                            .shrink(0.0f);
                    quote_row.child(
                        div()
                            .w(px(3.0f))
                            .rounded_full()
                            .bg(to_bamboo_color(palette.border))
                            .shrink(0.0f));
                    quote_row.child(
                        div()
                            .grow(1.0f)
                            .basis(px(0.0f))
                            .min_w(px(0.0f))
                            .child(text("")
                                       .text_runs(runs)
                                       .text_size(15.0f)
                                       .leading(1.6f)
                                       .text_wrap(TextWrap::Wrap)));
                    prose_column.child(quote_row);
                    break;
                }
                case VisualBlockKind::DisplayMath: {
                    Element math_card = div()
                                            .flex_col()
                                            .items_center()
                                            .full_width()
                                            .my(12.0f)
                                            .px(16.0f)
                                            .py(12.0f)
                                            .rounded(metrics::kRadiusMd)
                                            .bg(to_bamboo_color(palette.sidebar))
                                            .shrink(0.0f);
                    math_card.child(text(block.raw_text)
                                        .font_family("monospace")
                                        .text_size(13.0f)
                                        .leading(1.5f)
                                        .text_color(to_bamboo_color(palette.text_2))
                                        .text_wrap(TextWrap::Wrap));
                    prose_column.child(math_card);
                    break;
                }
                case VisualBlockKind::Code: {
                    Element code_card = div()
                                            .flex_col()
                                            .full_width()
                                            .my(12.0f)
                                            .px(14.0f)
                                            .py(12.0f)
                                            .rounded(metrics::kRadiusMd)
                                            .border(1.0f, to_bamboo_color(palette.border_soft))
                                            .bg(to_bamboo_color(palette.sidebar))
                                            .shrink(0.0f);
                    code_card.child(text(block.raw_text)
                                        .font_family("monospace")
                                        .text_size(12.5f)
                                        .leading(1.5f)
                                        .text_color(to_bamboo_color(palette.text_2))
                                        .text_wrap(TextWrap::Wrap));
                    prose_column.child(code_card);
                    break;
                }
                case VisualBlockKind::InputLink: {
                    const std::string target_relative_path = block.resolved_path;
                    Element link_card = div()
                                            .flex()
                                            .items_center()
                                            .justify_between()
                                            .full_width()
                                            .my(4.0f)
                                            .px(14.0f)
                                            .py(10.0f)
                                            .gap(12.0f)
                                            .rounded(metrics::kRadiusMd)
                                            .border(1.0f, to_bamboo_color(palette.border_soft))
                                            .bg(to_bamboo_color(palette.sidebar))
                                            .cursor(Cursor::Hand)
                                            .shrink(0.0f);
                    Style hover_style = link_card.style();
                    hover_style.bg = to_bamboo_color(palette.hover);
                    hover_style.border_color = to_bamboo_color(palette.border);
                    link_card.hover_style(hover_style);

                    Element title_stack =
                        div().flex_col().gap(2.0f).grow(1.0f).basis(px(0.0f)).min_w(px(0.0f));
                    title_stack.child(ui_label(
                        block.resolved_title,
                        15.0f,
                        to_bamboo_color(palette.text),
                        FontWeight::SemiBold));
                    Element path_label = ui_label(
                        target_relative_path,
                        11.0f,
                        to_bamboo_color(palette.text_3),
                        FontWeight::Regular);
                    path_label.font_family("monospace");
                    title_stack.child(path_label);

                    link_card.child(title_stack);
                    link_card.child(svg_icon(
                        icons::kChevronRight, 15.0f, to_bamboo_color(palette.text_3)));

                    link_card.on_click([&ui, latex_controller, target_relative_path]() {
                        if (latex_controller->open_tex_file(target_relative_path)) {
                            ui.state().set_string(
                                kLatexViewLayoutConfig.active_file_state_key,
                                target_relative_path);
                            ui.state().set_string(
                                kLatexViewLayoutConfig.editor_reload_epoch_key,
                                std::to_string(latex_controller->source_revision()));
                            ui.request_repaint();
                        }
                    });
                    prose_column.child(link_card);
                    break;
                }
            }
        }
    }

    scroll_surface.child(prose_column);
    return scroll_surface;
}

}  // namespace cowriter::ui
