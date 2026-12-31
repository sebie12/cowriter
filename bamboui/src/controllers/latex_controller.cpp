#include "controllers/latex_controller.hpp"

namespace cowriter {

std::vector<LatexSectionEntry> LatexController::parse_sections(std::string_view) { return {}; }
std::vector<BibEntry> LatexController::parse_bibtex(std::string_view) { return {}; }
std::vector<LatexSyntaxToken> LatexController::tokenize_line(std::string_view) { return {}; }
bool LatexController::load_project_folder(const std::filesystem::path&) { return false; }
bool LatexController::open_tex_file(const std::string&) { return false; }
void LatexController::set_source_text(std::string) {}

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
