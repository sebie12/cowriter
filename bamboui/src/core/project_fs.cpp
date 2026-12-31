#include "core/project_fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <limits>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

#include "core/text_utils.hpp"

namespace cowriter::project_fs {

namespace {

namespace fs = std::filesystem;

constexpr std::array<std::string_view, 3> kIgnoredDirectories = {
    "node_modules",
    "__pycache__",
    ".venv",
};

constexpr std::array<std::string_view, 19> kTextExtensions = {
    "tex", "bib", "sty", "cls", "bst", "def", "cfg", "dtx", "ins",
    "txt", "md",  "csv", "json", "yaml", "yml", "toml", "log", "aux", "bbl",
};

constexpr std::array<std::string_view, 6> kImageExtensions = {
    "png", "jpg", "jpeg", "webp", "gif", "svg",
};

constexpr std::array<std::string_view, 6> kDefaultImageDirectories = {
    "Figuras", "figures", "images", "img", "assets", "Setup",
};

bool is_ignored_directory(std::string_view name) noexcept {
    return std::find(kIgnoredDirectories.begin(), kIgnoredDirectories.end(), name) !=
           kIgnoredDirectories.end();
}

std::string normalize_forward_slashes(std::string_view path_text) {
    std::string normalized(path_text);
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    return normalized;
}

std::string_view strip_leading_dot_slash(std::string_view path_text) noexcept {
    while (path_text.starts_with("./")) {
        path_text.remove_prefix(2);
    }
    return path_text;
}

std::string_view extension_without_dot(std::string_view path_text) noexcept {
    const std::string_view normalized = path_text;
    const std::size_t slash_position = normalized.find_last_of("/\\");
    const std::string_view filename = slash_position == std::string_view::npos
                                          ? normalized
                                          : normalized.substr(slash_position + 1);
    const std::size_t dot_position = filename.find_last_of('.');
    if (dot_position == std::string_view::npos || dot_position == 0 ||
        dot_position + 1 >= filename.size()) {
        return {};
    }
    return filename.substr(dot_position + 1);
}

std::string_view basename_view(std::string_view path_text) noexcept {
    const std::size_t slash_position = path_text.find_last_of("/\\");
    if (slash_position == std::string_view::npos) {
        return path_text;
    }
    return path_text.substr(slash_position + 1);
}

std::string_view stem_view(std::string_view path_text) noexcept {
    const std::string_view filename = basename_view(path_text);
    const std::size_t dot_position = filename.find_last_of('.');
    if (dot_position == std::string_view::npos || dot_position == 0) {
        return filename;
    }
    return filename.substr(0, dot_position);
}

bool has_extension_in_list(
    std::string_view path_text, const auto& allowed_extensions) noexcept {
    const std::string_view extension = extension_without_dot(path_text);
    if (extension.empty()) {
        return false;
    }
    for (const std::string_view allowed : allowed_extensions) {
        if (TextUtils::equals_ignore_case_ascii(extension, allowed)) {
            return true;
        }
    }
    return false;
}

bool is_tex_name(std::string_view name) noexcept {
    const std::string_view extension = extension_without_dot(name);
    return !extension.empty() && TextUtils::equals_ignore_case_ascii(extension, "tex");
}

bool is_bib_name(std::string_view name) noexcept {
    const std::string_view extension = extension_without_dot(name);
    return !extension.empty() && TextUtils::equals_ignore_case_ascii(extension, "bib");
}

bool is_raster_image_path(const fs::path& file_path) noexcept {
    return has_extension_in_list(file_path.string(), kImageExtensions);
}

bool is_ascii_alpha(unsigned char character) noexcept {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
}

bool is_ascii_alnum(unsigned char character) noexcept {
    return is_ascii_alpha(character) || (character >= '0' && character <= '9');
}

// Component-wise path containment check (avoids prefix bugs like /tmp/a matching /tmp/ab).
bool is_path_within(const fs::path& candidate, const fs::path& root) {
    auto candidate_component = candidate.begin();
    auto root_component = root.begin();
    for (; root_component != root.end(); ++root_component, ++candidate_component) {
        if (candidate_component == candidate.end() || *candidate_component != *root_component) {
            return false;
        }
    }
    return true;
}

bool is_strictly_inside(const fs::path& candidate, const fs::path& root) {
    return candidate != root && is_path_within(candidate, root);
}

FsResult<fs::path> project_directory(std::string_view raw_path) {
    if (raw_path.empty() || raw_path.find('\0') != std::string_view::npos) {
        return FsResult<fs::path>::failure("Project directory must be an absolute path.");
    }
    const fs::path input_path(raw_path);
    if (!input_path.is_absolute()) {
        return FsResult<fs::path>::failure("Project directory must be an absolute path.");
    }
    std::error_code error_code;
    const fs::path canonical_directory = fs::canonical(input_path, error_code);
    if (error_code) {
        return FsResult<fs::path>::failure(
            "Could not open project directory '" + std::string(raw_path) +
            "': " + error_code.message());
    }
    if (!fs::is_directory(canonical_directory, error_code) || error_code) {
        return FsResult<fs::path>::failure(
            "Project path '" + std::string(raw_path) + "' is not a directory.");
    }
    return FsResult<fs::path>::success(canonical_directory);
}

FsResult<fs::path> validate_relative_path(std::string_view relative_path) {
    if (relative_path.empty() || relative_path.find('\0') != std::string_view::npos) {
        return FsResult<fs::path>::failure("Invalid relative path.");
    }
    const std::string normalized = normalize_forward_slashes(relative_path);
    const fs::path parsed_path(normalized);
    if (parsed_path.is_absolute() || normalized.starts_with('/')) {
        return FsResult<fs::path>::failure(
            "Path must be relative to the project directory.");
    }
    fs::path clean_path;
    for (const fs::path& component : parsed_path) {
        const std::string part = component.string();
        if (part.empty() || part == ".") {
            continue;
        }
        if (part == ".." || part == "/") {
            return FsResult<fs::path>::failure("Path escapes the project directory.");
        }
        clean_path /= component;
    }
    if (clean_path.empty()) {
        return FsResult<fs::path>::failure("Invalid relative path.");
    }
    return FsResult<fs::path>::success(clean_path);
}

// Rejects any symlink component along an existing path before returning the canonical path.
FsResult<fs::path> resolve_existing(
    const fs::path& root_directory,
    std::string_view relative_path,
    bool reject_symlinks = false) {
    const FsResult<fs::path> clean_result = validate_relative_path(relative_path);
    if (!clean_result.ok()) {
        return clean_result;
    }
    if (reject_symlinks) {
        fs::path current = root_directory;
        for (const fs::path& component : *clean_result.value) {
            current /= component;
            std::error_code status_error;
            const fs::file_status entry_status = fs::symlink_status(current, status_error);
            if (status_error) {
                return FsResult<fs::path>::failure(
                    "Could not resolve '" + std::string(relative_path) +
                    "': " + status_error.message());
            }
            if (fs::is_symlink(entry_status)) {
                return FsResult<fs::path>::failure(
                    "Symlinks are not allowed in project paths.");
            }
        }
    }
    std::error_code canonical_error;
    const fs::path resolved =
        fs::canonical(root_directory / *clean_result.value, canonical_error);
    if (canonical_error) {
        return FsResult<fs::path>::failure(
            "Could not resolve '" + std::string(relative_path) +
            "': " + canonical_error.message());
    }
    if (!is_strictly_inside(resolved, root_directory)) {
        return FsResult<fs::path>::failure("Path escapes the project directory.");
    }
    return FsResult<fs::path>::success(resolved);
}

FsResult<fs::path> resolve_target(
    const fs::path& root_directory, std::string_view relative_path) {
    const FsResult<fs::path> clean_result = validate_relative_path(relative_path);
    if (!clean_result.ok()) {
        return clean_result;
    }
    fs::path current = root_directory;
    std::vector<fs::path> missing_components;
    for (const fs::path& component : *clean_result.value) {
        if (missing_components.empty()) {
            const fs::path candidate = current / component;
            std::error_code status_error;
            const fs::file_status entry_status = fs::symlink_status(candidate, status_error);
            if (!status_error && entry_status.type() != fs::file_type::not_found) {
                if (fs::is_symlink(entry_status)) {
                    return FsResult<fs::path>::failure(
                        "Symlinks are not allowed in project paths.");
                }
                std::error_code canonical_error;
                const fs::path canonical_candidate = fs::canonical(candidate, canonical_error);
                if (canonical_error) {
                    return FsResult<fs::path>::failure(
                        "Could not resolve '" + candidate.string() +
                        "': " + canonical_error.message());
                }
                if (!is_path_within(canonical_candidate, root_directory)) {
                    return FsResult<fs::path>::failure("Path escapes the project directory.");
                }
                current = canonical_candidate;
                continue;
            }
        }
        missing_components.push_back(component);
    }
    for (const fs::path& part : missing_components) {
        current /= part;
    }
    if (!is_strictly_inside(current, root_directory)) {
        return FsResult<fs::path>::failure("Path escapes the project directory.");
    }
    return FsResult<fs::path>::success(current);
}

bool compare_case_insensitive(std::string_view first, std::string_view second) {
    const std::string first_lower = TextUtils::to_lower_ascii(first);
    const std::string second_lower = TextUtils::to_lower_ascii(second);
    if (first_lower != second_lower) {
        return first_lower < second_lower;
    }
    return first < second;
}

std::string strip_tex_comments(std::string_view source) {
    std::string output;
    output.reserve(source.size());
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
        output.append(line.substr(0, cut_position));
        output.push_back('\n');
        if (newline_position == std::string_view::npos) {
            break;
        }
        line_start = newline_position + 1;
    }
    return output;
}

std::string fold_diacritics_ascii_lower(std::string_view text) {
    std::string folded;
    folded.reserve(text.size());
    std::size_t index = 0;
    while (index < text.size()) {
        const auto byte = static_cast<unsigned char>(text[index]);
        if (byte == 0xC3 && index + 1 < text.size()) {
            const auto next_byte = static_cast<unsigned char>(text[index + 1]);
            char mapped = 0;
            switch (next_byte) {
                case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4:
                case 0x80: case 0x81: case 0x82: case 0x83: case 0x84:
                    mapped = 'a';
                    break;
                case 0xA8: case 0xA9: case 0xAA: case 0xAB:
                case 0x88: case 0x89: case 0x8A: case 0x8B:
                    mapped = 'e';
                    break;
                case 0xAC: case 0xAD: case 0xAE: case 0xAF:
                case 0x8C: case 0x8D: case 0x8E: case 0x8F:
                    mapped = 'i';
                    break;
                case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6:
                case 0x92: case 0x93: case 0x94: case 0x95: case 0x96:
                    mapped = 'o';
                    break;
                case 0xB9: case 0xBA: case 0xBB: case 0xBC:
                case 0x99: case 0x9A: case 0x9B: case 0x9C:
                    mapped = 'u';
                    break;
                case 0xA7: case 0x87:
                    mapped = 'c';
                    break;
                case 0xB1: case 0x91:
                    mapped = 'n';
                    break;
                default:
                    break;
            }
            if (mapped != 0) {
                folded.push_back(mapped);
                index += 2;
                continue;
            }
        }
        folded.push_back(TextUtils::to_lower_ascii_char(text[index]));
        ++index;
    }
    return folded;
}

void append_utf8_accent(std::string& output, char accent_kind, char base_letter) {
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

std::string simplify_inline_tex_heading(std::string_view raw_heading) {
    std::string output;
    output.reserve(raw_heading.size());
    std::size_t index = 0;
    while (index < raw_heading.size()) {
        const char current_char = raw_heading[index];
        if (current_char == '\\' && index + 1 < raw_heading.size()) {
            const char next_char = raw_heading[index + 1];
            const bool is_accent_symbol = next_char == '\'' || next_char == '`' ||
                                          next_char == '^' || next_char == '~' ||
                                          next_char == '"';
            const bool is_cedilla = next_char == 'c' && index + 2 < raw_heading.size() &&
                                    raw_heading[index + 2] == '{';
            if (is_accent_symbol || is_cedilla) {
                std::size_t arg_index = index + 2;
                while (arg_index < raw_heading.size() &&
                       TextUtils::is_ascii_whitespace(raw_heading[arg_index])) {
                    ++arg_index;
                }
                if (arg_index < raw_heading.size() && raw_heading[arg_index] == '{') {
                    if (arg_index + 2 < raw_heading.size() &&
                        raw_heading[arg_index + 2] == '}') {
                        append_utf8_accent(output, next_char, raw_heading[arg_index + 1]);
                        index = arg_index + 3;
                        continue;
                    }
                } else if (arg_index < raw_heading.size() && is_accent_symbol) {
                    append_utf8_accent(output, next_char, raw_heading[arg_index]);
                    index = arg_index + 1;
                    continue;
                }
            }
            if (is_ascii_alpha(static_cast<unsigned char>(next_char))) {
                std::size_t command_end = index + 1;
                while (command_end < raw_heading.size() &&
                       is_ascii_alpha(static_cast<unsigned char>(raw_heading[command_end]))) {
                    ++command_end;
                }
                index = command_end;
                continue;
            }
            if (next_char == '{' || next_char == '}' || next_char == '%' ||
                next_char == '&' || next_char == '_' || next_char == '#') {
                output.push_back(next_char);
                index += 2;
                continue;
            }
            index += 2;
            continue;
        }
        if (current_char == '{' || current_char == '}') {
            ++index;
            continue;
        }
        output.push_back(current_char);
        ++index;
    }
    return TextUtils::collapse_whitespace(output);
}

FsStatus collect_latex_files_recursive(
    const fs::path& directory,
    const fs::path& relative_prefix,
    std::vector<ProjectSourceFile>& output_files) {
    std::error_code dir_error;
    for (const fs::directory_entry& entry : fs::directory_iterator(directory, dir_error)) {
        if (dir_error) {
            return FsStatus::failure(
                "Could not read project directory '" + directory.string() +
                "': " + dir_error.message());
        }
        const std::string entry_name = entry.path().filename().string();
        std::error_code status_error;
        const fs::file_status entry_status = fs::symlink_status(entry.path(), status_error);
        if (status_error) {
            return FsStatus::failure(
                "Could not inspect '" + entry.path().string() +
                "': " + status_error.message());
        }
        if (fs::is_symlink(entry_status)) {
            continue;
        }
        const fs::path relative_path = relative_prefix / entry_name;
        if (fs::is_directory(entry_status) && !entry_name.starts_with('.')) {
            const FsStatus child_status =
                collect_latex_files_recursive(entry.path(), relative_path, output_files);
            if (!child_status.ok()) {
                return child_status;
            }
        } else if (fs::is_regular_file(entry_status) && is_tex_name(entry_name)) {
            output_files.push_back(ProjectSourceFile{
                entry_name,
                normalize_forward_slashes(relative_path.string()),
            });
        }
    }
    if (dir_error) {
        return FsStatus::failure(
            "Could not read project directory '" + directory.string() +
            "': " + dir_error.message());
    }
    return FsStatus::success();
}

FsStatus collect_tree_recursive(
    const fs::path& directory,
    const fs::path& relative_prefix,
    std::vector<FileTreeNode>& output_nodes) {
    std::error_code dir_error;
    for (const fs::directory_entry& entry : fs::directory_iterator(directory, dir_error)) {
        if (dir_error) {
            return FsStatus::failure(
                "Could not read project directory '" + directory.string() +
                "': " + dir_error.message());
        }
        const std::string entry_name = entry.path().filename().string();
        std::error_code status_error;
        const fs::file_status entry_status = fs::symlink_status(entry.path(), status_error);
        if (status_error) {
            return FsStatus::failure(
                "Could not inspect '" + entry.path().string() +
                "': " + status_error.message());
        }
        if (fs::is_symlink(entry_status)) {
            continue;
        }
        const fs::path relative_path = relative_prefix / entry_name;
        const std::string relative_text = normalize_forward_slashes(relative_path.string());
        if (fs::is_directory(entry_status)) {
            if (entry_name.starts_with('.') || is_ignored_directory(entry_name)) {
                continue;
            }
            std::vector<FileTreeNode> children;
            const FsStatus child_status =
                collect_tree_recursive(entry.path(), relative_path, children);
            if (!child_status.ok()) {
                return child_status;
            }
            output_nodes.push_back(FileTreeNode{
                entry_name,
                relative_text,
                EntryKind::Directory,
                std::move(children),
            });
        } else if (fs::is_regular_file(entry_status)) {
            output_nodes.push_back(FileTreeNode{
                entry_name,
                relative_text,
                EntryKind::File,
                {},
            });
        }
    }
    if (dir_error) {
        return FsStatus::failure(
            "Could not read project directory '" + directory.string() +
            "': " + dir_error.message());
    }
    std::sort(output_nodes.begin(), output_nodes.end(),
              [](const FileTreeNode& first, const FileTreeNode& second) {
                  const bool first_is_dir = first.kind == EntryKind::Directory;
                  const bool second_is_dir = second.kind == EntryKind::Directory;
                  if (first_is_dir != second_is_dir) {
                      return first_is_dir > second_is_dir;
                  }
                  return compare_case_insensitive(first.name, second.name);
              });
    return FsStatus::success();
}

void collect_tree_files_flat(
    const std::vector<FileTreeNode>& nodes, std::vector<ProjectSourceFile>& output_files) {
    for (const FileTreeNode& node : nodes) {
        if (node.kind == EntryKind::Directory) {
            collect_tree_files_flat(node.children, output_files);
        } else {
            output_files.push_back(ProjectSourceFile{node.name, node.relative_path});
        }
    }
}

void collect_image_files_recursive(
    const fs::path& directory,
    const fs::path& relative_prefix,
    std::vector<std::pair<std::string, fs::path>>& output_images) {
    std::error_code dir_error;
    for (const fs::directory_entry& entry : fs::directory_iterator(directory, dir_error)) {
        if (dir_error) {
            return;
        }
        const std::string entry_name = entry.path().filename().string();
        std::error_code status_error;
        const fs::file_status entry_status = fs::symlink_status(entry.path(), status_error);
        if (status_error || fs::is_symlink(entry_status)) {
            continue;
        }
        const fs::path relative_path = relative_prefix / entry_name;
        if (fs::is_directory(entry_status)) {
            if (entry_name.starts_with('.') || is_ignored_directory(entry_name)) {
                continue;
            }
            collect_image_files_recursive(entry.path(), relative_path, output_images);
        } else if (fs::is_regular_file(entry_status) && is_raster_image_path(entry.path())) {
            output_images.emplace_back(
                normalize_forward_slashes(relative_path.string()), entry.path());
        }
    }
}

void push_image_variants(std::vector<std::string>& candidates, std::string_view base_path) {
    const std::string normalized = normalize_forward_slashes(TextUtils::trim_view(base_path));
    const std::string_view clean = strip_leading_dot_slash(normalized);
    if (clean.empty()) {
        return;
    }
    candidates.emplace_back(clean);
    if (extension_without_dot(clean).empty()) {
        for (const std::string_view extension : kImageExtensions) {
            std::string candidate;
            candidate.reserve(clean.size() + 1 + extension.size());
            candidate.append(clean);
            candidate.push_back('.');
            candidate.append(extension);
            candidates.push_back(std::move(candidate));
        }
    }
}

std::vector<std::string> extract_command_braced_args(
    std::string_view source, const std::vector<std::string_view>& commands) {
    std::vector<std::string> arguments;
    for (const std::string_view command : commands) {
        std::size_t search_from = 0;
        while (search_from < source.size()) {
            const std::size_t command_pos = source.find(command, search_from);
            if (command_pos == std::string_view::npos) {
                break;
            }
            std::size_t after = command_pos + command.size();
            if (after < source.size() &&
                is_ascii_alpha(static_cast<unsigned char>(source[after]))) {
                search_from = after;
                continue;
            }
            if (after < source.size() && source[after] == '*') {
                ++after;
            }
            while (after < source.size() && TextUtils::is_ascii_whitespace(source[after])) {
                ++after;
            }
            if (after < source.size() && source[after] == '[') {
                std::size_t bracket_depth = 0;
                std::size_t scan_index = after;
                while (scan_index < source.size()) {
                    if (source[scan_index] == '[') {
                        ++bracket_depth;
                    } else if (source[scan_index] == ']') {
                        --bracket_depth;
                        if (bracket_depth == 0) {
                            after = scan_index + 1;
                            break;
                        }
                    }
                    ++scan_index;
                }
                while (after < source.size() && TextUtils::is_ascii_whitespace(source[after])) {
                    ++after;
                }
            }
            if (after < source.size() && source[after] == '{') {
                std::size_t brace_depth = 0;
                std::optional<std::size_t> close_position;
                std::size_t scan_index = after;
                while (scan_index < source.size()) {
                    if (source[scan_index] == '\\') {
                        scan_index += 2;
                        continue;
                    }
                    if (source[scan_index] == '{') {
                        ++brace_depth;
                    } else if (source[scan_index] == '}') {
                        --brace_depth;
                        if (brace_depth == 0) {
                            close_position = scan_index;
                            break;
                        }
                    }
                    ++scan_index;
                }
                if (close_position.has_value()) {
                    arguments.emplace_back(
                        source.substr(after + 1, *close_position - (after + 1)));
                    search_from = *close_position + 1;
                    continue;
                }
            }
            search_from = after;
        }
    }
    return arguments;
}

void collect_include_order(
    std::string_view root,
    const std::string& relative_path,
    std::size_t depth,
    std::unordered_set<std::string>& visited,
    std::unordered_map<std::string, std::size_t>& include_order) {
    if (depth > 6 || !visited.insert(relative_path).second) {
        return;
    }
    const std::size_t next_index = include_order.size();
    include_order.emplace(relative_path, next_index);
    const FsResult<std::string> source_result = read_project_file(root, relative_path);
    if (!source_result.ok()) {
        return;
    }
    const std::string stripped = strip_tex_comments(*source_result.value);
    const std::vector<std::string> includes =
        extract_command_braced_args(stripped, {"\\input", "\\include"});
    for (const std::string& target : includes) {
        const std::optional<std::string> resolved =
            resolve_included_tex(root, relative_path, TextUtils::trim_view(target));
        if (resolved.has_value()) {
            collect_include_order(root, *resolved, depth + 1, visited, include_order);
        }
    }
}

bool file_has_section_command(std::string_view root, std::string_view relative_path) {
    const FsResult<std::string> source_result = read_project_file(root, relative_path);
    if (!source_result.ok()) {
        return false;
    }
    const std::string stripped = strip_tex_comments(*source_result.value);
    std::size_t index = 0;
    while (index < stripped.size()) {
        if (stripped[index] == '\\') {
            const std::size_t start = index + 1;
            if (start < stripped.size() &&
                is_ascii_alpha(static_cast<unsigned char>(stripped[start]))) {
                std::size_t end = start;
                while (end < stripped.size() &&
                       is_ascii_alpha(static_cast<unsigned char>(stripped[end]))) {
                    ++end;
                }
                const std::string_view command(stripped.data() + start, end - start);
                if (command == "chapter" || command == "section") {
                    return true;
                }
                index = end;
                continue;
            }
            index = std::min(index + 2, stripped.size());
            continue;
        }
        ++index;
    }
    return false;
}

std::pair<std::string, std::vector<std::string>> tokenize_tex_path(std::string_view relative_path) {
    std::string without_extension = normalize_forward_slashes(relative_path);
    const std::size_t slash_position = without_extension.find_last_of('/');
    const std::size_t dot_position = without_extension.find_last_of('.');
    if (dot_position != std::string::npos &&
        (slash_position == std::string::npos || dot_position > slash_position)) {
        without_extension.resize(dot_position);
    }
    const std::string folded = fold_diacritics_ascii_lower(without_extension);
    std::vector<std::string> tokens;
    std::size_t token_start = 0;
    for (std::size_t index = 0; index <= folded.size(); ++index) {
        const bool is_delimiter =
            index == folded.size() || !is_ascii_alnum(static_cast<unsigned char>(folded[index]));
        if (is_delimiter) {
            if (index > token_start) {
                tokens.push_back(folded.substr(token_start, index - token_start));
            }
            token_start = index + 1;
        }
    }
    return {folded, std::move(tokens)};
}

template <std::size_t ExactCount, std::size_t PrefixCount>
bool matches_any_keyword(
    std::string_view folded_path,
    const std::vector<std::string>& tokens,
    const std::array<std::string_view, ExactCount>& exact_keywords,
    const std::array<std::string_view, PrefixCount>& prefix_keywords) {
    for (const std::string& token : tokens) {
        for (const std::string_view exact_word : exact_keywords) {
            if (token == exact_word) {
                return true;
            }
        }
        for (const std::string_view prefix_word : prefix_keywords) {
            if (token.starts_with(prefix_word)) {
                return true;
            }
        }
    }
    for (const std::string_view prefix_word : prefix_keywords) {
        if (prefix_word.size() >= 6 && folded_path.find(prefix_word) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

void collect_manuscript_nodes(
    const std::vector<FileTreeNode>& nodes,
    std::vector<std::pair<std::string, std::string>>& output_entries) {
    for (const FileTreeNode& node : nodes) {
        if (node.kind == EntryKind::Directory) {
            collect_manuscript_nodes(node.children, output_entries);
        } else if (is_tex_file(node.relative_path) || is_image_file(node.relative_path)) {
            output_entries.emplace_back(node.relative_path, node.name);
        }
    }
}

void collect_tex_sources(
    std::string_view root,
    const fs::path& root_directory,
    const std::string& relative_path,
    std::size_t depth,
    std::unordered_set<std::string>& visited,
    std::vector<std::pair<std::string, std::string>>& output_sources) {
    if (depth > 3 || !visited.insert(relative_path).second) {
        return;
    }
    const FsResult<fs::path> full_result = resolve_existing(root_directory, relative_path);
    if (!full_result.ok()) {
        return;
    }
    std::ifstream file_stream(*full_result.value, std::ios::binary);
    if (!file_stream) {
        return;
    }
    std::string content(
        (std::istreambuf_iterator<char>(file_stream)),
        std::istreambuf_iterator<char>());
    const std::string stripped = strip_tex_comments(content);
    const std::vector<std::string> includes =
        extract_command_braced_args(stripped, {"\\input", "\\include"});
    output_sources.emplace_back(relative_path, stripped);
    for (const std::string& target : includes) {
        const std::optional<std::string> resolved =
            resolve_included_tex(root, relative_path, target);
        if (resolved.has_value()) {
            collect_tex_sources(root, root_directory, *resolved, depth + 1, visited, output_sources);
        }
    }
}

FsStatus collect_bib_files_recursive(
    const fs::path& directory,
    const fs::path& relative_prefix,
    std::vector<std::string>& output_files) {
    std::error_code dir_error;
    for (const fs::directory_entry& entry : fs::directory_iterator(directory, dir_error)) {
        if (dir_error) {
            return FsStatus::failure(
                "Could not read project directory '" + directory.string() +
                "': " + dir_error.message());
        }
        const std::string entry_name = entry.path().filename().string();
        std::error_code status_error;
        const fs::file_status entry_status = fs::symlink_status(entry.path(), status_error);
        if (status_error) {
            return FsStatus::failure(
                "Could not inspect '" + entry.path().string() +
                "': " + status_error.message());
        }
        if (fs::is_symlink(entry_status)) {
            continue;
        }
        const fs::path relative_path = relative_prefix / entry_name;
        if (fs::is_directory(entry_status)) {
            if (entry_name.starts_with('.') || is_ignored_directory(entry_name)) {
                continue;
            }
            const FsStatus child_status =
                collect_bib_files_recursive(entry.path(), relative_path, output_files);
            if (!child_status.ok()) {
                return child_status;
            }
        } else if (fs::is_regular_file(entry_status) && is_bib_name(entry_name)) {
            output_files.push_back(normalize_forward_slashes(relative_path.string()));
        }
    }
    if (dir_error) {
        return FsStatus::failure(
            "Could not read project directory '" + directory.string() +
            "': " + dir_error.message());
    }
    return FsStatus::success();
}

std::optional<int> compute_subsequence_bonus(
    std::string_view haystack, std::string_view needle) noexcept {
    std::size_t needle_index = 0;
    int score = 0;
    int consecutive_run = 0;
    for (std::size_t haystack_index = 0;
         haystack_index < haystack.size() && needle_index < needle.size();
         ++haystack_index) {
        if (haystack[haystack_index] == needle[needle_index]) {
            const bool is_boundary =
                haystack_index == 0 ||
                haystack[haystack_index - 1] == '/' ||
                haystack[haystack_index - 1] == '_' ||
                haystack[haystack_index - 1] == '-' ||
                haystack[haystack_index - 1] == '.';
            score += 10 + (consecutive_run * 8) + (is_boundary ? 12 : 0);
            ++consecutive_run;
            ++needle_index;
        } else {
            consecutive_run = 0;
        }
    }
    if (needle_index != needle.size()) {
        return std::nullopt;
    }
    return score;
}

std::optional<int> score_quick_open_match(
    std::string_view folded_name,
    std::string_view folded_path,
    std::string_view folded_query) noexcept {
    if (folded_query.empty()) {
        return 0;
    }
    if (folded_name == folded_query) {
        return 10000 - static_cast<int>(folded_path.size());
    }
    if (folded_path == folded_query) {
        return 9500 - static_cast<int>(folded_path.size());
    }
    if (folded_name.starts_with(folded_query)) {
        return 8000 - static_cast<int>(folded_name.size() - folded_query.size()) -
               static_cast<int>(folded_path.size());
    }
    const std::size_t name_hit = folded_name.find(folded_query);
    if (name_hit != std::string_view::npos) {
        return 6000 - static_cast<int>(name_hit * 4) - static_cast<int>(folded_path.size());
    }
    const std::size_t path_hit = folded_path.find(folded_query);
    if (path_hit != std::string_view::npos) {
        return 4000 - static_cast<int>(path_hit) - static_cast<int>(folded_path.size());
    }
    if (const std::optional<int> name_fuzzy =
            compute_subsequence_bonus(folded_name, folded_query);
        name_fuzzy.has_value()) {
        return 2000 + *name_fuzzy - static_cast<int>(folded_path.size());
    }
    if (const std::optional<int> path_fuzzy =
            compute_subsequence_bonus(folded_path, folded_query);
        path_fuzzy.has_value()) {
        return 1000 + *path_fuzzy - static_cast<int>(folded_path.size());
    }
    return std::nullopt;
}

bool is_valid_utf8(std::string_view text) noexcept {
    std::size_t index = 0;
    while (index < text.size()) {
        const auto lead = static_cast<unsigned char>(text[index]);
        if (lead <= 0x7F) {
            ++index;
        } else if ((lead & 0xE0) == 0xC0) {
            if (index + 1 >= text.size()) return false;
            const auto second = static_cast<unsigned char>(text[index + 1]);
            if ((second & 0xC0) != 0x80 || lead < 0xC2) return false;
            index += 2;
        } else if ((lead & 0xF0) == 0xE0) {
            if (index + 2 >= text.size()) return false;
            const auto second = static_cast<unsigned char>(text[index + 1]);
            const auto third = static_cast<unsigned char>(text[index + 2]);
            if ((second & 0xC0) != 0x80 || (third & 0xC0) != 0x80) return false;
            if (lead == 0xE0 && second < 0xA0) return false;
            if (lead == 0xED && second >= 0xA0) return false;
            index += 3;
        } else if ((lead & 0xF8) == 0xF0) {
            if (index + 3 >= text.size()) return false;
            const auto second = static_cast<unsigned char>(text[index + 1]);
            const auto third = static_cast<unsigned char>(text[index + 2]);
            const auto fourth = static_cast<unsigned char>(text[index + 3]);
            if ((second & 0xC0) != 0x80 || (third & 0xC0) != 0x80 || (fourth & 0xC0) != 0x80) {
                return false;
            }
            if (lead == 0xF0 && second < 0x90) return false;
            if (lead > 0xF4 || (lead == 0xF4 && second >= 0x90)) return false;
            index += 4;
        } else {
            return false;
        }
    }
    return true;
}

std::string parent_directory_string(std::string_view relative_path) {
    const std::string normalized = normalize_forward_slashes(relative_path);
    const std::size_t slash_position = normalized.find_last_of('/');
    if (slash_position == std::string::npos) {
        return {};
    }
    return normalized.substr(0, slash_position);
}

std::string join_forward_slashes(std::string_view parent, std::string_view child) {
    if (parent.empty()) {
        return std::string(child);
    }
    std::string combined;
    combined.reserve(parent.size() + 1 + child.size());
    combined.append(parent);
    combined.push_back('/');
    combined.append(child);
    return combined;
}

std::string relative_from_root_string(const fs::path& full_path, const fs::path& root_directory) {
    std::error_code rel_error;
    const fs::path relative_path = fs::relative(full_path, root_directory, rel_error);
    if (rel_error) {
        return {};
    }
    return normalize_forward_slashes(relative_path.string());
}

}  // namespace

// ── ProjectFileIndex ────────────────────────────────────────────────────────

ProjectFileIndex ProjectFileIndex::from_tree(const std::vector<FileTreeNode>& tree) {
    ProjectFileIndex index;
    std::vector<ProjectSourceFile> collected;
    collect_tree_files_flat(tree, collected);
    index.indexed_.reserve(collected.size());
    for (ProjectSourceFile& file_entry : collected) {
        const std::string folded_name = TextUtils::to_lower_ascii(file_entry.name);
        const std::string folded_path = TextUtils::to_lower_ascii(file_entry.relative_path);
        index.indexed_.push_back(IndexedFile{
            std::move(file_entry),
            folded_name,
            folded_path,
        });
    }
    std::sort(index.indexed_.begin(), index.indexed_.end(),
              [](const IndexedFile& first, const IndexedFile& second) {
                  if (first.folded_path != second.folded_path) {
                      return first.folded_path < second.folded_path;
                  }
                  return first.entry.relative_path < second.entry.relative_path;
              });
    index.rebuild_public_cache();
    return index;
}

FsResult<ProjectFileIndex> ProjectFileIndex::from_root(std::string_view root) {
    const FsResult<std::vector<FileTreeNode>> tree_result = list_project_tree(root);
    if (!tree_result.ok()) {
        return FsResult<ProjectFileIndex>::failure(*tree_result.error);
    }
    return FsResult<ProjectFileIndex>::success(from_tree(*tree_result.value));
}

void ProjectFileIndex::clear() {
    files_.clear();
    indexed_.clear();
}

void ProjectFileIndex::upsert(std::string_view relative_path) {
    const std::string normalized =
        std::string(strip_leading_dot_slash(normalize_forward_slashes(relative_path)));
    if (normalized.empty()) {
        return;
    }
    const std::string name(basename_view(normalized));
    const std::string folded_name = TextUtils::to_lower_ascii(name);
    const std::string folded_path = TextUtils::to_lower_ascii(normalized);

    auto existing = std::find_if(indexed_.begin(), indexed_.end(),
                                 [&normalized](const IndexedFile& item) {
                                     return item.entry.relative_path == normalized;
                                 });
    if (existing != indexed_.end()) {
        existing->entry.name = name;
        existing->folded_name = folded_name;
        existing->folded_path = folded_path;
        return;
    }

    IndexedFile new_item{ProjectSourceFile{name, normalized}, folded_name, folded_path};
    const auto insert_position =
        std::lower_bound(indexed_.begin(), indexed_.end(), new_item,
                         [](const IndexedFile& first, const IndexedFile& second) {
                             if (first.folded_path != second.folded_path) {
                                 return first.folded_path < second.folded_path;
                             }
                             return first.entry.relative_path < second.entry.relative_path;
                         });
    indexed_.insert(insert_position, std::move(new_item));
    rebuild_public_cache();
}

void ProjectFileIndex::remove(std::string_view relative_path) {
    const std::string normalized =
        std::string(strip_leading_dot_slash(normalize_forward_slashes(relative_path)));
    if (normalized.empty()) {
        return;
    }
    const std::string directory_prefix = normalized + "/";
    const auto new_end = std::remove_if(
        indexed_.begin(), indexed_.end(),
        [&normalized, &directory_prefix](const IndexedFile& item) {
            return item.entry.relative_path == normalized ||
                   item.entry.relative_path.starts_with(directory_prefix);
        });
    if (new_end != indexed_.end()) {
        indexed_.erase(new_end, indexed_.end());
        rebuild_public_cache();
    }
}

void ProjectFileIndex::rename(
    std::string_view old_relative_path, std::string_view new_relative_path) {
    const std::string old_normalized =
        std::string(strip_leading_dot_slash(normalize_forward_slashes(old_relative_path)));
    const std::string new_normalized =
        std::string(strip_leading_dot_slash(normalize_forward_slashes(new_relative_path)));
    if (old_normalized.empty() || new_normalized.empty()) {
        return;
    }
    const std::string old_prefix = old_normalized + "/";
    bool changed = false;
    for (IndexedFile& item : indexed_) {
        if (item.entry.relative_path == old_normalized) {
            item.entry.relative_path = new_normalized;
            item.entry.name = std::string(basename_view(new_normalized));
            item.folded_name = TextUtils::to_lower_ascii(item.entry.name);
            item.folded_path = TextUtils::to_lower_ascii(item.entry.relative_path);
            changed = true;
        } else if (item.entry.relative_path.starts_with(old_prefix)) {
            const std::string suffix = item.entry.relative_path.substr(old_prefix.size());
            item.entry.relative_path = join_forward_slashes(new_normalized, suffix);
            item.entry.name = std::string(basename_view(item.entry.relative_path));
            item.folded_name = TextUtils::to_lower_ascii(item.entry.name);
            item.folded_path = TextUtils::to_lower_ascii(item.entry.relative_path);
            changed = true;
        }
    }
    if (changed) {
        std::sort(indexed_.begin(), indexed_.end(),
                  [](const IndexedFile& first, const IndexedFile& second) {
                      if (first.folded_path != second.folded_path) {
                          return first.folded_path < second.folded_path;
                      }
                      return first.entry.relative_path < second.entry.relative_path;
                  });
        rebuild_public_cache();
    }
}

void ProjectFileIndex::rebuild_public_cache() {
    files_.clear();
    files_.reserve(indexed_.size());
    for (const IndexedFile& item : indexed_) {
        files_.push_back(item.entry);
    }
}

std::vector<QuickOpenEntry> ProjectFileIndex::search(
    std::string_view query, std::size_t max_results) const {
    if (max_results == 0) {
        return {};
    }
    const std::string folded_query =
        TextUtils::to_lower_ascii(normalize_forward_slashes(TextUtils::trim_view(query)));
    std::vector<QuickOpenEntry> matches;
    if (folded_query.empty()) {
        const std::size_t count = std::min(max_results, indexed_.size());
        matches.reserve(count);
        for (std::size_t index = 0; index < count; ++index) {
            matches.push_back(QuickOpenEntry{
                indexed_[index].entry.name,
                indexed_[index].entry.relative_path,
                0,
            });
        }
        return matches;
    }

    matches.reserve(std::min(indexed_.size(), max_results * 2));
    for (const IndexedFile& item : indexed_) {
        const std::optional<int> match_score =
            score_quick_open_match(item.folded_name, item.folded_path, folded_query);
        if (match_score.has_value()) {
            matches.push_back(QuickOpenEntry{
                item.entry.name,
                item.entry.relative_path,
                *match_score,
            });
        }
    }
    std::sort(matches.begin(), matches.end(),
              [](const QuickOpenEntry& first, const QuickOpenEntry& second) {
                  if (first.score != second.score) {
                      return first.score > second.score;
                  }
                  return compare_case_insensitive(first.relative_path, second.relative_path);
              });
    if (matches.size() > max_results) {
        matches.resize(max_results);
    }
    return matches;
}

// ── ManuscriptGroups ────────────────────────────────────────────────────────

std::optional<ManuscriptGroupKind> ManuscriptGroups::group_for_path(
    std::string_view relative_path) const {
    auto contains_path = [relative_path](const std::vector<ManuscriptFile>& files) {
        return std::any_of(files.begin(), files.end(),
                           [relative_path](const ManuscriptFile& file) {
                               return file.relative_path == relative_path;
                           });
    };
    if (contains_path(overview)) return ManuscriptGroupKind::Overview;
    if (contains_path(chapters)) return ManuscriptGroupKind::Chapters;
    if (contains_path(indices_and_annexes)) return ManuscriptGroupKind::IndicesAndAnnexes;
    if (contains_path(images)) return ManuscriptGroupKind::Images;
    if (contains_path(other)) return ManuscriptGroupKind::Other;
    return std::nullopt;
}

// ── Directory & tree listing ────────────────────────────────────────────────

FsResult<std::vector<ProjectFileEntry>> list_project_files(std::string_view path) {
    const FsResult<fs::path> directory_result = project_directory(path);
    if (!directory_result.ok()) {
        return FsResult<std::vector<ProjectFileEntry>>::failure(*directory_result.error);
    }
    std::vector<ProjectFileEntry> entries;
    std::error_code dir_error;
    for (const fs::directory_entry& entry :
         fs::directory_iterator(*directory_result.value, dir_error)) {
        if (dir_error) {
            return FsResult<std::vector<ProjectFileEntry>>::failure(
                "Could not read project directory '" + directory_result.value->string() +
                "': " + dir_error.message());
        }
        std::error_code status_error;
        const fs::file_status entry_status = fs::symlink_status(entry.path(), status_error);
        if (status_error) {
            return FsResult<std::vector<ProjectFileEntry>>::failure(
                "Could not inspect '" + entry.path().string() +
                "': " + status_error.message());
        }
        entries.push_back(ProjectFileEntry{
            entry.path().filename().string(),
            fs::is_directory(entry_status) ? EntryKind::Directory : EntryKind::File,
        });
    }
    std::sort(entries.begin(), entries.end(),
              [](const ProjectFileEntry& first, const ProjectFileEntry& second) {
                  const bool first_is_dir = first.kind == EntryKind::Directory;
                  const bool second_is_dir = second.kind == EntryKind::Directory;
                  if (first_is_dir != second_is_dir) {
                      return first_is_dir > second_is_dir;
                  }
                  return compare_case_insensitive(first.name, second.name);
              });
    return FsResult<std::vector<ProjectFileEntry>>::success(std::move(entries));
}

FsResult<std::vector<ProjectSourceFile>> list_latex_files(std::string_view path) {
    const FsResult<fs::path> directory_result = project_directory(path);
    if (!directory_result.ok()) {
        return FsResult<std::vector<ProjectSourceFile>>::failure(*directory_result.error);
    }
    std::vector<ProjectSourceFile> files;
    const FsStatus collect_status =
        collect_latex_files_recursive(*directory_result.value, {}, files);
    if (!collect_status.ok()) {
        return FsResult<std::vector<ProjectSourceFile>>::failure(*collect_status.error);
    }
    std::sort(files.begin(), files.end(),
              [](const ProjectSourceFile& first, const ProjectSourceFile& second) {
                  return compare_case_insensitive(first.relative_path, second.relative_path);
              });
    return FsResult<std::vector<ProjectSourceFile>>::success(std::move(files));
}

FsResult<std::vector<FileTreeNode>> list_project_tree(std::string_view path) {
    const FsResult<fs::path> directory_result = project_directory(path);
    if (!directory_result.ok()) {
        return FsResult<std::vector<FileTreeNode>>::failure(*directory_result.error);
    }
    std::vector<FileTreeNode> nodes;
    const FsStatus collect_status = collect_tree_recursive(*directory_result.value, {}, nodes);
    if (!collect_status.ok()) {
        return FsResult<std::vector<FileTreeNode>>::failure(*collect_status.error);
    }
    return FsResult<std::vector<FileTreeNode>>::success(std::move(nodes));
}

// ── Quick open / file search ────────────────────────────────────────────────

std::vector<QuickOpenEntry> search_project_files(
    const std::vector<FileTreeNode>& tree,
    std::string_view query,
    std::size_t max_results) {
    return ProjectFileIndex::from_tree(tree).search(query, max_results);
}

FsResult<std::vector<QuickOpenEntry>> search_project_files(
    std::string_view root,
    std::string_view query,
    std::size_t max_results) {
    const FsResult<ProjectFileIndex> index_result = ProjectFileIndex::from_root(root);
    if (!index_result.ok()) {
        return FsResult<std::vector<QuickOpenEntry>>::failure(*index_result.error);
    }
    return FsResult<std::vector<QuickOpenEntry>>::success(
        index_result.value->search(query, max_results));
}

// ── Classification ──────────────────────────────────────────────────────────

bool is_latex_project(std::string_view path) {
    const FsResult<std::vector<ProjectSourceFile>> latex_files = list_latex_files(path);
    return latex_files.ok() && !latex_files.value->empty();
}

FsResult<std::optional<std::string>> find_main_latex_file(std::string_view path) {
    const FsResult<fs::path> directory_result = project_directory(path);
    if (!directory_result.ok()) {
        return FsResult<std::optional<std::string>>::failure(*directory_result.error);
    }
    const FsResult<std::vector<ProjectSourceFile>> files_result = list_latex_files(path);
    if (!files_result.ok()) {
        return FsResult<std::optional<std::string>>::failure(*files_result.error);
    }
    if (files_result.value->empty()) {
        return FsResult<std::optional<std::string>>::success(std::nullopt);
    }

    struct DocumentCandidate {
        std::uintmax_t file_size = 0;
        std::size_t depth = 0;
        std::string relative_path;
    };
    std::vector<DocumentCandidate> candidates;
    for (const ProjectSourceFile& file : *files_result.value) {
        const fs::path full_path = *directory_result.value / file.relative_path;
        std::ifstream file_stream(full_path, std::ios::binary);
        if (!file_stream) {
            continue;
        }
        std::string content(
            (std::istreambuf_iterator<char>(file_stream)),
            std::istreambuf_iterator<char>());
        const std::string stripped = strip_tex_comments(content);
        if (stripped.find("\\begin{document}") != std::string::npos) {
            std::error_code size_error;
            const std::uintmax_t file_size = fs::file_size(full_path, size_error);
            const std::size_t depth = static_cast<std::size_t>(
                std::count(file.relative_path.begin(), file.relative_path.end(), '/'));
            candidates.push_back(DocumentCandidate{
                size_error ? 0 : file_size,
                depth,
                file.relative_path,
            });
        }
    }
    if (!candidates.empty()) {
        std::sort(candidates.begin(), candidates.end(),
                  [](const DocumentCandidate& first, const DocumentCandidate& second) {
                      if (first.depth != second.depth) {
                          return first.depth < second.depth;
                      }
                      if (first.file_size != second.file_size) {
                          return first.file_size > second.file_size;
                      }
                      return first.relative_path < second.relative_path;
                  });
        return FsResult<std::optional<std::string>>::success(candidates.front().relative_path);
    }
    return FsResult<std::optional<std::string>>::success(files_result.value->front().relative_path);
}

bool is_tex_file(std::string_view relative_path) {
    return is_tex_name(relative_path);
}

bool is_image_file(std::string_view relative_path) {
    return has_extension_in_list(relative_path, kImageExtensions);
}

bool is_text_editable(std::string_view relative_path) {
    return has_extension_in_list(relative_path, kTextExtensions);
}

// ── Sandboxed CRUD operations ───────────────────────────────────────────────

FsResult<std::string> read_project_file(
    std::string_view root, std::string_view relative_path) {
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return FsResult<std::string>::failure(*root_result.error);
    }
    const FsResult<fs::path> resolved_result = resolve_existing(*root_result.value, relative_path);
    if (!resolved_result.ok()) {
        return FsResult<std::string>::failure(*resolved_result.error);
    }
    std::error_code metadata_error;
    const fs::file_status file_status = fs::status(*resolved_result.value, metadata_error);
    if (metadata_error) {
        return FsResult<std::string>::failure(
            "Could not inspect '" + std::string(relative_path) + "': " + metadata_error.message());
    }
    if (!fs::is_regular_file(file_status)) {
        return FsResult<std::string>::failure("'" + std::string(relative_path) + "' is not a file.");
    }
    const std::uintmax_t file_size = fs::file_size(*resolved_result.value, metadata_error);
    if (metadata_error) {
        return FsResult<std::string>::failure(
            "Could not inspect '" + std::string(relative_path) + "': " + metadata_error.message());
    }
    if (file_size > kMaxEditableBytes) {
        return FsResult<std::string>::failure(
            "'" + std::string(relative_path) + "' exceeds the 2 MB editing limit.");
    }
    std::ifstream file_stream(*resolved_result.value, std::ios::binary);
    if (!file_stream) {
        return FsResult<std::string>::failure(
            "Could not read '" + std::string(relative_path) + "'.");
    }
    std::string bytes(
        (std::istreambuf_iterator<char>(file_stream)),
        std::istreambuf_iterator<char>());
    if (bytes.find('\0') != std::string::npos) {
        return FsResult<std::string>::failure("Binary file cannot be edited as text.");
    }
    if (!is_valid_utf8(bytes)) {
        return FsResult<std::string>::failure("File is not valid UTF-8 text.");
    }
    return FsResult<std::string>::success(std::move(bytes));
}

FsStatus write_project_file(
    std::string_view root, std::string_view relative_path, std::string_view content) {
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return FsStatus::failure(*root_result.error);
    }
    const FsResult<fs::path> target_result = resolve_target(*root_result.value, relative_path);
    if (!target_result.ok()) {
        return FsStatus::failure(*target_result.error);
    }
    const fs::path parent_path = target_result.value->parent_path();
    std::error_code fs_error;
    if (!parent_path.empty() && !fs::exists(parent_path, fs_error)) {
        fs::create_directories(parent_path, fs_error);
        if (fs_error) {
            return FsStatus::failure("Could not create parent folder: " + fs_error.message());
        }
    }
    std::ofstream file_stream(*target_result.value, std::ios::binary | std::ios::trunc);
    if (!file_stream) {
        return FsStatus::failure("Could not save '" + std::string(relative_path) + "'.");
    }
    file_stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!file_stream) {
        return FsStatus::failure("Could not save '" + std::string(relative_path) + "'.");
    }
    return FsStatus::success();
}

FsStatus create_project_file(std::string_view root, std::string_view relative_path) {
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return FsStatus::failure(*root_result.error);
    }
    const FsResult<fs::path> target_result = resolve_target(*root_result.value, relative_path);
    if (!target_result.ok()) {
        return FsStatus::failure(*target_result.error);
    }
    std::error_code exists_error;
    if (fs::exists(*target_result.value, exists_error)) {
        return FsStatus::failure("'" + std::string(relative_path) + "' already exists.");
    }
    const fs::path parent_path = target_result.value->parent_path();
    std::error_code fs_error;
    if (!parent_path.empty() && !fs::exists(parent_path, fs_error)) {
        fs::create_directories(parent_path, fs_error);
        if (fs_error) {
            return FsStatus::failure("Could not create parent folder: " + fs_error.message());
        }
    }
    std::ofstream file_stream(*target_result.value, std::ios::binary | std::ios::trunc);
    if (!file_stream) {
        return FsStatus::failure("Could not create '" + std::string(relative_path) + "'.");
    }
    return FsStatus::success();
}

FsStatus create_project_dir(std::string_view root, std::string_view relative_path) {
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return FsStatus::failure(*root_result.error);
    }
    const FsResult<fs::path> target_result = resolve_target(*root_result.value, relative_path);
    if (!target_result.ok()) {
        return FsStatus::failure(*target_result.error);
    }
    std::error_code exists_error;
    if (fs::exists(*target_result.value, exists_error)) {
        return FsStatus::failure("'" + std::string(relative_path) + "' already exists.");
    }
    std::error_code create_error;
    fs::create_directories(*target_result.value, create_error);
    if (create_error) {
        return FsStatus::failure(
            "Could not create folder '" + std::string(relative_path) +
            "': " + create_error.message());
    }
    return FsStatus::success();
}

FsStatus rename_project_entry(
    std::string_view root,
    std::string_view old_relative_path,
    std::string_view new_relative_path) {
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return FsStatus::failure(*root_result.error);
    }
    const FsResult<fs::path> source_result =
        resolve_existing(*root_result.value, old_relative_path, /*reject_symlinks=*/true);
    if (!source_result.ok()) {
        return FsStatus::failure(*source_result.error);
    }
    const FsResult<fs::path> destination_result =
        resolve_target(*root_result.value, new_relative_path);
    if (!destination_result.ok()) {
        return FsStatus::failure(*destination_result.error);
    }
    if (*source_result.value == *destination_result.value) {
        return FsStatus::success();
    }
    std::error_code fs_error;
    if (fs::is_directory(*source_result.value, fs_error) &&
        is_strictly_inside(*destination_result.value, *source_result.value)) {
        return FsStatus::failure("Cannot move a folder into itself.");
    }
    if (fs::exists(*destination_result.value, fs_error)) {
        return FsStatus::failure("'" + std::string(new_relative_path) + "' already exists.");
    }
    const fs::path parent_path = destination_result.value->parent_path();
    if (!parent_path.empty() && !fs::exists(parent_path, fs_error)) {
        fs::create_directories(parent_path, fs_error);
        if (fs_error) {
            return FsStatus::failure("Could not create parent folder: " + fs_error.message());
        }
    }
    fs::rename(*source_result.value, *destination_result.value, fs_error);
    if (fs_error) {
        return FsStatus::failure(
            "Could not rename '" + std::string(old_relative_path) + "' to '" +
            std::string(new_relative_path) + "': " + fs_error.message());
    }
    return FsStatus::success();
}

FsStatus delete_project_entry(std::string_view root, std::string_view relative_path) {
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return FsStatus::failure(*root_result.error);
    }
    const FsResult<fs::path> resolved_result =
        resolve_existing(*root_result.value, relative_path, /*reject_symlinks=*/true);
    if (!resolved_result.ok()) {
        return FsStatus::failure(*resolved_result.error);
    }
    std::error_code fs_error;
    if (fs::is_directory(*resolved_result.value, fs_error)) {
        fs::remove_all(*resolved_result.value, fs_error);
        if (fs_error) {
            return FsStatus::failure(
                "Could not delete folder '" + std::string(relative_path) +
                "': " + fs_error.message());
        }
    } else {
        fs::remove(*resolved_result.value, fs_error);
        if (fs_error) {
            return FsStatus::failure(
                "Could not delete file '" + std::string(relative_path) +
                "': " + fs_error.message());
        }
    }
    return FsStatus::success();
}

// ── Manuscript grouping & resolution ────────────────────────────────────────

ManuscriptGroups group_manuscript_files(
    std::string_view root, const std::vector<FileTreeNode>& tree) {
    constexpr std::array<std::string_view, 28> kIndicesExact = {
        "anexo",       "anexos",   "annex",     "annexes",    "apendice",  "apendices",
        "appendix",    "appendices","indice",   "indices",    "index",     "glossario",
        "glossary",    "acronimo", "acronimos", "acronym",    "acronyms",  "siglas",
        "abrev",       "abreviatura","lista",   "listas",     "lof",       "lot",
        "toc",         "nomenclatura","simbolos","symbols",
    };
    constexpr std::array<std::string_view, 12> kIndicesPrefix = {
        "anexo",    "annex",    "apendice", "appendix", "indice",   "glossari",
        "glossar",  "acronim",  "acronym",  "abreviat", "nomenclat","simbol",
    };
    constexpr std::array<std::string_view, 31> kOverviewExact = {
        "intro",      "introducao", "introduction", "conclus",    "conclusao",
        "conclusion", "resumo",     "abstract",     "capa",       "cover",
        "rosto",      "folha",      "agradec",      "acknowledg", "dedicat",
        "epigraf",    "prefacio",   "preface",      "sumario",    "frontmatter",
        "front",      "backmatter", "titlepage",    "titulo",     "palavras",
        "keywords",   "declaracao", "declaration",  "jurado",     "jury",
        "resumen",
    };
    constexpr std::array<std::string_view, 13> kOverviewPrefix = {
        "introduc",    "introduct",  "conclus",   "agradec",    "acknowledg",
        "dedicat",     "epigraf",    "prefac",    "frontmatter","backmatter",
        "titlepage",   "declarac",   "declarat",
    };
    constexpr std::array<std::string_view, 42> kChapterExact = {
        "cap",            "chap",         "chapter",       "chapters",
        "capitulo",       "capitulos",    "sec",           "section",
        "sections",       "secao",        "secoes",        "parte",
        "part",           "body",         "conteudo",      "content",
        "desenvolvimento","metodologia",  "methodology",   "resultados",
        "results",        "discussao",    "discussion",    "avaliacao",
        "evaluation",     "implementacao","implementation","arquitetura",
        "architecture",   "trabalho",     "estado",        "background",
        "related",        "enquadramento","contextualizacao","analise",
        "estudo",         "design",       "proposta",      "sistema",
        "experiencias",   "experiments",
    };
    constexpr std::array<std::string_view, 16> kChapterPrefix = {
        "chapter",    "capitul",     "section",    "desenvolv",
        "metodolog",  "resultad",    "discuss",    "avaliac",
        "evaluat",    "implement",   "arquitet",   "architect",
        "enquadr",    "contextualiz","experienc",  "experiment",
    };

    std::vector<std::pair<std::string, std::string>> entries;
    collect_manuscript_nodes(tree, entries);
    const FsResult<std::optional<std::string>> main_file_result = find_main_latex_file(root);
    const std::optional<std::string> main_file =
        main_file_result.ok() ? *main_file_result.value : std::nullopt;

    std::unordered_set<std::string> visited;
    std::unordered_map<std::string, std::size_t> include_order;
    if (main_file.has_value()) {
        collect_include_order(root, *main_file, 0, visited, include_order);
    }

    ManuscriptGroups groups;
    for (const auto& [relative_path, display_name] : entries) {
        if (is_image_file(relative_path)) {
            groups.images.push_back(ManuscriptFile{relative_path, display_name, true});
            continue;
        }
        ManuscriptFile item{relative_path, display_name, false};
        if (main_file.has_value() && *main_file == relative_path) {
            groups.other.push_back(std::move(item));
            continue;
        }
        const auto [folded, tokens] = tokenize_tex_path(relative_path);
        if (matches_any_keyword(folded, tokens, kIndicesExact, kIndicesPrefix)) {
            groups.indices_and_annexes.push_back(std::move(item));
        } else if (matches_any_keyword(folded, tokens, kOverviewExact, kOverviewPrefix)) {
            groups.overview.push_back(std::move(item));
        } else if (matches_any_keyword(folded, tokens, kChapterExact, kChapterPrefix) ||
                   (include_order.contains(relative_path) &&
                    file_has_section_command(root, relative_path))) {
            groups.chapters.push_back(std::move(item));
        } else {
            groups.other.push_back(std::move(item));
        }
    }

    auto sort_tex = [&include_order](std::vector<ManuscriptFile>& files) {
        std::sort(files.begin(), files.end(),
                  [&include_order](const ManuscriptFile& first, const ManuscriptFile& second) {
                      const auto first_found = include_order.find(first.relative_path);
                      const auto second_found = include_order.find(second.relative_path);
                      const std::size_t first_order = first_found != include_order.end()
                                                          ? first_found->second
                                                          : std::numeric_limits<std::size_t>::max();
                      const std::size_t second_order = second_found != include_order.end()
                                                           ? second_found->second
                                                           : std::numeric_limits<std::size_t>::max();
                      if (first_order != second_order) {
                          return first_order < second_order;
                      }
                      return compare_case_insensitive(first.relative_path, second.relative_path);
                  });
    };
    sort_tex(groups.overview);
    sort_tex(groups.chapters);
    sort_tex(groups.indices_and_annexes);
    sort_tex(groups.other);
    std::sort(groups.images.begin(), groups.images.end(),
              [](const ManuscriptFile& first, const ManuscriptFile& second) {
                  return compare_case_insensitive(first.relative_path, second.relative_path);
              });
    return groups;
}

FsResult<fs::path> resolve_project_image_path(
    std::string_view root, std::string_view relative_path) {
    if (!is_image_file(relative_path)) {
        return FsResult<fs::path>::failure(
            "'" + std::string(relative_path) + "' is not a supported image file.");
    }
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return FsResult<fs::path>::failure(*root_result.error);
    }
    const FsResult<fs::path> full_result = resolve_existing(*root_result.value, relative_path);
    if (!full_result.ok()) {
        return full_result;
    }
    std::error_code metadata_error;
    if (!fs::is_regular_file(*full_result.value, metadata_error) || metadata_error) {
        return FsResult<fs::path>::failure(
            "'" + std::string(relative_path) + "' is not a file.");
    }
    return full_result;
}

std::optional<fs::path> resolve_project_image(
    std::string_view root,
    std::string_view current_file,
    const std::vector<std::string>& graphics_paths,
    std::string_view relative_or_stem) {
    const std::string trimmed_normalized =
        normalize_forward_slashes(TextUtils::trim_view(relative_or_stem));
    if (trimmed_normalized.empty()) {
        return std::nullopt;
    }
    const fs::path target_path(trimmed_normalized);
    if (target_path.is_absolute() || trimmed_normalized.starts_with('/')) {
        return std::nullopt;
    }
    for (const fs::path& component : target_path) {
        if (component == "..") {
            return std::nullopt;
        }
    }
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return std::nullopt;
    }
    const std::string_view trimmed = strip_leading_dot_slash(trimmed_normalized);
    std::vector<std::string> candidates;
    push_image_variants(candidates, trimmed);

    std::string ancestor = parent_directory_string(current_file);
    while (!ancestor.empty()) {
        push_image_variants(candidates, join_forward_slashes(ancestor, trimmed));
        ancestor = parent_directory_string(ancestor);
    }

    const std::string current_parent = parent_directory_string(current_file);
    for (const std::string& graphics_path : graphics_paths) {
        std::string normalized_graphics =
            normalize_forward_slashes(TextUtils::trim_view(graphics_path));
        std::string_view clean_graphics = strip_leading_dot_slash(normalized_graphics);
        while (clean_graphics.starts_with('/')) clean_graphics.remove_prefix(1);
        while (clean_graphics.ends_with('/')) clean_graphics.remove_suffix(1);
        if (clean_graphics.empty()) {
            continue;
        }
        push_image_variants(candidates, join_forward_slashes(clean_graphics, trimmed));
        if (!current_parent.empty()) {
            push_image_variants(
                candidates,
                join_forward_slashes(join_forward_slashes(current_parent, clean_graphics), trimmed));
        }
    }

    for (const std::string_view default_directory : kDefaultImageDirectories) {
        push_image_variants(candidates, join_forward_slashes(default_directory, trimmed));
    }

    for (const std::string& candidate : candidates) {
        const FsResult<fs::path> resolved = resolve_existing(*root_result.value, candidate);
        if (resolved.ok()) {
            std::error_code status_error;
            if (fs::is_regular_file(*resolved.value, status_error) && !status_error &&
                is_raster_image_path(*resolved.value)) {
                return *resolved.value;
            }
        }
    }

    std::vector<std::pair<std::string, fs::path>> all_images;
    collect_image_files_recursive(*root_result.value, {}, all_images);
    const std::string target_lower = TextUtils::to_lower_ascii(trimmed);
    const std::string target_name_lower = TextUtils::to_lower_ascii(basename_view(trimmed));
    const std::string target_stem_lower = TextUtils::to_lower_ascii(stem_view(trimmed));
    const bool target_has_extension = !extension_without_dot(trimmed).empty();

    const std::string suffix_match = "/" + target_lower;
    for (const auto& [relative_path, full_path] : all_images) {
        const std::string relative_lower = TextUtils::to_lower_ascii(relative_path);
        if (relative_lower == target_lower || relative_lower.ends_with(suffix_match)) {
            return full_path;
        }
    }
    if (!target_name_lower.empty()) {
        for (const auto& [relative_path, full_path] : all_images) {
            if (TextUtils::to_lower_ascii(basename_view(relative_path)) == target_name_lower) {
                return full_path;
            }
        }
    }
    if (!target_has_extension && !target_stem_lower.empty()) {
        for (const auto& [relative_path, full_path] : all_images) {
            if (TextUtils::to_lower_ascii(stem_view(relative_path)) == target_stem_lower) {
                return full_path;
            }
        }
    }
    return std::nullopt;
}

std::optional<fs::path> resolve_project_asset(
    std::string_view root, std::string_view relative_or_stem) {
    return resolve_project_image(root, "", {}, relative_or_stem);
}

std::optional<std::string> resolve_included_tex(
    std::string_view root, std::string_view current_file, std::string_view target) {
    const std::string_view trimmed = TextUtils::trim_view(target);
    if (trimmed.empty()) {
        return std::nullopt;
    }
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return std::nullopt;
    }
    const std::string file_name =
        is_tex_name(trimmed) ? std::string(trimmed) : std::string(trimmed) + ".tex";
    std::vector<std::string> candidates;
    const std::string current_parent = parent_directory_string(current_file);
    if (!current_parent.empty()) {
        candidates.push_back(join_forward_slashes(current_parent, file_name));
    }
    candidates.push_back(file_name);
    for (const std::string& candidate : candidates) {
        const FsResult<fs::path> resolved = resolve_existing(*root_result.value, candidate);
        if (resolved.ok()) {
            std::error_code status_error;
            if (fs::is_regular_file(*resolved.value, status_error) && !status_error) {
                const std::string relative_text =
                    relative_from_root_string(*resolved.value, *root_result.value);
                if (!relative_text.empty()) {
                    return relative_text;
                }
            }
        }
    }
    return std::nullopt;
}

std::optional<std::string> first_heading_title(
    std::string_view root, std::string_view relative_path) {
    const FsResult<std::string> content_result = read_project_file(root, relative_path);
    if (!content_result.ok()) {
        return std::nullopt;
    }
    const std::string& content = *content_result.value;
    std::size_t limit = std::min<std::size_t>(content.size(), 8192);
    while (limit > 0 && limit < content.size() &&
           (static_cast<unsigned char>(content[limit]) & 0xC0) == 0x80) {
        --limit;
    }
    const std::string stripped = strip_tex_comments(std::string_view(content.data(), limit));
    constexpr std::array<std::string_view, 3> kHeadingCommands = {
        "\\chapter",
        "\\section",
        "\\subsection",
    };

    std::optional<std::pair<std::size_t, std::string>> best;
    for (const std::string_view command : kHeadingCommands) {
        std::size_t search_from = 0;
        while (search_from < stripped.size()) {
            const std::size_t command_pos = stripped.find(command, search_from);
            if (command_pos == std::string::npos) {
                break;
            }
            std::size_t after = command_pos + command.size();
            if (after < stripped.size() &&
                is_ascii_alpha(static_cast<unsigned char>(stripped[after]))) {
                search_from = after;
                continue;
            }
            if (after < stripped.size() && stripped[after] == '*') {
                ++after;
            }
            while (after < stripped.size() &&
                   (stripped[after] == ' ' || stripped[after] == '\t')) {
                ++after;
            }
            if (after < stripped.size() && stripped[after] == '[') {
                std::size_t bracket_depth = 0;
                std::size_t scan_index = after;
                while (scan_index < stripped.size()) {
                    if (stripped[scan_index] == '[') {
                        ++bracket_depth;
                    } else if (stripped[scan_index] == ']') {
                        --bracket_depth;
                        if (bracket_depth == 0) {
                            after = scan_index + 1;
                            break;
                        }
                    }
                    ++scan_index;
                }
                while (after < stripped.size() &&
                       (stripped[after] == ' ' || stripped[after] == '\t')) {
                    ++after;
                }
            }
            if (after < stripped.size() && stripped[after] == '{') {
                std::size_t brace_depth = 0;
                std::optional<std::size_t> close_position;
                std::size_t scan_index = after;
                while (scan_index < stripped.size()) {
                    if (stripped[scan_index] == '\\') {
                        scan_index += 2;
                        continue;
                    }
                    if (stripped[scan_index] == '{') {
                        ++brace_depth;
                    } else if (stripped[scan_index] == '}') {
                        --brace_depth;
                        if (brace_depth == 0) {
                            close_position = scan_index;
                            break;
                        }
                    }
                    ++scan_index;
                }
                if (close_position.has_value()) {
                    const std::string_view raw_title =
                        TextUtils::trim_view(std::string_view(
                            stripped.data() + after + 1, *close_position - (after + 1)));
                    const std::string cleaned = simplify_inline_tex_heading(raw_title);
                    if (!cleaned.empty() &&
                        (!best.has_value() || command_pos < best->first)) {
                        best = {command_pos, cleaned};
                    }
                    break;
                }
            }
            search_from = after;
        }
    }
    if (best.has_value()) {
        return best->second;
    }
    return std::nullopt;
}

// ── Bibliography & labels ───────────────────────────────────────────────────

FsResult<BibFileResult> find_or_create_bib_file(std::string_view root) {
    const FsResult<fs::path> root_result = project_directory(root);
    if (!root_result.ok()) {
        return FsResult<BibFileResult>::failure(*root_result.error);
    }
    const FsResult<std::optional<std::string>> main_result = find_main_latex_file(root);
    if (!main_result.ok()) {
        return FsResult<BibFileResult>::failure(*main_result.error);
    }
    if (!main_result.value->has_value()) {
        return FsResult<BibFileResult>::failure("No LaTeX file found.");
    }
    const std::string& main_file = **main_result.value;
    const std::string main_parent = parent_directory_string(main_file);

    std::unordered_set<std::string> visited;
    std::vector<std::pair<std::string, std::string>> sources;
    collect_tex_sources(root, *root_result.value, main_file, 0, visited, sources);

    std::optional<std::string> first_declared;
    for (const auto& [source_path, stripped] : sources) {
        (void)source_path;
        const std::vector<std::string> raw_arguments =
            extract_command_braced_args(stripped, {"\\bibliography", "\\addbibresource"});
        for (const std::string& raw_argument : raw_arguments) {
            std::size_t part_start = 0;
            while (part_start <= raw_argument.size()) {
                const std::size_t comma_position = raw_argument.find(',', part_start);
                const std::size_t part_end =
                    comma_position == std::string::npos ? raw_argument.size() : comma_position;
                const std::string_view item_name = TextUtils::trim_view(
                    std::string_view(raw_argument.data() + part_start, part_end - part_start));
                if (!item_name.empty()) {
                    const std::string file_name =
                        is_bib_name(item_name) ? std::string(item_name)
                                               : std::string(item_name) + ".bib";
                    std::vector<std::string> candidates;
                    if (!main_parent.empty()) {
                        candidates.push_back(join_forward_slashes(main_parent, file_name));
                    }
                    candidates.push_back(file_name);
                    for (const std::string& candidate : candidates) {
                        const FsResult<fs::path> resolved =
                            resolve_target(*root_result.value, candidate);
                        if (!resolved.ok()) {
                            continue;
                        }
                        const std::string relative_text =
                            relative_from_root_string(*resolved.value, *root_result.value);
                        if (relative_text.empty()) {
                            continue;
                        }
                        if (!first_declared.has_value()) {
                            first_declared = relative_text;
                        }
                        std::error_code status_error;
                        if (fs::is_regular_file(*resolved.value, status_error) && !status_error) {
                            return FsResult<BibFileResult>::success(
                                BibFileResult{relative_text, false});
                        }
                    }
                }
                if (comma_position == std::string::npos) {
                    break;
                }
                part_start = comma_position + 1;
            }
        }
    }

    std::vector<std::string> existing;
    const FsStatus collect_status = collect_bib_files_recursive(*root_result.value, {}, existing);
    if (!collect_status.ok()) {
        return FsResult<BibFileResult>::failure(*collect_status.error);
    }
    if (!existing.empty()) {
        std::sort(existing.begin(), existing.end(),
                  [](const std::string& first, const std::string& second) {
                      auto priority_of = [](std::string_view relative_path) {
                          const std::string file_name =
                              TextUtils::to_lower_ascii(basename_view(relative_path));
                          if (file_name == "references.bib" || file_name == "bibliografia.bib" ||
                              file_name == "refs.bib") {
                              return 0;
                          }
                          return 1;
                      };
                      const int first_priority = priority_of(first);
                      const int second_priority = priority_of(second);
                      if (first_priority != second_priority) {
                          return first_priority < second_priority;
                      }
                      const std::size_t first_depth = static_cast<std::size_t>(
                          std::count(first.begin(), first.end(), '/'));
                      const std::size_t second_depth = static_cast<std::size_t>(
                          std::count(second.begin(), second.end(), '/'));
                      if (first_depth != second_depth) {
                          return first_depth < second_depth;
                      }
                      return compare_case_insensitive(first, second);
                  });
        return FsResult<BibFileResult>::success(BibFileResult{existing.front(), false});
    }

    const std::string target_relative =
        first_declared.has_value()
            ? *first_declared
            : (main_parent.empty()
                   ? std::string("references.bib")
                   : join_forward_slashes(main_parent, "references.bib"));
    const FsStatus create_status = create_project_file(root, target_relative);
    if (!create_status.ok()) {
        return FsResult<BibFileResult>::failure(*create_status.error);
    }
    return FsResult<BibFileResult>::success(BibFileResult{target_relative, true});
}

FsResult<std::vector<std::string>> list_bib_files(std::string_view path) {
    const FsResult<fs::path> root_result = project_directory(path);
    if (!root_result.ok()) {
        return FsResult<std::vector<std::string>>::failure(*root_result.error);
    }
    std::vector<std::string> files;
    const FsStatus collect_status = collect_bib_files_recursive(*root_result.value, {}, files);
    if (!collect_status.ok()) {
        return FsResult<std::vector<std::string>>::failure(*collect_status.error);
    }
    std::sort(files.begin(), files.end(), compare_case_insensitive);
    return FsResult<std::vector<std::string>>::success(std::move(files));
}

std::optional<std::size_t> find_label_in_source(
    std::string_view source, std::string_view label) {
    const std::string_view target = TextUtils::trim_view(label);
    if (target.empty()) {
        return std::nullopt;
    }
    constexpr std::string_view kNeedle = "\\label";
    std::size_t index = 0;
    bool in_comment = false;
    while (index < source.size()) {
        const char current_char = source[index];
        if (in_comment) {
            if (current_char == '\n') {
                in_comment = false;
            }
            ++index;
            continue;
        }
        if (current_char == '\\') {
            if (source.substr(index).starts_with(kNeedle)) {
                std::size_t after = index + kNeedle.size();
                if (after < source.size() &&
                    is_ascii_alpha(static_cast<unsigned char>(source[after]))) {
                    index = after;
                    continue;
                }
                while (after < source.size() && TextUtils::is_ascii_whitespace(source[after])) {
                    ++after;
                }
                if (after < source.size() && source[after] == '{') {
                    const std::size_t arg_start = after + 1;
                    std::size_t arg_end = arg_start;
                    while (arg_end < source.size() && source[arg_end] != '}' &&
                           source[arg_end] != '\n') {
                        ++arg_end;
                    }
                    if (arg_end < source.size() && source[arg_end] == '}' &&
                        TextUtils::trim_view(source.substr(arg_start, arg_end - arg_start)) ==
                            target) {
                        return index;
                    }
                }
            }
            index = std::min(index + 2, source.size());
            continue;
        }
        if (current_char == '%') {
            in_comment = true;
            ++index;
            continue;
        }
        ++index;
    }
    return std::nullopt;
}

std::optional<LabelLocation> find_label_in_project(
    std::string_view root, std::string_view label) {
    const FsResult<std::vector<ProjectSourceFile>> files_result = list_latex_files(root);
    if (!files_result.ok()) {
        return std::nullopt;
    }
    for (const ProjectSourceFile& file : *files_result.value) {
        const FsResult<std::string> content_result = read_project_file(root, file.relative_path);
        if (!content_result.ok()) {
            continue;
        }
        const std::optional<std::size_t> offset =
            find_label_in_source(*content_result.value, label);
        if (offset.has_value()) {
            return LabelLocation{file.relative_path, *offset};
        }
    }
    return std::nullopt;
}

}  // namespace cowriter::project_fs
