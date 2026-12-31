#include "ui/work_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "core/project_fs.hpp"
#include "core/providers.hpp"
#include "core/text_utils.hpp"
#include "ui/latex_view.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct WorkLayoutConfig {
    float default_window_width = 1280.0f;
    float default_window_height = 800.0f;
    float side_by_side_min_width = 820.0f;
    float toolbar_min_height = 44.0f;
    float toolbar_padding_x = 18.0f;
    float toolbar_padding_y = 8.0f;
    float pane_gap = 8.0f;
    float feedback_header_padding_x = 16.0f;
    float feedback_pane_width = 320.0f;
    float feedback_stacked_min_height = 220.0f;
    float feedback_card_accent_width = 3.0f;
    float poll_interval_seconds = 0.05f;
    std::size_t max_quote_preview_chars = 160;
    std::size_t max_passage_preview_chars = 280;
};

struct WorkEditorConfig {
    float font_size = 14.5f;
    float padding_x = 18.0f;
    float min_width = 220.0f;
    float min_height_wide = 260.0f;
    float min_height_stacked = 220.0f;
    float chrome_vertical_overhead = 156.0f;
    float stacked_editor_height_ratio = 0.54f;
};

inline constexpr WorkLayoutConfig kWorkLayoutConfig{};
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
    const char* singular_label = "";
    const char* lowercase_label = "";
    const char* uppercase_label = "";
    const char* plural_label = "";
    const char* badge_mark = "";
    const char* legend_description = "";
};

IssueCategoryMeta issue_category_meta(IssueType issue_type) {
    switch (issue_type) {
        case IssueType::Spelling:
            return IssueCategoryMeta{
                "Spelling",
                "spelling",
                "SPELLING",
                "Spelling",
                "Aa",
                "Misspelled words",
            };
        case IssueType::Grammar:
            return IssueCategoryMeta{
                "Grammar",
                "grammar",
                "GRAMMAR",
                "Grammar",
                "G",
                "Grammatical errors",
            };
        case IssueType::Claim:
            return IssueCategoryMeta{
                "Claim",
                "claim",
                "CLAIM",
                "Claims",
                "!",
                "False or unsupported claims, or ones that contradict your essay",
            };
        case IssueType::Style:
            return IssueCategoryMeta{
                "Style",
                "style",
                "STYLE",
                "Style",
                "S",
                "Unclear or off-tone wording",
            };
        case IssueType::Source:
            return IssueCategoryMeta{
                "Source",
                "source",
                "SOURCE",
                "Sources",
                "[ ]",
                "Claims your sources back up, ready to cite (Check sources)",
            };
    }
    return IssueCategoryMeta{
        "Style",
        "style",
        "STYLE",
        "Style",
        "S",
        "Unclear or off-tone wording",
    };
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

void arm_autosave_poll(bamboo::Ui& ui, std::int64_t remaining_ms) {
    constexpr const char* kAutosavePollArmedKey = "cowriter.work.autosave_poll_armed";
    if (ui.state().get_bool(kAutosavePollArmedKey, false)) {
        return;
    }
    const float delay_seconds = std::clamp(
        static_cast<float>(remaining_ms) / 1000.0f,
        kWorkLayoutConfig.poll_interval_seconds,
        0.85f);
    ui.state().set_bool(kAutosavePollArmedKey, true);
    const std::uint64_t timer_id = ui.schedule_after(delay_seconds, [&ui]() {
        ui.state().set_bool("cowriter.work.autosave_poll_armed", false);
        ui.request_repaint();
    });
    if (timer_id == 0) {
        ui.state().set_bool(kAutosavePollArmedKey, false);
    }
}

WorkController::SaveDraftCallback make_save_draft_sync_callback(
    AppState& app_state,
    std::string project_id) {
    return [&app_state, project_id = std::move(project_id)](
               bool saved,
               const nlohmann::json& saved_prosemirror_document,
               const std::string& updated_at) {
        if (!saved) {
            return;
        }
        std::lock_guard<std::mutex> lock(app_state.mu);
        for (auto& candidate_project : app_state.projects) {
            if (candidate_project.id == project_id) {
                candidate_project.draft.emplace(saved_prosemirror_document);
                if (!updated_at.empty()) {
                    candidate_project.updated_at = updated_at;
                }
                break;
            }
        }
    };
}

bamboo::Element build_toolbar_button(
    const std::string& label,
    const Palette& palette,
    bool primary,
    bool active,
    bool disabled,
    float height = 28.0f,
    float radius = 6.0f,
    float font_size = 12.0f) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = font_size;
    button_props.weight = primary ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = height;
    button_props.padding_x = 10.0f;
    button_props.radius = radius;
    button_props.border = !primary;
    button_props.border_width = 1.0f;

    if (disabled) {
        button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border_soft.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        button_props.hover = false;
    } else if (primary) {
        button_props.background = TextUtils::format_hex_rgb(palette.accent.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.accent_ink.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.focus.rgb);
    } else if (active) {
        button_props.background = TextUtils::format_hex_rgb(palette.active.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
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

bamboo::Element build_pill_action_button(
    const std::string& label,
    const Palette& palette,
    bool primary,
    bool disabled,
    const char* icon_markup = nullptr) {
    using namespace bamboo;

    Element pill = div()
                       .flex()
                       .items_center()
                       .justify_center()
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .gap(6.0f)
                       .h(px(30.0f))
                       .px(10.0f)
                       .rounded_full();

    if (primary) {
        pill.bg(to_bamboo_color(disabled ? with_alpha(palette.accent, 50) : palette.accent));
        if (!disabled) {
            pill.cursor(Cursor::Hand);
            Style hover_style = pill.style();
            hover_style.bg = to_bamboo_color(palette.focus);
            pill.hover_style(hover_style);
        }
        if (icon_markup != nullptr) {
            pill.child(svg_icon(
                icon_markup,
                13.0f,
                to_bamboo_color(disabled ? with_alpha(palette.accent_ink, 65) : palette.accent_ink)));
        }
        pill.child(ui_label(
            label,
            12.0f,
            to_bamboo_color(disabled ? with_alpha(palette.accent_ink, 65) : palette.accent_ink),
            FontWeight::SemiBold));
    } else {
        pill.bg(to_bamboo_color(palette.sidebar))
            .border(1.0f, to_bamboo_color(disabled ? palette.border_soft : palette.border));
        if (!disabled) {
            pill.cursor(Cursor::Hand);
            Style hover_style = pill.style();
            hover_style.bg = to_bamboo_color(palette.hover);
            pill.hover_style(hover_style);
        }
        if (icon_markup != nullptr) {
            pill.child(svg_icon(
                icon_markup,
                13.0f,
                to_bamboo_color(disabled ? palette.text_3 : palette.text_2)));
        }
        pill.child(ui_label(
            label,
            12.0f,
            to_bamboo_color(disabled ? palette.text_3 : palette.text),
            FontWeight::Medium));
    }

    return pill;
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
        badge_label = "Unsaved";
        dot_color = palette.status_warning;
        text_color = palette.status_warning;
        border_color = palette.warning_border();
        background_color = palette.warning_surface();
    }

    Element status_badge = div()
                               .flex()
                               .items_center()
                               .gap(6.0f)
                               .h(px(22.0f))
                               .px(8.0f)
                               .rounded_full()
                               .bg(to_bamboo_color(background_color))
                               .border(1.0f, to_bamboo_color(border_color))
                               .shrink(0.0f);
    status_badge.child(
        div().size(px(6.0f), px(6.0f)).rounded_full().bg(to_bamboo_color(dot_color)));
    status_badge.child(
        ui_label(badge_label, 11.0f, to_bamboo_color(text_color), FontWeight::Medium));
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
                                 .gap(2.0f)
                                 .full_width()
                                 .px(10.0f)
                                 .py(8.0f)
                                 .rounded(metrics::kRadiusMd)
                                 .bg(to_bamboo_color(palette.claim.background))
                                 .border(1.0f, to_bamboo_color(palette.claim.ink))
                                 .shrink(0.0f);

    Element heading_row = div().flex().items_center().gap(6.0f);
    heading_row.child(svg_icon(icons::kWarning, 13.0f, to_bamboo_color(palette.claim.ink)));
    heading_row.child(
        ui_label("Off topic", 12.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    warning_banner.child(heading_row);

    warning_banner.child(text(explanation)
                             .text_size(12.0f)
                             .leading(1.42f)
                             .text_color(to_bamboo_color(palette.text_2))
                             .text_wrap(TextWrap::Wrap));
    return warning_banner;
}

bamboo::Element build_issue_card(
    bamboo::Ui& ui,
    AppState& app_state,
    const std::shared_ptr<WorkController>& work_controller,
    const std::shared_ptr<DocumentController>& document_controller,
    const std::shared_ptr<CitationsController>& citations_controller,
    const std::shared_ptr<LatexController>& latex_controller,
    const Project& active_project,
    const ProofreadIssue& issue,
    bool is_selected,
    bool is_latex_project,
    const Palette& palette) {
    using namespace bamboo;

    const IssueCategoryMeta category_meta = issue_category_meta(issue.kind);
    const IssuePalette category_colors = issue_palette_for(palette, issue.kind);

    Element card = div()
                       .flex()
                       .full_width()
                       .rounded(metrics::kRadiusMd)
                       .bg(to_bamboo_color(is_selected ? palette.hover : palette.elevated))
                       .border(
                           1.0f,
                           to_bamboo_color(is_selected ? palette.border : palette.border_soft))
                       .cursor(Cursor::Hand)
                       .shrink(0.0f);

    Style card_hover_style = card.style();
    card_hover_style.bg = to_bamboo_color(palette.hover);
    card_hover_style.border_color = to_bamboo_color(palette.border);
    card.hover_style(card_hover_style);

    card.on_click([work_controller, project_id = active_project.id, issue_id = issue.id, &ui]() {
        work_controller->select_issue(project_id, issue_id);
        ui.request_repaint();
    });

    // Left 3px issue-color bar matching desktop/src/views/work/mod.rs.
    card.child(div()
                   .w(px(kWorkLayoutConfig.feedback_card_accent_width))
                   .h(pct(100.0f))
                   .bg(to_bamboo_color(category_colors.ink))
                   .rounded_tl(metrics::kRadiusMd)
                   .rounded_bl(metrics::kRadiusMd)
                   .shrink(0.0f));

    Element card_body =
        div().flex_col().grow(1.0f).basis(px(0.0f)).gap(6.0f).pl(11.0f).pr(12.0f).pt(11.0f).pb(10.0f);

    // Category badge row: 17x17 mark + UPPERCASE label (matching desktop/).
    Element category_row = div().flex().items_center().gap(5.0f);
    Element mark_badge = div()
                             .min_w(px(17.0f))
                             .h(px(17.0f))
                             .px(3.0f)
                             .flex()
                             .items_center()
                             .justify_center()
                             .rounded(4.0f)
                             .bg(to_bamboo_color(category_colors.background))
                             .shrink(0.0f);
    mark_badge.child(ui_label(
        category_meta.badge_mark, 9.5f, to_bamboo_color(category_colors.ink), FontWeight::Bold));
    category_row.child(mark_badge);
    category_row.child(ui_label(
        category_meta.uppercase_label,
        10.5f,
        to_bamboo_color(category_colors.ink),
        FontWeight::Bold));
    card_body.child(category_row);

    // Quote preview with curly quotes, truncated to 160 codepoints.
    if (!issue.quote.empty()) {
        const std::string truncated_quote = TextUtils::collapse_and_truncate_utf8(
            issue.quote, kWorkLayoutConfig.max_quote_preview_chars);
        card_body.child(text("\xE2\x80\x9C" + truncated_quote + "\xE2\x80\x9D")
                            .text_size(12.5f)
                            .leading(1.44f)
                            .text_color(to_bamboo_color(palette.text))
                            .text_wrap(TextWrap::Wrap));
    }

    // Explanation
    if (!issue.explanation.empty()) {
        card_body.child(text(issue.explanation)
                            .text_size(12.0f)
                            .leading(1.5f)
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
                                 .px(8.0f)
                                 .py(6.0f)
                                 .rounded(6.0f)
                                 .bg(to_bamboo_color(palette.bg));
        source_box.child(ui_label(
            verdict_heading, 10.0f, to_bamboo_color(palette.text_3), FontWeight::Medium));
        if (!source_heading.empty()) {
            source_box.child(ui_label(
                source_heading, 12.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
        }
        if (!source_info.passage.empty()) {
            source_box.child(
                text(TextUtils::collapse_and_truncate_utf8(
                         source_info.passage, kWorkLayoutConfig.max_passage_preview_chars))
                    .text_size(12.0f)
                    .leading(1.42f)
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
                                     .px(8.0f)
                                     .py(6.0f)
                                     .rounded(6.0f)
                                     .bg(to_bamboo_color(palette.bg));
        suggestion_box.child(ui_label(
            "SUGGESTION", 10.0f, to_bamboo_color(palette.text_3), FontWeight::Medium));
        const std::string suggestion_display =
            issue.suggestion->empty() ? "Remove this text" : *issue.suggestion;
        suggestion_box.child(text(suggestion_display)
                                 .text_size(12.0f)
                                 .leading(1.42f)
                                 .text_color(to_bamboo_color(
                                     issue.suggestion->empty() ? palette.text_2 : palette.text))
                                 .text_wrap(TextWrap::Wrap));
        card_body.child(suggestion_box);
    }

    // Action buttons: Open source, Cite / Cite as [n], Apply, Dismiss
    // (matching desktop/ height 24px, radius 6px).
    Element actions_row =
        div().flex().items_center().justify_end().wrap().gap(6.0f).full_width();
    if (issue.source.has_value()) {
        const IssueSource& source_info = *issue.source;
        const std::int64_t source_document_id = source_info.document_id;
        Element open_source_button =
            build_toolbar_button("Open source", palette, false, false, false, 24.0f, 6.0f, 11.5f);
        open_source_button.on_click([&state = app_state,
                                     document_controller,
                                     project_id = active_project.id,
                                     source_document_id,
                                     &ui]() {
            if (document_controller != nullptr) {
                document_controller->select_document(project_id, source_document_id);
            }
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.active_tab = WorkspaceTab::Documents;
            }
            ui.request_repaint();
        });
        actions_row.child(open_source_button);

        if (source_info.verdict == Verdict::Supports && source_info.number.has_value()) {
            const std::int64_t citation_number = *source_info.number;
            const std::string cite_label =
                is_latex_project ? "Cite" : ("Cite as [" + std::to_string(citation_number) + "]");
            Element cite_button =
                build_toolbar_button(cite_label, palette, true, false, false, 24.0f, 6.0f, 11.5f);
            cite_button.on_click([work_controller,
                                  citations_controller,
                                  latex_controller,
                                  active_project,
                                  is_latex_project,
                                  citation_number,
                                  issue,
                                  &ui]() {
                if (is_latex_project) {
                    if (latex_controller != nullptr) {
                        const std::string fallback_key =
                            "ref" + std::to_string(citation_number);
                        latex_controller->insert_cite_key(fallback_key);
                    }
                } else {
                    const std::string marker = " [" + std::to_string(citation_number) + "]";
                    if (work_controller != nullptr && issue.suggestion.has_value()) {
                        work_controller->apply_issue_suggestion(active_project, issue.id);
                    } else if (work_controller != nullptr && !issue.quote.empty()) {
                        const WorkDraftSnapshot current_draft =
                            work_controller->snapshot(active_project);
                        const std::size_t match_pos = current_draft.plain_text.find(issue.quote);
                        if (match_pos != std::string::npos) {
                            std::string updated_text = current_draft.plain_text;
                            updated_text.insert(match_pos + issue.quote.size(), marker);
                            work_controller->set_draft_text(active_project, std::move(updated_text));
                        }
                    }
                    if (citations_controller != nullptr && issue.source.has_value()) {
                        NewCitationInput citation_input;
                        citation_input.document_id = issue.source->document_id;
                        citation_input.claim = issue.quote;
                        citation_input.passage = issue.source->passage;
                        citation_input.page = issue.source->page;
                        citations_controller->create_async(
                            active_project.id, std::move(citation_input), issue.id);
                    }
                }
                ui.request_repaint();
            });
            actions_row.child(cite_button);
        }
    }

    if (issue.suggestion.has_value()) {
        Element apply_button =
            build_toolbar_button("Apply", palette, true, false, false, 24.0f, 6.0f, 11.5f);
        apply_button.on_click(
            [work_controller, active_project, issue_id = issue.id, &ui]() {
                if (work_controller->apply_issue_suggestion(active_project, issue_id)) {
                    ui.request_repaint();
                }
            });
        actions_row.child(apply_button);
    }

    Element dismiss_button =
        build_toolbar_button("Dismiss", palette, false, false, false, 24.0f, 6.0f, 11.5f);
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

    Element filter_row = div()
                             .flex()
                             .items_center()
                             .wrap()
                             .gap(6.0f)
                             .full_width()
                             .px(kWorkLayoutConfig.feedback_header_padding_x)
                             .pb(10.0f)
                             .shrink(0.0f);

    auto build_filter_chip = [&](const std::string& chip_label,
                                 std::size_t chip_count,
                                 bool selected,
                                 std::optional<RgbHex> swatch_color,
                                 std::optional<IssueType> target_filter) {
        Element chip = div()
                           .flex()
                           .items_center()
                           .h(px(24.0f))
                           .px(9.0f)
                           .gap(5.0f)
                           .rounded_full()
                           .bg(to_bamboo_color(selected ? palette.active : palette.sidebar))
                           .border(
                               1.0f,
                               to_bamboo_color(selected ? palette.text_3 : palette.border_soft))
                           .cursor(Cursor::Hand)
                           .shrink(0.0f);
        if (swatch_color.has_value()) {
            chip.child(div()
                           .size(px(8.0f), px(8.0f))
                           .rounded_full()
                           .bg(to_bamboo_color(*swatch_color))
                           .shrink(0.0f));
        }
        chip.child(ui_label(
            chip_label,
            11.0f,
            to_bamboo_color(selected ? palette.text : palette.text_2),
            selected ? FontWeight::Medium : FontWeight::Regular));
        chip.child(ui_label(
            std::to_string(chip_count),
            11.0f,
            to_bamboo_color(palette.text_3)));
        chip.on_click([work_controller, project_id, target_filter, &ui]() {
            const bool toggle_off = target_filter.has_value();
            if (toggle_off) {
                work_controller->set_issue_filter(project_id, target_filter);
            } else {
                work_controller->set_issue_filter(project_id, std::nullopt);
            }
            ui.request_repaint();
        });
        return chip;
    };

    filter_row.child(build_filter_chip(
        "All",
        work_snapshot.issues.size(),
        !work_snapshot.issue_filter.has_value(),
        std::nullopt,
        std::nullopt));

    // Show all 5 category chips with color swatches, matching desktop/src/views/work/mod.rs.
    for (IssueType issue_type : kAllIssueTypes) {
        const std::size_t category_count = static_cast<std::size_t>(std::count_if(
            work_snapshot.issues.begin(),
            work_snapshot.issues.end(),
            [issue_type](const ProofreadIssue& issue) { return issue.kind == issue_type; }));
        const IssueCategoryMeta meta = issue_category_meta(issue_type);
        const IssuePalette category_colors = issue_palette_for(palette, issue_type);
        const bool is_selected =
            work_snapshot.issue_filter.has_value() && *work_snapshot.issue_filter == issue_type;
        const std::optional<IssueType> next_filter =
            is_selected ? std::nullopt : std::optional<IssueType>(issue_type);
        Element chip = build_filter_chip(
            meta.plural_label,
            category_count,
            is_selected,
            category_colors.ink,
            next_filter);
        filter_row.child(chip);
    }

    return filter_row;
}

bamboo::Element build_feedback_pane(
    bamboo::Ui& ui,
    AppState& app_state,
    const std::shared_ptr<WorkController>& work_controller,
    const std::shared_ptr<DocumentController>& document_controller,
    const std::shared_ptr<CitationsController>& citations_controller,
    const std::shared_ptr<LatexController>& latex_controller,
    const CitationsSnapshot& citations_snapshot,
    const Project& active_project,
    const WorkDraftSnapshot& work_snapshot,
    const std::optional<SelectedModelTarget>& selected_model,
    const Palette& palette,
    bool side_by_side,
    bool is_latex_project,
    bool has_editor) {
    using namespace bamboo;

    Element pane = div()
                       .flex_col()
                       .bg(to_bamboo_color(palette.sidebar));
    if (side_by_side) {
        pane.w(px(kWorkLayoutConfig.feedback_pane_width)).shrink(0.0f).h(pct(100.0f));
    } else {
        pane.full_width().min_h(px(kWorkLayoutConfig.feedback_stacked_min_height));
    }

    // Feedback header matching desktop/: px(16), pt(10), pb(8), 13px semibold.
    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .px(kWorkLayoutConfig.feedback_header_padding_x)
                         .pt(10.0f)
                         .pb(8.0f)
                         .shrink(0.0f);
    header.child(ui_label("Feedback", 13.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));

    if (work_snapshot.has_reviewed || !work_snapshot.issues.empty()) {
        const std::size_t open_count = work_snapshot.issues.size();
        const std::string count_label = std::to_string(open_count) + " open";
        header.child(ui_label(count_label, 11.0f, to_bamboo_color(palette.text_3)));
    }
    pane.child(header);

    // Primary action row inside Feedback pane (Check sources + Review draft pills), matching desktop/.
    Element action_row = div()
                             .flex()
                             .items_center()
                             .gap(8.0f)
                             .full_width()
                             .px(kWorkLayoutConfig.feedback_header_padding_x)
                             .pb(10.0f)
                             .shrink(0.0f);

    const bool has_reviewable_text =
        is_latex_project ? has_editor : (work_snapshot.word_count > 0);
    const bool can_check_sources =
        selected_model.has_value() && citations_controller != nullptr &&
        !citations_snapshot.checking_sources && has_reviewable_text;
    Element check_sources_button = build_pill_action_button(
        citations_snapshot.checking_sources ? "Checking\xE2\x80\xA6" : "Check sources",
        palette,
        false,
        !can_check_sources,
        icons::kCite);
    if (can_check_sources) {
        const std::string text_to_check =
            (is_latex_project && latex_controller != nullptr)
                ? latex_controller->snapshot().source_text
                : work_snapshot.plain_text;
        check_sources_button.on_click([citations_controller,
                                       project_id = active_project.id,
                                       model_target = *selected_model,
                                       text_to_check,
                                       &ui]() {
            ProofreadRequest request;
            request.project_id = project_id;
            request.connection_id = model_target.connection_id;
            request.provider = model_target.provider_id;
            request.model = model_target.model_id;
            request.text = text_to_check;
            arm_work_poll(ui);
            citations_controller->corroborate_async(std::move(request));
            ui.request_repaint();
        });
    }
    action_row.child(check_sources_button);

    const bool can_review =
        selected_model.has_value() && !work_snapshot.reviewing && has_reviewable_text;
    const std::string review_button_label =
        work_snapshot.reviewing
            ? "Reviewing\xE2\x80\xA6"
            : (is_latex_project ? "Review document" : "Review draft");
    Element review_button = build_pill_action_button(
        review_button_label,
        palette,
        true,
        !can_review);
    if (can_review) {
        review_button.on_click([work_controller,
                                project_copy = active_project,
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
    action_row.child(review_button);
    pane.child(action_row);

    // Filter chips (always shown with swatch dots, matching desktop/).
    pane.child(build_category_filter_row(
        ui, work_controller, active_project.id, work_snapshot, palette));

    // Corroboration status / error strip when "Check sources" ran or is running.
    if (citations_controller != nullptr) {
        if (citations_snapshot.checking_sources) {
            Element check_banner = div()
                                       .flex()
                                       .items_center()
                                       .gap(8.0f)
                                       .full_width()
                                       .px(10.0f)
                                       .py(7.0f)
                                       .rounded(metrics::kRadiusMd)
                                       .bg(to_bamboo_color(palette.elevated))
                                       .border(1.0f, to_bamboo_color(palette.border_soft))
                                       .shrink(0.0f);
            check_banner.child(div()
                                   .size(px(7.0f), px(7.0f))
                                   .rounded_full()
                                   .bg(to_bamboo_color(palette.status_running))
                                   .shrink(0.0f));
            check_banner.child(ui_label(
                "Checking draft against your sources\xE2\x80\xA6",
                11.5f,
                to_bamboo_color(palette.text_2)));
            pane.child(div()
                           .full_width()
                           .px(kWorkLayoutConfig.feedback_header_padding_x)
                           .pb(10.0f)
                           .shrink(0.0f)
                           .child(check_banner));
        } else if (citations_snapshot.error_message.has_value() &&
                   !citations_snapshot.error_message->empty()) {
            Element check_error = div()
                                      .flex()
                                      .items_center()
                                      .justify_between()
                                      .gap(8.0f)
                                      .full_width()
                                      .px(10.0f)
                                      .py(7.0f)
                                      .rounded(metrics::kRadiusMd)
                                      .bg(to_bamboo_color(palette.danger_surface))
                                      .border(1.0f, to_bamboo_color(palette.danger_border))
                                      .shrink(0.0f);
            check_error.child(text(*citations_snapshot.error_message)
                                  .text_size(11.5f)
                                  .text_color(to_bamboo_color(palette.danger))
                                  .text_wrap(TextWrap::Wrap)
                                  .grow(1.0f));
            Element dismiss_check_error =
                build_toolbar_button("Dismiss", palette, false, false, false, 22.0f, 6.0f, 11.0f);
            dismiss_check_error.on_click([citations_controller, &ui]() {
                citations_controller->clear_notifications();
                ui.request_repaint();
            });
            check_error.child(dismiss_check_error);
            pane.child(div()
                           .full_width()
                           .px(kWorkLayoutConfig.feedback_header_padding_x)
                           .pb(10.0f)
                           .shrink(0.0f)
                           .child(check_error));
        } else if (citations_snapshot.last_corroboration.has_value()) {
            const std::size_t finding_count =
                citations_snapshot.last_corroboration->issues.size();
            const std::string summary =
                finding_count == 0
                    ? "Source check complete: no matching passages found."
                    : ("Source check: " + std::to_string(finding_count) +
                       (finding_count == 1 ? " claim matched." : " claims matched."));
            Element check_result = div()
                                       .flex()
                                       .items_center()
                                       .justify_between()
                                       .gap(8.0f)
                                       .full_width()
                                       .px(10.0f)
                                       .py(7.0f)
                                       .rounded(metrics::kRadiusMd)
                                       .bg(to_bamboo_color(palette.elevated))
                                       .border(1.0f, to_bamboo_color(palette.border_soft))
                                       .shrink(0.0f);
            check_result.child(text(summary)
                                   .text_size(11.5f)
                                   .text_color(to_bamboo_color(palette.text_2))
                                   .text_wrap(TextWrap::Wrap)
                                   .grow(1.0f));
            Element view_citations_button = build_toolbar_button(
                "View Citations", palette, false, false, false, 22.0f, 6.0f, 11.0f);
            view_citations_button.on_click([&state = app_state, &ui]() {
                {
                    std::lock_guard<std::mutex> lock(state.mu);
                    state.active_tab = WorkspaceTab::Citations;
                }
                ui.request_repaint();
            });
            check_result.child(view_citations_button);
            pane.child(div()
                           .full_width()
                           .px(kWorkLayoutConfig.feedback_header_padding_x)
                           .pb(10.0f)
                           .shrink(0.0f)
                           .child(check_result));
        }
    }

    // Essay comparison context line & off-topic banner.
    if (work_snapshot.essay_file.has_value() && !work_snapshot.essay_file->empty()) {
        Element context_row = div()
                                  .flex()
                                  .wrap()
                                  .gap(3.0f)
                                  .full_width()
                                  .px(kWorkLayoutConfig.feedback_header_padding_x)
                                  .pb(10.0f)
                                  .shrink(0.0f);
        context_row.child(ui_label("Compared with", 11.0f, to_bamboo_color(palette.text_3)));
        Element file_label = ui_label(
            *work_snapshot.essay_file, 10.5f, to_bamboo_color(palette.text_2));
        file_label.font_family("monospace");
        context_row.child(file_label);
        if (work_snapshot.essay_truncated) {
            context_row.child(ui_label(
                "(only the first part fit; the rest was not checked)",
                11.0f,
                to_bamboo_color(palette.text_3)));
        }
        pane.child(context_row);
    }

    if (work_snapshot.topic.has_value() && !work_snapshot.topic->on_topic) {
        Element banner_wrap = div()
                                  .full_width()
                                  .px(kWorkLayoutConfig.feedback_header_padding_x)
                                  .pb(10.0f)
                                  .shrink(0.0f);
        banner_wrap.child(build_off_topic_banner(*work_snapshot.topic, palette));
        pane.child(banner_wrap);
    }

    // Scrollable feedback list body.
    ScrollOptions feedback_scroll;
    feedback_scroll.enabled = true;
    feedback_scroll.axis = ScrollAxis::Vertical;
    feedback_scroll.mode = ScrollbarMode::Auto;

    Element body = div()
                       .flex_col()
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .full_width()
                       .px(12.0f)
                       .pt(4.0f)
                       .pb(24.0f)
                       .gap(8.0f)
                       .scroll_enabled(true)
                       .scroll_options(feedback_scroll)
                       .scroll_key("cowriter_work_feedback_scroll");

    if (work_snapshot.reviewing) {
        Element reviewing_box = div()
                                    .flex_col()
                                    .items_center()
                                    .gap(10.0f)
                                    .full_width()
                                    .px(8.0f)
                                    .py(28.0f)
                                    .shrink(0.0f);
        reviewing_box.child(div()
                                .size(px(10.0f), px(10.0f))
                                .rounded_full()
                                .bg(to_bamboo_color(palette.status_running)));
        reviewing_box.child(
            ui_label("Reviewing your draft\xE2\x80\xA6", 12.0f, to_bamboo_color(palette.text_3)));
        body.child(reviewing_box);
    } else if (!work_snapshot.has_reviewed && work_snapshot.issues.empty()) {
        Element empty_guide = div()
                                  .flex_col()
                                  .items_center()
                                  .gap(10.0f)
                                  .full_width()
                                  .px(8.0f)
                                  .py(24.0f)
                                  .shrink(0.0f);
        empty_guide.child(
            text(is_latex_project
                     ? "Select Review document to proofread your writing, or Check sources to find the claims your sources back up."
                     : "Select Review draft to proofread your writing, or Check sources to find the claims your sources back up.")
                .text_size(12.0f)
                .leading(1.5f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_align(TextAlign::Center)
                .text_wrap(TextWrap::Wrap));

        Element legend_list = div().flex_col().gap(8.0f).full_width().pt(6.0f);
        for (IssueType issue_type : kAllIssueTypes) {
            const IssueCategoryMeta meta = issue_category_meta(issue_type);
            const IssuePalette colors = issue_palette_for(palette, issue_type);
            Element legend_row = div().flex().items_start().gap(8.0f).full_width();
            Element chip = div()
                               .flex_col()
                               .bg(to_bamboo_color(colors.background))
                               .shrink(0.0f);
            chip.child(div()
                           .px(4.0f)
                           .py(1.0f)
                           .child(ui_label(
                               meta.lowercase_label,
                               11.5f,
                               to_bamboo_color(palette.text),
                               FontWeight::Medium)));
            chip.child(div().full_width().h(px(2.0f)).bg(to_bamboo_color(colors.ink)));
            legend_row.child(chip);
            legend_row.child(text(meta.legend_description)
                                 .text_size(12.0f)
                                 .leading(1.45f)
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
                       .py(28.0f)
                       .px(8.0f)
                       .child(text("No open issues. Edit and check again any time.")
                                  .text_size(12.0f)
                                  .leading(1.5f)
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
                ui,
                app_state,
                work_controller,
                document_controller,
                citations_controller,
                latex_controller,
                active_project,
                issue,
                is_selected,
                is_latex_project,
                palette));
            ++rendered_count;
        }
        if (rendered_count == 0) {
            body.child(div()
                           .full_width()
                           .py(28.0f)
                           .px(8.0f)
                           .child(text("No issues of this type.")
                                      .text_size(12.0f)
                                      .text_color(to_bamboo_color(palette.text_3))
                                      .text_align(TextAlign::Center)));
        }
    }

    pane.child(body);
    return pane;
}

bamboo::Element build_editor_pane(
    bamboo::Ui& ui,
    AppState& app_state,
    const std::shared_ptr<WorkController>& work_controller,
    const Project& active_project,
    const WorkDraftSnapshot& work_snapshot,
    const std::optional<SelectedModelTarget>& selected_model,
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

    // Rounded bordered editor pane card matching desktop/src/views/work/mod.rs (RADIUS_PANE).
    Element editor_card = div()
                              .flex_col()
                              .grow(1.0f)
                              .basis(px(0.0f))
                              .rounded(metrics::kRadiusPane)
                              .border(1.0f, to_bamboo_color(palette.border_soft))
                              .bg(to_bamboo_color(palette.bg));
    if (side_by_side) {
        editor_card.h(pct(100.0f));
    } else {
        editor_card.full_width();
    }

    // ── Draft toolbar inside the editor card ────────────────────────────────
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
                          .shrink(0.0f);

    // Left cluster: Undo / Redo + word count + Save status badge
    Element left_controls = div().flex().items_center().gap(8.0f).wrap();

    const bool undo_disabled = !work_snapshot.can_undo || work_snapshot.reviewing;
    Element undo_button = build_toolbar_button("Undo", palette, false, false, undo_disabled);
    if (!undo_disabled) {
        undo_button.on_click([work_controller, project_id = active_project.id, &ui]() {
            if (work_controller->undo(project_id)) {
                ui.request_repaint();
            }
        });
    }
    left_controls.child(undo_button);

    const bool redo_disabled = !work_snapshot.can_redo || work_snapshot.reviewing;
    Element redo_button = build_toolbar_button("Redo", palette, false, false, redo_disabled);
    if (!redo_disabled) {
        redo_button.on_click([work_controller, project_id = active_project.id, &ui]() {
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
        ui_label(word_count_label, 11.0f, to_bamboo_color(palette.text_3), FontWeight::Regular));

    left_controls.child(build_save_status_badge(work_snapshot, palette));

    // Subtle proofreading issue count / jump pill in the Draft editor header.
    if (!work_snapshot.issues.empty()) {
        const std::size_t issue_count = work_snapshot.issues.size();
        std::size_t active_issue_index = 0;
        bool has_selected_issue = false;
        if (work_snapshot.selected_issue_id.has_value()) {
            for (std::size_t index = 0; index < issue_count; ++index) {
                if (work_snapshot.issues[index].id == *work_snapshot.selected_issue_id) {
                    active_issue_index = index;
                    has_selected_issue = true;
                    break;
                }
            }
        }
        const std::string next_issue_id =
            work_snapshot.issues[has_selected_issue ? ((active_issue_index + 1) % issue_count) : 0].id;
        const std::string summary_label =
            has_selected_issue
                ? ("Issue " + std::to_string(active_issue_index + 1) + "/" + std::to_string(issue_count))
                : (std::to_string(issue_count) + (issue_count == 1 ? " issue" : " issues"));

        const IssuePalette summary_colors = issue_palette_for(
            palette,
            work_snapshot.issues[has_selected_issue ? active_issue_index : 0].kind);
        Element issue_jump_pill = div()
                                      .flex()
                                      .items_center()
                                      .gap(6.0f)
                                      .h(px(22.0f))
                                      .px(8.0f)
                                      .rounded_full()
                                      .bg(to_bamboo_color(summary_colors.background))
                                      .border(1.0f, to_bamboo_color(with_alpha(summary_colors.ink, 55)))
                                      .cursor(Cursor::Hand)
                                      .shrink(0.0f);
        Style pill_hover_style = issue_jump_pill.style();
        pill_hover_style.border_color = to_bamboo_color(summary_colors.ink);
        issue_jump_pill.hover_style(pill_hover_style);
        issue_jump_pill.child(
            div().size(px(6.0f), px(6.0f)).rounded_full().bg(to_bamboo_color(summary_colors.ink)));
        issue_jump_pill.child(
            ui_label(summary_label, 11.0f, to_bamboo_color(palette.text), FontWeight::Medium));
        issue_jump_pill.on_click(
            [work_controller, project_id = active_project.id, next_issue_id, &ui]() {
                work_controller->select_issue(project_id, next_issue_id);
                ui.request_repaint();
            });
        left_controls.child(issue_jump_pill);
    }

    toolbar.child(left_controls);

    // Right cluster: selected model hint + Save Draft
    Element right_controls = div().flex().items_center().gap(8.0f).wrap().shrink(0.0f);

    if (selected_model.has_value()) {
        right_controls.child(ui_label(
            selected_model->display_label, 11.5f, to_bamboo_color(palette.text_3)));
    } else {
        Element connect_model_button =
            build_toolbar_button("Connect Model", palette, false, false, false);
        connect_model_button.on_click([&state = app_state, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.settings_open = true;
            }
            ui.request_repaint();
        });
        right_controls.child(connect_model_button);
    }

    const bool export_disabled = work_snapshot.word_count == 0;
    Element export_button =
        build_toolbar_button("Export", palette, false, false, export_disabled);
    if (!export_disabled) {
        export_button.on_click([work_controller, project_copy = active_project, &ui]() {
            work_controller->export_plain_text(project_copy);
            ui.request_repaint();
        });
    }
    right_controls.child(export_button);

    const bool save_disabled = work_snapshot.saving;
    Element save_button = build_toolbar_button(
        work_snapshot.saving ? "Saving\xE2\x80\xA6" : "Save Draft",
        palette,
        work_snapshot.dirty,
        false,
        save_disabled);
    if (!save_disabled) {
        save_button.on_click(
            [&state = app_state, work_controller, project_copy = active_project, &ui]() {
                arm_work_poll(ui);
                work_controller->save_draft_async(
                    project_copy,
                    make_save_draft_sync_callback(state, project_copy.id));
                ui.request_repaint();
            });
    }
    right_controls.child(save_button);

    toolbar.child(right_controls);
    editor_card.child(toolbar);
    editor_card.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // ── Compact formatting toolbar strip (matches desktop/src/views/work/mod.rs) ──
    const bool format_disabled = work_snapshot.reviewing;
    auto build_format_button = [&](const std::string& label,
                                   FontWeight weight,
                                   bool italic_style,
                                   bool strikethrough_style = false) -> Element {
        Element format_button = div()
                                    .flex()
                                    .items_center()
                                    .justify_center()
                                    .min_w(px(28.0f))
                                    .h(px(24.0f))
                                    .px(7.0f)
                                    .rounded(metrics::kRadiusSm)
                                    .shrink(0.0f);
        if (!format_disabled) {
            format_button.cursor(Cursor::Hand);
            Style hover_style = format_button.style();
            hover_style.bg = to_bamboo_color(palette.hover);
            format_button.hover_style(hover_style);
        }
        const Color label_color = to_bamboo_color(format_disabled ? palette.text_3 : palette.text_2);
        if (italic_style || strikethrough_style) {
            TextRun styled_run;
            styled_run.text = label;
            styled_run.weight = weight;
            styled_run.italic = italic_style;
            styled_run.strikethrough = strikethrough_style;
            styled_run.color = label_color;
            format_button.child(
                text(label).text_size(12.0f).text_color(label_color).text_runs({styled_run}));
        } else {
            format_button.child(ui_label(label, 12.0f, label_color, weight));
        }
        return format_button;
    };

    auto build_format_divider = [&]() -> Element {
        return div()
            .w(px(1.0f))
            .h(px(16.0f))
            .mx(3.0f)
            .bg(to_bamboo_color(palette.border_soft))
            .shrink(0.0f);
    };

    Element format_strip = div()
                               .flex()
                               .items_center()
                               .wrap()
                               .gap(2.0f)
                               .full_width()
                               .px(kWorkLayoutConfig.toolbar_padding_x)
                               .py(5.0f)
                               .bg(to_bamboo_color(palette.bg))
                               .shrink(0.0f);

    Element bold_button = build_format_button("B", FontWeight::Bold, false);
    if (!format_disabled) {
        bold_button.on_click([work_controller, active_project, &ui]() {
            if (work_controller->insert_or_wrap_format(active_project, DraftInlineFormat::Bold)) {
                ui.request_repaint();
            }
        });
    }
    format_strip.child(bold_button);

    Element italic_button = build_format_button("I", FontWeight::Medium, true);
    if (!format_disabled) {
        italic_button.on_click([work_controller, active_project, &ui]() {
            if (work_controller->insert_or_wrap_format(active_project, DraftInlineFormat::Italic)) {
                ui.request_repaint();
            }
        });
    }
    format_strip.child(italic_button);

    Element strike_button = build_format_button("S", FontWeight::Medium, false, true);
    if (!format_disabled) {
        strike_button.on_click([work_controller, active_project, &ui]() {
            if (work_controller->insert_or_wrap_format(active_project, DraftInlineFormat::Strike)) {
                ui.request_repaint();
            }
        });
    }
    format_strip.child(strike_button);

    format_strip.child(build_format_divider());

    Element heading1_button = build_format_button("H1", FontWeight::SemiBold, false);
    if (!format_disabled) {
        heading1_button.on_click([work_controller, active_project, &ui]() {
            if (work_controller->toggle_line_prefix(active_project, DraftLineFormat::Heading1)) {
                ui.request_repaint();
            }
        });
    }
    format_strip.child(heading1_button);

    Element heading2_button = build_format_button("H2", FontWeight::SemiBold, false);
    if (!format_disabled) {
        heading2_button.on_click([work_controller, active_project, &ui]() {
            if (work_controller->toggle_line_prefix(active_project, DraftLineFormat::Heading2)) {
                ui.request_repaint();
            }
        });
    }
    format_strip.child(heading2_button);

    Element heading3_button = build_format_button("H3", FontWeight::SemiBold, false);
    if (!format_disabled) {
        heading3_button.on_click([work_controller, active_project, &ui]() {
            if (work_controller->toggle_line_prefix(active_project, DraftLineFormat::Heading3)) {
                ui.request_repaint();
            }
        });
    }
    format_strip.child(heading3_button);

    format_strip.child(build_format_divider());

    Element bullet_list_button = build_format_button("\xE2\x80\xA2", FontWeight::Bold, false);
    if (!format_disabled) {
        bullet_list_button.on_click([work_controller, active_project, &ui]() {
            if (work_controller->toggle_line_prefix(active_project, DraftLineFormat::BulletList)) {
                ui.request_repaint();
            }
        });
    }
    format_strip.child(bullet_list_button);

    Element ordered_list_button = build_format_button("1.", FontWeight::Medium, false);
    if (!format_disabled) {
        ordered_list_button.on_click([work_controller, active_project, &ui]() {
            if (work_controller->toggle_line_prefix(active_project, DraftLineFormat::OrderedList)) {
                ui.request_repaint();
            }
        });
    }
    format_strip.child(ordered_list_button);

    Element blockquote_button = build_format_button("\xE2\x80\x9D", FontWeight::Bold, false);
    if (!format_disabled) {
        blockquote_button.on_click([work_controller, active_project, &ui]() {
            if (work_controller->toggle_line_prefix(active_project, DraftLineFormat::Blockquote)) {
                ui.request_repaint();
            }
        });
    }
    format_strip.child(blockquote_button);

    editor_card.child(format_strip);
    editor_card.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // ── Inline selected proofreading issue quote preview bar ────────────────
    if (work_snapshot.selected_issue_id.has_value() && !work_snapshot.issues.empty()) {
        const std::size_t issue_count = work_snapshot.issues.size();
        std::optional<std::size_t> selected_index;
        for (std::size_t index = 0; index < issue_count; ++index) {
            if (work_snapshot.issues[index].id == *work_snapshot.selected_issue_id) {
                selected_index = index;
                break;
            }
        }
        if (selected_index.has_value()) {
            const ProofreadIssue& active_issue = work_snapshot.issues[*selected_index];
            const IssueCategoryMeta category_meta = issue_category_meta(active_issue.kind);
            const IssuePalette category_colors = issue_palette_for(palette, active_issue.kind);

            Element preview_bar = div()
                                      .flex()
                                      .items_center()
                                      .justify_between()
                                      .gap(10.0f)
                                      .full_width()
                                      .px(kWorkLayoutConfig.toolbar_padding_x)
                                      .py(6.0f)
                                      .bg(to_bamboo_color(category_colors.background))
                                      .shrink(0.0f);

            Element preview_left = div().flex().items_center().gap(8.0f).grow(1.0f).basis(px(0.0f));
            preview_left.child(div()
                                   .w(px(3.0f))
                                   .h(px(16.0f))
                                   .rounded_full()
                                   .bg(to_bamboo_color(category_colors.ink))
                                   .shrink(0.0f));
            preview_left.child(ui_label(
                category_meta.uppercase_label,
                10.0f,
                to_bamboo_color(category_colors.ink),
                FontWeight::Bold));
            if (!active_issue.quote.empty()) {
                const std::string quote_snippet =
                    TextUtils::collapse_and_truncate_utf8(active_issue.quote, 96);
                preview_left.child(
                    text("\xE2\x80\x9C" + quote_snippet + "\xE2\x80\x9D")
                        .text_size(11.5f)
                        .text_color(to_bamboo_color(palette.text))
                        .grow(1.0f)
                        .basis(px(0.0f)));
            }
            preview_bar.child(preview_left);

            Element preview_actions = div().flex().items_center().gap(4.0f).shrink(0.0f);
            if (issue_count > 1) {
                const std::string previous_id =
                    work_snapshot.issues[(*selected_index + issue_count - 1) % issue_count].id;
                const std::string next_id =
                    work_snapshot.issues[(*selected_index + 1) % issue_count].id;

                Element previous_button =
                    build_toolbar_button("Prev", palette, false, false, false, 22.0f, 5.0f, 11.0f);
                previous_button.on_click(
                    [work_controller, project_id = active_project.id, previous_id, &ui]() {
                        work_controller->select_issue(project_id, previous_id);
                        ui.request_repaint();
                    });
                preview_actions.child(previous_button);

                Element next_button =
                    build_toolbar_button("Next", palette, false, false, false, 22.0f, 5.0f, 11.0f);
                next_button.on_click(
                    [work_controller, project_id = active_project.id, next_id, &ui]() {
                        work_controller->select_issue(project_id, next_id);
                        ui.request_repaint();
                    });
                preview_actions.child(next_button);
            }

            Element clear_button =
                build_toolbar_button("Close", palette, false, false, false, 22.0f, 5.0f, 11.0f);
            clear_button.on_click([work_controller, project_id = active_project.id, &ui]() {
                work_controller->select_issue(project_id, std::nullopt);
                ui.request_repaint();
            });
            preview_actions.child(clear_button);

            preview_bar.child(preview_actions);
            editor_card.child(preview_bar);
            editor_card.child(div()
                                  .full_width()
                                  .h(px(1.0f))
                                  .bg(to_bamboo_color(palette.border_soft))
                                  .shrink(0.0f));
        }
    }

    // ── Seamless draft body input ───────────────────────────────────────────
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
    editor_props.radius = 0.0f;
    editor_props.border_width = 0.0f;
    editor_props.border_color = TextUtils::format_hex_rgb(palette.bg.rgb);
    editor_props.background = TextUtils::format_hex_rgb(palette.bg.rgb);
    editor_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    editor_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    editor_props.disabled = work_snapshot.reviewing;

    Element editor_field = multilineinput::build(editor_props);
    editor_field.full_width().grow(1.0f);
    editor_field.on_text_change(
        [work_controller, active_project, &ui](const std::string& updated_text) {
            work_controller->set_draft_text(active_project, updated_text);
            ui.request_repaint();
        });
    editor_card.child(editor_field);

    return editor_card;
}

}  // namespace

WorkView::WorkView(AppState& app_state) : app_state_(app_state) {}

bool WorkView::resolve_is_latex_project(const Project& project) {
    const std::string project_path = project.path.value_or("");
    if (cached_project_id_ == project.id && cached_project_path_ == project_path) {
        return cached_is_latex_project_;
    }
    cached_project_id_ = project.id;
    cached_project_path_ = project_path;
    cached_is_latex_project_ =
        !project_path.empty() && project_fs::is_latex_project(project_path);
    return cached_is_latex_project_;
}

bamboo::Element WorkView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    bool sidebar_collapsed = false;
    std::optional<Project> active_project;
    std::optional<SelectedModelTarget> selected_model;
    std::shared_ptr<WorkController> work_controller;
    std::shared_ptr<DocumentController> document_controller;
    std::shared_ptr<CitationsController> citations_controller;
    std::shared_ptr<LatexController> latex_controller;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        sidebar_collapsed = app_state_.sidebar_collapsed;
        work_controller = app_state_.work_controller;
        document_controller = app_state_.document_controller;
        citations_controller = app_state_.citations_controller;
        latex_controller = app_state_.latex_controller;
        if (const Project* project_pointer = app_state_.selected_project_locked()) {
            active_project = *project_pointer;
        }
        selected_model = resolve_selected_model_locked(app_state_);
    }

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.sidebar));

    if (!active_project.has_value() || !work_controller) {
        Element empty_card = div()
                                 .flex_col()
                                 .items_center()
                                 .justify_center()
                                 .grow(1.0f)
                                 .basis(px(0.0f))
                                 .full_width()
                                 .p_8()
                                 .gap(10.0f)
                                 .rounded(metrics::kRadiusPane)
                                 .border(1.0f, to_bamboo_color(palette.border_soft))
                                 .bg(to_bamboo_color(palette.bg));
        empty_card.child(ui_label(
            "No project selected", 18.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
        empty_card.child(
            text("Choose a project from the sidebar or create one to start drafting and proofreading.")
                .text_size(13.5f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_align(TextAlign::Center)
                .text_wrap(TextWrap::Wrap));
        root.child(div()
                       .flex_col()
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .full_width()
                       .px(8.0f)
                       .pb(8.0f)
                       .child(empty_card));
        return root;
    }

    const bool is_latex_project = resolve_is_latex_project(*active_project);

    work_controller->load_project_draft_if_needed(*active_project);
    WorkDraftSnapshot work_snapshot = work_controller->snapshot(*active_project);

    bool latex_has_editor = false;
    if (is_latex_project && latex_controller != nullptr) {
        const LatexWorkspaceSnapshot latex_snapshot = latex_controller->snapshot();
        latex_has_editor = latex_snapshot.active_tex_file.has_value();

        // Maintain per-file SavedFileFeedback map keyed by relative_path.
        constexpr const char* kLastLatexFeedbackFileKey = "cowriter.work.last_latex_feedback_file";
        const std::string last_file = ui.state().get_string(kLastLatexFeedbackFileKey, "");
        const std::string current_file = latex_snapshot.selected_relative_path.value_or("");
        if (current_file != last_file) {
            if (!last_file.empty()) {
                SavedFileFeedback saved_feedback;
                saved_feedback.issues = work_snapshot.issues;
                saved_feedback.has_reviewed = work_snapshot.has_reviewed;
                saved_feedback.error_message = work_snapshot.error_message;
                saved_feedback.topic = work_snapshot.topic;
                saved_feedback.essay_file = work_snapshot.essay_file;
                saved_feedback.essay_truncated = work_snapshot.essay_truncated;
                saved_feedback.issue_filter = work_snapshot.issue_filter;
                saved_feedback.selected_issue_id = work_snapshot.selected_issue_id;
                latex_controller->save_file_feedback(last_file, std::move(saved_feedback));
            }
            ui.state().set_string(kLastLatexFeedbackFileKey, current_file);
        }
    }

    // Trigger 800 ms auto-save debounce or schedule wakeup for remaining delay.
    if (!is_latex_project && work_snapshot.autosave_pending && work_snapshot.dirty &&
        !work_snapshot.saving) {
        const std::int64_t now_ms = WorkController::current_monotonic_ms();
        const bool started_autosave = work_controller->tick_autosave_async(
            *active_project,
            now_ms,
            make_save_draft_sync_callback(app_state_, active_project->id));
        if (started_autosave) {
            work_snapshot = work_controller->snapshot(*active_project);
            arm_work_poll(ui);
        } else {
            arm_autosave_poll(ui, work_snapshot.autosave_remaining_ms);
        }
    }

    CitationsSnapshot citations_snapshot;
    if (citations_controller != nullptr) {
        citations_snapshot = citations_controller->snapshot(active_project->id);
    }

    if (work_snapshot.saving || work_snapshot.reviewing || citations_snapshot.checking_sources) {
        arm_work_poll(ui);
    }

    // ── Error & status banners ──────────────────────────────────────────────
    if (work_snapshot.error_message.has_value() && !work_snapshot.error_message->empty()) {
        Element error_banner = div()
                                   .flex()
                                   .items_center()
                                   .justify_between()
                                   .gap(12.0f)
                                   .full_width()
                                   .px(14.0f)
                                   .py(8.0f)
                                   .rounded(metrics::kRadiusMd)
                                   .shrink(0.0f)
                                   .bg(to_bamboo_color(palette.danger_surface))
                                   .border(1.0f, to_bamboo_color(palette.danger_border));
        error_banner.child(text(*work_snapshot.error_message)
                               .text_size(12.0f)
                               .text_color(to_bamboo_color(palette.danger))
                               .text_wrap(TextWrap::Wrap)
                               .grow(1.0f));
        Element dismiss_error_button =
            build_toolbar_button("Dismiss", palette, false, false, false, 24.0f, 6.0f, 11.5f);
        dismiss_error_button.on_click([work_controller, &ui]() {
            work_controller->clear_messages();
            ui.request_repaint();
        });
        error_banner.child(dismiss_error_button);
        root.child(div().full_width().px(8.0f).pb(6.0f).shrink(0.0f).child(error_banner));
    } else if (work_snapshot.status_message.has_value() && !work_snapshot.status_message->empty()) {
        Element status_banner = div()
                                    .flex()
                                    .items_center()
                                    .justify_between()
                                    .gap(12.0f)
                                    .full_width()
                                    .px(14.0f)
                                    .py(7.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .shrink(0.0f)
                                    .bg(to_bamboo_color(palette.elevated))
                                    .border(1.0f, to_bamboo_color(palette.border_soft));
        status_banner.child(text(*work_snapshot.status_message)
                                .text_size(12.0f)
                                .text_color(to_bamboo_color(palette.text_2))
                                .grow(1.0f));
        Element dismiss_status_button =
            build_toolbar_button("Dismiss", palette, false, false, false, 24.0f, 6.0f, 11.5f);
        dismiss_status_button.on_click([work_controller, &ui]() {
            work_controller->clear_messages();
            ui.request_repaint();
        });
        status_banner.child(dismiss_status_button);
        root.child(div().full_width().px(8.0f).pb(6.0f).shrink(0.0f).child(status_banner));
    }

    // ── Responsive Editor card + fixed 320px Feedback sidebar ───────────────
    const float available_width = compute_available_content_width(ui, sidebar_collapsed);
    const bool side_by_side = available_width >= kWorkLayoutConfig.side_by_side_min_width;
    const bool has_editor = is_latex_project ? latex_has_editor : true;

    auto render_primary_editor = [&](bool wide_layout) -> Element {
        if (is_latex_project) {
            LatexView latex_view(app_state_);
            Element latex_container = div()
                                          .flex_col()
                                          .grow(1.0f)
                                          .basis(px(0.0f))
                                          .min_w(px(0.0f))
                                          .min_h(px(0.0f));
            if (wide_layout) {
                latex_container.h(pct(100.0f));
            } else {
                latex_container.full_width().min_h(px(kWorkEditorConfig.min_height_stacked));
            }
            latex_container.child(latex_view.render(ui));
            return latex_container;
        }
        return build_editor_pane(
            ui,
            app_state_,
            work_controller,
            *active_project,
            work_snapshot,
            selected_model,
            palette,
            wide_layout);
    };

    if (side_by_side) {
        Element split_row = div()
                                .flex()
                                .grow(1.0f)
                                .basis(px(0.0f))
                                .full_width()
                                .pl(kWorkLayoutConfig.pane_gap)
                                .pb(kWorkLayoutConfig.pane_gap);
        split_row.child(render_primary_editor(true));

        split_row.child(build_feedback_pane(
            ui,
            app_state_,
            work_controller,
            document_controller,
            citations_controller,
            latex_controller,
            citations_snapshot,
            *active_project,
            work_snapshot,
            selected_model,
            palette,
            true,
            is_latex_project,
            has_editor));
        root.child(split_row);
    } else {
        Element stacked_column = div()
                                     .flex_col()
                                     .grow(1.0f)
                                     .basis(px(0.0f))
                                     .full_width()
                                     .px(kWorkLayoutConfig.pane_gap)
                                     .pb(kWorkLayoutConfig.pane_gap)
                                     .gap(kWorkLayoutConfig.pane_gap);
        stacked_column.child(render_primary_editor(false));
        stacked_column.child(build_feedback_pane(
            ui,
            app_state_,
            work_controller,
            document_controller,
            citations_controller,
            latex_controller,
            citations_snapshot,
            *active_project,
            work_snapshot,
            selected_model,
            palette,
            false,
            is_latex_project,
            has_editor));
        root.child(stacked_column);
    }

    return root;
}

}  // namespace cowriter::ui
