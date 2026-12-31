#include "ui/sidebar.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <optional>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "core/prefs.hpp"
#include "core/providers.hpp"
#include "core/text_utils.hpp"
#include "ui/shell.hpp"

extern char** environ;

namespace cowriter::ui {

namespace {

constexpr std::size_t kRecentProjectsLimit = 6;

struct WorkspaceTabSpec {
    WorkspaceTab tab;
    const char* label;
    const char* description;
    const char* icon;
    const char* shortcut_digit;
};

// Exact order from desktop/src/views/project_views.rs (Ctrl+1..6).
constexpr std::array<WorkspaceTabSpec, 6> kWorkspaceTabs = {{
    {WorkspaceTab::Work, "Work", "Your draft, with proofreading", icons::kPen, "1"},
    {WorkspaceTab::Documents, "Documents", "The sources you cite, read page by page", icons::kFile, "2"},
    {WorkspaceTab::Chat, "Chat", "Ask about your sources and draft", icons::kChat, "3"},
    {WorkspaceTab::Memories, "Memories", "What the assistant remembers about this project", icons::kNotebook, "4"},
    {WorkspaceTab::Instructions, "Instructions", "How the chat and proofreader should write", icons::kBrief, "5"},
    {WorkspaceTab::Citations, "Citations", "Claims in your writing and the sources that back them", icons::kCite, "6"},
}};

constexpr const char* kTrashIcon =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M3 4.5h10M6 4.5V3h4v1.5M4.5 4.5l.6 8.5h5.8l.6-8.5" stroke="#fff" stroke-width="1.3" stroke-linecap="round" stroke-linejoin="round"/></svg>)";

struct SidebarUiState {
    bool switcher_open = false;
    bool help_open = false;
    bool workspace_open = true;
    std::optional<std::string> pending_delete_project_id;
};

SidebarUiState& sidebar_ui_state() {
    static SidebarUiState instance;
    return instance;
}

std::atomic<bool> g_delete_in_flight{false};
std::atomic<std::uint64_t> g_delete_version{0};
std::atomic<std::uint64_t> g_delete_painted_version{0};
std::atomic<bool> g_delete_poll_armed{false};

void schedule_delete_poll(bamboo::Ui& ui) {
    const bool needs_poll =
        g_delete_in_flight.load(std::memory_order_acquire) ||
        g_delete_painted_version.load(std::memory_order_acquire) !=
            g_delete_version.load(std::memory_order_acquire);
    if (!needs_poll) {
        return;
    }

    bool expected_armed = false;
    if (!g_delete_poll_armed.compare_exchange_strong(
            expected_armed, true, std::memory_order_acq_rel)) {
        return;
    }

    const std::uint64_t timer_id = ui.schedule_after(0.08f, [&ui]() {
        g_delete_poll_armed.store(false, std::memory_order_release);
        if (g_delete_in_flight.load(std::memory_order_acquire)) {
            schedule_delete_poll(ui);
        }
        ui.request_repaint();
    });
    if (timer_id == 0) {
        g_delete_poll_armed.store(false, std::memory_order_release);
    }
}

void persist_preferences_locked(const AppState& state) {
    DesktopPrefs preferences = load_prefs();
    preferences.last_project_id = state.selected_project_id;
    preferences.last_connection_id = state.selected_connection_id;
    preferences.last_model_id = state.selected_model_id;
    preferences.appearance = state.dark_mode ? "dark" : "light";
    preferences.sidebar_collapsed = state.sidebar_collapsed;
    preferences.chat_stats_open = state.show_chat_stats;
    preferences.zoom = app_zoom();
    save_prefs(preferences);
}

void start_delete_project(AppState& state, bamboo::Ui& ui, const std::string& project_id) {
    if (project_id.empty()) {
        return;
    }
    if (g_delete_in_flight.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    std::shared_ptr<CowriterApi> api_client;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        api_client = state.api;
        if (!api_client) {
            g_delete_in_flight.store(false, std::memory_order_release);
            return;
        }
        state.last_error.reset();
    }

    SidebarUiState& menu_state = sidebar_ui_state();
    menu_state.pending_delete_project_id.reset();
    menu_state.switcher_open = false;

    schedule_delete_poll(ui);
    ui.request_repaint();

    std::thread([&state, api_client = std::move(api_client), project_id]() {
        const EmptyResult delete_result = api_client->delete_project(project_id);
        {
            std::lock_guard<std::mutex> lock(state.mu);
            if (delete_result.ok()) {
                state.projects.erase(
                    std::remove_if(
                        state.projects.begin(),
                        state.projects.end(),
                        [&project_id](const Project& project) {
                            return project.id == project_id;
                        }),
                    state.projects.end());
                state.documents_by_project.erase(project_id);
                state.stats_by_project.erase(project_id);
                if (state.selected_project_id.has_value() &&
                    *state.selected_project_id == project_id) {
                    state.selected_project_id.reset();
                    state.active_tab = WorkspaceTab::Landing;
                    state.settings_open = false;
                }
                state.last_error.reset();
                persist_preferences_locked(state);
            } else {
                state.last_error =
                    delete_result.error.has_value() &&
                            TextUtils::has_non_whitespace(delete_result.error->message)
                        ? delete_result.error->message
                        : std::string("Failed to delete project");
            }
        }
        g_delete_version.fetch_add(1, std::memory_order_acq_rel);
        g_delete_in_flight.store(false, std::memory_order_release);
    }).detach();
}

}  // namespace

bool close_sidebar_popovers() {
    SidebarUiState& local_ui = sidebar_ui_state();
    const bool had_open_popover = local_ui.switcher_open || local_ui.help_open;
    local_ui.switcher_open = false;
    local_ui.help_open = false;
    local_ui.pending_delete_project_id.reset();
    return had_open_popover;
}

namespace {

struct SidebarProjectSummary {
    std::string id;
    std::string title;
    std::optional<std::string> path;
    bool path_missing = false;
};

struct ModelSummary {
    std::string name;
    std::string id;
    bool local = false;
    bool no_tools = false;
};

bool directory_exists(const std::optional<std::string>& raw_path) {
    if (!raw_path.has_value()) {
        return false;
    }
    const std::string trimmed_path = TextUtils::trim(*raw_path);
    if (trimmed_path.empty()) {
        return false;
    }
    std::error_code filesystem_error;
    return std::filesystem::is_directory(trimmed_path, filesystem_error) && !filesystem_error;
}

void open_directory_in_file_manager(const std::string& raw_path) {
    const std::string trimmed_path = TextUtils::trim(raw_path);
    if (trimmed_path.empty()) {
        return;
    }
    std::error_code filesystem_error;
    if (!std::filesystem::is_directory(trimmed_path, filesystem_error) || filesystem_error) {
        return;
    }

    const std::string normalized_path =
        std::filesystem::path(trimmed_path).lexically_normal().string();
    constexpr const char* kOpenCommand = "xdg-open";
    std::vector<char> command_buffer(kOpenCommand, kOpenCommand + std::strlen(kOpenCommand) + 1);
    std::vector<char> path_buffer(normalized_path.begin(), normalized_path.end());
    path_buffer.push_back('\0');
    char* const argv[] = {command_buffer.data(), path_buffer.data(), nullptr};

    posix_spawn_file_actions_t file_actions;
    const bool file_actions_initialized = (posix_spawn_file_actions_init(&file_actions) == 0);
    if (file_actions_initialized) {
        posix_spawn_file_actions_addopen(&file_actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&file_actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&file_actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    }

    pid_t child_pid = -1;
    const int spawn_status = posix_spawnp(
        &child_pid,
        kOpenCommand,
        file_actions_initialized ? &file_actions : nullptr,
        nullptr,
        argv,
        environ);
    if (file_actions_initialized) {
        posix_spawn_file_actions_destroy(&file_actions);
    }

    if (spawn_status == 0 && child_pid > 0) {
        std::thread([child_pid]() {
            int child_status = 0;
            while (waitpid(child_pid, &child_status, 0) < 0 && errno == EINTR) {
            }
        }).detach();
    }
}

bamboo::Element build_status_dot(const Palette& palette, bamboo::Color dot_color) {
    using namespace bamboo;
    return div()
        .absolute()
        .top(-3.0f)
        .right(-4.0f)
        .size(px(8.0f), px(8.0f))
        .rounded_full()
        .bg(dot_color)
        .border(2.0f, to_bamboo_color(palette.sidebar));
}

bamboo::Element build_menu_panel(const Palette& palette, float width) {
    using namespace bamboo;
    return div()
        .flex_col()
        .w(px(width))
        .rounded(metrics::kRadiusPane)
        .border(1.0f, to_bamboo_color(palette.dialog_border))
        .bg(to_bamboo_color(palette.elevated))
        .shadow_md()
        .index(50);
}

bamboo::Element build_menu_header(const char* title, const Palette& palette) {
    using namespace bamboo;
    Element wrapper = div().flex_col().full_width().shrink(0.0f);
    Element header = div()
                         .flex()
                         .items_center()
                         .h(px(38.0f))
                         .px(12.0f)
                         .full_width()
                         .shrink(0.0f);
    header.child(ui_label(title, 12.5f, to_bamboo_color(with_alpha(palette.text_3, 60))));
    wrapper.child(header);
    wrapper.child(
        div().h(px(1.0f)).full_width().bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
    return wrapper;
}

bamboo::Element build_menu_item(
    const char* icon_svg,
    const std::string& label,
    const Palette& palette,
    std::function<void()> on_click) {
    using namespace bamboo;
    Element item = div()
                       .flex()
                       .items_center()
                       .gap(10.0f)
                       .h(px(36.0f))
                       .px(10.0f)
                       .full_width()
                       .rounded(metrics::kRadiusControl)
                       .cursor(Cursor::Hand);
    Style hover_style = item.style();
    hover_style.bg = to_bamboo_color(palette.hover);
    item.hover_style(hover_style);
    if (icon_svg != nullptr) {
        item.child(svg_icon(icon_svg, 15.0f, to_bamboo_color(palette.text_2)));
    }
    item.child(ui_label(label, 13.5f, to_bamboo_color(palette.text))
                   .grow(1.0f)
                   .basis(px(0.0f))
                   .ellipsis());
    item.on_click(std::move(on_click));
    return item;
}

bamboo::Element build_icon_button(
    const char* icon_svg,
    float icon_size,
    bool active,
    const Palette& palette,
    std::function<void()> on_click) {
    using namespace bamboo;
    Element button = div()
                         .flex()
                         .items_center()
                         .justify_center()
                         .size(px(36.0f), px(36.0f))
                         .rounded(metrics::kRadiusMd)
                         .bg(active ? to_bamboo_color(palette.hover) : colors::transparent)
                         .cursor(Cursor::Hand)
                         .shrink(0.0f);
    Style hover_style = button.style();
    hover_style.bg = to_bamboo_color(palette.hover);
    button.hover_style(hover_style);
    button.child(svg_icon(icon_svg, icon_size, to_bamboo_color(active ? palette.text : palette.text_2)));
    button.on_click(std::move(on_click));
    return button;
}

bamboo::Element build_switcher_menu(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& palette,
    bool collapsed,
    const SidebarProjectSummary& active_project,
    const std::vector<SidebarProjectSummary>& all_projects) {
    using namespace bamboo;

    Element panel = build_menu_panel(palette, 276.0f);
    panel.max_h(px(420.0f));
    panel.child(build_menu_header("Switch project", palette));

    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.mode = ScrollbarMode::Auto;
    scroll_options.width = 4.0f;
    scroll_options.reserve_space = false;

    Element list = div()
                       .flex_col()
                       .gap(2.0f)
                       .p(5.0f)
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .scroll_options(scroll_options)
                       .scroll_key("cowriter_switcher_menu_scroll");

    if (active_project.path_missing) {
        Element missing_box = div()
                                  .flex_col()
                                  .gap(4.0f)
                                  .p(8.0f)
                                  .rounded(metrics::kRadiusMd)
                                  .bg(to_bamboo_color(palette.warning_surface()));
        missing_box.style().margin.bottom = 4.0f;
        Element missing_title = div().flex().items_center().gap(6.0f);
        missing_title.child(
            svg_icon(icons::kWarning, 14.0f, to_bamboo_color(palette.status_warning)));
        missing_title.child(ui_label(
            "Folder not found", 12.5f, to_bamboo_color(palette.status_warning), FontWeight::SemiBold));
        missing_box.child(missing_title);
        if (active_project.path.has_value() && !active_project.path->empty()) {
            missing_box.child(
                ui_label(format_display_path(*active_project.path), 12.0f, to_bamboo_color(palette.text_3))
                    .ellipsis());
        }
        list.child(missing_box);
    }

    Element category = div().px(10.0f).pt(8.0f).pb(3.0f);
    category.child(
        ui_label("Recent projects", 11.0f, to_bamboo_color(palette.text_3), FontWeight::Medium));
    list.child(category);

    std::size_t shown_count = 0;
    for (const auto& project : all_projects) {
        if (project.id == active_project.id) continue;
        if (shown_count >= kRecentProjectsLimit) break;
        const std::string target_id = project.id;
        list.child(build_menu_item(nullptr, project.title, palette, [&state, &ui, target_id]() {
            sidebar_ui_state().switcher_open = false;
            sidebar_ui_state().pending_delete_project_id.reset();
            select_project_and_open(state, ui, target_id);
        }));
        ++shown_count;
    }
    if (shown_count == 0) {
        list.child(
            div().px(10.0f).py(8.0f).child(ui_label("No other projects yet", 13.0f, to_bamboo_color(palette.text_3))));
    }

    list.child(div().h(px(1.0f)).my(4.0f).full_width().bg(to_bamboo_color(palette.border_soft)));
    if (!active_project.path_missing && directory_exists(active_project.path)) {
        const std::string folder_to_open = *active_project.path;
        list.child(build_menu_item(icons::kFolder, "Open folder", palette, [&ui, folder_to_open]() {
            sidebar_ui_state().switcher_open = false;
            sidebar_ui_state().pending_delete_project_id.reset();
            open_directory_in_file_manager(folder_to_open);
            ui.request_repaint();
        }));
    }
    list.child(build_menu_item(icons::kProjects, "All projects", palette, [&state, &ui]() {
        sidebar_ui_state().switcher_open = false;
        sidebar_ui_state().pending_delete_project_id.reset();
        open_landing(state, ui);
    }));
    list.child(build_menu_item(icons::kFolderPlus, "New project", palette, [&state, &ui]() {
        sidebar_ui_state().switcher_open = false;
        sidebar_ui_state().pending_delete_project_id.reset();
        open_new_project_modal(state, ui);
    }));

    if (!active_project.id.empty()) {
        list.child(div().h(px(1.0f)).my(4.0f).full_width().bg(to_bamboo_color(palette.border_soft)));
        const SidebarUiState& menu_state = sidebar_ui_state();
        const bool is_confirming_delete =
            menu_state.pending_delete_project_id.has_value() &&
            *menu_state.pending_delete_project_id == active_project.id;
        const bool delete_in_flight = g_delete_in_flight.load(std::memory_order_acquire);
        const std::string target_project_id = active_project.id;

        if (is_confirming_delete) {
            Element confirmation_box = div()
                                           .flex_col()
                                           .gap(8.0f)
                                           .p(8.0f)
                                           .full_width()
                                           .rounded(metrics::kRadiusMd)
                                           .border(1.0f, to_bamboo_color(palette.danger_border))
                                           .bg(to_bamboo_color(palette.danger_surface));
            confirmation_box.child(ui_label(
                "Delete this project?",
                12.5f,
                to_bamboo_color(palette.danger),
                FontWeight::SemiBold));

            Element button_row = div().flex().items_center().gap(6.0f).full_width();

            Element keep_button = div()
                                      .flex()
                                      .items_center()
                                      .justify_center()
                                      .h(px(28.0f))
                                      .grow(1.0f)
                                      .basis(px(0.0f))
                                      .rounded(metrics::kRadiusControl)
                                      .border(1.0f, to_bamboo_color(palette.border))
                                      .bg(to_bamboo_color(palette.elevated))
                                      .cursor(Cursor::Hand);
            Style keep_hover = keep_button.style();
            keep_hover.bg = to_bamboo_color(palette.hover);
            keep_button.hover_style(keep_hover);
            keep_button.child(
                ui_label("Keep", 12.5f, to_bamboo_color(palette.text), FontWeight::Medium));
            keep_button.on_click([&ui]() {
                sidebar_ui_state().pending_delete_project_id.reset();
                ui.request_repaint();
            });
            button_row.child(keep_button);

            Element confirm_button = div()
                                         .flex()
                                         .items_center()
                                         .justify_center()
                                         .h(px(28.0f))
                                         .grow(1.0f)
                                         .basis(px(0.0f))
                                         .rounded(metrics::kRadiusControl)
                                         .border(1.0f, to_bamboo_color(palette.danger_border))
                                         .bg(to_bamboo_color(palette.danger_surface))
                                         .cursor(delete_in_flight ? Cursor::Arrow : Cursor::Hand);
            if (!delete_in_flight) {
                Style confirm_hover = confirm_button.style();
                confirm_hover.bg = to_bamboo_color(palette.danger_border);
                confirm_button.hover_style(confirm_hover);
                confirm_button.on_click([&state, &ui, target_project_id]() {
                    start_delete_project(state, ui, target_project_id);
                });
            }
            confirm_button.child(ui_label(
                delete_in_flight ? "Deleting\xE2\x80\xA6" : "Delete",
                12.5f,
                to_bamboo_color(palette.danger),
                FontWeight::SemiBold));
            button_row.child(confirm_button);

            confirmation_box.child(button_row);
            list.child(confirmation_box);
        } else {
            Element delete_item = div()
                                      .flex()
                                      .items_center()
                                      .gap(10.0f)
                                      .h(px(36.0f))
                                      .px(10.0f)
                                      .full_width()
                                      .rounded(metrics::kRadiusControl)
                                      .cursor(delete_in_flight ? Cursor::Arrow : Cursor::Hand);
            if (!delete_in_flight) {
                Style delete_hover = delete_item.style();
                delete_hover.bg = to_bamboo_color(palette.danger_surface);
                delete_item.hover_style(delete_hover);
                delete_item.on_click([&ui, target_project_id]() {
                    sidebar_ui_state().pending_delete_project_id = target_project_id;
                    ui.request_repaint();
                });
            }
            delete_item.child(svg_icon(kTrashIcon, 15.0f, to_bamboo_color(palette.danger)));
            delete_item.child(ui_label(
                                  delete_in_flight ? "Deleting\xE2\x80\xA6" : "Delete project",
                                  13.5f,
                                  to_bamboo_color(palette.danger))
                                  .grow(1.0f)
                                  .basis(px(0.0f))
                                  .ellipsis());
            list.child(delete_item);
        }
    }

    panel.child(list);

    Element anchor = div().absolute().index(50);
    if (collapsed) {
        anchor.top(0.0f).left(metrics::kSidebarRailWidth + 4.0f);
    } else {
        anchor.top(40.0f).left(8.0f);
    }
    anchor.child(panel);
    return anchor;
}

bamboo::Element build_help_popover(
    bamboo::Ui& ui,
    const Palette& palette,
    bool collapsed) {
    using namespace bamboo;

    Element panel = build_menu_panel(palette, 320.0f);
    panel.p(14.0f).gap(4.0f);

    auto add_heading = [&](const char* heading_text) {
        Element heading = div();
        heading.style().margin.top = 6.0f;
        heading.style().margin.bottom = 4.0f;
        heading.child(
            ui_label(heading_text, 12.0f, to_bamboo_color(palette.text_3), FontWeight::SemiBold));
        panel.child(heading);
    };

    add_heading("Tabs");
    for (const auto& spec : kWorkspaceTabs) {
        Element row = div().flex().items_start().gap(10.0f).py(4.0f).full_width();
        Element icon_wrap = div();
        icon_wrap.style().margin.top = 2.0f;
        icon_wrap.child(svg_icon(spec.icon, 15.0f, to_bamboo_color(palette.text_2)));
        row.child(icon_wrap);
        Element copy = div().flex_col().gap(1.0f).grow(1.0f).basis(px(0.0f));
        copy.child(ui_label(spec.label, 13.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
        copy.child(ui_label(spec.description, 12.0f, to_bamboo_color(palette.text_3)));
        row.child(copy);
        row.child(shortcut_chips({"Ctrl", spec.shortcut_digit}, palette));
        panel.child(row);
    }

    add_heading("Shortcuts");
    auto add_key_row = [&](const char* label, std::initializer_list<std::string_view> keys) {
        Element row = div()
                          .flex()
                          .items_center()
                          .justify_between()
                          .gap(12.0f)
                          .py(3.0f)
                          .full_width();
        row.child(ui_label(label, 12.5f, to_bamboo_color(palette.text_2)));
        row.child(shortcut_chips(keys, palette));
        panel.child(row);
    };
    add_key_row("Show or hide the sidebar", {"Ctrl", "\\"});
    add_key_row("Go to a tab", {"Ctrl", "1–6"});
    add_key_row("Start a new project", {"Ctrl", "N"});
    add_key_row("Open settings", {"Ctrl", ","});

    Element close_button = div()
                               .flex()
                               .items_center()
                               .justify_center()
                               .h(px(32.0f))
                               .full_width()
                               .rounded(metrics::kRadiusControl)
                               .border(1.0f, to_bamboo_color(palette.border))
                               .cursor(Cursor::Hand);
    close_button.style().margin.top = 10.0f;
    Style close_hover = close_button.style();
    close_hover.bg = to_bamboo_color(palette.hover);
    close_button.hover_style(close_hover);
    close_button.child(ui_label("Close", 13.0f, to_bamboo_color(palette.text), FontWeight::Medium));
    close_button.on_click([&ui]() {
        sidebar_ui_state().help_open = false;
        ui.request_repaint();
    });
    panel.child(close_button);

    Element anchor = div()
                         .absolute()
                         .bottom(8.0f)
                         .left((collapsed ? metrics::kSidebarRailWidth : metrics::kSidebarWidth) + 4.0f)
                         .index(50);
    anchor.child(panel);
    return anchor;
}

bamboo::Element build_tab_row(
    bamboo::Ui& ui,
    AppState& state,
    const WorkspaceTabSpec& spec,
    bool active,
    bool collapsed,
    float icon_size,
    bool show_running,
    bool show_unsaved,
    const Palette& palette) {
    using namespace bamboo;

    Element glyph_box = div().shrink(0.0f);
    glyph_box.child(svg_icon(
        spec.icon, icon_size, to_bamboo_color(active ? palette.accent : palette.text_2)));
    if (collapsed && show_running) {
        glyph_box.child(build_status_dot(palette, to_bamboo_color(palette.status_running)));
    } else if (collapsed && show_unsaved) {
        glyph_box.child(build_status_dot(palette, to_bamboo_color(palette.status_warning)));
    }

    Element row = div()
                      .flex()
                      .items_center()
                      .rounded(metrics::kRadiusMd)
                      .cursor(Cursor::Hand)
                      .bg(active ? to_bamboo_color(palette.accent_surface()) : colors::transparent);
    if (collapsed) {
        row.size(px(36.0f), px(36.0f)).justify_center();
    } else {
        row.full_width().h(px(30.0f)).gap(9.0f).px(10.0f);
    }

    if (!active) {
        Style hover_style = row.style();
        hover_style.bg = to_bamboo_color(palette.hover);
        row.hover_style(hover_style);
    }

    row.child(glyph_box);
    if (!collapsed) {
        row.child(ui_label(
                      spec.label,
                      13.5f,
                      to_bamboo_color(active ? palette.text : palette.text_2),
                      active ? FontWeight::Medium : FontWeight::Regular)
                      .grow(1.0f)
                      .basis(px(0.0f))
                      .ellipsis());
        if (show_running) {
            row.child(svg_icon(icons::kStatusRunning, 14.0f, to_bamboo_color(palette.status_running)));
        } else if (show_unsaved) {
            row.child(div()
                          .size(px(7.0f), px(7.0f))
                          .shrink(0.0f)
                          .rounded_full()
                          .bg(to_bamboo_color(palette.status_warning)));
        }
    }

    const WorkspaceTab target_tab = spec.tab;
    row.on_click([&state, &ui, target_tab]() {
        sidebar_ui_state().switcher_open = false;
        sidebar_ui_state().help_open = false;
        select_workspace_tab(state, ui, target_tab);
    });
    return row;
}

}  // namespace

SidebarView::SidebarView(AppState& state) : state_(state) {}

bamboo::Element SidebarView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    g_delete_painted_version.store(
        g_delete_version.load(std::memory_order_acquire), std::memory_order_release);
    schedule_delete_poll(ui);

    Palette palette;
    WorkspaceTab active_tab = WorkspaceTab::Work;
    bool settings_open = false;
    bool collapsed = false;
    std::optional<SidebarProjectSummary> active_project;
    std::vector<SidebarProjectSummary> all_projects;
    std::optional<ModelSummary> model_summary;
    bool chat_streaming = false;
    bool work_dirty = false;

    AppState& state = state_;
    std::optional<Project> selected_project_copy;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        palette = state.palette();
        settings_open = state.settings_open || state.active_tab == WorkspaceTab::Settings;
        active_tab = settings_open ? WorkspaceTab::Settings : state.active_tab;
        chat_streaming = state.chat_streaming;

        all_projects.reserve(state.projects.size());
        for (const auto& project : state.projects) {
            SidebarProjectSummary summary{
                project.id, project.title, project.path, project.path_missing};
            if (state.selected_project_id.has_value() && *state.selected_project_id == project.id) {
                active_project = summary;
                selected_project_copy = project;
            }
            all_projects.push_back(std::move(summary));
        }

        const ProviderConnection* active_connection = nullptr;
        if (state.selected_connection_id.has_value()) {
            for (const auto& connection : state.connections) {
                if (connection.id == *state.selected_connection_id) {
                    active_connection = &connection;
                    break;
                }
            }
        } else if (!state.connections.empty()) {
            active_connection = &state.connections.front();
        }

        if (active_connection != nullptr) {
            ModelSummary summary;
            summary.local = (active_connection->provider_id == "ollama");
            if (state.selected_model_id.has_value() && !state.selected_model_id->empty()) {
                summary.id = *state.selected_model_id;
                summary.name = *state.selected_model_id;
                const auto models_it = state.models_by_connection.find(active_connection->id);
                if (models_it != state.models_by_connection.end()) {
                    for (const auto& model : models_it->second) {
                        if (model.id == *state.selected_model_id) {
                            summary.name =
                                (model.name.has_value() && !model.name->empty())
                                    ? *model.name
                                    : model.id;
                            summary.no_tools = !model.can_use_tools();
                            break;
                        }
                    }
                }
            } else {
                summary.name = providers::provider_display_name(active_connection->provider_id);
                summary.id = active_connection->provider_id;
            }
            model_summary = std::move(summary);
        }
    }

    collapsed = is_sidebar_effectively_collapsed(state, ui.width());

    if (state.work_controller && selected_project_copy.has_value()) {
        work_dirty = state.work_controller->snapshot(*selected_project_copy).dirty;
    }

    if (!active_project.has_value()) {
        active_project = SidebarProjectSummary{"", "Cowriter", std::nullopt, false};
    }

    const float sidebar_width = collapsed ? metrics::kSidebarRailWidth : metrics::kSidebarWidth;
    const float icon_size = collapsed ? 18.0f : 16.0f;
    SidebarUiState& local_ui = sidebar_ui_state();

    Element sidebar = div()
                          .flex_col()
                          .w(px(sidebar_width))
                          .h(pct(100.0f))
                          .shrink(0.0f)
                          .bg(to_bamboo_color(palette.sidebar));

    // Top 42px header row with project switcher.
    Element header_row = div()
                             .flex()
                             .items_center()
                             .h(px(metrics::kHeaderHeight))
                             .px(8.0f)
                             .full_width()
                             .shrink(0.0f);
    if (collapsed) {
        header_row.justify_center();
    }

    Element switcher = div()
                           .flex()
                           .items_center()
                           .gap(7.0f)
                           .h(px(34.0f))
                           .rounded(metrics::kRadiusMd)
                           .bg(local_ui.switcher_open ? to_bamboo_color(palette.hover)
                                                      : colors::transparent)
                           .cursor(Cursor::Hand);
    Style switcher_hover = switcher.style();
    switcher_hover.bg = to_bamboo_color(palette.hover);
    switcher.hover_style(switcher_hover);

    if (collapsed) {
        switcher.size(px(36.0f), px(36.0f)).justify_center();
        Element quill_wrap = div();
        quill_wrap.child(svg_icon(icons::kQuill, 22.0f, to_bamboo_color(palette.accent)));
        if (active_project->path_missing) {
            quill_wrap.child(build_status_dot(palette, to_bamboo_color(palette.status_warning)));
        }
        switcher.child(quill_wrap);
    } else {
        switcher.full_width().pl(6.0f).pr(8.0f);
        Element quill_wrap = div().shrink(0.0f);
        quill_wrap.child(svg_icon(icons::kQuill, 19.0f, to_bamboo_color(palette.accent)));
        if (active_project->path_missing) {
            quill_wrap.child(build_status_dot(palette, to_bamboo_color(palette.status_warning)));
        }
        switcher.child(quill_wrap);
        switcher.child(ui_label(
                           active_project->title,
                           13.5f,
                           to_bamboo_color(palette.text),
                           FontWeight::SemiBold)
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .ellipsis());
        switcher.child(ui_label("▾", 10.0f, to_bamboo_color(palette.text_3)));
    }
    switcher.on_click([&ui]() {
        SidebarUiState& menu_state = sidebar_ui_state();
        menu_state.switcher_open = !menu_state.switcher_open;
        if (!menu_state.switcher_open) {
            menu_state.pending_delete_project_id.reset();
        }
        menu_state.help_open = false;
        ui.request_repaint();
    });
    header_row.child(switcher);
    sidebar.child(header_row);

    // Main scrollable tabs area.
    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.mode = ScrollbarMode::Auto;
    scroll_options.width = 4.0f;
    scroll_options.reserve_space = false;

    Element main_area = div()
                            .flex_col()
                            .grow(1.0f)
                            .basis(px(0.0f))
                            .scroll_options(scroll_options)
                            .scroll_key("cowriter_sidebar_tabs");

    if (collapsed) {
        Element rail_list = div().flex_col().items_center().gap(2.0f).py(8.0f).px(8.0f);
        for (const auto& spec : kWorkspaceTabs) {
            const bool is_active = !settings_open && active_tab == spec.tab;
            const bool show_running = (spec.tab == WorkspaceTab::Chat && chat_streaming);
            const bool show_unsaved = (spec.tab == WorkspaceTab::Work && work_dirty);
            rail_list.child(build_tab_row(
                ui, state_, spec, is_active, true, icon_size, show_running, show_unsaved, palette));
        }
        main_area.child(rail_list);
    } else {
        Element expanded_list = div().flex_col().px(8.0f).pb(12.0f).gap(1.0f);

        Element section_header = div()
                                     .flex()
                                     .items_center()
                                     .gap(5.0f)
                                     .px(10.0f)
                                     .pt(6.0f)
                                     .pb(4.0f)
                                     .cursor(Cursor::Hand);
        section_header.child(ui_label(
            "Workspace", 11.5f, to_bamboo_color(palette.text_3), FontWeight::Medium));
        section_header.child(ui_label(
            local_ui.workspace_open ? "▾" : "▸", 9.0f, to_bamboo_color(palette.text_3)));
        section_header.on_click([&ui]() {
            sidebar_ui_state().workspace_open = !sidebar_ui_state().workspace_open;
            ui.request_repaint();
        });
        expanded_list.child(section_header);

        if (local_ui.workspace_open) {
            for (const auto& spec : kWorkspaceTabs) {
                const bool is_active = !settings_open && active_tab == spec.tab;
                const bool show_running = (spec.tab == WorkspaceTab::Chat && chat_streaming);
                const bool show_unsaved = (spec.tab == WorkspaceTab::Work && work_dirty);
                expanded_list.child(build_tab_row(
                    ui, state_, spec, is_active, false, icon_size, show_running, show_unsaved, palette));
            }
        }
        main_area.child(expanded_list);
    }

    sidebar.child(main_area);

    // Footer: model button + Settings, theme, Help, collapse toggle.
    sidebar.child(
        div().h(px(1.0f)).full_width().bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
    Element footer = div()
                         .flex_col()
                         .gap(4.0f)
                         .p(8.0f)
                         .full_width()
                         .shrink(0.0f);
    if (collapsed) {
        footer.items_center();
    }

    const bool warn_no_tools = model_summary.has_value() && model_summary->no_tools;
    const char* model_icon = icons::kLocal;
    const char* model_subtitle = "Choose a chat model";
    if (model_summary.has_value()) {
        if (model_summary->no_tools) {
            model_icon = icons::kWarning;
            model_subtitle = "Can't use tools: choose another";
        } else if (model_summary->local) {
            model_icon = icons::kLocal;
            model_subtitle = "On this computer";
        } else {
            model_icon = icons::kCloud;
            model_subtitle = "Online service";
        }
    }

    Element model_button = div()
                               .flex()
                               .items_center()
                               .rounded(metrics::kRadiusMd)
                               .cursor(Cursor::Hand);
    if (collapsed) {
        model_button.size(px(38.0f), px(38.0f)).justify_center();
    } else {
        model_button.full_width().gap(10.0f).px(10.0f).py(6.0f);
    }
    Style model_hover = model_button.style();
    model_hover.bg = to_bamboo_color(palette.hover);
    model_button.hover_style(model_hover);
    model_button.child(svg_icon(
        model_icon,
        icon_size,
        to_bamboo_color(warn_no_tools ? palette.status_warning : palette.text_2)));
    if (!collapsed) {
        Element text_col = div().flex_col().gap(1.0f).grow(1.0f).basis(px(0.0f));
        text_col.child(ui_label(
                           model_summary.has_value() ? model_summary->name
                                                     : std::string("No chat model chosen"),
                           12.5f,
                           to_bamboo_color(model_summary.has_value() ? palette.text : palette.text_2),
                           model_summary.has_value() ? FontWeight::Medium : FontWeight::Regular)
                           .ellipsis());
        text_col.child(ui_label(
                           model_subtitle,
                           12.0f,
                           to_bamboo_color(warn_no_tools ? palette.status_warning : palette.text_3))
                           .ellipsis());
        model_button.child(text_col);
    }
    model_button.on_click([&state, &ui]() { toggle_settings(state, ui); });
    footer.child(model_button);

    Element controls_row = collapsed
                               ? div().flex_col().items_center().gap(2.0f)
                               : div().flex().items_center().gap(2.0f).full_width();

    if (collapsed) {
        controls_row.child(build_icon_button(
            icons::kSettings, icon_size, settings_open, palette, [&state, &ui]() {
                toggle_settings(state, ui);
            }));
    } else {
        Element settings_button = div()
                                      .flex()
                                      .items_center()
                                      .gap(10.0f)
                                      .h(px(36.0f))
                                      .px(10.0f)
                                      .grow(1.0f)
                                      .basis(px(0.0f))
                                      .rounded(metrics::kRadiusMd)
                                      .bg(settings_open ? to_bamboo_color(palette.hover)
                                                        : colors::transparent)
                                      .cursor(Cursor::Hand);
        Style settings_hover = settings_button.style();
        settings_hover.bg = to_bamboo_color(palette.hover);
        settings_button.hover_style(settings_hover);
        settings_button.child(svg_icon(
            icons::kSettings,
            icon_size,
            to_bamboo_color(settings_open ? palette.text : palette.text_2)));
        settings_button.child(ui_label(
            "Settings",
            13.5f,
            to_bamboo_color(settings_open ? palette.text : palette.text_2)));
        settings_button.on_click([&state, &ui]() { toggle_settings(state, ui); });
        controls_row.child(settings_button);
    }

    controls_row.child(build_icon_button(
        icons::kAppearance, icon_size, false, palette, [&state, &ui]() {
            toggle_dark_mode(state, ui);
        }));
    controls_row.child(build_icon_button(
        icons::kHelp, icon_size, local_ui.help_open, palette, [&ui]() {
            SidebarUiState& menu_state = sidebar_ui_state();
            menu_state.help_open = !menu_state.help_open;
            menu_state.switcher_open = false;
            ui.request_repaint();
        }));
    controls_row.child(build_icon_button(
        icons::kPanel, icon_size, false, palette, [&state, &ui]() {
            toggle_sidebar_collapsed(state, ui);
        }));

    footer.child(controls_row);
    sidebar.child(footer);

    // Floating popovers anchored outside the sidebar.
    if (local_ui.switcher_open) {
        sidebar.child(
            build_switcher_menu(ui, state, palette, collapsed, *active_project, all_projects));
    }
    if (local_ui.help_open) {
        sidebar.child(build_help_popover(ui, palette, collapsed));
    }
    return sidebar;
}

bamboo::Element build_sidebar(bamboo::Ui& ui, AppState& state) {
    return SidebarView(state).render(ui);
}

}  // namespace cowriter::ui
