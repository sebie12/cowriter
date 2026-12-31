#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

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
        const std::string& filter_query,
        std::size_t matching_citation_count,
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

    void sync_filtered_groups(
        const CitationsSnapshot& view_snapshot,
        std::uint64_t source_revision,
        const std::string& raw_filter_query);

    AppState& app_state_;
    std::string cached_project_id_;
    std::uint64_t cached_source_revision_ = 0;
    std::string cached_normalized_filter_;
    std::vector<CitationSourceGroup> cached_filtered_groups_;
    std::size_t cached_matching_citation_count_ = 0;
    bool has_filter_cache_ = false;
};

}  // namespace cowriter::ui
