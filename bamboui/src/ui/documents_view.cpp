#include "ui/documents_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/markdown/MarkdownApi.hpp>
#include <bamboo/components/resize/ResizeApi.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/sources.hpp"
#include "core/text_utils.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct DocumentsLayoutConfig {
    float split_min_width = 860.0f;
    float default_window_width = 1280.0f;
    float split_default_ratio = 0.52f;
    float split_min_list_width = 280.0f;
    float split_min_preview_width = 340.0f;
    float split_handle_thickness = 10.0f;
    float split_line_thickness = 1.0f;
    float workspace_padding_x = 24.0f;
    float workspace_padding_top = 18.0f;
    float workspace_padding_bottom = 16.0f;
    float workspace_gap = 12.0f;
    float filter_input_width = 240.0f;
    float filter_input_height = 28.0f;
    float action_button_height = 30.0f;
    float compact_button_height = 26.0f;
    float icon_button_size = 28.0f;
    float stacked_list_max_height = 260.0f;
    float background_poll_interval_seconds = 0.05f;
    float indexing_poll_interval_seconds = 2.0f;
    int max_upload_megabytes = 50;
    const char* ocr_model_id = "hf.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF";
    const char* split_key = "cowriter_documents_split";
    const char* detail_tab_state_key = "cowriter.documents.detail_tab";
    const char* status_filter_state_key = "cowriter.documents.status_filter";
    const char* confirm_delete_state_key = "cowriter.documents.confirm_delete_id";
    const char* pending_delete_token_state_key = "cowriter.documents.pending_delete_token";
    const char* sort_menu_open_state_key = "cowriter.documents.sort_menu_open";
    const char* embedding_open_state_key = "cowriter.documents.embedding_open";
    const char* editing_details_doc_state_key = "cowriter.documents.editing_details_doc_id";
    const char* edit_title_state_key = "cowriter.documents.edit_title";
    const char* edit_authors_state_key = "cowriter.documents.edit_authors";
    const char* edit_year_state_key = "cowriter.documents.edit_year";
    const char* edit_language_state_key = "cowriter.documents.edit_language";
    const char* edit_error_state_key = "cowriter.documents.edit_validation_error";
    const char* background_poll_state_key = "cowriter.documents.background_poll_armed";
    const char* indexing_poll_state_key = "cowriter.documents.indexing_poll_armed";
};

constexpr DocumentsLayoutConfig kDocumentsLayoutConfig{};

std::atomic<std::uint64_t> g_last_painted_documents_revision{0};

enum class StatusFilterChoice {
    All,
    Reading,
    Failed,
    Flattened,
};

std::string build_summary_lead(const DocumentStatusCounts& counts) {
    if (counts.total == 0) {
        return "Sources";
    }
    const std::string noun = counts.total == 1 ? "source" : "sources";
    if (counts.ready == counts.total) {
        return std::to_string(counts.total) + " " + noun + ", all ready";
    }
    return std::to_string(counts.ready) + " of " + std::to_string(counts.total) + " " + noun +
           " ready";
}

std::string group_digits_with_commas(std::int64_t raw_value) {
    const std::string digits = std::to_string(raw_value < 0 ? 0 : raw_value);
    std::string grouped;
    grouped.reserve(digits.size() + digits.size() / 3);
    for (std::size_t index = 0; index < digits.size(); ++index) {
        if (index > 0 && (digits.size() - index) % 3 == 0) {
            grouped.push_back(',');
        }
        grouped.push_back(digits[index]);
    }
    return grouped;
}

std::string provider_display_name(const ProviderConnection& connection) {
    if (connection.provider_id == "ollama") {
        return "Ollama";
    }
    if (connection.provider_id == "openai") {
        return "OpenAI";
    }
    if (connection.provider_id == "gemini") {
        return "Google Gemini";
    }
    if (!connection.account_label.empty()) {
        return connection.account_label;
    }
    return connection.provider_id;
}

bool is_local_connection(const ProviderConnection& connection) {
    return connection.provider_id == "ollama" || connection.auth_type == "local";
}

bool model_supports_embedding(const ProviderModel& model) {
    if (model.capabilities.has_value()) {
        for (const auto& capability : *model.capabilities) {
            if (capability == "embedding" || capability == "embeddings") {
                return true;
            }
        }
    }
    return TextUtils::contains_ignore_case_ascii(model.id, "embed");
}

std::string status_filter_label(StatusFilterChoice filter_choice) {
    switch (filter_choice) {
        case StatusFilterChoice::All: return "All statuses";
        case StatusFilterChoice::Reading: return "Being read";
        case StatusFilterChoice::Failed: return "Couldn\xE2\x80\x99t be read";
        case StatusFilterChoice::Flattened: return "Flattened tables";
    }
    return "All statuses";
}

StatusFilterChoice next_available_status_filter(
    StatusFilterChoice current_filter, const DocumentStatusCounts& counts) {
    const std::vector<StatusFilterChoice> options = [&counts]() {
        std::vector<StatusFilterChoice> list{StatusFilterChoice::All};
        if (counts.reading > 0) {
            list.push_back(StatusFilterChoice::Reading);
        }
        if (counts.failed > 0) {
            list.push_back(StatusFilterChoice::Failed);
        }
        if (counts.flattened > 0) {
            list.push_back(StatusFilterChoice::Flattened);
        }
        return list;
    }();
    for (std::size_t index = 0; index < options.size(); ++index) {
        if (options[index] == current_filter) {
            return options[(index + 1) % options.size()];
        }
    }
    return StatusFilterChoice::All;
}

std::string resolve_status_label_with_queue(
    const ProjectDocument& document, const DocumentWorkspaceSnapshot& view_snapshot) {
    if (document.index_status == DocumentIndexStatus::Pending) {
        const auto queue_entry = view_snapshot.queue_positions.find(document.id);
        if (queue_entry != view_snapshot.queue_positions.end()) {
            return DocumentController::format_queue_status_label(queue_entry->second);
        }
    }
    return sources::document_status_label(document);
}

std::optional<std::string> resolve_time_left_label(
    const ProjectDocument& document, const DocumentWorkspaceSnapshot& view_snapshot) {
    if (document.index_status != DocumentIndexStatus::Extracting ||
        !document.page_count.has_value() || *document.page_count <= 0) {
        return std::nullopt;
    }
    const auto rate_entry = view_snapshot.indexing_seconds_per_page.find(document.id);
    if (rate_entry == view_snapshot.indexing_seconds_per_page.end()) {
        return std::nullopt;
    }
    const double pages_remaining = static_cast<double>(*document.page_count - document.pages_done);
    return DocumentController::format_time_left(pages_remaining, rate_entry->second);
}

StatusFilterChoice parse_status_filter(const std::string& raw_value) {
    if (raw_value == "reading") {
        return StatusFilterChoice::Reading;
    }
    if (raw_value == "failed") {
        return StatusFilterChoice::Failed;
    }
    if (raw_value == "flattened") {
        return StatusFilterChoice::Flattened;
    }
    return StatusFilterChoice::All;
}

const char* status_filter_key(StatusFilterChoice filter) {
    switch (filter) {
        case StatusFilterChoice::Reading: return "reading";
        case StatusFilterChoice::Failed: return "failed";
        case StatusFilterChoice::Flattened: return "flattened";
        case StatusFilterChoice::All: return "all";
    }
    return "all";
}

bool document_matches_status_filter(const ProjectDocument& document, StatusFilterChoice filter) {
    switch (filter) {
        case StatusFilterChoice::All: return true;
        case StatusFilterChoice::Reading: return sources::is_indexing(document);
        case StatusFilterChoice::Failed:
            return document.index_status == DocumentIndexStatus::Failed;
        case StatusFilterChoice::Flattened: return sources::is_flattened(document);
    }
    return true;
}

const char* sort_order_label(sources::SortOrder sort_order) {
    switch (sort_order) {
        case sources::SortOrder::NewestFirst: return "Newest first";
        case sources::SortOrder::NameAsc: return "Title";
        case sources::SortOrder::Status: return "Status";
    }
    return "Newest first";
}

std::string format_language_name(std::string_view code) {
    if (code == "en") return "English";
    if (code == "pt") return "Portuguese";
    if (code == "es") return "Spanish";
    return std::string(code);
}

std::optional<std::string> extraction_method_label(const ProjectDocument& document) {
    if (!document.extraction.has_value()) {
        return std::nullopt;
    }
    const std::string& method = *document.extraction;
    if (method == "layout-ocr") {
        return "Text layer, with tables, formulas and scans read by the OCR model";
    }
    if (method == "layout") {
        return "Text layer with page layout; the OCR model wasn\xE2\x80\x99t available";
    }
    if (method == "text-layer") {
        return "The PDF\xE2\x80\x99s text layer only";
    }
    if (method == "pandoc") {
        return "Converted from the document\xE2\x80\x99s own structure";
    }
    if (method == "raw") {
        return "Read as plain text";
    }
    return std::nullopt;
}

std::string format_failure_help(const ProjectDocument& document) {
    const std::string message = document.index_error.value_or("");
    const std::string lowered = TextUtils::to_lower_ascii(message);
    if (lowered.find("password") != std::string::npos) {
        return "The PDF is password-protected. Save a copy without the password and add that "
               "instead.";
    }
    if (lowered.find("no text") != std::string::npos) {
        return "No text was found in it. If it is a scan, install the OCR model (see below) and "
               "read it again.";
    }
    if (lowered.find("could not be read") != std::string::npos ||
        lowered.find("not a valid") != std::string::npos) {
        return "The file looks damaged or isn\xE2\x80\x99t really this type. Try exporting it "
               "again, then add the new copy.";
    }
    if (message.empty()) {
        return "Reading stopped unexpectedly. Try reading it again.";
    }
    return message + " Try reading it again; if it keeps failing, export a fresh copy.";
}

std::pair<std::string, std::optional<std::string>> build_source_heading_parts(
    const ProjectDocument& document) {
    const std::optional<std::string> formatted_authors = sources::authors_short(document.authors);
    const std::optional<std::string> trimmed_title =
        document.title.has_value() && TextUtils::has_non_whitespace(*document.title)
            ? std::optional<std::string>(TextUtils::trim(*document.title))
            : std::nullopt;

    if (formatted_authors.has_value()) {
        std::string lead = *formatted_authors;
        if (document.year.has_value()) {
            lead += " (" + std::to_string(*document.year) + ")";
        }
        return {std::move(lead), trimmed_title};
    }
    if (trimmed_title.has_value()) {
        std::optional<std::string> subtitle;
        if (document.year.has_value()) {
            subtitle = std::to_string(*document.year);
        }
        return {*trimmed_title, subtitle};
    }
    return {document.filename, std::nullopt};
}

std::string build_pages_label(const std::string& pages) {
    const std::size_t dash_position = pages.find('-');
    if (dash_position != std::string::npos) {
        return "pp. " + pages.substr(0, dash_position) + "\xE2\x80\x93" +
               pages.substr(dash_position + 1);
    }
    return "p. " + pages;
}

std::string build_row_metadata_line(const ProjectDocument& document, const std::string& lead) {
    std::string metadata_line;
    auto append_segment = [&metadata_line](const std::string& segment) {
        if (segment.empty()) {
            return;
        }
        if (!metadata_line.empty()) {
            metadata_line += " \xC2\xB7 ";
        }
        metadata_line += segment;
    };

    if (!document.filename.empty() && document.filename != lead) {
        append_segment(document.filename);
    }
    if (document.language.has_value() && TextUtils::has_non_whitespace(*document.language)) {
        append_segment(format_language_name(TextUtils::trim_view(*document.language)));
    }
    if (document.index_status == DocumentIndexStatus::Ready && document.page_count.has_value() &&
        *document.page_count > 0) {
        append_segment(std::to_string(*document.page_count) +
                       (*document.page_count == 1 ? " page" : " pages"));
    }
    return metadata_line;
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

bamboo::Element build_search_input_box(
    const std::string& field_name,
    const std::string& field_value,
    const std::string& placeholder,
    const Palette& palette,
    float height,
    bool disabled,
    bamboo::Element& out_input_element) {
    using namespace bamboo;
    field::InputProps input_props;
    input_props.name = field_name;
    input_props.value = field_value;
    input_props.placeholder = placeholder;
    input_props.size = 12.5f;
    input_props.height = std::max(22.0f, height - 2.0f);
    input_props.padding_x = 0.0f;
    input_props.radius = 0.0f;
    input_props.border_width = 0.0f;
    input_props.background = "transparent";
    input_props.border_color = "transparent";
    input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    input_props.disabled = disabled;

    out_input_element = field::build(input_props);
    out_input_element.grow(1.0f).basis(px(0.0f));

    return div()
        .flex()
        .items_center()
        .gap(7.0f)
        .h(px(height))
        .px(9.0f)
        .rounded(metrics::kRadiusControl)
        .bg(to_bamboo_color(palette.field_bg))
        .border(1.0f, to_bamboo_color(palette.field_border))
        .child(svg_icon(icons::kSearch, 13.5f, to_bamboo_color(palette.text_3)))
        .child(out_input_element);
}

RgbHex status_accent_color(const ProjectDocument& document, const Palette& palette) {
    switch (document.index_status) {
        case DocumentIndexStatus::Pending:
        case DocumentIndexStatus::Extracting:
            return palette.status_running;
        case DocumentIndexStatus::Ready:
            return sources::is_flattened(document) ? palette.status_warning
                                                   : palette.status_completed;
        case DocumentIndexStatus::Failed:
            return palette.status_failed;
    }
    return palette.status_running;
}

bamboo::Element build_status_indicator(
    const ProjectDocument& document,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const Palette& palette) {
    using namespace bamboo;
    const RgbHex tone_color = status_accent_color(document, palette);
    const std::string status_label = resolve_status_label_with_queue(document, view_snapshot);

    Element indicator = div().flex().items_center().gap(5.0f).shrink(0.0f);
    if (document.index_status == DocumentIndexStatus::Failed) {
        indicator.child(svg_icon(icons::kStatusFailed, 13.5f, to_bamboo_color(tone_color)));
    } else if (sources::is_indexing(document)) {
        indicator.child(svg_icon(icons::kStatusRunning, 13.5f, to_bamboo_color(tone_color)));
    } else if (sources::is_flattened(document)) {
        indicator.child(svg_icon(icons::kWarning, 13.5f, to_bamboo_color(tone_color)));
    } else {
        indicator.child(div().size(px(6.5f), px(6.5f)).rounded_full().bg(to_bamboo_color(tone_color)));
    }
    indicator.child(ui_label(status_label, 12.0f, to_bamboo_color(tone_color), FontWeight::Regular));
    return indicator;
}

bamboo::Element build_callout_box(
    const std::string& title,
    const std::string& body,
    RgbHex accent_color,
    const Palette& palette,
    const std::optional<std::string>& command_snippet = std::nullopt) {
    using namespace bamboo;
    Element box = div()
                      .flex()
                      .full_width()
                      .rounded(metrics::kRadiusMd)
                      .bg(to_bamboo_color(with_alpha(accent_color, 8)))
                      .border(1.0f, to_bamboo_color(with_alpha(accent_color, 30)));
    box.child(div()
                  .w(px(3.0f))
                  .bg(to_bamboo_color(accent_color))
                  .rounded_tl(metrics::kRadiusMd)
                  .rounded_bl(metrics::kRadiusMd)
                  .shrink(0.0f));

    Element body_col = div().flex_col().gap(4.0f).grow(1.0f).basis(px(0.0f)).px(12.0f).py(10.0f);
    body_col.child(ui_label(title, 12.5f, to_bamboo_color(accent_color), FontWeight::SemiBold));
    body_col.child(text(body)
                       .text_size(12.5f)
                       .leading(1.48f)
                       .text_color(to_bamboo_color(palette.text_2))
                       .text_wrap(TextWrap::Wrap)
                       .text_selectable(false));

    if (command_snippet.has_value() && !command_snippet->empty()) {
        body_col.child(div().full_width().pt(4.0f).child(
            div()
                .full_width()
                .px(10.0f)
                .py(6.0f)
                .rounded(6.0f)
                .bg(to_bamboo_color(palette.sidebar))
                .child(ui_label(*command_snippet, 11.5f, to_bamboo_color(palette.text))
                           .font_family("monospace"))));
    }

    box.child(body_col);
    return box;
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
    markdown_props.typography.line_height = 1.6f;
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

void trigger_file_upload_picker(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const std::string& project_id) {
    if (!controller || project_id.empty()) {
        return;
    }
    const std::optional<std::string> picked_file_path = ui.pick_file("Source document", "");
    if (!picked_file_path.has_value() || !TextUtils::has_non_whitespace(*picked_file_path)) {
        return;
    }
    controller->upload_document_async(project_id, *picked_file_path);
    arm_background_poll(ui, controller);
    ui.request_repaint();
}

std::string join_authors_for_display(const std::vector<std::string>& authors) {
    std::string joined_authors;
    for (std::size_t author_index = 0; author_index < authors.size(); ++author_index) {
        if (author_index > 0) {
            joined_authors += "; ";
        }
        joined_authors += authors[author_index];
    }
    return joined_authors;
}

std::vector<std::string> parse_authors_input(std::string_view raw_authors) {
    std::vector<std::string> parsed_authors;
    std::size_t segment_start = 0;
    while (segment_start <= raw_authors.size()) {
        const std::size_t separator_pos = raw_authors.find(';', segment_start);
        const std::size_t segment_length =
            separator_pos == std::string_view::npos ? (raw_authors.size() - segment_start)
                                                    : (separator_pos - segment_start);
        const std::string trimmed_author =
            TextUtils::trim(raw_authors.substr(segment_start, segment_length));
        if (!trimmed_author.empty()) {
            parsed_authors.push_back(trimmed_author);
        }
        if (separator_pos == std::string_view::npos) {
            break;
        }
        segment_start = separator_pos + 1;
    }
    return parsed_authors;
}

bool parse_optional_year(
    std::string_view raw_year,
    std::optional<std::int64_t>& parsed_year_out,
    std::string& error_message_out) {
    const std::string trimmed_year = TextUtils::trim(raw_year);
    if (trimmed_year.empty()) {
        parsed_year_out.reset();
        return true;
    }
    char* parse_end = nullptr;
    errno = 0;
    const long long parsed_value = std::strtoll(trimmed_year.c_str(), &parse_end, 10);
    if (errno != 0 || parse_end != trimmed_year.c_str() + trimmed_year.size()) {
        error_message_out = "Year must be a valid whole number (or left blank).";
        return false;
    }
    parsed_year_out = static_cast<std::int64_t>(parsed_value);
    return true;
}

void clear_details_edit_state(bamboo::Ui& ui) {
    ui.state().erase(kDocumentsLayoutConfig.editing_details_doc_state_key);
    ui.state().erase(kDocumentsLayoutConfig.edit_title_state_key);
    ui.state().erase(kDocumentsLayoutConfig.edit_authors_state_key);
    ui.state().erase(kDocumentsLayoutConfig.edit_year_state_key);
    ui.state().erase(kDocumentsLayoutConfig.edit_language_state_key);
    ui.state().erase(kDocumentsLayoutConfig.edit_error_state_key);
}

bamboo::Element build_form_text_input(
    const std::string& field_name,
    const std::string& field_value,
    const std::string& placeholder,
    const Palette& palette,
    bool disabled,
    bamboo::Element& out_input_element) {
    using namespace bamboo;
    field::InputProps input_props;
    input_props.name = field_name;
    input_props.value = field_value;
    input_props.placeholder = placeholder;
    input_props.size = 12.5f;
    input_props.height = kDocumentsLayoutConfig.filter_input_height;
    input_props.padding_x = 9.0f;
    input_props.radius = metrics::kRadiusControl;
    input_props.border_width = 1.0f;
    input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    input_props.border_color = TextUtils::format_hex_rgb(palette.field_border.rgb);
    input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    input_props.disabled = disabled;

    out_input_element = field::build(input_props);
    out_input_element.full_width();
    return out_input_element;
}

void arm_pending_delete_timer(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    std::uint64_t delete_token) {
    if (!controller || delete_token == 0) {
        return;
    }
    const int current_armed_token =
        ui.state().get_int(kDocumentsLayoutConfig.pending_delete_token_state_key, 0);
    const int next_token = static_cast<int>(delete_token & 0x7FFFFFFFu);
    if (current_armed_token == next_token) {
        return;
    }
    ui.state().set_int(kDocumentsLayoutConfig.pending_delete_token_state_key, next_token);
    const float delay_seconds = static_cast<float>(DocumentController::kUndoDeleteDelay.count());
    const std::uint64_t timer_id =
        ui.schedule_after(delay_seconds, [&ui, controller, delete_token]() {
            controller->commit_pending_delete_async(delete_token);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        });
    if (timer_id == 0) {
        ui.state().set_int(kDocumentsLayoutConfig.pending_delete_token_state_key, 0);
    }
}

}  // namespace

DocumentsView::DocumentsView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element DocumentsView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    std::optional<std::string> selected_project_id;
    bool sidebar_collapsed = false;
    std::shared_ptr<DocumentController> controller;
    std::shared_ptr<ProviderController> provider_controller;
    std::vector<ProviderConnection> fallback_connections;
    std::map<std::int64_t, std::vector<ProviderModel>> fallback_models;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        selected_project_id = app_state_.selected_project_id;
        sidebar_collapsed = app_state_.sidebar_collapsed;
        controller = app_state_.document_controller;
        provider_controller = app_state_.provider_controller;
        fallback_connections = app_state_.connections;
        fallback_models = app_state_.models_by_connection;
    }

    std::vector<ProviderConnection> connections = std::move(fallback_connections);
    std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection =
        std::move(fallback_models);
    if (provider_controller) {
        const ProviderSnapshot provider_snapshot = provider_controller->snapshot();
        if (provider_snapshot.has_loaded || !provider_snapshot.connections.empty()) {
            connections = provider_snapshot.connections;
            models_by_connection = provider_snapshot.models_by_connection;
        }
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

    Element root = div()
                       .flex_col()
                       .size_full()
                       .px(kDocumentsLayoutConfig.workspace_padding_x)
                       .pt(kDocumentsLayoutConfig.workspace_padding_top)
                       .pb(kDocumentsLayoutConfig.workspace_padding_bottom)
                       .gap(kDocumentsLayoutConfig.workspace_gap)
                       .bg(to_bamboo_color(palette.bg));

    root.child(render_toolbar(ui, controller, view_snapshot, palette));

    if (!view_snapshot.documents.empty()) {
        root.child(render_embedding_bar(
            ui, controller, view_snapshot, connections, models_by_connection, palette));
    }

    if ((view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) ||
        (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty()) ||
        view_snapshot.pending_delete.has_value()) {
        root.child(render_banners(ui, controller, view_snapshot, palette));
    }

    if (selected_document == nullptr) {
        Element list_container =
            div().flex_col().grow(1.0f).basis(px(0.0f)).full_width().min_h(px(0.0f));
        list_container.child(render_source_list(ui, controller, view_snapshot, palette));
        root.child(list_container);
        return root;
    }

    const float available_width = compute_available_content_width(ui, sidebar_collapsed);
    const bool use_horizontal_split = available_width >= kDocumentsLayoutConfig.split_min_width;

    if (use_horizontal_split) {
        Element split_row =
            div().flex().grow(1.0f).basis(px(0.0f)).full_width().min_h(px(0.0f)).gap(4.0f);

        Element left_pane = div()
                                .flex_col()
                                .grow(1.0f)
                                .basis(px(0.0f))
                                .h(pct(100.0f))
                                .min_w(px(kDocumentsLayoutConfig.split_min_list_width))
                                .min_h(px(0.0f));
        left_pane.child(render_source_list(ui, controller, view_snapshot, palette));
        split_row.child(left_pane);

        resize::ResizeProps splitter_props;
        splitter_props.axis = resize::ResizeAxis::Horizontal;
        splitter_props.handle = resize::ResizeHandle::Hairline;
        splitter_props.thickness = kDocumentsLayoutConfig.split_handle_thickness;
        splitter_props.line_thickness = kDocumentsLayoutConfig.split_line_thickness;
        splitter_props.line_color = "transparent";
        splitter_props.ratio = kDocumentsLayoutConfig.split_default_ratio;
        splitter_props.min_a = kDocumentsLayoutConfig.split_min_list_width;
        splitter_props.min_b = kDocumentsLayoutConfig.split_min_preview_width;
        splitter_props.radius = 0.0f;
        splitter_props.key = kDocumentsLayoutConfig.split_key;
        split_row.child(resize::build(splitter_props, ui));

        Element right_pane = div()
                                 .flex_col()
                                 .grow(1.0f)
                                 .basis(px(0.0f))
                                 .h(pct(100.0f))
                                 .min_w(px(kDocumentsLayoutConfig.split_min_preview_width))
                                 .min_h(px(0.0f));
        right_pane.child(
            render_preview_pane(ui, controller, view_snapshot, *selected_document, palette));
        split_row.child(right_pane);

        root.child(split_row);
    } else {
        Element stacked_body = div()
                                   .flex_col()
                                   .grow(1.0f)
                                   .basis(px(0.0f))
                                   .full_width()
                                   .min_h(px(0.0f))
                                   .gap(12.0f);

        Element top_list_pane = div()
                                    .flex_col()
                                    .full_width()
                                    .h(px(kDocumentsLayoutConfig.stacked_list_max_height))
                                    .shrink(0.0f);
        top_list_pane.child(render_source_list(ui, controller, view_snapshot, palette));
        stacked_body.child(top_list_pane);

        Element bottom_detail_pane =
            div().flex_col().grow(1.0f).basis(px(0.0f)).full_width().min_h(px(0.0f));
        bottom_detail_pane.child(
            render_preview_pane(ui, controller, view_snapshot, *selected_document, palette));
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
        .child(ui_label("No project selected", 17.0f, to_bamboo_color(palette.text), FontWeight::Medium))
        .child(text("Choose a project from the sidebar to upload, inspect, and search its source documents.")
                   .text_size(13.0f)
                   .leading(1.5f)
                   .text_color(to_bamboo_color(palette.text_3))
                   .text_align(TextAlign::Center)
                   .text_wrap(TextWrap::Wrap)
                   .max_w(px(440.0f))
                   .text_selectable(false));
}

bamboo::Element DocumentsView::render_toolbar(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    const DocumentStatusCounts& counts = view_snapshot.status_counts;
    const std::string active_filter_raw =
        ui.state().get_string(kDocumentsLayoutConfig.status_filter_state_key, "all");
    StatusFilterChoice active_filter = parse_status_filter(active_filter_raw);
    if ((active_filter == StatusFilterChoice::Reading && counts.reading == 0) ||
        (active_filter == StatusFilterChoice::Failed && counts.failed == 0) ||
        (active_filter == StatusFilterChoice::Flattened && counts.flattened == 0)) {
        active_filter = StatusFilterChoice::All;
        ui.state().set_string(kDocumentsLayoutConfig.status_filter_state_key, "all");
    }

    Element toolbar = div()
                          .flex()
                          .wrap()
                          .items_center()
                          .justify_between()
                          .gap(12.0f)
                          .full_width()
                          .shrink(0.0f);

    // Left: summary lead + status filter chips
    Element left_group = div().flex().wrap().items_center().gap(8.0f);
    left_group.child(ui_label(
        build_summary_lead(counts), 16.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));

    auto add_status_chip = [&](StatusFilterChoice filter_choice,
                               const std::string& chip_label,
                               RgbHex chip_color) {
        const bool is_pressed = active_filter == filter_choice;
        const std::string next_key =
            is_pressed ? "all" : std::string(status_filter_key(filter_choice));
        Element chip = div()
                           .flex()
                           .items_center()
                           .h(px(26.0f))
                           .px(10.0f)
                           .rounded_full()
                           .bg(to_bamboo_color(with_alpha(chip_color, is_pressed ? 18 : 6)))
                           .border(1.0f,
                                   to_bamboo_color(is_pressed ? chip_color
                                                              : with_alpha(chip_color, 40)))
                           .cursor(Cursor::Hand)
                           .shrink(0.0f)
                           .child(ui_label(chip_label, 12.0f, to_bamboo_color(chip_color)));
        chip.on_click([&ui, next_key]() {
            ui.state().set_string(kDocumentsLayoutConfig.status_filter_state_key, next_key);
            ui.request_repaint();
        });
        left_group.child(chip);
    };

    if (counts.reading > 0) {
        add_status_chip(
            StatusFilterChoice::Reading,
            std::to_string(counts.reading) + " being read",
            palette.status_running);
    }
    if (counts.failed > 0) {
        add_status_chip(
            StatusFilterChoice::Failed,
            std::to_string(counts.failed) + " couldn\xE2\x80\x99t be read",
            palette.status_failed);
    }
    if (counts.flattened > 0) {
        add_status_chip(
            StatusFilterChoice::Flattened,
            std::to_string(counts.flattened) + " with flattened tables",
            palette.status_warning);
    }
    toolbar.child(left_group);

    // Right: filter box, sort selector, subtle refresh icon button, and primary Add sources button
    Element right_group = div().flex().items_center().wrap().gap(8.0f).shrink(0.0f);
    const std::string project_id = view_snapshot.project_id;

    if (counts.total > 0) {
        Element filter_input;
        Element filter_box = build_search_input_box(
            "cowriter_documents_filter_input",
            view_snapshot.filter_query,
            "Filter by author, title or file",
            palette,
            kDocumentsLayoutConfig.filter_input_height,
            false,
            filter_input);
        filter_box.w(px(kDocumentsLayoutConfig.filter_input_width));
        filter_input.on_text_change([&ui, controller](const std::string& next_query) {
            controller->set_filter_query(next_query);
            ui.request_repaint();
        });
        right_group.child(filter_box);

        if (counts.reading > 0 || counts.failed > 0 || counts.flattened > 0) {
            const StatusFilterChoice next_status_filter =
                next_available_status_filter(active_filter, counts);
            Element status_filter_trigger =
                div()
                    .flex()
                    .items_center()
                    .gap(6.0f)
                    .h(px(kDocumentsLayoutConfig.filter_input_height))
                    .px(10.0f)
                    .rounded(metrics::kRadiusControl)
                    .bg(to_bamboo_color(active_filter != StatusFilterChoice::All
                                            ? palette.active
                                            : palette.elevated))
                    .border(1.0f, to_bamboo_color(palette.border))
                    .cursor(Cursor::Hand)
                    .shrink(0.0f)
                    .child(ui_label(
                        status_filter_label(active_filter),
                        12.0f,
                        to_bamboo_color(active_filter != StatusFilterChoice::All
                                            ? palette.text
                                            : palette.text_2),
                        FontWeight::Medium))
                    .child(svg_icon(
                        icons::kChevronRight, 11.0f, to_bamboo_color(palette.text_3)));
            status_filter_trigger.on_click([&ui, next_status_filter]() {
                ui.state().set_string(
                    kDocumentsLayoutConfig.status_filter_state_key,
                    status_filter_key(next_status_filter));
                ui.request_repaint();
            });
            right_group.child(status_filter_trigger);
        }

        // Sort cycle/dropdown button matching GPUI's calm dropdown_button hierarchy.
        const bool sort_menu_open =
            ui.state().get_bool(kDocumentsLayoutConfig.sort_menu_open_state_key, false);
        Element sort_trigger = div()
                                   .flex()
                                   .items_center()
                                   .gap(6.0f)
                                   .h(px(kDocumentsLayoutConfig.filter_input_height))
                                   .px(10.0f)
                                   .rounded(metrics::kRadiusControl)
                                   .bg(to_bamboo_color(sort_menu_open ? palette.active
                                                                      : palette.elevated))
                                   .border(1.0f, to_bamboo_color(palette.border))
                                   .cursor(Cursor::Hand)
                                   .shrink(0.0f)
                                   .child(ui_label(
                                       sort_order_label(view_snapshot.sort_order),
                                       12.0f,
                                       to_bamboo_color(palette.text_2),
                                       FontWeight::Medium))
                                   .child(svg_icon(
                                       icons::kChevronRight, 11.0f, to_bamboo_color(palette.text_3)));
        sort_trigger.on_click([&ui, controller, current_sort = view_snapshot.sort_order]() {
            sources::SortOrder next_sort = sources::SortOrder::NewestFirst;
            if (current_sort == sources::SortOrder::NewestFirst) {
                next_sort = sources::SortOrder::NameAsc;
            } else if (current_sort == sources::SortOrder::NameAsc) {
                next_sort = sources::SortOrder::Status;
            }
            controller->set_sort_order(next_sort);
            ui.request_repaint();
        });
        right_group.child(sort_trigger);
    }

    // Subtle refresh icon button so manual refresh remains accessible without cluttering chrome.
    Element refresh_button = div()
                                 .flex()
                                 .items_center()
                                 .justify_center()
                                 .size(px(kDocumentsLayoutConfig.icon_button_size),
                                       px(kDocumentsLayoutConfig.icon_button_size))
                                 .rounded(metrics::kRadiusControl)
                                 .bg(to_bamboo_color(palette.elevated))
                                 .border(1.0f, to_bamboo_color(palette.border_soft))
                                 .shrink(0.0f)
                                 .child(svg_icon(
                                     icons::kRefresh,
                                     13.5f,
                                     to_bamboo_color(view_snapshot.loading ? palette.text_3
                                                                           : palette.text_2)));
    if (!view_snapshot.loading) {
        refresh_button.cursor(Cursor::Hand);
        refresh_button.on_click([&ui, controller, project_id]() {
            controller->refresh_documents_async(project_id);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        });
    }
    right_group.child(refresh_button);

    Element add_sources_button = build_styled_button(
        view_snapshot.uploading ? "Uploading\xE2\x80\xA6" : "Add sources",
        palette,
        kDocumentsLayoutConfig.action_button_height,
        true,
        false,
        view_snapshot.uploading);
    if (!view_snapshot.uploading) {
        add_sources_button.on_click([&ui, controller, project_id]() {
            trigger_file_upload_picker(ui, controller, project_id);
        });
    }
    right_group.child(add_sources_button);

    toolbar.child(right_group);
    return toolbar;
}

bamboo::Element DocumentsView::render_embedding_bar(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const std::vector<ProviderConnection>& connections,
    const std::map<std::int64_t, std::vector<ProviderModel>>& models_by_connection,
    const Palette& palette) const {
    using namespace bamboo;

    std::string saved_where;
    if (view_snapshot.has_embedding_status &&
        view_snapshot.embedding_status.connection_id.has_value()) {
        for (const auto& connection : connections) {
            if (connection.id == *view_snapshot.embedding_status.connection_id) {
                saved_where = is_local_connection(connection)
                                  ? "on this computer"
                                  : ("with " + provider_display_name(connection));
                break;
            }
        }
    }

    const bool is_on = view_snapshot.has_embedding_status &&
                       view_snapshot.embedding_status.state != EmbeddingState::Off;
    const std::string where_suffix = saved_where.empty() ? "" : (" " + saved_where);

    std::string summary = connections.empty()
                              ? "Connect Ollama in Settings to turn it on."
                              : "Off. Chat finds passages by their exact words only.";
    RgbHex summary_color = palette.text_3;
    bool is_embedding = false;

    if (view_snapshot.has_embedding_status && !connections.empty()) {
        const auto& status = view_snapshot.embedding_status;
        switch (status.state) {
            case EmbeddingState::Off:
                summary = "Off. Chat finds passages by their exact words only.";
                summary_color = palette.text_3;
                break;
            case EmbeddingState::Embedding:
                is_embedding = true;
                if (status.embedded < status.total && status.total > 0) {
                    summary = "Preparing " + group_digits_with_commas(status.embedded) + " of " +
                              group_digits_with_commas(status.total) + " passages" + where_suffix +
                              "\xE2\x80\xA6";
                } else {
                    summary = "Waiting for sources to be read\xE2\x80\xA6";
                }
                summary_color = palette.text_3;
                break;
            case EmbeddingState::Ready:
                summary = "On" + (saved_where.empty() ? "" : (", " + saved_where)) + ", for " +
                          group_digits_with_commas(status.total) +
                          (status.total == 1 ? " passage." : " passages.");
                summary_color = palette.text_2;
                break;
            case EmbeddingState::Failed:
                summary = status.error.value_or("Preparing the search failed.");
                summary_color = palette.danger;
                break;
        }
    }

    const bool panel_open =
        !connections.empty() &&
        ui.state().get_bool(kDocumentsLayoutConfig.embedding_open_state_key, false);

    Element bar = div()
                      .flex_col()
                      .gap(10.0f)
                      .full_width()
                      .px(14.0f)
                      .py(10.0f)
                      .rounded(metrics::kRadiusCard)
                      .bg(to_bamboo_color(with_alpha(palette.elevated, 60)))
                      .border(1.0f, to_bamboo_color(palette.border_alpha()))
                      .shrink(0.0f);

    Element header_row = div().flex().items_center().wrap().gap(10.0f).full_width();
    header_row.child(ui_label(
        "Search by meaning", 12.5f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    if (is_embedding) {
        header_row.child(
            svg_icon(icons::kStatusRunning, 13.0f, to_bamboo_color(palette.status_running)));
    }
    header_row.child(text(summary)
                         .text_size(12.5f)
                         .text_color(to_bamboo_color(summary_color))
                         .text_wrap(TextWrap::Wrap)
                         .grow(1.0f)
                         .basis(px(0.0f))
                         .text_selectable(false));

    if (view_snapshot.has_embedding_status && view_snapshot.embedding_status.model.has_value() &&
        TextUtils::has_non_whitespace(*view_snapshot.embedding_status.model)) {
        header_row.child(
            div()
                .px(8.0f)
                .py(2.0f)
                .rounded_full()
                .bg(to_bamboo_color(palette.bg))
                .border(1.0f, to_bamboo_color(palette.border_soft))
                .shrink(0.0f)
                .child(ui_label(
                    TextUtils::trim(*view_snapshot.embedding_status.model),
                    11.5f,
                    to_bamboo_color(palette.text_2))
                           .font_family("monospace")));
    }

    if (!connections.empty()) {
        const std::string toggle_label = panel_open ? "Close" : (is_on ? "Change" : "Set up");
        Element toggle_link = div()
                                  .cursor(Cursor::Hand)
                                  .shrink(0.0f)
                                  .child(ui_label(
                                      toggle_label,
                                      12.5f,
                                      to_bamboo_color(palette.accent),
                                      FontWeight::Medium));
        toggle_link.on_click([&ui, panel_open]() {
            ui.state().set_bool(kDocumentsLayoutConfig.embedding_open_state_key, !panel_open);
            ui.request_repaint();
        });
        header_row.child(toggle_link);
    }

    bar.child(header_row);

    if (panel_open) {
        Element details_col = div().flex_col().gap(8.0f).full_width();
        details_col.child(
            text("Finds passages that say the same thing in other words, or in another language, "
                 "such as an English question about a Portuguese paper. Each passage is prepared "
                 "once by an embedding model.")
                .text_size(12.0f)
                .leading(1.45f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_wrap(TextWrap::Wrap)
                .text_selectable(false));

        Element providers_col = div().flex_col().gap(6.0f).full_width();
        for (const auto& connection : connections) {
            const bool is_active_connection =
                view_snapshot.has_embedding_status &&
                view_snapshot.embedding_status.connection_id == connection.id;
            std::vector<std::string> embedding_model_ids;
            if (const auto models_entry = models_by_connection.find(connection.id);
                models_entry != models_by_connection.end()) {
                for (const auto& model : models_entry->second) {
                    if (model_supports_embedding(model)) {
                        embedding_model_ids.push_back(model.id);
                    }
                }
            }

            Element connection_row = div()
                                         .flex()
                                         .items_center()
                                         .wrap()
                                         .gap(8.0f)
                                         .full_width()
                                         .px(10.0f)
                                         .py(6.0f)
                                         .rounded(8.0f)
                                         .bg(to_bamboo_color(
                                             is_active_connection ? palette.active : palette.bg))
                                         .border(1.0f,
                                                 to_bamboo_color(is_active_connection
                                                                     ? palette.border
                                                                     : palette.border_soft));
            const std::string connection_label =
                provider_display_name(connection) +
                (is_local_connection(connection) ? " (on this computer)" : " (online)");
            connection_row.child(ui_label(
                connection_label,
                12.0f,
                to_bamboo_color(is_active_connection ? palette.text : palette.text_2),
                FontWeight::Medium));

            if (!embedding_model_ids.empty()) {
                const std::string project_id = view_snapshot.project_id;
                const std::int64_t connection_id = connection.id;
                const bool selection_disabled = view_snapshot.updating_embedding;
                for (const auto& model_id : embedding_model_ids) {
                    const bool is_active_model =
                        is_active_connection && view_snapshot.embedding_status.model == model_id;
                    Element model_chip =
                        div()
                            .px(8.0f)
                            .py(3.0f)
                            .rounded(5.0f)
                            .bg(to_bamboo_color(is_active_model
                                                    ? with_alpha(palette.accent, 18)
                                                    : palette.elevated))
                            .border(1.0f,
                                    to_bamboo_color(is_active_model ? palette.accent
                                                                    : palette.border_soft))
                            .child(ui_label(
                                model_id,
                                11.0f,
                                to_bamboo_color(is_active_model ? palette.accent
                                                                : palette.text_2))
                                       .font_family("monospace"));
                    if (!selection_disabled) {
                        model_chip.cursor(Cursor::Hand);
                        Style chip_hover = model_chip.style();
                        chip_hover.border_color = to_bamboo_color(palette.accent);
                        model_chip.hover_style(chip_hover);
                        model_chip.on_click(
                            [&ui, controller, project_id, connection_id, model_id]() {
                                controller->set_embedding_model_async(
                                    project_id, connection_id, model_id);
                                arm_background_poll(ui, controller);
                                ui.request_repaint();
                            });
                    } else {
                        model_chip.opacity(0.6f);
                    }
                    connection_row.child(model_chip);
                }
            } else {
                connection_row.child(ui_label(
                    "No embedding models listed", 11.5f, to_bamboo_color(palette.text_3)));
            }
            providers_col.child(connection_row);
        }
        details_col.child(providers_col);

        Element footer_row = div().flex().items_center().justify_between().gap(10.0f).full_width();
        const std::string footer_hint =
            view_snapshot.updating_embedding
                ? "Updating embedding model\xE2\x80\xA6"
                : "Select a model above to enable or switch search by meaning.";
        footer_row.child(text(footer_hint)
                             .text_size(11.5f)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_wrap(TextWrap::Wrap)
                             .grow(1.0f)
                             .basis(px(0.0f))
                             .text_selectable(false));

        Element footer_actions = div().flex().items_center().gap(8.0f).shrink(0.0f);
        if (is_on) {
            const std::string project_id = view_snapshot.project_id;
            Element turn_off_button = build_styled_button(
                "Turn off",
                palette,
                kDocumentsLayoutConfig.compact_button_height,
                false,
                true,
                view_snapshot.updating_embedding);
            if (!view_snapshot.updating_embedding) {
                turn_off_button.on_click([&ui, controller, project_id]() {
                    controller->set_embedding_model_async(
                        project_id, std::nullopt, std::nullopt);
                    arm_background_poll(ui, controller);
                    ui.request_repaint();
                });
            }
            footer_actions.child(turn_off_button);
        }
        Element open_settings_button = build_styled_button(
            "Open Settings",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            false,
            false);
        open_settings_button.on_click([this, &ui]() {
            {
                std::lock_guard<std::mutex> lock(app_state_.mu);
                app_state_.active_tab = WorkspaceTab::Settings;
            }
            ui.request_repaint();
        });
        footer_actions.child(open_settings_button);
        footer_row.child(footer_actions);
        details_col.child(footer_row);

        bar.child(details_col);
    }

    return bar;
}

bamboo::Element DocumentsView::render_banners(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    Element banner_column = div().flex_col().full_width().gap(6.0f).shrink(0.0f);

    if (view_snapshot.pending_delete.has_value()) {
        const std::string removed_name =
            sources::document_heading(view_snapshot.pending_delete->document);
        const std::string display_name =
            removed_name.empty() ? view_snapshot.pending_delete->document.filename : removed_name;
        Element undo_row = div()
                               .flex()
                               .items_center()
                               .justify_between()
                               .gap(10.0f)
                               .full_width()
                               .px(12.0f)
                               .py(8.0f)
                               .rounded(metrics::kRadiusMd)
                               .bg(to_bamboo_color(palette.elevated))
                               .border(1.0f, to_bamboo_color(palette.border));
        undo_row.child(text("Removed \xE2\x80\x9C" + display_name + "\xE2\x80\x9D")
                           .text_size(12.5f)
                           .text_color(to_bamboo_color(palette.text_2))
                           .text_wrap(TextWrap::Wrap)
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .text_selectable(false));

        Element undo_button = build_styled_button(
            "Undo",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            true,
            false,
            false);
        undo_button.on_click([&ui, controller]() {
            controller->cancel_pending_delete();
            ui.state().set_int(kDocumentsLayoutConfig.pending_delete_token_state_key, 0);
            ui.request_repaint();
        });
        undo_row.child(undo_button);
        banner_column.child(undo_row);
    }

    if (view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) {
        Element error_row =
            div().flex().items_center().justify_between().gap(10.0f).full_width();
        error_row.child(text(*view_snapshot.error_message)
                            .text_size(13.0f)
                            .text_color(to_bamboo_color(palette.danger))
                            .text_wrap(TextWrap::Wrap)
                            .grow(1.0f)
                            .basis(px(0.0f)));
        Element dismiss_button = build_styled_button(
            "Dismiss",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            false,
            false);
        dismiss_button.on_click([&ui, controller]() {
            controller->clear_notifications();
            ui.request_repaint();
        });
        error_row.child(dismiss_button);
        banner_column.child(error_row);
    }

    if (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty()) {
        Element status_row = div()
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
        status_row.child(text(*view_snapshot.status_message)
                             .text_size(12.5f)
                             .text_color(to_bamboo_color(palette.text_2))
                             .text_wrap(TextWrap::Wrap)
                             .grow(1.0f)
                             .basis(px(0.0f)));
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
        status_row.child(dismiss_button);
        banner_column.child(status_row);
    }

    return banner_column;
}

bamboo::Element DocumentsView::render_source_list(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    if (view_snapshot.documents.empty()) {
        if (view_snapshot.loading) {
            return div()
                .p(12.0f)
                .text_size(13.0f)
                .child(ui_label("Loading sources\xE2\x80\xA6", 13.0f, to_bamboo_color(palette.text_3)));
        }
        const std::string project_id = view_snapshot.project_id;
        Element dropzone = div()
                               .flex_col()
                               .items_center()
                               .justify_center()
                               .grow(1.0f)
                               .basis(px(0.0f))
                               .full_width()
                               .min_h(px(220.0f))
                               .p(32.0f)
                               .gap(10.0f)
                               .rounded(metrics::kRadiusCard)
                               .border(2.0f, to_bamboo_color(palette.border))
                               .bg(to_bamboo_color(with_alpha(palette.elevated, 35)))
                               .cursor(Cursor::Hand);
        dropzone.child(ui_label(
            "Drop papers here or click to add them",
            15.0f,
            to_bamboo_color(palette.text),
            FontWeight::SemiBold));
        dropzone.child(
            text("Add the papers, notes and sources you are writing from. Chat can search them "
                 "once they are read, and you can check every page it reads.")
                .text_size(13.0f)
                .leading(1.5f)
                .text_color(to_bamboo_color(palette.text_2))
                .text_align(TextAlign::Center)
                .text_wrap(TextWrap::Wrap)
                .max_w(px(460.0f))
                .text_selectable(false));
        dropzone.child(
            text("PDF, Word (.docx), LaTeX (.tex), Markdown and plain text, up to " +
                 std::to_string(kDocumentsLayoutConfig.max_upload_megabytes) +
                 " MB each. Files stay on this computer.")
                .text_size(12.0f)
                .leading(1.45f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_align(TextAlign::Center)
                .text_wrap(TextWrap::Wrap)
                .max_w(px(460.0f))
                .text_selectable(false));
        dropzone.on_click([&ui, controller, project_id]() {
            trigger_file_upload_picker(ui, controller, project_id);
        });
        return dropzone;
    }

    const StatusFilterChoice status_filter = parse_status_filter(
        ui.state().get_string(kDocumentsLayoutConfig.status_filter_state_key, "all"));

    std::vector<const ProjectDocument*> filtered_rows;
    filtered_rows.reserve(view_snapshot.visible_documents.size());
    for (const auto& document : view_snapshot.visible_documents) {
        if (document_matches_status_filter(document, status_filter)) {
            filtered_rows.push_back(&document);
        }
    }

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

    Element list = div().flex_col().full_width().gap(4.0f);

    if (filtered_rows.empty()) {
        const std::string trimmed_query = TextUtils::trim(view_snapshot.filter_query);
        const std::string mismatch_text =
            trimmed_query.empty() ? "No sources match this filter."
                                  : ("No sources match \xE2\x80\x9C" + trimmed_query +
                                     "\xE2\x80\x9D.");
        Element empty_filter_row =
            div().flex().items_center().wrap().gap(6.0f).p(12.0f).full_width();
        empty_filter_row.child(ui_label(mismatch_text, 13.0f, to_bamboo_color(palette.text_3)));
        Element show_all_link =
            div()
                .cursor(Cursor::Hand)
                .child(ui_label("Show all", 13.0f, to_bamboo_color(palette.accent),
                                FontWeight::Medium));
        show_all_link.on_click([&ui, controller]() {
            controller->set_filter_query("");
            ui.state().set_string(kDocumentsLayoutConfig.status_filter_state_key, "all");
            ui.request_repaint();
        });
        empty_filter_row.child(show_all_link);
        list.child(empty_filter_row);
    } else {
        for (const ProjectDocument* document : filtered_rows) {
            list.child(render_source_row(ui, controller, view_snapshot, *document, palette));
        }
    }

    viewport.child(list);
    return viewport;
}

bamboo::Element DocumentsView::render_source_row(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const ProjectDocument& document,
    const Palette& palette) const {
    using namespace bamboo;

    const bool is_selected = view_snapshot.selected_document_id == document.id;
    const auto [lead, subtitle] = build_source_heading_parts(document);
    const std::string metadata_line = build_row_metadata_line(document, lead);
    const std::string project_id = view_snapshot.project_id;
    const std::int64_t document_id = document.id;
    const bool is_ready = document.index_status == DocumentIndexStatus::Ready;

    Element row = div()
                      .flex_col()
                      .full_width()
                      .px(14.0f)
                      .py(10.0f)
                      .gap(3.0f)
                      .rounded(10.0f)
                      .bg(is_selected ? to_bamboo_color(palette.active) : colors::transparent)
                      .border(1.0f,
                              is_selected ? to_bamboo_color(palette.border) : colors::transparent)
                      .cursor(Cursor::Hand);

    Style hover_style = row.style();
    hover_style.bg = to_bamboo_color(palette.hover);
    row.hover_style(hover_style);

    row.on_click([&ui, controller, project_id, document_id, is_selected, is_ready]() {
        ui.state().erase(kDocumentsLayoutConfig.confirm_delete_state_key);
        clear_details_edit_state(ui);
        if (is_selected) {
            controller->select_document(project_id, std::nullopt);
        } else {
            controller->select_document(project_id, document_id);
            ui.state().set_string(
                kDocumentsLayoutConfig.detail_tab_state_key, is_ready ? "pages" : "details");
            if (is_ready) {
                controller->load_document_pages_async(project_id, document_id);
                arm_background_poll(ui, controller);
            }
        }
        ui.request_repaint();
    });

    Element top_row = div().flex().items_start().gap(10.0f).full_width();
    top_row.child(text(lead)
                      .text_size(14.0f)
                      .font_weight(FontWeight::SemiBold)
                      .text_color(to_bamboo_color(palette.text))
                      .text_wrap(TextWrap::Wrap)
                      .grow(1.0f)
                      .basis(px(0.0f))
                      .text_selectable(false));
    top_row.child(build_status_indicator(document, view_snapshot, palette));
    row.child(top_row);

    if (subtitle.has_value() && !subtitle->empty()) {
        row.child(text(*subtitle)
                      .text_size(13.0f)
                      .text_color(to_bamboo_color(palette.text_2))
                      .text_wrap(TextWrap::Wrap)
                      .text_selectable(false));
    }

    if (!metadata_line.empty()) {
        row.child(text(metadata_line)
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
            0.02f,
            1.0f);
        Element progress_track = div()
                                     .full_width()
                                     .h(px(3.0f))
                                     .rounded_full()
                                     .bg(to_bamboo_color(palette.border_soft));
        progress_track.child(div()
                                 .h(pct(100.0f))
                                 .w(pct(progress_fraction * 100.0f))
                                 .rounded_full()
                                 .bg(to_bamboo_color(palette.status_running)));
        row.child(div().full_width().pt(4.0f).child(progress_track));
        if (const std::optional<std::string> time_left =
                resolve_time_left_label(document, view_snapshot);
            time_left.has_value()) {
            row.child(ui_label(*time_left, 12.0f, to_bamboo_color(palette.text_3)));
        }
    }

    if (document.index_status == DocumentIndexStatus::Failed) {
        row.child(text(format_failure_help(document))
                      .text_size(12.0f)
                      .text_color(to_bamboo_color(palette.status_failed))
                      .text_wrap(TextWrap::Wrap)
                      .text_selectable(false));
    }

    return row;
}

bamboo::Element DocumentsView::render_preview_pane(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const ProjectDocument& selected_document,
    const Palette& palette) const {
    using namespace bamboo;

    const bool is_ready = selected_document.index_status == DocumentIndexStatus::Ready;
    const bool is_busy = view_snapshot.busy_document_ids.count(selected_document.id) > 0;
    const bool is_flattened = sources::is_flattened(selected_document);
    const bool can_read_again =
        selected_document.index_status == DocumentIndexStatus::Failed || is_flattened;
    const auto [lead, subtitle] = build_source_heading_parts(selected_document);
    const std::string project_id = view_snapshot.project_id;
    const std::int64_t document_id = selected_document.id;
    const std::string document_id_str = std::to_string(document_id);

    std::string active_tab = ui.state().get_string(
        kDocumentsLayoutConfig.detail_tab_state_key, is_ready ? "pages" : "details");
    if (!is_ready && active_tab != "details") {
        active_tab = "details";
    }

    const bool confirming_delete =
        ui.state().get_string(kDocumentsLayoutConfig.confirm_delete_state_key, "") ==
        document_id_str;

    Element pane = div()
                       .flex_col()
                       .size_full()
                       .min_h(px(0.0f))
                       .p(16.0f)
                       .gap(12.0f)
                       .rounded(metrics::kRadiusCard)
                       .bg(to_bamboo_color(palette.elevated))
                       .border(1.0f, to_bamboo_color(palette.border_alpha()));

    // Header row: lead, subtitle, status, close icon button
    Element header_row = div().flex().items_start().gap(10.0f).full_width().shrink(0.0f);
    Element title_col = div().flex_col().gap(4.0f).grow(1.0f).basis(px(0.0f));
    title_col.child(text(lead)
                        .text_size(16.0f)
                        .font_weight(FontWeight::SemiBold)
                        .text_color(to_bamboo_color(palette.text))
                        .text_wrap(TextWrap::Wrap));
    if (subtitle.has_value() && !subtitle->empty()) {
        title_col.child(text(*subtitle)
                            .text_size(13.0f)
                            .text_color(to_bamboo_color(palette.text_2))
                            .text_wrap(TextWrap::Wrap)
                            .text_selectable(false));
    }
    title_col.child(build_status_indicator(selected_document, view_snapshot, palette));
    header_row.child(title_col);

    Element close_button = div()
                               .flex()
                               .items_center()
                               .justify_center()
                               .size(px(kDocumentsLayoutConfig.icon_button_size),
                                     px(kDocumentsLayoutConfig.icon_button_size))
                               .rounded(8.0f)
                               .cursor(Cursor::Hand)
                               .shrink(0.0f)
                               .child(svg_icon(icons::kClose, 15.0f, to_bamboo_color(palette.text_3)));
    Style close_hover = close_button.style();
    close_hover.bg = to_bamboo_color(palette.hover);
    close_button.hover_style(close_hover);
    close_button.on_click([&ui, controller, project_id]() {
        ui.state().erase(kDocumentsLayoutConfig.confirm_delete_state_key);
        clear_details_edit_state(ui);
        controller->select_document(project_id, std::nullopt);
        ui.request_repaint();
    });
    header_row.child(close_button);
    pane.child(header_row);

    // Actions row: Open (via backend endpoint), Read again (if failed/flattened),
    // Delete with 8s undo window.
    Element actions_row = div().flex().wrap().items_center().gap(8.0f).full_width().shrink(0.0f);
    Element open_button = build_styled_button(
        "Open",
        palette,
        kDocumentsLayoutConfig.compact_button_height,
        false,
        false,
        is_busy);
    if (!is_busy) {
        open_button.on_click([&ui, controller, project_id, document_id]() {
            controller->open_document_async(project_id, document_id);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        });
    }
    actions_row.child(open_button);
    if (can_read_again) {
        Element reread_button = build_styled_button(
            "Read again",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            false,
            is_busy);
        if (!is_busy) {
            reread_button.on_click([&ui, controller, project_id, document_id]() {
                controller->reindex_document_async(project_id, document_id);
                arm_background_poll(ui, controller);
                ui.request_repaint();
            });
        }
        actions_row.child(reread_button);
    }

    (void)confirming_delete;
    Element delete_button = build_styled_button(
        "Delete",
        palette,
        kDocumentsLayoutConfig.compact_button_height,
        false,
        true,
        is_busy);
    if (!is_busy) {
        delete_button.on_click([&ui, controller, project_id, document_id]() {
            ui.state().erase(kDocumentsLayoutConfig.confirm_delete_state_key);
            const std::uint64_t delete_token =
                controller->schedule_delete(project_id, document_id);
            arm_pending_delete_timer(ui, controller, delete_token);
            ui.request_repaint();
        });
    }
    actions_row.child(delete_button);
    pane.child(actions_row);

    // Underline tab bar: Pages | Search | Details
    Element tabs_column = div().flex_col().full_width().shrink(0.0f);
    Element tabs_row = div().flex().items_center().gap(4.0f).full_width();
    auto add_tab = [&](const std::string& tab_key, const std::string& tab_label) {
        const bool disabled = !is_ready && tab_key != "details";
        const bool is_active = active_tab == tab_key;
        Element tab_element = div()
                                  .flex_col()
                                  .items_center()
                                  .shrink(0.0f);
        if (disabled) {
            tab_element.opacity(0.5f);
        } else {
            tab_element.cursor(Cursor::Hand);
            tab_element.on_click([&ui, tab_key]() {
                ui.state().set_string(kDocumentsLayoutConfig.detail_tab_state_key, tab_key);
                ui.request_repaint();
            });
        }
        tab_element.child(div()
                              .px(10.0f)
                              .py(7.0f)
                              .child(ui_label(
                                  tab_label,
                                  13.0f,
                                  to_bamboo_color(is_active ? palette.text : palette.text_3),
                                  is_active ? FontWeight::SemiBold : FontWeight::Regular)));
        tab_element.child(div()
                              .full_width()
                              .h(px(2.0f))
                              .bg(is_active ? to_bamboo_color(palette.text)
                                            : colors::transparent));
        tabs_row.child(tab_element);
    };

    add_tab("pages", "Pages");
    add_tab("search", "Search");
    add_tab("details", "Details");
    tabs_column.child(tabs_row);
    tabs_column.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_alpha())));
    pane.child(tabs_column);

    if (active_tab == "pages" && is_ready) {
        pane.child(render_pages_tab(ui, controller, view_snapshot, selected_document, palette));
    } else if (active_tab == "search" && is_ready) {
        pane.child(render_search_tab(ui, controller, view_snapshot, selected_document, palette));
    } else {
        pane.child(render_details_tab(ui, controller, view_snapshot, selected_document, palette));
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

    if (view_snapshot.loading_pages) {
        return div()
            .flex_col()
            .grow(1.0f)
            .basis(px(0.0f))
            .pt(6.0f)
            .child(ui_label("Loading pages\xE2\x80\xA6", 13.0f, to_bamboo_color(palette.text_3)));
    }

    if (view_snapshot.pages_error_message.has_value() &&
        !view_snapshot.pages_error_message->empty()) {
        const std::string project_id = view_snapshot.project_id;
        const std::int64_t document_id = selected_document.id;
        Element error_col = div().flex_col().gap(8.0f).grow(1.0f).basis(px(0.0f));
        error_col.child(text(*view_snapshot.pages_error_message)
                            .text_size(13.0f)
                            .text_color(to_bamboo_color(palette.danger))
                            .text_wrap(TextWrap::Wrap));
        Element retry_button = build_styled_button(
            "Retry",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            true,
            false);
        retry_button.on_click([&ui, controller, project_id, document_id]() {
            controller->load_document_pages_async(project_id, document_id);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        });
        error_col.child(retry_button);
        return error_col;
    }

    const bool multi_page = view_snapshot.selected_pages.size() > 1;
    Element wrapper =
        div().flex_col().grow(1.0f).basis(px(0.0f)).full_width().min_h(px(0.0f)).gap(8.0f);

    if (multi_page) {
        wrapper.child(ui_label(
            std::to_string(view_snapshot.selected_pages.size()) + " pages",
            12.5f,
            to_bamboo_color(palette.text_3)));
    }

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

    Element content = div().flex_col().full_width().gap(10.0f);

    if (view_snapshot.selected_pages.empty()) {
        content.child(ui_label(
            "No extracted pages found for this document.",
            13.0f,
            to_bamboo_color(palette.text_3)));
    } else {
        for (const auto& page : view_snapshot.selected_pages) {
            Element page_block =
                div().flex_col().full_width().p(10.0f).gap(8.0f).rounded(10.0f);
            if (multi_page) {
                page_block.child(ui_label(
                    "PAGE " + std::to_string(page.number),
                    11.0f,
                    to_bamboo_color(palette.text_3),
                    FontWeight::SemiBold));
            }
            if (!TextUtils::has_non_whitespace(page.text)) {
                page_block.child(ui_label(
                    "No text on this page.", 13.0f, to_bamboo_color(palette.text_3)));
            } else {
                const std::string page_markdown_key =
                    "cowriter_document_page_" + std::to_string(selected_document.id) + "_" +
                    std::to_string(page.number);
                page_block.child(
                    build_markdown_block(ui, page_markdown_key, page.text, palette, 14.0f));
            }
            content.child(page_block);
        }
    }

    viewport.child(content);
    wrapper.child(viewport);
    return wrapper;
}

bamboo::Element DocumentsView::render_search_tab(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const ProjectDocument& selected_document,
    const Palette& palette) const {
    using namespace bamboo;

    const std::string project_id = view_snapshot.project_id;
    const std::string current_query = view_snapshot.document_search_query;
    const bool search_disabled =
        view_snapshot.searching_document || !TextUtils::has_non_whitespace(current_query);

    Element container = div()
                            .flex_col()
                            .grow(1.0f)
                            .basis(px(0.0f))
                            .full_width()
                            .min_h(px(0.0f))
                            .gap(8.0f);

    Element search_row = div().flex().items_center().gap(8.0f).full_width().shrink(0.0f);
    Element search_input;
    Element search_box = build_search_input_box(
        "cowriter_documents_in_document_search_" + std::to_string(selected_document.id),
        current_query,
        "Words, numbers or a \xE2\x80\x9Cquoted phrase\xE2\x80\x9D",
        palette,
        kDocumentsLayoutConfig.filter_input_height,
        false,
        search_input);
    search_box.grow(1.0f).basis(px(0.0f));
    search_input.on_text_change([&ui, controller](const std::string& next_query) {
        controller->set_document_search_query(next_query);
        ui.request_repaint();
    });
    search_input.on_enter([&ui, controller, project_id]() {
        const auto latest_snapshot = controller->snapshot(project_id);
        if (TextUtils::has_non_whitespace(latest_snapshot.document_search_query)) {
            controller->search_selected_document_async(
                project_id, latest_snapshot.document_search_query);
            arm_background_poll(ui, controller);
            ui.request_repaint();
        }
    });
    search_row.child(search_box);

    Element search_button = build_styled_button(
        view_snapshot.searching_document ? "Searching\xE2\x80\xA6" : "Search",
        palette,
        kDocumentsLayoutConfig.filter_input_height,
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

    container.child(ui_label(
        "The same word search chat uses, limited to this source.",
        12.0f,
        to_bamboo_color(palette.text_3)));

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
            "Searching\xE2\x80\xA6", 13.0f, to_bamboo_color(palette.text_3)));
    } else if (view_snapshot.last_search_query.has_value() && view_snapshot.search_hits.empty()) {
        hits_column.child(
            text("Nothing in this source matches \xE2\x80\x9C" + *view_snapshot.last_search_query +
                 "\xE2\x80\x9D. Try other words, a number or a name.")
                .text_size(13.0f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_wrap(TextWrap::Wrap));
    } else {
        for (std::size_t hit_index = 0; hit_index < view_snapshot.search_hits.size(); ++hit_index) {
            const auto& search_hit = view_snapshot.search_hits[hit_index];
            Element hit_card = div()
                                   .flex_col()
                                   .full_width()
                                   .p(10.0f)
                                   .gap(6.0f)
                                   .rounded(8.0f)
                                   .border(1.0f, to_bamboo_color(palette.border_alpha()))
                                   .bg(to_bamboo_color(palette.bg));

            const std::string page_label =
                !search_hit.pages.empty()
                    ? build_pages_label(search_hit.pages)
                    : ("p. " + std::to_string(search_hit.first_page));
            Element page_link =
                div()
                    .cursor(Cursor::Hand)
                    .child(ui_label(
                        page_label, 12.5f, to_bamboo_color(palette.accent), FontWeight::Medium));
            page_link.on_click([&ui]() {
                ui.state().set_string(kDocumentsLayoutConfig.detail_tab_state_key, "pages");
                ui.request_repaint();
            });
            hit_card.child(page_link);

            const std::string hit_markdown_key =
                "cowriter_document_hit_" + std::to_string(selected_document.id) + "_" +
                std::to_string(hit_index);
            hit_card.child(
                build_markdown_block(ui, hit_markdown_key, search_hit.text, palette, 13.5f));
            hits_column.child(hit_card);
        }
    }

    hits_viewport.child(hits_column);
    container.child(hits_viewport);
    return container;
}

bamboo::Element DocumentsView::render_details_tab(
    bamboo::Ui& ui,
    const std::shared_ptr<DocumentController>& controller,
    const DocumentWorkspaceSnapshot& view_snapshot,
    const ProjectDocument& selected_document,
    const Palette& palette) const {
    using namespace bamboo;

    const std::string project_id = view_snapshot.project_id;
    const std::int64_t document_id = selected_document.id;
    const std::string document_id_str = std::to_string(document_id);
    const bool is_busy = view_snapshot.busy_document_ids.count(document_id) > 0;
    const bool is_editing =
        ui.state().get_string(kDocumentsLayoutConfig.editing_details_doc_state_key, "") ==
        document_id_str;

    ScrollOptions details_scroll_options;
    details_scroll_options.enabled = true;
    details_scroll_options.axis = ScrollAxis::Vertical;
    details_scroll_options.mode = ScrollbarMode::Auto;

    Element viewport = div()
                           .flex_col()
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .full_width()
                           .min_h(px(0.0f))
                           .scroll_enabled(true)
                           .scroll_options(details_scroll_options)
                           .scroll_key("cowriter_documents_details_scroll");

    Element content = div().flex_col().full_width().gap(12.0f);

    if (selected_document.index_status == DocumentIndexStatus::Failed) {
        content.child(build_callout_box(
            "Why it couldn\xE2\x80\x99t be read",
            format_failure_help(selected_document),
            palette.status_failed,
            palette));
    }

    if (sources::is_flattened(selected_document)) {
        const std::string command = std::string("ollama pull ") + kDocumentsLayoutConfig.ocr_model_id;
        content.child(build_callout_box(
            "Tables and formulas may be flattened",
            "This PDF was read without the OCR model, so its tables and formulas may have become "
            "plain lines of text. To read them properly, install the model in Ollama, then choose "
            "Read again.",
            palette.status_warning,
            palette,
            command));
    }

    if (sources::is_indexing(selected_document)) {
        std::string indexing_body = "Its pages and search open here once it has been read.";
        if (const std::optional<std::string> time_left =
                resolve_time_left_label(selected_document, view_snapshot);
            time_left.has_value()) {
            indexing_body += " Estimated time remaining: " + *time_left + ".";
        }
        content.child(build_callout_box(
            resolve_status_label_with_queue(selected_document, view_snapshot),
            indexing_body,
            palette.status_running,
            palette));
    }

    if (is_editing) {
        const std::string draft_title =
            ui.state().get_string(kDocumentsLayoutConfig.edit_title_state_key, "");
        const std::string draft_authors =
            ui.state().get_string(kDocumentsLayoutConfig.edit_authors_state_key, "");
        const std::string draft_year =
            ui.state().get_string(kDocumentsLayoutConfig.edit_year_state_key, "");
        const std::string draft_language =
            ui.state().get_string(kDocumentsLayoutConfig.edit_language_state_key, "");
        const std::string validation_error =
            ui.state().get_string(kDocumentsLayoutConfig.edit_error_state_key, "");

        Element form_col = div()
                               .flex_col()
                               .gap(10.0f)
                               .full_width()
                               .p(12.0f)
                               .rounded(metrics::kRadiusMd)
                               .bg(to_bamboo_color(palette.bg))
                               .border(1.0f, to_bamboo_color(palette.border_soft));

        auto add_input_row = [&](const std::string& label,
                                 const std::string& field_name,
                                 const std::string& value,
                                 const std::string& placeholder,
                                 const char* state_key) {
            Element field_group = div().flex_col().gap(4.0f).full_width();
            field_group.child(ui_label(
                label, 12.0f, to_bamboo_color(palette.text_3), FontWeight::Medium));
            Element input_element;
            field_group.child(build_form_text_input(
                field_name, value, placeholder, palette, is_busy, input_element));
            input_element.on_text_change([&ui, state_key](const std::string& next_value) {
                ui.state().set_string(state_key, next_value);
                ui.state().erase(kDocumentsLayoutConfig.edit_error_state_key);
                ui.request_repaint();
            });
            form_col.child(field_group);
        };

        add_input_row(
            "Title",
            "cowriter_doc_edit_title_" + document_id_str,
            draft_title,
            "Document title",
            kDocumentsLayoutConfig.edit_title_state_key);
        add_input_row(
            "Authors (separated by semicolons)",
            "cowriter_doc_edit_authors_" + document_id_str,
            draft_authors,
            "Ada Lovelace; Alan Turing",
            kDocumentsLayoutConfig.edit_authors_state_key);
        add_input_row(
            "Year",
            "cowriter_doc_edit_year_" + document_id_str,
            draft_year,
            "2024",
            kDocumentsLayoutConfig.edit_year_state_key);
        add_input_row(
            "Language",
            "cowriter_doc_edit_language_" + document_id_str,
            draft_language,
            "en, pt, es",
            kDocumentsLayoutConfig.edit_language_state_key);

        if (!validation_error.empty()) {
            form_col.child(text(validation_error)
                               .text_size(12.0f)
                               .text_color(to_bamboo_color(palette.danger))
                               .text_wrap(TextWrap::Wrap));
        }

        Element form_actions = div().flex().items_center().gap(8.0f).full_width();
        Element save_button = build_styled_button(
            "Save",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            true,
            false,
            is_busy);
        if (!is_busy) {
            save_button.on_click([&ui, controller, project_id, document_id]() {
                const std::string raw_title =
                    ui.state().get_string(kDocumentsLayoutConfig.edit_title_state_key, "");
                const std::string raw_authors =
                    ui.state().get_string(kDocumentsLayoutConfig.edit_authors_state_key, "");
                const std::string raw_year =
                    ui.state().get_string(kDocumentsLayoutConfig.edit_year_state_key, "");
                const std::string raw_language =
                    ui.state().get_string(kDocumentsLayoutConfig.edit_language_state_key, "");

                std::optional<std::int64_t> parsed_year;
                std::string year_error;
                if (!parse_optional_year(raw_year, parsed_year, year_error)) {
                    ui.state().set_string(kDocumentsLayoutConfig.edit_error_state_key, year_error);
                    ui.request_repaint();
                    return;
                }

                DocumentDetailsInput details_input;
                details_input.title = TextUtils::trim(raw_title);
                details_input.authors = parse_authors_input(raw_authors);
                details_input.year = parsed_year;
                const std::string trimmed_language = TextUtils::trim(raw_language);
                details_input.language = trimmed_language.empty()
                                             ? std::optional<std::string>(std::nullopt)
                                             : std::optional<std::string>(trimmed_language);

                clear_details_edit_state(ui);
                controller->update_document_details_async(
                    project_id, document_id, std::move(details_input));
                arm_background_poll(ui, controller);
                ui.request_repaint();
            });
        }
        form_actions.child(save_button);

        Element cancel_button = build_styled_button(
            "Cancel",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            false,
            is_busy);
        if (!is_busy) {
            cancel_button.on_click([&ui]() {
                clear_details_edit_state(ui);
                ui.request_repaint();
            });
        }
        form_actions.child(cancel_button);
        form_col.child(form_actions);
        content.child(form_col);
    } else {
        Element details_header_row =
            div().flex().items_center().justify_between().gap(10.0f).full_width();
        if (selected_document.details_source == DetailsSource::File) {
            details_header_row.child(
                text("Read from the file.")
                    .text_size(12.5f)
                    .text_color(to_bamboo_color(palette.text_3))
                    .text_wrap(TextWrap::Wrap)
                    .grow(1.0f)
                    .basis(px(0.0f))
                    .text_selectable(false));
        } else {
            details_header_row.child(div().grow(1.0f).basis(px(0.0f)));
        }
        Element edit_details_button = build_styled_button(
            "Edit details",
            palette,
            kDocumentsLayoutConfig.compact_button_height,
            false,
            false,
            is_busy);
        if (!is_busy) {
            const std::string initial_title = selected_document.title.value_or("");
            const std::string initial_authors = join_authors_for_display(selected_document.authors);
            const std::string initial_year = selected_document.year.has_value()
                                                 ? std::to_string(*selected_document.year)
                                                 : "";
            const std::string initial_language = selected_document.language.value_or("");
            edit_details_button.on_click([&ui,
                                          document_id_str,
                                          initial_title,
                                          initial_authors,
                                          initial_year,
                                          initial_language]() {
                ui.state().set_string(
                    kDocumentsLayoutConfig.editing_details_doc_state_key, document_id_str);
                ui.state().set_string(kDocumentsLayoutConfig.edit_title_state_key, initial_title);
                ui.state().set_string(
                    kDocumentsLayoutConfig.edit_authors_state_key, initial_authors);
                ui.state().set_string(kDocumentsLayoutConfig.edit_year_state_key, initial_year);
                ui.state().set_string(
                    kDocumentsLayoutConfig.edit_language_state_key, initial_language);
                ui.state().erase(kDocumentsLayoutConfig.edit_error_state_key);
                ui.request_repaint();
            });
        }
        details_header_row.child(edit_details_button);
        content.child(details_header_row);
    }

    auto add_fact = [&](const std::string& label, const std::string& value) {
        if (value.empty()) {
            return;
        }
        Element fact_row = div().flex().items_start().gap(12.0f).full_width();
        fact_row.child(div()
                           .w(px(110.0f))
                           .shrink(0.0f)
                           .child(ui_label(label, 12.5f, to_bamboo_color(palette.text_3))));
        fact_row.child(text(value)
                           .text_size(12.5f)
                           .leading(1.45f)
                           .text_color(to_bamboo_color(palette.text_2))
                           .text_wrap(TextWrap::Wrap)
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .text_selectable(true));
        content.child(fact_row);
    };

    if (!is_editing) {
        if (selected_document.title.has_value() &&
            TextUtils::has_non_whitespace(*selected_document.title)) {
            add_fact("Title", TextUtils::trim(*selected_document.title));
        }
        if (!selected_document.authors.empty()) {
            add_fact("Authors", join_authors_for_display(selected_document.authors));
        }
        if (selected_document.year.has_value()) {
            add_fact("Year", std::to_string(*selected_document.year));
        }
        if (selected_document.language.has_value() &&
            TextUtils::has_non_whitespace(*selected_document.language)) {
            add_fact("Language",
                     format_language_name(TextUtils::trim_view(*selected_document.language)));
        }
    }

    std::string size_text = sources::format_file_size(selected_document.size_bytes);
    if (selected_document.page_count.has_value() && *selected_document.page_count > 0) {
        size_text += ", " + std::to_string(*selected_document.page_count) +
                     (*selected_document.page_count == 1 ? " page" : " pages");
    }

    Element divider = div().full_width().pt(2.0f).child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)));
    content.child(divider);

    add_fact("File", selected_document.filename);
    add_fact("Size", size_text);
    if (!selected_document.created_at.empty()) {
        add_fact("Added", format_relative_time(selected_document.created_at));
    }
    if (const auto how = extraction_method_label(selected_document); how.has_value()) {
        add_fact("How it was read", *how);
    }
    if (selected_document.details_source.has_value()) {
        add_fact(
            "Details source",
            *selected_document.details_source == DetailsSource::User ? "Edited by you"
                                                                     : "Read from the file");
    }

    viewport.child(content);
    return viewport;
}

}  // namespace cowriter::ui
