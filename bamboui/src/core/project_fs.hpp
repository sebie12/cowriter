#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cowriter::project_fs {

inline constexpr std::uintmax_t kMaxEditableBytes = 2'000'000;

template <typename ValueType>
struct FsResult {
    std::optional<ValueType> value;
    std::optional<std::string> error;

    bool ok() const noexcept { return value.has_value() && !error.has_value(); }

    static FsResult<ValueType> success(ValueType result_value) {
        return FsResult<ValueType>{std::move(result_value), std::nullopt};
    }

    static FsResult<ValueType> failure(std::string message) {
        return FsResult<ValueType>{std::nullopt, std::move(message)};
    }
};

struct FsStatus {
    std::optional<std::string> error;

    bool ok() const noexcept { return !error.has_value(); }

    static FsStatus success() { return FsStatus{std::nullopt}; }

    static FsStatus failure(std::string message) {
        return FsStatus{std::move(message)};
    }
};

enum class EntryKind {
    File,
    Directory,
};

struct ProjectFileEntry {
    std::string name;
    EntryKind kind = EntryKind::File;

    bool operator==(const ProjectFileEntry&) const = default;
};

struct ProjectSourceFile {
    std::string name;
    // Forward slashes, relative to the project folder.
    std::string relative_path;

    bool operator==(const ProjectSourceFile&) const = default;
};

struct FileTreeNode {
    std::string name;
    std::string relative_path;
    EntryKind kind = EntryKind::File;
    std::vector<FileTreeNode> children;

    bool operator==(const FileTreeNode&) const = default;
};

struct QuickOpenEntry {
    std::string name;
    std::string relative_path;
    int score = 0;

    bool operator==(const QuickOpenEntry&) const = default;
};

// Incrementally maintainable flat file index for quick-open search.
// Build once from a FileTreeNode tree or project root, then patch on
// create/rename/delete instead of rescanning disk on every keystroke.
class ProjectFileIndex {
public:
    ProjectFileIndex() = default;

    static ProjectFileIndex from_tree(const std::vector<FileTreeNode>& tree);
    static FsResult<ProjectFileIndex> from_root(std::string_view root);

    void clear();
    void upsert(std::string_view relative_path);
    void remove(std::string_view relative_path);
    void rename(std::string_view old_relative_path, std::string_view new_relative_path);

    const std::vector<ProjectSourceFile>& files() const noexcept { return files_; }

    std::vector<QuickOpenEntry> search(
        std::string_view query, std::size_t max_results = 50) const;

private:
    struct IndexedFile {
        ProjectSourceFile entry;
        std::string folded_name;
        std::string folded_path;
    };

    std::vector<ProjectSourceFile> files_;
    std::vector<IndexedFile> indexed_;

    void rebuild_public_cache();
};

enum class ManuscriptGroupKind {
    Overview,
    Chapters,
    IndicesAndAnnexes,
    Images,
    Other,
};

struct ManuscriptFile {
    std::string relative_path;
    std::string display_name;
    bool is_image = false;

    bool operator==(const ManuscriptFile&) const = default;
};

struct ManuscriptGroups {
    std::vector<ManuscriptFile> overview;
    std::vector<ManuscriptFile> chapters;
    std::vector<ManuscriptFile> indices_and_annexes;
    std::vector<ManuscriptFile> images;
    std::vector<ManuscriptFile> other;

    std::optional<ManuscriptGroupKind> group_for_path(std::string_view relative_path) const;

    bool operator==(const ManuscriptGroups&) const = default;
};

struct BibFileResult {
    std::string relative_path;
    bool created = false;

    bool operator==(const BibFileResult&) const = default;
};

struct LabelLocation {
    std::string relative_path;
    std::size_t byte_offset = 0;

    bool operator==(const LabelLocation&) const = default;
};

// Directory & tree listing
FsResult<std::vector<ProjectFileEntry>> list_project_files(std::string_view path);
FsResult<std::vector<ProjectSourceFile>> list_latex_files(std::string_view path);
FsResult<std::vector<FileTreeNode>> list_project_tree(std::string_view path);

// File search / quick open
std::vector<QuickOpenEntry> search_project_files(
    const std::vector<FileTreeNode>& tree,
    std::string_view query,
    std::size_t max_results = 50);
FsResult<std::vector<QuickOpenEntry>> search_project_files(
    std::string_view root,
    std::string_view query,
    std::size_t max_results = 50);

// Project & file classification
bool is_latex_project(std::string_view path);
FsResult<std::optional<std::string>> find_main_latex_file(std::string_view path);
bool is_tex_file(std::string_view relative_path);
bool is_image_file(std::string_view relative_path);
bool is_text_editable(std::string_view relative_path);

// Sandboxed CRUD operations
FsResult<std::string> read_project_file(
    std::string_view root, std::string_view relative_path);
FsStatus write_project_file(
    std::string_view root, std::string_view relative_path, std::string_view content);
FsStatus create_project_file(
    std::string_view root, std::string_view relative_path);
FsStatus create_project_dir(
    std::string_view root, std::string_view relative_path);
FsStatus rename_project_entry(
    std::string_view root,
    std::string_view old_relative_path,
    std::string_view new_relative_path);
FsStatus delete_project_entry(
    std::string_view root, std::string_view relative_path);

// Manuscript grouping & resolution helpers
ManuscriptGroups group_manuscript_files(
    std::string_view root, const std::vector<FileTreeNode>& tree);
FsResult<std::filesystem::path> resolve_project_image_path(
    std::string_view root, std::string_view relative_path);
std::optional<std::filesystem::path> resolve_project_image(
    std::string_view root,
    std::string_view current_file,
    const std::vector<std::string>& graphics_paths,
    std::string_view relative_or_stem);
std::optional<std::filesystem::path> resolve_project_asset(
    std::string_view root, std::string_view relative_or_stem);
std::optional<std::string> resolve_included_tex(
    std::string_view root, std::string_view current_file, std::string_view target);
std::optional<std::string> first_heading_title(
    std::string_view root, std::string_view relative_path);

// Bibliography & label lookup
FsResult<BibFileResult> find_or_create_bib_file(std::string_view root);
FsResult<std::vector<std::string>> list_bib_files(std::string_view path);
std::optional<std::size_t> find_label_in_source(
    std::string_view source, std::string_view label);
std::optional<LabelLocation> find_label_in_project(
    std::string_view root, std::string_view label);

}  // namespace cowriter::project_fs
