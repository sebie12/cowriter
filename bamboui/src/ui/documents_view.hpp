#pragma once

#include <memory>
#include <string>

#include <bamboo/bamboo.hpp>

#include "controllers/document_controller.hpp"
#include "core/app_state.hpp"

namespace cowriter::ui {

class DocumentsView {
public:
    explicit DocumentsView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    bamboo::Element render_empty_project_state(const Palette& palette) const;
    bamboo::Element render_toolbar(
        bamboo::Ui& ui,
        const std::shared_ptr<DocumentController>& controller,
        const DocumentWorkspaceSnapshot& view_snapshot,
        const Palette& palette) const;
    bamboo::Element render_embedding_bar(
        const DocumentWorkspaceSnapshot& view_snapshot,
        const Palette& palette) const;
    bamboo::Element render_banners(
        bamboo::Ui& ui,
        const std::shared_ptr<DocumentController>& controller,
        const DocumentWorkspaceSnapshot& view_snapshot,
        const Palette& palette) const;
    bamboo::Element render_source_list(
        bamboo::Ui& ui,
        const std::shared_ptr<DocumentController>& controller,
        const DocumentWorkspaceSnapshot& view_snapshot,
        const Palette& palette) const;
    bamboo::Element render_source_row(
        bamboo::Ui& ui,
        const std::shared_ptr<DocumentController>& controller,
        const DocumentWorkspaceSnapshot& view_snapshot,
        const ProjectDocument& document,
        const Palette& palette) const;
    bamboo::Element render_preview_pane(
        bamboo::Ui& ui,
        const std::shared_ptr<DocumentController>& controller,
        const DocumentWorkspaceSnapshot& view_snapshot,
        const ProjectDocument& selected_document,
        const Palette& palette) const;
    bamboo::Element render_pages_tab(
        bamboo::Ui& ui,
        const std::shared_ptr<DocumentController>& controller,
        const DocumentWorkspaceSnapshot& view_snapshot,
        const ProjectDocument& selected_document,
        const Palette& palette) const;
    bamboo::Element render_search_tab(
        bamboo::Ui& ui,
        const std::shared_ptr<DocumentController>& controller,
        const DocumentWorkspaceSnapshot& view_snapshot,
        const ProjectDocument& selected_document,
        const Palette& palette) const;
    bamboo::Element render_details_tab(
        const ProjectDocument& selected_document,
        const Palette& palette) const;

    AppState& app_state_;
};

}  // namespace cowriter::ui
