#include "ui/citations_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/providers.hpp"
#include "core/sources.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct CitationsLayoutConfig {
    float header_padding_x = 20.0f;
    float header_padding_y = 14.0f;
    float content_padding_x = 20.0f;
    float content_padding_top = 16.0f;
    float content_padding_bottom = 28.0f;
    float content_max_width = 860.0f;
    float card_padding_x = 16.0f;
    float card_padding_y = 14.0f;
    float action_button_height = 30.0f;
    float compact_button_height = 26.0f;
    float ieee_badge_min_width = 36.0f;
    float finding_accent_width = 3.0f;
    float background_poll_interval_seconds = 0.05f;
    std::size_t max_claim_chars = 420;
    std::size_t max_passage_chars = 340;
    std::size_t max_unmatched_title_chars = 100;
    const char* scroll_state_key = "cowriter_citations_scroll";
    const char* poll_armed_state_key = "cowriter.citations.poll_armed";
    const char* confirm_delete_state_key = "cowriter.citations.confirm_delete_id";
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

std::string format_hex_color(RgbHex color_value) {
    char hex_buffer[16];
    std::snprintf(hex_buffer, sizeof(hex_buffer), "#%06x", color_value.rgb & 0xFFFFFFu);
    return std::string(hex_buffer);
}

std::string collapse_and_truncate_text(std::string_view raw_text, std::size_t max_codepoints) {
    std::string single_line;
    single_line.reserve(raw_text.size());
    bool previous_was_whitespace = true;
    for (unsigned char byte : raw_text) {
        if (std::isspace(byte) != 0) {
            if (!previous_was_whitespace) {
                single_line.push_back(' ');
                previous_was_whitespace = true;
            }
        } else {
            single_line.push_back(static_cast<char>(byte));
            previous_was_whitespace = false;
        }
    }
    if (!single_line.empty() && single_line.back() == ' ') {
        single_line.pop_back();
    }

    std::size_t codepoint_count = 0;
    std::size_t cut_byte_offset = single_line.size();
    for (std::size_t byte_index = 0; byte_index < single_line.size();) {
        const unsigned char leading_byte = static_cast<unsigned char>(single_line[byte_index]);
        std::size_t sequence_length = 1;
        if ((leading_byte & 0x80u) == 0x00u) {
            sequence_length = 1;
        } else if ((leading_byte & 0xE0u) == 0xC0u) {
            sequence_length = 2;
        } else if ((leading_byte & 0xF0u) == 0xE0u) {
            sequence_length = 3;
        } else if ((leading_byte & 0xF8u) == 0xF0u) {
            sequence_length = 4;
        }
        ++codepoint_count;
        if (codepoint_count == max_codepoints && byte_index + sequence_length < single_line.size()) {
            cut_byte_offset = byte_index;
            break;
        }
        byte_index = std::min(single_line.size(), byte_index + sequence_length);
    }

    if (cut_byte_offset < single_line.size()) {
        return single_line.substr(0, cut_byte_offset) + "...";
    }
    return single_line;
}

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
        button_props.background = format_hex_color(palette.elevated);
        button_props.border_color = format_hex_color(palette.border_soft);
        button_props.text_color = format_hex_color(palette.text_3);
        button_props.hover = false;
    } else if (danger) {
        button_props.background = format_hex_color(palette.danger_surface);
        button_props.border_color = format_hex_color(palette.danger_border);
        button_props.text_color = format_hex_color(palette.danger);
        button_props.hover_background = format_hex_color(palette.danger_border);
    } else if (primary) {
        button_props.background = format_hex_color(palette.accent);
        button_props.text_color = format_hex_color(palette.accent_ink);
        button_props.hover_background = format_hex_color(palette.focus);
    } else {
        button_props.background = format_hex_color(palette.elevated);
        button_props.border_color = format_hex_color(palette.border);
        button_props.text_color = format_hex_color(palette.text_2);
        button_props.hover_background = format_hex_color(palette.hover);
        button_props.hover_text_color = format_hex_color(palette.text);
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

std::string build_citations_summary_subtitle(const CitationsSnapshot& view_snapshot) {
    const std::size_t total_citations = view_snapshot.citations.size();
    const std::size_t total_sources = view_snapshot.source_groups.size();
    if (total_citations == 0) {
        return "No citations saved yet";
    }
    if (total_citations == 1) {
        return "1 citation from 1 source";
    }
    if (total_sources == 1) {
        return std::to_string(total_citations) + " citations from 1 source";
    }
    return std::to_string(total_citations) + " citations across " +
           std::to_string(total_sources) + " sources";
}

std::string format_import_headline(const CitationImportResult& import_result) {
    const std::string essay_label =
        import_result.essay_file.empty() ? "your essay" : import_result.essay_file;
    if (import_result.imported == 0 && import_result.already_imported == 0 &&
        import_result.unmatched.empty()) {
        return essay_label + " cites no sources.";
    }
    if (import_result.imported == 0 && import_result.unmatched.empty()) {
        return "Everything " + essay_label + " cites is already saved here (" +
               std::to_string(import_result.already_imported) + " already imported).";
    }
    std::string headline = "Imported " + std::to_string(import_result.imported) +
                           (import_result.imported == 1 ? " citation" : " citations") +
                           " from " + essay_label;
    if (import_result.already_imported > 0) {
        headline += " (" + std::to_string(import_result.already_imported) + " already imported)";
    }
    headline += ".";
    return headline;
}

std::string build_finding_tracking_key(const ProofreadIssue& finding, std::size_t finding_index) {
    if (!finding.id.empty()) {
        return finding.id;
    }
    const std::int64_t source_document_id =
        finding.source.has_value() ? finding.source->document_id : 0;
    return "finding-" + std::to_string(finding_index) + "-" + std::to_string(source_document_id);
}

std::string resolve_finding_source_label(
    const IssueSource& source_info,
    const std::unordered_map<std::int64_t, const ProjectDocument*>& documents_by_id) {
    const auto document_entry = documents_by_id.find(source_info.document_id);
    if (document_entry != documents_by_id.end() && document_entry->second != nullptr) {
        const std::string heading = sources::document_heading(*document_entry->second);
        if (!heading.empty()) {
            return heading;
        }
    }
    if (!source_info.filename.empty()) {
        return source_info.filename;
    }
    return "Source #" + std::to_string(source_info.document_id);
}

}  // namespace

CitationsView::CitationsView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element CitationsView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    std::optional<Project> active_project;
    std::shared_ptr<CitationsController> citations_controller;
    std::shared_ptr<DocumentController> document_controller;
    std::shared_ptr<WorkController> work_controller;
    std::vector<ProjectDocument> fallback_documents;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        citations_controller = app_state_.citations_controller;
        document_controller = app_state_.document_controller;
        work_controller = app_state_.work_controller;
        if (const Project* selected_project = app_state_.selected_project_locked()) {
            active_project = *selected_project;
            const auto documents_entry = app_state_.documents_by_project.find(selected_project->id);
            if (documents_entry != app_state_.documents_by_project.end()) {
                fallback_documents = documents_entry->second;
            }
        }
    }

    if (!active_project.has_value() || active_project->id.empty() || !citations_controller) {
        return render_empty_project_state(palette);
    }

    const std::string& project_id = active_project->id;
    citations_controller->ensure_loaded_async(project_id);

    std::vector<ProjectDocument> project_documents = std::move(fallback_documents);
    if (document_controller) {
        document_controller->ensure_loaded_async(project_id);
        const DocumentWorkspaceSnapshot documents_snapshot =
            document_controller->snapshot(project_id);
        if (!documents_snapshot.documents.empty()) {
            project_documents = documents_snapshot.documents;
        }
    }

    std::string draft_text;
    if (work_controller) {
        work_controller->load_project_draft_if_needed(*active_project);
        draft_text = work_controller->snapshot(*active_project).plain_text;
    } else {
        draft_text = WorkController::extract_plain_text(active_project->draft);
    }

    const CitationsSnapshot view_snapshot =
        citations_controller->snapshot(project_id, project_documents);

    g_last_painted_citations_revision.store(
        citations_controller->revision(), std::memory_order_release);
    if (document_controller) {
        g_last_painted_citation_docs_revision.store(
            document_controller->revision(), std::memory_order_release);
    }
    arm_citations_background_poll(ui, citations_controller, document_controller);

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.bg));
    root.child(render_header_bar(
        ui, citations_controller, view_snapshot, *active_project, draft_text, palette));
    root.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    if ((view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) ||
        (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty())) {
        root.child(render_notifications(ui, citations_controller, view_snapshot, palette));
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
                                 .gap(14.0f)
                                 .shrink(0.0f);

    if (view_snapshot.last_import.has_value()) {
        content_column.child(render_import_summary_banner(
            ui, citations_controller, project_id, *view_snapshot.last_import, palette));
    }

    if (view_snapshot.last_corroboration.has_value()) {
        content_column.child(render_corroboration_section(
            ui, citations_controller, view_snapshot, project_documents, palette));
    }

    if (view_snapshot.loading && view_snapshot.citations.empty()) {
        content_column.child(
            div()
                .flex_col()
                .items_center()
                .justify_center()
                .full_width()
                .py(40.0f)
                .child(ui_label(
                    "Loading citations...", 13.5f, to_bamboo_color(palette.text_3))));
    } else if (view_snapshot.source_groups.empty()) {
        const bool has_project_folder =
            active_project->path.has_value() && !active_project->path->empty();
        const std::string empty_guidance =
            has_project_folder
                ? "Click Check Sources to find claims your uploaded sources back up, or click "
                  "Import from Essay to pull existing citations from your project folder."
                : "Click Check Sources to compare your draft against uploaded sources and save "
                  "IEEE-numbered citations here.";
        Element empty_card = div()
                                 .flex_col()
                                 .items_center()
                                 .justify_center()
                                 .full_width()
                                 .px(24.0f)
                                 .py(36.0f)
                                 .gap(8.0f)
                                 .rounded(metrics::kRadiusLg)
                                 .border(1.0f, to_bamboo_color(palette.border_soft))
                                 .bg(to_bamboo_color(palette.elevated));
        empty_card.child(svg_icon(icons::kCite, 24.0f, to_bamboo_color(palette.text_3)));
        empty_card.child(ui_label(
            "No citations yet", 16.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
        empty_card.child(text(empty_guidance)
                             .text_size(13.0f)
                             .leading(1.5f)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_align(TextAlign::Center)
                             .text_wrap(TextWrap::Wrap)
                             .max_w(px(500.0f))
                             .text_selectable(false));
        content_column.child(empty_card);
    } else {
        for (const auto& source_group : view_snapshot.source_groups) {
            content_column.child(render_source_group_card(
                ui, citations_controller, view_snapshot, source_group, palette));
        }

        content_column.child(
            text("Removing a citation here does not modify your draft or .tex/.bib files, "
                 "and citation numbers are never reused.")
                .text_size(11.5f)
                .leading(1.45f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_wrap(TextWrap::Wrap)
                .text_selectable(false));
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
        .gap(10.0f)
        .bg(to_bamboo_color(palette.bg))
        .child(svg_icon(icons::kCite, 26.0f, to_bamboo_color(palette.text_3)))
        .child(ui_label(
            "No project selected", 18.0f, to_bamboo_color(palette.text), FontWeight::SemiBold))
        .child(text("Choose a project from the sidebar to review its IEEE citations, import "
                    "citations from your essay, or check your draft against uploaded sources.")
                   .text_size(13.5f)
                   .text_color(to_bamboo_color(palette.text_3))
                   .text_align(TextAlign::Center)
                   .text_wrap(TextWrap::Wrap)
                   .max_w(px(460.0f))
                   .text_selectable(false));
}

bamboo::Element CitationsView::render_header_bar(
    bamboo::Ui& ui,
    const std::shared_ptr<CitationsController>& controller,
    const CitationsSnapshot& view_snapshot,
    const Project& active_project,
    const std::string& draft_text,
    const Palette& palette) const {
    using namespace bamboo;

    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .wrap()
                         .gap(12.0f)
                         .full_width()
                         .px(kCitationsLayoutConfig.header_padding_x)
                         .py(kCitationsLayoutConfig.header_padding_y)
                         .shrink(0.0f);

    Element title_column = div().flex_col().gap(3.0f).shrink(0.0f);
    Element title_row = div().flex().items_center().gap(8.0f);
    title_row.child(svg_icon(icons::kCite, 16.0f, to_bamboo_color(palette.accent)));
    title_row.child(
        ui_label("Citations", 18.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    title_row.child(build_badge_pill(
        std::to_string(view_snapshot.citations.size()),
        palette.source.background,
        with_alpha(palette.source.ink, 38),
        palette.source.ink));
    title_column.child(title_row);
    title_column.child(ui_label(
        build_citations_summary_subtitle(view_snapshot),
        12.0f,
        to_bamboo_color(palette.text_3)));
    header.child(title_column);

    Element actions_row = div().flex().items_center().wrap().gap(8.0f).shrink(0.0f);

    Element import_button = build_action_button(
        view_snapshot.importing ? "Importing..." : "Import from Essay",
        palette,
        kCitationsLayoutConfig.action_button_height,
        false,
        false,
        view_snapshot.importing);
    if (!view_snapshot.importing) {
        import_button.on_click([&ui, controller, project_id = active_project.id]() {
            controller->import_from_essay_async(project_id);
            arm_citations_background_poll(ui, controller, nullptr);
            ui.request_repaint();
        });
    }
    actions_row.child(import_button);

    Element check_sources_button = build_action_button(
        view_snapshot.checking_sources ? "Checking Sources..." : "Check Sources",
        palette,
        kCitationsLayoutConfig.action_button_height,
        true,
        false,
        view_snapshot.checking_sources);
    if (!view_snapshot.checking_sources) {
        check_sources_button.on_click([&ui,
                                       &app_state = app_state_,
                                       controller,
                                       project_id = active_project.id,
                                       draft_text]() {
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
            request.text = draft_text;
            controller->corroborate_async(std::move(request));
            arm_citations_background_poll(ui, controller, nullptr);
            ui.request_repaint();
        });
    }
    actions_row.child(check_sources_button);

    Element refresh_button = build_action_button(
        view_snapshot.loading ? "Refreshing..." : "Refresh",
        palette,
        kCitationsLayoutConfig.action_button_height,
        false,
        false,
        view_snapshot.loading);
    if (!view_snapshot.loading) {
        refresh_button.on_click([&ui, controller, project_id = active_project.id]() {
            controller->refresh_async(project_id);
            arm_citations_background_poll(ui, controller, nullptr);
            ui.request_repaint();
        });
    }
    actions_row.child(refresh_button);

    header.child(actions_row);
    return header;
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
                                 .px(kCitationsLayoutConfig.header_padding_x)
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
        Element dismiss_button = build_action_button(
            "Dismiss",
            palette,
            kCitationsLayoutConfig.compact_button_height,
            false,
            true,
            false);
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
                                    .bg(to_bamboo_color(palette.accent_surface()))
                                    .border(1.0f, to_bamboo_color(palette.border));
        status_banner.child(text(*view_snapshot.status_message)
                                .text_size(12.5f)
                                .text_color(to_bamboo_color(palette.text))
                                .text_wrap(TextWrap::Wrap)
                                .grow(1.0f)
                                .basis(px(0.0f))
                                .text_selectable(false));
        Element dismiss_button = build_action_button(
            "Dismiss",
            palette,
            kCitationsLayoutConfig.compact_button_height,
            false,
            false,
            false);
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
    const std::string& project_id,
    const CitationImportResult& import_result,
    const Palette& palette) const {
    using namespace bamboo;

    Element banner = div()
                         .flex_col()
                         .gap(10.0f)
                         .full_width()
                         .px(kCitationsLayoutConfig.card_padding_x)
                         .py(kCitationsLayoutConfig.card_padding_y)
                         .rounded(metrics::kRadiusLg)
                         .bg(to_bamboo_color(palette.elevated))
                         .border(1.0f, to_bamboo_color(palette.border));

    Element top_row = div().flex().items_center().justify_between().gap(10.0f).full_width();
    Element title_cluster = div().flex().items_center().wrap().gap(8.0f).grow(1.0f).basis(px(0.0f));
    title_cluster.child(ui_label(
        "Essay Import Summary", 13.5f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    title_cluster.child(build_badge_pill(
        std::to_string(import_result.imported) + " imported",
        with_alpha(palette.status_completed, 16),
        with_alpha(palette.status_completed, 45),
        palette.status_completed));
    if (import_result.already_imported > 0) {
        title_cluster.child(build_badge_pill(
            std::to_string(import_result.already_imported) + " already imported",
            palette.bg,
            palette.border_soft,
            palette.text_2));
    }
    if (!import_result.unmatched.empty()) {
        title_cluster.child(build_badge_pill(
            std::to_string(import_result.unmatched.size()) + " unmatched",
            palette.warning_surface(),
            palette.warning_border(),
            palette.status_warning));
    }
    top_row.child(title_cluster);

    Element dismiss_button = build_action_button(
        "Dismiss", palette, kCitationsLayoutConfig.compact_button_height, false, false, false);
    dismiss_button.on_click([&ui, controller, project_id]() {
        controller->dismiss_last_import(project_id);
        ui.request_repaint();
    });
    top_row.child(dismiss_button);
    banner.child(top_row);

    banner.child(text(format_import_headline(import_result))
                     .text_size(12.5f)
                     .leading(1.45f)
                     .text_color(to_bamboo_color(palette.text_2))
                     .text_wrap(TextWrap::Wrap)
                     .text_selectable(false));

    if (!import_result.unmatched.empty()) {
        Element unmatched_box = div()
                                    .flex_col()
                                    .gap(6.0f)
                                    .full_width()
                                    .px(12.0f)
                                    .py(10.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .bg(to_bamboo_color(palette.bg))
                                    .border(1.0f, to_bamboo_color(palette.border_soft));
        unmatched_box.child(ui_label(
            "Not linked to a source yet:",
            11.5f,
            to_bamboo_color(palette.text_2),
            FontWeight::Medium));

        for (const auto& unmatched_cite : import_result.unmatched) {
            Element unmatched_row = div().flex().items_center().wrap().gap(8.0f).full_width();
            unmatched_row.child(build_badge_pill(
                unmatched_cite.key,
                palette.elevated,
                palette.border,
                palette.text,
                true));
            if (unmatched_cite.title.has_value() && !unmatched_cite.title->empty()) {
                unmatched_row.child(text(collapse_and_truncate_text(
                                             *unmatched_cite.title,
                                             kCitationsLayoutConfig.max_unmatched_title_chars))
                                        .text_size(12.0f)
                                        .text_color(to_bamboo_color(palette.text_2))
                                        .text_wrap(TextWrap::Wrap)
                                        .text_selectable(false));
            }
            const char* unmatched_reason =
                unmatched_cite.in_bibliography
                    ? "upload this source in Documents to link it"
                    : "not found in the essay's .bib files";
            unmatched_row.child(ui_label(
                std::string("(") + unmatched_reason + ")",
                11.5f,
                to_bamboo_color(palette.text_3)));
            unmatched_box.child(unmatched_row);
        }
        banner.child(unmatched_box);
    }

    return banner;
}

bamboo::Element CitationsView::render_corroboration_section(
    bamboo::Ui& ui,
    const std::shared_ptr<CitationsController>& controller,
    const CitationsSnapshot& view_snapshot,
    const std::vector<ProjectDocument>& project_documents,
    const Palette& palette) const {
    using namespace bamboo;

    const CorroborationResult& corroboration = *view_snapshot.last_corroboration;
    std::unordered_map<std::int64_t, const ProjectDocument*> documents_by_id;
    documents_by_id.reserve(project_documents.size());
    for (const auto& document : project_documents) {
        documents_by_id.emplace(document.id, &document);
    }

    std::size_t supported_count = 0;
    std::size_t contradicted_count = 0;
    for (const auto& finding : corroboration.issues) {
        if (!finding.source.has_value()) {
            continue;
        }
        if (finding.source->verdict == Verdict::Supports) {
            ++supported_count;
        } else {
            ++contradicted_count;
        }
    }

    Element section = div()
                          .flex_col()
                          .gap(10.0f)
                          .full_width()
                          .px(kCitationsLayoutConfig.card_padding_x)
                          .py(kCitationsLayoutConfig.card_padding_y)
                          .rounded(metrics::kRadiusLg)
                          .bg(to_bamboo_color(palette.elevated))
                          .border(1.0f, to_bamboo_color(palette.border));

    Element header_row = div().flex().items_center().justify_between().gap(10.0f).full_width();
    Element header_left = div().flex().items_center().wrap().gap(8.0f).grow(1.0f).basis(px(0.0f));
    header_left.child(ui_label(
        "Source Check Findings", 14.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    header_left.child(build_badge_pill(
        std::to_string(corroboration.claims_checked) +
            (corroboration.claims_checked == 1 ? " claim checked" : " claims checked"),
        palette.bg,
        palette.border_soft,
        palette.text_2));
    if (supported_count > 0) {
        header_left.child(build_badge_pill(
            std::to_string(supported_count) + " supported",
            palette.source.background,
            with_alpha(palette.source.ink, 40),
            palette.source.ink));
    }
    if (contradicted_count > 0) {
        header_left.child(build_badge_pill(
            std::to_string(contradicted_count) + " contradicted",
            palette.danger_surface,
            palette.danger_border,
            palette.danger));
    }
    header_row.child(header_left);

    Element dismiss_button = build_action_button(
        "Dismiss", palette, kCitationsLayoutConfig.compact_button_height, false, false, false);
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
        section.child(text("No matching or contradicting passages were found in your ready sources.")
                          .text_size(12.5f)
                          .text_color(to_bamboo_color(palette.text_3))
                          .text_wrap(TextWrap::Wrap)
                          .text_selectable(false));
        return section;
    }

    for (std::size_t finding_index = 0; finding_index < corroboration.issues.size();
         ++finding_index) {
        const ProofreadIssue& finding = corroboration.issues[finding_index];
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
            div().flex_col().gap(8.0f).grow(1.0f).basis(px(0.0f)).px(12.0f).py(10.0f);

        Element meta_row = div().flex().items_center().justify_between().wrap().gap(8.0f).full_width();
        Element badges_row = div().flex().items_center().wrap().gap(6.0f);
        badges_row.child(build_badge_pill(
            is_supported ? "Supported" : "Contradicted", badge_bg, badge_border, accent_color));

        if (finding.source.has_value()) {
            const std::string source_heading =
                resolve_finding_source_label(*finding.source, documents_by_id);
            badges_row.child(ui_label(
                source_heading, 12.0f, to_bamboo_color(palette.text_2), FontWeight::Medium));
            if (finding.source->page.has_value()) {
                badges_row.child(build_badge_pill(
                    "p. " + std::to_string(*finding.source->page),
                    palette.elevated,
                    palette.border_soft,
                    palette.text_3));
            }
        }
        meta_row.child(badges_row);

        if (is_supported && finding.source.has_value() && finding.source->document_id > 0) {
            const std::string finding_key = build_finding_tracking_key(finding, finding_index);
            const bool is_saving = view_snapshot.saving_finding_ids.count(finding_key) > 0;
            const bool is_saved = view_snapshot.saved_finding_ids.count(finding_key) > 0;

            std::string save_label = "Save Citation";
            if (is_saving) {
                save_label = "Saving...";
            } else if (is_saved) {
                save_label = "Saved";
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

        if (!finding.quote.empty()) {
            card_body.child(
                text("\"" +
                     collapse_and_truncate_text(
                         finding.quote, kCitationsLayoutConfig.max_claim_chars) +
                     "\"")
                    .text_size(13.0f)
                    .leading(1.45f)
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

        if (finding.source.has_value() && !finding.source->passage.empty()) {
            Element passage_box = div()
                                      .flex()
                                      .gap(8.0f)
                                      .full_width()
                                      .px(10.0f)
                                      .py(6.0f)
                                      .rounded(metrics::kRadiusSm)
                                      .bg(to_bamboo_color(palette.elevated));
            passage_box.child(div()
                                  .w(px(2.0f))
                                  .bg(to_bamboo_color(palette.border))
                                  .rounded_full()
                                  .shrink(0.0f));
            passage_box.child(text(collapse_and_truncate_text(
                                       finding.source->passage,
                                       kCitationsLayoutConfig.max_passage_chars))
                                  .text_size(12.0f)
                                  .leading(1.45f)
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

    Element group_header = div().flex().items_center().gap(10.0f).full_width();

    Element ieee_badge = div()
                             .flex()
                             .items_center()
                             .justify_center()
                             .min_w(px(kCitationsLayoutConfig.ieee_badge_min_width))
                             .px(7.0f)
                             .py(3.0f)
                             .rounded(metrics::kRadiusSm)
                             .bg(to_bamboo_color(palette.source.background))
                             .border(1.0f, to_bamboo_color(with_alpha(palette.source.ink, 35)))
                             .shrink(0.0f);
    ieee_badge.child(ui_label(
                         "[" + std::to_string(source_group.number) + "]",
                         12.0f,
                         to_bamboo_color(palette.source.ink),
                         FontWeight::SemiBold)
                         .font_family("monospace"));
    group_header.child(ieee_badge);

    Element source_title_wrap = div().flex_col().gap(2.0f).grow(1.0f).basis(px(0.0f));
    source_title_wrap.child(text(source_group.source_label)
                                .text_size(14.0f)
                                .font_weight(FontWeight::SemiBold)
                                .text_color(to_bamboo_color(palette.text))
                                .text_wrap(TextWrap::Wrap)
                                .text_selectable(true));
    const std::size_t claim_count = source_group.citations.size();
    source_title_wrap.child(ui_label(
        std::to_string(claim_count) + (claim_count == 1 ? " cited claim" : " cited claims"),
        11.5f,
        to_bamboo_color(palette.text_3)));
    group_header.child(source_title_wrap);

    card.child(group_header);

    for (const auto& citation : source_group.citations) {
        card.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)));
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

    Element entry = div().flex_col().gap(8.0f).full_width().pl(8.0f);
    if (is_deleting) {
        entry.opacity(0.55f);
    }

    entry.child(
        text("\"" +
             collapse_and_truncate_text(citation.claim, kCitationsLayoutConfig.max_claim_chars) +
             "\"")
            .text_size(13.0f)
            .leading(1.5f)
            .text_color(to_bamboo_color(palette.text))
            .text_wrap(TextWrap::Wrap)
            .text_selectable(true));

    if (citation.passage.has_value() && !citation.passage->empty()) {
        Element passage_box = div()
                                  .flex()
                                  .gap(8.0f)
                                  .full_width()
                                  .px(10.0f)
                                  .py(6.0f)
                                  .rounded(metrics::kRadiusSm)
                                  .bg(to_bamboo_color(palette.bg));
        passage_box.child(div()
                              .w(px(2.0f))
                              .bg(to_bamboo_color(palette.border))
                              .rounded_full()
                              .shrink(0.0f));
        passage_box.child(text(collapse_and_truncate_text(
                                   *citation.passage, kCitationsLayoutConfig.max_passage_chars))
                              .text_size(12.0f)
                              .leading(1.45f)
                              .text_color(to_bamboo_color(palette.text_2))
                              .text_wrap(TextWrap::Wrap)
                              .grow(1.0f)
                              .basis(px(0.0f))
                              .text_selectable(true));
        entry.child(passage_box);
    }

    Element footer_row = div().flex().items_center().justify_between().wrap().gap(8.0f).full_width();
    Element pills_row = div().flex().items_center().wrap().gap(6.0f);

    const bool from_essay = (citation.origin == CitationOrigin::Essay);
    pills_row.child(build_badge_pill(
        from_essay ? "Essay" : "Draft",
        from_essay ? palette.accent_surface() : palette.bg,
        from_essay ? with_alpha(palette.accent, 45) : palette.border_soft,
        from_essay ? palette.accent : palette.text_2));

    if (citation.page.has_value()) {
        pills_row.child(build_badge_pill(
            "p. " + std::to_string(*citation.page),
            palette.bg,
            palette.border_soft,
            palette.text_2));
    }

    if (citation.cite_key.has_value() && !citation.cite_key->empty()) {
        pills_row.child(build_badge_pill(
            *citation.cite_key,
            palette.bg,
            palette.border,
            palette.text,
            true));
    }

    if (citation.bib_registered) {
        const std::string bib_badge_label =
            (citation.bib_file.has_value() && !citation.bib_file->empty())
                ? ("In " + *citation.bib_file)
                : std::string("In .bib");
        pills_row.child(build_badge_pill(
            bib_badge_label,
            with_alpha(palette.status_completed, 14),
            with_alpha(palette.status_completed, 40),
            palette.status_completed));
    }

    footer_row.child(pills_row);

    Element delete_controls = div().flex().items_center().gap(6.0f).shrink(0.0f);
    if (is_confirming_delete) {
        delete_controls.child(ui_label(
            "Remove citation?", 11.5f, to_bamboo_color(palette.danger), FontWeight::Medium));
        Element keep_button = build_action_button(
            "Keep", palette, kCitationsLayoutConfig.compact_button_height, false, false, false);
        keep_button.on_click([&ui]() {
            ui.state().erase(kCitationsLayoutConfig.confirm_delete_state_key);
            ui.request_repaint();
        });
        delete_controls.child(keep_button);

        Element confirm_button = build_action_button(
            "Delete", palette, kCitationsLayoutConfig.compact_button_height, false, true, false);
        confirm_button.on_click(
            [&ui, controller, project_id = view_snapshot.project_id, citation_id]() {
                ui.state().erase(kCitationsLayoutConfig.confirm_delete_state_key);
                controller->delete_async(project_id, citation_id);
                arm_citations_background_poll(ui, controller, nullptr);
                ui.request_repaint();
            });
        delete_controls.child(confirm_button);
    } else {
        Element delete_button = build_action_button(
            is_deleting ? "Deleting..." : "Delete",
            palette,
            kCitationsLayoutConfig.compact_button_height,
            false,
            false,
            is_deleting);
        if (!is_deleting) {
            delete_button.on_click([&ui, citation_id_string]() {
                ui.state().set_string(
                    kCitationsLayoutConfig.confirm_delete_state_key, citation_id_string);
                ui.request_repaint();
            });
        }
        delete_controls.child(delete_button);
    }

    footer_row.child(delete_controls);
    entry.child(footer_row);
    return entry;
}

}  // namespace cowriter::ui
