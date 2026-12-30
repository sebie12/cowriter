#include "ui/project_modal_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/prefs.hpp"
#include "core/providers.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct ModalLayoutConfig {
    float backdrop_padding = 24.0f;
    float max_width = 650.0f;
    float height_percent = 90.0f;
    float max_height = 760.0f;
    float horizontal_padding = 24.0f;
    float header_top_padding = 20.0f;
    float header_bottom_padding = 16.0f;
    float body_vertical_padding = 20.0f;
    float body_section_gap = 20.0f;
    float field_gap = 7.0f;
    float footer_top_padding = 14.0f;
    float footer_bottom_padding = 18.0f;
    float close_button_size = 30.0f;
    float action_button_height = 36.0f;
    float secondary_button_height = 32.0f;
    float option_chip_height = 30.0f;
    float backdrop_alpha = 158.0f;
    float poll_interval_seconds = 0.05f;
};

struct ModalTypographyConfig {
    float modal_title = 19.0f;
    float section_heading = 13.5f;
    float field_label = 12.5f;
    float helper_text = 11.5f;
    float input_text = 13.5f;
    float button_text = 13.0f;
    float compact_button_text = 12.0f;
    float option_chip_text = 12.0f;
    float error_text = 12.0f;
    float close_icon_size = 15.0f;
};

struct ModalInputConfig {
    float single_line_height = 38.0f;
    float brief_height = 74.0f;
    float brief_min_height = 56.0f;
    float instructions_height = 96.0f;
    float instructions_min_height = 72.0f;
    float padding_x = 12.0f;
};

inline constexpr ModalLayoutConfig kModalLayout{};
inline constexpr ModalTypographyConfig kModalTypography{};
inline constexpr ModalInputConfig kModalInput{};

inline constexpr const char* kCloseIconSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M4 4l8 8M12 4l-8 8" stroke="#fff" stroke-width="1.5" stroke-linecap="round"/></svg>)";

struct SelectedModelTarget {
    std::int64_t connection_id = 0;
    std::string provider_id;
    std::string model_id;
};

std::string format_hex_color(RgbHex color_value) {
    char hex_buffer[16];
    std::snprintf(hex_buffer, sizeof(hex_buffer), "#%06x", color_value.rgb & 0xFFFFFFu);
    return std::string(hex_buffer);
}

std::string trim_whitespace(std::string_view text) {
    std::size_t start_offset = 0;
    while (start_offset < text.size() &&
           std::isspace(static_cast<unsigned char>(text[start_offset])) != 0) {
        ++start_offset;
    }
    std::size_t end_offset = text.size();
    while (end_offset > start_offset &&
           std::isspace(static_cast<unsigned char>(text[end_offset - 1])) != 0) {
        --end_offset;
    }
    return std::string(text.substr(start_offset, end_offset - start_offset));
}

void arm_modal_poll(bamboo::Ui& ui) {
    constexpr const char* kPollArmedKey = "cowriter.project_modal.poll_armed";
    if (ui.state().get_bool(kPollArmedKey, false)) {
        return;
    }
    ui.state().set_bool(kPollArmedKey, true);
    const std::uint64_t timer_id =
        ui.schedule_after(kModalLayout.poll_interval_seconds, [&ui]() {
            ui.state().set_bool("cowriter.project_modal.poll_armed", false);
            ui.request_repaint();
        });
    if (timer_id == 0) {
        ui.state().set_bool(kPollArmedKey, false);
    }
}

void persist_selected_project_locked(const AppState& state_locked) {
    DesktopPrefs preferences = load_prefs();
    preferences.appearance = state_locked.dark_mode ? "dark" : "light";
    preferences.sidebar_collapsed = state_locked.sidebar_collapsed;
    preferences.last_project_id = state_locked.selected_project_id;
    preferences.last_connection_id = state_locked.selected_connection_id;
    preferences.last_model_id = state_locked.selected_model_id;
    save_prefs(preferences);
}

std::optional<std::string> first_available_model_id(
    const std::map<std::int64_t, std::vector<ProviderModel>>& models_by_connection,
    std::int64_t connection_id) {
    const auto models_entry = models_by_connection.find(connection_id);
    if (models_entry == models_by_connection.end() || models_entry->second.empty()) {
        return std::nullopt;
    }
    const auto chat_models = providers::filter_chat_models(models_entry->second);
    if (!chat_models.empty()) {
        return chat_models.front().id;
    }
    return models_entry->second.front().id;
}

std::optional<SelectedModelTarget> resolve_selected_model_locked(const AppState& state_locked) {
    if (state_locked.selected_connection_id.has_value()) {
        for (const auto& connection : state_locked.connections) {
            if (connection.id != *state_locked.selected_connection_id ||
                connection.status != ConnectionStatus::Connected) {
                continue;
            }
            if (state_locked.selected_model_id.has_value() &&
                !trim_whitespace(*state_locked.selected_model_id).empty()) {
                return SelectedModelTarget{
                    .connection_id = connection.id,
                    .provider_id = connection.provider_id,
                    .model_id = *state_locked.selected_model_id,
                };
            }
            if (const auto fallback_model = first_available_model_id(
                    state_locked.models_by_connection, connection.id);
                fallback_model.has_value()) {
                return SelectedModelTarget{
                    .connection_id = connection.id,
                    .provider_id = connection.provider_id,
                    .model_id = *fallback_model,
                };
            }
        }
    }

    for (const auto& connection : state_locked.connections) {
        if (connection.status != ConnectionStatus::Connected) {
            continue;
        }
        if (const auto fallback_model = first_available_model_id(
                state_locked.models_by_connection, connection.id);
            fallback_model.has_value()) {
            return SelectedModelTarget{
                .connection_id = connection.id,
                .provider_id = connection.provider_id,
                .model_id = *fallback_model,
            };
        }
    }
    return std::nullopt;
}

bamboo::Element build_modal_button(
    const std::string& label,
    const Palette& palette,
    bool primary,
    bool disabled,
    float height,
    float font_size,
    float padding_x) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = font_size;
    button_props.weight = primary ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = height;
    button_props.padding_x = padding_x;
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

bamboo::Element build_field_header(
    const std::string& label,
    const std::optional<CharacterCountDisplay>& count_display,
    const Palette& palette) {
    using namespace bamboo;
    Element header_row =
        div().flex().items_center().justify_between().full_width().gap(12.0f);
    header_row.child(ui_label(
        label,
        kModalTypography.field_label,
        to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    if (count_display.has_value()) {
        const Color count_color = to_bamboo_color(
            count_display->over_limit ? palette.danger : palette.text_3);
        header_row.child(ui_label(
            count_display->label,
            kModalTypography.helper_text,
            count_color,
            count_display->over_limit ? FontWeight::Medium : FontWeight::Regular));
    }
    return header_row;
}

template <std::size_t ChoiceCount>
bamboo::Element build_setting_picker(
    const std::string& field_label,
    const std::array<WritingSettingChoice, ChoiceCount>& choices,
    const std::string& selected_value,
    bool disabled,
    const Palette& palette,
    const std::function<void(const std::string&)>& on_select) {
    using namespace bamboo;

    Element picker_group = div().flex_col().full_width().gap(7.0f);
    picker_group.child(ui_label(
        field_label,
        kModalTypography.field_label,
        to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));

    Element chip_row = div().flex().wrap().full_width().gap(6.0f);
    const char* active_hint = nullptr;

    for (const auto& choice : choices) {
        const bool is_selected = (selected_value == choice.value);
        if (is_selected) {
            active_hint = choice.hint;
        }

        const Color chip_background = to_bamboo_color(
            is_selected ? palette.accent_surface() : palette.field_bg);
        const Color chip_border = to_bamboo_color(
            is_selected ? palette.accent : palette.border_soft);
        const Color chip_text = to_bamboo_color(
            disabled ? palette.text_3 : (is_selected ? palette.text : palette.text_2));

        Element choice_chip = div()
                                  .flex()
                                  .items_center()
                                  .justify_center()
                                  .h(px(kModalLayout.option_chip_height))
                                  .px(11.0f)
                                  .rounded(metrics::kRadiusControl)
                                  .bg(chip_background)
                                  .border(1.0f, chip_border)
                                  .shrink(0.0f);

        choice_chip.child(ui_label(
            choice.label,
            kModalTypography.option_chip_text,
            chip_text,
            is_selected ? FontWeight::SemiBold : FontWeight::Medium));

        if (!disabled) {
            choice_chip.cursor(Cursor::Hand);
            Style hover_style = choice_chip.style();
            hover_style.bg = to_bamboo_color(is_selected ? palette.active : palette.hover);
            hover_style.border_color = to_bamboo_color(is_selected ? palette.accent : palette.border);
            choice_chip.hover_style(hover_style);
            const std::string chosen_value(choice.value);
            choice_chip.on_click([on_select, chosen_value]() { on_select(chosen_value); });
        }

        chip_row.child(choice_chip);
    }

    picker_group.child(chip_row);

    if (active_hint != nullptr && active_hint[0] != '\0') {
        picker_group.child(text(active_hint)
                               .text_size(kModalTypography.helper_text)
                               .leading(1.4f)
                               .text_color(to_bamboo_color(palette.text_3))
                               .text_wrap(TextWrap::Wrap)
                               .text_selectable(false));
    }

    return picker_group;
}

void launch_submit(
    AppState& app_state,
    bamboo::Ui& ui,
    const std::shared_ptr<ProjectModalController>& controller) {
    if (!controller) {
        return;
    }
    arm_modal_poll(ui);
    ui.request_repaint();
    controller->start_submit_project([&app_state, &ui](ApiResult<Project> create_result) {
        if (create_result.ok() && create_result.value.has_value()) {
            std::shared_ptr<CowriterApi> api_client;
            const std::string created_project_id = create_result.value->id;
            {
                std::lock_guard<std::mutex> lock(app_state.mu);
                app_state.projects.insert(
                    app_state.projects.begin(), std::move(*create_result.value));
                app_state.selected_project_id = created_project_id;
                app_state.active_tab = WorkspaceTab::Chat;
                app_state.settings_open = false;
                app_state.last_error.reset();
                persist_selected_project_locked(app_state);
                api_client = app_state.api;
            }
            if (api_client) {
                (void)api_client->mark_project_opened(created_project_id);
            }
        }
        ui.request_repaint();
    });
}

void launch_fill_with_ai(
    bamboo::Ui& ui,
    const std::shared_ptr<ProjectModalController>& controller,
    const SelectedModelTarget& target_model) {
    if (!controller) {
        return;
    }
    arm_modal_poll(ui);
    ui.request_repaint();
    controller->start_fill_with_ai(
        target_model.connection_id,
        target_model.provider_id,
        target_model.model_id,
        [&ui](bool) { ui.request_repaint(); });
}

}  // namespace

ProjectModalView::ProjectModalView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element ProjectModalView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    std::shared_ptr<ProjectModalController> controller;
    std::optional<SelectedModelTarget> selected_model;
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        controller = app_state_.project_modal_controller;
        selected_model = resolve_selected_model_locked(app_state_);
    }

    if (!controller) {
        return div();
    }

    const ProjectModalSnapshot modal_state = controller->snapshot();
    if (!modal_state.is_open) {
        return div();
    }

    const bool is_busy = modal_state.suggesting || modal_state.submitting;
    if (is_busy) {
        arm_modal_poll(ui);
    }

    const std::string trimmed_title = trim_whitespace(modal_state.title);
    const std::string trimmed_brief = trim_whitespace(modal_state.brief);
    const std::string trimmed_folder = trim_whitespace(modal_state.folder_path);

    const bool title_over_limit =
        utf8_codepoint_count(trimmed_title) > kProjectModalLimits.max_title_length;
    const bool show_title_error_border = modal_state.title_invalid || title_over_limit;
    const bool brief_over_limit =
        utf8_codepoint_count(modal_state.brief) > kProjectModalLimits.max_brief_length;

    std::optional<std::string> fill_hint;
    if (!selected_model.has_value()) {
        fill_hint = "Select a model in Settings to fill this in with AI.";
    } else if (trimmed_brief.empty() && trimmed_folder.empty()) {
        fill_hint = "Pick a project folder or describe the project first.";
    }

    const bool can_fill_with_ai =
        !fill_hint.has_value() && !is_busy && !brief_over_limit;
    const bool can_create_project = !trimmed_title.empty() && !is_busy;

    const std::string revision_suffix = std::to_string(modal_state.form_revision);
    const std::string title_field_name =
        "cowriter_project_modal_title_" + std::to_string(modal_state.title_revision);
    const std::string folder_field_name = "cowriter_project_modal_folder_" + revision_suffix;
    const std::string brief_field_name = "cowriter_project_modal_brief_" + revision_suffix;
    const std::string instructions_field_name =
        "cowriter_project_modal_instructions_" + revision_suffix;

    auto close_modal_if_allowed = [controller, &ui]() {
        controller->close();
        ui.request_repaint();
    };

    // ── Backdrop scrim ──────────────────────────────────────────────────────
    Element backdrop = div()
                           .absolute()
                           .top(0.0f)
                           .left(0.0f)
                           .size_full()
                           .index(kOverlayIndex)
                           .flex()
                           .items_center()
                           .justify_center()
                           .p(kModalLayout.backdrop_padding)
                           .bg(rgba(0x050507, static_cast<std::uint8_t>(kModalLayout.backdrop_alpha)));

    // ── Modal surface ───────────────────────────────────────────────────────
    Element modal_card = div()
                             .flex_col()
                             .w(pct(100.0f))
                             .max_w(px(kModalLayout.max_width))
                             .h(pct(kModalLayout.height_percent))
                             .max_h(px(kModalLayout.max_height))
                             .rounded(metrics::kRadiusLg)
                             .bg(to_bamboo_color(palette.dialog))
                             .border(1.0f, to_bamboo_color(palette.dialog_border))
                             .shadow_lg();

    modal_card.on_click_outside(close_modal_if_allowed);
    modal_card.on_escape(close_modal_if_allowed);

    // ── Fixed header ────────────────────────────────────────────────────────
    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .px(kModalLayout.horizontal_padding)
                         .pt(kModalLayout.header_top_padding)
                         .pb(kModalLayout.header_bottom_padding)
                         .shrink(0.0f);

    Element header_title_group = div().flex_col().gap(3.0f);
    header_title_group.child(ui_label(
        "New Project",
        kModalTypography.modal_title,
        to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    header_title_group.child(ui_label(
        "Configure your workspace title, folder, and writing context.",
        kModalTypography.helper_text,
        to_bamboo_color(palette.text_3)));
    header.child(header_title_group);

    Element close_button = div()
                               .size(px(kModalLayout.close_button_size),
                                     px(kModalLayout.close_button_size))
                               .flex()
                               .items_center()
                               .justify_center()
                               .rounded(metrics::kRadiusControl)
                               .shrink(0.0f);
    close_button.child(svg_icon(
        kCloseIconSvg,
        kModalTypography.close_icon_size,
        to_bamboo_color(modal_state.submitting ? palette.border : palette.text_3)));
    if (!modal_state.submitting) {
        close_button.cursor(Cursor::Hand);
        Style close_hover_style = close_button.style();
        close_hover_style.bg = to_bamboo_color(palette.hover);
        close_button.hover_style(close_hover_style);
        close_button.on_click(close_modal_if_allowed);
    }
    header.child(close_button);

    modal_card.child(header);
    modal_card.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // ── Scrollable form body ────────────────────────────────────────────────
    ScrollOptions body_scroll_options;
    body_scroll_options.enabled = true;
    body_scroll_options.axis = ScrollAxis::Vertical;
    body_scroll_options.mode = ScrollbarMode::Auto;

    Element body_viewport = div()
                                .flex_col()
                                .grow(1.0f)
                                .basis(px(0.0f))
                                .full_width()
                                .scroll_enabled(true)
                                .scroll_options(body_scroll_options)
                                .scroll_key("cowriter_project_modal_body_scroll");

    Element body_content = div()
                               .flex_col()
                               .full_width()
                               .px(kModalLayout.horizontal_padding)
                               .py(kModalLayout.body_vertical_padding)
                               .gap(kModalLayout.body_section_gap);

    // 1. Project Title field
    Element title_section = div().flex_col().full_width().gap(kModalLayout.field_gap);
    title_section.child(build_field_header(
        "Title",
        format_character_count(modal_state.title, kProjectModalLimits.max_title_length),
        palette));

    field::InputProps title_input_props;
    title_input_props.name = title_field_name;
    title_input_props.value = modal_state.title;
    title_input_props.placeholder = "Research Essay";
    title_input_props.size = kModalTypography.input_text;
    title_input_props.height = kModalInput.single_line_height;
    title_input_props.padding_x = kModalInput.padding_x;
    title_input_props.radius = metrics::kRadiusMd;
    title_input_props.border_width = show_title_error_border ? 1.5f : 1.0f;
    title_input_props.border_color = format_hex_color(
        show_title_error_border ? palette.status_failed : palette.field_border);
    title_input_props.background = format_hex_color(palette.field_bg);
    title_input_props.text_color = format_hex_color(palette.text);
    title_input_props.placeholder_color = format_hex_color(palette.text_3);
    title_input_props.disabled = is_busy;

    Element title_input = field::build(title_input_props);
    title_input.full_width();
    title_input.on_text_change([controller, &ui](const std::string& updated_title) {
        controller->set_title(updated_title);
        ui.request_repaint();
    });
    title_input.on_enter([&app_state = app_state_, &ui, controller]() {
        launch_submit(app_state, ui, controller);
    });
    title_section.child(title_input);
    body_content.child(title_section);

    // 2. Optional Project Folder path input
    Element folder_section = div().flex_col().full_width().gap(kModalLayout.field_gap);
    folder_section.child(ui_label(
        "Project folder (optional)",
        kModalTypography.field_label,
        to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    folder_section.child(text("Files in this folder will appear in the project sidebar.")
                             .text_size(kModalTypography.helper_text)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_wrap(TextWrap::Wrap)
                             .text_selectable(false));

    field::InputProps folder_input_props;
    folder_input_props.name = folder_field_name;
    folder_input_props.value = modal_state.folder_path;
    folder_input_props.placeholder = "/path/to/your/project-folder";
    folder_input_props.size = kModalTypography.input_text;
    folder_input_props.height = kModalInput.single_line_height;
    folder_input_props.padding_x = kModalInput.padding_x;
    folder_input_props.radius = metrics::kRadiusMd;
    folder_input_props.border_width = 1.0f;
    folder_input_props.border_color = format_hex_color(palette.field_border);
    folder_input_props.background = format_hex_color(palette.field_bg);
    folder_input_props.text_color = format_hex_color(palette.text);
    folder_input_props.placeholder_color = format_hex_color(palette.text_3);
    folder_input_props.disabled = is_busy;

    Element folder_input = field::build(folder_input_props);
    folder_input.full_width();
    folder_input.on_text_change([controller, &ui](const std::string& updated_folder) {
        controller->set_folder_path(updated_folder);
        ui.request_repaint();
    });
    folder_section.child(folder_input);
    body_content.child(folder_section);

    // 3. Fill with AI card
    Element autofill_card = div()
                                .flex_col()
                                .full_width()
                                .p(16.0f)
                                .gap(12.0f)
                                .rounded(metrics::kRadiusMd)
                                .border(1.0f, to_bamboo_color(palette.border))
                                .bg(to_bamboo_color(palette.elevated));

    Element autofill_intro = div().flex_col().gap(4.0f);
    autofill_intro.child(ui_label(
        "Fill with AI",
        kModalTypography.section_heading,
        to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    autofill_intro.child(
        text("The selected model suggests the title and writing context from the folder's essay "
             "and/or your description. Additional instructions are left to you.")
            .text_size(kModalTypography.helper_text)
            .leading(1.42f)
            .text_color(to_bamboo_color(palette.text_3))
            .text_wrap(TextWrap::Wrap)
            .text_selectable(false));
    autofill_card.child(autofill_intro);

    Element brief_group = div().flex_col().full_width().gap(kModalLayout.field_gap);
    brief_group.child(build_field_header(
        "Describe the project (optional)",
        format_character_count(modal_state.brief, kProjectModalLimits.max_brief_length),
        palette));

    multilineinput::MultilineInputProps brief_input_props;
    brief_input_props.name = brief_field_name;
    brief_input_props.value = modal_state.brief;
    brief_input_props.placeholder =
        "e.g. A second-year sociology essay on how remote work changes city housing";
    brief_input_props.size = kModalTypography.input_text;
    brief_input_props.height = kModalInput.brief_height;
    brief_input_props.min_height = kModalInput.brief_min_height;
    brief_input_props.padding_x = kModalInput.padding_x;
    brief_input_props.radius = metrics::kRadiusMd;
    brief_input_props.border_width = brief_over_limit ? 1.5f : 1.0f;
    brief_input_props.border_color = format_hex_color(
        brief_over_limit ? palette.status_failed : palette.field_border);
    brief_input_props.background = format_hex_color(palette.field_bg);
    brief_input_props.text_color = format_hex_color(palette.text);
    brief_input_props.placeholder_color = format_hex_color(palette.text_3);
    brief_input_props.disabled = is_busy;

    Element brief_input = multilineinput::build(brief_input_props);
    brief_input.full_width();
    brief_input.on_text_change([controller, &ui](const std::string& updated_brief) {
        controller->set_brief(updated_brief);
        ui.request_repaint();
    });
    brief_group.child(brief_input);
    autofill_card.child(brief_group);

    Element autofill_action_row =
        div().flex().items_center().full_width().gap(12.0f).wrap();
    Element fill_button = build_modal_button(
        modal_state.suggesting ? "Filling..." : "Fill with AI",
        palette,
        false,
        !can_fill_with_ai,
        kModalLayout.secondary_button_height,
        kModalTypography.compact_button_text,
        12.0f);
    if (can_fill_with_ai && selected_model.has_value()) {
        const SelectedModelTarget target_model = *selected_model;
        fill_button.on_click([&ui, controller, target_model]() {
            launch_fill_with_ai(ui, controller, target_model);
        });
    }
    autofill_action_row.child(fill_button);

    const std::optional<std::string> status_note =
        fill_hint.has_value() ? fill_hint : modal_state.note_message;
    if (status_note.has_value() && !status_note->empty()) {
        const Color note_color = to_bamboo_color(
            fill_hint.has_value() ? palette.text_3 : palette.status_completed);
        autofill_action_row.child(text(*status_note)
                                      .text_size(kModalTypography.helper_text)
                                      .leading(1.4f)
                                      .text_color(note_color)
                                      .text_wrap(TextWrap::Wrap)
                                      .grow(1.0f)
                                      .basis(px(180.0f))
                                      .text_selectable(false));
    }
    autofill_card.child(autofill_action_row);
    body_content.child(autofill_card);

    // 4. Writing Context section
    Element context_section = div().flex_col().full_width().gap(14.0f);
    Element context_header = div().flex_col().gap(3.0f);
    context_header.child(ui_label(
        "Writing context",
        kModalTypography.section_heading,
        to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    context_header.child(
        text("Set a lightweight starting point for Cowriter's project-specific guidance.")
            .text_size(kModalTypography.helper_text)
            .text_color(to_bamboo_color(palette.text_3))
            .text_wrap(TextWrap::Wrap)
            .text_selectable(false));
    context_section.child(context_header);

    context_section.child(build_setting_picker(
        "Tone",
        kToneChoices,
        modal_state.settings.tone,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_tone) {
            controller->set_tone(chosen_tone);
            ui.request_repaint();
        }));

    context_section.child(build_setting_picker(
        "Writing style",
        kWritingStyleChoices,
        modal_state.settings.writing_style,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_style) {
            controller->set_writing_style(chosen_style);
            ui.request_repaint();
        }));

    context_section.child(build_setting_picker(
        "Academic level",
        kAcademicLevelChoices,
        modal_state.settings.academic_level,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_level) {
            controller->set_academic_level(chosen_level);
            ui.request_repaint();
        }));

    context_section.child(build_setting_picker(
        "Language",
        kLanguageChoices,
        modal_state.settings.language,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_language) {
            controller->set_language(chosen_language);
            ui.request_repaint();
        }));

    context_section.child(build_setting_picker(
        "Essay type",
        kEssayTypeChoices,
        modal_state.settings.essay_type,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_essay_type) {
            controller->set_essay_type(chosen_essay_type);
            ui.request_repaint();
        }));

    // 5. Additional Instructions textarea
    const bool instructions_over_limit =
        utf8_codepoint_count(modal_state.settings.additional_instructions) >
        kProjectModalLimits.max_additional_instructions_length;
    Element instructions_group = div().flex_col().full_width().gap(kModalLayout.field_gap);
    instructions_group.child(build_field_header(
        "Additional instructions (optional)",
        format_character_count(
            modal_state.settings.additional_instructions,
            kProjectModalLimits.max_additional_instructions_length),
        palette));

    multilineinput::MultilineInputProps instructions_input_props;
    instructions_input_props.name = instructions_field_name;
    instructions_input_props.value = modal_state.settings.additional_instructions;
    instructions_input_props.placeholder =
        "Citation expectations, structural preferences, or other writing rules";
    instructions_input_props.size = kModalTypography.input_text;
    instructions_input_props.height = kModalInput.instructions_height;
    instructions_input_props.min_height = kModalInput.instructions_min_height;
    instructions_input_props.padding_x = kModalInput.padding_x;
    instructions_input_props.radius = metrics::kRadiusMd;
    instructions_input_props.border_width = instructions_over_limit ? 1.5f : 1.0f;
    instructions_input_props.border_color = format_hex_color(
        instructions_over_limit ? palette.status_failed : palette.field_border);
    instructions_input_props.background = format_hex_color(palette.field_bg);
    instructions_input_props.text_color = format_hex_color(palette.text);
    instructions_input_props.placeholder_color = format_hex_color(palette.text_3);
    instructions_input_props.disabled = is_busy;

    Element instructions_input = multilineinput::build(instructions_input_props);
    instructions_input.full_width();
    instructions_input.on_text_change(
        [controller, &ui](const std::string& updated_instructions) {
            controller->set_additional_instructions(updated_instructions);
            ui.request_repaint();
        });
    instructions_group.child(instructions_input);
    context_section.child(instructions_group);

    body_content.child(context_section);
    body_viewport.child(body_content);
    modal_card.child(body_viewport);

    // ── Fixed footer bar ────────────────────────────────────────────────────
    modal_card.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    Element footer = div()
                         .flex_col()
                         .full_width()
                         .px(kModalLayout.horizontal_padding)
                         .pt(kModalLayout.footer_top_padding)
                         .pb(kModalLayout.footer_bottom_padding)
                         .gap(12.0f)
                         .shrink(0.0f);

    if (modal_state.error_message.has_value() && !modal_state.error_message->empty()) {
        Element error_box = div()
                                .full_width()
                                .px(12.0f)
                                .py(9.0f)
                                .rounded(metrics::kRadiusControl)
                                .bg(to_bamboo_color(palette.danger_surface))
                                .border(1.0f, to_bamboo_color(palette.danger_border));
        error_box.child(text(*modal_state.error_message)
                            .text_size(kModalTypography.error_text)
                            .leading(1.4f)
                            .text_color(to_bamboo_color(palette.danger))
                            .text_wrap(TextWrap::Wrap)
                            .text_selectable(false));
        footer.child(error_box);
    }

    Element action_row = div().flex().items_center().justify_end().full_width().gap(8.0f);

    Element cancel_button = build_modal_button(
        "Cancel",
        palette,
        false,
        modal_state.submitting,
        kModalLayout.action_button_height,
        kModalTypography.button_text,
        14.0f);
    if (!modal_state.submitting) {
        cancel_button.on_click(close_modal_if_allowed);
    }
    action_row.child(cancel_button);

    Element create_button = build_modal_button(
        modal_state.submitting ? "Creating..." : "Create Project",
        palette,
        true,
        !can_create_project,
        kModalLayout.action_button_height,
        kModalTypography.button_text,
        16.0f);
    if (can_create_project) {
        create_button.on_click([&app_state = app_state_, &ui, controller]() {
            launch_submit(app_state, ui, controller);
        });
    }
    action_row.child(create_button);

    footer.child(action_row);
    modal_card.child(footer);

    backdrop.child(modal_card);
    return backdrop;
}

}  // namespace cowriter::ui
