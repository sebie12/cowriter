#include "ui/instructions_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct InstructionsLayoutConfig {
    float max_content_width = 780.0f;
    float header_padding_x = 24.0f;
    float header_padding_y = 14.0f;
    float content_padding_x = 24.0f;
    float content_padding_y = 20.0f;
    float section_gap = 18.0f;
    float card_padding = 18.0f;
    float card_gap = 12.0f;
    float pill_height = 30.0f;
    float pill_padding_x = 12.0f;
    float action_button_height = 34.0f;
    float action_button_padding_x = 14.0f;
    float compact_button_height = 30.0f;
    float compact_button_padding_x = 11.0f;
    float topic_input_height = 36.0f;
    float additional_instructions_height = 108.0f;
    float prompt_override_height = 132.0f;
    float memory_content_height = 96.0f;
    float min_multiline_height = 72.0f;
    float poll_interval_seconds = 0.05f;
};

struct InstructionsTypographyConfig {
    float page_title_size = 19.0f;
    float section_title_size = 15.5f;
    float field_label_size = 12.5f;
    float body_size = 13.5f;
    float subtitle_size = 12.5f;
    float hint_size = 12.0f;
    float badge_size = 11.5f;
    float input_size = 13.5f;
    float prompt_input_size = 12.5f;
    float body_line_height = 1.45f;
};

inline constexpr InstructionsLayoutConfig kLayout{};
inline constexpr InstructionsTypographyConfig kTypography{};

std::string format_hex_color(RgbHex color_value) {
    char hex_buffer[16];
    std::snprintf(hex_buffer, sizeof(hex_buffer), "#%06x", color_value.rgb & 0xFFFFFFu);
    return std::string(hex_buffer);
}

std::string trim_whitespace(std::string_view text) {
    std::size_t start_offset = 0;
    while (start_offset < text.size() &&
           (text[start_offset] == ' ' || text[start_offset] == '\t' ||
            text[start_offset] == '\n' || text[start_offset] == '\r')) {
        ++start_offset;
    }
    std::size_t end_offset = text.size();
    while (end_offset > start_offset &&
           (text[end_offset - 1] == ' ' || text[end_offset - 1] == '\t' ||
            text[end_offset - 1] == '\n' || text[end_offset - 1] == '\r')) {
        --end_offset;
    }
    return std::string(text.substr(start_offset, end_offset - start_offset));
}

void arm_controller_poll(bamboo::Ui& ui, const std::string& poll_key) {
    if (ui.state().get_bool(poll_key, false)) {
        return;
    }
    ui.state().set_bool(poll_key, true);
    const std::uint64_t timer_id =
        ui.schedule_after(kLayout.poll_interval_seconds, [&ui, poll_key]() {
            ui.state().set_bool(poll_key, false);
            ui.request_repaint();
        });
    if (timer_id == 0) {
        ui.state().set_bool(poll_key, false);
    }
}

void sync_controller_polling(
    bamboo::Ui& ui,
    const InstructionsController& controller,
    const std::string& poll_key,
    const std::string& version_key) {
    const int current_version = static_cast<int>(controller.state_version() & 0x7FFFFFFFu);
    const int painted_version = ui.state().get_int(version_key, -1);
    if (controller.has_active_jobs() || current_version != painted_version) {
        ui.state().set_int(version_key, current_version);
        if (controller.has_active_jobs()) {
            arm_controller_poll(ui, poll_key);
        }
    }
}

enum class ActionButtonKind {
    Primary,
    Secondary,
    Danger,
    PillSelected,
    PillUnselected,
};

bamboo::Element build_styled_button(
    const std::string& label,
    const Palette& palette,
    ActionButtonKind kind,
    bool compact,
    bool disabled) {
    using namespace bamboo;

    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = compact ? kTypography.field_label_size : kTypography.body_size - 0.5f;
    button_props.weight =
        (kind == ActionButtonKind::Primary || kind == ActionButtonKind::PillSelected) ? "semibold"
                                                                                      : "medium";
    button_props.fit_content = true;
    button_props.height = (kind == ActionButtonKind::PillSelected ||
                           kind == ActionButtonKind::PillUnselected)
                              ? kLayout.pill_height
                              : (compact ? kLayout.compact_button_height
                                         : kLayout.action_button_height);
    button_props.padding_x = (kind == ActionButtonKind::PillSelected ||
                              kind == ActionButtonKind::PillUnselected)
                                 ? kLayout.pill_padding_x
                                 : (compact ? kLayout.compact_button_padding_x
                                            : kLayout.action_button_padding_x);
    button_props.radius = (kind == ActionButtonKind::PillSelected ||
                           kind == ActionButtonKind::PillUnselected)
                              ? 999.0f
                              : metrics::kRadiusControl;
    button_props.border = (kind != ActionButtonKind::Primary);
    button_props.border_width = 1.0f;

    if (disabled) {
        button_props.background = format_hex_color(palette.elevated);
        button_props.border_color = format_hex_color(palette.border_soft);
        button_props.text_color = format_hex_color(palette.text_3);
        button_props.hover = false;
    } else if (kind == ActionButtonKind::Primary) {
        button_props.background = format_hex_color(palette.accent);
        button_props.text_color = format_hex_color(palette.accent_ink);
        button_props.hover_background = format_hex_color(palette.focus);
    } else if (kind == ActionButtonKind::Danger) {
        button_props.background = format_hex_color(palette.danger_surface);
        button_props.border_color = format_hex_color(palette.danger_border);
        button_props.text_color = format_hex_color(palette.danger);
        button_props.hover_background = format_hex_color(palette.danger_border);
    } else if (kind == ActionButtonKind::PillSelected) {
        button_props.background = format_hex_color(palette.active);
        button_props.border_color = format_hex_color(palette.accent);
        button_props.text_color = format_hex_color(palette.text);
        button_props.hover_background = format_hex_color(palette.hover);
    } else if (kind == ActionButtonKind::PillUnselected) {
        button_props.background = format_hex_color(palette.bg);
        button_props.border_color = format_hex_color(palette.border_soft);
        button_props.text_color = format_hex_color(palette.text_2);
        button_props.hover_background = format_hex_color(palette.hover);
        button_props.hover_text_color = format_hex_color(palette.text);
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

bamboo::Element build_empty_project_state(
    const char* svg_markup,
    const std::string& heading,
    const std::string& description,
    const Palette& palette) {
    using namespace bamboo;

    Element wrapper = div()
                          .flex_col()
                          .items_center()
                          .justify_center()
                          .size_full()
                          .p_8()
                          .bg(to_bamboo_color(palette.bg));

    Element card = div()
                       .flex_col()
                       .items_center()
                       .gap(10.0f)
                       .max_w(px(420.0f))
                       .p(24.0f)
                       .rounded(metrics::kRadiusCard)
                       .bg(to_bamboo_color(palette.elevated))
                       .border(1.0f, to_bamboo_color(palette.border_soft));

    Element badge = div()
                        .size(px(40.0f), px(40.0f))
                        .rounded(metrics::kRadiusMd)
                        .bg(to_bamboo_color(palette.accent_surface()))
                        .border(1.0f, to_bamboo_color(palette.border_soft))
                        .flex()
                        .items_center()
                        .justify_center();
    badge.child(svg_icon(svg_markup, 18.0f, to_bamboo_color(palette.accent)));
    card.child(badge);

    card.child(ui_label(heading, 17.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    card.child(text(description)
                   .text_size(kTypography.body_size)
                   .leading(kTypography.body_line_height)
                   .text_color(to_bamboo_color(palette.text_3))
                   .text_wrap(TextWrap::Wrap)
                   .text_selectable(false));

    wrapper.child(card);
    return wrapper;
}

bamboo::Element build_feedback_banner(
    const std::string& message,
    bool is_error,
    const Palette& palette,
    std::function<void()> on_dismiss) {
    using namespace bamboo;

    Element banner =
        div()
            .flex()
            .items_center()
            .justify_between()
            .gap(12.0f)
            .full_width()
            .px(14.0f)
            .py(10.0f)
            .rounded(metrics::kRadiusMd)
            .bg(to_bamboo_color(is_error ? palette.danger_surface : palette.elevated))
            .border(1.0f,
                    to_bamboo_color(is_error ? palette.danger_border : palette.status_completed));

    banner.child(text(message)
                     .text_size(kTypography.body_size - 0.5f)
                     .text_color(to_bamboo_color(is_error ? palette.danger : palette.text))
                     .text_wrap(TextWrap::Wrap)
                     .grow(1.0f));

    if (on_dismiss) {
        Element dismiss_button = build_styled_button(
            "Dismiss",
            palette,
            is_error ? ActionButtonKind::Danger : ActionButtonKind::Secondary,
            true,
            false);
        dismiss_button.on_click(std::move(on_dismiss));
        banner.child(dismiss_button);
    }
    return banner;
}

bamboo::Element build_character_counter(
    std::size_t current_length,
    std::size_t max_length,
    const Palette& palette) {
    using namespace bamboo;

    const bool over_limit = current_length > max_length;
    std::string label_text;
    if (over_limit) {
        const std::size_t excess_count = current_length - max_length;
        label_text = std::to_string(excess_count) +
                     (excess_count == 1 ? " character over " : " characters over ") +
                     std::to_string(max_length) + " limit";
    } else {
        label_text = std::to_string(current_length) + " / " + std::to_string(max_length);
    }

    return ui_label(
        label_text,
        kTypography.badge_size,
        to_bamboo_color(over_limit ? palette.status_failed : palette.text_3),
        over_limit ? FontWeight::SemiBold : FontWeight::Regular);
}

bamboo::Element build_option_selector_group(
    const std::string& field_label,
    std::span<const WritingOption> options,
    const std::string& selected_value,
    const Palette& palette,
    bool disabled,
    const std::function<void(const std::string&)>& on_select) {
    using namespace bamboo;

    Element group = div().flex_col().gap(8.0f).full_width();
    group.child(ui_label(
        field_label, kTypography.field_label_size, to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));

    Element pills_row = div().flex().wrap().items_center().gap(6.0f).full_width();
    std::string selected_hint;

    for (const WritingOption& option : options) {
        const bool is_selected = (selected_value == option.value);
        if (is_selected) {
            selected_hint = option.hint;
        }
        Element pill_button = build_styled_button(
            option.label,
            palette,
            is_selected ? ActionButtonKind::PillSelected : ActionButtonKind::PillUnselected,
            true,
            disabled);
        if (!disabled) {
            const std::string option_value(option.value);
            pill_button.on_click([on_select, option_value]() { on_select(option_value); });
        }
        pills_row.child(pill_button);
    }

    group.child(pills_row);
    if (!selected_hint.empty()) {
        group.child(text(selected_hint)
                        .text_size(kTypography.hint_size)
                        .text_color(to_bamboo_color(palette.text_3))
                        .text_wrap(TextWrap::Wrap)
                        .text_selectable(false));
    }
    return group;
}

std::string build_memories_summary(const std::vector<Memory>& memories) {
    const std::size_t total_count = memories.size();
    if (total_count == 0) {
        return "No memories saved yet";
    }
    std::size_t visible_count = 0;
    for (const auto& memory : memories) {
        if (!memory.hidden) {
            ++visible_count;
        }
    }
    const std::string noun = (total_count == 1) ? "memory" : "memories";
    if (visible_count < total_count) {
        return std::to_string(total_count) + " " + noun + " · " + std::to_string(visible_count) +
               " visible to the model";
    }
    return std::to_string(total_count) + " " + noun;
}

std::string build_missing_tools_message(const std::vector<std::string>& missing_tools) {
    std::string joined_phrases;
    for (std::size_t index = 0; index < missing_tools.size(); ++index) {
        if (index > 0) {
            joined_phrases += ", ";
        }
        joined_phrases += std::string(prompt_tool_phrase(missing_tools[index]));
        joined_phrases += " (";
        joined_phrases += missing_tools[index];
        joined_phrases += ")";
    }
    return "This override no longer mentions expected chat tools: " + joined_phrases +
           ". The assistant may stop using them.";
}

}  // namespace

InstructionsView::InstructionsView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element InstructionsView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    std::optional<Project> selected_project;
    std::shared_ptr<InstructionsController> controller;
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        controller = app_state_.instructions_controller;
        if (const Project* project_pointer = app_state_.selected_project_locked()) {
            selected_project = *project_pointer;
        }
    }

    if (!selected_project.has_value() || !controller) {
        return build_empty_project_state(
            icons::kBrief,
            "No project selected",
            "Choose a project from the sidebar to customize its writing context and prompt instructions.",
            palette);
    }

    const Project project = *selected_project;
    controller->initialize_draft_if_needed(project);

    constexpr const char* kInstructionsPollKey = "cowriter.instructions.poll_armed";
    constexpr const char* kInstructionsVersionKey = "cowriter.instructions.state_version";

    if (!controller->has_attempted_prompt_sections()) {
        controller->load_prompt_sections_async();
        arm_controller_poll(ui, kInstructionsPollKey);
    }

    sync_controller_polling(ui, *controller, kInstructionsPollKey, kInstructionsVersionKey);

    const InstructionsSnapshot view_snapshot = controller->snapshot(project);
    const std::optional<std::string> validation_error = controller->validate_draft(project);
    const bool controls_disabled = view_snapshot.saving;

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.bg));

    // ── Header ──────────────────────────────────────────────────────────────
    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .px(kLayout.header_padding_x)
                         .py(kLayout.header_padding_y)
                         .shrink(0.0f)
                         .bg(to_bamboo_color(palette.elevated));

    Element header_title = div().flex_col().gap(2.0f);
    header_title.child(ui_label(
        "Instructions", kTypography.page_title_size, to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    header_title.child(ui_label(
        "Configure writing context and chat system prompt overrides for " + project.title + ".",
        kTypography.subtitle_size,
        to_bamboo_color(palette.text_3)));
    header.child(header_title);

    Element reload_sections_button = build_styled_button(
        view_snapshot.loading ? "Loading..." : "Reload sections",
        palette,
        ActionButtonKind::Secondary,
        true,
        view_snapshot.loading || view_snapshot.saving);
    if (!view_snapshot.loading && !view_snapshot.saving) {
        reload_sections_button.on_click([controller, &ui]() {
            controller->load_prompt_sections_async();
            arm_controller_poll(ui, kInstructionsPollKey);
            ui.request_repaint();
        });
    }
    header.child(reload_sections_button);
    root.child(header);
    root.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // ── Scrollable content ──────────────────────────────────────────────────
    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.axis = ScrollAxis::Vertical;
    scroll_options.mode = ScrollbarMode::Auto;

    Element viewport = div()
                           .flex_col()
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .full_width()
                           .scroll_enabled(true)
                           .scroll_options(scroll_options)
                           .scroll_key("cowriter_instructions_scroll_" + project.id);

    Element content = div()
                          .flex_col()
                          .full_width()
                          .max_w(px(kLayout.max_content_width))
                          .margin_auto_x()
                          .px(kLayout.content_padding_x)
                          .py(kLayout.content_padding_y)
                          .gap(kLayout.section_gap);

    // ── Unsaved changes banner ──────────────────────────────────────────────
    if (view_snapshot.has_unsaved_changes) {
        const bool can_save = !view_snapshot.saving && !validation_error.has_value();
        Element unsaved_banner =
            div()
                .flex()
                .wrap()
                .items_center()
                .justify_between()
                .gap(12.0f)
                .full_width()
                .px(14.0f)
                .py(11.0f)
                .rounded(metrics::kRadiusMd)
                .bg(to_bamboo_color(palette.warning_surface()))
                .border(1.0f, to_bamboo_color(palette.warning_border()));

        Element banner_label_group = div().flex().items_center().gap(8.0f).grow(1.0f);
        banner_label_group.child(div()
                                     .size(px(8.0f), px(8.0f))
                                     .rounded_full()
                                     .bg(to_bamboo_color(palette.status_warning))
                                     .shrink(0.0f));
        banner_label_group.child(text(
            validation_error.has_value()
                ? *validation_error
                : "You have unsaved changes to this project's instructions.")
                                     .text_size(kTypography.body_size - 0.5f)
                                     .font_weight(FontWeight::Medium)
                                     .text_color(to_bamboo_color(
                                         validation_error.has_value() ? palette.status_failed
                                                                      : palette.status_warning))
                                     .text_wrap(TextWrap::Wrap)
                                     .text_selectable(false));
        unsaved_banner.child(banner_label_group);

        Element banner_actions = div().flex().items_center().gap(8.0f).shrink(0.0f);
        Element discard_button = build_styled_button(
            "Discard", palette, ActionButtonKind::Secondary, true, view_snapshot.saving);
        if (!view_snapshot.saving) {
            discard_button.on_click([controller, project_id = project.id, &ui]() {
                controller->discard_draft(project_id);
                ui.request_repaint();
            });
        }
        banner_actions.child(discard_button);

        Element save_button = build_styled_button(
            view_snapshot.saving ? "Saving..." : "Save",
            palette,
            ActionButtonKind::Primary,
            true,
            !can_save);
        if (can_save) {
            AppState& state_reference = app_state_;
            save_button.on_click([controller, project, &state_reference, &ui]() {
                controller->save_instructions_async(
                    project, [&state_reference](const ApiResult<Project>& save_result) {
                        if (!save_result.ok()) {
                            return;
                        }
                        std::lock_guard<std::mutex> lock(state_reference.mu);
                        for (auto& existing_project : state_reference.projects) {
                            if (existing_project.id == save_result.value->id) {
                                existing_project = *save_result.value;
                                return;
                            }
                        }
                        state_reference.projects.push_back(*save_result.value);
                    });
                arm_controller_poll(ui, kInstructionsPollKey);
                ui.request_repaint();
            });
        }
        banner_actions.child(save_button);

        unsaved_banner.child(banner_actions);
        content.child(unsaved_banner);
    }

    // ── Feedback banners ────────────────────────────────────────────────────
    if (view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) {
        content.child(build_feedback_banner(
            *view_snapshot.error_message, true, palette, [controller, &ui]() {
                controller->clear_feedback();
                ui.request_repaint();
            }));
    }
    if (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty()) {
        content.child(build_feedback_banner(
            *view_snapshot.status_message, false, palette, [controller, &ui]() {
                controller->clear_feedback();
                ui.request_repaint();
            }));
    }

    // ── Writing Context section ─────────────────────────────────────────────
    Element writing_context_card = div()
                                       .flex_col()
                                       .full_width()
                                       .p(kLayout.card_padding)
                                       .gap(16.0f)
                                       .rounded(metrics::kRadiusCard)
                                       .bg(to_bamboo_color(palette.elevated))
                                       .border(1.0f, to_bamboo_color(palette.border_soft));

    Element context_header = div().flex_col().gap(3.0f);
    context_header.child(ui_label(
        "Writing Context", kTypography.section_title_size, to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    context_header.child(ui_label(
        "How the chat assistant and proofreader should write for this project.",
        kTypography.subtitle_size,
        to_bamboo_color(palette.text_3)));
    writing_context_card.child(context_header);

    writing_context_card.child(build_option_selector_group(
        "Tone",
        kWritingOptionCatalog.tones,
        view_snapshot.settings.tone,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_tone) {
            controller->set_tone(project, next_tone);
            ui.request_repaint();
        }));

    writing_context_card.child(build_option_selector_group(
        "Writing style",
        kWritingOptionCatalog.writing_styles,
        view_snapshot.settings.writing_style,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_style) {
            controller->set_writing_style(project, next_style);
            ui.request_repaint();
        }));

    writing_context_card.child(build_option_selector_group(
        "Academic level",
        kWritingOptionCatalog.academic_levels,
        view_snapshot.settings.academic_level,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_level) {
            controller->set_academic_level(project, next_level);
            ui.request_repaint();
        }));

    writing_context_card.child(build_option_selector_group(
        "Language",
        kWritingOptionCatalog.languages,
        view_snapshot.settings.language,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_language) {
            controller->set_language(project, next_language);
            ui.request_repaint();
        }));

    writing_context_card.child(build_option_selector_group(
        "Essay type",
        kWritingOptionCatalog.essay_types,
        view_snapshot.settings.essay_type,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_essay_type) {
            controller->set_essay_type(project, next_essay_type);
            ui.request_repaint();
        }));

    // Additional instructions multiline field + counter
    const std::size_t additional_length =
        utf8_codepoint_count(view_snapshot.settings.additional_instructions);
    const bool additional_over_limit =
        additional_length > kInstructionsLimits.max_additional_instructions_length;

    Element additional_group = div().flex_col().gap(6.0f).full_width();
    Element additional_label_row = div().flex().items_center().justify_between().full_width();
    additional_label_row.child(ui_label(
        "Additional instructions",
        kTypography.field_label_size,
        to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    additional_label_row.child(build_character_counter(
        additional_length, kInstructionsLimits.max_additional_instructions_length, palette));
    additional_group.child(additional_label_row);

    multilineinput::MultilineInputProps additional_input_props;
    additional_input_props.name = "cowriter_instructions_additional_" + project.id + "_" +
                                  std::to_string(view_snapshot.draft_revision);
    additional_input_props.value = view_snapshot.settings.additional_instructions;
    additional_input_props.placeholder =
        "Citation expectations, structural preferences, or other writing rules...";
    additional_input_props.size = kTypography.input_size;
    additional_input_props.height = kLayout.additional_instructions_height;
    additional_input_props.min_height = kLayout.min_multiline_height;
    additional_input_props.padding_x = 12.0f;
    additional_input_props.radius = metrics::kRadiusControl;
    additional_input_props.border_width = 1.0f;
    additional_input_props.border_color =
        format_hex_color(additional_over_limit ? palette.status_failed : palette.field_border);
    additional_input_props.background = format_hex_color(palette.field_bg);
    additional_input_props.text_color = format_hex_color(palette.text);
    additional_input_props.placeholder_color = format_hex_color(palette.text_3);
    additional_input_props.disabled = controls_disabled;

    Element additional_input = multilineinput::build(additional_input_props);
    additional_input.full_width();
    additional_input.on_text_change([controller, project, &ui](const std::string& next_text) {
        controller->set_additional_instructions(project, next_text);
        ui.request_repaint();
    });
    additional_group.child(additional_input);
    writing_context_card.child(additional_group);

    content.child(writing_context_card);

    // ── Prompt Overrides section ────────────────────────────────────────────
    Element overrides_header = div().flex_col().gap(3.0f).full_width();
    overrides_header.child(ui_label(
        "Prompt Overrides", kTypography.section_title_size, to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    overrides_header.child(text(
        "Customize individual chat system prompt sections. Leaving a section blank or matching "
        "its default text restores Cowriter's built-in prompt.")
                               .text_size(kTypography.subtitle_size)
                               .leading(kTypography.body_line_height)
                               .text_color(to_bamboo_color(palette.text_3))
                               .text_wrap(TextWrap::Wrap)
                               .text_selectable(false));
    content.child(overrides_header);

    if (view_snapshot.loading && view_snapshot.prompt_sections.empty()) {
        content.child(ui_label(
            "Loading prompt sections...", kTypography.body_size, to_bamboo_color(palette.text_3)));
    } else if (view_snapshot.prompt_sections.empty()) {
        Element empty_sections_card = div()
                                          .flex()
                                          .items_center()
                                          .justify_between()
                                          .gap(12.0f)
                                          .full_width()
                                          .p(kLayout.card_padding)
                                          .rounded(metrics::kRadiusCard)
                                          .bg(to_bamboo_color(palette.elevated))
                                          .border(1.0f, to_bamboo_color(palette.border_soft));
        empty_sections_card.child(ui_label(
            "No prompt sections loaded yet.",
            kTypography.body_size,
            to_bamboo_color(palette.text_3)));
        Element retry_sections_button =
            build_styled_button("Try again", palette, ActionButtonKind::Secondary, true, false);
        retry_sections_button.on_click([controller, &ui]() {
            controller->load_prompt_sections_async();
            arm_controller_poll(ui, kInstructionsPollKey);
            ui.request_repaint();
        });
        empty_sections_card.child(retry_sections_button);
        content.child(empty_sections_card);
    } else {
        for (const PromptSection& prompt_section : view_snapshot.prompt_sections) {
            const auto override_entry = view_snapshot.prompt_overrides.find(prompt_section.key);
            const std::string displayed_text = (override_entry != view_snapshot.prompt_overrides.end())
                                                   ? override_entry->second
                                                   : prompt_section.default_text;
            const std::string trimmed_displayed = trim_whitespace(displayed_text);
            const bool matches_default =
                trimmed_displayed == trim_whitespace(prompt_section.default_text);
            const bool is_customized = !trimmed_displayed.empty() && !matches_default;
            const std::size_t section_length = utf8_codepoint_count(displayed_text);
            const bool section_over_limit =
                section_length > kInstructionsLimits.max_section_length;
            const std::vector<std::string> missing_tools =
                controller->missing_prompt_tools(prompt_section, displayed_text);

            Element section_card = div()
                                       .flex_col()
                                       .full_width()
                                       .p(kLayout.card_padding)
                                       .gap(10.0f)
                                       .rounded(metrics::kRadiusCard)
                                       .bg(to_bamboo_color(palette.elevated))
                                       .border(1.0f, to_bamboo_color(palette.border_soft));

            Element section_top_row =
                div().flex().wrap().items_center().justify_between().gap(8.0f).full_width();

            Element section_identity = div().flex().items_center().gap(8.0f);
            section_identity.child(ui_label(
                prompt_section.label.empty() ? prompt_section.key : prompt_section.label,
                14.0f,
                to_bamboo_color(palette.text),
                FontWeight::SemiBold));

            Element section_badge =
                div()
                    .px(8.0f)
                    .py(2.0f)
                    .rounded_full()
                    .bg(to_bamboo_color(is_customized ? palette.accent_surface() : palette.bg))
                    .border(1.0f,
                            to_bamboo_color(is_customized ? palette.accent : palette.border_soft));
            section_badge.child(ui_label(
                is_customized ? "Custom" : "Default",
                kTypography.badge_size,
                to_bamboo_color(is_customized ? palette.accent : palette.text_3),
                FontWeight::Medium));
            section_identity.child(section_badge);
            section_top_row.child(section_identity);

            Element section_controls = div().flex().items_center().gap(10.0f).shrink(0.0f);
            section_controls.child(build_character_counter(
                section_length, kInstructionsLimits.max_section_length, palette));

            Element reset_button = build_styled_button(
                "Reset to default",
                palette,
                ActionButtonKind::Secondary,
                true,
                controls_disabled || matches_default);
            if (!controls_disabled && !matches_default) {
                const std::string section_key = prompt_section.key;
                reset_button.on_click([controller, project, section_key, &ui]() {
                    controller->reset_prompt_override(project, section_key);
                    ui.request_repaint();
                });
            }
            section_controls.child(reset_button);
            section_top_row.child(section_controls);
            section_card.child(section_top_row);

            if (!prompt_section.description.empty()) {
                section_card.child(text(prompt_section.description)
                                       .text_size(kTypography.hint_size)
                                       .leading(kTypography.body_line_height)
                                       .text_color(to_bamboo_color(palette.text_3))
                                       .text_wrap(TextWrap::Wrap)
                                       .text_selectable(false));
            }

            if (!missing_tools.empty()) {
                Element warning_box = div()
                                          .flex()
                                          .items_start()
                                          .gap(8.0f)
                                          .full_width()
                                          .px(12.0f)
                                          .py(9.0f)
                                          .rounded(metrics::kRadiusMd)
                                          .bg(to_bamboo_color(palette.warning_surface()))
                                          .border(1.0f, to_bamboo_color(palette.warning_border()));
                warning_box.child(
                    svg_icon(icons::kWarning, 15.0f, to_bamboo_color(palette.status_warning)));
                warning_box.child(text(build_missing_tools_message(missing_tools))
                                      .text_size(kTypography.hint_size)
                                      .leading(kTypography.body_line_height)
                                      .font_weight(FontWeight::Medium)
                                      .text_color(to_bamboo_color(palette.status_warning))
                                      .text_wrap(TextWrap::Wrap)
                                      .grow(1.0f)
                                      .text_selectable(false));
                section_card.child(warning_box);
            }

            multilineinput::MultilineInputProps override_input_props;
            override_input_props.name = "cowriter_prompt_override_" + project.id + "_" +
                                        prompt_section.key + "_" +
                                        std::to_string(view_snapshot.draft_revision);
            override_input_props.value = displayed_text;
            override_input_props.placeholder = "Enter custom instructions for this prompt section...";
            override_input_props.size = kTypography.prompt_input_size;
            override_input_props.height = kLayout.prompt_override_height;
            override_input_props.min_height = kLayout.min_multiline_height;
            override_input_props.padding_x = 12.0f;
            override_input_props.radius = metrics::kRadiusControl;
            override_input_props.border_width = 1.0f;
            override_input_props.border_color = format_hex_color(
                section_over_limit ? palette.status_failed : palette.field_border);
            override_input_props.background = format_hex_color(palette.field_bg);
            override_input_props.text_color = format_hex_color(palette.text);
            override_input_props.placeholder_color = format_hex_color(palette.text_3);
            override_input_props.disabled = controls_disabled;

            Element override_input = multilineinput::build(override_input_props);
            override_input.full_width();
            const std::string section_key = prompt_section.key;
            override_input.on_text_change(
                [controller, project, section_key, &ui](const std::string& next_text) {
                    controller->set_prompt_override(project, section_key, next_text);
                    ui.request_repaint();
                });
            section_card.child(override_input);

            content.child(section_card);
        }
    }

    viewport.child(content);
    root.child(viewport);
    return root;
}

MemoriesView::MemoriesView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element MemoriesView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    std::optional<Project> selected_project;
    std::shared_ptr<InstructionsController> controller;
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        controller = app_state_.instructions_controller;
        if (const Project* project_pointer = app_state_.selected_project_locked()) {
            selected_project = *project_pointer;
        }
    }

    if (!selected_project.has_value() || !controller) {
        return build_empty_project_state(
            icons::kNotebook,
            "No project selected",
            "Choose a project from the sidebar to review and manage persistent memories.",
            palette);
    }

    const Project project = *selected_project;
    constexpr const char* kMemoriesPollKey = "cowriter.memories.poll_armed";
    constexpr const char* kMemoriesVersionKey = "cowriter.memories.state_version";

    if (!controller->has_attempted_memories(project.id)) {
        controller->refresh_memories_async(project.id);
        arm_controller_poll(ui, kMemoriesPollKey);
    }

    sync_controller_polling(ui, *controller, kMemoriesPollKey, kMemoriesVersionKey);

    const InstructionsSnapshot view_snapshot = controller->snapshot(project);

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.bg));

    // ── Header ──────────────────────────────────────────────────────────────
    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .px(kLayout.header_padding_x)
                         .py(kLayout.header_padding_y)
                         .shrink(0.0f)
                         .bg(to_bamboo_color(palette.elevated));

    Element title_column = div().flex_col().gap(2.0f);
    title_column.child(ui_label(
        "Memories", kTypography.page_title_size, to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    title_column.child(ui_label(
        build_memories_summary(view_snapshot.memories),
        kTypography.subtitle_size,
        to_bamboo_color(palette.text_3)));
    header.child(title_column);

    Element refresh_button = build_styled_button(
        view_snapshot.loading ? "Refreshing..." : "Refresh",
        palette,
        ActionButtonKind::Secondary,
        true,
        view_snapshot.loading || view_snapshot.saving);
    if (!view_snapshot.loading && !view_snapshot.saving) {
        refresh_button.on_click([controller, project_id = project.id, &ui]() {
            controller->refresh_memories_async(project_id);
            arm_controller_poll(ui, kMemoriesPollKey);
            ui.request_repaint();
        });
    }
    header.child(refresh_button);

    root.child(header);
    root.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // ── Scrollable content ──────────────────────────────────────────────────
    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.axis = ScrollAxis::Vertical;
    scroll_options.mode = ScrollbarMode::Auto;

    Element viewport = div()
                           .flex_col()
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .full_width()
                           .scroll_enabled(true)
                           .scroll_options(scroll_options)
                           .scroll_key("cowriter_memories_scroll_" + project.id);

    Element content = div()
                          .flex_col()
                          .full_width()
                          .max_w(px(kLayout.max_content_width))
                          .margin_auto_x()
                          .px(kLayout.content_padding_x)
                          .py(kLayout.content_padding_y)
                          .gap(kLayout.section_gap);

    // ── Feedback banners ────────────────────────────────────────────────────
    if (view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) {
        content.child(build_feedback_banner(
            *view_snapshot.error_message, true, palette, [controller, &ui]() {
                controller->clear_feedback();
                ui.request_repaint();
            }));
    }
    if (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty()) {
        content.child(build_feedback_banner(
            *view_snapshot.status_message, false, palette, [controller, &ui]() {
                controller->clear_feedback();
                ui.request_repaint();
            }));
    }

    // ── Add Memory form ─────────────────────────────────────────────────────
    const std::string trimmed_topic = trim_whitespace(view_snapshot.new_memory_topic);
    const std::string trimmed_content = trim_whitespace(view_snapshot.new_memory_content);
    const std::size_t topic_length = utf8_codepoint_count(view_snapshot.new_memory_topic);
    const std::size_t content_length = utf8_codepoint_count(view_snapshot.new_memory_content);
    const bool topic_over_limit = topic_length > kInstructionsLimits.max_topic_length;
    const bool content_over_limit = content_length > kInstructionsLimits.max_memory_length;
    const bool can_add_memory = !view_snapshot.saving && !trimmed_topic.empty() &&
                                !trimmed_content.empty() && !topic_over_limit &&
                                !content_over_limit;

    Element add_card = div()
                           .flex_col()
                           .full_width()
                           .p(kLayout.card_padding)
                           .gap(kLayout.card_gap)
                           .rounded(metrics::kRadiusCard)
                           .bg(to_bamboo_color(palette.elevated))
                           .border(1.0f, to_bamboo_color(palette.border_soft));

    add_card.child(ui_label(
        "Add Memory", kTypography.section_title_size, to_bamboo_color(palette.text),
        FontWeight::SemiBold));

    Element topic_group = div().flex_col().gap(6.0f).full_width();
    Element topic_label_row = div().flex().items_center().justify_between().full_width();
    topic_label_row.child(ui_label(
        "Topic", kTypography.field_label_size, to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    topic_label_row.child(
        build_character_counter(topic_length, kInstructionsLimits.max_topic_length, palette));
    topic_group.child(topic_label_row);

    field::InputProps topic_input_props;
    topic_input_props.name = "cowriter_memory_topic_" + project.id + "_" +
                             std::to_string(view_snapshot.memory_form_revision);
    topic_input_props.value = view_snapshot.new_memory_topic;
    topic_input_props.placeholder = "Topic, e.g. essay file";
    topic_input_props.size = kTypography.input_size;
    topic_input_props.height = kLayout.topic_input_height;
    topic_input_props.padding_x = 12.0f;
    topic_input_props.radius = metrics::kRadiusControl;
    topic_input_props.border_width = 1.0f;
    topic_input_props.border_color =
        format_hex_color(topic_over_limit ? palette.status_failed : palette.field_border);
    topic_input_props.background = format_hex_color(palette.field_bg);
    topic_input_props.text_color = format_hex_color(palette.text);
    topic_input_props.placeholder_color = format_hex_color(palette.text_3);
    topic_input_props.disabled = view_snapshot.saving;

    Element topic_input = field::build(topic_input_props);
    topic_input.full_width();
    topic_input.on_text_change([controller, &ui](const std::string& next_topic) {
        controller->set_new_memory_topic(next_topic);
        ui.request_repaint();
    });
    topic_group.child(topic_input);
    add_card.child(topic_group);

    Element content_group = div().flex_col().gap(6.0f).full_width();
    Element content_label_row = div().flex().items_center().justify_between().full_width();
    content_label_row.child(ui_label(
        "Content", kTypography.field_label_size, to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    content_label_row.child(
        build_character_counter(content_length, kInstructionsLimits.max_memory_length, palette));
    content_group.child(content_label_row);

    multilineinput::MultilineInputProps content_input_props;
    content_input_props.name = "cowriter_memory_content_" + project.id + "_" +
                               std::to_string(view_snapshot.memory_form_revision);
    content_input_props.value = view_snapshot.new_memory_content;
    content_input_props.placeholder =
        "What the model should remember, e.g. The essay is main.tex in the project root.";
    content_input_props.size = kTypography.input_size;
    content_input_props.height = kLayout.memory_content_height;
    content_input_props.min_height = kLayout.min_multiline_height;
    content_input_props.padding_x = 12.0f;
    content_input_props.radius = metrics::kRadiusControl;
    content_input_props.border_width = 1.0f;
    content_input_props.border_color =
        format_hex_color(content_over_limit ? palette.status_failed : palette.field_border);
    content_input_props.background = format_hex_color(palette.field_bg);
    content_input_props.text_color = format_hex_color(palette.text);
    content_input_props.placeholder_color = format_hex_color(palette.text_3);
    content_input_props.disabled = view_snapshot.saving;

    Element content_input = multilineinput::build(content_input_props);
    content_input.full_width();
    content_input.on_text_change([controller, &ui](const std::string& next_content) {
        controller->set_new_memory_content(next_content);
        ui.request_repaint();
    });
    content_group.child(content_input);
    add_card.child(content_group);

    Element form_footer = div().flex().items_center().justify_end().full_width();
    Element add_button = build_styled_button(
        view_snapshot.saving ? "Adding..." : "Add Memory",
        palette,
        ActionButtonKind::Primary,
        false,
        !can_add_memory);
    if (can_add_memory) {
        add_button.on_click([controller, project_id = project.id, &ui]() {
            controller->create_memory_async(project_id);
            arm_controller_poll(ui, kMemoriesPollKey);
            ui.request_repaint();
        });
    }
    form_footer.child(add_button);
    add_card.child(form_footer);
    content.child(add_card);

    // ── Memories list / empty state ─────────────────────────────────────────
    if (view_snapshot.loading && view_snapshot.memories.empty()) {
        content.child(ui_label(
            "Loading memories...", kTypography.body_size, to_bamboo_color(palette.text_3)));
    } else if (view_snapshot.memories.empty()) {
        Element empty_card = div()
                                 .flex_col()
                                 .items_center()
                                 .gap(8.0f)
                                 .full_width()
                                 .p(28.0f)
                                 .rounded(metrics::kRadiusCard)
                                 .bg(to_bamboo_color(palette.elevated))
                                 .border(1.0f, to_bamboo_color(palette.border_soft));
        empty_card.child(
            ui_label("No memories yet", 16.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
        empty_card.child(text(
            "As the chat learns lasting facts about this project—such as which file is your "
            "essay—it saves them here and uses them in later chats. You can also add memories "
            "yourself above.")
                             .text_size(kTypography.body_size - 0.5f)
                             .leading(kTypography.body_line_height)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_wrap(TextWrap::Wrap)
                             .text_selectable(false));
        content.child(empty_card);
    } else {
        std::vector<Memory> ordered_memories = view_snapshot.memories;
        std::stable_sort(
            ordered_memories.begin(),
            ordered_memories.end(),
            [](const Memory& first, const Memory& second) {
                return first.updated_at > second.updated_at;
            });

        Element list_column = div().flex_col().gap(10.0f).full_width();
        for (const Memory& memory : ordered_memories) {
            const bool is_hidden = memory.hidden;
            const std::int64_t memory_id = memory.id;

            Element memory_card =
                div()
                    .flex_col()
                    .full_width()
                    .p(15.0f)
                    .gap(8.0f)
                    .rounded(metrics::kRadiusLg)
                    .bg(to_bamboo_color(is_hidden ? palette.bg : palette.elevated))
                    .border(1.0f, to_bamboo_color(is_hidden ? palette.border_soft : palette.border));

            Element top_row =
                div().flex().wrap().items_center().justify_between().gap(8.0f).full_width();

            Element topic_cluster = div().flex().items_center().gap(8.0f).grow(1.0f);
            topic_cluster.child(ui_label(
                memory.topic,
                14.0f,
                to_bamboo_color(is_hidden ? palette.text_3 : palette.text),
                FontWeight::SemiBold));
            if (is_hidden) {
                Element hidden_badge = div()
                                           .px(8.0f)
                                           .py(2.0f)
                                           .rounded_full()
                                           .bg(to_bamboo_color(palette.elevated))
                                           .border(1.0f, to_bamboo_color(palette.border_soft));
                hidden_badge.child(ui_label(
                    "Hidden from model",
                    kTypography.badge_size,
                    to_bamboo_color(palette.text_3),
                    FontWeight::Medium));
                topic_cluster.child(hidden_badge);
            }
            top_row.child(topic_cluster);

            if (!memory.updated_at.empty()) {
                top_row.child(ui_label(
                    format_relative_time(memory.updated_at),
                    kTypography.badge_size,
                    to_bamboo_color(palette.text_3)));
            }
            memory_card.child(top_row);

            memory_card.child(text(memory.content)
                                  .text_size(kTypography.body_size)
                                  .leading(kTypography.body_line_height)
                                  .text_color(to_bamboo_color(
                                      is_hidden ? palette.text_3 : palette.text_2))
                                  .text_wrap(TextWrap::Wrap));

            Element actions_row =
                div().flex().items_center().justify_end().gap(8.0f).pt(4.0f).full_width();

            Element toggle_hidden_button = build_styled_button(
                is_hidden ? "Show" : "Hide",
                palette,
                ActionButtonKind::Secondary,
                true,
                view_snapshot.saving);
            if (!view_snapshot.saving) {
                toggle_hidden_button.on_click(
                    [controller, project_id = project.id, memory_id, &ui]() {
                        controller->toggle_memory_hidden_async(project_id, memory_id);
                        arm_controller_poll(ui, kMemoriesPollKey);
                        ui.request_repaint();
                    });
            }
            actions_row.child(toggle_hidden_button);

            Element delete_button = build_styled_button(
                "Delete", palette, ActionButtonKind::Danger, true, view_snapshot.saving);
            if (!view_snapshot.saving) {
                delete_button.on_click([controller, project_id = project.id, memory_id, &ui]() {
                    controller->delete_memory_async(project_id, memory_id);
                    arm_controller_poll(ui, kMemoriesPollKey);
                    ui.request_repaint();
                });
            }
            actions_row.child(delete_button);

            memory_card.child(actions_row);
            list_column.child(memory_card);
        }
        content.child(list_column);
    }

    viewport.child(content);
    root.child(viewport);
    return root;
}

}  // namespace cowriter::ui
