#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/project_fs.hpp"
#include "core/types.hpp"

namespace cowriter {

struct LatexWorkspaceConfig {
    std::size_t max_file_bytes = 2U * 1024U * 1024U;
    std::size_t max_scan_depth = 16;
    std::size_t year_digit_count = 4;
    int section_level = 1;
    int subsection_level = 2;
    int subsubsection_level = 3;
    std::int64_t autosave_delay_ms = 800;
};

inline constexpr LatexWorkspaceConfig kLatexWorkspaceConfig{};

struct LatexSectionEntry {
    int level = kLatexWorkspaceConfig.section_level;  // 1=section, 2=subsection, 3=subsubsection
    std::string title;
    std::optional<std::string> label;
    std::size_t line_number = 1;

    bool operator==(const LatexSectionEntry&) const = default;
};

struct LatexLabelEntry {
    std::string label;
    std::optional<std::string> context_title;
    std::size_t line_number = 1;

    bool operator==(const LatexLabelEntry&) const = default;
};

struct BibEntry {
    std::string entry_type;
    std::string cite_key;
    std::optional<std::string> title;
    std::optional<std::string> author;
    std::optional<std::string> year;

    bool operator==(const BibEntry&) const = default;
};

enum class LatexTokenKind {
    PlainText,
    Command,
    Comment,
    MathDelimiter,
    Brace,
};

struct LatexSyntaxToken {
    LatexTokenKind kind = LatexTokenKind::PlainText;
    std::size_t start = 0;
    std::size_t length = 0;

    bool operator==(const LatexSyntaxToken&) const = default;
};

enum class LatexDiagnosticSeverity {
    Error,
    Warning,
};

struct LatexDiagnostic {
    LatexDiagnosticSeverity severity = LatexDiagnosticSeverity::Error;
    std::string message;
    std::optional<std::string> file;
    std::optional<std::size_t> line;

    bool operator==(const LatexDiagnostic&) const = default;
};

struct SavedFileFeedback {
    std::vector<ProofreadIssue> issues;
    bool has_reviewed = false;
    std::optional<std::string> error_message;
    std::optional<ProofreadTopic> topic;
    std::optional<std::string> essay_file;
    bool essay_truncated = false;
    std::optional<IssueType> issue_filter;
    std::optional<std::string> selected_issue_id;
};

struct LatexWorkspaceSnapshot {
    std::optional<std::filesystem::path> root_folder;
    std::vector<project_fs::FileTreeNode> file_tree;
    std::vector<std::string> tex_files;
    std::vector<std::string> bib_files;
    std::optional<std::string> active_tex_file;
    std::optional<std::string> selected_relative_path;
    std::optional<std::filesystem::path> active_image_preview_path;
    std::optional<std::string> open_error;
    bool is_binary_file = false;
    std::string source_text;
    bool is_dirty = false;
    bool autosave_pending = false;
    std::int64_t autosave_remaining_ms = 0;
    std::vector<LatexSectionEntry> sections;
    std::vector<BibEntry> bibliography;
    bool is_compiling = false;
    std::optional<bool> last_build_ok;
    std::string last_build_log;
    std::optional<std::filesystem::path> last_pdf_path;
    std::vector<LatexDiagnostic> diagnostics;
    std::optional<std::string> error_message;
};

class LatexController {
public:
    LatexController() = default;
    ~LatexController();

    LatexController(const LatexController&) = delete;
    LatexController& operator=(const LatexController&) = delete;
    LatexController(LatexController&&) = delete;
    LatexController& operator=(LatexController&&) = delete;

    static std::vector<LatexSectionEntry> parse_sections(std::string_view latex_source);
    static std::vector<BibEntry> parse_bibtex(std::string_view bib_source);
    static std::vector<LatexSyntaxToken> tokenize_line(std::string_view line_text);
    static std::vector<LatexDiagnostic> parse_compile_log(std::string_view log_output);
    static std::optional<std::string> detect_compiler();
    static bool open_pdf_file(const std::filesystem::path& pdf_path);
    static std::string format_cite_command(std::string_view cite_key);
    static std::string format_ref_command(std::string_view label_key);
    static std::int64_t current_monotonic_ms();

    bool load_project_folder(const std::filesystem::path& folder_path);
    bool open_tex_file(const std::string& relative_path);
    bool save_active_file();
    bool build_project_async();
    bool create_file(const std::string& relative_path);
    bool rename_entry(
        const std::string& old_relative_path, const std::string& new_relative_path);
    bool delete_entry(const std::string& relative_path);
    std::vector<project_fs::QuickOpenEntry> search_files(
        std::string_view query, std::size_t max_results = 50) const;

    std::vector<BibEntry> filter_bib_entries(
        std::string_view query, std::size_t max_results = 20) const;
    std::vector<LatexLabelEntry> collect_labels() const;
    std::vector<LatexLabelEntry> filter_labels(
        std::string_view query, std::size_t max_results = 20) const;

    bool insert_cite_key(std::string_view cite_key);
    bool insert_ref_label(std::string_view label_key);
    bool insert_snippet_at_end(std::string_view snippet);

    void set_source_text(std::string updated_source);
    void set_source_text_at(std::string updated_source, std::int64_t now_ms);
    bool update_line(std::size_t line_number, std::string_view updated_line);

    // Auto-save debounce helpers (800 ms inactivity delay by default)
    bool has_pending_autosave() const;
    bool tick_autosave(std::int64_t now_ms = current_monotonic_ms());
    bool flush_autosave();

    // Per-file proofreading feedback cache keyed by relative_path
    void save_file_feedback(const std::string& relative_path, SavedFileFeedback feedback);
    std::optional<SavedFileFeedback> load_file_feedback(const std::string& relative_path) const;
    bool has_file_feedback(const std::string& relative_path) const;

    bool is_dirty() const;
    std::size_t line_count() const;
    std::vector<LatexSyntaxToken> tokenized_line(std::size_t line_number) const;
    std::uint64_t source_revision() const;
    std::uint64_t section_parse_count() const;
    std::uint64_t line_tokenize_count() const;
    LatexWorkspaceSnapshot snapshot() const;

private:
    struct ByteRange {
        std::size_t start_offset = 0;
        std::size_t end_offset = 0;
    };

    struct CachedLineEntry {
        std::size_t start_offset = 0;
        std::size_t length = 0;
        std::optional<std::vector<LatexSyntaxToken>> tokens;
    };

    struct SectionParseMetadata {
        std::size_t body_start_offset = 0;
        bool has_unclosed_command = false;
        std::vector<ByteRange> section_command_ranges;
        std::vector<ByteRange> multiline_structural_ranges;
    };

    void hydrate_source_locked(std::string loaded_source);
    void refresh_tree_locked();
    void refresh_bibliography_locked();
    void reparse_sections_locked();
    void apply_source_update_locked(std::string updated_source);
    void patch_line_cache_locked(
        std::size_t old_line_start,
        std::size_t old_line_end,
        std::size_t new_line_start,
        std::size_t new_line_end,
        std::ptrdiff_t byte_delta);

    mutable std::mutex mutex_;
    std::optional<std::filesystem::path> root_folder_;
    std::vector<project_fs::FileTreeNode> file_tree_;
    project_fs::ProjectFileIndex file_index_;
    std::vector<std::string> tex_files_;
    std::vector<std::string> bib_files_;
    std::optional<std::string> active_tex_file_;
    std::optional<std::string> selected_relative_path_;
    std::optional<std::filesystem::path> active_image_preview_path_;
    std::optional<std::string> open_error_;
    bool is_binary_file_ = false;
    std::string source_text_;
    std::string saved_source_text_;
    bool is_dirty_ = false;
    bool autosave_pending_ = false;
    std::int64_t last_edit_ms_ = 0;
    std::map<std::string, SavedFileFeedback> file_feedback_by_path_;
    std::vector<LatexSectionEntry> sections_;
    std::vector<LatexLabelEntry> labels_;
    std::vector<BibEntry> bibliography_;
    bool is_compiling_ = false;
    std::optional<bool> last_build_ok_;
    std::string last_build_log_;
    std::optional<std::filesystem::path> last_pdf_path_;
    std::vector<LatexDiagnostic> diagnostics_;
    std::optional<std::string> error_message_;
    std::thread build_thread_;

    SectionParseMetadata section_metadata_;
    mutable std::vector<CachedLineEntry> line_cache_;
    std::uint64_t source_revision_ = 0;
    std::uint64_t section_parse_count_ = 0;
    mutable std::uint64_t line_tokenize_count_ = 0;
};

}  // namespace cowriter
