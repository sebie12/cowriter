#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "controllers/latex_controller.hpp"

using cowriter::BibEntry;
using cowriter::LatexController;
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
