#include "ui/project_modal_view.hpp"

#include "core/text_utils.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>
#include <bamboo/components/select/SelectApi.hpp>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include "core/prefs.hpp"
#include "core/providers.hpp"
#include "ui/shell.hpp"

extern char** environ;

namespace cowriter::ui {

namespace {

struct ModalLayoutMetrics {
    float backdrop_padding = 24.0f;
    float max_width = 650.0f;
    float height_percent = 90.0f;
    float max_height = 760.0f;
    float horizontal_padding = 24.0f;
    float header_top_padding = 24.0f;
    float header_bottom_padding = 18.0f;
    float body_vertical_padding = 22.0f;
    float body_section_gap = 22.0f;
    float field_gap = 7.0f;
    float card_padding = 16.0f;
    float card_radius = 9.0f;
    float card_gap = 13.0f;
    float group_gap = 10.0f;
    float row_gap = 12.0f;
    float footer_top_padding = 16.0f;
    float footer_bottom_padding = 20.0f;
    float footer_gap = 14.0f;
    float close_button_size = 30.0f;
    float action_button_height = 36.0f;
    float secondary_button_height = 34.0f;
    float dropdown_height = 38.0f;
    float backdrop_alpha = 158.0f;
    float poll_interval_seconds = 0.05f;
};

struct ModalTypographyMetrics {
    float modal_title = 21.0f;
    float section_heading = 12.5f;
    float group_heading = 12.0f;
    float field_label = 12.0f;
    float helper_text = 11.0f;
    float hint_text = 12.0f;
    float input_text = 13.0f;
    float button_text = 13.0f;
    float compact_button_text = 11.5f;
    float error_text = 11.5f;
    float close_icon_size = 16.0f;
};

struct ModalInputMetrics {
    float single_line_height = 38.0f;
    float brief_height = 74.0f;
    float brief_min_height = 56.0f;
    float instructions_height = 96.0f;
    float instructions_min_height = 72.0f;
    float padding_x = 12.0f;
};

inline constexpr ModalLayoutMetrics kModalLayout{};
inline constexpr ModalTypographyMetrics kModalTypography{};
inline constexpr ModalInputMetrics kModalInput{};

inline constexpr const char* kCloseIconSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M4 4l8 8M12 4l-8 8" stroke="#fff" stroke-width="1.5" stroke-linecap="round"/></svg>)";
inline constexpr const char* kChevronUpDownSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m5.5 6.5 2.5-2.5 2.5 2.5M5.5 9.5 8 12l2.5-2.5" stroke="#fff" stroke-width="1.35" stroke-linecap="round" stroke-linejoin="round"/></svg>)";

struct SelectedModelTarget {
    std::int64_t connection_id = 0;
    std::string provider_id;
    std::string model_id;
};

enum class FolderPickerOutcome {
    Selected,
    Cancelled,
    Unavailable,
    Failed,
};

struct FolderPickerResult {
    FolderPickerOutcome outcome = FolderPickerOutcome::Cancelled;
    std::string selected_path;
    std::string hint_message;
};

struct FolderPickerSnapshot {
    bool picking = false;
    std::optional<std::string> hint_message;
    std::uint64_t selection_revision = 0;
};

FolderPickerResult run_spawned_directory_picker(
    const char* program_name,
    const std::vector<std::string>& arguments) {
    int output_pipe[2] = {-1, -1};
    if (pipe(output_pipe) != 0) {
        return FolderPickerResult{
            .outcome = FolderPickerOutcome::Failed,
            .selected_path = {},
            .hint_message = "Could not open a pipe for the folder picker.",
        };
    }

    posix_spawn_file_actions_t file_actions;
    if (posix_spawn_file_actions_init(&file_actions) != 0) {
        close(output_pipe[0]);
        close(output_pipe[1]);
        return FolderPickerResult{
            .outcome = FolderPickerOutcome::Failed,
            .selected_path = {},
            .hint_message = "Could not initialize the folder picker.",
        };
    }

    posix_spawn_file_actions_addclose(&file_actions, output_pipe[0]);
    posix_spawn_file_actions_adddup2(&file_actions, output_pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&file_actions, output_pipe[1]);
    posix_spawn_file_actions_addopen(&file_actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&file_actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    std::vector<std::vector<char>> argument_buffers;
    argument_buffers.reserve(arguments.size() + 1);
    argument_buffers.emplace_back(program_name, program_name + std::strlen(program_name) + 1);
    for (const auto& argument : arguments) {
        argument_buffers.emplace_back(argument.begin(), argument.end());
        argument_buffers.back().push_back('\0');
    }

    std::vector<char*> argv;
    argv.reserve(argument_buffers.size() + 1);
    for (auto& buffer : argument_buffers) {
        argv.push_back(buffer.data());
    }
    argv.push_back(nullptr);

    pid_t child_pid = -1;
    const int spawn_error = posix_spawnp(
        &child_pid, program_name, &file_actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&file_actions);
    close(output_pipe[1]);

    if (spawn_error != 0) {
        close(output_pipe[0]);
        if (spawn_error == ENOENT) {
            return FolderPickerResult{
                .outcome = FolderPickerOutcome::Unavailable,
                .selected_path = {},
                .hint_message = {},
            };
        }
        return FolderPickerResult{
            .outcome = FolderPickerOutcome::Failed,
            .selected_path = {},
            .hint_message = "Could not launch the folder picker. You can type a path above.",
        };
    }

    std::string stdout_output;
    std::array<char, 4096> read_buffer{};
    for (;;) {
        const ssize_t bytes_read = read(output_pipe[0], read_buffer.data(), read_buffer.size());
        if (bytes_read > 0) {
            stdout_output.append(read_buffer.data(), static_cast<std::size_t>(bytes_read));
        } else if (bytes_read == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    close(output_pipe[0]);

    int child_status = 0;
    while (waitpid(child_pid, &child_status, 0) < 0 && errno == EINTR) {
    }

    if (WIFEXITED(child_status) && WEXITSTATUS(child_status) == 127) {
        return FolderPickerResult{
            .outcome = FolderPickerOutcome::Unavailable,
            .selected_path = {},
            .hint_message = {},
        };
    }
    if (WIFEXITED(child_status) && WEXITSTATUS(child_status) == 0) {
        const std::string chosen_path = TextUtils::trim(stdout_output);
        if (!chosen_path.empty()) {
            return FolderPickerResult{
                .outcome = FolderPickerOutcome::Selected,
                .selected_path = chosen_path,
                .hint_message = {},
            };
        }
        return FolderPickerResult{
            .outcome = FolderPickerOutcome::Cancelled,
            .selected_path = {},
            .hint_message = {},
        };
    }
    if (WIFEXITED(child_status) && WEXITSTATUS(child_status) == 1) {
        return FolderPickerResult{
            .outcome = FolderPickerOutcome::Cancelled,
            .selected_path = {},
            .hint_message = {},
        };
    }
    return FolderPickerResult{
        .outcome = FolderPickerOutcome::Failed,
        .selected_path = {},
        .hint_message = "Could not open the folder picker. You can type a path above.",
    };
}

FolderPickerResult prompt_native_directory_picker(const std::string& initial_path) {
    std::string valid_initial_dir;
    const std::string trimmed_initial = TextUtils::trim(initial_path);
    if (!trimmed_initial.empty()) {
        std::error_code filesystem_error;
        if (std::filesystem::is_directory(trimmed_initial, filesystem_error) &&
            !filesystem_error) {
            valid_initial_dir = trimmed_initial;
        }
    }

    std::vector<std::string> zenity_args = {
        "--file-selection",
        "--directory",
        "--title=Choose the project folder",
    };
    if (!valid_initial_dir.empty()) {
        std::string filename_arg = "--filename=" + valid_initial_dir;
        if (filename_arg.back() != '/') {
            filename_arg.push_back('/');
        }
        zenity_args.push_back(std::move(filename_arg));
    }
    FolderPickerResult zenity_result = run_spawned_directory_picker("zenity", zenity_args);
    if (zenity_result.outcome != FolderPickerOutcome::Unavailable) {
        return zenity_result;
    }

    const std::vector<std::string> kdialog_args = {
        "--getexistingdirectory",
        valid_initial_dir.empty() ? std::string(".") : valid_initial_dir,
        "--title",
        "Choose the project folder",
    };
    FolderPickerResult kdialog_result = run_spawned_directory_picker("kdialog", kdialog_args);
    if (kdialog_result.outcome != FolderPickerOutcome::Unavailable) {
        return kdialog_result;
    }

    return FolderPickerResult{
        .outcome = FolderPickerOutcome::Unavailable,
        .selected_path = {},
        .hint_message =
            "No system folder picker found (install zenity or kdialog), or type a folder path above.",
    };
}

class NativeFolderPickerState {
public:
    FolderPickerSnapshot snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return FolderPickerSnapshot{
            .picking = picking_,
            .hint_message = hint_message_,
            .selection_revision = selection_revision_,
        };
    }

    void clear_hint() {
        std::lock_guard<std::mutex> lock(mutex_);
        hint_message_.reset();
    }

    bool begin_pick() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (picking_) {
            return false;
        }
        picking_ = true;
        hint_message_.reset();
        return true;
    }

    void finish_pick(const FolderPickerResult& result) {
        std::lock_guard<std::mutex> lock(mutex_);
        picking_ = false;
        if (result.outcome == FolderPickerOutcome::Selected) {
            hint_message_.reset();
            ++selection_revision_;
        } else if (result.outcome == FolderPickerOutcome::Cancelled) {
            hint_message_.reset();
        } else if (!result.hint_message.empty()) {
            hint_message_ = result.hint_message;
        }
    }

private:
    mutable std::mutex mutex_;
    bool picking_ = false;
    std::optional<std::string> hint_message_;
    std::uint64_t selection_revision_ = 0;
};

NativeFolderPickerState& folder_picker_state() {
    static NativeFolderPickerState instance;
    return instance;
}

void arm_modal_poll(bamboo::Ui& ui);

void launch_native_folder_picker(
    bamboo::Ui& ui,
    const std::shared_ptr<ProjectModalController>& controller,
    const std::string& initial_path) {
    if (!controller || !folder_picker_state().begin_pick()) {
        return;
    }
    arm_modal_poll(ui);
    ui.request_repaint();

    std::thread([controller, initial_path, &ui]() {
        const FolderPickerResult result = prompt_native_directory_picker(initial_path);
        if (result.outcome == FolderPickerOutcome::Selected && !result.selected_path.empty()) {
            controller->set_folder_path(result.selected_path);
        }
        folder_picker_state().finish_pick(result);
        ui.request_repaint();
    }).detach();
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
                !TextUtils::trim(*state_locked.selected_model_id).empty()) {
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
    bool muted_secondary,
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
        button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border_soft.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        button_props.hover = false;
    } else if (primary) {
        button_props.background = TextUtils::format_hex_rgb(palette.accent.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.accent_ink.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.focus.rgb);
    } else {
        button_props.background = TextUtils::format_hex_rgb(
            (muted_secondary ? palette.hover : palette.elevated).rgb);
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
            count_display->over_limit ? palette.status_failed : palette.text_3);
        header_row.child(ui_label(
            count_display->label,
            12.0f,
            count_color,
            count_display->over_limit ? FontWeight::SemiBold : FontWeight::Regular));
    }
    return header_row;
}

template <std::size_t ChoiceCount>
bamboo::Element build_setting_dropdown(
    bamboo::Ui& ui,
    const std::string& select_name,
    const std::string& field_label,
    const std::array<WritingSettingChoice, ChoiceCount>& choices,
    const std::string& selected_value,
    bool disabled,
    const Palette& palette,
    const std::function<void(const std::string&)>& on_select) {
    using namespace bamboo;

    std::string displayed_label = selected_value;
    std::string selected_hint;
    std::vector<menu::MenuItem> menu_items;
    menu_items.reserve(choices.size());

    for (const auto& choice : choices) {
        const bool is_selected = (selected_value == choice.value);
        if (is_selected) {
            displayed_label = choice.label;
            selected_hint = choice.hint;
        }
        menu::MenuItem item;
        item.label = choice.label;
        item.value = choice.value;
        item.enabled = !disabled;
        item.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        item.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
        if (is_selected) {
            item.background = TextUtils::format_hex_rgb(palette.active.rgb);
        }
        menu_items.push_back(std::move(item));
    }

    Element field_column = div().flex_col().gap(kModalLayout.field_gap).grow(1.0f).basis(px(0.0f));
    field_column.child(ui_label(
        field_label,
        kModalTypography.field_label,
        to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));

    select::SelectProps select_props;
    select_props.name = select_name;
    select_props.value = displayed_label;
    select_props.placeholder = displayed_label;
    select_props.width = 240.0f;
    select_props.height = kModalLayout.dropdown_height;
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
        select_props.on_change = [on_select](std::string chosen_value) {
            on_select(chosen_value);
        };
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
                               .text_size(kModalTypography.hint_text)
                               .leading(1.42f)
                               .text_color(to_bamboo_color(palette.text_3))
                               .text_wrap(TextWrap::Wrap)
                               .text_selectable(false));
    }

    return field_column;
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

    const FolderPickerSnapshot picker_state = folder_picker_state().snapshot();
    const bool is_busy = modal_state.suggesting || modal_state.submitting;
    if (is_busy || picker_state.picking) {
        arm_modal_poll(ui);
    }

    const std::string trimmed_title = TextUtils::trim(modal_state.title);
    const std::string trimmed_brief = TextUtils::trim(modal_state.brief);
    const std::string trimmed_folder = TextUtils::trim(modal_state.folder_path);

    const bool title_over_limit =
        TextUtils::utf8_codepoint_count(trimmed_title) > kProjectModalLimits.max_title_length;
    const bool show_title_error_border = modal_state.title_invalid || title_over_limit;
    const bool brief_over_limit =
        TextUtils::utf8_codepoint_count(modal_state.brief) > kProjectModalLimits.max_brief_length;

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
    const std::string folder_field_name =
        "cowriter_project_modal_folder_" + revision_suffix + "_" +
        std::to_string(picker_state.selection_revision);
    const std::string brief_field_name = "cowriter_project_modal_brief_" + revision_suffix;
    const std::string instructions_field_name =
        "cowriter_project_modal_instructions_" + revision_suffix;

    auto close_modal_if_allowed = [controller, &ui]() {
        folder_picker_state().clear_hint();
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

    // ── Fixed header (matches project_modal.rs) ─────────────────────────────
    Element header = div()
                         .flex()
                         .items_start()
                         .justify_between()
                         .full_width()
                         .gap(20.0f)
                         .px(kModalLayout.horizontal_padding)
                         .pt(kModalLayout.header_top_padding)
                         .pb(kModalLayout.header_bottom_padding)
                         .shrink(0.0f);

    header.child(ui_label(
        "New project",
        kModalTypography.modal_title,
        to_bamboo_color(palette.text),
        FontWeight::SemiBold));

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
    title_input_props.border_color = TextUtils::format_hex_rgb(
        (show_title_error_border ? palette.status_failed : palette.field_border).rgb);
    title_input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    title_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    title_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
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

    // 2. Optional Project directory input
    Element folder_section = div().flex_col().full_width().gap(10.0f);
    Element folder_heading_group = div().flex_col().gap(4.0f);
    folder_heading_group.child(ui_label(
        "Project directory",
        kModalTypography.section_heading,
        to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    folder_heading_group.child(text("Files in this folder will appear in the project sidebar.")
                                   .text_size(kModalTypography.helper_text)
                                   .text_color(to_bamboo_color(palette.text_3))
                                   .text_wrap(TextWrap::Wrap)
                                   .text_selectable(false));
    folder_section.child(folder_heading_group);

    field::InputProps folder_input_props;
    folder_input_props.name = folder_field_name;
    folder_input_props.value = modal_state.folder_path;
    folder_input_props.placeholder = "/path/to/your/project-folder";
    folder_input_props.size = kModalTypography.input_text;
    folder_input_props.height = kModalInput.single_line_height;
    folder_input_props.padding_x = kModalInput.padding_x;
    folder_input_props.radius = metrics::kRadiusMd;
    folder_input_props.border_width = 1.0f;
    folder_input_props.border_color = TextUtils::format_hex_rgb(palette.field_border.rgb);
    folder_input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    folder_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    folder_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    folder_input_props.disabled = is_busy;

    Element folder_input = field::build(folder_input_props);
    folder_input.grow(1.0f).basis(px(0.0f));
    folder_input.on_text_change([controller, &ui](const std::string& updated_folder) {
        folder_picker_state().clear_hint();
        controller->set_folder_path(updated_folder);
        ui.request_repaint();
    });

    Element browse_button = build_modal_button(
        picker_state.picking ? "Browsing..." : "Browse...",
        palette,
        false,
        true,
        is_busy || picker_state.picking,
        kModalInput.single_line_height,
        kModalTypography.compact_button_text,
        14.0f);
    if (!is_busy && !picker_state.picking) {
        const std::string initial_folder_path = modal_state.folder_path;
        browse_button.on_click([&ui, controller, initial_folder_path]() {
            launch_native_folder_picker(ui, controller, initial_folder_path);
        });
    }

    Element folder_input_row = div().flex().items_center().full_width().gap(8.0f);
    folder_input_row.child(folder_input);
    folder_input_row.child(browse_button);
    folder_section.child(folder_input_row);

    if (picker_state.hint_message.has_value() && !picker_state.hint_message->empty()) {
        folder_section.child(text(*picker_state.hint_message)
                                 .text_size(kModalTypography.helper_text)
                                 .leading(1.4f)
                                 .text_color(to_bamboo_color(palette.text_3))
                                 .text_wrap(TextWrap::Wrap)
                                 .text_selectable(false));
    }
    body_content.child(folder_section);

    // 3. Fill with AI card
    Element autofill_card = div()
                                .flex_col()
                                .full_width()
                                .p(kModalLayout.card_padding)
                                .gap(kModalLayout.card_gap)
                                .rounded(kModalLayout.card_radius)
                                .border(1.0f, to_bamboo_color(palette.border))
                                .bg(to_bamboo_color(palette.elevated));

    Element autofill_intro = div().flex_col().gap(3.0f);
    autofill_intro.child(ui_label(
        "Fill with AI",
        kModalTypography.section_heading,
        to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    autofill_intro.child(
        text("The selected model suggests the title and writing context from the folder’s essay "
             "and/or your description. Additional instructions are left to you.")
            .text_size(kModalTypography.helper_text)
            .leading(1.4f)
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
    brief_input_props.border_color = TextUtils::format_hex_rgb(
        (brief_over_limit ? palette.status_failed : palette.field_border).rgb);
    brief_input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    brief_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    brief_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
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
        true,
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
        autofill_action_row.child(text(*status_note)
                                      .text_size(kModalTypography.helper_text)
                                      .leading(1.4f)
                                      .text_color(to_bamboo_color(
                                          fill_hint.has_value() ? palette.text_3
                                                                : palette.status_completed))
                                      .text_wrap(TextWrap::Wrap)
                                      .grow(1.0f)
                                      .basis(px(180.0f))
                                      .text_selectable(false));
    }
    autofill_card.child(autofill_action_row);
    body_content.child(autofill_card);

    // 4. Writing context card (matches InstructionsView & ProjectContextFields.tsx)
    Element context_card = div()
                               .flex_col()
                               .full_width()
                               .p(kModalLayout.card_padding)
                               .gap(kModalLayout.card_gap)
                               .rounded(kModalLayout.card_radius)
                               .border(1.0f, to_bamboo_color(palette.border))
                               .bg(to_bamboo_color(palette.elevated));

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
    context_card.child(context_header);

    // Voice group
    Element voice_group = div().flex_col().full_width().gap(kModalLayout.group_gap);
    voice_group.child(ui_label(
        "Voice",
        kModalTypography.group_heading,
        to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    Element voice_row = div().flex().items_start().full_width().gap(kModalLayout.row_gap);
    voice_row.child(build_setting_dropdown(
        ui,
        "cowriter.project_modal.tone",
        "Tone",
        kToneChoices,
        modal_state.settings.tone,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_tone) {
            controller->set_tone(chosen_tone);
            ui.request_repaint();
        }));
    voice_row.child(build_setting_dropdown(
        ui,
        "cowriter.project_modal.writing_style",
        "Writing style",
        kWritingStyleChoices,
        modal_state.settings.writing_style,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_style) {
            controller->set_writing_style(chosen_style);
            ui.request_repaint();
        }));
    voice_group.child(voice_row);
    context_card.child(voice_group);

    // The essay group
    Element essay_group = div().flex_col().full_width().gap(kModalLayout.group_gap);
    essay_group.child(ui_label(
        "The essay",
        kModalTypography.group_heading,
        to_bamboo_color(palette.text_2),
        FontWeight::SemiBold));
    Element essay_row_one = div().flex().items_start().full_width().gap(kModalLayout.row_gap);
    essay_row_one.child(build_setting_dropdown(
        ui,
        "cowriter.project_modal.academic_level",
        "Academic level",
        kAcademicLevelChoices,
        modal_state.settings.academic_level,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_level) {
            controller->set_academic_level(chosen_level);
            ui.request_repaint();
        }));
    essay_row_one.child(build_setting_dropdown(
        ui,
        "cowriter.project_modal.language",
        "Language",
        kLanguageChoices,
        modal_state.settings.language,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_language) {
            controller->set_language(chosen_language);
            ui.request_repaint();
        }));
    essay_group.child(essay_row_one);

    Element essay_row_two = div().flex().items_start().full_width().gap(kModalLayout.row_gap);
    essay_row_two.child(build_setting_dropdown(
        ui,
        "cowriter.project_modal.essay_type",
        "Essay type",
        kEssayTypeChoices,
        modal_state.settings.essay_type,
        is_busy,
        palette,
        [controller, &ui](const std::string& chosen_essay_type) {
            controller->set_essay_type(chosen_essay_type);
            ui.request_repaint();
        }));
    essay_row_two.child(div().grow(1.0f).basis(px(0.0f)));
    essay_group.child(essay_row_two);
    context_card.child(essay_group);

    // Additional instructions textarea
    const bool instructions_over_limit =
        TextUtils::utf8_codepoint_count(modal_state.settings.additional_instructions) >
        kProjectModalLimits.max_additional_instructions_length;
    Element instructions_group = div().flex_col().full_width().gap(kModalLayout.field_gap);
    instructions_group.child(build_field_header(
        "Additional instructions",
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
    instructions_input_props.border_color = TextUtils::format_hex_rgb(
        (instructions_over_limit ? palette.status_failed : palette.field_border).rgb);
    instructions_input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    instructions_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    instructions_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    instructions_input_props.disabled = is_busy;

    Element instructions_input = multilineinput::build(instructions_input_props);
    instructions_input.full_width();
    instructions_input.on_text_change(
        [controller, &ui](const std::string& updated_instructions) {
            controller->set_additional_instructions(updated_instructions);
            ui.request_repaint();
        });
    instructions_group.child(instructions_input);
    context_card.child(instructions_group);

    body_content.child(context_card);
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
                         .gap(kModalLayout.footer_gap)
                         .shrink(0.0f);

    if (modal_state.error_message.has_value() && !modal_state.error_message->empty()) {
        Element error_box = div()
                                .full_width()
                                .px(11.0f)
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
        false,
        modal_state.submitting,
        kModalLayout.action_button_height,
        kModalTypography.button_text,
        14.0f);
    if (!modal_state.submitting) {
        cancel_button.on_click(close_modal_if_allowed);
    }
    action_row.child(cancel_button);

    Element continue_button = build_modal_button(
        modal_state.submitting ? "Creating..." : "Continue",
        palette,
        true,
        false,
        !can_create_project,
        kModalLayout.action_button_height,
        kModalTypography.button_text,
        14.0f);
    if (can_create_project) {
        continue_button.on_click([&app_state = app_state_, &ui, controller]() {
            launch_submit(app_state, ui, controller);
        });
    }
    action_row.child(continue_button);

    footer.child(action_row);
    modal_card.child(footer);

    backdrop.child(modal_card);
    return backdrop;
}

}  // namespace cowriter::ui
