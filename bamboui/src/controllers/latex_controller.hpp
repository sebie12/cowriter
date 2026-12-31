#pragma once

#include <cstddef>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cowriter {

struct LatexWorkspaceConfig {
    std::size_t max_file_bytes = 2U * 1024U * 1024U;
    std::size_t max_scan_depth = 16;
    std::size_t year_digit_count = 4;
    int section_level = 1;
    int subsection_level = 2;
    int subsubsection_level = 3;
};

inline constexpr LatexWorkspaceConfig kLatexWorkspaceConfig{};

struct LatexSectionEntry {
    int level = kLatexWorkspaceConfig.section_level;  // 1=section, 2=subsection, 3=subsubsection
    std::string title;
    std::optional<std::string> label;
    std::size_t line_number = 1;

    bool operator==(const LatexSectionEntry&) const = default;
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

struct LatexWorkspaceSnapshot {
    std::optional<std::filesystem::path> root_folder;
    std::vector<std::string> tex_files;
    std::vector<std::string> bib_files;
    std::optional<std::string> active_tex_file;
    std::string source_text;
    std::vector<LatexSectionEntry> sections;
    std::vector<BibEntry> bibliography;
    std::optional<std::string> error_message;
};

class LatexController {
public:
    LatexController() = default;
    ~LatexController() = default;

    LatexController(const LatexController&) = delete;
    LatexController& operator=(const LatexController&) = delete;
    LatexController(LatexController&&) = delete;
    LatexController& operator=(LatexController&&) = delete;

    static std::vector<LatexSectionEntry> parse_sections(std::string_view latex_source);
    static std::vector<BibEntry> parse_bibtex(std::string_view bib_source);
    static std::vector<LatexSyntaxToken> tokenize_line(std::string_view line_text);

    bool load_project_folder(const std::filesystem::path& folder_path);
    bool open_tex_file(const std::string& relative_path);
    void set_source_text(std::string updated_source);
    LatexWorkspaceSnapshot snapshot() const;

private:
    mutable std::mutex mutex_;
    std::optional<std::filesystem::path> root_folder_;
    std::vector<std::string> tex_files_;
    std::vector<std::string> bib_files_;
    std::optional<std::string> active_tex_file_;
    std::string source_text_;
    std::vector<LatexSectionEntry> sections_;
    std::vector<BibEntry> bibliography_;
    std::optional<std::string> error_message_;
};

}  // namespace cowriter
