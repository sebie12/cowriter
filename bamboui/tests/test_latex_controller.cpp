#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "controllers/latex_controller.hpp"

using cowriter::BibEntry;
using cowriter::LatexController;
using cowriter::LatexDiagnostic;
using cowriter::LatexDiagnosticSeverity;
using cowriter::LatexSectionEntry;
using cowriter::LatexSyntaxToken;
using cowriter::LatexTokenKind;

namespace {

class TemporaryWorkspaceDir {
public:
    TemporaryWorkspaceDir() {
        static std::atomic<std::uint64_t> counter{0};
        const auto timestamp_ticks =
            std::chrono::steady_clock::now().time_since_epoch().count();
        const std::uint64_t unique_id = ++counter;
        directory_path_ = std::filesystem::temp_directory_path() /
                          ("cowriter_latex_test_" + std::to_string(timestamp_ticks) + "_" +
                           std::to_string(unique_id));
        std::filesystem::create_directories(directory_path_);
    }

    ~TemporaryWorkspaceDir() {
        std::error_code cleanup_error;
        std::filesystem::remove_all(directory_path_, cleanup_error);
    }

    TemporaryWorkspaceDir(const TemporaryWorkspaceDir&) = delete;
    TemporaryWorkspaceDir& operator=(const TemporaryWorkspaceDir&) = delete;

    const std::filesystem::path& path() const { return directory_path_; }

    std::filesystem::path write_file(
        const std::filesystem::path& relative_file_path,
        std::string_view file_contents) const {
        const std::filesystem::path full_path = directory_path_ / relative_file_path;
        std::filesystem::create_directories(full_path.parent_path());
        std::ofstream output_stream(full_path, std::ios::binary);
        output_stream.write(
            file_contents.data(), static_cast<std::streamsize>(file_contents.size()));
        return full_path;
    }

private:
    std::filesystem::path directory_path_;
};

std::string_view token_slice(std::string_view line_text, const LatexSyntaxToken& token) {
    return line_text.substr(token.start, token.length);
}

void require_contiguous_tokens(
    std::string_view line_text,
    const std::vector<LatexSyntaxToken>& tokens) {
    std::size_t expected_offset = 0;
    for (const LatexSyntaxToken& token : tokens) {
        REQUIRE(token.start == expected_offset);
        REQUIRE(token.length > 0);
        expected_offset += token.length;
    }
    REQUIRE(expected_offset == line_text.size());
}

}  // namespace

TEST_CASE("LatexController initializes empty workspace snapshot", "[latex][controller]") {
    LatexController controller;
    const auto view_snapshot = controller.snapshot();
    REQUIRE(!view_snapshot.root_folder.has_value());
    REQUIRE(view_snapshot.tex_files.empty());
    REQUIRE(view_snapshot.bib_files.empty());
    REQUIRE(!view_snapshot.active_tex_file.has_value());
    REQUIRE(view_snapshot.source_text.empty());
    REQUIRE(view_snapshot.sections.empty());
    REQUIRE(view_snapshot.bibliography.empty());
    REQUIRE(!view_snapshot.error_message.has_value());
}

TEST_CASE("LatexController::parse_sections handles hierarchy, starred, nested braces, optional titles, labels, and comments",
          "[latex][sections]") {
    SECTION("Parses section, subsection, subsubsection, starred variants, and 1-based line numbers") {
        const std::string latex_source =
            "\\documentclass{article}\n"
            "\\newcommand{\\fake}{\\section{Preamble Macro}}\n"
            "\\begin{document}\n"
            "% \\section{Commented Out Heading}\n"
            "\\section{Introduction}\n"
            "\\label{sec:intro}\n"
            "Some introductory prose.\n"
            "\\subsection*[Short]{Related \\textbf{Work} in {LaTeX}}\n"
            "\\label{subsec:related}\n"
            "\\subsubsection[Short [v2]]{Deep {Nested {Brace}} Analysis}\n"
            "Body text before label.\n"
            "\\label{subsubsec:deep}\n"
            "\\end{document}\n";

        const auto sections = LatexController::parse_sections(latex_source);
        REQUIRE(sections.size() == 3);

        REQUIRE(sections[0] == LatexSectionEntry{
                                   .level = 1,
                                   .title = "Introduction",
                                   .label = "sec:intro",
                                   .line_number = 5,
                               });
        REQUIRE(sections[1] == LatexSectionEntry{
                                   .level = 2,
                                   .title = "Related Work in LaTeX",
                                   .label = "subsec:related",
                                   .line_number = 8,
                               });
        REQUIRE(sections[2] == LatexSectionEntry{
                                   .level = 3,
                                   .title = "Deep Nested Brace Analysis",
                                   .label = "subsubsec:deep",
                                   .line_number = 10,
                               });
    }

    SECTION("Handles escaped percent vs real comments and ignores labels inside nested environments") {
        const std::string latex_source =
            "50\\% done \\section{Methods \\& Results}\n"
            "\\begin{equation}\n"
            "E = mc^2 \\label{eq:energy}\n"
            "\\end{equation}\n"
            "Line break \\\\% \\section{Commented After Linebreak}\n"
            "\\subsection{Evaluation}\n"
            "% \\label{sec:ignored-comment-label}\n"
            "\\label{sec:eval}\n"
            "\\label{sec:second-label-ignored}\n";

        const auto sections = LatexController::parse_sections(latex_source);
        REQUIRE(sections.size() == 2);

        REQUIRE(sections[0].level == 1);
        REQUIRE(sections[0].title == "Methods & Results");
        REQUIRE(!sections[0].label.has_value());
        REQUIRE(sections[0].line_number == 1);

        REQUIRE(sections[1].level == 2);
        REQUIRE(sections[1].title == "Evaluation");
        REQUIRE(sections[1].label == "sec:eval");
        REQUIRE(sections[1].line_number == 6);
    }

    SECTION("Ignores prefix-matching non-section commands and handles multiline titles") {
        const std::string latex_source =
            "\\sectionmark{Running Header}\n"
            "\\section[\n"
            "  Short Title\n"
            "]{\n"
            "  Multiline % inline comment\n"
            "  \\emph{Heading}\n"
            "}\n"
            "\\label{sec:multiline}\n";

        const auto sections = LatexController::parse_sections(latex_source);
        REQUIRE(sections.size() == 1);
        REQUIRE(sections[0].level == 1);
        REQUIRE(sections[0].title == "Multiline Heading");
        REQUIRE(sections[0].label == "sec:multiline");
        REQUIRE(sections[0].line_number == 2);
    }
}

TEST_CASE("LatexController::parse_bibtex parses multiple entries, nested braces, and quoted fields",
          "[latex][bibtex]") {
    const std::string bib_source =
        "% @article{commented_out, title = {Ignored}}\n"
        "@comment{ignored_comment, title = {No}}\n"
        "@string{j_ml = \"Journal of ML\"}\n"
        "@preamble{\"Some preamble\"}\n"
        "@InProceedings{perez2018film,\n"
        "  author    = {Perez, Ethan and Strub, Florian},\n"
        "  title     = {{FiLM}: Visual Reasoning with a General Conditioning Approach},\n"
        "  year      = {2018}\n"
        "}\n"
        "@ARTICLE{cap2:sensors,\n"
        "  author = \"Boets, Sofie\",\n"
        "  title  = \"Driver {Distraction} on\n"
        "            Edge Devices\",\n"
        "  date   = {2024-03-01}\n"
        "}\n"
        "@book(lamport1994,\n"
        "  author = {Leslie Lamport},\n"
        "  title  = \"{\\LaTeX}: A Document Preparation System\",\n"
        "  year   = 1994,\n"
        ")\n"
        "@misc{bare_entry,\n"
        "  title = {Only Title Entry}\n"
        "}\n";

    const auto entries = LatexController::parse_bibtex(bib_source);
    REQUIRE(entries.size() == 4);

    REQUIRE(entries[0] == BibEntry{
                              .entry_type = "inproceedings",
                              .cite_key = "perez2018film",
                              .title = "FiLM: Visual Reasoning with a General Conditioning Approach",
                              .author = "Perez, Ethan and Strub, Florian",
                              .year = "2018",
                          });
    REQUIRE(entries[1] == BibEntry{
                              .entry_type = "article",
                              .cite_key = "cap2:sensors",
                              .title = "Driver Distraction on Edge Devices",
                              .author = "Boets, Sofie",
                              .year = "2024",
                          });
    REQUIRE(entries[2] == BibEntry{
                              .entry_type = "book",
                              .cite_key = "lamport1994",
                              .title = "\\LaTeX: A Document Preparation System",
                              .author = "Leslie Lamport",
                              .year = "1994",
                          });
    REQUIRE(entries[3] == BibEntry{
                              .entry_type = "misc",
                              .cite_key = "bare_entry",
                              .title = "Only Title Entry",
                              .author = std::nullopt,
                              .year = std::nullopt,
                          });
}

TEST_CASE("LatexController::tokenize_line produces contiguous syntax spans", "[latex][syntax]") {
    SECTION("Empty line yields empty token vector") {
        REQUIRE(LatexController::tokenize_line("").empty());
    }

    SECTION("Tokenizes commands, escaped percent, braces, math delimiters, and comments") {
        const std::string line_text =
            "50\\% \\section*[Short]{Intro} $x + \\alpha$ $$y$$ \\(z\\) \\[w\\] % trailing note";
        const auto tokens = LatexController::tokenize_line(line_text);
        require_contiguous_tokens(line_text, tokens);

        auto has_token = [&](LatexTokenKind expected_kind, std::string_view expected_text) {
            for (const LatexSyntaxToken& token : tokens) {
                if (token.kind == expected_kind && token_slice(line_text, token) == expected_text) {
                    return true;
                }
            }
            return false;
        };

        REQUIRE(has_token(LatexTokenKind::PlainText, "50"));
        REQUIRE(has_token(LatexTokenKind::Command, "\\%"));
        REQUIRE(has_token(LatexTokenKind::Command, "\\section*"));
        REQUIRE(has_token(LatexTokenKind::Brace, "["));
        REQUIRE(has_token(LatexTokenKind::PlainText, "Short"));
        REQUIRE(has_token(LatexTokenKind::Brace, "]"));
        REQUIRE(has_token(LatexTokenKind::Brace, "{"));
        REQUIRE(has_token(LatexTokenKind::PlainText, "Intro"));
        REQUIRE(has_token(LatexTokenKind::Brace, "}"));
        REQUIRE(has_token(LatexTokenKind::MathDelimiter, "$"));
        REQUIRE(has_token(LatexTokenKind::Command, "\\alpha"));
        REQUIRE(has_token(LatexTokenKind::MathDelimiter, "$$"));
        REQUIRE(has_token(LatexTokenKind::MathDelimiter, "\\("));
        REQUIRE(has_token(LatexTokenKind::MathDelimiter, "\\)"));
        REQUIRE(has_token(LatexTokenKind::MathDelimiter, "\\["));
        REQUIRE(has_token(LatexTokenKind::MathDelimiter, "\\]"));
        REQUIRE(has_token(LatexTokenKind::Comment, "% trailing note"));
    }

    SECTION("Escaped percent does not start a comment, while double backslash before percent does") {
        const std::string escaped_line = "Rate is 75\\% today";
        const auto escaped_tokens = LatexController::tokenize_line(escaped_line);
        require_contiguous_tokens(escaped_line, escaped_tokens);
        for (const LatexSyntaxToken& token : escaped_tokens) {
            REQUIRE(token.kind != LatexTokenKind::Comment);
        }

        const std::string linebreak_comment_line = "End\\\\% comment text";
        const auto linebreak_tokens = LatexController::tokenize_line(linebreak_comment_line);
        require_contiguous_tokens(linebreak_comment_line, linebreak_tokens);
        REQUIRE(linebreak_tokens.size() == 3);
        REQUIRE(linebreak_tokens[0].kind == LatexTokenKind::PlainText);
        REQUIRE(token_slice(linebreak_comment_line, linebreak_tokens[0]) == "End");
        REQUIRE(linebreak_tokens[1].kind == LatexTokenKind::Command);
        REQUIRE(token_slice(linebreak_comment_line, linebreak_tokens[1]) == "\\\\");
        REQUIRE(linebreak_tokens[2].kind == LatexTokenKind::Comment);
        REQUIRE(token_slice(linebreak_comment_line, linebreak_tokens[2]) == "% comment text");
    }

    SECTION("Escaped dollar and braces are classified as commands, not delimiters") {
        const std::string line_text = "Price \\$10 and \\{set\\}";
        const auto tokens = LatexController::tokenize_line(line_text);
        require_contiguous_tokens(line_text, tokens);
        for (const LatexSyntaxToken& token : tokens) {
            REQUIRE(token.kind != LatexTokenKind::MathDelimiter);
            REQUIRE(token.kind != LatexTokenKind::Brace);
        }
    }
}

TEST_CASE("LatexController loads project folders, skips ignored dirs, selects main tex, and guards path traversal",
          "[latex][workspace]") {
    TemporaryWorkspaceDir workspace;
    TemporaryWorkspaceDir outside_workspace;
    outside_workspace.write_file("secret.tex", "\\section{Outside Secret}\n");

    workspace.write_file(
        "chapters/intro.tex",
        "\\section{Chapter One}\n\\label{sec:ch1}\n"
        "Long chapter text to ensure this file is larger than main.tex in raw byte size. "
        "Adding extra sentences so size alone would prefer this chapter over main.tex.\n");
    workspace.write_file(
        "main.tex",
        "\\documentclass{article}\n"
        "\\begin{document}\n"
        "\\section{Overview}\n"
        "\\label{sec:overview}\n"
        "\\subsection{Scope}\n"
        "\\end{document}\n");
    workspace.write_file(
        "refs/library.bib",
        "@article{smith2023,\n"
        "  author = {Smith, Jane},\n"
        "  title  = {Formal Methods},\n"
        "  year   = {2023}\n"
        "}\n");

    // Ignored directories must not appear in discovered files
    workspace.write_file(".git/ignored.tex", "\\section{Git}\n");
    workspace.write_file("build/generated.tex", "\\section{Build}\n");
    workspace.write_file("node_modules/pkg/doc.tex", "\\section{Node}\n");
    workspace.write_file("target/debug/out.tex", "\\section{Target}\n");
    workspace.write_file(".venv/lib/site.bib", "@misc{venv, title = {Venv}}\n");

    LatexController controller;
    REQUIRE(controller.load_project_folder(workspace.path()));

    const auto loaded_snapshot = controller.snapshot();
    REQUIRE(loaded_snapshot.root_folder.has_value());
    REQUIRE(!loaded_snapshot.error_message.has_value());
    REQUIRE(loaded_snapshot.tex_files == std::vector<std::string>{"chapters/intro.tex", "main.tex"});
    REQUIRE(loaded_snapshot.bib_files == std::vector<std::string>{"refs/library.bib"});
    REQUIRE(loaded_snapshot.active_tex_file == "main.tex");
    REQUIRE(loaded_snapshot.sections.size() == 2);
    REQUIRE(loaded_snapshot.sections[0].title == "Overview");
    REQUIRE(loaded_snapshot.sections[0].label == "sec:overview");
    REQUIRE(loaded_snapshot.sections[1].title == "Scope");
    REQUIRE(loaded_snapshot.sections[1].level == 2);
    REQUIRE(loaded_snapshot.bibliography.size() == 1);
    REQUIRE(loaded_snapshot.bibliography[0].cite_key == "smith2023");

    SECTION("open_tex_file switches active document and recomputes sections") {
        REQUIRE(controller.open_tex_file("chapters/intro.tex"));
        const auto after_open = controller.snapshot();
        REQUIRE(after_open.active_tex_file == "chapters/intro.tex");
        REQUIRE(after_open.sections.size() == 1);
        REQUIRE(after_open.sections[0].title == "Chapter One");
        REQUIRE(after_open.sections[0].label == "sec:ch1");
        REQUIRE(!after_open.error_message.has_value());
    }

    SECTION("set_source_text live-recomputes sections without touching disk") {
        controller.set_source_text(
            "\\section{Live Draft}\n\\label{sec:live}\n\\subsubsection{Fine Detail}\n");
        const auto after_edit = controller.snapshot();
        REQUIRE(after_edit.sections.size() == 2);
        REQUIRE(after_edit.sections[0].title == "Live Draft");
        REQUIRE(after_edit.sections[0].label == "sec:live");
        REQUIRE(after_edit.sections[1].level == 3);
        REQUIRE(after_edit.sections[1].title == "Fine Detail");
    }

    SECTION("open_tex_file rejects path traversal and absolute paths while preserving active file") {
        const std::string traversal_path =
            "../" + outside_workspace.path().filename().string() + "/secret.tex";
        REQUIRE(!controller.open_tex_file(traversal_path));
        auto after_traversal = controller.snapshot();
        REQUIRE(after_traversal.error_message.has_value());
        REQUIRE(after_traversal.active_tex_file == "main.tex");

        REQUIRE(!controller.open_tex_file((outside_workspace.path() / "secret.tex").string()));
        REQUIRE(controller.snapshot().error_message.has_value());
        REQUIRE(controller.snapshot().active_tex_file == "main.tex");

        REQUIRE(!controller.open_tex_file("chapters/../../secret.tex"));
        REQUIRE(controller.snapshot().error_message.has_value());
    }

    SECTION("open_tex_file rejects symlinks pointing outside the project folder") {
        std::error_code symlink_error;
        const std::filesystem::path symlink_path = workspace.path() / "escape_link.tex";
        std::filesystem::create_symlink(
            outside_workspace.path() / "secret.tex", symlink_path, symlink_error);
        if (!symlink_error) {
            REQUIRE(!controller.open_tex_file("escape_link.tex"));
            REQUIRE(controller.snapshot().error_message.has_value());
            REQUIRE(controller.snapshot().active_tex_file == "main.tex");
        }
    }
}

TEST_CASE("LatexController falls back to largest tex file when none has begin{document} and reports invalid folders",
          "[latex][workspace]") {
    TemporaryWorkspaceDir workspace;
    workspace.write_file("small.tex", "\\section{Small}\n");
    workspace.write_file(
        "large.tex",
        "\\section{Large Fragment}\n"
        "This file has significantly more content than small.tex so it becomes the default.\n");

    LatexController controller;
    REQUIRE(controller.load_project_folder(workspace.path()));

    const auto loaded_snapshot = controller.snapshot();
    REQUIRE(loaded_snapshot.active_tex_file == "large.tex");
    REQUIRE(loaded_snapshot.sections.size() == 1);
    REQUIRE(loaded_snapshot.sections[0].title == "Large Fragment");

    REQUIRE(!controller.load_project_folder(workspace.path() / "does_not_exist"));
    const auto failed_snapshot = controller.snapshot();
    REQUIRE(!failed_snapshot.root_folder.has_value());
    REQUIRE(failed_snapshot.error_message.has_value());
}

TEST_CASE("LatexController incrementally updates sections and line token cache without full reparses",
          "[latex][incremental]") {
    LatexController controller;
    const std::string initial_document =
        "\\documentclass{article}\n"
        "\\begin{document}\n"
        "\\section{Introduction}\n"
        "\\label{sec:intro}\n"
        "First prose line with \\cite{smith2023} and 90\\% confidence.\n"
        "\\section{Methodology}\n"
        "\\label{sec:methods}\n"
        "Second prose line.\n"
        "\\end{document}\n";

    controller.set_source_text(initial_document);
    REQUIRE(controller.section_parse_count() == 1);
    REQUIRE(controller.source_revision() == 1);
    REQUIRE(controller.line_count() == 10);

    // Unchanged set_source_text is a complete no-op.
    controller.set_source_text(initial_document);
    REQUIRE(controller.section_parse_count() == 1);
    REQUIRE(controller.source_revision() == 1);

    // Lazy line tokenization caches results across repeated reads.
    REQUIRE(controller.line_tokenize_count() == 0);
    const auto cached_intro_tokens = controller.tokenized_line(3);
    REQUIRE(!cached_intro_tokens.empty());
    REQUIRE(controller.line_tokenize_count() == 1);
    REQUIRE(controller.tokenized_line(3) == cached_intro_tokens);
    REQUIRE(controller.line_tokenize_count() == 1);

    const auto cached_methods_tokens = controller.tokenized_line(6);
    REQUIRE(controller.line_tokenize_count() == 2);

    SECTION("Prose edit on a single line skips section reparse and preserves unrelated line tokens") {
        REQUIRE(controller.update_line(
            5, "Updated prose with \\cite{smith2023} and \\textbf{bold} text."));
        REQUIRE(controller.section_parse_count() == 1);
        REQUIRE(controller.source_revision() == 2);

        // Unchanged lines 3 and 6 remain cached (no extra tokenization).
        REQUIRE(controller.tokenized_line(3) == cached_intro_tokens);
        REQUIRE(controller.tokenized_line(6) == cached_methods_tokens);
        REQUIRE(controller.line_tokenize_count() == 2);

        // Edited line 5 re-tokenizes on demand.
        const auto updated_line_tokens = controller.tokenized_line(5);
        REQUIRE(controller.line_tokenize_count() == 3);
        REQUIRE(!updated_line_tokens.empty());

        // No-op update_line does not bump revision or invalidate cache.
        REQUIRE(controller.update_line(
            5, "Updated prose with \\cite{smith2023} and \\textbf{bold} text."));
        REQUIRE(controller.source_revision() == 2);
        REQUIRE(controller.tokenized_line(5) == updated_line_tokens);
        REQUIRE(controller.line_tokenize_count() == 3);

        // Out-of-bounds line numbers fail cleanly.
        REQUIRE(!controller.update_line(0, "Invalid"));
        REQUIRE(!controller.update_line(999, "Invalid"));
        REQUIRE(controller.tokenized_line(0).empty());
        REQUIRE(controller.tokenized_line(999).empty());
    }

    SECTION("Multiline prose insertion shifts downstream section line numbers without full reparse") {
        const std::string expanded_document =
            "\\documentclass{article}\n"
            "\\begin{document}\n"
            "\\section{Introduction}\n"
            "\\label{sec:intro}\n"
            "First prose line with \\cite{smith2023}\n"
            "Inserted prose paragraph one.\n"
            "Inserted prose paragraph two.\n"
            "\\section{Methodology}\n"
            "\\label{sec:methods}\n"
            "Second prose line.\n"
            "\\end{document}\n";

        controller.set_source_text(expanded_document);
        REQUIRE(controller.section_parse_count() == 1);

        const auto updated_snapshot = controller.snapshot();
        REQUIRE(updated_snapshot.sections == LatexController::parse_sections(expanded_document));
        REQUIRE(updated_snapshot.sections[0].line_number == 3);
        REQUIRE(updated_snapshot.sections[1].line_number == 8);

        // Line 8 (formerly line 6) retained its cached syntax tokens across the shift.
        REQUIRE(controller.tokenized_line(8) == cached_methods_tokens);
        REQUIRE(controller.line_tokenize_count() == 2);
    }

    SECTION("Structural edits trigger full section reparse and stay exact") {
        REQUIRE(controller.update_line(5, "\\subsection{Inserted Subsection}"));
        REQUIRE(controller.section_parse_count() == 2);

        const auto after_structural_edit = controller.snapshot();
        REQUIRE(after_structural_edit.sections.size() == 3);
        REQUIRE(after_structural_edit.sections[1].level == 2);
        REQUIRE(after_structural_edit.sections[1].title == "Inserted Subsection");
        REQUIRE(after_structural_edit.sections[1].line_number == 5);
        REQUIRE(after_structural_edit.sections[2].title == "Methodology");
        REQUIRE(after_structural_edit.sections[2].line_number == 6);
    }

    SECTION("Editing inside a multiline section heading triggers reparse cleanly") {
        const std::string multiline_document =
            "\\section{\n"
            "  First Part\n"
            "  Second Part\n"
            "}\n"
            "Prose body.\n";
        controller.set_source_text(multiline_document);
        const std::uint64_t parses_after_load = controller.section_parse_count();
        REQUIRE(controller.snapshot().sections.size() == 1);
        REQUIRE(controller.snapshot().sections[0].title == "First Part Second Part");

        REQUIRE(controller.update_line(2, "  Renamed Part"));
        REQUIRE(controller.section_parse_count() == parses_after_load + 1);
        REQUIRE(controller.snapshot().sections[0].title == "Renamed Part Second Part");
    }
}

TEST_CASE("LatexController loads hierarchical file tree and supports ranked quick-open search",
          "[latex][tree][quick-open]") {
    TemporaryWorkspaceDir workspace;
    workspace.write_file("Zebra.tex", "\\section{Zebra}\n");
    workspace.write_file("alpha.tex", "\\section{Alpha}\n");
    workspace.write_file("chapters/intro.tex", "\\section{Intro}\n");
    workspace.write_file("chapters/methods.tex", "\\section{Methods}\n");
    workspace.write_file("refs/library.bib", "@article{demo2025, title = {Demo}}\n");

    LatexController controller;
    REQUIRE(controller.load_project_folder(workspace.path()));

    const auto loaded_snapshot = controller.snapshot();
    REQUIRE(loaded_snapshot.file_tree.size() == 4);
    // Directories come first, sorted case-insensitively.
    REQUIRE(loaded_snapshot.file_tree[0].kind == cowriter::project_fs::EntryKind::Directory);
    REQUIRE(loaded_snapshot.file_tree[0].name == "chapters");
    REQUIRE(loaded_snapshot.file_tree[0].children.size() == 2);
    REQUIRE(loaded_snapshot.file_tree[0].children[0].name == "intro.tex");
    REQUIRE(loaded_snapshot.file_tree[0].children[1].name == "methods.tex");

    REQUIRE(loaded_snapshot.file_tree[1].kind == cowriter::project_fs::EntryKind::Directory);
    REQUIRE(loaded_snapshot.file_tree[1].name == "refs");
    REQUIRE(loaded_snapshot.file_tree[1].children.size() == 1);
    REQUIRE(loaded_snapshot.file_tree[1].children[0].name == "library.bib");

    REQUIRE(loaded_snapshot.file_tree[2].kind == cowriter::project_fs::EntryKind::File);
    REQUIRE(loaded_snapshot.file_tree[2].name == "alpha.tex");
    REQUIRE(loaded_snapshot.file_tree[3].kind == cowriter::project_fs::EntryKind::File);
    REQUIRE(loaded_snapshot.file_tree[3].name == "Zebra.tex");

    SECTION("search_files ranks exact, prefix, and fuzzy matches") {
        const auto exact_matches = controller.search_files("alpha.tex");
        REQUIRE(!exact_matches.empty());
        REQUIRE(exact_matches[0].relative_path == "alpha.tex");

        const auto bib_matches = controller.search_files("lib");
        REQUIRE(!bib_matches.empty());
        REQUIRE(bib_matches[0].relative_path == "refs/library.bib");

        const auto fuzzy_matches = controller.search_files("chmtd");
        REQUIRE(!fuzzy_matches.empty());
        REQUIRE(fuzzy_matches[0].relative_path == "chapters/methods.tex");

        REQUIRE(controller.search_files("nonexistent_file_xyz").empty());
    }
}

TEST_CASE("LatexController supports save, create, rename, and delete via project_fs",
          "[latex][crud][save]") {
    TemporaryWorkspaceDir workspace;
    workspace.write_file(
        "main.tex",
        "\\documentclass{article}\n"
        "\\begin{document}\n"
        "\\section{Start}\n"
        "\\end{document}\n");
    workspace.write_file(
        "refs.bib",
        "@article{initial2024,\n"
        "  title = {Initial Paper},\n"
        "  year = {2024}\n"
        "}\n");

    LatexController controller;
    REQUIRE(controller.load_project_folder(workspace.path()));
    REQUIRE(!controller.is_dirty());
    REQUIRE(!controller.snapshot().is_dirty);

    SECTION("Editing marks dirty and save_active_file persists changes to disk") {
        const std::string original_source = controller.snapshot().source_text;
        const std::string updated_source = original_source + "% saved note\n";
        controller.set_source_text(updated_source);
        REQUIRE(controller.is_dirty());
        REQUIRE(controller.snapshot().is_dirty);

        // Reverting back to saved text clears dirty flag without disk write.
        controller.set_source_text(original_source);
        REQUIRE(!controller.is_dirty());

        controller.set_source_text(updated_source);
        REQUIRE(controller.is_dirty());
        REQUIRE(controller.save_active_file());
        REQUIRE(!controller.is_dirty());
        REQUIRE(!controller.snapshot().error_message.has_value());

        std::ifstream disk_stream(workspace.path() / "main.tex", std::ios::binary);
        const std::string disk_contents(
            (std::istreambuf_iterator<char>(disk_stream)),
            std::istreambuf_iterator<char>());
        REQUIRE(disk_contents == updated_source);
    }

    SECTION("Saving a bibliography file refreshes parsed bibliography entries") {
        REQUIRE(controller.open_tex_file("refs.bib"));
        REQUIRE(controller.snapshot().bibliography.size() == 1);
        controller.set_source_text(
            "@article{updated2025,\n"
            "  title = {Updated Paper},\n"
            "  year = {2025}\n"
            "}\n");
        REQUIRE(controller.save_active_file());
        const auto after_bib_save = controller.snapshot();
        REQUIRE(after_bib_save.bibliography.size() == 1);
        REQUIRE(after_bib_save.bibliography[0].cite_key == "updated2025");
    }

    SECTION("create_file creates nested files, selects active file, updates index, and rejects invalid paths") {
        REQUIRE(controller.create_file("chapters/appendix.tex"));
        const auto after_create = controller.snapshot();
        REQUIRE(after_create.active_tex_file == "chapters/appendix.tex");
        REQUIRE(!after_create.is_dirty);
        REQUIRE(!after_create.error_message.has_value());
        REQUIRE(std::filesystem::exists(workspace.path() / "chapters/appendix.tex"));
        REQUIRE(controller.search_files("appendix").size() == 1);
        REQUIRE(controller.search_files("appendix")[0].relative_path == "chapters/appendix.tex");

        // Duplicate creation fails cleanly.
        REQUIRE(!controller.create_file("chapters/appendix.tex"));
        REQUIRE(controller.snapshot().error_message.has_value());

        // Path traversal fails cleanly.
        REQUIRE(!controller.create_file("../escape.tex"));
        REQUIRE(controller.snapshot().error_message.has_value());
    }

    SECTION("rename_entry updates disk, active path, file lists, and quick-open index") {
        REQUIRE(controller.rename_entry("main.tex", "paper.tex"));
        const auto after_rename = controller.snapshot();
        REQUIRE(after_rename.active_tex_file == "paper.tex");
        REQUIRE(!after_rename.error_message.has_value());
        REQUIRE(!std::filesystem::exists(workspace.path() / "main.tex"));
        REQUIRE(std::filesystem::exists(workspace.path() / "paper.tex"));
        REQUIRE(controller.search_files("main.tex").empty());
        REQUIRE(!controller.search_files("paper.tex").empty());
        REQUIRE(controller.search_files("paper.tex")[0].relative_path == "paper.tex");
        REQUIRE(after_rename.tex_files == std::vector<std::string>{"paper.tex"});

        // Renaming across .tex -> .bib reclassifies cleanly.
        REQUIRE(controller.rename_entry("paper.tex", "extra.bib"));
        const auto after_reclassify = controller.snapshot();
        REQUIRE(after_reclassify.tex_files.empty());
        REQUIRE(std::find(
                    after_reclassify.bib_files.begin(),
                    after_reclassify.bib_files.end(),
                    "extra.bib") != after_reclassify.bib_files.end());

        // Invalid rename fails cleanly.
        REQUIRE(!controller.rename_entry("extra.bib", "../outside.bib"));
        REQUIRE(controller.snapshot().error_message.has_value());
    }

    SECTION("delete_entry removes files and directories, clears active file, and updates index") {
        REQUIRE(controller.delete_entry("main.tex"));
        const auto after_delete_active = controller.snapshot();
        REQUIRE(!after_delete_active.active_tex_file.has_value());
        REQUIRE(after_delete_active.source_text.empty());
        REQUIRE(!after_delete_active.is_dirty);
        REQUIRE(!std::filesystem::exists(workspace.path() / "main.tex"));
        REQUIRE(controller.search_files("main.tex").empty());
        REQUIRE(after_delete_active.tex_files.empty());

        REQUIRE(controller.delete_entry("refs.bib"));
        const auto after_delete_bib = controller.snapshot();
        REQUIRE(after_delete_bib.bib_files.empty());
        REQUIRE(after_delete_bib.bibliography.empty());

        REQUIRE(!controller.delete_entry("../outside.tex"));
        REQUIRE(controller.snapshot().error_message.has_value());
    }
}

namespace {

class ScopedPathEnv {
public:
    explicit ScopedPathEnv(const std::string& new_path) {
        if (const char* current = std::getenv("PATH")) {
            had_previous_ = true;
            previous_path_ = current;
        }
        setenv("PATH", new_path.c_str(), 1);
    }

    ~ScopedPathEnv() {
        if (had_previous_) {
            setenv("PATH", previous_path_.c_str(), 1);
        } else {
            unsetenv("PATH");
        }
    }

    ScopedPathEnv(const ScopedPathEnv&) = delete;
    ScopedPathEnv& operator=(const ScopedPathEnv&) = delete;

private:
    bool had_previous_ = false;
    std::string previous_path_;
};

bool wait_for_build_finish(LatexController& controller, int timeout_ms = 5000) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!controller.snapshot().is_compiling) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return !controller.snapshot().is_compiling;
}

}  // namespace

TEST_CASE("LatexController::parse_compile_log parses errors, file:line:error, and warnings",
          "[latex][diagnostics][log]") {
    SECTION("Empty log produces no diagnostics") {
        REQUIRE(LatexController::parse_compile_log("").empty());
    }

    SECTION("Parses bang errors with l.<num>, file:line:error, and LaTeX/Package warnings") {
        const std::string sample_log =
            "This is pdfTeX, Version 3.141592653\n"
            "(./main.tex\n"
            "! Undefined control sequence.\n"
            "l.42 \\unknowncmd\n"
            "                {arg}\n"
            "./chapters/intro.tex:15: Missing $ inserted.\n"
            "LaTeX Warning: Reference `sec:missing' on page 2 undefined on input line 27.\n"
            "Package hyperref Warning: Token not allowed in a PDF string (Unicode):\n"
            "(hyperref)                removing `math shift' on input line 88.\n"
            ")\n";

        const auto diagnostics = LatexController::parse_compile_log(sample_log);
        REQUIRE(diagnostics.size() == 4);

        REQUIRE(diagnostics[0].severity == LatexDiagnosticSeverity::Error);
        REQUIRE(diagnostics[0].message == "Undefined control sequence.");
        REQUIRE(diagnostics[0].file == "main.tex");
        REQUIRE(diagnostics[0].line == 42);

        REQUIRE(diagnostics[1].severity == LatexDiagnosticSeverity::Error);
        REQUIRE(diagnostics[1].message == "Missing $ inserted.");
        REQUIRE(diagnostics[1].file == "chapters/intro.tex");
        REQUIRE(diagnostics[1].line == 15);

        REQUIRE(diagnostics[2].severity == LatexDiagnosticSeverity::Warning);
        REQUIRE(diagnostics[2].message.find("Reference `sec:missing'") != std::string::npos);
        REQUIRE(diagnostics[2].file == "main.tex");
        REQUIRE(diagnostics[2].line == 27);

        REQUIRE(diagnostics[3].severity == LatexDiagnosticSeverity::Warning);
        REQUIRE(diagnostics[3].message.find("Package hyperref Warning:") == 0);
        REQUIRE(diagnostics[3].message.find("removing `math shift'") != std::string::npos);
        REQUIRE(diagnostics[3].file == "main.tex");
        REQUIRE(diagnostics[3].line == 88);
    }
}

TEST_CASE("LatexController::build_project_async runs compiler off-thread, saves dirty file, and rejects invalid PDFs",
          "[latex][build]") {
    TemporaryWorkspaceDir workspace;
    TemporaryWorkspaceDir fake_bin_dir;

    SECTION("No workspace loaded fails cleanly") {
        LatexController controller;
        REQUIRE(!controller.build_project_async());
        REQUIRE(controller.snapshot().last_build_ok == false);
        REQUIRE(controller.snapshot().error_message.has_value());
    }

    SECTION("Missing compiler in PATH reports structured error diagnostic") {
        workspace.write_file("main.tex", "\\documentclass{article}\\begin{document}Hi\\end{document}\n");
        LatexController controller;
        REQUIRE(controller.load_project_folder(workspace.path()));

        ScopedPathEnv scoped_path(fake_bin_dir.path().string());
        REQUIRE(!LatexController::detect_compiler().has_value());
        REQUIRE(!controller.build_project_async());

        const auto snap = controller.snapshot();
        REQUIRE(snap.last_build_ok == false);
        REQUIRE(!snap.is_compiling);
        REQUIRE(!snap.diagnostics.empty());
        REQUIRE(snap.diagnostics[0].severity == LatexDiagnosticSeverity::Error);
    }

    SECTION("Successful fake pdflatex saves dirty file, passes argv safely, parses warnings, and exposes PDF path") {
        const std::string tex_name = "my paper (v1).tex";
        workspace.write_file(tex_name, "\\documentclass{article}\\begin{document}Old\\end{document}\n");

        const auto script_path = fake_bin_dir.write_file(
            "pdflatex",
            "#!/bin/sh\n"
            "target=\"\"\n"
            "for arg in \"$@\"; do target=\"$arg\"; done\n"
            "echo \"(./$target\"\n"
            "echo \"LaTeX Warning: Citation 'doe2025' on page 1 undefined on input line 9.\"\n"
            "echo \")\"\n"
            "pdf_name=\"${target%.tex}.pdf\"\n"
            "printf '%%PDF-1.4\\n' > \"$pdf_name\"\n"
            "exit 0\n");
        std::filesystem::permissions(
            script_path,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write |
                std::filesystem::perms::owner_exec,
            std::filesystem::perm_options::replace);

        ScopedPathEnv scoped_path(fake_bin_dir.path().string());
        REQUIRE(LatexController::detect_compiler() == "pdflatex");

        LatexController controller;
        REQUIRE(controller.load_project_folder(workspace.path()));
        REQUIRE(controller.open_tex_file(tex_name));

        const std::string updated_tex =
            "\\documentclass{article}\\begin{document}Updated content\\end{document}\n";
        controller.set_source_text(updated_tex);
        REQUIRE(controller.is_dirty());

        REQUIRE(controller.build_project_async());
        REQUIRE(wait_for_build_finish(controller));

        const auto snap = controller.snapshot();
        REQUIRE(!snap.is_dirty);
        REQUIRE(!snap.is_compiling);
        REQUIRE(snap.last_build_ok == true);
        REQUIRE(snap.last_pdf_path.has_value());
        REQUIRE(snap.last_pdf_path->filename() == "my paper (v1).pdf");
        REQUIRE(snap.diagnostics.size() == 1);
        REQUIRE(snap.diagnostics[0].severity == LatexDiagnosticSeverity::Warning);
        REQUIRE(snap.diagnostics[0].line == 9);
        REQUIRE(!snap.error_message.has_value());

        std::ifstream disk_stream(workspace.path() / tex_name, std::ios::binary);
        const std::string saved_contents(
            (std::istreambuf_iterator<char>(disk_stream)),
            std::istreambuf_iterator<char>());
        REQUIRE(saved_contents == updated_tex);
    }

    SECTION("Failing fake pdflatex records build error and clears PDF path") {
        workspace.write_file("main.tex", "\\documentclass{article}\\begin{document}\\badcmd\\end{document}\n");
        const auto script_path = fake_bin_dir.write_file(
            "pdflatex",
            "#!/bin/sh\n"
            "echo \"(./main.tex\"\n"
            "echo \"./main.tex:12: Undefined control sequence.\"\n"
            "echo \")\"\n"
            "exit 1\n");
        std::filesystem::permissions(
            script_path,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write |
                std::filesystem::perms::owner_exec,
            std::filesystem::perm_options::replace);

        ScopedPathEnv scoped_path(fake_bin_dir.path().string());
        LatexController controller;
        REQUIRE(controller.load_project_folder(workspace.path()));
        REQUIRE(controller.build_project_async());
        REQUIRE(wait_for_build_finish(controller));

        const auto snap = controller.snapshot();
        REQUIRE(!snap.is_compiling);
        REQUIRE(snap.last_build_ok == false);
        REQUIRE(!snap.last_pdf_path.has_value());
        REQUIRE(snap.diagnostics.size() == 1);
        REQUIRE(snap.diagnostics[0].severity == LatexDiagnosticSeverity::Error);
        REQUIRE(snap.diagnostics[0].file == "main.tex");
        REQUIRE(snap.diagnostics[0].line == 12);
        REQUIRE(snap.error_message == "Undefined control sequence.");
    }

    SECTION("open_pdf_file rejects missing and non-PDF files") {
        const auto text_file = workspace.write_file("notes.txt", "not a pdf");
        REQUIRE(!LatexController::open_pdf_file(workspace.path() / "missing.pdf"));
        REQUIRE(!LatexController::open_pdf_file(text_file));
    }
}

TEST_CASE("LatexController filters bibliography entries for cite autocomplete",
          "[latex][autocomplete][cite]") {
    TemporaryWorkspaceDir workspace;
    workspace.write_file(
        "main.tex",
        "\\documentclass{article}\n"
        "\\begin{document}\n"
        "\\section{Intro}\n"
        "\\end{document}\n");
    workspace.write_file(
        "refs.bib",
        "@article{smith2023,\n"
        "  author = {Smith, Jane},\n"
        "  title  = {Formal Methods for Compilers},\n"
        "  year   = {2023}\n"
        "}\n"
        "@inproceedings{smithson2024,\n"
        "  author = {Smithson, Mark},\n"
        "  title  = {Neural Proofs},\n"
        "  year   = {2024}\n"
        "}\n"
        "@book{lamport1994,\n"
        "  author = {Leslie Lamport},\n"
        "  title  = {LaTeX Document Preparation},\n"
        "  year   = {1994}\n"
        "}\n");

    LatexController controller;
    REQUIRE(controller.load_project_folder(workspace.path()));

    SECTION("Empty query returns all entries up to max_results") {
        const auto all_entries = controller.filter_bib_entries("");
        REQUIRE(all_entries.size() == 3);
        const auto limited_entries = controller.filter_bib_entries("   ", 2);
        REQUIRE(limited_entries.size() == 2);
        REQUIRE(limited_entries[0].cite_key == "smith2023");
    }

    SECTION("Exact and prefix cite_key matches rank ahead of substring and field matches") {
        const auto exact_match = controller.filter_bib_entries("SMITH2023");
        REQUIRE(exact_match.size() == 1);
        REQUIRE(exact_match[0].cite_key == "smith2023");

        const auto prefix_matches = controller.filter_bib_entries("smith");
        REQUIRE(prefix_matches.size() == 2);
        REQUIRE(prefix_matches[0].cite_key == "smith2023");
        REQUIRE(prefix_matches[1].cite_key == "smithson2024");
    }

    SECTION("Matches author, title, and year case-insensitively") {
        const auto title_match = controller.filter_bib_entries("neural proofs");
        REQUIRE(title_match.size() == 1);
        REQUIRE(title_match[0].cite_key == "smithson2024");

        const auto author_match = controller.filter_bib_entries("leslie");
        REQUIRE(author_match.size() == 1);
        REQUIRE(author_match[0].cite_key == "lamport1994");

        const auto year_match = controller.filter_bib_entries("2023");
        REQUIRE(year_match.size() == 1);
        REQUIRE(year_match[0].cite_key == "smith2023");

        REQUIRE(controller.filter_bib_entries("does_not_exist").empty());
        REQUIRE(controller.filter_bib_entries("smith", 0).empty());
    }
}

TEST_CASE("LatexController collects and filters labels incrementally across sections and environments",
          "[latex][autocomplete][ref]") {
    LatexController controller;
    const std::string latex_source =
        "\\documentclass{article}\n"
        "\\begin{document}\n"
        "\\section{Introduction}\n"
        "\\label{sec:intro}\n"
        "% \\label{sec:commented}\n"
        "\\begin{equation}\n"
        "E = mc^2 \\label{eq:energy}\n"
        "\\end{equation}\n"
        "\\label{sec:intro}\n"
        "\\subsection{Evaluation Results}\n"
        "\\label{subsec:eval}\n"
        "\\end{document}\n";

    controller.set_source_text(latex_source);
    const std::uint64_t initial_parse_count = controller.section_parse_count();

    const auto labels = controller.collect_labels();
    REQUIRE(labels.size() == 3);
    REQUIRE(labels[0].label == "sec:intro");
    REQUIRE(labels[0].context_title == "Introduction");
    REQUIRE(labels[0].line_number == 4);

    REQUIRE(labels[1].label == "eq:energy");
    REQUIRE(labels[1].context_title == "Introduction");
    REQUIRE(labels[1].line_number == 7);

    REQUIRE(labels[2].label == "subsec:eval");
    REQUIRE(labels[2].context_title == "Evaluation Results");
    REQUIRE(labels[2].line_number == 11);

    SECTION("filter_labels ranks label matches and searches context titles") {
        const auto prefix_matches = controller.filter_labels("sec:");
        REQUIRE(prefix_matches.size() == 2);
        REQUIRE(prefix_matches[0].label == "sec:intro");
        REQUIRE(prefix_matches[1].label == "subsec:eval");

        const auto context_matches = controller.filter_labels("evaluation");
        REQUIRE(context_matches.size() == 1);
        REQUIRE(context_matches[0].label == "subsec:eval");

        const auto limited = controller.filter_labels("", 2);
        REQUIRE(limited.size() == 2);
        REQUIRE(controller.filter_labels("missing").empty());
    }

    SECTION("Multiline prose insertion shifts downstream label line numbers without full reparse") {
        const std::string expanded_source =
            "\\documentclass{article}\n"
            "\\begin{document}\n"
            "\\section{Introduction}\n"
            "\\label{sec:intro}\n"
            "Added prose line 1.\n"
            "Added prose line 2.\n"
            "% \\label{sec:commented}\n"
            "\\begin{equation}\n"
            "E = mc^2 \\label{eq:energy}\n"
            "\\end{equation}\n"
            "\\label{sec:intro}\n"
            "\\subsection{Evaluation Results}\n"
            "\\label{subsec:eval}\n"
            "\\end{document}\n";

        controller.set_source_text(expanded_source);
        REQUIRE(controller.section_parse_count() == initial_parse_count);

        const auto shifted_labels = controller.collect_labels();
        REQUIRE(shifted_labels.size() == 3);
        REQUIRE(shifted_labels[0].line_number == 4);
        REQUIRE(shifted_labels[1].line_number == 9);
        REQUIRE(shifted_labels[2].line_number == 13);
    }
}

TEST_CASE("LatexController formats and inserts cite and ref snippets with dirty tracking",
          "[latex][autocomplete][insert]") {
    REQUIRE(LatexController::format_cite_command("  smith2023  ") == "\\cite{smith2023}");
    REQUIRE(LatexController::format_cite_command("   ").empty());
    REQUIRE(LatexController::format_ref_command("  sec:intro ") == "\\ref{sec:intro}");
    REQUIRE(LatexController::format_ref_command("").empty());

    TemporaryWorkspaceDir workspace;
    workspace.write_file("main.tex", "See earlier work");

    LatexController controller;
    REQUIRE(controller.load_project_folder(workspace.path()));
    REQUIRE(!controller.is_dirty());

    const std::uint64_t start_revision = controller.source_revision();
    REQUIRE(!controller.insert_cite_key("   "));
    REQUIRE(!controller.insert_ref_label(""));
    REQUIRE(!controller.is_dirty());
    REQUIRE(controller.source_revision() == start_revision);

    REQUIRE(controller.insert_cite_key("smith2023"));
    REQUIRE(controller.is_dirty());
    REQUIRE(controller.source_revision() == start_revision + 1);
    REQUIRE(controller.snapshot().source_text == "See earlier work \\cite{smith2023}");

    REQUIRE(controller.insert_ref_label("sec:intro"));
    REQUIRE(controller.snapshot().source_text ==
            "See earlier work \\cite{smith2023} \\ref{sec:intro}");

    controller.set_source_text("Trailing space ");
    REQUIRE(controller.insert_cite_key("lamport1994"));
    REQUIRE(controller.snapshot().source_text == "Trailing space \\cite{lamport1994}");
}

TEST_CASE("LatexController autosave debounces edits and flushes on file switch",
          "[latex][autosave]") {
    TemporaryWorkspaceDir workspace;
    workspace.write_file("main.tex", "Initial text");
    workspace.write_file("notes.tex", "Second file");

    LatexController controller;
    REQUIRE(controller.load_project_folder(workspace.path()));
    REQUIRE(!controller.has_pending_autosave());

    controller.set_source_text_at("Updated text", 1000);
    REQUIRE(controller.is_dirty());
    REQUIRE(controller.has_pending_autosave());

    // Before 800ms debounce expires, tick_autosave does not save.
    REQUIRE(!controller.tick_autosave(1799));
    REQUIRE(controller.is_dirty());

    // At 800ms, tick_autosave saves to disk.
    REQUIRE(controller.tick_autosave(1800));
    REQUIRE(!controller.is_dirty());
    REQUIRE(!controller.has_pending_autosave());

    std::ifstream main_stream(workspace.path() / "main.tex", std::ios::binary);
    std::string saved_content(
        (std::istreambuf_iterator<char>(main_stream)), std::istreambuf_iterator<char>());
    REQUIRE(saved_content == "Updated text");

    // Switching files flushes any pending autosave.
    controller.set_source_text_at("Flushed on switch", 2000);
    REQUIRE(controller.has_pending_autosave());
    REQUIRE(controller.open_tex_file("notes.tex"));
    REQUIRE(!controller.has_pending_autosave());

    std::ifstream flushed_stream(workspace.path() / "main.tex", std::ios::binary);
    std::string flushed_content(
        (std::istreambuf_iterator<char>(flushed_stream)), std::istreambuf_iterator<char>());
    REQUIRE(flushed_content == "Flushed on switch");
}

TEST_CASE("LatexController previews images, flags binary files, and caches per-file feedback",
          "[latex][preview][feedback]") {
    TemporaryWorkspaceDir workspace;
    workspace.write_file("main.tex", "\\documentclass{article}\\begin{document}Hi\\end{document}");
    workspace.write_file("figures/diagram.png", "\x89PNG\r\n\x1a\nfake");
    workspace.write_file("data/blob.bin", std::string("abc\0def", 7));

    LatexController controller;
    REQUIRE(controller.load_project_folder(workspace.path()));

    // Per-file SavedFileFeedback map keyed by relative_path.
    cowriter::SavedFileFeedback main_feedback;
    main_feedback.has_reviewed = true;
    cowriter::ProofreadIssue sample_issue;
    sample_issue.id = "issue-1";
    sample_issue.kind = cowriter::IssueType::Style;
    sample_issue.quote = "Hi";
    main_feedback.issues.push_back(sample_issue);
    controller.save_file_feedback("main.tex", main_feedback);
    REQUIRE(controller.has_file_feedback("main.tex"));
    REQUIRE(!controller.has_file_feedback("other.tex"));
    const auto loaded_feedback = controller.load_file_feedback("main.tex");
    REQUIRE(loaded_feedback.has_value());
    REQUIRE(loaded_feedback->has_reviewed);
    REQUIRE(loaded_feedback->issues.size() == 1);
    REQUIRE(loaded_feedback->issues.front().id == "issue-1");

    // Image preview state.
    REQUIRE(controller.open_tex_file("figures/diagram.png"));
    const cowriter::LatexWorkspaceSnapshot image_snapshot = controller.snapshot();
    REQUIRE(!image_snapshot.active_tex_file.has_value());
    REQUIRE(image_snapshot.selected_relative_path == "figures/diagram.png");
    REQUIRE(image_snapshot.active_image_preview_path.has_value());
    REQUIRE(!image_snapshot.open_error.has_value());
    REQUIRE(!image_snapshot.is_binary_file);

    // Binary file error state.
    REQUIRE(!controller.open_tex_file("data/blob.bin"));
    const cowriter::LatexWorkspaceSnapshot binary_snapshot = controller.snapshot();
    REQUIRE(!binary_snapshot.active_tex_file.has_value());
    REQUIRE(binary_snapshot.selected_relative_path == "data/blob.bin");
    REQUIRE(!binary_snapshot.active_image_preview_path.has_value());
    REQUIRE(binary_snapshot.open_error.has_value());
    REQUIRE(binary_snapshot.is_binary_file);
}
