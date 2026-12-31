#pragma once

#include <cstddef>
#include <cstdint>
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

    bamboo::Element render_floating_toolbar(
        bamboo::Ui& ui,
        bool is_visual_mode,
        bool is_tex_file,
        std::size_t word_count,
        const Palette& palette) const;

    bamboo::Element render_source_editor(
        bamboo::Ui& ui,
        const std::shared_ptr<LatexController>& latex_controller,
        const LatexWorkspaceSnapshot& workspace_snapshot,
        const Palette& palette) const;

    bamboo::Element render_visual_document(
        bamboo::Ui& ui,
        const std::shared_ptr<LatexController>& latex_controller,
        const LatexWorkspaceSnapshot& workspace_snapshot,
        std::uint64_t source_revision,
        const Palette& palette) const;

    AppState& app_state_;
};

}  // namespace cowriter::ui
