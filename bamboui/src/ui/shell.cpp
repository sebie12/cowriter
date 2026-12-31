#include "ui/shell.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_set>

#include "core/prefs.hpp"
#include "core/text_utils.hpp"
#include "ui/chat_view.hpp"
#include "ui/citations_view.hpp"
#include "ui/documents_view.hpp"
#include "ui/instructions_view.hpp"
#include "ui/landing.hpp"
#include "ui/project_modal_view.hpp"
#include "ui/settings_view.hpp"
#include "ui/sidebar.hpp"
#include "ui/work_view.hpp"

namespace cowriter::ui {

namespace {

std::atomic<int> g_inflight_fetches{0};
std::atomic<std::uint64_t> g_fetch_version{0};
std::atomic<std::uint64_t> g_painted_version{0};
std::atomic<bool> g_poll_armed{false};

std::mutex g_initialization_mutex;
std::unordered_set<const AppState*> g_initialized_states;

void schedule_background_poll(bamboo::Ui& ui) {
    const bool needs_poll =
        g_inflight_fetches.load(std::memory_order_acquire) > 0 ||
        g_painted_version.load(std::memory_order_acquire) !=
            g_fetch_version.load(std::memory_order_acquire);
    if (!needs_poll) return;

    bool expected_armed = false;
    if (!g_poll_armed.compare_exchange_strong(expected_armed, true, std::memory_order_acq_rel)) {
        return;
    }

    const std::uint64_t timer_id = ui.schedule_after(0.08f, [&ui]() {
        g_poll_armed.store(false, std::memory_order_release);
        ui.request_repaint();
    });
    if (timer_id == 0) {
        g_poll_armed.store(false, std::memory_order_release);
    }
}

void persist_preferences_locked(const AppState& state) {
    DesktopPrefs preferences;
    preferences.last_project_id = state.selected_project_id;
    preferences.last_connection_id = state.selected_connection_id;
    preferences.last_model_id = state.selected_model_id;
    preferences.appearance = state.dark_mode ? "dark" : "light";
    preferences.sidebar_collapsed = state.sidebar_collapsed;
    save_prefs(preferences);
}

void ensure_initial_load(AppState& state, bamboo::Ui& ui) {
    {
        std::lock_guard<std::mutex> lock(g_initialization_mutex);
        if (!g_initialized_states.insert(&state).second) {
            return;
        }
    }

    bool should_load = false;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        should_load = state.api != nullptr && !state.loading_projects &&
                      state.projects.empty() && state.supported_providers.empty() &&
                      state.connections.empty();
    }
    if (should_load) {
        trigger_refresh(state, ui, true);
    }
}

// Faithful port of desktop/src/views/landing.rs::error_banner.
bamboo::Element build_floating_error_banner(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& palette,
    const std::string& error_message) {
    using namespace bamboo;

    Element overlay = div()
                          .absolute()
                          .top(12.0f)
                          .left(0.0f)
                          .right(0.0f)
                          .flex()
                          .justify_center()
                          .index(40);

    Element banner = div()
                         .flex()
                         .items_center()
                         .gap(10.0f)
                         .max_w(px(680.0f))
                         .mx(16.0f)
                         .px(12.0f)
                         .py(9.0f)
                         .border(1.0f, to_bamboo_color(palette.danger_border))
                         .rounded(metrics::kRadiusMd)
                         .bg(to_bamboo_color(palette.danger_surface))
                         .cursor(Cursor::Hand);

    banner.child(ui_label(error_message, 12.0f, to_bamboo_color(palette.danger))
                     .grow(1.0f)
                     .basis(px(0.0f)));
    banner.child(svg_icon(icons::kClose, 12.0f, to_bamboo_color(palette.danger)));
    banner.on_click([&state, &ui]() {
        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.last_error.reset();
        }
        ui.request_repaint();
    });

    overlay.child(banner);
    return overlay;
}

}  // namespace

bamboo::Color to_bamboo_color(RgbHex color) {
    if (color.alpha == 255) {
        return bamboo::rgb(color.rgb);
    }
    return bamboo::rgba(color.rgb, color.alpha);
}

bamboo::Element svg_icon(const char* svg_markup, float size, bamboo::Color tint) {
    using namespace bamboo;
    return div()
        .size(px(size), px(size))
        .shrink(0.0f)
        .text_size(size)
        .icon_svg(std::string(svg_markup))
        .icon_tint(tint);
}

bamboo::Element ui_label(
    std::string_view label_text,
    float size,
    bamboo::Color color,
    bamboo::FontWeight weight) {
    using namespace bamboo;
    return text(label_text)
        .text_size(size)
        .text_color(color)
        .font_weight(weight)
        .text_selectable(false);
}

bamboo::Element shortcut_chips(
    std::initializer_list<std::string_view> keys, const Palette& palette) {
    using namespace bamboo;
    Element row = div().flex().items_center().gap(3.0f).shrink(0.0f);
    for (const std::string_view key : keys) {
        Element chip = div()
                           .flex()
                           .items_center()
                           .justify_center()
                           .min_w(px(20.0f))
                           .px(5.0f)
                           .py(1.0f)
                           .border(1.0f, to_bamboo_color(palette.border))
                           .rounded(metrics::kRadiusSm)
                           .bg(to_bamboo_color(palette.bg));
        chip.child(ui_label(key, 11.5f, to_bamboo_color(palette.text_2), FontWeight::Medium));
        row.child(chip);
    }
    return row;
}

bamboo::Theme make_bamboo_theme(const Palette& palette) {
    bamboo::Theme theme = palette.dark ? bamboo::Theme::dark() : bamboo::Theme::light();
    theme.bg = to_bamboo_color(palette.bg);
    theme.surface = to_bamboo_color(palette.elevated);
    theme.surface_alt = to_bamboo_color(palette.sidebar);
    theme.fg = to_bamboo_color(palette.text);
    theme.fg_muted = to_bamboo_color(palette.text_3);
    theme.border = to_bamboo_color(palette.border);
    theme.primary = to_bamboo_color(palette.accent);
    theme.primary_fg = to_bamboo_color(palette.accent_ink);
    theme.danger = to_bamboo_color(palette.danger);
    theme.success = to_bamboo_color(palette.status_completed);

    theme.editor_bg = to_bamboo_color(palette.bg);
    theme.indent_guide = to_bamboo_color(with_alpha(palette.border_soft, 60));

    theme.scrollbar_thumb = to_bamboo_color(with_alpha(palette.text_3, 45));
    theme.scrollbar_thumb_hover = to_bamboo_color(palette.text_3);
    theme.scrollbar_track = bamboo::colors::transparent;

    theme.minimap_background = to_bamboo_color(with_alpha(palette.elevated, 75));
    theme.minimap_viewport = to_bamboo_color(with_alpha(palette.text_3, 28));
    theme.minimap_viewport_hover = to_bamboo_color(with_alpha(palette.text_3, 42));
    theme.minimap_viewport_active = to_bamboo_color(with_alpha(palette.text_3, 55));
    theme.minimap_viewport_border = to_bamboo_color(palette.border);

    theme.ime_preedit = to_bamboo_color(palette.focus);
    theme.ime_preedit_underline = to_bamboo_color(palette.focus);
    theme.ime_preedit_background = to_bamboo_color(with_alpha(palette.accent, 14));
    theme.ime_preedit_selection = to_bamboo_color(with_alpha(palette.accent, 28));
    theme.ime_candidate_background = to_bamboo_color(palette.elevated);
    theme.ime_candidate_text = to_bamboo_color(palette.text);
    theme.ime_candidate_selected = to_bamboo_color(palette.active);

    theme.radius_xs = metrics::kRadiusSm;
    theme.radius_sm = metrics::kRadiusSm;
    theme.radius_md = metrics::kRadiusMd;
    theme.radius_lg = metrics::kRadiusLg;
    theme.radius_xl = metrics::kRadiusCard;
    theme.radius_panel = metrics::kRadiusPane;
    theme.radius_input = metrics::kRadiusControl;

    theme.font_size = 13.0f;
    theme.line_height = 1.4f;
    theme.shadow_color = to_bamboo_color(palette.shadow_color());
    return theme;
}

void trigger_refresh(AppState& state, bamboo::Ui& ui, bool include_providers) {
    std::shared_ptr<CowriterApi> api;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (!state.api || state.loading_projects) {
            return;
        }
        api = state.api;
        state.loading_projects = true;
        state.last_error.reset();
    }

    g_inflight_fetches.fetch_add(1, std::memory_order_acq_rel);
    schedule_background_poll(ui);
    ui.request_repaint();

    std::thread([&state, api = std::move(api), include_providers]() {
        auto projects_result = api->list_projects();
        std::optional<ApiResult<std::vector<SupportedProvider>>> providers_result;
        std::optional<ApiResult<std::vector<ProviderConnection>>> connections_result;
        if (include_providers) {
            providers_result = api->list_supported_providers();
            connections_result = api->list_connections();
        }

        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.loading_projects = false;

            if (projects_result.ok()) {
                state.projects = std::move(*projects_result.value);
                state.server_unreachable = false;
                state.last_error.reset();

                if (state.selected_project_id.has_value()) {
                    const auto matching_project = std::find_if(
                        state.projects.begin(),
                        state.projects.end(),
                        [&](const Project& project) {
                            return project.id == *state.selected_project_id;
                        });
                    if (matching_project == state.projects.end()) {
                        state.selected_project_id.reset();
                        if (state.active_tab != WorkspaceTab::Landing &&
                            state.active_tab != WorkspaceTab::Settings) {
                            state.active_tab = WorkspaceTab::Landing;
                        }
                    }
                }
            } else if (projects_result.error.has_value()) {
                state.server_unreachable = projects_result.error->is_unreachable();
                state.last_error = projects_result.error->message;
            } else {
                state.server_unreachable = true;
                state.last_error = "Failed to load projects";
            }

            if (providers_result.has_value() && providers_result->ok()) {
                state.supported_providers = std::move(*providers_result->value);
            }
            if (connections_result.has_value() && connections_result->ok()) {
                state.connections = std::move(*connections_result->value);
                if (!state.selected_connection_id.has_value()) {
                    for (const auto& connection : state.connections) {
                        if (connection.status == ConnectionStatus::Connected) {
                            state.selected_connection_id = connection.id;
                            break;
                        }
                    }
                }
            }
        }

        g_fetch_version.fetch_add(1, std::memory_order_acq_rel);
        g_inflight_fetches.fetch_sub(1, std::memory_order_acq_rel);
    }).detach();
}

void select_project_and_open(AppState& state, bamboo::Ui& ui, const std::string& project_id) {
    std::shared_ptr<CowriterApi> api;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        state.selected_project_id = project_id;
        state.active_tab = WorkspaceTab::Work;
        state.settings_open = false;
        api = state.api;
        persist_preferences_locked(state);
    }

    if (api) {
        std::thread([api = std::move(api), project_id]() {
            (void)api->mark_project_opened(project_id);
        }).detach();
    }
    ui.request_repaint();
}

void select_workspace_tab(AppState& state, bamboo::Ui& ui, WorkspaceTab tab) {
    {
        std::lock_guard<std::mutex> lock(state.mu);
        state.active_tab = tab;
        state.settings_open = (tab == WorkspaceTab::Settings);
    }
    ui.request_repaint();
}

void open_landing(AppState& state, bamboo::Ui& ui) {
    {
        std::lock_guard<std::mutex> lock(state.mu);
        state.active_tab = WorkspaceTab::Landing;
        state.settings_open = false;
    }
    ui.request_repaint();
}

void toggle_settings(AppState& state, bamboo::Ui& ui) {
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.settings_open || state.active_tab == WorkspaceTab::Settings) {
            state.settings_open = false;
            if (state.active_tab == WorkspaceTab::Settings) {
                state.active_tab = state.selected_project_id.has_value()
                                       ? WorkspaceTab::Work
                                       : WorkspaceTab::Landing;
            }
        } else {
            state.settings_open = true;
        }
    }
    ui.request_repaint();
}

void toggle_dark_mode(AppState& state, bamboo::Ui& ui) {
    Palette palette;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        state.dark_mode = !state.dark_mode;
        palette = state.palette();
        persist_preferences_locked(state);
    }
    bamboo::Theme::set(make_bamboo_theme(palette));
    ui.request_repaint();
}

void toggle_sidebar_collapsed(AppState& state, bamboo::Ui& ui) {
    {
        std::lock_guard<std::mutex> lock(state.mu);
        state.sidebar_collapsed = !state.sidebar_collapsed;
        persist_preferences_locked(state);
    }
    ui.request_repaint();
}

void open_new_project_modal(AppState& state, bamboo::Ui& ui) {
    if (state.project_modal_controller) {
        state.project_modal_controller->open();
        ui.request_repaint();
    }
}

std::string format_display_path(const std::string& raw_path) {
    const std::string trimmed_path = TextUtils::trim(raw_path);
    if (trimmed_path.empty()) return trimmed_path;
    if (const char* home_env = std::getenv("HOME"); home_env && *home_env != '\0') {
        const std::string home_directory(home_env);
        if (trimmed_path == home_directory) {
            return "~";
        }
        if (trimmed_path.size() > home_directory.size() &&
            trimmed_path.compare(0, home_directory.size(), home_directory) == 0 &&
            trimmed_path[home_directory.size()] == '/') {
            return "~" + trimmed_path.substr(home_directory.size());
        }
    }
    return trimmed_path;
}

std::string format_relative_time(const std::string& iso_timestamp) {
    const std::string trimmed = TextUtils::trim(iso_timestamp);
    if (trimmed.size() < 10) return trimmed;
    int year = 0;
    int month = 0;
    int day = 0;
    char first_separator = 0;
    char second_separator = 0;
    std::istringstream date_stream(trimmed.substr(0, 10));
    if (!(date_stream >> year >> first_separator >> month >> second_separator >> day) ||
        first_separator != '-' || second_separator != '-') {
        return trimmed.substr(0, 10);
    }

    const std::time_t current_time = std::time(nullptr);
    std::tm current_calendar{};
    localtime_r(&current_time, &current_calendar);

    std::tm timestamp_calendar{};
    timestamp_calendar.tm_year = year - 1900;
    timestamp_calendar.tm_mon = month - 1;
    timestamp_calendar.tm_mday = day;
    timestamp_calendar.tm_isdst = -1;
    const std::time_t timestamp_epoch = std::mktime(&timestamp_calendar);

    if (timestamp_epoch != static_cast<std::time_t>(-1)) {
        const long days_elapsed = static_cast<long>((current_time - timestamp_epoch) / 86400);
        if (days_elapsed <= 0 && current_calendar.tm_mday == day &&
            (current_calendar.tm_mon + 1) == month &&
            (current_calendar.tm_year + 1900) == year) {
            return "Today";
        }
        if (days_elapsed == 1) return "Yesterday";
        if (days_elapsed > 1 && days_elapsed < 7) {
            return std::to_string(days_elapsed) + "d ago";
        }
    }

    static constexpr const char* kMonthNames[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    if (month >= 1 && month <= 12) {
        if ((current_calendar.tm_year + 1900) == year) {
            return std::string(kMonthNames[month - 1]) + " " + std::to_string(day);
        }
        return std::string(kMonthNames[month - 1]) + " " + std::to_string(day) + ", " +
               std::to_string(year);
    }
    return trimmed.substr(0, 10);
}

bamboo::Element build_shell(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    ensure_initial_load(state, ui);
    g_painted_version.store(g_fetch_version.load(std::memory_order_acquire),
                            std::memory_order_release);
    schedule_background_poll(ui);

    WorkspaceTab effective_tab = WorkspaceTab::Landing;
    Palette palette;
    bool dark_mode = true;
    bool settings_open = false;
    bool has_selected_project = false;
    std::optional<std::string> last_error;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        settings_open = state.settings_open || state.active_tab == WorkspaceTab::Settings;
        effective_tab = settings_open ? WorkspaceTab::Settings : state.active_tab;
        palette = state.palette();
        dark_mode = state.dark_mode;
        has_selected_project = state.selected_project_id.has_value();
        last_error = state.last_error;
    }

    // Keep BamboUI's global theme synchronized if dark_mode changed externally.
    static std::optional<bool> last_synced_dark_mode;
    if (!last_synced_dark_mode.has_value() || *last_synced_dark_mode != dark_mode) {
        bamboo::Theme::set(make_bamboo_theme(palette));
        last_synced_dark_mode = dark_mode;
    }

    const bool show_landing = (effective_tab == WorkspaceTab::Landing && !settings_open);

    // Full-screen start screen: no sidebar, no header bar (desktop/src/views/landing.rs).
    if (show_landing) {
        Element landing_root = div().flex().size_full().bg(to_bamboo_color(palette.bg));
        landing_root.child(build_landing(ui, state));
        if (last_error.has_value() && !last_error->empty()) {
            landing_root.child(build_floating_error_banner(ui, state, palette, *last_error));
        }
        if (state.project_modal_controller && state.project_modal_controller->is_open()) {
            landing_root.child(ProjectModalView(state).render(ui));
        }
        return landing_root;
    }

    // Workspace shell: sidebar (248px or 56px rail) + minimal 42px header + pane.
    Element root = div().flex().size_full().bg(to_bamboo_color(palette.sidebar));
    if (has_selected_project || !settings_open) {
        root.child(build_sidebar(ui, state));
    }

    Element workspace_column =
        div().flex_col().grow(1.0f).basis(px(0.0f)).h(pct(100.0f)).bg(to_bamboo_color(palette.sidebar));

    // Minimal 42px header matching desktop/src/views/workspace.rs.
    Element header = div().h(px(metrics::kHeaderHeight)).full_width().shrink(0.0f);
    workspace_column.child(header);

    const float frame_inset = kSidebarSplitConfig.content_frame_inset;
    if (effective_tab == WorkspaceTab::Work) {
        // Work renders its own split panes with rounded borders (workspace.rs).
        Element content_frame =
            div().flex_col().grow(1.0f).basis(px(0.0f)).pb(frame_inset);
        content_frame.child(WorkView(state).render(ui));
        workspace_column.child(content_frame);
    } else {
        Element content_frame = div()
                                    .flex_col()
                                    .grow(1.0f)
                                    .basis(px(0.0f))
                                    .pr(frame_inset)
                                    .pb(frame_inset)
                                    .pl(has_selected_project ? 0.0f : frame_inset);

        Element content_pane = div()
                                   .flex_col()
                                   .size_full()
                                   .rounded(metrics::kRadiusPane)
                                   .border(1.0f, to_bamboo_color(palette.border_soft))
                                   .bg(to_bamboo_color(palette.bg));

        switch (effective_tab) {
            case WorkspaceTab::Landing:
                content_pane.child(build_landing(ui, state));
                break;
            case WorkspaceTab::Chat:
                content_pane.child(build_chat_view(ui, state));
                break;
            case WorkspaceTab::Settings:
                content_pane.child(build_settings_view(ui, state));
                break;
            case WorkspaceTab::Work:
                content_pane.child(WorkView(state).render(ui));
                break;
            case WorkspaceTab::Documents:
                content_pane.child(DocumentsView(state).render(ui));
                break;
            case WorkspaceTab::Memories:
                content_pane.child(MemoriesView(state).render(ui));
                break;
            case WorkspaceTab::Instructions:
                content_pane.child(InstructionsView(state).render(ui));
                break;
            case WorkspaceTab::Citations:
                content_pane.child(CitationsView(state).render(ui));
                break;
        }

        content_frame.child(content_pane);
        workspace_column.child(content_frame);
    }

    if (last_error.has_value() && !last_error->empty()) {
        workspace_column.child(build_floating_error_banner(ui, state, palette, *last_error));
    }

    root.child(workspace_column);

    if (state.project_modal_controller && state.project_modal_controller->is_open()) {
        root.child(ProjectModalView(state).render(ui));
    }
    return root;
}

}  // namespace cowriter::ui
