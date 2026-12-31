#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include <bamboo/bamboo.hpp>

#include "controllers/latex_controller.hpp"
#include "core/app_state.hpp"

namespace cowriter::ui {

class LatexView {
public:
    explicit LatexView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    bamboo::Element render_empty_state(
        const std::string& heading,
        const std::string& description,
        const Palette& palette) const;

    bamboo::Element render_toolbar(
        bamboo::Ui& ui,
        const std::shared_ptr<LatexController>& latex_controller,
        const LatexWorkspaceSnapshot& workspace_snapshot,
        const std::filesystem::path& project_folder,
        std::size_t line_count,
        const Palette& palette) const;

    bamboo::Element render_sidebar_pane(
        bamboo::Ui& ui,
        const std::shared_ptr<LatexController>& latex_controller,
        const LatexWorkspaceSnapshot& workspace_snapshot,
        const Palette& palette) const;

    bamboo::Element render_tree_nodes(
        bamboo::Ui& ui,
        const std::shared_ptr<LatexController>& latex_controller,
        const std::vector<project_fs::FileTreeNode>& nodes,
        const std::optional<std::string>& active_file_path,
        std::size_t depth,
        const Palette& palette) const;

    bamboo::Element render_editor_pane(
        bamboo::Ui& ui,
        const std::shared_ptr<LatexController>& latex_controller,
        const LatexWorkspaceSnapshot& workspace_snapshot,
        std::size_t line_count,
        std::uint64_t source_revision,
        const Palette& palette) const;

    bamboo::Element render_autocomplete_strip(
        bamboo::Ui& ui,
        const std::shared_ptr<LatexController>& latex_controller,
        bool is_cite_mode,
        const Palette& palette) const;

    bamboo::Element render_syntax_preview(
        bamboo::Ui& ui,
        const std::shared_ptr<LatexController>& latex_controller,
        const std::string& source_text,
        const std::string& focused_line_str,
        const Palette& palette) const;

    bamboo::Element render_diagnostics_bar(
        bamboo::Ui& ui,
        const std::shared_ptr<LatexController>& latex_controller,
        const LatexWorkspaceSnapshot& workspace_snapshot,
        std::size_t line_count,
        std::uint64_t source_revision,
        const Palette& palette) const;

    AppState& app_state_;
};

}  // namespace cowriter::ui
