#include "ui/documents_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/markdown/MarkdownApi.hpp>
#include <bamboo/components/resize/ResizeApi.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

#include "core/sources.hpp"
#include "core/text_utils.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct DocumentsLayoutConfig {
    float split_min_width = 860.0f;
    float default_window_width = 1280.0f;
    float split_default_ratio = 0.48f;
    float split_min_list_width = 300.0f;
    float split_min_preview_width = 320.0f;
    float split_handle_thickness = 6.0f;
    float split_line_thickness = 1.0f;
    float header_padding_x = 20.0f;
    float header_padding_y = 14.0f;
    float toolbar_padding_x = 20.0f;
    float toolbar_padding_y = 10.0f;
    float pane_padding = 16.0f;
    float card_padding = 12.0f;
    float action_button_height = 30.0f;
    float compact_button_height = 26.0f;
    float input_height = 32.0f;
    float stacked_list_max_height = 280.0f;
    float background_poll_interval_seconds = 0.05f;
    float indexing_poll_interval_seconds = 2.0f;
    const char* split_key = "cowriter_documents_split";
    const char* detail_tab_state_key = "cowriter.documents.detail_tab";
    const char* background_poll_state_key = "cowriter.documents.background_poll_armed";
    const char* indexing_poll_state_key = "cowriter.documents.indexing_poll_armed";
};

constexpr DocumentsLayoutConfig kDocumentsLayoutConfig{};

std::atomic<std::uint64_t> g_last_painted_documents_revision{0};

bool is_blank_text(std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](unsigned char character) {
        return std::isspace(character) != 0;
    });
}

float compute_available_content_width(bamboo::Ui& ui, bool sidebar_collapsed) {
    const float window_width =
        ui.width() > 0.0f ? ui.width() : kDocumentsLayoutConfig.default_window_width;
    const float frame_chrome_width = kSidebarSplitConfig.content_frame_inset * 2.0f;
    if (sidebar_collapsed) {
        return std::max(0.0f, window_width - frame_chrome_width);
    }
    const float estimated_sidebar_width =
        std::max(kSidebarSplitConfig.min_sidebar_width,
                 window_width * kSidebarSplitConfig.default_ratio);
    return std::max(
        0.0f,
        window_width - estimated_sidebar_width - kSidebarSplitConfig.handle_thickness -
            frame_chrome_width);
}

void arm_background_poll(
    bamboo::Ui& ui, const std::shared_ptr<DocumentController>& controller) {
    if (!controller) {
        return;
    }
    const std::uint64_t current_revision = controller->revision();
    const bool needs_poll =
        controller->has_inflight_work() ||
        g_last_painted_documents_revision.load(std::memory_order_acquire) != current_revision;
    if (!needs_poll) {
        return;
    }
    if (ui.state().get_bool(kDocumentsLayoutConfig.background_poll_state_key, false)) {
        return;
    }
    ui.state().set_bool(kDocumentsLayoutConfig.background_poll_state_key, true);
    const std::uint64_t timer_id = ui.schedule_after(
        kDocumentsLayoutConfig.background_poll_interval_seconds, [&ui]() {
            ui.state().set_bool(kDocumentsLayoutConfig.background_poll_state_key, false);
            ui.request_repaint();
        });
    if (timer_id == 0) {
        ui.state().set_bool(kDocumentsLayoutConfig.background_poll_state_key, false);
    }
}

void arm_indexing_poll(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const std::string& project_id) {
    if (!controller || project_id.empty()) {
        return;
    }
    if (ui.state().get_bool(kDocumentsLayoutConfig.indexing_poll_state_key, false)) {
        return;
    }
    ui.state().set_bool(kDocumentsLayoutConfig.indexing_poll_state_key, true);
    const std::uint64_t timer_id = ui.schedule_after(
        kDocumentsLayoutConfig.indexing_poll_interval_seconds,
        [&ui, controller, project_id]() {
            ui.state().set_bool(kDocumentsLayoutConfig.indexing_poll_state_key, false);
            if (controller->has_active_indexing(project_id)) {
                controller->refresh_documents_async(project_id);
                arm_background_poll(ui, controller);
                ui.request_repaint();
            }
        });
    if (timer_id == 0) {
        ui.state().set_bool(kDocumentsLayoutConfig.indexing_poll_state_key, false);
    }
}

bamboo::Element build_styled_button(
    const std::string& label,
    const Palette& palette,
    float height,
    bool primary,
    bool danger,
    bool active,
    bool disabled) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = height <= kDocumentsLayoutConfig.compact_button_height ? 12.0f : 12.5f;
    button_props.weight = primary ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = height;
    button_props.padding_x = height <= kDocumentsLayoutConfig.compact_button_height ? 10.0f : 12.0f;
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
    } else if (active) {
        button_props.background = TextUtils::format_hex_rgb(palette.active.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.accent.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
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

bamboo::Element build_input_field(
    const std::string& field_name,
    const std::string& field_value,
    const std::string& placeholder,
    const Palette& palette,
    bool disabled = false) {
    using namespace bamboo;
    field::InputProps input_props;
    input_props.name = field_name;
    input_props.value = field_value;
    input_props.placeholder = placeholder;
    input_props.size = 13.0f;
    input_props.height = kDocumentsLayoutConfig.input_height;
    input_props.padding_x = 10.0f;
    input_props.radius = metrics::kRadiusControl;
    input_props.border_width = 1.0f;
    input_props.border_color = TextUtils::format_hex_rgb(palette.field_border.rgb);
    input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    input_props.disabled = disabled;

    Element input_element = field::build(input_props);
    input_element.grow(1.0f).basis(px(0.0f));
    return input_element;
}

RgbHex status_accent_color(const ProjectDocument& document, const Palette& palette) {
    switch (document.index_status) {
        case DocumentIndexStatus::Pending:
            return palette.status_pending;
        case DocumentIndexStatus::Extracting:
            return palette.status_running;
        case DocumentIndexStatus::Ready:
            return sources::is_flattened(document) ? palette.status_warning
                                                   : palette.status_completed;
        case DocumentIndexStatus::Failed:
            return palette.status_failed;
    }
    return palette.status_pending;
}

bamboo::Element build_status_pill(const std::string& label, RgbHex tone_color) {
    using namespace bamboo;
    Element pill = div()
                       .flex()
                       .items_center()
                       .gap(6.0f)
                       .px(9.0f)
                       .py(3.0f)
                       .rounded_full()
                       .bg(to_bamboo_color(with_alpha(tone_color, 14)))
                       .border(1.0f, to_bamboo_color(with_alpha(tone_color, 45)))
                       .shrink(0.0f);
    pill.child(div().size(px(6.0f), px(6.0f)).rounded_full().bg(to_bamboo_color(tone_color)));
    pill.child(ui_label(label, 11.5f, to_bamboo_color(tone_color), FontWeight::Medium));
    return pill;
}

bamboo::Element build_embedding_status_pill(
    const DocumentWorkspaceSnapshot& view_snapshot, const Palette& palette) {
    const auto& embedding_status = view_snapshot.embedding_status;
    std::string status_label = "Semantic search off";
    RgbHex status_color = palette.text_3;

    if (view_snapshot.has_embedding_status) {
        switch (embedding_status.state) {
            case EmbeddingState::Off:
                status_label = "Semantic search off";
                status_color = palette.text_3;
                break;
            case EmbeddingState::Embedding:
                if (embedding_status.total > 0) {
                    status_label = "Embedding " + std::to_string(embedding_status.embedded) + "/" +
                                   std::to_string(embedding_status.total);
                } else {
                    status_label = "Embedding...";
                }
                status_color = palette.status_running;
                break;
            case EmbeddingState::Ready:
                if (embedding_status.total > 0) {
                    status_label = "Semantic ready (" + std::to_string(embedding_status.embedded) +
                                   "/" + std::to_string(embedding_status.total) + ")";
                } else {
                    status_label = "Semantic ready";
                }
                status_color = palette.status_completed;
                break;
            case EmbeddingState::Failed:
                status_label = "Embedding failed";
                status_color = palette.status_failed;
                break;
        }
    }

    return build_status_pill(status_label, status_color);
}

bamboo::Element build_markdown_block(
    bamboo::Ui& ui,
    const std::string& block_key,
    const std::string& markdown_source,
    const Palette& palette,
    float font_size) {
    using namespace bamboo;
    markdown::ViewProps markdown_props;
    markdown_props.source = markdown_source;
    markdown_props.key = block_key;
    markdown_props.selectable = true;
    markdown_props.scroll = false;
    markdown_props.copy_button = false;
    markdown_props.highlight = true;
    markdown_props.typography.size = font_size;
    markdown_props.typography.line_height = 1.55f;
    markdown_props.typography.text = to_bamboo_color(palette.text);
    markdown_props.typography.muted = to_bamboo_color(palette.text_3);
    markdown_props.typography.heading = to_bamboo_color(palette.text);
    markdown_props.typography.link = to_bamboo_color(palette.accent);
    markdown_props.typography.border = to_bamboo_color(palette.border);
    markdown_props.typography.code_bg = to_bamboo_color(palette.bg);
    markdown_props.typography.quote_bar = to_bamboo_color(palette.accent);
    markdown_props.typography.table_header_bg = to_bamboo_color(palette.bg);
    return markdown::view(ui, markdown_props);
}

const ProjectDocument* find_selected_document(const DocumentWorkspaceSnapshot& view_snapshot) {
    if (!view_snapshot.selected_document_id.has_value()) {
        return nullptr;
    }
    for (const auto& document : view_snapshot.documents) {
        if (document.id == *view_snapshot.selected_document_id) {
            return &document;
        }
    }
    return nullptr;
}

std::string build_document_metadata_line(
    const ProjectDocument& document, const std::string& heading) {
    std::string metadata_line;
    auto append_segment = [&metadata_line](const std::string& segment) {
        if (segment.empty()) {
            return;
        }
        if (!metadata_line.empty()) {
            metadata_line += " · ";
        }
        metadata_line += segment;
    };

    if (!document.filename.empty() && document.filename != heading) {
        append_segment(document.filename);
    }
    append_segment(sources::format_file_size(document.size_bytes));
    if (document.page_count.has_value() && *document.page_count > 0) {
        append_segment(
            std::to_string(*document.page_count) +
            (*document.page_count == 1 ? " page" : " pages"));
    }
    if (document.language.has_value() && !document.language->empty()) {
        append_segment(*document.language);
    }
    return metadata_line;
}

void trigger_file_upload_picker(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const std::string& project_id) {
    if (!controller || project_id.empty()) {
        return;
    }
    const std::optional<std::string> picked_file_path = ui.pick_file("Source document", "");
    if (!picked_file_path.has_value() || is_blank_text(*picked_file_path)) {
        return;
    }
    controller->upload_document_async(project_id, *picked_file_path);
    arm_background_poll(ui, controller);
    ui.request_repaint();
}

}  // namespace

DocumentsView::DocumentsView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element DocumentsView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    std::optional<std::string> selected_project_id;
    bool sidebar_collapsed = false;
    std::shared_ptr<DocumentController> controller;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        selected_project_id = app_state_.selected_project_id;
        sidebar_collapsed = app_state_.sidebar_collapsed;
        controller = app_state_.document_controller;
    }

    if (!selected_project_id.has_value() || selected_project_id->empty() || !controller) {
        return render_empty_project_state(palette);
    }

    const std::string& project_id = *selected_project_id;
    controller->ensure_loaded_async(project_id);

    const DocumentWorkspaceSnapshot view_snapshot = controller->snapshot(project_id);
    g_last_painted_documents_revision.store(controller->revision(), std::memory_order_release);
    arm_background_poll(ui, controller);

    if (view_snapshot.has_active_indexing) {
        arm_indexing_poll(ui, controller, project_id);
    }

    const ProjectDocument* selected_document = find_selected_document(view_snapshot);
    if (selected_document != nullptr &&
        selected_document->index_status == DocumentIndexStatus::Ready &&
        view_snapshot.loaded_pages_document_id != selected_document->id &&
        !view_snapshot.loading_pages) {
        controller->load_document_pages_async(project_id, selected_document->id);
        arm_background_poll(ui, controller);
    }

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.bg));
    root.child(render_header_bar(ui, controller, view_snapshot, palette));
    root.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    if ((view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) ||
        (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty())) {
        root.child(render_banners(ui, controller, view_snapshot, palette));
    }

    root.child(render_toolbar(ui, controller, view_snapshot, palette));
    root.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    if (selected_document == nullptr) {
        Element list_container =
            div().flex_col().grow(1.0f).basis(px(0.0f)).full_width().min_h(px(0.0f));
        list_container.child(render_document_list(ui, controller, view_snapshot, palette));
        root.child(list_container);
        return root;
    }

    const float available_width = compute_available_content_width(ui, sidebar_collapsed);
    const bool use_horizontal_split = available_width >= kDocumentsLayoutConfig.split_min_width;

    if (use_horizontal_split) {
        Element split_row =
            div().flex().grow(1.0f).basis(px(0.0f)).full_width().min_h(px(0.0f));

        Element left_pane =
            div().flex_col().grow(1.0f).basis(px(0.0f)).h(pct(100.0f)).min_h(px(0.0f));
        left_pane.child(render_document_list(ui, controller, view_snapshot, palette));
        split_row.child(left_pane);

        resize::ResizeProps splitter_props;
        splitter_props.axis = resize::ResizeAxis::Horizontal;
        splitter_props.handle = resize::ResizeHandle::Hairline;
        splitter_props.thickness = kDocumentsLayoutConfig.split_handle_thickness;
        splitter_props.line_thickness = kDocumentsLayoutConfig.split_line_thickness;
        splitter_props.line_color = "border";
        splitter_props.ratio = kDocumentsLayoutConfig.split_default_ratio;
        splitter_props.min_a = kDocumentsLayoutConfig.split_min_list_width;
        splitter_props.min_b = kDocumentsLayoutConfig.split_min_preview_width;
        splitter_props.radius = 0.0f;
        splitter_props.key = kDocumentsLayoutConfig.split_key;
        split_row.child(resize::build(splitter_props, ui));

        Element right_pane =
            div().flex_col().grow(1.0f).basis(px(0.0f)).h(pct(100.0f)).min_h(px(0.0f));
        right_pane.child(
            render_detail_pane(ui, controller, view_snapshot, *selected_document, palette));
        split_row.child(right_pane);

        root.child(split_row);
    } else {
        Element stacked_body =
            div().flex_col().grow(1.0f).basis(px(0.0f)).full_width().min_h(px(0.0f));

        Element top_list_pane = div()
                                    .flex_col()
                                    .full_width()
                                    .h(px(kDocumentsLayoutConfig.stacked_list_max_height))
                                    .shrink(0.0f);
        top_list_pane.child(render_document_list(ui, controller, view_snapshot, palette));
        stacked_body.child(top_list_pane);

        stacked_body.child(
            div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

        Element bottom_detail_pane =
            div().flex_col().grow(1.0f).basis(px(0.0f)).full_width().min_h(px(0.0f));
        bottom_detail_pane.child(
            render_detail_pane(ui, controller, view_snapshot, *selected_document, palette));
        stacked_body.child(bottom_detail_pane);

        root.child(stacked_body);
    }

    return root;
}

bamboo::Element DocumentsView::render_empty_project_state(const Palette& palette) const {
    using namespace bamboo;
    return div()
        .flex_col()
        .items_center()
        .justify_center()
        .size_full()
        .p(28.0f)
        .gap(10.0f)
        .bg(to_bamboo_color(palette.bg))
        .child(ui_label("No project selected", 18.0f, to_bamboo_color(palette.text), FontWeight::SemiBold))
        .child(text("Choose a project from the sidebar to upload, inspect, and search its source documents.")
                   .text_size(13.5f)
                   .text_color(to_bamboo_color(palette.text_3))
                   .text_align(TextAlign::Center)
                   .text_wrap(TextWrap::Wrap)
                   .max_w(px(440.0f))
                   .text_selectable(false));
}

bamboo::Element DocumentsView::render_header_bar(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    const std::size_t total_count = view_snapshot.documents.size();
    const std::string count_label =
        total_count == 0
            ? "No sources"
            : (std::to_string(total_count) + (total_count == 1 ? " source" : " sources"));

    std::size_t reading_count = 0;
    for (const auto& document : view_snapshot.documents) {
        if (sources::is_indexing(document)) {
            ++reading_count;
        }
    }

    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .wrap()
                         .gap(12.0f)
                         .full_width()
                         .px(kDocumentsLayoutConfig.header_padding_x)
                         .py(kDocumentsLayoutConfig.header_padding_y)
                         .bg(to_bamboo_color(palette.elevated))
                         .shrink(0.0f);

    Element left_group = div().flex().items_center().gap(10.0f).wrap();
    left_group.child(svg_icon(icons::kFile, 17.0f, to_bamboo_color(palette.accent)));
    left_group.child(
        ui_label("Documents", 17.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    left_group.child(div()
                         .px(8.0f)
                         .py(2.0f)
                         .rounded_full()
                         .bg(to_bamboo_color(palette.bg))
                         .border(1.0f, to_bamboo_color(palette.border_soft))
                         .child(ui_label(
                             count_label, 11.5f, to_bamboo_color(palette.text_2), FontWeight::Medium)));
    if (reading_count > 0) {
        left_group.child(build_status_pill(
            std::to_string(reading_count) + " reading", palette.status_running));
    }
    header.child(left_group);

    Element right_group = div().flex().items_center().gap(8.0f).wrap().shrink(0.0f);
    right_group.child(build_embedding_status_pill(view_snapshot, palette));

    const std::string project_id = view_snapshot.project_id;
    Element refresh_button = build_styled_button(
        view_snapshot.loading ? "Refreshing..." : "Refresh",
        palette,
        kDocumentsLayoutConfig.action_button_height,
        false,
        false,
        false,
        view_snapshot.loading);
    if (!view_snapshot.loading) {
        refresh_button.on_click([&ui, controller, project_id]() {
            controller->refresh_documents_async(project_id);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        });
    }
    right_group.child(refresh_button);

    Element upload_button = build_styled_button(
        view_snapshot.uploading ? "Uploading..." : "Upload",
        palette,
        kDocumentsLayoutConfig.action_button_height,
        true,
        false,
        false,
        view_snapshot.uploading);
    if (!view_snapshot.uploading) {
        upload_button.on_click([&ui, controller, project_id]() {
            trigger_file_upload_picker(ui, controller, project_id);
        });
    }
    right_group.child(upload_button);

    header.child(right_group);
    return header;
}

bamboo::Element DocumentsView::render_banners(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    Element banner_column = div()
                                .flex_col()
                                .full_width()
                                .px(kDocumentsLayoutConfig.header_padding_x)
                                .pt(10.0f)
                                .gap(8.0f)
                                .shrink(0.0f);

    if (view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) {
        Element error_banner = div()
                                   .flex()
                                   .items_center()
                                   .justify_between()
                                   .gap(12.0f)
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
                               .grow(1.0f));
        Element dismiss_button = build_styled_button(
            "Dismiss",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            true,
            false,
            false);
        dismiss_button.on_click([&ui, controller]() {
            controller->clear_notifications();
            ui.request_repaint();
        });
        error_banner.child(dismiss_button);
        banner_column.child(error_banner);
    }

    if (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty()) {
        Element status_banner = div()
                                    .flex()
                                    .items_center()
                                    .justify_between()
                                    .gap(12.0f)
                                    .full_width()
                                    .px(12.0f)
                                    .py(8.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .bg(to_bamboo_color(palette.elevated))
                                    .border(1.0f, to_bamboo_color(palette.status_completed));
        status_banner.child(text(*view_snapshot.status_message)
                                .text_size(12.5f)
                                .text_color(to_bamboo_color(palette.text))
                                .text_wrap(TextWrap::Wrap)
                                .grow(1.0f));
        Element dismiss_button = build_styled_button(
            "Dismiss",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            false,
            false,
            false);
        dismiss_button.on_click([&ui, controller]() {
            controller->clear_notifications();
            ui.request_repaint();
        });
        status_banner.child(dismiss_button);
        banner_column.child(status_banner);
    }

    return banner_column;
}

bamboo::Element DocumentsView::render_toolbar(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    Element toolbar = div()
                          .flex()
                          .items_center()
                          .justify_between()
                          .wrap()
                          .gap(10.0f)
                          .full_width()
                          .px(kDocumentsLayoutConfig.toolbar_padding_x)
                          .py(kDocumentsLayoutConfig.toolbar_padding_y)
                          .bg(to_bamboo_color(palette.bg))
                          .shrink(0.0f);

    Element filter_field = build_input_field(
        "cowriter_documents_filter_input",
        view_snapshot.filter_query,
        "Filter by title, author, year, or filename...",
        palette);
    filter_field.min_w(px(200.0f));
    filter_field.on_text_change([&ui, controller](const std::string& next_query) {
        controller->set_filter_query(next_query);
        ui.request_repaint();
    });
    toolbar.child(filter_field);

    Element sort_group = div().flex().items_center().gap(6.0f).shrink(0.0f);
    sort_group.child(ui_label("Sort:", 12.0f, to_bamboo_color(palette.text_3), FontWeight::Medium));

    auto add_sort_button = [&](const std::string& label, sources::SortOrder sort_order) {
        const bool is_active = view_snapshot.sort_order == sort_order;
        Element sort_button = build_styled_button(
            label,
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            false,
            is_active,
            false);
        sort_button.on_click([&ui, controller, sort_order]() {
            controller->set_sort_order(sort_order);
            ui.request_repaint();
        });
        sort_group.child(sort_button);
    };

    add_sort_button("Newest", sources::SortOrder::NewestFirst);
    add_sort_button("Name", sources::SortOrder::NameAsc);
    add_sort_button("Status", sources::SortOrder::Status);

    toolbar.child(sort_group);
    return toolbar;
}

bamboo::Element DocumentsView::render_document_list(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    ScrollOptions list_scroll_options;
    list_scroll_options.enabled = true;
    list_scroll_options.axis = ScrollAxis::Vertical;
    list_scroll_options.mode = ScrollbarMode::Auto;

    Element viewport = div()
                           .flex_col()
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .full_width()
                           .min_h(px(0.0f))
                           .scroll_enabled(true)
                           .scroll_options(list_scroll_options)
                           .scroll_key("cowriter_documents_list_scroll");

    Element content = div()
                          .flex_col()
                          .full_width()
                          .p(kDocumentsLayoutConfig.pane_padding)
                          .gap(10.0f);

    if (view_snapshot.documents.empty()) {
        if (view_snapshot.loading) {
            content.child(div()
                              .flex_col()
                              .items_center()
                              .justify_center()
                              .full_width()
                              .py(48.0f)
                              .child(ui_label(
                                  "Loading sources...",
                                  13.5f,
                                  to_bamboo_color(palette.text_3),
                                  FontWeight::Regular)));
        } else {
            const std::string project_id = view_snapshot.project_id;
            Element empty_card = div()
                                     .flex_col()
                                     .items_center()
                                     .justify_center()
                                     .full_width()
                                     .p(28.0f)
                                     .gap(10.0f)
                                     .rounded(metrics::kRadiusCard)
                                     .border(1.0f, to_bamboo_color(palette.border))
                                     .bg(to_bamboo_color(palette.elevated));
            empty_card.child(svg_icon(icons::kFile, 24.0f, to_bamboo_color(palette.accent)));
            empty_card.child(ui_label(
                "No sources added yet",
                15.0f,
                to_bamboo_color(palette.text),
                FontWeight::SemiBold));
            empty_card.child(
                text("Upload PDF, Word (.docx), LaTeX (.tex), Markdown, or plain text files so "
                     "Chat can cite them and you can inspect every extracted page.")
                    .text_size(13.0f)
                    .leading(1.45f)
                    .text_color(to_bamboo_color(palette.text_2))
                    .text_align(TextAlign::Center)
                    .text_wrap(TextWrap::Wrap)
                    .max_w(px(440.0f))
                    .text_selectable(false));

            Element empty_upload_button = build_styled_button(
                view_snapshot.uploading ? "Uploading..." : "Upload source",
                palette,
                kDocumentsLayoutConfig.action_button_height,
                true,
                false,
                false,
                view_snapshot.uploading);
            if (!view_snapshot.uploading) {
                empty_upload_button.on_click([&ui, controller, project_id]() {
                    trigger_file_upload_picker(ui, controller, project_id);
                });
            }
            empty_card.child(div().pt(4.0f).child(empty_upload_button));
            content.child(empty_card);
        }
        viewport.child(content);
        return viewport;
    }

    if (view_snapshot.visible_documents.empty()) {
        Element no_match_row = div()
                                   .flex()
                                   .items_center()
                                   .justify_between()
                                   .gap(12.0f)
                                   .full_width()
                                   .p(14.0f)
                                   .rounded(metrics::kRadiusMd)
                                   .border(1.0f, to_bamboo_color(palette.border_soft))
                                   .bg(to_bamboo_color(palette.elevated));
        no_match_row.child(text("No sources match \"" + view_snapshot.filter_query + "\".")
                               .text_size(13.0f)
                               .text_color(to_bamboo_color(palette.text_3))
                               .text_wrap(TextWrap::Wrap)
                               .grow(1.0f));
        Element clear_filter_button = build_styled_button(
            "Show all",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            false,
            false,
            false);
        clear_filter_button.on_click([&ui, controller]() {
            controller->set_filter_query("");
            ui.request_repaint();
        });
        no_match_row.child(clear_filter_button);
        content.child(no_match_row);
        viewport.child(content);
        return viewport;
    }

    for (const auto& document : view_snapshot.visible_documents) {
        content.child(render_document_card(ui, controller, view_snapshot, document, palette));
    }

    viewport.child(content);
    return viewport;
}

bamboo::Element DocumentsView::render_document_card(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const ProjectDocument& document,
    const Palette& palette) const {
    using namespace bamboo;

    const bool is_selected = view_snapshot.selected_document_id == document.id;
    const bool is_busy = view_snapshot.busy_document_ids.count(document.id) > 0;
    const bool is_indexing = sources::is_indexing(document);
    const std::string heading = sources::document_heading(document);
    const std::string status_label = sources::document_status_label(document);
    const RgbHex status_color = status_accent_color(document, palette);
    const std::string metadata_line = build_document_metadata_line(document, heading);
    const std::string project_id = view_snapshot.project_id;
    const std::int64_t document_id = document.id;
    const bool is_ready = document.index_status == DocumentIndexStatus::Ready;

    Element card = div()
                       .flex_col()
                       .full_width()
                       .p(kDocumentsLayoutConfig.card_padding)
                       .gap(8.0f)
                       .rounded(metrics::kRadiusMd)
                       .border(1.0f, to_bamboo_color(is_selected ? palette.accent : palette.border_soft))
                       .bg(to_bamboo_color(is_selected ? palette.active : palette.elevated));

    // Clicking the summary area selects the document without colliding with action buttons below.
    Element selectable_summary =
        div().flex_col().full_width().gap(5.0f).cursor(Cursor::Hand);
    selectable_summary.on_click([&ui, controller, project_id, document_id, is_ready]() {
        controller->select_document(project_id, document_id);
        if (is_ready) {
            controller->load_document_pages_async(project_id, document_id);
            arm_background_poll(ui, controller);
        }
        ui.request_repaint();
    });

    Element top_row = div().flex().items_start().justify_between().gap(10.0f).full_width();
    top_row.child(text(heading)
                      .text_size(13.5f)
                      .font_weight(FontWeight::SemiBold)
                      .text_color(to_bamboo_color(palette.text))
                      .text_wrap(TextWrap::Wrap)
                      .grow(1.0f)
                      .basis(px(0.0f))
                      .text_selectable(false));
    top_row.child(build_status_pill(status_label, status_color));
    selectable_summary.child(top_row);

    if (!metadata_line.empty()) {
        selectable_summary.child(text(metadata_line)
                                     .text_size(12.0f)
                                     .text_color(to_bamboo_color(palette.text_3))
                                     .text_wrap(TextWrap::Wrap)
                                     .text_selectable(false));
    }

    if (document.index_status == DocumentIndexStatus::Extracting &&
        document.page_count.has_value() && *document.page_count > 0) {
        const float progress_fraction = std::clamp(
            static_cast<float>(std::max<std::int64_t>(0, document.pages_done)) /
                static_cast<float>(*document.page_count),
            0.03f,
            1.0f);
        Element progress_track = div()
                                     .full_width()
                                     .h(px(4.0f))
                                     .rounded_full()
                                     .bg(to_bamboo_color(palette.border_soft));
        progress_track.child(div()
                                 .h(pct(100.0f))
                                 .w(pct(progress_fraction * 100.0f))
                                 .rounded_full()
                                 .bg(to_bamboo_color(palette.status_running)));
        selectable_summary.child(progress_track);
    }

    if (document.index_status == DocumentIndexStatus::Failed &&
        document.index_error.has_value() && !document.index_error->empty()) {
        selectable_summary.child(text(*document.index_error)
                                     .text_size(12.0f)
                                     .text_color(to_bamboo_color(palette.danger))
                                     .text_wrap(TextWrap::Wrap)
                                     .text_selectable(false));
    }

    card.child(selectable_summary);

    Element action_row = div().flex().items_center().justify_between().gap(8.0f).full_width();
    action_row.child(ui_label(
        is_selected ? "Viewing details" : "Click to inspect",
        11.5f,
        to_bamboo_color(is_selected ? palette.accent : palette.text_3),
        FontWeight::Regular));

    Element button_group = div().flex().items_center().gap(6.0f).shrink(0.0f);

    const std::string reindex_label =
        document.index_status == DocumentIndexStatus::Failed ? "Retry" : "Reindex";
    const bool reindex_disabled = is_busy || is_indexing;
    Element reindex_button = build_styled_button(
        reindex_label,
        palette,
        kDocumentsLayoutConfig.compact_button_height,
        false,
        false,
        false,
        reindex_disabled);
    if (!reindex_disabled) {
        reindex_button.on_click([&ui, controller, project_id, document_id]() {
            controller->reindex_document_async(project_id, document_id);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        });
    }
    button_group.child(reindex_button);

    Element delete_button = build_styled_button(
        "Delete",
        palette,
        kDocumentsLayoutConfig.compact_button_height,
        false,
        true,
        false,
        is_busy);
    if (!is_busy) {
        delete_button.on_click([&ui, controller, project_id, document_id]() {
            controller->delete_document_async(project_id, document_id);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        });
    }
    button_group.child(delete_button);

    action_row.child(button_group);
    card.child(action_row);
    return card;
}

bamboo::Element DocumentsView::render_detail_pane(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const ProjectDocument& selected_document,
    const Palette& palette) const {
    using namespace bamboo;

    const std::string active_detail_tab =
        ui.state().get_string(kDocumentsLayoutConfig.detail_tab_state_key, "pages");
    const bool showing_search_tab = (active_detail_tab == "search");
    const std::string heading = sources::document_heading(selected_document);
    const std::string metadata_line = build_document_metadata_line(selected_document, heading);
    const std::string project_id = view_snapshot.project_id;

    Element pane = div()
                       .flex_col()
                       .size_full()
                       .min_h(px(0.0f))
                       .bg(to_bamboo_color(palette.elevated));

    Element pane_header = div()
                              .flex_col()
                              .full_width()
                              .p(kDocumentsLayoutConfig.pane_padding)
                              .gap(10.0f)
                              .shrink(0.0f);

    Element title_row = div().flex().items_start().justify_between().gap(10.0f).full_width();
    Element title_column = div().flex_col().gap(4.0f).grow(1.0f).basis(px(0.0f));
    title_column.child(text(heading)
                           .text_size(15.0f)
                           .font_weight(FontWeight::SemiBold)
                           .text_color(to_bamboo_color(palette.text))
                           .text_wrap(TextWrap::Wrap));
    if (!metadata_line.empty()) {
        title_column.child(text(metadata_line)
                               .text_size(12.0f)
                               .text_color(to_bamboo_color(palette.text_3))
                               .text_wrap(TextWrap::Wrap)
                               .text_selectable(false));
    }
    title_row.child(title_column);

    Element close_button = build_styled_button(
        "Close",
        palette,
        kDocumentsLayoutConfig.compact_button_height,
        false,
        false,
        false,
        false);
    close_button.on_click([&ui, controller, project_id]() {
        controller->select_document(project_id, std::nullopt);
        ui.request_repaint();
    });
    title_row.child(close_button);
    pane_header.child(title_row);

    Element tab_and_status_row =
        div().flex().items_center().justify_between().wrap().gap(8.0f).full_width();

    Element tab_buttons = div().flex().items_center().gap(6.0f);
    Element pages_tab_button = build_styled_button(
        "Pages",
        palette,
        kDocumentsLayoutConfig.compact_button_height,
        false,
        false,
        !showing_search_tab,
        false);
    pages_tab_button.on_click([&ui]() {
        ui.state().set_string(kDocumentsLayoutConfig.detail_tab_state_key, "pages");
        ui.request_repaint();
    });

    Element search_tab_button = build_styled_button(
        "Search",
        palette,
        kDocumentsLayoutConfig.compact_button_height,
        false,
        false,
        showing_search_tab,
        false);
    search_tab_button.on_click([&ui]() {
        ui.state().set_string(kDocumentsLayoutConfig.detail_tab_state_key, "search");
        ui.request_repaint();
    });

    tab_buttons.child(pages_tab_button);
    tab_buttons.child(search_tab_button);
    tab_and_status_row.child(tab_buttons);
    tab_and_status_row.child(build_status_pill(
        sources::document_status_label(selected_document),
        status_accent_color(selected_document, palette)));
    pane_header.child(tab_and_status_row);

    pane.child(pane_header);
    pane.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    if (showing_search_tab) {
        pane.child(render_search_tab(ui, controller, view_snapshot, selected_document, palette));
    } else {
        pane.child(render_pages_tab(ui, controller, view_snapshot, selected_document, palette));
    }

    return pane;
}

bamboo::Element DocumentsView::render_pages_tab(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const ProjectDocument& selected_document,
    const Palette& palette) const {
    using namespace bamboo;

    ScrollOptions pages_scroll_options;
    pages_scroll_options.enabled = true;
    pages_scroll_options.axis = ScrollAxis::Vertical;
    pages_scroll_options.mode = ScrollbarMode::Auto;

    Element viewport = div()
                           .flex_col()
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .full_width()
                           .min_h(px(0.0f))
                           .scroll_enabled(true)
                           .scroll_options(pages_scroll_options)
                           .scroll_key("cowriter_documents_pages_scroll");

    Element content = div()
                          .flex_col()
                          .full_width()
                          .p(kDocumentsLayoutConfig.pane_padding)
                          .gap(12.0f);

    if (selected_document.index_status != DocumentIndexStatus::Ready) {
        const std::string status_detail =
            selected_document.index_status == DocumentIndexStatus::Failed
                ? selected_document.index_error.value_or(
                      "This document could not be read. Try Reindex to retry extraction.")
                : "Extracted pages will appear here once reading finishes.";
        content.child(div()
                          .flex_col()
                          .full_width()
                          .p(14.0f)
                          .gap(6.0f)
                          .rounded(metrics::kRadiusMd)
                          .border(1.0f, to_bamboo_color(palette.border_soft))
                          .bg(to_bamboo_color(palette.bg))
                          .child(ui_label(
                              sources::document_status_label(selected_document),
                              13.0f,
                              to_bamboo_color(status_accent_color(selected_document, palette)),
                              FontWeight::SemiBold))
                          .child(text(status_detail)
                                     .text_size(13.0f)
                                     .leading(1.45f)
                                     .text_color(to_bamboo_color(palette.text_2))
                                     .text_wrap(TextWrap::Wrap)));
        viewport.child(content);
        return viewport;
    }

    if (view_snapshot.loading_pages) {
        content.child(ui_label(
            "Loading extracted pages...",
            13.0f,
            to_bamboo_color(palette.text_3),
            FontWeight::Regular));
        viewport.child(content);
        return viewport;
    }

    if (view_snapshot.pages_error_message.has_value() &&
        !view_snapshot.pages_error_message->empty()) {
        const std::string project_id = view_snapshot.project_id;
        const std::int64_t document_id = selected_document.id;
        Element error_card = div()
                                 .flex_col()
                                 .full_width()
                                 .p(14.0f)
                                 .gap(8.0f)
                                 .rounded(metrics::kRadiusMd)
                                 .border(1.0f, to_bamboo_color(palette.danger_border))
                                 .bg(to_bamboo_color(palette.danger_surface));
        error_card.child(text(*view_snapshot.pages_error_message)
                             .text_size(13.0f)
                             .text_color(to_bamboo_color(palette.danger))
                             .text_wrap(TextWrap::Wrap));
        Element retry_button = build_styled_button(
            "Retry",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            true,
            false,
            false);
        retry_button.on_click([&ui, controller, project_id, document_id]() {
            controller->load_document_pages_async(project_id, document_id);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        });
        error_card.child(retry_button);
        content.child(error_card);
        viewport.child(content);
        return viewport;
    }

    if (view_snapshot.selected_pages.empty()) {
        content.child(ui_label(
            "No extracted pages found for this document.",
            13.0f,
            to_bamboo_color(palette.text_3),
            FontWeight::Regular));
        viewport.child(content);
        return viewport;
    }

    content.child(ui_label(
        std::to_string(view_snapshot.selected_pages.size()) +
            (view_snapshot.selected_pages.size() == 1 ? " extracted page" : " extracted pages"),
        12.0f,
        to_bamboo_color(palette.text_3),
        FontWeight::Medium));

    for (const auto& page : view_snapshot.selected_pages) {
        Element page_card = div()
                                .flex_col()
                                .full_width()
                                .p(12.0f)
                                .gap(8.0f)
                                .rounded(metrics::kRadiusMd)
                                .border(1.0f, to_bamboo_color(palette.border_soft))
                                .bg(to_bamboo_color(palette.bg));
        page_card.child(ui_label(
            "PAGE " + std::to_string(page.number),
            11.0f,
            to_bamboo_color(palette.text_3),
            FontWeight::SemiBold));
        if (is_blank_text(page.text)) {
            page_card.child(ui_label(
                "No text on this page.",
                12.5f,
                to_bamboo_color(palette.text_3),
                FontWeight::Regular));
        } else {
            const std::string page_markdown_key =
                "cowriter_document_page_" + std::to_string(selected_document.id) + "_" +
                std::to_string(page.number);
            page_card.child(build_markdown_block(ui, page_markdown_key, page.text, palette, 13.5f));
        }
        content.child(page_card);
    }

    viewport.child(content);
    return viewport;
}

bamboo::Element DocumentsView::render_search_tab(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const ProjectDocument& selected_document,
    const Palette& palette) const {
    using namespace bamboo;

    const bool is_ready = selected_document.index_status == DocumentIndexStatus::Ready;
    const std::string project_id = view_snapshot.project_id;
    const std::string current_query = view_snapshot.document_search_query;
    const bool search_disabled =
        !is_ready || view_snapshot.searching_document || is_blank_text(current_query);

    Element container = div()
                            .flex_col()
                            .grow(1.0f)
                            .basis(px(0.0f))
                            .full_width()
                            .min_h(px(0.0f))
                            .p(kDocumentsLayoutConfig.pane_padding)
                            .gap(12.0f);

    Element search_row = div().flex().items_center().gap(8.0f).full_width().shrink(0.0f);
    Element search_field = build_input_field(
        "cowriter_documents_in_document_search_" + std::to_string(selected_document.id),
        current_query,
        "Search words, numbers, or a quoted phrase...",
        palette,
        !is_ready);
    search_field.on_text_change([&ui, controller](const std::string& next_query) {
        controller->set_document_search_query(next_query);
        ui.request_repaint();
    });
    search_field.on_enter([&ui, controller, project_id]() {
        const auto latest_snapshot = controller->snapshot(project_id);
        if (!is_blank_text(latest_snapshot.document_search_query)) {
            controller->search_selected_document_async(
                project_id, latest_snapshot.document_search_query);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        }
    });
    search_row.child(search_field);

    Element search_button = build_styled_button(
        view_snapshot.searching_document ? "Searching..." : "Search",
        palette,
        kDocumentsLayoutConfig.input_height,
        true,
        false,
        false,
        search_disabled);
    if (!search_disabled) {
        search_button.on_click([&ui, controller, project_id, current_query]() {
            controller->search_selected_document_async(project_id, current_query);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        });
    }
    search_row.child(search_button);
    container.child(search_row);

    if (!is_ready) {
        container.child(ui_label(
            "In-document search becomes available once this source finishes indexing.",
            12.5f,
            to_bamboo_color(palette.text_3),
            FontWeight::Regular));
        return container;
    }

    if (view_snapshot.search_error_message.has_value() &&
        !view_snapshot.search_error_message->empty()) {
        container.child(text(*view_snapshot.search_error_message)
                            .text_size(12.5f)
                            .text_color(to_bamboo_color(palette.danger))
                            .text_wrap(TextWrap::Wrap));
    }

    ScrollOptions hits_scroll_options;
    hits_scroll_options.enabled = true;
    hits_scroll_options.axis = ScrollAxis::Vertical;
    hits_scroll_options.mode = ScrollbarMode::Auto;

    Element hits_viewport = div()
                                .flex_col()
                                .grow(1.0f)
                                .basis(px(0.0f))
                                .full_width()
                                .min_h(px(0.0f))
                                .scroll_enabled(true)
                                .scroll_options(hits_scroll_options)
                                .scroll_key("cowriter_documents_hits_scroll");

    Element hits_column = div().flex_col().full_width().gap(10.0f);

    if (view_snapshot.searching_document) {
        hits_column.child(ui_label(
            "Searching source...",
            13.0f,
            to_bamboo_color(palette.text_3),
            FontWeight::Regular));
    } else if (view_snapshot.last_search_query.has_value() && view_snapshot.search_hits.empty()) {
        hits_column.child(text("No passages match \"" + *view_snapshot.last_search_query + "\".")
                              .text_size(13.0f)
                              .text_color(to_bamboo_color(palette.text_3))
                              .text_wrap(TextWrap::Wrap));
    } else if (!view_snapshot.search_hits.empty()) {
        hits_column.child(ui_label(
            std::to_string(view_snapshot.search_hits.size()) +
                (view_snapshot.search_hits.size() == 1 ? " matching passage"
                                                       : " matching passages"),
            12.0f,
            to_bamboo_color(palette.text_3),
            FontWeight::Medium));

        for (std::size_t hit_index = 0; hit_index < view_snapshot.search_hits.size(); ++hit_index) {
            const auto& search_hit = view_snapshot.search_hits[hit_index];
            Element hit_card = div()
                                   .flex_col()
                                   .full_width()
                                   .p(12.0f)
                                   .gap(6.0f)
                                   .rounded(metrics::kRadiusMd)
                                   .border(1.0f, to_bamboo_color(palette.border_soft))
                                   .bg(to_bamboo_color(palette.bg));

            Element hit_header = div().flex().items_center().justify_between().gap(8.0f).full_width();
            const std::string page_label =
                !search_hit.pages.empty()
                    ? ("Pages " + search_hit.pages)
                    : ("Page " + std::to_string(search_hit.first_page));
            hit_header.child(
                ui_label(page_label, 12.0f, to_bamboo_color(palette.accent), FontWeight::SemiBold));
            if (!search_hit.kind.empty()) {
                hit_header.child(ui_label(
                    search_hit.kind, 11.5f, to_bamboo_color(palette.text_3), FontWeight::Medium));
            }
            hit_card.child(hit_header);

            const std::string hit_markdown_key =
                "cowriter_document_hit_" + std::to_string(selected_document.id) + "_" +
                std::to_string(hit_index);
            hit_card.child(build_markdown_block(ui, hit_markdown_key, search_hit.text, palette, 13.0f));
            hits_column.child(hit_card);
        }
    } else {
        hits_column.child(ui_label(
            "Enter keywords or a phrase to search passages inside this document.",
            12.5f,
            to_bamboo_color(palette.text_3),
            FontWeight::Regular));
    }

    hits_viewport.child(hits_column);
    container.child(hits_viewport);
    return container;
}

}  // namespace cowriter::ui
