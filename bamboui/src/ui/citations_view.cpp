#include "ui/citations_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/providers.hpp"
#include "core/text_utils.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct CitationsLayoutConfig {
    float toolbar_padding_x = 18.0f;
    float toolbar_padding_y = 12.0f;
    float content_padding_x = 18.0f;
    float content_padding_top = 16.0f;
    float content_padding_bottom = 24.0f;
    float content_max_width = 760.0f;
    float empty_state_max_width = 480.0f;
    float card_padding_x = 14.0f;
    float card_padding_y = 12.0f;
    float action_button_height = 28.0f;
    float compact_button_height = 26.0f;
    float filter_input_width = 240.0f;
    float ieee_badge_min_width = 30.0f;
    float entry_indent_left = 40.0f;
    float finding_accent_width = 3.0f;
    float background_poll_interval_seconds = 0.05f;
    const char* scroll_state_key = "cowriter_citations_scroll";
    const char* poll_armed_state_key = "cowriter.citations.poll_armed";
    const char* confirm_delete_state_key = "cowriter.citations.confirm_delete_id";
    const char* filter_state_key = "cowriter.citations.filter_query";
};

constexpr CitationsLayoutConfig kCitationsLayoutConfig{};

std::atomic<std::uint64_t> g_last_painted_citations_revision{0};
std::atomic<std::uint64_t> g_last_painted_citation_docs_revision{0};

struct SelectedCorroborationModel {
    std::int64_t connection_id = 0;
    std::string provider_id;
    std::string model_id;
    std::string display_label;
};

std::optional<SelectedCorroborationModel> resolve_selected_model_locked(const AppState& app_state) {
    auto find_connection_by_id = [&](std::int64_t connection_id) -> const ProviderConnection* {
        for (const auto& connection : app_state.connections) {
            if (connection.id == connection_id) {
                return &connection;
            }
        }
        return nullptr;
    };

    auto build_target = [&](const ProviderConnection& connection,
                            const ProviderModel& model) -> SelectedCorroborationModel {
        const std::string formatted_label = providers::format_model_label(model);
        return SelectedCorroborationModel{
            .connection_id = connection.id,
            .provider_id = connection.provider_id,
            .model_id = model.id,
            .display_label = formatted_label.empty() ? model.id : formatted_label,
        };
    };

    if (app_state.selected_connection_id.has_value() && app_state.selected_model_id.has_value()) {
        if (const ProviderConnection* connection =
                find_connection_by_id(*app_state.selected_connection_id)) {
            const auto models_entry = app_state.models_by_connection.find(connection->id);
            if (models_entry != app_state.models_by_connection.end()) {
                for (const auto& model : models_entry->second) {
                    if (model.id == *app_state.selected_model_id) {
                        return build_target(*connection, model);
                    }
                }
            }
            return SelectedCorroborationModel{
                .connection_id = connection->id,
                .provider_id = connection->provider_id,
                .model_id = *app_state.selected_model_id,
                .display_label = *app_state.selected_model_id,
            };
        }
    }

    if (app_state.selected_connection_id.has_value()) {
        if (const ProviderConnection* connection =
                find_connection_by_id(*app_state.selected_connection_id)) {
            const auto models_entry = app_state.models_by_connection.find(connection->id);
            if (models_entry != app_state.models_by_connection.end() &&
                !models_entry->second.empty()) {
                const auto chat_models = providers::filter_chat_models(models_entry->second);
                const ProviderModel& chosen_model =
                    chat_models.empty() ? models_entry->second.front() : chat_models.front();
                return build_target(*connection, chosen_model);
            }
        }
    }

    for (const auto& connection : app_state.connections) {
        const auto models_entry = app_state.models_by_connection.find(connection.id);
        if (models_entry == app_state.models_by_connection.end() || models_entry->second.empty()) {
            continue;
        }
        const auto chat_models = providers::filter_chat_models(models_entry->second);
        const ProviderModel& chosen_model =
            chat_models.empty() ? models_entry->second.front() : chat_models.front();
        return build_target(connection, chosen_model);
    }

    return std::nullopt;
}

std::string resolve_active_draft_text_on_demand(
    AppState& app_state, const std::string& project_id) {
    std::optional<Project> matching_project;
    std::shared_ptr<WorkController> work_controller;
    {
        std::lock_guard<std::mutex> lock(app_state.mu);
        work_controller = app_state.work_controller;
        for (const auto& project : app_state.projects) {
            if (project.id == project_id) {
                matching_project = project;
                break;
            }
        }
    }

    if (!matching_project.has_value()) {
        return {};
    }
    if (work_controller) {
        work_controller->load_project_draft_if_needed(*matching_project);
        return work_controller->snapshot(*matching_project).plain_text;
    }
    return WorkController::extract_plain_text(matching_project->draft);
}

void arm_citations_background_poll(
    bamboo::Ui& ui,
    const std::shared_ptr<CitationsController>& citations_controller,
    const std::shared_ptr<DocumentController>& document_controller) {
    const bool citations_pending =
        citations_controller &&
        (citations_controller->has_inflight_work() ||
         g_last_painted_citations_revision.load(std::memory_order_acquire) !=
             citations_controller->revision());
    const bool documents_pending =
        document_controller &&
        (document_controller->has_inflight_work() ||
         g_last_painted_citation_docs_revision.load(std::memory_order_acquire) !=
             document_controller->revision());
    if (!citations_pending && !documents_pending) {
        return;
    }

    if (ui.state().get_bool(kCitationsLayoutConfig.poll_armed_state_key, false)) {
        return;
    }
    ui.state().set_bool(kCitationsLayoutConfig.poll_armed_state_key, true);
    const std::uint64_t timer_id = ui.schedule_after(
        kCitationsLayoutConfig.background_poll_interval_seconds, [&ui]() {
            ui.state().set_bool(kCitationsLayoutConfig.poll_armed_state_key, false);
            ui.request_repaint();
        });
    if (timer_id == 0) {
        ui.state().set_bool(kCitationsLayoutConfig.poll_armed_state_key, false);
    }
}

bamboo::Element build_action_button(
    const std::string& label,
    const Palette& palette,
    float height,
    bool primary,
    bool danger,
    bool disabled) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = height <= kCitationsLayoutConfig.compact_button_height ? 12.0f : 12.5f;
    button_props.weight = primary ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = height;
    button_props.padding_x =
        height <= kCitationsLayoutConfig.compact_button_height ? 10.0f : 12.0f;
    button_props.radius = metrics::kRadiusControl;
    button_props.border = !primary;
    button_props.border_width = 1.0f;

    if (disabled) {
        button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border_soft.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        button_props.hover = false;
    } else if (danger) {
        button_props.background = TextUtils::format_hex_rgb(palette.danger_surface.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.danger_border.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.danger.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.danger_border.rgb);
    } else if (primary) {
        button_props.background = TextUtils::format_hex_rgb(palette.accent.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.accent_ink.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.focus.rgb);
    } else {
        button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text_2.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
        button_props.hover_text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    }

    Element button_element = button::build(button_props);
    button_element.shrink(0.0f);
    if (!disabled) {
        button_element.cursor(Cursor::Hand);
    }
    return button_element;
}

bamboo::Element build_badge_pill(
    const std::string& label,
    RgbHex background_color,
    RgbHex border_color,
    RgbHex text_color,
    bool monospace = false) {
    using namespace bamboo;
    Element pill = div()
                       .flex()
                       .items_center()
                       .px(8.0f)
                       .py(2.0f)
                       .rounded_full()
                       .bg(to_bamboo_color(background_color))
                       .border(1.0f, to_bamboo_color(border_color))
                       .shrink(0.0f);
    Element text_element =
        ui_label(label, 11.0f, to_bamboo_color(text_color), FontWeight::Medium);
    if (monospace) {
        text_element.font_family("monospace");
    }
    pill.child(text_element);
    return pill;
}

std::string build_citations_summary(
    const CitationsSnapshot& view_snapshot,
    bool has_active_filter,
    std::size_t matching_citation_count) {
    const std::size_t total_citations = view_snapshot.citations.size();
    const std::size_t total_sources = view_snapshot.source_groups.size();
    if (has_active_filter && total_citations > 0) {
        return std::to_string(matching_citation_count) + " of " +
               std::to_string(total_citations) + " citations";
    }
    if (total_citations == 0) {
        return "No citations";
    }
    if (total_citations == 1) {
        return "1 citation";
    }
    if (total_sources == 1) {
        return std::to_string(total_citations) + " citations of 1 source";
    }
    return std::to_string(total_citations) + " citations of " +
           std::to_string(total_sources) + " sources";
}

bool citation_matches_filter(
    const Citation& citation, const std::string& normalized_query) {
    if (TextUtils::contains_ignore_case_ascii(citation.claim, normalized_query)) {
        return true;
    }
    if (citation.passage.has_value() &&
        TextUtils::contains_ignore_case_ascii(*citation.passage, normalized_query)) {
        return true;
    }
    if (citation.cite_key.has_value() &&
        TextUtils::contains_ignore_case_ascii(*citation.cite_key, normalized_query)) {
        return true;
    }
    return false;
}

std::string format_import_headline(const CitationImportResult& import_result) {
    const std::string essay_label =
        import_result.essay_file.empty() ? "your essay" : import_result.essay_file;
    if (import_result.imported == 0 && import_result.already_imported == 0 &&
        import_result.unmatched.empty()) {
        return essay_label + " cites no sources.";
    }
    if (import_result.imported == 0 && import_result.unmatched.empty()) {
        return "Everything " + essay_label + " cites is already here.";
    }
    return "Imported " + std::to_string(import_result.imported) +
           (import_result.imported == 1 ? " citation" : " citations") +
           " from " + essay_label + ".";
}

std::string build_finding_tracking_key(const ProofreadIssue& finding, std::size_t finding_index) {
    if (!finding.id.empty()) {
        return finding.id;
    }
    const std::int64_t source_document_id =
        finding.source.has_value() ? finding.source->document_id : 0;
    return "finding-" + std::to_string(finding_index) + "-" + std::to_string(source_document_id);
}

void open_source_document(
    AppState& app_state,
    bamboo::Ui& ui,
    const std::string& project_id,
    std::int64_t document_id) {
    if (project_id.empty() || document_id <= 0) {
        return;
    }
    std::shared_ptr<DocumentController> document_controller;
    {
        std::lock_guard<std::mutex> lock(app_state.mu);
        document_controller = app_state.document_controller;
    }
    if (document_controller) {
        document_controller->select_document(project_id, document_id);
        document_controller->ensure_loaded_async(project_id);
    }
    select_workspace_tab(app_state, ui, WorkspaceTab::Documents);
}

}  // namespace

CitationsView::CitationsView(AppState& app_state) : app_state_(app_state) {}

void CitationsView::sync_filtered_groups(
    const CitationsSnapshot& view_snapshot,
    std::uint64_t source_revision,
    const std::string& raw_filter_query) {
    const std::string normalized_query =
        TextUtils::to_lower_ascii(TextUtils::trim_view(raw_filter_query));

    if (has_filter_cache_ && cached_project_id_ == view_snapshot.project_id &&
        cached_source_revision_ == source_revision &&
        cached_normalized_filter_ == normalized_query) {
        return;
    }

    const bool can_narrow_existing =
        has_filter_cache_ && cached_project_id_ == view_snapshot.project_id &&
        cached_source_revision_ == source_revision && !cached_normalized_filter_.empty() &&
        normalized_query.size() > cached_normalized_filter_.size() &&
        normalized_query.starts_with(cached_normalized_filter_);

    const std::vector<CitationSourceGroup>& source_groups =
        can_narrow_existing ? cached_filtered_groups_ : view_snapshot.source_groups;

    std::vector<CitationSourceGroup> next_groups;
    std::size_t next_matching_count = 0;

    if (normalized_query.empty()) {
        next_groups = view_snapshot.source_groups;
        next_matching_count = view_snapshot.citations.size();
    } else {
        next_groups.reserve(source_groups.size());
        for (const auto& source_group : source_groups) {
            const bool source_label_matches =
                TextUtils::contains_ignore_case_ascii(source_group.source_label, normalized_query);
            if (source_label_matches) {
                next_matching_count += source_group.citations.size();
                next_groups.push_back(source_group);
                continue;
            }
            std::vector<Citation> matching_citations;
            matching_citations.reserve(source_group.citations.size());
            for (const auto& citation : source_group.citations) {
                if (citation_matches_filter(citation, normalized_query)) {
                    matching_citations.push_back(citation);
                }
            }
            if (!matching_citations.empty()) {
                next_matching_count += matching_citations.size();
                CitationSourceGroup filtered_group;
                filtered_group.document_id = source_group.document_id;
                filtered_group.number = source_group.number;
                filtered_group.source_label = source_group.source_label;
                filtered_group.citations = std::move(matching_citations);
                next_groups.push_back(std::move(filtered_group));
            }
        }
    }

    cached_project_id_ = view_snapshot.project_id;
    cached_source_revision_ = source_revision;
    cached_normalized_filter_ = normalized_query;
    cached_filtered_groups_ = std::move(next_groups);
    cached_matching_citation_count_ = next_matching_count;
    has_filter_cache_ = true;
}

bamboo::Element CitationsView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    std::string project_id;
    bool has_project_folder = false;
    std::shared_ptr<CitationsController> citations_controller;
    std::shared_ptr<DocumentController> document_controller;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        citations_controller = app_state_.citations_controller;
        document_controller = app_state_.document_controller;
        if (const Project* selected_project = app_state_.selected_project_locked()) {
            project_id = selected_project->id;
            has_project_folder =
                selected_project->path.has_value() && !selected_project->path->empty();
        }
    }

    if (project_id.empty() || !citations_controller) {
        return render_empty_project_state(palette);
    }

    citations_controller->ensure_loaded_async(project_id);

    // Sync document headings into CitationsController ONLY when DocumentController's revision
    // advances (or once from AppState fallback), avoiding per-frame document copies and rescans.
    if (document_controller) {
        document_controller->ensure_loaded_async(project_id);
        const std::uint64_t document_revision = document_controller->revision();
        if (document_revision > 0 &&
            citations_controller->synced_documents_revision(project_id) != document_revision) {
            const DocumentWorkspaceSnapshot documents_snapshot =
                document_controller->snapshot(project_id);
            if (!documents_snapshot.documents.empty()) {
                citations_controller->sync_document_labels(
                    project_id, documents_snapshot.documents, document_revision);
            } else {
                std::vector<ProjectDocument> fallback_documents;
                {
                    std::lock_guard<std::mutex> lock(app_state_.mu);
                    const auto documents_entry = app_state_.documents_by_project.find(project_id);
                    if (documents_entry != app_state_.documents_by_project.end()) {
                        fallback_documents = documents_entry->second;
                    }
                }
                citations_controller->sync_document_labels(
                    project_id, fallback_documents, document_revision);
            }
        }
    } else {
        std::vector<ProjectDocument> fallback_documents;
        {
            std::lock_guard<std::mutex> lock(app_state_.mu);
            const auto documents_entry = app_state_.documents_by_project.find(project_id);
            if (documents_entry != app_state_.documents_by_project.end()) {
                fallback_documents = documents_entry->second;
            }
        }
        citations_controller->sync_document_labels(project_id, fallback_documents, 0);
    }

    const CitationsSnapshot view_snapshot = citations_controller->snapshot(project_id);
    const std::string filter_query =
        ui.state().get_string(kCitationsLayoutConfig.filter_state_key, "");
    const bool has_active_filter = TextUtils::has_non_whitespace(filter_query);
    sync_filtered_groups(view_snapshot, citations_controller->revision(), filter_query);

    g_last_painted_citations_revision.store(
        citations_controller->revision(), std::memory_order_release);
    if (document_controller) {
        g_last_painted_citation_docs_revision.store(
            document_controller->revision(), std::memory_order_release);
    }
    arm_citations_background_poll(ui, citations_controller, document_controller);

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.bg));
    root.child(render_toolbar(
        ui,
        citations_controller,
        view_snapshot,
        project_id,
        has_project_folder,
        filter_query,
        cached_matching_citation_count_,
        palette));
    root.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    if ((view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) ||
        (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty())) {
        root.child(render_notifications(ui, citations_controller, view_snapshot, palette));
    }

    if (view_snapshot.last_import.has_value()) {
        root.child(div()
                       .full_width()
                       .px(kCitationsLayoutConfig.content_padding_x)
                       .pt(10.0f)
                       .shrink(0.0f)
                       .child(render_import_summary_banner(
                           ui, citations_controller, view_snapshot, palette)));
    }

    ScrollOptions body_scroll;
    body_scroll.enabled = true;
    body_scroll.axis = ScrollAxis::Vertical;
    body_scroll.mode = ScrollbarMode::Auto;

    Element scroll_viewport = div()
                                  .flex_col()
                                  .items_center()
                                  .grow(1.0f)
                                  .basis(px(0.0f))
                                  .full_width()
                                  .min_h(px(0.0f))
                                  .px(kCitationsLayoutConfig.content_padding_x)
                                  .pt(kCitationsLayoutConfig.content_padding_top)
                                  .pb(kCitationsLayoutConfig.content_padding_bottom)
                                  .scroll_enabled(true)
                                  .scroll_options(body_scroll)
                                  .scroll_key(kCitationsLayoutConfig.scroll_state_key);

    Element content_column = div()
                                 .flex_col()
                                 .full_width()
                                 .max_w(px(kCitationsLayoutConfig.content_max_width))
                                 .gap(12.0f)
                                 .shrink(0.0f);

    if (view_snapshot.last_corroboration.has_value()) {
        content_column.child(
            render_corroboration_section(ui, citations_controller, view_snapshot, palette));
    }

    if (view_snapshot.loading && view_snapshot.citations.empty()) {
        content_column.child(
            ui_label("Loading citations\xE2\x80\xA6", 13.0f, to_bamboo_color(palette.text_3)));
    } else if (view_snapshot.source_groups.empty()) {
        const std::string empty_guidance =
            has_project_folder
                ? "In the Work tab, select Check sources to find the claims your sources back up, "
                  "then cite them. Import from essay adds the citations your LaTeX essay already "
                  "makes."
                : "In the Work tab, select Check sources to find the claims your sources back up, "
                  "then cite them.";
        Element empty_state = div()
                                  .flex_col()
                                  .items_center()
                                  .full_width()
                                  .max_w(px(kCitationsLayoutConfig.empty_state_max_width))
                                  .pt(40.0f)
                                  .pb(80.0f)
                                  .gap(6.0f);
        empty_state.child(ui_label(
            "No citations yet", 17.0f, to_bamboo_color(palette.text), FontWeight::Medium));
        empty_state.child(text(empty_guidance)
                              .text_size(13.0f)
                              .leading(1.54f)
                              .text_color(to_bamboo_color(palette.text_3))
                              .text_align(TextAlign::Center)
                              .text_wrap(TextWrap::Wrap)
                              .text_selectable(false));
        Element center_wrap = div().flex().justify_center().full_width();
        center_wrap.child(empty_state);
        content_column.child(center_wrap);
    } else if (has_active_filter && cached_filtered_groups_.empty()) {
        const std::string trimmed_filter = TextUtils::trim(filter_query);
        Element empty_filter_row =
            div().flex().items_center().wrap().gap(6.0f).p(12.0f).full_width();
        empty_filter_row.child(ui_label(
            "No citations match \xE2\x80\x9C" + trimmed_filter + "\xE2\x80\x9D.",
            13.0f,
            to_bamboo_color(palette.text_3)));
        Element show_all_link =
            div()
                .cursor(Cursor::Hand)
                .child(ui_label(
                    "Show all", 13.0f, to_bamboo_color(palette.accent), FontWeight::Medium));
        show_all_link.on_click([&ui]() {
            ui.state().set_string(kCitationsLayoutConfig.filter_state_key, "");
            ui.request_repaint();
        });
        empty_filter_row.child(show_all_link);
        content_column.child(empty_filter_row);
    } else {
        for (const auto& source_group : cached_filtered_groups_) {
            content_column.child(render_source_group_card(
                ui, citations_controller, view_snapshot, source_group, palette));
        }

        content_column.child(
            div()
                .pt(4.0f)
                .child(text("Removing a citation here doesn't change the [n] already in your draft "
                            "or \\cite{...} in your .tex/.bib files, and numbers are never reused.")
                           .text_size(11.5f)
                           .leading(1.48f)
                           .text_color(to_bamboo_color(palette.text_3))
                           .text_wrap(TextWrap::Wrap)
                           .text_selectable(false)));
    }

    scroll_viewport.child(content_column);
    root.child(scroll_viewport);
    return root;
}

bamboo::Element CitationsView::render_empty_project_state(const Palette& palette) const {
    using namespace bamboo;
    return div()
        .flex_col()
        .items_center()
        .justify_center()
        .size_full()
        .p(28.0f)
        .gap(8.0f)
        .bg(to_bamboo_color(palette.bg))
        .child(ui_label(
            "No project selected", 17.0f, to_bamboo_color(palette.text), FontWeight::Medium))
        .child(text("Choose a project from the sidebar to review its IEEE citations, import "
                    "citations from your essay, or check your draft against uploaded sources.")
                   .text_size(13.0f)
                   .leading(1.5f)
                   .text_color(to_bamboo_color(palette.text_3))
                   .text_align(TextAlign::Center)
                   .text_wrap(TextWrap::Wrap)
                   .max_w(px(460.0f))
                   .text_selectable(false));
}

bamboo::Element CitationsView::render_toolbar(
    bamboo::Ui& ui,
    const std::shared_ptr<CitationsController>& controller,
    const CitationsSnapshot& view_snapshot,
    const std::string& project_id,
    bool has_project_folder,
    const std::string& filter_query,
    std::size_t matching_citation_count,
    const Palette& palette) const {
    using namespace bamboo;

    const bool has_active_filter = TextUtils::has_non_whitespace(filter_query);
    Element toolbar = div()
                          .flex()
                          .wrap()
                          .items_center()
                          .gap(16.0f)
                          .full_width()
                          .px(kCitationsLayoutConfig.toolbar_padding_x)
                          .py(kCitationsLayoutConfig.toolbar_padding_y)
                          .shrink(0.0f);

    toolbar.child(ui_label(
        build_citations_summary(view_snapshot, has_active_filter, matching_citation_count),
        12.0f,
        to_bamboo_color(palette.text_3)));

    if (!view_snapshot.source_groups.empty()) {
        field::InputProps filter_input_props;
        filter_input_props.name = "cowriter_citations_filter_" + project_id;
        filter_input_props.value = filter_query;
        filter_input_props.placeholder = "Filter by source, claim or key";
        filter_input_props.size = 12.5f;
        filter_input_props.height = std::max(22.0f, kCitationsLayoutConfig.action_button_height - 2.0f);
        filter_input_props.padding_x = 0.0f;
        filter_input_props.radius = 0.0f;
        filter_input_props.border_width = 0.0f;
        filter_input_props.background = "transparent";
        filter_input_props.border_color = "transparent";
        filter_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        filter_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);

        Element filter_input = field::build(filter_input_props);
        filter_input.grow(1.0f).basis(px(0.0f));
        filter_input.on_text_change([&ui](const std::string& next_query) {
            ui.state().set_string(kCitationsLayoutConfig.filter_state_key, next_query);
            ui.request_repaint();
        });

        Element filter_box = div()
                                 .flex()
                                 .items_center()
                                 .gap(7.0f)
                                 .w(px(kCitationsLayoutConfig.filter_input_width))
                                 .h(px(kCitationsLayoutConfig.action_button_height))
                                 .px(9.0f)
                                 .rounded(metrics::kRadiusControl)
                                 .bg(to_bamboo_color(palette.field_bg))
                                 .border(1.0f, to_bamboo_color(palette.field_border))
                                 .shrink(0.0f)
                                 .child(svg_icon(
                                     icons::kSearch, 13.5f, to_bamboo_color(palette.text_3)))
                                 .child(filter_input);
        toolbar.child(filter_box);
    }

    toolbar.child(div().grow(1.0f).basis(px(0.0f)));

    Element actions_row = div().flex().items_center().wrap().gap(8.0f).shrink(0.0f);

    Element check_sources_button = build_action_button(
        view_snapshot.checking_sources ? "Checking sources\xE2\x80\xA6" : "Check sources",
        palette,
        kCitationsLayoutConfig.action_button_height,
        false,
        false,
        view_snapshot.checking_sources);
    if (!view_snapshot.checking_sources) {
        check_sources_button.on_click([&ui, &app_state = app_state_, controller, project_id]() {
            std::optional<SelectedCorroborationModel> selected_model;
            {
                std::lock_guard<std::mutex> lock(app_state.mu);
                selected_model = resolve_selected_model_locked(app_state);
            }
            if (!selected_model.has_value()) {
                controller->report_error(
                    "Connect a provider and select a model in Settings before checking sources.");
                ui.request_repaint();
                return;
            }
            ProofreadRequest request;
            request.project_id = project_id;
            request.connection_id = selected_model->connection_id;
            request.provider = selected_model->provider_id;
            request.model = selected_model->model_id;
            request.text = resolve_active_draft_text_on_demand(app_state, project_id);
            controller->corroborate_async(std::move(request));
            arm_citations_background_poll(ui, controller, nullptr);
            ui.request_repaint();
        });
    }
    actions_row.child(check_sources_button);

    if (has_project_folder) {
        Element import_button = build_action_button(
            view_snapshot.importing ? "Importing\xE2\x80\xA6" : "Import from essay",
            palette,
            kCitationsLayoutConfig.action_button_height,
            false,
            false,
            view_snapshot.importing);
        if (!view_snapshot.importing) {
            import_button.on_click([&ui, controller, project_id]() {
                controller->import_from_essay_async(project_id);
                arm_citations_background_poll(ui, controller, nullptr);
                ui.request_repaint();
            });
        }
        actions_row.child(import_button);
    }

    Element refresh_icon_button = div()
                                      .flex()
                                      .items_center()
                                      .justify_center()
                                      .size(px(kCitationsLayoutConfig.action_button_height),
                                            px(kCitationsLayoutConfig.action_button_height))
                                      .rounded(metrics::kRadiusControl)
                                      .bg(to_bamboo_color(palette.elevated))
                                      .border(1.0f, to_bamboo_color(palette.border_soft))
                                      .shrink(0.0f)
                                      .child(svg_icon(
                                          icons::kRefresh,
                                          13.0f,
                                          to_bamboo_color(view_snapshot.loading ? palette.text_3
                                                                                : palette.text_2)));
    if (!view_snapshot.loading) {
        refresh_icon_button.cursor(Cursor::Hand);
        refresh_icon_button.on_click([&ui, controller, project_id]() {
            controller->refresh_async(project_id);
            arm_citations_background_poll(ui, controller, nullptr);
            ui.request_repaint();
        });
    }
    actions_row.child(refresh_icon_button);

    toolbar.child(actions_row);
    return toolbar;
}

bamboo::Element CitationsView::render_notifications(
    bamboo::Ui& ui,
    const std::shared_ptr<CitationsController>& controller,
    const CitationsSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    Element banners_column = div()
                                 .flex_col()
                                 .gap(8.0f)
                                 .full_width()
                                 .px(kCitationsLayoutConfig.toolbar_padding_x)
                                 .pt(10.0f)
                                 .shrink(0.0f);

    if (view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) {
        Element error_banner = div()
                                   .flex()
                                   .items_center()
                                   .justify_between()
                                   .gap(10.0f)
                                   .full_width()
                                   .px(12.0f)
                                   .py(8.0f)
                                   .rounded(metrics::kRadiusMd)
                                   .bg(to_bamboo_color(palette.danger_surface))
                                   .border(1.0f, to_bamboo_color(palette.danger_border));
        error_banner.child(text(*view_snapshot.error_message)
                               .text_size(12.5f)
                               .text_color(to_bamboo_color(palette.danger))
                               .text_wrap(TextWrap::Wrap)
                               .grow(1.0f)
                               .basis(px(0.0f))
                               .text_selectable(false));
        Element dismiss_button = div()
                                     .p(3.0f)
                                     .rounded(5.0f)
                                     .cursor(Cursor::Hand)
                                     .child(svg_icon(
                                         icons::kClose, 12.0f, to_bamboo_color(palette.danger)));
        dismiss_button.on_click([&ui, controller]() {
            controller->clear_notifications();
            ui.request_repaint();
        });
        error_banner.child(dismiss_button);
        banners_column.child(error_banner);
    }

    if (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty()) {
        Element status_banner = div()
                                    .flex()
                                    .items_center()
                                    .justify_between()
                                    .gap(10.0f)
                                    .full_width()
                                    .px(12.0f)
                                    .py(8.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .bg(to_bamboo_color(palette.elevated))
                                    .border(1.0f, to_bamboo_color(palette.border_soft));
        status_banner.child(text(*view_snapshot.status_message)
                                .text_size(12.5f)
                                .text_color(to_bamboo_color(palette.text_2))
                                .text_wrap(TextWrap::Wrap)
                                .grow(1.0f)
                                .basis(px(0.0f))
                                .text_selectable(false));
        Element dismiss_button = div()
                                     .p(3.0f)
                                     .rounded(5.0f)
                                     .cursor(Cursor::Hand)
                                     .child(svg_icon(
                                         icons::kClose, 12.0f, to_bamboo_color(palette.text_3)));
        dismiss_button.on_click([&ui, controller]() {
            controller->clear_notifications();
            ui.request_repaint();
        });
        status_banner.child(dismiss_button);
        banners_column.child(status_banner);
    }

    return banners_column;
}

bamboo::Element CitationsView::render_import_summary_banner(
    bamboo::Ui& ui,
    const std::shared_ptr<CitationsController>& controller,
    const CitationsSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    const CitationImportResult& import_result = *view_snapshot.last_import;
    Element banner = div()
                         .flex()
                         .items_start()
                         .gap(10.0f)
                         .full_width()
                         .px(12.0f)
                         .py(10.0f)
                         .rounded(metrics::kRadiusMd)
                         .bg(to_bamboo_color(palette.elevated))
                         .border(1.0f, to_bamboo_color(palette.border_soft));

    Element lines_col = div().flex_col().gap(4.0f).grow(1.0f).basis(px(0.0f));
    lines_col.child(text(format_import_headline(import_result))
                        .text_size(12.0f)
                        .leading(1.5f)
                        .text_color(to_bamboo_color(palette.text_2))
                        .text_wrap(TextWrap::Wrap)
                        .text_selectable(false));

    if (!import_result.unmatched.empty()) {
        lines_col.child(ui_label(
            "Not linked to a source yet:",
            12.0f,
            to_bamboo_color(palette.text_2)));

        for (std::size_t unmatched_index = 0; unmatched_index < import_result.unmatched.size();
             ++unmatched_index) {
            const auto& unmatched_cite = import_result.unmatched[unmatched_index];
            Element unmatched_row =
                div().flex().items_center().wrap().gap(6.0f).pl(10.0f).full_width();
            unmatched_row.child(ui_label(
                                    unmatched_cite.key,
                                    11.0f,
                                    to_bamboo_color(palette.text),
                                    FontWeight::Medium)
                                    .font_family("monospace"));
            if (unmatched_index < view_snapshot.unmatched_title_previews.size() &&
                view_snapshot.unmatched_title_previews[unmatched_index].has_value()) {
                unmatched_row.child(
                    text(*view_snapshot.unmatched_title_previews[unmatched_index])
                        .text_size(12.0f)
                        .text_color(to_bamboo_color(palette.text_2))
                        .text_wrap(TextWrap::Wrap)
                        .text_selectable(false));
            } else if (unmatched_cite.title.has_value() && !unmatched_cite.title->empty()) {
                unmatched_row.child(text(*unmatched_cite.title)
                                        .text_size(12.0f)
                                        .text_color(to_bamboo_color(palette.text_2))
                                        .text_wrap(TextWrap::Wrap)
                                        .text_selectable(false));
            }
            const char* unmatched_reason =
                unmatched_cite.in_bibliography
                    ? "upload this source in the Documents tab to link it"
                    : "not found in the essay's .bib files";
            unmatched_row.child(ui_label(
                std::string("(") + unmatched_reason + ")",
                12.0f,
                to_bamboo_color(palette.text_3)));
            lines_col.child(unmatched_row);
        }
    }

    banner.child(lines_col);

    Element dismiss_button = div()
                                 .p(3.0f)
                                 .rounded(5.0f)
                                 .cursor(Cursor::Hand)
                                 .shrink(0.0f)
                                 .child(svg_icon(
                                     icons::kClose, 12.0f, to_bamboo_color(palette.text_3)));
    Style dismiss_hover = dismiss_button.style();
    dismiss_hover.bg = to_bamboo_color(palette.hover);
    dismiss_button.hover_style(dismiss_hover);
    dismiss_button.on_click([&ui, controller, project_id = view_snapshot.project_id]() {
        controller->dismiss_last_import(project_id);
        ui.request_repaint();
    });
    banner.child(dismiss_button);

    return banner;
}

bamboo::Element CitationsView::render_corroboration_section(
    bamboo::Ui& ui,
    const std::shared_ptr<CitationsController>& controller,
    const CitationsSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    const CorroborationResult& corroboration = *view_snapshot.last_corroboration;

    Element section = div()
                          .flex_col()
                          .gap(10.0f)
                          .full_width()
                          .px(kCitationsLayoutConfig.card_padding_x)
                          .py(kCitationsLayoutConfig.card_padding_y)
                          .rounded(metrics::kRadiusLg)
                          .bg(to_bamboo_color(palette.elevated))
                          .border(1.0f, to_bamboo_color(palette.border_soft));

    Element header_row = div().flex().items_center().justify_between().gap(10.0f).full_width();
    Element header_left = div().flex().items_center().wrap().gap(8.0f).grow(1.0f).basis(px(0.0f));
    header_left.child(ui_label(
        "Source check findings", 13.5f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    header_left.child(build_badge_pill(
        std::to_string(corroboration.claims_checked) +
            (corroboration.claims_checked == 1 ? " claim checked" : " claims checked"),
        palette.bg,
        palette.border_soft,
        palette.text_2));
    if (view_snapshot.supported_findings_count > 0) {
        header_left.child(build_badge_pill(
            std::to_string(view_snapshot.supported_findings_count) + " supported",
            palette.source.background,
            with_alpha(palette.source.ink, 40),
            palette.source.ink));
    }
    if (view_snapshot.contradicted_findings_count > 0) {
        header_left.child(build_badge_pill(
            std::to_string(view_snapshot.contradicted_findings_count) + " contradicted",
            palette.danger_surface,
            palette.danger_border,
            palette.danger));
    }
    header_row.child(header_left);

    Element dismiss_button = div()
                                 .p(3.0f)
                                 .rounded(5.0f)
                                 .cursor(Cursor::Hand)
                                 .shrink(0.0f)
                                 .child(svg_icon(
                                     icons::kClose, 12.0f, to_bamboo_color(palette.text_3)));
    Style dismiss_hover = dismiss_button.style();
    dismiss_hover.bg = to_bamboo_color(palette.hover);
    dismiss_button.hover_style(dismiss_hover);
    dismiss_button.on_click([&ui, controller, project_id = view_snapshot.project_id]() {
        controller->dismiss_last_corroboration(project_id);
        ui.request_repaint();
    });
    header_row.child(dismiss_button);
    section.child(header_row);

    if (corroboration.note.has_value() && !corroboration.note->empty()) {
        Element note_box = div()
                               .full_width()
                               .px(10.0f)
                               .py(8.0f)
                               .rounded(metrics::kRadiusMd)
                               .bg(to_bamboo_color(palette.warning_surface()))
                               .border(1.0f, to_bamboo_color(palette.warning_border()));
        note_box.child(text(*corroboration.note)
                           .text_size(12.0f)
                           .leading(1.45f)
                           .text_color(to_bamboo_color(palette.status_warning))
                           .text_wrap(TextWrap::Wrap)
                           .text_selectable(false));
        section.child(note_box);
    }

    if (corroboration.issues.empty()) {
        section.child(
            text("No matching or contradicting passages were found in your ready sources.")
                .text_size(12.5f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_wrap(TextWrap::Wrap)
                .text_selectable(false));
        return section;
    }

    for (std::size_t finding_index = 0; finding_index < corroboration.issues.size();
         ++finding_index) {
        const ProofreadIssue& finding = corroboration.issues[finding_index];
        const CorroborationFindingPreview* cached_preview =
            (finding_index < view_snapshot.corroboration_finding_previews.size())
                ? &view_snapshot.corroboration_finding_previews[finding_index]
                : nullptr;
        const bool is_supported =
            finding.source.has_value() && finding.source->verdict == Verdict::Supports;
        const RgbHex accent_color = is_supported ? palette.source.ink : palette.danger;
        const RgbHex badge_bg =
            is_supported ? palette.source.background : palette.danger_surface;
        const RgbHex badge_border =
            is_supported ? with_alpha(palette.source.ink, 45) : palette.danger_border;

        Element card = div()
                           .flex()
                           .full_width()
                           .rounded(metrics::kRadiusMd)
                           .bg(to_bamboo_color(palette.bg))
                           .border(1.0f, to_bamboo_color(palette.border_soft));

        card.child(div()
                       .w(px(kCitationsLayoutConfig.finding_accent_width))
                       .bg(to_bamboo_color(accent_color))
                       .rounded_tl(metrics::kRadiusMd)
                       .rounded_bl(metrics::kRadiusMd)
                       .shrink(0.0f));

        Element card_body =
            div().flex_col().gap(6.0f).grow(1.0f).basis(px(0.0f)).px(12.0f).py(10.0f);

        Element meta_row =
            div().flex().items_center().justify_between().wrap().gap(8.0f).full_width();
        Element badges_row = div().flex().items_center().wrap().gap(6.0f);
        badges_row.child(build_badge_pill(
            is_supported ? "Supported" : "Contradicted", badge_bg, badge_border, accent_color));

        if (finding.source.has_value()) {
            const std::string& source_heading =
                (cached_preview != nullptr && !cached_preview->source_label.empty())
                    ? cached_preview->source_label
                    : finding.source->filename;
            if (!source_heading.empty()) {
                badges_row.child(ui_label(
                    source_heading, 12.0f, to_bamboo_color(palette.text_2), FontWeight::Medium));
            }
            if (finding.source->page.has_value()) {
                badges_row.child(ui_label(
                    "page " + std::to_string(*finding.source->page),
                    11.0f,
                    to_bamboo_color(palette.text_3)));
            }
        }
        meta_row.child(badges_row);

        if (is_supported && finding.source.has_value() && finding.source->document_id > 0) {
            const std::string finding_key = build_finding_tracking_key(finding, finding_index);
            const bool is_saving = view_snapshot.saving_finding_ids.count(finding_key) > 0;
            const bool is_saved = view_snapshot.saved_finding_ids.count(finding_key) > 0;

            std::string save_label = "Cite";
            if (is_saving) {
                save_label = "Saving\xE2\x80\xA6";
            } else if (is_saved) {
                save_label = "Cited";
            }

            Element save_button = build_action_button(
                save_label,
                palette,
                kCitationsLayoutConfig.compact_button_height,
                !is_saved,
                false,
                is_saving || is_saved);
            if (!is_saving && !is_saved) {
                NewCitationInput citation_input;
                citation_input.document_id = finding.source->document_id;
                citation_input.claim =
                    finding.quote.empty() ? finding.explanation : finding.quote;
                if (!finding.source->passage.empty()) {
                    citation_input.passage = finding.source->passage;
                }
                citation_input.chunk_id = finding.source->chunk_id;
                citation_input.page = finding.source->page;

                save_button.on_click([&ui,
                                      controller,
                                      project_id = view_snapshot.project_id,
                                      citation_input = std::move(citation_input),
                                      finding_key]() {
                    controller->create_async(project_id, citation_input, finding_key);
                    arm_citations_background_poll(ui, controller, nullptr);
                    ui.request_repaint();
                });
            }
            meta_row.child(save_button);
        }

        card_body.child(meta_row);

        const std::string& display_quote =
            (cached_preview != nullptr && !cached_preview->quote_preview.empty())
                ? cached_preview->quote_preview
                : finding.quote;
        if (!display_quote.empty()) {
            card_body.child(text("\xE2\x80\x9C" + display_quote + "\xE2\x80\x9D")
                                .text_size(13.0f)
                                .leading(1.5f)
                                .text_color(to_bamboo_color(palette.text))
                                .text_wrap(TextWrap::Wrap)
                                .text_selectable(true));
        }

        if (!finding.explanation.empty()) {
            card_body.child(text(finding.explanation)
                                .text_size(12.0f)
                                .leading(1.45f)
                                .text_color(to_bamboo_color(palette.text_2))
                                .text_wrap(TextWrap::Wrap)
                                .text_selectable(false));
        }

        const std::string& display_passage =
            (cached_preview != nullptr && !cached_preview->passage_preview.empty())
                ? cached_preview->passage_preview
                : (finding.source.has_value() ? finding.source->passage : std::string{});
        if (!display_passage.empty()) {
            Element passage_box = div().flex().gap(8.0f).full_width().pl(2.0f);
            passage_box.child(div()
                                  .w(px(2.0f))
                                  .bg(to_bamboo_color(palette.border))
                                  .shrink(0.0f));
            passage_box.child(text(display_passage)
                                  .text_size(12.0f)
                                  .leading(1.5f)
                                  .text_color(to_bamboo_color(palette.text_2))
                                  .text_wrap(TextWrap::Wrap)
                                  .grow(1.0f)
                                  .basis(px(0.0f))
                                  .text_selectable(true));
            card_body.child(passage_box);
        }

        card.child(card_body);
        section.child(card);
    }

    return section;
}

bamboo::Element CitationsView::render_source_group_card(
    bamboo::Ui& ui,
    const std::shared_ptr<CitationsController>& controller,
    const CitationsSnapshot& view_snapshot,
    const CitationSourceGroup& source_group,
    const Palette& palette) const {
    using namespace bamboo;

    Element card = div()
                       .flex_col()
                       .gap(10.0f)
                       .full_width()
                       .px(kCitationsLayoutConfig.card_padding_x)
                       .py(kCitationsLayoutConfig.card_padding_y)
                       .rounded(metrics::kRadiusLg)
                       .bg(to_bamboo_color(palette.elevated))
                       .border(1.0f, to_bamboo_color(palette.border_soft));

    Element group_header = div().flex().items_start().gap(10.0f).full_width();

    Element ieee_badge = div()
                             .flex()
                             .items_center()
                             .justify_center()
                             .min_w(px(kCitationsLayoutConfig.ieee_badge_min_width))
                             .px(5.0f)
                             .py(1.0f)
                             .rounded(5.0f)
                             .bg(to_bamboo_color(palette.source.background))
                             .shrink(0.0f);
    ieee_badge.child(ui_label(
                         "[" + std::to_string(source_group.number) + "]",
                         12.0f,
                         to_bamboo_color(palette.source.ink),
                         FontWeight::Bold)
                         .font_family("monospace"));
    group_header.child(ieee_badge);

    Element source_title_wrap = div().flex_col().gap(2.0f).grow(1.0f).basis(px(0.0f));
    source_title_wrap.child(text(source_group.source_label)
                                .text_size(13.5f)
                                .font_weight(FontWeight::SemiBold)
                                .text_color(to_bamboo_color(palette.text))
                                .text_wrap(TextWrap::Wrap)
                                .text_selectable(true));
    const std::size_t claim_count = source_group.citations.size();
    source_title_wrap.child(ui_label(
        std::to_string(claim_count) + (claim_count == 1 ? " citation" : " citations"),
        12.0f,
        to_bamboo_color(palette.text_2)));
    group_header.child(source_title_wrap);

    if (source_group.document_id > 0) {
        Element open_source_button = build_action_button(
            "Open source",
            palette,
            kCitationsLayoutConfig.compact_button_height,
            false,
            false,
            false);
        open_source_button.on_click([&ui,
                                     &app_state = app_state_,
                                     project_id = view_snapshot.project_id,
                                     document_id = source_group.document_id]() {
            open_source_document(app_state, ui, project_id, document_id);
        });
        group_header.child(open_source_button);
    }

    card.child(group_header);

    for (const auto& citation : source_group.citations) {
        card.child(render_citation_entry(ui, controller, view_snapshot, citation, palette));
    }

    return card;
}

bamboo::Element CitationsView::render_citation_entry(
    bamboo::Ui& ui,
    const std::shared_ptr<CitationsController>& controller,
    const CitationsSnapshot& view_snapshot,
    const Citation& citation,
    const Palette& palette) const {
    using namespace bamboo;

    const std::int64_t citation_id = citation.id;
    const std::string citation_id_string = std::to_string(citation_id);
    const bool is_deleting = view_snapshot.deleting_citation_ids.count(citation_id) > 0;
    const std::string confirming_id =
        ui.state().get_string(kCitationsLayoutConfig.confirm_delete_state_key, "");
    const bool is_confirming_delete = !is_deleting && confirming_id == citation_id_string;

    const auto preview_entry = view_snapshot.citation_previews.find(citation_id);
    const std::string& display_claim =
        (preview_entry != view_snapshot.citation_previews.end())
            ? preview_entry->second.claim_preview
            : citation.claim;

    Element entry =
        div().flex_col().gap(5.0f).full_width().pl(kCitationsLayoutConfig.entry_indent_left);
    if (is_deleting) {
        entry.opacity(0.5f);
    }

    entry.child(div().full_width().pb(5.0f).child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft))));

    entry.child(text("\xE2\x80\x9C" + display_claim + "\xE2\x80\x9D")
                    .text_size(13.0f)
                    .leading(1.54f)
                    .text_color(to_bamboo_color(palette.text))
                    .text_wrap(TextWrap::Wrap)
                    .text_selectable(true));

    const std::optional<std::string>& display_passage =
        (preview_entry != view_snapshot.citation_previews.end())
            ? preview_entry->second.passage_preview
            : citation.passage;
    if (display_passage.has_value() && !display_passage->empty()) {
        Element passage_box = div().flex().gap(10.0f).full_width();
        passage_box.child(div()
                              .w(px(2.0f))
                              .bg(to_bamboo_color(palette.border))
                              .shrink(0.0f));
        passage_box.child(text(*display_passage)
                              .text_size(12.0f)
                              .leading(1.5f)
                              .text_color(to_bamboo_color(palette.text_2))
                              .text_wrap(TextWrap::Wrap)
                              .grow(1.0f)
                              .basis(px(0.0f))
                              .text_selectable(true));
        entry.child(passage_box);
    }

    std::string meta = "From your draft";
    if (citation.origin == CitationOrigin::Essay) {
        meta = "From your essay";
        if (citation.cite_key.has_value() && !citation.cite_key->empty()) {
            meta += " \xC2\xB7 " + *citation.cite_key;
        }
    }
    if (citation.page.has_value()) {
        meta += " \xC2\xB7 page " + std::to_string(*citation.page);
    }
    if (citation.bib_registered) {
        meta += (citation.bib_file.has_value() && !citation.bib_file->empty())
                    ? (" \xC2\xB7 in " + *citation.bib_file)
                    : " \xC2\xB7 in .bib";
    }

    Element footer_row = div().flex().wrap().items_center().gap(8.0f).full_width();
    footer_row.child(div()
                         .grow(1.0f)
                         .basis(px(0.0f))
                         .child(ui_label(meta, 11.0f, to_bamboo_color(palette.text_3))));

    Element delete_controls = div().flex().items_center().gap(6.0f).shrink(0.0f);
    if (is_confirming_delete) {
        delete_controls.child(ui_label(
            "Remove this citation?", 12.0f, to_bamboo_color(palette.danger)));
        Element keep_button = build_action_button(
            "Keep", palette, kCitationsLayoutConfig.compact_button_height, false, false, false);
        keep_button.on_click([&ui]() {
            ui.state().erase(kCitationsLayoutConfig.confirm_delete_state_key);
            ui.request_repaint();
        });
        delete_controls.child(keep_button);

        Element confirm_button = build_action_button(
            "Remove", palette, kCitationsLayoutConfig.compact_button_height, false, true, false);
        confirm_button.on_click(
            [&ui, controller, project_id = view_snapshot.project_id, citation_id]() {
                ui.state().erase(kCitationsLayoutConfig.confirm_delete_state_key);
                controller->delete_async(project_id, citation_id);
                arm_citations_background_poll(ui, controller, nullptr);
                ui.request_repaint();
            });
        delete_controls.child(confirm_button);
    } else {
        Element remove_button = build_action_button(
            "Remove",
            palette,
            kCitationsLayoutConfig.compact_button_height,
            false,
            false,
            is_deleting);
        if (!is_deleting) {
            remove_button.on_click([&ui, citation_id_string]() {
                ui.state().set_string(
                    kCitationsLayoutConfig.confirm_delete_state_key, citation_id_string);
                ui.request_repaint();
            });
        }
        delete_controls.child(remove_button);
    }

    footer_row.child(delete_controls);
    entry.child(footer_row);
    return entry;
}

}  // namespace cowriter::ui
