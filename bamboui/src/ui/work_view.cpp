#include "ui/work_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>
#include <bamboo/components/resize/ResizeApi.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/providers.hpp"
#include "ui/latex_view.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct WorkLayoutConfig {
    float default_window_width = 1280.0f;
    float default_window_height = 800.0f;
    float side_by_side_min_width = 820.0f;
    float toolbar_min_height = 50.0f;
    float toolbar_padding_x = 18.0f;
    float toolbar_padding_y = 8.0f;
    float pane_padding = 16.0f;
    float feedback_stacked_min_height = 220.0f;
    float feedback_card_accent_width = 3.0f;
    float poll_interval_seconds = 0.05f;
    std::size_t max_quote_preview_chars = 160;
    std::size_t max_passage_preview_chars = 260;
};

struct WorkSplitConfig {
    const char* split_key = "cowriter_work_editor_feedback_split";
    float default_editor_ratio = 0.65f;
    float min_editor_width = 360.0f;
    float min_feedback_width = 280.0f;
    float handle_thickness = 6.0f;
    float line_thickness = 1.0f;
};

struct WorkEditorConfig {
    float font_size = 14.5f;
    float padding_x = 14.0f;
    float min_width = 220.0f;
    float min_height_wide = 260.0f;
    float min_height_stacked = 220.0f;
    float chrome_vertical_overhead = 170.0f;
    float stacked_editor_height_ratio = 0.52f;
};

inline constexpr WorkLayoutConfig kWorkLayoutConfig{};
inline constexpr WorkSplitConfig kWorkSplitConfig{};
inline constexpr WorkEditorConfig kWorkEditorConfig{};

constexpr std::array<IssueType, 5> kAllIssueTypes = {
    IssueType::Spelling,
    IssueType::Grammar,
    IssueType::Claim,
    IssueType::Style,
    IssueType::Source,
};

struct SelectedModelTarget {
    std::int64_t connection_id = 0;
    std::string provider_id;
    std::string model_id;
    std::string display_label;
};

struct IssueCategoryMeta {
    const char* label = "";
    const char* badge_mark = "";
    const char* legend_description = "";
};

std::string format_hex_color(RgbHex color_value) {
    char hex_buffer[16];
    std::snprintf(hex_buffer, sizeof(hex_buffer), "#%06x", color_value.rgb & 0xFFFFFFu);
    return std::string(hex_buffer);
}

IssueCategoryMeta issue_category_meta(IssueType issue_type) {
    switch (issue_type) {
        case IssueType::Spelling:
            return IssueCategoryMeta{"Spelling", "Aa", "Misspelled words"};
        case IssueType::Grammar:
            return IssueCategoryMeta{"Grammar", "G", "Grammatical errors"};
        case IssueType::Claim:
            return IssueCategoryMeta{
                "Claim", "!", "False or unsupported claims, or ones that contradict your essay"};
        case IssueType::Style:
            return IssueCategoryMeta{"Style", "S", "Unclear or off-tone wording"};
        case IssueType::Source:
            return IssueCategoryMeta{"Source", "[]", "Claims backed up by your sources"};
    }
    return IssueCategoryMeta{"Style", "S", "Unclear or off-tone wording"};
}

IssuePalette issue_palette_for(const Palette& palette, IssueType issue_type) {
    switch (issue_type) {
        case IssueType::Spelling: return palette.spelling;
        case IssueType::Grammar: return palette.grammar;
        case IssueType::Claim: return palette.claim;
        case IssueType::Style: return palette.style;
        case IssueType::Source: return palette.source;
    }
    return palette.style;
}

std::string collapse_and_truncate(std::string_view raw_text, std::size_t max_chars) {
    std::string single_line;
    single_line.reserve(raw_text.size());
    bool previous_was_space = true;
    for (unsigned char byte : raw_text) {
        if (std::isspace(byte) != 0) {
            if (!previous_was_space) {
                single_line.push_back(' ');
                previous_was_space = true;
            }
        } else {
            single_line.push_back(static_cast<char>(byte));
            previous_was_space = false;
        }
    }
    if (!single_line.empty() && single_line.back() == ' ') {
        single_line.pop_back();
    }

    // Count UTF-8 codepoints so truncation never splits a multi-byte sequence.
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
        if (codepoint_count == max_chars && byte_index + sequence_length < single_line.size()) {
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

float compute_available_content_width(bamboo::Ui& ui, bool sidebar_collapsed) {
    const float window_width =
        ui.width() > 0.0f ? ui.width() : kWorkLayoutConfig.default_window_width;
    const float frame_chrome_width = kSidebarSplitConfig.content_frame_inset * 2.0f;
    if (sidebar_collapsed) {
        return std::max(0.0f, window_width - frame_chrome_width);
    }

    const auto split_ratios = ui.get_splits();
    const auto split_entry = split_ratios.find(kSidebarSplitConfig.split_key);
    const float sidebar_ratio = (split_entry != split_ratios.end())
                                    ? split_entry->second
                                    : kSidebarSplitConfig.default_ratio;
    const float sidebar_width =
        std::max(kSidebarSplitConfig.min_sidebar_width, window_width * sidebar_ratio);
    return std::max(0.0f, window_width - sidebar_width - frame_chrome_width);
}

std::optional<SelectedModelTarget> resolve_selected_model_locked(const AppState& state) {
    auto find_connection_by_id = [&](std::int64_t connection_id) -> const ProviderConnection* {
        for (const auto& connection : state.connections) {
            if (connection.id == connection_id) {
                return &connection;
            }
        }
        return nullptr;
    };

    auto make_target = [&](const ProviderConnection& connection,
                           const ProviderModel& model) -> SelectedModelTarget {
        const std::string model_label = providers::format_model_label(model);
        return SelectedModelTarget{
            .connection_id = connection.id,
            .provider_id = connection.provider_id,
            .model_id = model.id,
            .display_label = model_label.empty() ? model.id : model_label,
        };
    };

    // 1. Exact selected connection + model match.
    if (state.selected_connection_id.has_value() && state.selected_model_id.has_value()) {
        if (const ProviderConnection* connection =
                find_connection_by_id(*state.selected_connection_id)) {
            const auto models_entry = state.models_by_connection.find(connection->id);
            if (models_entry != state.models_by_connection.end()) {
                for (const auto& model : models_entry->second) {
                    if (model.id == *state.selected_model_id) {
                        return make_target(*connection, model);
                    }
                }
            }
            return SelectedModelTarget{
                .connection_id = connection->id,
                .provider_id = connection->provider_id,
                .model_id = *state.selected_model_id,
                .display_label = *state.selected_model_id,
            };
        }
    }

    // 2. First available model on the selected connection.
    if (state.selected_connection_id.has_value()) {
        if (const ProviderConnection* connection =
                find_connection_by_id(*state.selected_connection_id)) {
            const auto models_entry = state.models_by_connection.find(connection->id);
            if (models_entry != state.models_by_connection.end() &&
                !models_entry->second.empty()) {
                const auto chat_models = providers::filter_chat_models(models_entry->second);
                const ProviderModel& chosen_model =
                    chat_models.empty() ? models_entry->second.front() : chat_models.front();
                return make_target(*connection, chosen_model);
            }
        }
    }

    // 3. First connected provider with a model.
    for (const auto& connection : state.connections) {
        const auto models_entry = state.models_by_connection.find(connection.id);
        if (models_entry == state.models_by_connection.end() || models_entry->second.empty()) {
            continue;
        }
        const auto chat_models = providers::filter_chat_models(models_entry->second);
        const ProviderModel& chosen_model =
            chat_models.empty() ? models_entry->second.front() : chat_models.front();
        return make_target(connection, chosen_model);
    }

    return std::nullopt;
}

void arm_work_poll(bamboo::Ui& ui) {
    constexpr const char* kPollArmedKey = "cowriter.work.poll_armed";
    if (ui.state().get_bool(kPollArmedKey, false)) {
        return;
    }
    ui.state().set_bool(kPollArmedKey, true);
    const std::uint64_t timer_id =
        ui.schedule_after(kWorkLayoutConfig.poll_interval_seconds, [&ui]() {
            ui.state().set_bool("cowriter.work.poll_armed", false);
            ui.request_repaint();
        });
    if (timer_id == 0) {
        ui.state().set_bool(kPollArmedKey, false);
    }
}

bamboo::Element build_toolbar_button(
    const std::string& label,
    const Palette& palette,
    bool primary,
    bool active,
    bool disabled,
    float height = 30.0f) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = 12.5f;
    button_props.weight = primary ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = height;
    button_props.padding_x = 11.0f;
    button_props.radius = metrics::kRadiusControl;
    button_props.border = !primary;
    button_props.border_width = 1.0f;

    if (disabled) {
        button_props.background = format_hex_color(palette.elevated);
        button_props.border_color = format_hex_color(palette.border_soft);
        button_props.text_color = format_hex_color(palette.text_3);
        button_props.hover = false;
    } else if (primary) {
        button_props.background = format_hex_color(palette.accent);
        button_props.text_color = format_hex_color(palette.accent_ink);
        button_props.hover_background = format_hex_color(palette.focus);
    } else if (active) {
        button_props.background = format_hex_color(palette.active);
        button_props.border_color = format_hex_color(palette.accent);
        button_props.text_color = format_hex_color(palette.text);
        button_props.hover_background = format_hex_color(palette.hover);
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

bamboo::Element build_save_status_badge(
    const WorkDraftSnapshot& work_snapshot,
    const Palette& palette) {
    using namespace bamboo;

    std::string badge_label = "Saved";
    RgbHex dot_color = palette.status_completed;
    RgbHex text_color = palette.status_completed;
    RgbHex border_color = with_alpha(palette.status_completed, 45);
    RgbHex background_color = with_alpha(palette.status_completed, palette.dark ? 12 : 10);

    if (work_snapshot.saving) {
        badge_label = "Saving...";
        dot_color = palette.status_running;
        text_color = palette.status_running;
        border_color = with_alpha(palette.status_running, 45);
        background_color = with_alpha(palette.status_running, palette.dark ? 12 : 10);
    } else if (work_snapshot.dirty) {
        badge_label = "Unsaved changes";
        dot_color = palette.status_warning;
        text_color = palette.status_warning;
        border_color = palette.warning_border();
        background_color = palette.warning_surface();
    }

    Element status_badge = div()
                               .flex()
                               .items_center()
                               .gap(6.0f)
                               .h(px(24.0f))
                               .px(9.0f)
                               .rounded_full()
                               .bg(to_bamboo_color(background_color))
                               .border(1.0f, to_bamboo_color(border_color))
                               .shrink(0.0f);
    status_badge.child(
        div().size(px(6.0f), px(6.0f)).rounded_full().bg(to_bamboo_color(dot_color)));
    status_badge.child(
        ui_label(badge_label, 11.5f, to_bamboo_color(text_color), FontWeight::Medium));
    return status_badge;
}

bamboo::Element build_off_topic_banner(
    const ProofreadTopic& topic,
    const Palette& palette) {
    using namespace bamboo;

    const std::string explanation =
        topic.explanation.empty()
            ? "This draft doesn't seem to be about your essay's topic."
            : topic.explanation;

    Element warning_banner = div()
                                 .flex_col()
                                 .gap(4.0f)
                                 .full_width()
                                 .px(12.0f)
                                 .py(10.0f)
                                 .rounded(metrics::kRadiusMd)
                                 .bg(to_bamboo_color(palette.claim.background))
                                 .border(1.0f, to_bamboo_color(palette.claim.ink))
                                 .shrink(0.0f);

    Element heading_row = div().flex().items_center().gap(6.0f);
    heading_row.child(svg_icon(icons::kWarning, 14.0f, to_bamboo_color(palette.claim.ink)));
    heading_row.child(
        ui_label("Off topic", 12.5f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    warning_banner.child(heading_row);

    warning_banner.child(text(explanation)
                             .text_size(12.0f)
                             .leading(1.45f)
                             .text_color(to_bamboo_color(palette.text_2))
                             .text_wrap(TextWrap::Wrap));
    return warning_banner;
}

bamboo::Element build_issue_card(
    bamboo::Ui& ui,
    const std::shared_ptr<WorkController>& work_controller,
    const Project& active_project,
    const ProofreadIssue& issue,
    bool is_selected,
    const Palette& palette) {
    using namespace bamboo;

    const IssueCategoryMeta category_meta = issue_category_meta(issue.kind);
    const IssuePalette category_colors = issue_palette_for(palette, issue.kind);

    Element card = div()
                       .flex()
                       .full_width()
                       .rounded(metrics::kRadiusMd)
                       .bg(to_bamboo_color(is_selected ? palette.hover : palette.elevated))
                       .border(1.0f, to_bamboo_color(is_selected ? palette.border : palette.border_soft))
                       .cursor(Cursor::Hand)
                       .shrink(0.0f);

    Style card_hover_style = card.style();
    card_hover_style.bg = to_bamboo_color(palette.hover);
    card.hover_style(card_hover_style);

    card.on_click([work_controller, project_id = active_project.id, issue_id = issue.id, &ui]() {
        work_controller->select_issue(project_id, issue_id);
        ui.request_repaint();
    });

    // Left color-coded accent bar matching Cowriter's issue palette.
    card.child(div()
                   .w(px(kWorkLayoutConfig.feedback_card_accent_width))
                   .h(pct(100.0f))
                   .bg(to_bamboo_color(category_colors.ink))
                   .rounded_tl(metrics::kRadiusMd)
                   .rounded_bl(metrics::kRadiusMd)
                   .shrink(0.0f));

    Element card_body =
        div().flex_col().grow(1.0f).basis(px(0.0f)).gap(7.0f).px(12.0f).py(10.0f);

    // Category badge row
    Element category_row = div().flex().items_center().gap(6.0f);
    Element mark_badge = div()
                             .min_w(px(19.0f))
                             .h(px(18.0f))
                             .px(4.0f)
                             .flex()
                             .items_center()
                             .justify_center()
                             .rounded(4.0f)
                             .bg(to_bamboo_color(category_colors.background))
                             .shrink(0.0f);
    mark_badge.child(ui_label(
        category_meta.badge_mark, 10.0f, to_bamboo_color(category_colors.ink), FontWeight::Bold));
    category_row.child(mark_badge);
    category_row.child(ui_label(
        category_meta.label, 11.5f, to_bamboo_color(category_colors.ink), FontWeight::SemiBold));
    card_body.child(category_row);

    // Quote preview
    if (!issue.quote.empty()) {
        const std::string truncated_quote =
            collapse_and_truncate(issue.quote, kWorkLayoutConfig.max_quote_preview_chars);
        card_body.child(text("\"" + truncated_quote + "\"")
                            .text_size(12.5f)
                            .leading(1.45f)
                            .font_weight(FontWeight::Medium)
                            .text_color(to_bamboo_color(palette.text))
                            .text_wrap(TextWrap::Wrap));
    }

    // Explanation
    if (!issue.explanation.empty()) {
        card_body.child(text(issue.explanation)
                            .text_size(12.0f)
                            .leading(1.45f)
                            .text_color(to_bamboo_color(palette.text_2))
                            .text_wrap(TextWrap::Wrap));
    }

    // Source details (when corroborated against a project document)
    if (issue.source.has_value()) {
        const IssueSource& source_info = *issue.source;
        const char* verdict_heading =
            (source_info.verdict == Verdict::Supports) ? "SUPPORTED BY" : "CONTRADICTED BY";
        std::string source_heading = source_info.filename;
        if (source_info.page.has_value()) {
            source_heading += ", page " + std::to_string(*source_info.page);
        }

        Element source_box = div()
                                 .flex_col()
                                 .gap(3.0f)
                                 .full_width()
                                 .px(9.0f)
                                 .py(7.0f)
                                 .rounded(metrics::kRadiusSm)
                                 .bg(to_bamboo_color(palette.bg))
                                 .border(1.0f, to_bamboo_color(palette.border_soft));
        source_box.child(ui_label(
            verdict_heading, 10.0f, to_bamboo_color(palette.text_3), FontWeight::SemiBold));
        if (!source_heading.empty()) {
            source_box.child(ui_label(
                source_heading, 12.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
        }
        if (!source_info.passage.empty()) {
            source_box.child(
                text(collapse_and_truncate(
                         source_info.passage, kWorkLayoutConfig.max_passage_preview_chars))
                    .text_size(11.5f)
                    .leading(1.4f)
                    .text_color(to_bamboo_color(palette.text_2))
                    .text_wrap(TextWrap::Wrap));
        }
        card_body.child(source_box);
    }

    // Suggestion preview box
    if (issue.suggestion.has_value()) {
        Element suggestion_box = div()
                                     .flex_col()
                                     .gap(2.0f)
                                     .full_width()
                                     .px(9.0f)
                                     .py(7.0f)
                                     .rounded(metrics::kRadiusSm)
                                     .bg(to_bamboo_color(palette.bg))
                                     .border(1.0f, to_bamboo_color(palette.border_soft));
        suggestion_box.child(ui_label(
            "SUGGESTION", 10.0f, to_bamboo_color(palette.text_3), FontWeight::SemiBold));
        const std::string suggestion_display =
            issue.suggestion->empty() ? "Remove this text" : *issue.suggestion;
        suggestion_box.child(text(suggestion_display)
                                 .text_size(12.0f)
                                 .leading(1.4f)
                                 .text_color(to_bamboo_color(palette.text))
                                 .text_wrap(TextWrap::Wrap));
        card_body.child(suggestion_box);
    }

    // Action buttons: Apply Suggestion + Dismiss
    Element actions_row = div().flex().items_center().justify_end().gap(6.0f).full_width();
    if (issue.suggestion.has_value()) {
        Element apply_button =
            build_toolbar_button("Apply Suggestion", palette, true, false, false, 26.0f);
        apply_button.on_click(
            [work_controller, active_project, issue_id = issue.id, &ui]() {
                if (work_controller->apply_issue_suggestion(active_project, issue_id)) {
                    ui.request_repaint();
                }
            });
        actions_row.child(apply_button);
    }

    Element dismiss_button = build_toolbar_button("Dismiss", palette, false, false, false, 26.0f);
    dismiss_button.on_click(
        [work_controller, project_id = active_project.id, issue_id = issue.id, &ui]() {
            work_controller->dismiss_issue(project_id, issue_id);
            ui.request_repaint();
        });
    actions_row.child(dismiss_button);

    card_body.child(actions_row);
    card.child(card_body);
    return card;
}

bamboo::Element build_category_filter_row(
    bamboo::Ui& ui,
    const std::shared_ptr<WorkController>& work_controller,
    const std::string& project_id,
    const WorkDraftSnapshot& work_snapshot,
    const Palette& palette) {
    using namespace bamboo;

    Element filter_row = div().flex().items_center().wrap().gap(5.0f).full_width().shrink(0.0f);

    auto build_filter_pill = [&](const std::string& pill_label,
                                 bool selected,
                                 std::optional<IssueType> target_filter) {
        Element pill = div()
                           .flex()
                           .items_center()
                           .h(px(22.0f))
                           .px(8.0f)
                           .rounded_full()
                           .bg(to_bamboo_color(selected ? palette.active : palette.bg))
                           .border(
                               1.0f,
                               to_bamboo_color(selected ? palette.accent : palette.border_soft))
                           .cursor(Cursor::Hand)
                           .shrink(0.0f);
        pill.child(ui_label(
            pill_label,
            11.0f,
            to_bamboo_color(selected ? palette.text : palette.text_2),
            selected ? FontWeight::SemiBold : FontWeight::Regular));
        pill.on_click([work_controller, project_id, target_filter, &ui]() {
            work_controller->set_issue_filter(project_id, target_filter);
            ui.request_repaint();
        });
        return pill;
    };

    filter_row.child(build_filter_pill(
        "All (" + std::to_string(work_snapshot.issues.size()) + ")",
        !work_snapshot.issue_filter.has_value(),
        std::nullopt));

    for (IssueType issue_type : kAllIssueTypes) {
        const std::size_t category_count = static_cast<std::size_t>(std::count_if(
            work_snapshot.issues.begin(),
            work_snapshot.issues.end(),
            [issue_type](const ProofreadIssue& issue) { return issue.kind == issue_type; }));
        if (category_count == 0) {
            continue;
        }
        const IssueCategoryMeta meta = issue_category_meta(issue_type);
        const bool is_selected =
            work_snapshot.issue_filter.has_value() && *work_snapshot.issue_filter == issue_type;
        filter_row.child(build_filter_pill(
            std::string(meta.label) + " (" + std::to_string(category_count) + ")",
            is_selected,
            issue_type));
    }

    return filter_row;
}

bamboo::Element build_feedback_pane(
    bamboo::Ui& ui,
    const std::shared_ptr<WorkController>& work_controller,
    const Project& active_project,
    const WorkDraftSnapshot& work_snapshot,
    const Palette& palette,
    bool side_by_side) {
    using namespace bamboo;

    Element pane = div()
                       .flex_col()
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .bg(to_bamboo_color(palette.sidebar));
    if (side_by_side) {
        pane.h(pct(100.0f));
    } else {
        pane.full_width().min_h(px(kWorkLayoutConfig.feedback_stacked_min_height));
    }

    // Feedback header
    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .px(kWorkLayoutConfig.pane_padding)
                         .py(12.0f)
                         .shrink(0.0f);
    header.child(ui_label("Feedback", 13.5f, to_bamboo_color(palette.text), FontWeight::SemiBold));

    if (work_snapshot.has_reviewed || !work_snapshot.issues.empty()) {
        const std::size_t open_count = work_snapshot.issues.size();
        const std::string count_label = std::to_string(open_count) + " open";
        header.child(ui_label(count_label, 11.5f, to_bamboo_color(palette.text_3)));
    }
    pane.child(header);
    pane.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // Scrollable feedback body
    ScrollOptions feedback_scroll;
    feedback_scroll.enabled = true;
    feedback_scroll.axis = ScrollAxis::Vertical;
    feedback_scroll.mode = ScrollbarMode::Auto;

    Element body = div()
                       .flex_col()
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .full_width()
                       .p(12.0f)
                       .gap(10.0f)
                       .scroll_enabled(true)
                       .scroll_options(feedback_scroll)
                       .scroll_key("cowriter_work_feedback_scroll");

    // Off-topic warning banner
    if (work_snapshot.topic.has_value() && !work_snapshot.topic->on_topic) {
        body.child(build_off_topic_banner(*work_snapshot.topic, palette));
    }

    // Essay comparison context line
    if (work_snapshot.essay_file.has_value() && !work_snapshot.essay_file->empty()) {
        std::string comparison_note = "Compared with " + *work_snapshot.essay_file;
        if (work_snapshot.essay_truncated) {
            comparison_note += " (only the first part fit; the rest was not checked)";
        }
        body.child(text(comparison_note)
                       .text_size(11.5f)
                       .leading(1.4f)
                       .text_color(to_bamboo_color(palette.text_3))
                       .text_wrap(TextWrap::Wrap)
                       .shrink(0.0f));
    }

    // Filter pills when issues are present
    if (!work_snapshot.issues.empty()) {
        body.child(build_category_filter_row(
            ui, work_controller, active_project.id, work_snapshot, palette));
    }

    // Reviewing state / issue list / empty states
    if (work_snapshot.reviewing) {
        Element reviewing_card = div()
                                     .flex()
                                     .items_center()
                                     .gap(8.0f)
                                     .full_width()
                                     .p(12.0f)
                                     .rounded(metrics::kRadiusMd)
                                     .bg(to_bamboo_color(palette.elevated))
                                     .border(1.0f, to_bamboo_color(palette.border_soft))
                                     .shrink(0.0f);
        reviewing_card.child(div()
                                 .size(px(8.0f), px(8.0f))
                                 .rounded_full()
                                 .bg(to_bamboo_color(palette.status_running)));
        reviewing_card.child(
            ui_label("Reviewing your draft...", 12.5f, to_bamboo_color(palette.text_2)));
        body.child(reviewing_card);
    } else if (!work_snapshot.has_reviewed && work_snapshot.issues.empty()) {
        Element empty_guide = div()
                                  .flex_col()
                                  .gap(12.0f)
                                  .full_width()
                                  .px(6.0f)
                                  .py(12.0f)
                                  .shrink(0.0f);
        empty_guide.child(
            text("Click Proofread in the toolbar to check spelling, grammar, claims, style, and source alignment.")
                .text_size(12.5f)
                .leading(1.5f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_wrap(TextWrap::Wrap));

        Element legend_list = div().flex_col().gap(8.0f).full_width();
        for (IssueType issue_type : kAllIssueTypes) {
            const IssueCategoryMeta meta = issue_category_meta(issue_type);
            const IssuePalette colors = issue_palette_for(palette, issue_type);
            Element legend_row = div().flex().items_start().gap(8.0f).full_width();
            Element chip = div()
                               .px(6.0f)
                               .py(2.0f)
                               .rounded(4.0f)
                               .bg(to_bamboo_color(colors.background))
                               .border(1.0f, to_bamboo_color(colors.ink))
                               .shrink(0.0f);
            chip.child(ui_label(
                meta.label, 11.0f, to_bamboo_color(colors.ink), FontWeight::SemiBold));
            legend_row.child(chip);
            legend_row.child(text(meta.legend_description)
                                 .text_size(12.0f)
                                 .leading(1.4f)
                                 .text_color(to_bamboo_color(palette.text_3))
                                 .text_wrap(TextWrap::Wrap)
                                 .grow(1.0f)
                                 .basis(px(0.0f)));
            legend_list.child(legend_row);
        }
        empty_guide.child(legend_list);
        body.child(empty_guide);
    } else if (work_snapshot.issues.empty()) {
        body.child(div()
                       .full_width()
                       .py(24.0f)
                       .px(8.0f)
                       .child(text("No open issues. Edit and proofread again any time.")
                                  .text_size(12.5f)
                                  .leading(1.45f)
                                  .text_color(to_bamboo_color(palette.text_3))
                                  .text_align(TextAlign::Center)
                                  .text_wrap(TextWrap::Wrap)));
    } else {
        std::size_t rendered_count = 0;
        for (const auto& issue : work_snapshot.issues) {
            if (work_snapshot.issue_filter.has_value() &&
                issue.kind != *work_snapshot.issue_filter) {
                continue;
            }
            const bool is_selected =
                work_snapshot.selected_issue_id.has_value() &&
                *work_snapshot.selected_issue_id == issue.id;
            body.child(build_issue_card(
                ui, work_controller, active_project, issue, is_selected, palette));
            ++rendered_count;
        }
        if (rendered_count == 0) {
            body.child(div()
                           .full_width()
                           .py(20.0f)
                           .px(8.0f)
                           .child(text("No issues of this type.")
                                      .text_size(12.5f)
                                      .text_color(to_bamboo_color(palette.text_3))
                                      .text_align(TextAlign::Center)));
        }
    }

    pane.child(body);
    return pane;
}

bamboo::Element build_editor_pane(
    bamboo::Ui& ui,
    const std::shared_ptr<WorkController>& work_controller,
    const Project& active_project,
    const WorkDraftSnapshot& work_snapshot,
    const Palette& palette,
    bool side_by_side) {
    using namespace bamboo;

    const float window_height =
        ui.height() > 0.0f ? ui.height() : kWorkLayoutConfig.default_window_height;
    const float computed_editor_height =
        side_by_side
            ? std::max(
                  kWorkEditorConfig.min_height_wide,
                  window_height - kWorkEditorConfig.chrome_vertical_overhead)
            : std::max(
                  kWorkEditorConfig.min_height_stacked,
                  (window_height - kWorkEditorConfig.chrome_vertical_overhead) *
                      kWorkEditorConfig.stacked_editor_height_ratio);

    Element editor_pane = div()
                              .flex_col()
                              .grow(1.0f)
                              .basis(px(0.0f))
                              .p(kWorkLayoutConfig.pane_padding)
                              .gap(10.0f)
                              .bg(to_bamboo_color(palette.bg));
    if (side_by_side) {
        editor_pane.h(pct(100.0f));
    } else {
        editor_pane.full_width();
    }

    multilineinput::MultilineInputProps editor_props;
    editor_props.name = "cowriter_work_draft_" + active_project.id + "_" +
                        std::to_string(work_snapshot.editor_revision);
    editor_props.value = work_snapshot.plain_text;
    editor_props.placeholder =
        "Start writing your draft here... Separate paragraphs with a blank line.";
    editor_props.size = kWorkEditorConfig.font_size;
    editor_props.height = computed_editor_height;
    editor_props.min_width = kWorkEditorConfig.min_width;
    editor_props.min_height =
        side_by_side ? kWorkEditorConfig.min_height_wide : kWorkEditorConfig.min_height_stacked;
    editor_props.padding_x = kWorkEditorConfig.padding_x;
    editor_props.radius = metrics::kRadiusMd;
    editor_props.border_width = 1.0f;
    editor_props.border_color = format_hex_color(palette.border_soft);
    editor_props.background = format_hex_color(palette.field_bg);
    editor_props.text_color = format_hex_color(palette.text);
    editor_props.placeholder_color = format_hex_color(palette.text_3);
    editor_props.disabled = work_snapshot.reviewing;

    Element editor_field = multilineinput::build(editor_props);
    editor_field.full_width().grow(1.0f);
    editor_field.on_text_change(
        [work_controller, active_project, &ui](const std::string& updated_text) {
            work_controller->set_draft_text(active_project, updated_text);
            ui.request_repaint();
        });
    editor_pane.child(editor_field);

    return editor_pane;
}

}  // namespace

WorkView::WorkView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element WorkView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    bool sidebar_collapsed = false;
    std::optional<Project> active_project;
    std::optional<SelectedModelTarget> selected_model;
    std::shared_ptr<WorkController> work_controller;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        sidebar_collapsed = app_state_.sidebar_collapsed;
        work_controller = app_state_.work_controller;
        if (const Project* project_pointer = app_state_.selected_project_locked()) {
            active_project = *project_pointer;
        }
        selected_model = resolve_selected_model_locked(app_state_);
    }

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.bg));

    constexpr const char* kWorkEditorModeKey = "cowriter.work.editor_mode";
    const std::string active_mode = ui.state().get_string(kWorkEditorModeKey, "draft");
    const bool latex_mode_active = (active_mode == "latex");

    // Compact Draft / LaTeX mode switcher inside the Work tab.
    Element mode_bar = div()
                           .flex()
                           .items_center()
                           .gap(8.0f)
                           .full_width()
                           .px(kWorkLayoutConfig.toolbar_padding_x)
                           .py(6.0f)
                           .shrink(0.0f)
                           .bg(to_bamboo_color(palette.sidebar));
    Element draft_mode_button =
        build_toolbar_button("Draft", palette, false, !latex_mode_active, false, 26.0f);
    draft_mode_button.on_click([&ui]() {
        ui.state().set_string("cowriter.work.editor_mode", "draft");
        ui.request_repaint();
    });
    Element latex_mode_button =
        build_toolbar_button("LaTeX", palette, false, latex_mode_active, false, 26.0f);
    latex_mode_button.on_click([&ui]() {
        ui.state().set_string("cowriter.work.editor_mode", "latex");
        ui.request_repaint();
    });
    mode_bar.child(draft_mode_button);
    mode_bar.child(latex_mode_button);
    root.child(mode_bar);
    root.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    if (latex_mode_active) {
        LatexView latex_view(app_state_);
        root.child(latex_view.render(ui));
        return root;
    }

    if (!active_project.has_value() || !work_controller) {
        Element empty_state = div()
                                  .flex_col()
                                  .items_center()
                                  .justify_center()
                                  .size_full()
                                  .p_8()
                                  .gap(10.0f);
        empty_state.child(
            ui_label("No project selected", 18.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
        empty_state.child(
            text("Choose a project from the sidebar or create one to start drafting and proofreading.")
                .text_size(13.5f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_align(TextAlign::Center)
                .text_wrap(TextWrap::Wrap));
        root.child(empty_state);
        return root;
    }

    work_controller->load_project_draft_if_needed(*active_project);
    const WorkDraftSnapshot work_snapshot = work_controller->snapshot(*active_project);

    if (work_snapshot.saving || work_snapshot.reviewing) {
        arm_work_poll(ui);
    }

    // ── Compact Work toolbar ────────────────────────────────────────────────
    Element toolbar = div()
                          .flex()
                          .items_center()
                          .justify_between()
                          .wrap()
                          .full_width()
                          .min_h(px(kWorkLayoutConfig.toolbar_min_height))
                          .px(kWorkLayoutConfig.toolbar_padding_x)
                          .py(kWorkLayoutConfig.toolbar_padding_y)
                          .gap(10.0f)
                          .shrink(0.0f)
                          .bg(to_bamboo_color(palette.elevated));

    // Left cluster: Undo / Redo + word count + Save status badge
    Element left_controls = div().flex().items_center().gap(8.0f).wrap();

    const bool undo_disabled = !work_snapshot.can_undo || work_snapshot.reviewing;
    Element undo_button = build_toolbar_button("Undo", palette, false, false, undo_disabled);
    if (!undo_disabled) {
        undo_button.on_click([work_controller, project_id = active_project->id, &ui]() {
            if (work_controller->undo(project_id)) {
                ui.request_repaint();
            }
        });
    }
    left_controls.child(undo_button);

    const bool redo_disabled = !work_snapshot.can_redo || work_snapshot.reviewing;
    Element redo_button = build_toolbar_button("Redo", palette, false, false, redo_disabled);
    if (!redo_disabled) {
        redo_button.on_click([work_controller, project_id = active_project->id, &ui]() {
            if (work_controller->redo(project_id)) {
                ui.request_repaint();
            }
        });
    }
    left_controls.child(redo_button);

    const std::string word_count_label =
        std::to_string(work_snapshot.word_count) +
        (work_snapshot.word_count == 1 ? " word" : " words");
    left_controls.child(
        ui_label(word_count_label, 12.5f, to_bamboo_color(palette.text_2), FontWeight::Medium));

    left_controls.child(build_save_status_badge(work_snapshot, palette));
    toolbar.child(left_controls);

    // Right cluster: selected model hint + Save Draft + Proofread
    Element right_controls = div().flex().items_center().gap(8.0f).wrap().shrink(0.0f);

    if (selected_model.has_value()) {
        right_controls.child(ui_label(
            selected_model->display_label, 12.0f, to_bamboo_color(palette.text_3)));
    } else {
        Element connect_model_button =
            build_toolbar_button("Connect Model", palette, false, false, false);
        connect_model_button.on_click([&state = app_state_, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.settings_open = true;
            }
            ui.request_repaint();
        });
        right_controls.child(connect_model_button);
    }

    const bool save_disabled = work_snapshot.saving;
    Element save_button = build_toolbar_button(
        work_snapshot.saving ? "Saving..." : "Save Draft",
        palette,
        work_snapshot.dirty,
        false,
        save_disabled);
    if (!save_disabled) {
        save_button.on_click(
            [&state = app_state_, work_controller, project_copy = *active_project, &ui]() {
                arm_work_poll(ui);
                work_controller->save_draft_async(
                    project_copy,
                    [&state, project_id = project_copy.id](
                        bool saved,
                        const nlohmann::json& saved_prosemirror_document,
                        const std::string& updated_at) {
                        if (!saved) {
                            return;
                        }
                        std::lock_guard<std::mutex> lock(state.mu);
                        for (auto& candidate_project : state.projects) {
                            if (candidate_project.id == project_id) {
                                candidate_project.draft.emplace(saved_prosemirror_document);
                                if (!updated_at.empty()) {
                                    candidate_project.updated_at = updated_at;
                                }
                                break;
                            }
                        }
                    });
                ui.request_repaint();
            });
    }
    right_controls.child(save_button);

    const bool can_proofread =
        selected_model.has_value() && !work_snapshot.reviewing && work_snapshot.word_count > 0;
    Element proofread_button = build_toolbar_button(
        work_snapshot.reviewing ? "Reviewing..." : "Proofread",
        palette,
        true,
        false,
        !can_proofread);
    if (can_proofread) {
        proofread_button.on_click([work_controller,
                                   project_copy = *active_project,
                                   model_target = *selected_model,
                                   &ui]() {
            arm_work_poll(ui);
            work_controller->run_proofread_async(
                project_copy,
                model_target.connection_id,
                model_target.provider_id,
                model_target.model_id);
            ui.request_repaint();
        });
    }
    right_controls.child(proofread_button);

    toolbar.child(right_controls);
    root.child(toolbar);
    root.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // ── Error & status banners ──────────────────────────────────────────────
    if (work_snapshot.error_message.has_value() && !work_snapshot.error_message->empty()) {
        Element error_banner = div()
                                   .flex()
                                   .items_center()
                                   .justify_between()
                                   .gap(12.0f)
                                   .full_width()
                                   .px(18.0f)
                                   .py(9.0f)
                                   .shrink(0.0f)
                                   .bg(to_bamboo_color(palette.danger_surface))
                                   .border(1.0f, to_bamboo_color(palette.danger_border));
        error_banner.child(text(*work_snapshot.error_message)
                               .text_size(12.5f)
                               .text_color(to_bamboo_color(palette.danger))
                               .text_wrap(TextWrap::Wrap)
                               .grow(1.0f));
        Element dismiss_error_button =
            build_toolbar_button("Dismiss", palette, false, false, false, 26.0f);
        dismiss_error_button.on_click([work_controller, &ui]() {
            work_controller->clear_messages();
            ui.request_repaint();
        });
        error_banner.child(dismiss_error_button);
        root.child(error_banner);
    } else if (work_snapshot.status_message.has_value() && !work_snapshot.status_message->empty()) {
        Element status_banner = div()
                                    .flex()
                                    .items_center()
                                    .justify_between()
                                    .gap(12.0f)
                                    .full_width()
                                    .px(18.0f)
                                    .py(7.0f)
                                    .shrink(0.0f)
                                    .bg(to_bamboo_color(palette.elevated));
        status_banner.child(text(*work_snapshot.status_message)
                                .text_size(12.0f)
                                .text_color(to_bamboo_color(palette.text_2))
                                .grow(1.0f));
        Element dismiss_status_button =
            build_toolbar_button("Dismiss", palette, false, false, false, 24.0f);
        dismiss_status_button.on_click([work_controller, &ui]() {
            work_controller->clear_messages();
            ui.request_repaint();
        });
        status_banner.child(dismiss_status_button);
        root.child(status_banner);
        root.child(
            div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
    }

    // ── Responsive Editor + Feedback split layout ───────────────────────────
    const float available_width = compute_available_content_width(ui, sidebar_collapsed);
    const bool side_by_side = available_width >= kWorkLayoutConfig.side_by_side_min_width;

    if (side_by_side) {
        Element split_row = div().flex().grow(1.0f).basis(px(0.0f)).full_width();
        split_row.child(build_editor_pane(
            ui, work_controller, *active_project, work_snapshot, palette, true));

        resize::ResizeProps splitter_props;
        splitter_props.axis = resize::ResizeAxis::Horizontal;
        splitter_props.handle = resize::ResizeHandle::Hairline;
        splitter_props.thickness = kWorkSplitConfig.handle_thickness;
        splitter_props.line_thickness = kWorkSplitConfig.line_thickness;
        splitter_props.line_color = "border";
        splitter_props.ratio = kWorkSplitConfig.default_editor_ratio;
        splitter_props.min_a = kWorkSplitConfig.min_editor_width;
        splitter_props.min_b = kWorkSplitConfig.min_feedback_width;
        splitter_props.radius = 0.0f;
        splitter_props.key = kWorkSplitConfig.split_key;
        split_row.child(resize::build(splitter_props, ui));

        split_row.child(build_feedback_pane(
            ui, work_controller, *active_project, work_snapshot, palette, true));
        root.child(split_row);
    } else {
        Element stacked_column = div().flex_col().grow(1.0f).basis(px(0.0f)).full_width();
        stacked_column.child(build_editor_pane(
            ui, work_controller, *active_project, work_snapshot, palette, false));
        stacked_column.child(
            div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
        stacked_column.child(build_feedback_pane(
            ui, work_controller, *active_project, work_snapshot, palette, false));
        root.child(stacked_column);
    }

    return root;
}

}  // namespace cowriter::ui
