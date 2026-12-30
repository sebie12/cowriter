#include "ui/shell.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_set>

#include <bamboo/components/resize/ResizeApi.hpp>

#include "core/prefs.hpp"
#include "ui/chat_view.hpp"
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
        // Headless/offscreen host without timer support.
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

const char* wave2_tab_icon(WorkspaceTab tab) {
    switch (tab) {
        case WorkspaceTab::Work: return icons::kPen;
        case WorkspaceTab::Documents: return icons::kFile;
        case WorkspaceTab::Memories: return icons::kNotebook;
        case WorkspaceTab::Instructions: return icons::kBrief;
        case WorkspaceTab::Citations: return icons::kCite;
        default: return icons::kProjects;
    }
}

const char* wave2_tab_description(WorkspaceTab tab) {
    switch (tab) {
        case WorkspaceTab::Work:
            return "Draft and refine your manuscript alongside live LaTeX compilation and inline source checks.";
        case WorkspaceTab::Documents:
            return "Upload, index, and search the PDFs and papers that ground your research.";
        case WorkspaceTab::Memories:
            return "Review persistent notes and project context carried across writing sessions.";
        case WorkspaceTab::Instructions:
            return "Configure writing tone, academic level, and custom prompt instructions for this project.";
        case WorkspaceTab::Citations:
            return "Inspect verified passages, claims, and BibTeX references tied to your source library.";
        default:
            return "This workspace view is being ported to BamboUI in the next wave.";
    }
}

bamboo::Element build_header_button(
    const char* svg_markup,
    const std::string& label,
    bool active,
    const Palette& palette,
    std::function<void()> on_click) {
    using namespace bamboo;

    const Color background_color =
        active ? to_bamboo_color(palette.accent_surface()) : colors::transparent;
    const Color foreground_color =
        active ? to_bamboo_color(palette.text) : to_bamboo_color(palette.text_2);
    const Color icon_tint =
        active ? to_bamboo_color(palette.accent) : to_bamboo_color(palette.text_2);

    Element button = div()
                         .flex()
                         .items_center()
                         .justify_center()
                         .gap(6.0f)
                         .h(px(28.0f))
                         .px(label.empty() ? 6.0f : 9.0f)
                         .rounded(metrics::kRadiusControl)
                         .bg(background_color)
                         .cursor(Cursor::Hand)
                         .shrink(0.0f);
    if (label.empty()) {
        button.w(px(28.0f));
    }
    if (active) {
        button.border(1.0f, to_bamboo_color(palette.border_soft));
    }

    Style hover_style = button.style();
    hover_style.bg = to_bamboo_color(active ? palette.active : palette.hover);
    button.hover_style(hover_style);

    if (svg_markup != nullptr) {
        button.child(svg_icon(svg_markup, 14.0f, icon_tint));
    }
    if (!label.empty()) {
        button.child(ui_label(
            label, 12.5f, foreground_color, active ? FontWeight::Medium : FontWeight::Regular));
    }
    button.on_click(std::move(on_click));
    return button;
}

bamboo::Element build_header_bar(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& palette,
    WorkspaceTab effective_tab,
    bool settings_open,
    bool sidebar_collapsed,
    bool dark_mode,
    bool server_unreachable,
    bool loading_projects,
    const std::optional<std::string>& project_title,
    bool project_path_missing) {
    using namespace bamboo;

    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .gap(12.0f)
                         .h(px(metrics::kHeaderHeight))
                         .full_width()
                         .px(10.0f)
                         .shrink(0.0f);

    // Left cluster: sidebar toggle + breadcrumb
    Element left_cluster = div().flex().items_center().gap(8.0f).grow(1.0f).basis(px(0.0f));

    left_cluster.child(build_header_button(
        icons::kPanel,
        "",
        sidebar_collapsed,
        palette,
        [&state, &ui]() { toggle_sidebar_collapsed(state, ui); }));

    Element breadcrumb = div().flex().items_center().gap(6.0f).grow(1.0f).basis(px(0.0f));

    if (project_title.has_value() && (effective_tab != WorkspaceTab::Landing || settings_open)) {
        Element project_crumb = div()
                                    .flex()
                                    .items_center()
                                    .gap(5.0f)
                                    .px(6.0f)
                                    .py(3.0f)
                                    .rounded(metrics::kRadiusSm)
                                    .cursor(Cursor::Hand);
        Style project_hover_style = project_crumb.style();
        project_hover_style.bg = to_bamboo_color(palette.hover);
        project_crumb.hover_style(project_hover_style);

        if (project_path_missing) {
            project_crumb.child(div()
                                    .size(px(6.0f), px(6.0f))
                                    .rounded_full()
                                    .bg(to_bamboo_color(palette.status_warning)));
        }
        project_crumb.child(
            ui_label(*project_title, 13.0f, to_bamboo_color(palette.text_2), FontWeight::Medium)
                .ellipsis());
        project_crumb.on_click([&state, &ui, settings_open]() {
            if (settings_open) {
                toggle_settings(state, ui);
            } else {
                open_landing(state, ui);
            }
        });
        breadcrumb.child(project_crumb);
        breadcrumb.child(ui_label("/", 12.0f, to_bamboo_color(palette.text_3)));
        breadcrumb.child(ui_label(
            workspace_tab_label(effective_tab),
            13.0f,
            to_bamboo_color(palette.text),
            FontWeight::SemiBold));
    } else if (settings_open) {
        Element home_crumb = div()
                                 .px(6.0f)
                                 .py(3.0f)
                                 .rounded(metrics::kRadiusSm)
                                 .cursor(Cursor::Hand);
        Style home_hover_style = home_crumb.style();
        home_hover_style.bg = to_bamboo_color(palette.hover);
        home_crumb.hover_style(home_hover_style);
        home_crumb.child(
            ui_label("Home", 13.0f, to_bamboo_color(palette.text_2), FontWeight::Medium));
        home_crumb.on_click([&state, &ui]() { open_landing(state, ui); });
        breadcrumb.child(home_crumb);
        breadcrumb.child(ui_label("/", 12.0f, to_bamboo_color(palette.text_3)));
        breadcrumb.child(
            ui_label("Settings", 13.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    } else {
        breadcrumb.child(
            ui_label("Home", 13.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    }

    left_cluster.child(breadcrumb);
    header.child(left_cluster);

    // Right cluster: status pill + theme indicator/toggle + Settings toggle
    Element right_cluster = div().flex().items_center().gap(6.0f).shrink(0.0f);

    if (server_unreachable) {
        Element status_pill = div()
                                  .flex()
                                  .items_center()
                                  .gap(5.0f)
                                  .h(px(24.0f))
                                  .px(8.0f)
                                  .rounded_full()
                                  .bg(to_bamboo_color(palette.warning_surface()))
                                  .border(1.0f, to_bamboo_color(palette.warning_border()));
        status_pill.child(div()
                              .size(px(6.0f), px(6.0f))
                              .rounded_full()
                              .bg(to_bamboo_color(palette.status_warning)));
        status_pill.child(ui_label(
            "Server offline",
            11.5f,
            to_bamboo_color(palette.status_warning),
            FontWeight::Medium));
        right_cluster.child(status_pill);
    } else if (loading_projects) {
        Element status_pill = div()
                                  .flex()
                                  .items_center()
                                  .gap(5.0f)
                                  .h(px(24.0f))
                                  .px(8.0f)
                                  .rounded_full()
                                  .bg(to_bamboo_color(palette.elevated))
                                  .border(1.0f, to_bamboo_color(palette.border_soft));
        status_pill.child(div()
                              .size(px(6.0f), px(6.0f))
                              .rounded_full()
                              .bg(to_bamboo_color(palette.status_running)));
        status_pill.child(
            ui_label("Syncing...", 11.5f, to_bamboo_color(palette.text_3), FontWeight::Medium));
        right_cluster.child(status_pill);
    }

    right_cluster.child(build_header_button(
        icons::kProjects,
        "New Project",
        state.project_modal_controller && state.project_modal_controller->is_open(),
        palette,
        [&state, &ui]() {
            if (state.project_modal_controller) {
                state.project_modal_controller->open();
                ui.request_repaint();
            }
        }));

    right_cluster.child(build_header_button(
        icons::kAppearance,
        dark_mode ? "Dark" : "Light",
        false,
        palette,
        [&state, &ui]() { toggle_dark_mode(state, ui); }));

    right_cluster.child(build_header_button(
        icons::kSettings,
        "Settings",
        settings_open,
        palette,
        [&state, &ui]() { toggle_settings(state, ui); }));

    header.child(right_cluster);
    return header;
}

bamboo::Element build_server_down_banner(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& palette,
    bool loading_projects,
    const std::string& api_base_url) {
    using namespace bamboo;

    Element banner = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .gap(12.0f)
                         .mx(8.0f)
                         .px(12.0f)
                         .py(9.0f)
                         .rounded(metrics::kRadiusMd)
                         .bg(to_bamboo_color(palette.warning_surface()))
                         .border(1.0f, to_bamboo_color(palette.warning_border()))
                         .shrink(0.0f);
    banner.style().margin.bottom = 8.0f;

    Element message_group = div().flex().items_center().gap(10.0f).grow(1.0f).basis(px(0.0f));
    message_group.child(svg_icon(icons::kWarning, 16.0f, to_bamboo_color(palette.status_warning)));

    Element message_column = div().flex_col().gap(2.0f).grow(1.0f).basis(px(0.0f));
    message_column.child(ui_label(
        "Can't reach Cowriter's local server",
        13.0f,
        to_bamboo_color(palette.text),
        FontWeight::SemiBold));
    message_column.child(ui_label(
        "Start the Flask backend (" + api_base_url + ") and click Retry to reconnect.",
        12.0f,
        to_bamboo_color(palette.text_2)));
    message_group.child(message_column);
    banner.child(message_group);

    Element retry_button = div()
                               .flex()
                               .items_center()
                               .justify_center()
                               .gap(6.0f)
                               .h(px(30.0f))
                               .px(12.0f)
                               .rounded(metrics::kRadiusControl)
                               .bg(to_bamboo_color(palette.elevated))
                               .border(1.0f, to_bamboo_color(palette.border))
                               .cursor(Cursor::Hand)
                               .shrink(0.0f);
    Style retry_hover_style = retry_button.style();
    retry_hover_style.bg = to_bamboo_color(palette.hover);
    retry_button.hover_style(retry_hover_style);
    retry_button.child(svg_icon(icons::kRefresh, 13.0f, to_bamboo_color(palette.text)));
    retry_button.child(ui_label(
        loading_projects ? "Retrying..." : "Retry",
        12.5f,
        to_bamboo_color(loading_projects ? palette.text_3 : palette.text),
        FontWeight::Medium));
    retry_button.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });

    banner.child(retry_button);
    return banner;
}

bamboo::Element build_error_banner(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& palette,
    const std::string& error_message) {
    using namespace bamboo;

    Element banner = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .gap(12.0f)
                         .mx(8.0f)
                         .px(12.0f)
                         .py(8.0f)
                         .rounded(metrics::kRadiusMd)
                         .bg(to_bamboo_color(palette.danger_surface))
                         .border(1.0f, to_bamboo_color(palette.danger_border))
                         .shrink(0.0f);
    banner.style().margin.bottom = 8.0f;

    banner.child(ui_label(error_message, 12.5f, to_bamboo_color(palette.danger)));

    Element dismiss_button = div()
                                 .flex()
                                 .items_center()
                                 .justify_center()
                                 .h(px(24.0f))
                                 .px(8.0f)
                                 .rounded(metrics::kRadiusSm)
                                 .cursor(Cursor::Hand)
                                 .shrink(0.0f);
    Style dismiss_hover_style = dismiss_button.style();
    dismiss_hover_style.bg = to_bamboo_color(palette.hover);
    dismiss_button.hover_style(dismiss_hover_style);
    dismiss_button.child(
        ui_label("Dismiss", 11.5f, to_bamboo_color(palette.danger), FontWeight::Medium));
    dismiss_button.on_click([&state, &ui]() {
        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.last_error.reset();
        }
        ui.request_repaint();
    });
    banner.child(dismiss_button);
    return banner;
}

bamboo::Element build_wave2_placeholder(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& palette,
    WorkspaceTab tab,
    const std::optional<std::string>& project_title) {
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
                       .w(pct(100.0f))
                       .max_w(px(460.0f))
                       .p_6()
                       .gap_4()
                       .rounded(metrics::kRadiusCard)
                       .bg(to_bamboo_color(palette.elevated))
                       .border(1.0f, to_bamboo_color(palette.border_soft))
                       .shadow_md();

    Element top_row = div().flex().items_center().justify_between().gap(12.0f);
    Element icon_badge = div()
                             .size(px(38.0f), px(38.0f))
                             .rounded(metrics::kRadiusMd)
                             .bg(to_bamboo_color(palette.accent_surface()))
                             .border(1.0f, to_bamboo_color(palette.border_soft))
                             .flex()
                             .items_center()
                             .justify_center()
                             .shrink(0.0f);
    icon_badge.child(svg_icon(wave2_tab_icon(tab), 18.0f, to_bamboo_color(palette.accent)));
    top_row.child(icon_badge);

    Element wave_pill = div()
                            .px(9.0f)
                            .py(3.0f)
                            .rounded_full()
                            .bg(to_bamboo_color(palette.hover))
                            .border(1.0f, to_bamboo_color(palette.border_soft));
    wave_pill.child(
        ui_label("Wave 2", 11.5f, to_bamboo_color(palette.text_2), FontWeight::Medium));
    top_row.child(wave_pill);
    card.child(top_row);

    Element body = div().flex_col().gap(6.0f);
    body.child(ui_label(
        workspace_tab_label(tab), 19.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    body.child(
        ui_label(wave2_tab_description(tab), 13.5f, to_bamboo_color(palette.text_2)).leading(1.45f));
    if (project_title.has_value()) {
        Element project_chip = div()
                                   .flex()
                                   .items_center()
                                   .gap(6.0f)
                                   .px(10.0f)
                                   .py(5.0f)
                                   .rounded(metrics::kRadiusControl)
                                   .bg(to_bamboo_color(palette.bg))
                                   .border(1.0f, to_bamboo_color(palette.border_soft));
        project_chip.style().margin.top = 4.0f;
        project_chip.child(svg_icon(icons::kFolder, 13.0f, to_bamboo_color(palette.text_3)));
        project_chip.child(
            ui_label(*project_title, 12.5f, to_bamboo_color(palette.text_2), FontWeight::Medium)
                .ellipsis());
        body.child(project_chip);
    }
    card.child(body);

    Element action_row = div().flex().items_center().gap(8.0f);
    if (project_title.has_value()) {
        Element chat_button = div()
                                  .flex()
                                  .items_center()
                                  .justify_center()
                                  .gap(7.0f)
                                  .h(px(34.0f))
                                  .px(14.0f)
                                  .rounded(metrics::kRadiusControl)
                                  .bg(to_bamboo_color(palette.accent))
                                  .cursor(Cursor::Hand);
        Style chat_hover_style = chat_button.style();
        chat_hover_style.bg = to_bamboo_color(palette.focus);
        chat_button.hover_style(chat_hover_style);
        chat_button.child(svg_icon(icons::kChat, 14.0f, to_bamboo_color(palette.accent_ink)));
        chat_button.child(ui_label(
            "Return to Chat", 13.0f, to_bamboo_color(palette.accent_ink), FontWeight::SemiBold));
        chat_button.on_click(
            [&state, &ui]() { select_workspace_tab(state, ui, WorkspaceTab::Chat); });
        action_row.child(chat_button);
    }

    Element home_button = div()
                              .flex()
                              .items_center()
                              .justify_center()
                              .h(px(34.0f))
                              .px(12.0f)
                              .rounded(metrics::kRadiusControl)
                              .bg(to_bamboo_color(palette.bg))
                              .border(1.0f, to_bamboo_color(palette.border))
                              .cursor(Cursor::Hand);
    Style home_hover_style = home_button.style();
    home_hover_style.bg = to_bamboo_color(palette.hover);
    home_button.hover_style(home_hover_style);
    home_button.child(
        ui_label("All projects", 13.0f, to_bamboo_color(palette.text_2), FontWeight::Medium));
    home_button.on_click([&state, &ui]() { open_landing(state, ui); });
    action_row.child(home_button);

    card.child(action_row);
    wrapper.child(card);
    return wrapper;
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
    theme.scrollbar_thumb_hover = to_bamboo_color(with_alpha(palette.text_3, 85));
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

    theme.radius_xs = 4.0f;
    theme.radius_sm = metrics::kRadiusSm;
    theme.radius_md = metrics::kRadiusMd;
    theme.radius_lg = metrics::kRadiusLg;
    theme.radius_xl = metrics::kRadiusCard;
    theme.radius_panel = metrics::kRadiusPane;
    theme.radius_input = metrics::kRadiusControl;

    theme.font_size = 13.5f;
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
        state.active_tab = WorkspaceTab::Chat;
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
                                       ? WorkspaceTab::Chat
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

std::string format_display_path(const std::string& raw_path) {
    if (raw_path.empty()) return raw_path;
    if (const char* home_env = std::getenv("HOME"); home_env && *home_env != '\0') {
        const std::string home_directory(home_env);
        if (raw_path == home_directory) {
            return "~";
        }
        if (raw_path.size() > home_directory.size() &&
            raw_path.compare(0, home_directory.size(), home_directory) == 0 &&
            raw_path[home_directory.size()] == '/') {
            return "~" + raw_path.substr(home_directory.size());
        }
    }
    return raw_path;
}

std::string format_relative_time(const std::string& iso_timestamp) {
    if (iso_timestamp.size() < 10) return iso_timestamp;
    // Parse YYYY-MM-DD prefix for compact, locale-independent recency labels.
    int year = 0;
    int month = 0;
    int day = 0;
    char first_separator = 0;
    char second_separator = 0;
    std::istringstream date_stream(iso_timestamp.substr(0, 10));
    if (!(date_stream >> year >> first_separator >> month >> second_separator >> day) ||
        first_separator != '-' || second_separator != '-') {
        return iso_timestamp.substr(0, 10);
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
    return iso_timestamp.substr(0, 10);
}

bamboo::Element build_shell(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    ensure_initial_load(state, ui);
    g_painted_version.store(g_fetch_version.load(std::memory_order_acquire),
                            std::memory_order_release);
    schedule_background_poll(ui);

    WorkspaceTab effective_tab = WorkspaceTab::Landing;
    Palette palette;
    bool collapsed = false;
    bool dark_mode = true;
    bool settings_open = false;
    bool server_unreachable = false;
    bool loading_projects = false;
    std::optional<std::string> last_error;
    std::optional<std::string> project_title;
    bool project_path_missing = false;
    std::string api_base_url;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        settings_open = state.settings_open || state.active_tab == WorkspaceTab::Settings;
        effective_tab = settings_open ? WorkspaceTab::Settings : state.active_tab;
        palette = state.palette();
        collapsed = state.sidebar_collapsed;
        dark_mode = state.dark_mode;
        server_unreachable = state.server_unreachable;
        loading_projects = state.loading_projects;
        last_error = state.last_error;
        if (const Project* selected_project = state.selected_project_locked()) {
            project_title = selected_project->title;
            project_path_missing = selected_project->path_missing;
        }
        api_base_url = state.api ? state.api->base_url() : resolve_api_base_url();
    }

    // Keep BamboUI's global theme synchronized if dark_mode changed externally.
    static std::optional<bool> last_synced_dark_mode;
    if (!last_synced_dark_mode.has_value() || *last_synced_dark_mode != dark_mode) {
        bamboo::Theme::set(make_bamboo_theme(palette));
        last_synced_dark_mode = dark_mode;
    }

    Element root = div().flex().size_full().bg(to_bamboo_color(palette.sidebar));

    if (!collapsed) {
        root.child(build_sidebar(ui, state));
        resize::ResizeProps splitter_props;
        splitter_props.axis = resize::ResizeAxis::Horizontal;
        splitter_props.handle = resize::ResizeHandle::Hairline;
        splitter_props.thickness = kSidebarSplitConfig.handle_thickness;
        splitter_props.line_thickness = kSidebarSplitConfig.line_thickness;
        splitter_props.line_color = "border";
        splitter_props.ratio = kSidebarSplitConfig.default_ratio;
        splitter_props.min_a = kSidebarSplitConfig.min_sidebar_width;
        splitter_props.min_b = kSidebarSplitConfig.min_content_width;
        splitter_props.radius = 0.0f;
        splitter_props.key = kSidebarSplitConfig.split_key;
        root.child(resize::build(splitter_props, ui));
    }

    Element workspace_column =
        div().flex_col().grow(1.0f).basis(px(0.0f)).bg(to_bamboo_color(palette.sidebar));

    workspace_column.child(build_header_bar(
        ui,
        state,
        palette,
        effective_tab,
        settings_open,
        collapsed,
        dark_mode,
        server_unreachable,
        loading_projects,
        project_title,
        project_path_missing));

    if (server_unreachable) {
        workspace_column.child(
            build_server_down_banner(ui, state, palette, loading_projects, api_base_url));
    } else if (last_error.has_value() && !last_error->empty() &&
               effective_tab != WorkspaceTab::Landing) {
        workspace_column.child(build_error_banner(ui, state, palette, *last_error));
    }

    // Linear-style inset rounded content frame.
    const float frame_inset = kSidebarSplitConfig.content_frame_inset;
    Element content_frame = div()
                                .flex_col()
                                .grow(1.0f)
                                .basis(px(0.0f))
                                .pr(frame_inset)
                                .pb(frame_inset)
                                .pl(collapsed ? frame_inset : 0.0f);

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
            content_pane.child(
                build_wave2_placeholder(ui, state, palette, effective_tab, project_title));
            break;
    }

    content_frame.child(content_pane);
    workspace_column.child(content_frame);
    root.child(workspace_column);

    if (state.project_modal_controller && state.project_modal_controller->is_open()) {
        root.child(ProjectModalView(state).render(ui));
    }
    return root;
}

}  // namespace cowriter::ui
