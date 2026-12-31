#pragma once

#include <memory>
#include <string>

#include <bamboo/bamboo.hpp>

#include "controllers/citations_controller.hpp"
#include "core/app_state.hpp"

namespace cowriter::ui {

class CitationsView {
public:
    explicit CitationsView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    bamboo::Element render_empty_project_state(const Palette& palette) const;
    bamboo::Element render_toolbar(
        bamboo::Ui& ui,
        const std::shared_ptr<CitationsController>& controller,
        const CitationsSnapshot& view_snapshot,
        const std::string& project_id,
        bool has_project_folder,
        const Palette& palette) const;
    bamboo::Element render_notifications(
        bamboo::Ui& ui,
        const std::shared_ptr<CitationsController>& controller,
        const CitationsSnapshot& view_snapshot,
        const Palette& palette) const;
    bamboo::Element render_import_summary_banner(
        bamboo::Ui& ui,
        const std::shared_ptr<CitationsController>& controller,
        const CitationsSnapshot& view_snapshot,
        const Palette& palette) const;
    bamboo::Element render_corroboration_section(
        bamboo::Ui& ui,
        const std::shared_ptr<CitationsController>& controller,
        const CitationsSnapshot& view_snapshot,
        const Palette& palette) const;
    bamboo::Element render_source_group_card(
        bamboo::Ui& ui,
        const std::shared_ptr<CitationsController>& controller,
        const CitationsSnapshot& view_snapshot,
        const CitationSourceGroup& source_group,
        const Palette& palette) const;
    bamboo::Element render_citation_entry(
        bamboo::Ui& ui,
        const std::shared_ptr<CitationsController>& controller,
        const CitationsSnapshot& view_snapshot,
        const Citation& citation,
        const Palette& palette) const;

    AppState& app_state_;
};

}  // namespace cowriter::ui
