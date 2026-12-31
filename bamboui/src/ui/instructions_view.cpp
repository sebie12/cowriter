#include "ui/instructions_view.hpp"

#include "core/text_utils.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/checkbox/CheckboxApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>
#include <bamboo/components/select/SelectApi.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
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

struct InstructionsLayoutMetrics {
    float max_content_width = 760.0f;
    float content_padding_x = 18.0f;
    float content_padding_top = 20.0f;
    float content_padding_bottom = 28.0f;
    float section_gap = 20.0f;
    float card_padding = 16.0f;
    float card_radius = 9.0f;
    float card_gap = 13.0f;
    float group_gap = 10.0f;
    float row_gap = 12.0f;
    float field_gap = 7.0f;
    float dropdown_height = 38.0f;
    float footer_padding_x = 18.0f;
    float footer_padding_y = 12.0f;
    float toolbar_padding_x = 18.0f;
    float toolbar_padding_y = 12.0f;
    float filter_width = 280.0f;
    float button_height = 32.0f;
    float button_padding_x = 12.0f;
    float input_height = 36.0f;
    float additional_instructions_height = 112.0f;
    float prompt_override_height = 148.0f;
    float memory_content_height = 96.0f;
    float min_multiline_height = 72.0f;
    float warning_max_width = 620.0f;
    float poll_interval_seconds = 0.05f;
    double character_count_threshold = 0.8;
};

struct InstructionsTypographyMetrics {
    float section_heading = 12.5f;
    float group_heading = 12.0f;
    float field_label = 12.0f;
    float body = 13.0f;
    float subtitle = 11.0f;
    float hint = 12.0f;
    float badge = 11.0f;
    float input = 13.0f;
    float prompt_input = 12.0f;
    float body_line_height = 1.5f;
    float hint_line_height = 1.42f;
};

inline constexpr InstructionsLayoutMetrics kLayout{};
inline constexpr InstructionsTypographyMetrics kTypography{};

inline constexpr const char* kChevronRightSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m6 4 4 4-4 4" stroke="#fff" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kChevronDownSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m4 6 4 4 4-4" stroke="#fff" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kChevronUpDownSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m5.5 6.5 2.5-2.5 2.5 2.5M5.5 9.5 8 12l2.5-2.5" stroke="#fff" stroke-width="1.35" stroke-linecap="round" stroke-linejoin="round"/></svg>)";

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
};

bamboo::Element build_styled_button(
    const std::string& label,
    const Palette& palette,
    ActionButtonKind kind,
    bool disabled) {
    using namespace bamboo;

    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = 12.5f;
    button_props.weight = (kind == ActionButtonKind::Primary) ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = kLayout.button_height;
    button_props.padding_x = kLayout.button_padding_x;
    button_props.radius = metrics::kRadiusControl;
    button_props.border = (kind != ActionButtonKind::Primary);
    button_props.border_width = 1.0f;

    if (disabled) {
        button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border_soft.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        button_props.hover = false;
    } else if (kind == ActionButtonKind::Primary) {
        button_props.background = TextUtils::format_hex_rgb(palette.accent.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.accent_ink.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.focus.rgb);
    } else if (kind == ActionButtonKind::Danger) {
        button_props.background = TextUtils::format_hex_rgb(palette.danger_surface.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.danger_border.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.danger.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.danger_border.rgb);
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

bamboo::Element build_link_button(
    const std::string& label,
    const Palette& palette,
    std::function<void()> on_click) {
    using namespace bamboo;

    Element link_element = div()
                               .flex()
                               .items_center()
                               .px(8.0f)
                               .py(3.0f)
                               .rounded(metrics::kRadiusControl)
                               .shrink(0.0f)
                               .cursor(Cursor::Hand);
    Style hover_style = link_element.style();
    hover_style.bg = to_bamboo_color(palette.accent_surface());
    link_element.hover_style(hover_style);
    link_element.child(ui_label(
        label, 12.5f, to_bamboo_color(palette.accent), FontWeight::SemiBold));
    link_element.on_click(std::move(on_click));
    return link_element;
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
                   .text_size(kTypography.body)
                   .leading(kTypography.body_line_height)
                   .text_color(to_bamboo_color(palette.text_3))
                   .text_wrap(TextWrap::Wrap)
                   .text_selectable(false));

    wrapper.child(card);
    return wrapper;
}

bamboo::Element build_error_box(const std::string& error_text, const Palette& palette) {
    using namespace bamboo;

    Element box = div()
                      .full_width()
                      .px(12.0f)
                      .py(9.0f)
                      .rounded(metrics::kRadiusMd)
                      .bg(to_bamboo_color(palette.danger_surface))
                      .border(1.0f, to_bamboo_color(palette.danger_border));
    box.child(text(error_text)
                  .text_size(12.0f)
                  .leading(1.4f)
                  .text_color(to_bamboo_color(palette.danger))
                  .text_wrap(TextWrap::Wrap)
                  .text_selectable(false));
    return box;
}

bamboo::Element build_accent_badge(
    const std::string& label,
    RgbHex badge_color,
    RgbHex border_color) {
    using namespace bamboo;

    Element badge = div()
                        .px(7.0f)
                        .py(1.5f)
                        .rounded_full()
                        .border(1.0f, to_bamboo_color(border_color))
                        .shrink(0.0f);
    badge.child(ui_label(label, kTypography.badge, to_bamboo_color(badge_color), FontWeight::Medium));
    return badge;
}

std::optional<bamboo::Element> build_near_limit_counter(
    std::string_view field_text,
    std::size_t max_length,
    const Palette& palette) {
    using namespace bamboo;

    const std::size_t current_length = TextUtils::utf8_codepoint_count(field_text);
    const std::size_t threshold_length =
        static_cast<std::size_t>(static_cast<double>(max_length) * kLayout.character_count_threshold);
    if (current_length < threshold_length) {
        return std::nullopt;
    }
    const bool over_limit = current_length > max_length;
    const std::string label_text =
        std::to_string(current_length) + "/" + std::to_string(max_length);
    return ui_label(
        label_text,
        12.0f,
        to_bamboo_color(over_limit ? palette.status_failed : palette.text_3),
        over_limit ? FontWeight::SemiBold : FontWeight::Regular);
}

bamboo::Element build_setting_dropdown(
    bamboo::Ui& ui,
    const std::string& select_name,
    const std::string& field_label,
    std::span<const WritingOption> options,
    const std::string& selected_value,
    const Palette& palette,
    bool disabled,
    const std::function<void(const std::string&)>& on_select) {
    using namespace bamboo;

    std::string displayed_label = selected_value;
    std::string selected_hint;
    std::vector<menu::MenuItem> menu_items;
    menu_items.reserve(options.size());

    for (const WritingOption& option : options) {
        const bool is_selected = (selected_value == option.value);
        if (is_selected) {
            displayed_label = option.label;
            selected_hint = option.hint;
        }
        menu::MenuItem item;
        item.label = option.label;
        item.value = option.value;
        item.enabled = !disabled;
        item.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        item.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
        if (is_selected) {
            item.background = TextUtils::format_hex_rgb(palette.active.rgb);
        }
        menu_items.push_back(std::move(item));
    }

    Element field_column = div().flex_col().gap(kLayout.field_gap).grow(1.0f).basis(px(0.0f));
    field_column.child(ui_label(
        field_label, kTypography.field_label, to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));

    select::SelectProps select_props;
    select_props.name = select_name;
    select_props.value = displayed_label;
    select_props.placeholder = displayed_label;
    select_props.width = 240.0f;
    select_props.height = kLayout.dropdown_height;
    select_props.radius = metrics::kRadiusControl;
    select_props.border_width = 1.0f;
    select_props.border_color = TextUtils::format_hex_rgb(palette.field_border.rgb);
    select_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    select_props.text_color = TextUtils::format_hex_rgb(
        (disabled ? palette.text_3 : palette.text).rgb);
    select_props.text_size = 13.0f;
    select_props.padding_x = 10.0f;
    select_props.chevron = kChevronUpDownSvg;
    select_props.chevron_size = 13.0f;
    select_props.chevron_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    select_props.chevron_padding = 10.0f;
    select_props.menu_offset = 4.0f;
    select_props.selected_background = TextUtils::format_hex_rgb(palette.active.rgb);
    select_props.menu.items = std::move(menu_items);
    select_props.menu.min_width = 224.0f;
    select_props.menu.padding = 4.0f;
    select_props.menu.gap = 2.0f;
    select_props.menu.background = TextUtils::format_hex_rgb(palette.dialog.rgb);
    select_props.menu.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
    select_props.menu.radius = metrics::kRadiusMd;
    select_props.menu.item_height = 32.0f;
    select_props.menu.item_text_size = 13.0f;
    if (!disabled) {
        select_props.on_change = [on_select](std::string next_value) { on_select(next_value); };
    }

    Element select_element = select::build(ui, select_props);
    select_element.full_width();
    if (disabled) {
        select_element.opacity(0.55f);
    } else {
        select_element.cursor(Cursor::Hand);
    }
    field_column.child(select_element);

    if (!selected_hint.empty()) {
        field_column.child(text(selected_hint)
                               .text_size(kTypography.hint)
                               .leading(kTypography.hint_line_height)
                               .text_color(to_bamboo_color(palette.text_3))
                               .text_wrap(TextWrap::Wrap)
                               .text_selectable(false));
    }

    return field_column;
}

std::string build_memories_summary(const std::vector<Memory>& memories) {
    const std::size_t total_count = memories.size();
    if (total_count == 0) {
        return "No memories";
    }
    std::size_t visible_count = 0;
    for (const auto& memory : memories) {
        if (!memory.hidden) {
            ++visible_count;
        }
    }
    const std::string noun = (total_count == 1) ? "memory" : "memories";
    if (visible_count < total_count) {
        return std::to_string(total_count) + " " + noun + " · " +
               std::to_string(visible_count) + " visible to the model";
    }
    return std::to_string(total_count) + " " + noun;
}

std::string build_tools_line(
    const std::vector<std::string>& tools,
    const std::vector<std::string>& missing_tools,
    bool& out_has_warning) {
    const std::vector<std::string>& target_tools =
        missing_tools.empty() ? tools : missing_tools;
    out_has_warning = !missing_tools.empty();
    std::string joined_phrases;
    for (std::size_t index = 0; index < target_tools.size(); ++index) {
        if (index > 0) {
            joined_phrases += ", ";
        }
        joined_phrases += std::string(prompt_tool_phrase(target_tools[index]));
    }
    if (out_has_warning) {
        return "No longer tells the chat how to " + joined_phrases + ".";
    }
    return "Tells the chat how to " + joined_phrases + ".";
}

std::string build_section_preview(std::string_view raw_text) {
    const std::string_view trimmed_text = TextUtils::trim_view(raw_text);
    if (trimmed_text.empty()) {
        return "(empty: the default is used)";
    }
    return TextUtils::collapse_and_truncate_utf8(trimmed_text, 220, "…");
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
    const std::string advanced_open_key = "cowriter.instructions.advanced_open." + project.id;

    const bool advanced_open = ui.state().get_bool(advanced_open_key, false);
    if (advanced_open && !controller->has_attempted_prompt_sections()) {
        controller->load_prompt_sections_async();
        arm_controller_poll(ui, kInstructionsPollKey);
    }

    sync_controller_polling(ui, *controller, kInstructionsPollKey, kInstructionsVersionKey);

    const InstructionsSnapshot view_snapshot = controller->snapshot(project);
    const std::optional<std::string> validation_error = controller->validate_draft(project);
    const bool controls_disabled = view_snapshot.saving;

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.bg));

    // ── Scrollable content column ───────────────────────────────────────────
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
                          .pt(kLayout.content_padding_top)
                          .pb(kLayout.content_padding_bottom)
                          .gap(kLayout.section_gap);

    // ── Writing context card (matches ProjectContextFields.tsx) ─────────────
    Element writing_context_card = div()
                                       .flex_col()
                                       .full_width()
                                       .p(kLayout.card_padding)
                                       .gap(kLayout.card_gap)
                                       .rounded(kLayout.card_radius)
                                       .border(1.0f, to_bamboo_color(palette.border))
                                       .bg(to_bamboo_color(palette.elevated));

    Element context_header = div().flex_col().gap(3.0f);
    context_header.child(ui_label(
        "Writing context",
        kTypography.section_heading,
        to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    context_header.child(ui_label(
        "How the chat and the proofreader should write for this project.",
        kTypography.subtitle,
        to_bamboo_color(palette.text_3)));
    writing_context_card.child(context_header);

    // Voice group
    Element voice_group = div().flex_col().full_width().gap(kLayout.group_gap);
    voice_group.child(ui_label(
        "Voice", kTypography.group_heading, to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    Element voice_row = div().flex().items_start().full_width().gap(kLayout.row_gap);
    voice_row.child(build_setting_dropdown(
        ui,
        "cowriter.instructions.tone." + project.id,
        "Tone",
        kWritingOptionCatalog.tones,
        view_snapshot.settings.tone,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_tone) {
            controller->set_tone(project, next_tone);
            ui.request_repaint();
        }));
    voice_row.child(build_setting_dropdown(
        ui,
        "cowriter.instructions.writing_style." + project.id,
        "Writing style",
        kWritingOptionCatalog.writing_styles,
        view_snapshot.settings.writing_style,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_style) {
            controller->set_writing_style(project, next_style);
            ui.request_repaint();
        }));
    voice_group.child(voice_row);
    writing_context_card.child(voice_group);

    // The essay group
    Element essay_group = div().flex_col().full_width().gap(kLayout.group_gap);
    essay_group.child(ui_label(
        "The essay", kTypography.group_heading, to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    Element essay_row_one = div().flex().items_start().full_width().gap(kLayout.row_gap);
    essay_row_one.child(build_setting_dropdown(
        ui,
        "cowriter.instructions.academic_level." + project.id,
        "Academic level",
        kWritingOptionCatalog.academic_levels,
        view_snapshot.settings.academic_level,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_level) {
            controller->set_academic_level(project, next_level);
            ui.request_repaint();
        }));
    essay_row_one.child(build_setting_dropdown(
        ui,
        "cowriter.instructions.language." + project.id,
        "Language",
        kWritingOptionCatalog.languages,
        view_snapshot.settings.language,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_language) {
            controller->set_language(project, next_language);
            ui.request_repaint();
        }));
    essay_group.child(essay_row_one);

    Element essay_row_two = div().flex().items_start().full_width().gap(kLayout.row_gap);
    essay_row_two.child(build_setting_dropdown(
        ui,
        "cowriter.instructions.essay_type." + project.id,
        "Essay type",
        kWritingOptionCatalog.essay_types,
        view_snapshot.settings.essay_type,
        palette,
        controls_disabled,
        [controller, project, &ui](const std::string& next_essay_type) {
            controller->set_essay_type(project, next_essay_type);
            ui.request_repaint();
        }));
    essay_row_two.child(div().grow(1.0f).basis(px(0.0f)));
    essay_group.child(essay_row_two);
    writing_context_card.child(essay_group);

    // Additional instructions
    const bool additional_over_limit =
        TextUtils::utf8_codepoint_count(view_snapshot.settings.additional_instructions) >
        kInstructionsLimits.max_additional_instructions_length;
    Element additional_group = div().flex_col().full_width().gap(kLayout.field_gap);
    Element additional_label_row =
        div().flex().items_center().justify_between().full_width().gap(12.0f);
    additional_label_row.child(ui_label(
        "Additional instructions",
        kTypography.field_label,
        to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    if (auto counter_element = build_near_limit_counter(
            view_snapshot.settings.additional_instructions,
            kInstructionsLimits.max_additional_instructions_length,
            palette);
        counter_element.has_value()) {
        additional_label_row.child(std::move(*counter_element));
    }
    additional_group.child(additional_label_row);

    multilineinput::MultilineInputProps additional_input_props;
    additional_input_props.name = "cowriter_instructions_additional_" + project.id + "_" +
                                  std::to_string(view_snapshot.draft_revision);
    additional_input_props.value = view_snapshot.settings.additional_instructions;
    additional_input_props.placeholder =
        "Citation expectations, structural preferences, or other writing rules";
    additional_input_props.size = kTypography.input;
    additional_input_props.height = kLayout.additional_instructions_height;
    additional_input_props.min_height = kLayout.min_multiline_height;
    additional_input_props.padding_x = 12.0f;
    additional_input_props.radius = metrics::kRadiusControl;
    additional_input_props.border_width = 1.0f;
    additional_input_props.border_color = TextUtils::format_hex_rgb(
        (additional_over_limit ? palette.status_failed : palette.field_border).rgb);
    additional_input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    additional_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    additional_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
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

    // ── Advanced settings collapsible section ───────────────────────────────
    std::size_t custom_section_count = 0;
    for (const auto& [section_key, override_text] : project.prompt_overrides) {
        (void)section_key;
        if (TextUtils::has_non_whitespace(override_text)) {
            ++custom_section_count;
        }
    }

    Element advanced_section = div().flex_col().full_width().pt(14.0f);
    content.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)));

    Element advanced_toggle = div()
                                  .flex()
                                  .items_center()
                                  .gap(8.0f)
                                  .px(8.0f)
                                  .py(6.0f)
                                  .rounded(metrics::kRadiusMd)
                                  .cursor(Cursor::Hand)
                                  .shrink(0.0f);
    Style toggle_hover_style = advanced_toggle.style();
    toggle_hover_style.bg = to_bamboo_color(palette.hover);
    advanced_toggle.hover_style(toggle_hover_style);
    advanced_toggle.child(svg_icon(
        advanced_open ? kChevronDownSvg : kChevronRightSvg,
        14.0f,
        to_bamboo_color(palette.text_2)));
    advanced_toggle.child(ui_label(
        "Advanced settings", 13.0f, to_bamboo_color(palette.text_2), FontWeight::SemiBold));
    advanced_toggle.child(ui_label(
        "How the chat works", 12.5f, to_bamboo_color(palette.text_3), FontWeight::Regular));
    if (custom_section_count > 0) {
        const std::string badge_label =
            std::to_string(custom_section_count) + " custom " +
            (custom_section_count == 1 ? "section" : "sections");
        advanced_toggle.child(build_accent_badge(
            badge_label, palette.accent, with_alpha(palette.accent, 45)));
    }
    advanced_toggle.on_click([&ui, advanced_open_key, advanced_open, controller]() {
        const bool next_open = !advanced_open;
        ui.state().set_bool(advanced_open_key, next_open);
        if (next_open && !controller->has_attempted_prompt_sections()) {
            controller->load_prompt_sections_async();
            arm_controller_poll(ui, kInstructionsPollKey);
        }
        ui.request_repaint();
    });

    Element toggle_row = div().flex().items_center().full_width();
    toggle_row.child(advanced_toggle);
    advanced_section.child(toggle_row);

    if (advanced_open) {
        Element advanced_panel = div().flex_col().full_width().gap(18.0f).pt(12.0f);

        // Warning callout box
        Element warning_callout = div()
                                      .flex()
                                      .items_start()
                                      .gap(12.0f)
                                      .full_width()
                                      .max_w(px(kLayout.warning_max_width))
                                      .px(14.0f)
                                      .py(12.0f)
                                      .rounded(metrics::kRadiusMd)
                                      .border(1.0f, to_bamboo_color(palette.warning_border()))
                                      .bg(to_bamboo_color(palette.warning_surface()));
        warning_callout.child(
            svg_icon(icons::kWarning, 18.0f, to_bamboo_color(palette.status_warning)));
        Element warning_text_column = div().flex_col().gap(3.0f).grow(1.0f).basis(px(0.0f));
        warning_text_column.child(ui_label(
            "Edit these only if the chat misbehaves",
            13.0f,
            to_bamboo_color(palette.text),
            FontWeight::SemiBold));
        warning_text_column.child(
            text("These instructions tell the chat how to work, section by section. They change "
                 "only the chat; the proofreader doesn't use them. Your title, writing context "
                 "and memories are always added, whatever you write here. Removing what a "
                 "section says about a tool can stop the chat from searching your sources or "
                 "saving memories.")
                .text_size(12.5f)
                .leading(kTypography.body_line_height)
                .text_color(to_bamboo_color(palette.text_2))
                .text_wrap(TextWrap::Wrap)
                .text_selectable(false));
        warning_callout.child(warning_text_column);
        advanced_panel.child(warning_callout);

        if (view_snapshot.loading && view_snapshot.prompt_sections.empty()) {
            advanced_panel.child(ui_label(
                "Loading chat instructions…", kTypography.body, to_bamboo_color(palette.text_3)));
        } else if (view_snapshot.prompt_sections.empty()) {
            Element retry_box = div()
                                    .flex()
                                    .wrap()
                                    .items_center()
                                    .gap(10.0f)
                                    .full_width()
                                    .px(14.0f)
                                    .py(12.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .border(1.0f, to_bamboo_color(palette.danger_border));
            retry_box.child(text("Couldn't load the chat's instructions.")
                                .text_size(13.0f)
                                .text_color(to_bamboo_color(palette.text_2))
                                .grow(1.0f));
            Element retry_button =
                build_styled_button("Try again", palette, ActionButtonKind::Secondary, false);
            retry_button.on_click([controller, &ui]() {
                controller->load_prompt_sections_async();
                arm_controller_poll(ui, kInstructionsPollKey);
                ui.request_repaint();
            });
            retry_box.child(retry_button);
            advanced_panel.child(retry_box);
        } else {
            for (const PromptSection& prompt_section : view_snapshot.prompt_sections) {
                const auto override_entry = view_snapshot.prompt_overrides.find(prompt_section.key);
                const std::string displayed_text =
                    (override_entry != view_snapshot.prompt_overrides.end())
                        ? override_entry->second
                        : prompt_section.default_text;
                const std::string_view trimmed_displayed = TextUtils::trim_view(displayed_text);
                const bool matches_default =
                    trimmed_displayed == TextUtils::trim_view(prompt_section.default_text);
                const bool is_customized = !trimmed_displayed.empty() && !matches_default;
                const bool saved_custom =
                    project.prompt_overrides.find(prompt_section.key) !=
                    project.prompt_overrides.end();
                const bool is_edited_unsaved =
                    (saved_custom && matches_default) || (!saved_custom && is_customized);
                const bool section_over_limit =
                    TextUtils::utf8_codepoint_count(displayed_text) >
                    kInstructionsLimits.max_section_length;
                const std::vector<std::string> missing_tools =
                    controller->missing_prompt_tools(prompt_section, displayed_text);

                const std::string raw_open_key =
                    "cowriter.instructions.raw_open." + project.id + "." + prompt_section.key;
                const bool show_raw = ui.state().get_bool(raw_open_key, false) || is_edited_unsaved;

                Element section_column = div().flex_col().full_width().gap(6.0f);

                // Section header row
                Element section_header =
                    div().flex().items_center().full_width().gap(8.0f).min_h(px(30.0f));
                section_header.child(ui_label(
                    prompt_section.label.empty() ? prompt_section.key : prompt_section.label,
                    12.0f,
                    to_bamboo_color(palette.text),
                    FontWeight::SemiBold));

                if (is_edited_unsaved) {
                    section_header.child(build_accent_badge(
                        "Edited, not saved",
                        palette.status_warning,
                        with_alpha(palette.status_warning, 45)));
                } else if (saved_custom) {
                    section_header.child(build_accent_badge(
                        "Custom", palette.accent, with_alpha(palette.accent, 45)));
                }

                section_header.child(spacer());

                if (auto counter_element = build_near_limit_counter(
                        displayed_text, kInstructionsLimits.max_section_length, palette);
                    counter_element.has_value()) {
                    section_header.child(std::move(*counter_element));
                }

                if (is_customized) {
                    Element reset_button = build_styled_button(
                        "Reset to default",
                        palette,
                        ActionButtonKind::Secondary,
                        controls_disabled);
                    if (!controls_disabled) {
                        const std::string section_key = prompt_section.key;
                        reset_button.on_click([controller, project, section_key, &ui]() {
                            controller->reset_prompt_override(project, section_key);
                            ui.request_repaint();
                        });
                    }
                    section_header.child(reset_button);
                }

                section_column.child(section_header);

                if (show_raw && !prompt_section.description.empty()) {
                    section_column.child(text(prompt_section.description)
                                             .text_size(11.5f)
                                             .leading(kTypography.hint_line_height)
                                             .text_color(to_bamboo_color(palette.text_3))
                                             .text_wrap(TextWrap::Wrap)
                                             .text_selectable(false));
                }

                if (!show_raw) {
                    Element summary_card = div()
                                               .flex_col()
                                               .gap(6.0f)
                                               .full_width()
                                               .max_w(px(kLayout.warning_max_width))
                                               .px(12.0f)
                                               .py(10.0f)
                                               .rounded(metrics::kRadiusMd)
                                               .border(1.0f, to_bamboo_color(palette.border));
                    if (is_customized) {
                        summary_card.child(ui_label(
                            "Uses your own text instead of the default.",
                            12.5f,
                            to_bamboo_color(palette.text_2)));
                    }
                    summary_card.child(text(build_section_preview(displayed_text))
                                           .text_size(12.0f)
                                           .leading(1.45f)
                                           .text_color(to_bamboo_color(palette.text))
                                           .text_wrap(TextWrap::Wrap)
                                           .text_selectable(false));
                    section_column.child(summary_card);
                } else {
                    multilineinput::MultilineInputProps override_input_props;
                    override_input_props.name = "cowriter_prompt_override_" + project.id + "_" +
                                                prompt_section.key + "_" +
                                                std::to_string(view_snapshot.draft_revision);
                    override_input_props.value = displayed_text;
                    override_input_props.placeholder =
                        "Enter custom instructions for this prompt section...";
                    override_input_props.size = kTypography.prompt_input;
                    override_input_props.height = kLayout.prompt_override_height;
                    override_input_props.min_height = kLayout.min_multiline_height;
                    override_input_props.padding_x = 12.0f;
                    override_input_props.radius = metrics::kRadiusControl;
                    override_input_props.border_width = 1.0f;
                    override_input_props.border_color = TextUtils::format_hex_rgb(
                        (section_over_limit ? palette.status_failed : palette.field_border).rgb);
                    override_input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
                    override_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
                    override_input_props.placeholder_color =
                        TextUtils::format_hex_rgb(palette.text_3.rgb);
                    override_input_props.disabled = controls_disabled;

                    Element override_input = multilineinput::build(override_input_props);
                    override_input.full_width();
                    const std::string section_key = prompt_section.key;
                    override_input.on_text_change(
                        [controller, project, section_key, &ui](const std::string& next_text) {
                            controller->set_prompt_override(project, section_key, next_text);
                            ui.request_repaint();
                        });
                    section_column.child(override_input);
                }

                if (!prompt_section.tools.empty() && (show_raw || !missing_tools.empty())) {
                    bool has_warning = false;
                    const std::string tools_copy =
                        build_tools_line(prompt_section.tools, missing_tools, has_warning);
                    section_column.child(
                        text(tools_copy)
                            .text_size(12.0f)
                            .leading(kTypography.hint_line_height)
                            .font_weight(has_warning ? FontWeight::SemiBold : FontWeight::Regular)
                            .text_color(to_bamboo_color(
                                has_warning ? palette.status_warning : palette.text_2))
                            .text_wrap(TextWrap::Wrap)
                            .text_selectable(false));
                }

                if (!show_raw) {
                    Element raw_link_row = div().flex().items_center();
                    raw_link_row.child(build_link_button(
                        "Edit raw text", palette, [&ui, raw_open_key]() {
                            ui.state().set_bool(raw_open_key, true);
                            ui.request_repaint();
                        }));
                    section_column.child(raw_link_row);
                } else if (!is_edited_unsaved) {
                    Element hide_link_row = div().flex().items_center();
                    hide_link_row.child(build_link_button(
                        "Hide raw text", palette, [&ui, raw_open_key]() {
                            ui.state().set_bool(raw_open_key, false);
                            ui.request_repaint();
                        }));
                    section_column.child(hide_link_row);
                }

                advanced_panel.child(section_column);
            }
        }

        advanced_section.child(advanced_panel);
    }

    content.child(advanced_section);
    viewport.child(content);
    root.child(viewport);

    // ── Fixed bottom footer bar (matches instructions.rs) ───────────────────
    root.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    const bool is_dirty = view_snapshot.has_unsaved_changes;
    const bool can_save = is_dirty && !view_snapshot.saving && !validation_error.has_value();

    Element footer = div()
                         .flex()
                         .wrap()
                         .items_center()
                         .justify_end()
                         .full_width()
                         .gap(8.0f)
                         .px(kLayout.footer_padding_x)
                         .py(kLayout.footer_padding_y)
                         .shrink(0.0f);

    Element status_slot = div().flex().items_center().grow(1.0f).basis(px(220.0f));
    if (view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) {
        status_slot.child(build_error_box(*view_snapshot.error_message, palette));
    } else if (validation_error.has_value() && is_dirty) {
        status_slot.child(build_error_box(*validation_error, palette));
    } else if (is_dirty) {
        Element unsaved_indicator = div().flex().items_center().gap(6.0f);
        unsaved_indicator.child(div()
                                      .size(px(7.0f), px(7.0f))
                                      .rounded_full()
                                      .bg(to_bamboo_color(palette.status_warning))
                                      .shrink(0.0f));
        unsaved_indicator.child(ui_label(
            "Unsaved changes",
            13.0f,
            to_bamboo_color(palette.status_warning),
            FontWeight::Medium));
        status_slot.child(unsaved_indicator);
    } else if (view_snapshot.status_message.has_value() && !view_snapshot.status_message->empty()) {
        status_slot.child(text(*view_snapshot.status_message)
                              .text_size(13.0f)
                              .text_color(to_bamboo_color(palette.status_completed))
                              .text_wrap(TextWrap::Wrap)
                              .text_selectable(false));
    }
    footer.child(status_slot);

    Element discard_button = build_styled_button(
        "Discard", palette, ActionButtonKind::Secondary, !is_dirty || view_snapshot.saving);
    if (is_dirty && !view_snapshot.saving) {
        discard_button.on_click([controller, project_id = project.id, &ui]() {
            controller->discard_draft(project_id);
            ui.request_repaint();
        });
    }
    footer.child(discard_button);

    Element save_button = build_styled_button(
        view_snapshot.saving ? "Saving…" : "Save changes",
        palette,
        ActionButtonKind::Primary,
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
    footer.child(save_button);

    root.child(footer);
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
    const std::string filter_state_key = "cowriter.memories.filter." + project.id;
    const std::string creating_state_key = "cowriter.memories.creating." + project.id;
    const std::string confirm_delete_key = "cowriter.memories.confirm_delete." + project.id;
    const std::string editing_id_key = "cowriter.memories.editing_id." + project.id;
    const std::string edit_topic_key = "cowriter.memories.edit_topic." + project.id;
    const std::string edit_content_key = "cowriter.memories.edit_content." + project.id;

    if (!controller->has_attempted_memories(project.id)) {
        controller->refresh_memories_async(project.id);
        arm_controller_poll(ui, kMemoriesPollKey);
    }

    sync_controller_polling(ui, *controller, kMemoriesPollKey, kMemoriesVersionKey);

    const InstructionsSnapshot view_snapshot = controller->snapshot(project);
    const std::string filter_query = ui.state().get_string(filter_state_key, "");
    const bool is_creating = ui.state().get_bool(creating_state_key, false);
    const std::int64_t confirming_delete_id = ui.state().get_int(confirm_delete_key, -1);
    const std::int64_t editing_memory_id = ui.state().get_int(editing_id_key, -1);

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.bg));

    // ── Toolbar (matches memories.rs) ───────────────────────────────────────
    Element toolbar = div()
                          .flex()
                          .wrap()
                          .items_center()
                          .full_width()
                          .gap(16.0f)
                          .px(kLayout.toolbar_padding_x)
                          .py(kLayout.toolbar_padding_y)
                          .shrink(0.0f);

    toolbar.child(ui_label(
        build_memories_summary(view_snapshot.memories),
        12.0f,
        to_bamboo_color(palette.text_3)));

    field::InputProps filter_input_props;
    filter_input_props.name = "cowriter_memories_filter_" + project.id;
    filter_input_props.value = filter_query;
    filter_input_props.placeholder = "Filter memories…";
    filter_input_props.size = 12.5f;
    filter_input_props.height = 30.0f;
    filter_input_props.padding_x = 10.0f;
    filter_input_props.radius = metrics::kRadiusControl;
    filter_input_props.border_width = 1.0f;
    filter_input_props.border_color = TextUtils::format_hex_rgb(palette.field_border.rgb);
    filter_input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    filter_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    filter_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);

    Element filter_container = div().w(px(kLayout.filter_width)).shrink(0.0f);
    Element filter_input = field::build(filter_input_props);
    filter_input.full_width();
    filter_input.on_text_change([&ui, filter_state_key](const std::string& next_query) {
        ui.state().set_string(filter_state_key, next_query);
        ui.request_repaint();
    });
    filter_container.child(filter_input);
    toolbar.child(filter_container);

    toolbar.child(spacer());

    Element new_memory_button =
        build_styled_button("New memory", palette, ActionButtonKind::Primary, is_creating);
    if (!is_creating) {
        new_memory_button.on_click([&ui, creating_state_key]() {
            ui.state().set_bool(creating_state_key, true);
            ui.request_repaint();
        });
    }
    toolbar.child(new_memory_button);

    root.child(toolbar);
    root.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    if (view_snapshot.error_message.has_value() && !view_snapshot.error_message->empty()) {
        Element error_wrapper = div().full_width().px(18.0f).pt(10.0f).shrink(0.0f);
        error_wrapper.child(build_error_box(*view_snapshot.error_message, palette));
        root.child(error_wrapper);
    }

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
                          .px(18.0f)
                          .pt(16.0f)
                          .pb(24.0f)
                          .gap(10.0f);

    // Inline create form (only shown when "New memory" clicked)
    if (is_creating) {
        const std::string trimmed_topic = TextUtils::trim(view_snapshot.new_memory_topic);
        const std::string trimmed_content = TextUtils::trim(view_snapshot.new_memory_content);
        const std::size_t content_length =
            TextUtils::utf8_codepoint_count(view_snapshot.new_memory_content);
        const bool topic_over_limit =
            TextUtils::utf8_codepoint_count(view_snapshot.new_memory_topic) >
            kInstructionsLimits.max_topic_length;
        const bool content_over_limit = content_length > kInstructionsLimits.max_memory_length;
        const bool can_add_memory = !view_snapshot.saving && !trimmed_topic.empty() &&
                                    !trimmed_content.empty() && !topic_over_limit &&
                                    !content_over_limit;

        Element form_card = div()
                                .flex_col()
                                .full_width()
                                .px(14.0f)
                                .py(12.0f)
                                .gap(8.0f)
                                .rounded(metrics::kRadiusLg)
                                .bg(to_bamboo_color(palette.elevated))
                                .border(1.0f, to_bamboo_color(palette.border));

        field::InputProps topic_input_props;
        topic_input_props.name = "cowriter_memory_topic_" + project.id + "_" +
                                 std::to_string(view_snapshot.memory_form_revision);
        topic_input_props.value = view_snapshot.new_memory_topic;
        topic_input_props.placeholder = "Topic, e.g. essay file";
        topic_input_props.size = kTypography.input;
        topic_input_props.height = kLayout.input_height;
        topic_input_props.padding_x = 12.0f;
        topic_input_props.radius = metrics::kRadiusControl;
        topic_input_props.border_width = 1.0f;
        topic_input_props.border_color = TextUtils::format_hex_rgb(
            (topic_over_limit ? palette.status_failed : palette.field_border).rgb);
        topic_input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
        topic_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        topic_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        topic_input_props.disabled = view_snapshot.saving;

        Element topic_input = field::build(topic_input_props);
        topic_input.full_width();
        topic_input.on_text_change([controller, &ui](const std::string& next_topic) {
            controller->set_new_memory_topic(next_topic);
            ui.request_repaint();
        });
        form_card.child(topic_input);

        if (auto topic_counter = build_near_limit_counter(
                view_snapshot.new_memory_topic, kInstructionsLimits.max_topic_length, palette);
            topic_counter.has_value()) {
            form_card.child(std::move(*topic_counter));
        }

        multilineinput::MultilineInputProps content_input_props;
        content_input_props.name = "cowriter_memory_content_" + project.id + "_" +
                                   std::to_string(view_snapshot.memory_form_revision);
        content_input_props.value = view_snapshot.new_memory_content;
        content_input_props.placeholder =
            "What the model should remember, e.g. The essay is main.tex in the project root.";
        content_input_props.size = kTypography.input;
        content_input_props.height = kLayout.memory_content_height;
        content_input_props.min_height = kLayout.min_multiline_height;
        content_input_props.padding_x = 12.0f;
        content_input_props.radius = metrics::kRadiusControl;
        content_input_props.border_width = 1.0f;
        content_input_props.border_color = TextUtils::format_hex_rgb(
            (content_over_limit ? palette.status_failed : palette.field_border).rgb);
        content_input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
        content_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        content_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        content_input_props.disabled = view_snapshot.saving;

        Element content_input = multilineinput::build(content_input_props);
        content_input.full_width();
        content_input.on_text_change([controller, &ui](const std::string& next_content) {
            controller->set_new_memory_content(next_content);
            ui.request_repaint();
        });
        form_card.child(content_input);

        Element form_footer =
            div().flex().wrap().items_center().justify_end().full_width().gap(8.0f);
        form_footer.child(ui_label(
            std::to_string(content_length) + "/" +
                std::to_string(kInstructionsLimits.max_memory_length),
            11.0f,
            to_bamboo_color(content_over_limit ? palette.status_failed : palette.text_3),
            content_over_limit ? FontWeight::SemiBold : FontWeight::Regular));
        form_footer.child(spacer());

        Element cancel_button =
            build_styled_button("Cancel", palette, ActionButtonKind::Secondary, false);
        cancel_button.on_click([&ui, creating_state_key]() {
            ui.state().set_bool(creating_state_key, false);
            ui.request_repaint();
        });
        form_footer.child(cancel_button);

        Element submit_button = build_styled_button(
            view_snapshot.saving ? "Saving…" : "Add memory",
            palette,
            ActionButtonKind::Primary,
            !can_add_memory);
        if (can_add_memory) {
            submit_button.on_click([controller, project_id = project.id, creating_state_key, &ui]() {
                controller->create_memory_async(project_id);
                ui.state().set_bool(creating_state_key, false);
                arm_controller_poll(ui, kMemoriesPollKey);
                ui.request_repaint();
            });
        }
        form_footer.child(submit_button);
        form_card.child(form_footer);

        content.child(form_card);
    }

    // Filter memories by query (case-insensitive substring match on topic/content)
    const std::string_view trimmed_query = TextUtils::trim_view(filter_query);
    std::vector<Memory> visible_memories;
    visible_memories.reserve(view_snapshot.memories.size());
    for (const Memory& memory : view_snapshot.memories) {
        if (trimmed_query.empty() ||
            TextUtils::contains_ignore_case_ascii(memory.topic, trimmed_query) ||
            TextUtils::contains_ignore_case_ascii(memory.content, trimmed_query)) {
            visible_memories.push_back(memory);
        }
    }
    std::stable_sort(
        visible_memories.begin(),
        visible_memories.end(),
        [](const Memory& first, const Memory& second) {
            return first.updated_at > second.updated_at;
        });

    if (view_snapshot.loading && view_snapshot.memories.empty()) {
        content.child(ui_label(
            "Loading memories…", kTypography.body, to_bamboo_color(palette.text_3)));
    } else if (view_snapshot.memories.empty()) {
        if (!is_creating) {
            Element empty_state = div()
                                      .flex_col()
                                      .items_center()
                                      .full_width()
                                      .max_w(px(460.0f))
                                      .margin_auto_x()
                                      .pt(40.0f)
                                      .pb(80.0f)
                                      .gap(6.0f);
            empty_state.child(ui_label(
                "No memories yet",
                17.0f,
                to_bamboo_color(palette.text),
                FontWeight::Medium));
            empty_state.child(
                text("As the chat learns about this project, such as which file is the essay, "
                     "it saves what it found here and uses it in later chats. You can also add "
                     "memories yourself.")
                    .text_size(13.0f)
                    .leading(1.54f)
                    .text_color(to_bamboo_color(palette.text_3))
                    .text_wrap(TextWrap::Wrap)
                    .text_selectable(false));
            content.child(empty_state);
        }
    } else if (visible_memories.empty()) {
        Element no_match = div().flex().justify_center().full_width().py(24.0f);
        no_match.child(ui_label(
            "No memories match “" + filter_query + "”.",
            13.0f,
            to_bamboo_color(palette.text_3)));
        content.child(no_match);
    } else {
        for (const Memory& memory : visible_memories) {
            const bool is_hidden = memory.hidden;
            const std::int64_t memory_id = memory.id;
            const bool is_confirming_delete = (confirming_delete_id == memory_id);
            const bool is_editing = (editing_memory_id == memory_id);

            Element memory_card =
                div()
                    .flex_col()
                    .full_width()
                    .px(14.0f)
                    .py(12.0f)
                    .rounded(metrics::kRadiusLg)
                    .bg(to_bamboo_color(is_hidden ? palette.bg : palette.elevated))
                    .border(1.0f, to_bamboo_color(palette.border_soft));

            if (is_editing) {
                const std::string draft_topic = ui.state().get_string(edit_topic_key, memory.topic);
                const std::string draft_content =
                    ui.state().get_string(edit_content_key, memory.content);
                const std::string trimmed_topic = TextUtils::trim(draft_topic);
                const std::string trimmed_content = TextUtils::trim(draft_content);
                const std::size_t content_length = TextUtils::utf8_codepoint_count(draft_content);
                const bool topic_over_limit =
                    TextUtils::utf8_codepoint_count(draft_topic) >
                    kInstructionsLimits.max_topic_length;
                const bool content_over_limit =
                    content_length > kInstructionsLimits.max_memory_length;
                const bool can_save_edit = !view_snapshot.saving && !trimmed_topic.empty() &&
                                           !trimmed_content.empty() && !topic_over_limit &&
                                           !content_over_limit;

                memory_card.gap(8.0f);

                field::InputProps edit_topic_props;
                edit_topic_props.name =
                    "cowriter_memory_edit_topic_" + project.id + "_" + std::to_string(memory_id);
                edit_topic_props.value = draft_topic;
                edit_topic_props.placeholder = "Topic";
                edit_topic_props.size = kTypography.input;
                edit_topic_props.height = kLayout.input_height;
                edit_topic_props.padding_x = 12.0f;
                edit_topic_props.radius = metrics::kRadiusControl;
                edit_topic_props.border_width = 1.0f;
                edit_topic_props.border_color = TextUtils::format_hex_rgb(
                    (topic_over_limit ? palette.status_failed : palette.field_border).rgb);
                edit_topic_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
                edit_topic_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
                edit_topic_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
                edit_topic_props.disabled = view_snapshot.saving;

                Element edit_topic_input = field::build(edit_topic_props);
                edit_topic_input.full_width();
                edit_topic_input.on_text_change([&ui, edit_topic_key](const std::string& next_topic) {
                    ui.state().set_string(edit_topic_key, next_topic);
                    ui.request_repaint();
                });
                memory_card.child(edit_topic_input);

                if (auto topic_counter = build_near_limit_counter(
                        draft_topic, kInstructionsLimits.max_topic_length, palette);
                    topic_counter.has_value()) {
                    memory_card.child(std::move(*topic_counter));
                }

                multilineinput::MultilineInputProps edit_content_props;
                edit_content_props.name =
                    "cowriter_memory_edit_content_" + project.id + "_" + std::to_string(memory_id);
                edit_content_props.value = draft_content;
                edit_content_props.placeholder = "What the model should remember";
                edit_content_props.size = kTypography.input;
                edit_content_props.height = kLayout.memory_content_height;
                edit_content_props.min_height = kLayout.min_multiline_height;
                edit_content_props.padding_x = 12.0f;
                edit_content_props.radius = metrics::kRadiusControl;
                edit_content_props.border_width = 1.0f;
                edit_content_props.border_color = TextUtils::format_hex_rgb(
                    (content_over_limit ? palette.status_failed : palette.field_border).rgb);
                edit_content_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
                edit_content_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
                edit_content_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
                edit_content_props.disabled = view_snapshot.saving;

                Element edit_content_input = multilineinput::build(edit_content_props);
                edit_content_input.full_width();
                edit_content_input.on_text_change(
                    [&ui, edit_content_key](const std::string& next_content) {
                        ui.state().set_string(edit_content_key, next_content);
                        ui.request_repaint();
                    });
                memory_card.child(edit_content_input);

                Element edit_footer =
                    div().flex().wrap().items_center().justify_end().full_width().gap(8.0f);
                edit_footer.child(ui_label(
                    std::to_string(content_length) + "/" +
                        std::to_string(kInstructionsLimits.max_memory_length),
                    11.0f,
                    to_bamboo_color(content_over_limit ? palette.status_failed : palette.text_3),
                    content_over_limit ? FontWeight::SemiBold : FontWeight::Regular));
                edit_footer.child(spacer());

                Element cancel_edit_button =
                    build_styled_button("Cancel", palette, ActionButtonKind::Secondary, false);
                cancel_edit_button.on_click([&ui, editing_id_key, edit_topic_key, edit_content_key]() {
                    ui.state().set_int(editing_id_key, -1);
                    ui.state().erase(edit_topic_key);
                    ui.state().erase(edit_content_key);
                    ui.request_repaint();
                });
                edit_footer.child(cancel_edit_button);

                Element save_edit_button = build_styled_button(
                    view_snapshot.saving ? "Saving\xE2\x80\xA6" : "Save",
                    palette,
                    ActionButtonKind::Primary,
                    !can_save_edit);
                if (can_save_edit) {
                    save_edit_button.on_click([controller,
                                               project_id = project.id,
                                               memory_id,
                                               draft_topic,
                                               draft_content,
                                               editing_id_key,
                                               edit_topic_key,
                                               edit_content_key,
                                               &ui]() {
                        controller->update_memory_async(
                            project_id, memory_id, draft_topic, draft_content);
                        ui.state().set_int(editing_id_key, -1);
                        ui.state().erase(edit_topic_key);
                        ui.state().erase(edit_content_key);
                        arm_controller_poll(ui, kMemoriesPollKey);
                        ui.request_repaint();
                    });
                }
                edit_footer.child(save_edit_button);
                memory_card.child(edit_footer);
                content.child(memory_card);
                continue;
            }

            // Top row: topic + optional hidden badge + timestamp
            Element top_row = div().flex().items_center().full_width().gap(8.0f);
            top_row.child(ui_label(
                memory.topic,
                13.0f,
                to_bamboo_color(is_hidden ? palette.text_3 : palette.text),
                FontWeight::SemiBold));
            if (is_hidden) {
                top_row.child(build_accent_badge(
                    "Hidden from model", palette.text_3, palette.border));
            }
            top_row.child(spacer());
            if (!memory.updated_at.empty()) {
                top_row.child(ui_label(
                    format_relative_time(memory.updated_at),
                    11.0f,
                    to_bamboo_color(palette.text_3)));
            }
            memory_card.child(top_row);

            // Content body
            Element body_block = div().full_width().pt(6.0f).pb(10.0f);
            body_block.child(text(memory.content)
                                 .text_size(13.0f)
                                 .leading(kTypography.body_line_height)
                                 .text_color(to_bamboo_color(
                                     is_hidden ? palette.text_3 : palette.text_2))
                                 .text_wrap(TextWrap::Wrap));
            memory_card.child(body_block);

            // Actions row: Hide from model checkbox left, delete / inline confirm right
            Element actions_row =
                div().flex().wrap().items_center().full_width().gap(8.0f);

            Element hide_toggle_row = div().flex().items_center().gap(6.0f).shrink(0.0f);
            checkbox::CheckboxProps hide_checkbox_props;
            hide_checkbox_props.checked = is_hidden;
            hide_checkbox_props.size = 14.0f;
            hide_checkbox_props.radius = 3.0f;
            hide_checkbox_props.border_width = 1.0f;
            hide_checkbox_props.border_color = TextUtils::format_hex_rgb(
                (is_hidden ? palette.accent : palette.field_border).rgb);
            hide_checkbox_props.background = TextUtils::format_hex_rgb(
                (is_hidden ? palette.accent : palette.field_bg).rgb);
            hide_checkbox_props.check_color = TextUtils::format_hex_rgb(palette.accent_ink.rgb);
            hide_checkbox_props.disabled = view_snapshot.saving;
            if (!view_snapshot.saving) {
                hide_checkbox_props.on_change =
                    [controller, project_id = project.id, memory_id, &ui](bool) {
                        controller->toggle_memory_hidden_async(project_id, memory_id);
                        arm_controller_poll(ui, kMemoriesPollKey);
                        ui.request_repaint();
                    };
            }
            hide_toggle_row.child(checkbox::build(hide_checkbox_props, ui));
            hide_toggle_row.child(ui_label(
                "Hide from model", 12.0f, to_bamboo_color(palette.text_3)));
            if (!view_snapshot.saving) {
                hide_toggle_row.cursor(Cursor::Hand);
                hide_toggle_row.on_click(
                    [controller, project_id = project.id, memory_id, &ui]() {
                        controller->toggle_memory_hidden_async(project_id, memory_id);
                        arm_controller_poll(ui, kMemoriesPollKey);
                        ui.request_repaint();
                    });
            }
            actions_row.child(hide_toggle_row);
            actions_row.child(spacer());

            if (is_confirming_delete) {
                actions_row.child(ui_label(
                    "Delete this memory?", 12.0f, to_bamboo_color(palette.danger)));
                Element keep_button =
                    build_styled_button("Keep", palette, ActionButtonKind::Secondary, false);
                keep_button.on_click([&ui, confirm_delete_key]() {
                    ui.state().set_int(confirm_delete_key, -1);
                    ui.request_repaint();
                });
                actions_row.child(keep_button);

                Element confirm_delete_button = build_styled_button(
                    "Delete", palette, ActionButtonKind::Danger, view_snapshot.saving);
                if (!view_snapshot.saving) {
                    confirm_delete_button.on_click(
                        [controller, project_id = project.id, memory_id, confirm_delete_key, &ui]() {
                            ui.state().set_int(confirm_delete_key, -1);
                            controller->delete_memory_async(project_id, memory_id);
                            arm_controller_poll(ui, kMemoriesPollKey);
                            ui.request_repaint();
                        });
                }
                actions_row.child(confirm_delete_button);
            } else {
                Element edit_button = build_styled_button(
                    "Edit", palette, ActionButtonKind::Secondary, view_snapshot.saving);
                if (!view_snapshot.saving) {
                    edit_button.on_click([&ui,
                                          editing_id_key,
                                          edit_topic_key,
                                          edit_content_key,
                                          confirm_delete_key,
                                          memory_id,
                                          initial_topic = memory.topic,
                                          initial_content = memory.content]() {
                        ui.state().set_int(confirm_delete_key, -1);
                        ui.state().set_int(editing_id_key, static_cast<int>(memory_id));
                        ui.state().set_string(edit_topic_key, initial_topic);
                        ui.state().set_string(edit_content_key, initial_content);
                        ui.request_repaint();
                    });
                }
                actions_row.child(edit_button);

                Element delete_button = build_styled_button(
                    "Delete", palette, ActionButtonKind::Danger, view_snapshot.saving);
                if (!view_snapshot.saving) {
                    delete_button.on_click([&ui, confirm_delete_key, memory_id]() {
                        ui.state().set_int(confirm_delete_key, static_cast<int>(memory_id));
                        ui.request_repaint();
                    });
                }
                actions_row.child(delete_button);
            }

            memory_card.child(actions_row);
            content.child(memory_card);
        }
    }

    viewport.child(content);
    root.child(viewport);
    return root;
}

}  // namespace cowriter::ui
