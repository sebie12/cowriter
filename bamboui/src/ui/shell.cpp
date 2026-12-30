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
#include "ui/landing.hpp"
#include "ui/settings_view.hpp"
#include "ui/sidebar.hpp"

namespace cowriter::ui {

namespace {

std::atomic<int> g_inflight_fetches{0};
std::atomic<std::uint64_t> g_fetch_version{0};
std::atomic<std::uint64_t> g_painted_version{0};
std::atomic<bool> g_poll_armed{false};

std::mutex g_init_mu;
std::unordered_set<const AppState*> g_initialized_states;

void schedule_bg_poll(bamboo::Ui& ui) {
    const bool need_poll =
        g_inflight_fetches.load(std::memory_order_acquire) > 0 ||
        g_painted_version.load(std::memory_order_acquire) !=
            g_fetch_version.load(std::memory_order_acquire);
    if (!need_poll) return;

    bool expected = false;
    if (!g_poll_armed.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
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

void persist_prefs_locked(const AppState& state) {
    DesktopPrefs prefs;
    prefs.last_project_id = state.selected_project_id;
    prefs.last_connection_id = state.selected_connection_id;
    prefs.last_model_id = state.selected_model_id;
    prefs.appearance = state.dark_mode ? "dark" : "light";
    prefs.sidebar_collapsed = state.sidebar_collapsed;
    save_prefs(prefs);
}

void ensure_initial_load(AppState& state, bamboo::Ui& ui) {
    {
        std::lock_guard<std::mutex> lock(g_init_mu);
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
    const char* svg,
    const std::string& label,
    bool active,
    const Palette& pal,
    std::function<void()> on_click) {
    using namespace bamboo;

    const Color bg = active ? to_bamboo_color(pal.accent_surface()) : colors::transparent;
    const Color fg = active ? to_bamboo_color(pal.text) : to_bamboo_color(pal.text_2);
    const Color icon_tint = active ? to_bamboo_color(pal.accent) : to_bamboo_color(pal.text_2);

    Element btn = div()
                      .flex()
                      .items_center()
                      .justify_center()
                      .gap(6.0f)
                      .h(px(28.0f))
                      .px(label.empty() ? 6.0f : 9.0f)
                      .rounded(metrics::kRadiusControl)
                      .bg(bg)
                      .cursor(Cursor::Hand)
                      .shrink(0.0f);
    if (label.empty()) {
        btn.w(px(28.0f));
    }
    if (active) {
        btn.border(1.0f, to_bamboo_color(pal.border_soft));
    }

    Style hover = btn.style();
    hover.bg = to_bamboo_color(active ? pal.active : pal.hover);
    btn.hover_style(hover);

    if (svg != nullptr) {
        btn.child(svg_icon(svg, 14.0f, icon_tint));
    }
    if (!label.empty()) {
        btn.child(ui_label(
            label, 12.5f, fg, active ? FontWeight::Medium : FontWeight::Regular));
    }
    btn.on_click(std::move(on_click));
    return btn;
}

bamboo::Element build_header_bar(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& pal,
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
    Element left = div().flex().items_center().gap(8.0f).grow(1.0f).basis(px(0.0f));

    left.child(build_header_button(
        icons::kPanel,
        "",
        sidebar_collapsed,
        pal,
        [&state, &ui]() { toggle_sidebar_collapsed(state, ui); }));

    Element breadcrumb = div().flex().items_center().gap(6.0f).grow(1.0f).basis(px(0.0f));

    if (project_title.has_value() && (effective_tab != WorkspaceTab::Landing || settings_open)) {
        Element proj_crumb = div()
                                 .flex()
                                 .items_center()
                                 .gap(5.0f)
                                 .px(6.0f)
                                 .py(3.0f)
                                 .rounded(metrics::kRadiusSm)
                                 .cursor(Cursor::Hand);
        Style proj_hover = proj_crumb.style();
        proj_hover.bg = to_bamboo_color(pal.hover);
        proj_crumb.hover_style(proj_hover);

        if (project_path_missing) {
            proj_crumb.child(
                div().size(px(6.0f), px(6.0f)).rounded_full().bg(to_bamboo_color(pal.status_warning)));
        }
        proj_crumb.child(
            ui_label(*project_title, 13.0f, to_bamboo_color(pal.text_2), FontWeight::Medium)
                .ellipsis());
        proj_crumb.on_click([&state, &ui, settings_open]() {
            if (settings_open) {
                toggle_settings(state, ui);
            } else {
                open_landing(state, ui);
            }
        });
        breadcrumb.child(proj_crumb);
        breadcrumb.child(ui_label("/", 12.0f, to_bamboo_color(pal.text_3)));
        breadcrumb.child(ui_label(
            workspace_tab_label(effective_tab),
            13.0f,
            to_bamboo_color(pal.text),
            FontWeight::SemiBold));
    } else if (settings_open) {
        Element home_crumb = div()
                                 .px(6.0f)
                                 .py(3.0f)
                                 .rounded(metrics::kRadiusSm)
                                 .cursor(Cursor::Hand);
        Style home_hover = home_crumb.style();
        home_hover.bg = to_bamboo_color(pal.hover);
        home_crumb.hover_style(home_hover);
        home_crumb.child(ui_label("Home", 13.0f, to_bamboo_color(pal.text_2), FontWeight::Medium));
        home_crumb.on_click([&state, &ui]() { open_landing(state, ui); });
        breadcrumb.child(home_crumb);
        breadcrumb.child(ui_label("/", 12.0f, to_bamboo_color(pal.text_3)));
        breadcrumb.child(ui_label("Settings", 13.0f, to_bamboo_color(pal.text), FontWeight::SemiBold));
    } else {
        breadcrumb.child(ui_label("Home", 13.0f, to_bamboo_color(pal.text), FontWeight::SemiBold));
    }

    left.child(breadcrumb);
    header.child(left);

    // Right cluster: status pill + theme indicator/toggle + Settings toggle
    Element right = div().flex().items_center().gap(6.0f).shrink(0.0f);

    if (server_unreachable) {
        Element pill = div()
                           .flex()
                           .items_center()
                           .gap(5.0f)
                           .h(px(24.0f))
                           .px(8.0f)
                           .rounded_full()
                           .bg(to_bamboo_color(pal.warning_surface()))
                           .border(1.0f, to_bamboo_color(pal.warning_border()));
        pill.child(
            div().size(px(6.0f), px(6.0f)).rounded_full().bg(to_bamboo_color(pal.status_warning)));
        pill.child(ui_label("Server offline", 11.5f, to_bamboo_color(pal.status_warning), FontWeight::Medium));
        right.child(pill);
    } else if (loading_projects) {
        Element pill = div()
                           .flex()
                           .items_center()
                           .gap(5.0f)
                           .h(px(24.0f))
                           .px(8.0f)
                           .rounded_full()
                           .bg(to_bamboo_color(pal.elevated))
                           .border(1.0f, to_bamboo_color(pal.border_soft));
        pill.child(
            div().size(px(6.0f), px(6.0f)).rounded_full().bg(to_bamboo_color(pal.status_running)));
        pill.child(ui_label("Syncing...", 11.5f, to_bamboo_color(pal.text_3), FontWeight::Medium));
        right.child(pill);
    }

    right.child(build_header_button(
        icons::kAppearance,
        dark_mode ? "Dark" : "Light",
        false,
        pal,
        [&state, &ui]() { toggle_dark_mode(state, ui); }));

    right.child(build_header_button(
        icons::kSettings,
        "Settings",
        settings_open,
        pal,
        [&state, &ui]() { toggle_settings(state, ui); }));

    header.child(right);
    return header;
}

bamboo::Element build_server_down_banner(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& pal,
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
                         .bg(to_bamboo_color(pal.warning_surface()))
                         .border(1.0f, to_bamboo_color(pal.warning_border()))
                         .shrink(0.0f);
    banner.style().margin.bottom = 8.0f;

    Element info = div().flex().items_center().gap(10.0f).grow(1.0f).basis(px(0.0f));
    info.child(svg_icon(icons::kWarning, 16.0f, to_bamboo_color(pal.status_warning)));

    Element copy = div().flex_col().gap(2.0f).grow(1.0f).basis(px(0.0f));
    copy.child(ui_label(
        "Can't reach Cowriter's local server",
        13.0f,
        to_bamboo_color(pal.text),
        FontWeight::SemiBold));
    copy.child(ui_label(
        "Start the Flask backend (" + api_base_url + ") and click Retry to reconnect.",
        12.0f,
        to_bamboo_color(pal.text_2)));
    info.child(copy);
    banner.child(info);

    Element retry_btn = div()
                            .flex()
                            .items_center()
                            .justify_center()
                            .gap(6.0f)
                            .h(px(30.0f))
                            .px(12.0f)
                            .rounded(metrics::kRadiusControl)
                            .bg(to_bamboo_color(pal.elevated))
                            .border(1.0f, to_bamboo_color(pal.border))
                            .cursor(Cursor::Hand)
                            .shrink(0.0f);
    Style retry_hover = retry_btn.style();
    retry_hover.bg = to_bamboo_color(pal.hover);
    retry_btn.hover_style(retry_hover);
    retry_btn.child(svg_icon(icons::kRefresh, 13.0f, to_bamboo_color(pal.text)));
    retry_btn.child(ui_label(
        loading_projects ? "Retrying..." : "Retry",
        12.5f,
        to_bamboo_color(loading_projects ? pal.text_3 : pal.text),
        FontWeight::Medium));
    retry_btn.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });

    banner.child(retry_btn);
    return banner;
}

bamboo::Element build_error_banner(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& pal,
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
                         .bg(to_bamboo_color(pal.danger_surface))
                         .border(1.0f, to_bamboo_color(pal.danger_border))
                         .shrink(0.0f);
    banner.style().margin.bottom = 8.0f;

    banner.child(ui_label(error_message, 12.5f, to_bamboo_color(pal.danger)));

    Element dismiss = div()
                          .flex()
                          .items_center()
                          .justify_center()
                          .h(px(24.0f))
                          .px(8.0f)
                          .rounded(metrics::kRadiusSm)
                          .cursor(Cursor::Hand)
                          .shrink(0.0f);
    Style dismiss_hover = dismiss.style();
    dismiss_hover.bg = to_bamboo_color(pal.hover);
    dismiss.hover_style(dismiss_hover);
    dismiss.child(ui_label("Dismiss", 11.5f, to_bamboo_color(pal.danger), FontWeight::Medium));
    dismiss.on_click([&state, &ui]() {
        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.last_error.reset();
        }
        ui.request_repaint();
    });
    banner.child(dismiss);
    return banner;
}

bamboo::Element build_wave2_placeholder(
    bamboo::Ui& ui,
    AppState& state,
    const Palette& pal,
    WorkspaceTab tab,
    const std::optional<std::string>& project_title) {
    using namespace bamboo;

    Element wrapper = div()
                          .flex_col()
                          .items_center()
                          .justify_center()
                          .size_full()
                          .p_8()
                          .bg(to_bamboo_color(pal.bg));

    Element card = div()
                       .flex_col()
                       .w(pct(100.0f))
                       .max_w(px(460.0f))
                       .p_6()
                       .gap_4()
                       .rounded(metrics::kRadiusCard)
                       .bg(to_bamboo_color(pal.elevated))
                       .border(1.0f, to_bamboo_color(pal.border_soft))
                       .shadow_md();

    Element top = div().flex().items_center().justify_between().gap(12.0f);
    Element icon_badge = div()
                             .size(px(38.0f), px(38.0f))
                             .rounded(metrics::kRadiusMd)
                             .bg(to_bamboo_color(pal.accent_surface()))
                             .border(1.0f, to_bamboo_color(pal.border_soft))
                             .flex()
                             .items_center()
                             .justify_center()
                             .shrink(0.0f);
    icon_badge.child(svg_icon(wave2_tab_icon(tab), 18.0f, to_bamboo_color(pal.accent)));
    top.child(icon_badge);

    Element wave_pill = div()
                            .px(9.0f)
                            .py(3.0f)
                            .rounded_full()
                            .bg(to_bamboo_color(pal.hover))
                            .border(1.0f, to_bamboo_color(pal.border_soft));
    wave_pill.child(ui_label("Wave 2", 11.5f, to_bamboo_color(pal.text_2), FontWeight::Medium));
    top.child(wave_pill);
    card.child(top);

    Element body = div().flex_col().gap(6.0f);
    body.child(ui_label(
        workspace_tab_label(tab), 19.0f, to_bamboo_color(pal.text), FontWeight::SemiBold));
    body.child(
        ui_label(wave2_tab_description(tab), 13.5f, to_bamboo_color(pal.text_2)).leading(1.45f));
    if (project_title.has_value()) {
        Element project_chip = div()
                                   .flex()
                                   .items_center()
                                   .gap(6.0f)
                                   .px(10.0f)
                                   .py(5.0f)
                                   .rounded(metrics::kRadiusControl)
                                   .bg(to_bamboo_color(pal.bg))
                                   .border(1.0f, to_bamboo_color(pal.border_soft));
        project_chip.style().margin.top = 4.0f;
        project_chip.child(svg_icon(icons::kFolder, 13.0f, to_bamboo_color(pal.text_3)));
        project_chip.child(
            ui_label(*project_title, 12.5f, to_bamboo_color(pal.text_2), FontWeight::Medium)
                .ellipsis());
        body.child(project_chip);
    }
    card.child(body);

    Element actions = div().flex().items_center().gap(8.0f);
    if (project_title.has_value()) {
        Element chat_btn = div()
                               .flex()
                               .items_center()
                               .justify_center()
                               .gap(7.0f)
                               .h(px(34.0f))
                               .px(14.0f)
                               .rounded(metrics::kRadiusControl)
                               .bg(to_bamboo_color(pal.accent))
                               .cursor(Cursor::Hand);
        Style chat_hover = chat_btn.style();
        chat_hover.bg = to_bamboo_color(pal.focus);
        chat_btn.hover_style(chat_hover);
        chat_btn.child(svg_icon(icons::kChat, 14.0f, to_bamboo_color(pal.accent_ink)));
        chat_btn.child(ui_label(
            "Return to Chat", 13.0f, to_bamboo_color(pal.accent_ink), FontWeight::SemiBold));
        chat_btn.on_click([&state, &ui]() { select_workspace_tab(state, ui, WorkspaceTab::Chat); });
        actions.child(chat_btn);
    }

    Element home_btn = div()
                           .flex()
                           .items_center()
                           .justify_center()
                           .h(px(34.0f))
                           .px(12.0f)
                           .rounded(metrics::kRadiusControl)
                           .bg(to_bamboo_color(pal.bg))
                           .border(1.0f, to_bamboo_color(pal.border))
                           .cursor(Cursor::Hand);
    Style home_hover = home_btn.style();
    home_hover.bg = to_bamboo_color(pal.hover);
    home_btn.hover_style(home_hover);
    home_btn.child(ui_label("All projects", 13.0f, to_bamboo_color(pal.text_2), FontWeight::Medium));
    home_btn.on_click([&state, &ui]() { open_landing(state, ui); });
    actions.child(home_btn);

    card.child(actions);
    wrapper.child(card);
    return wrapper;
}

}  // namespace

bamboo::Color to_bamboo_color(RgbHex c) {
    if (c.alpha == 255) {
        return bamboo::rgb(c.rgb);
    }
    return bamboo::rgba(c.rgb, c.alpha);
}

bamboo::Element svg_icon(const char* svg, float size, bamboo::Color tint) {
    using namespace bamboo;
    return div()
        .size(px(size), px(size))
        .shrink(0.0f)
        .text_size(size)
        .icon_svg(std::string(svg))
        .icon_tint(tint);
}

bamboo::Element ui_label(
    std::string_view value,
    float size,
    bamboo::Color color,
    bamboo::FontWeight weight) {
    using namespace bamboo;
    return text(value).text_size(size).text_color(color).font_weight(weight).text_selectable(false);
}

bamboo::Theme make_bamboo_theme(const Palette& p) {
    bamboo::Theme theme = p.dark ? bamboo::Theme::dark() : bamboo::Theme::light();
    theme.bg = to_bamboo_color(p.bg);
    theme.surface = to_bamboo_color(p.elevated);
    theme.surface_alt = to_bamboo_color(p.sidebar);
    theme.fg = to_bamboo_color(p.text);
    theme.fg_muted = to_bamboo_color(p.text_3);
    theme.border = to_bamboo_color(p.border);
    theme.primary = to_bamboo_color(p.accent);
    theme.primary_fg = to_bamboo_color(p.accent_ink);
    theme.danger = to_bamboo_color(p.danger);
    theme.success = to_bamboo_color(p.status_completed);

    theme.editor_bg = to_bamboo_color(p.bg);
    theme.indent_guide = to_bamboo_color(with_alpha(p.border_soft, 60));

    theme.scrollbar_thumb = to_bamboo_color(with_alpha(p.text_3, 45));
    theme.scrollbar_thumb_hover = to_bamboo_color(with_alpha(p.text_3, 85));
    theme.scrollbar_track = bamboo::colors::transparent;

    theme.minimap_background = to_bamboo_color(with_alpha(p.elevated, 75));
    theme.minimap_viewport = to_bamboo_color(with_alpha(p.text_3, 28));
    theme.minimap_viewport_hover = to_bamboo_color(with_alpha(p.text_3, 42));
    theme.minimap_viewport_active = to_bamboo_color(with_alpha(p.text_3, 55));
    theme.minimap_viewport_border = to_bamboo_color(p.border);

    theme.ime_preedit = to_bamboo_color(p.focus);
    theme.ime_preedit_underline = to_bamboo_color(p.focus);
    theme.ime_preedit_background = to_bamboo_color(with_alpha(p.accent, 14));
    theme.ime_preedit_selection = to_bamboo_color(with_alpha(p.accent, 28));
    theme.ime_candidate_background = to_bamboo_color(p.elevated);
    theme.ime_candidate_text = to_bamboo_color(p.text);
    theme.ime_candidate_selected = to_bamboo_color(p.active);

    theme.radius_xs = 4.0f;
    theme.radius_sm = metrics::kRadiusSm;
    theme.radius_md = metrics::kRadiusMd;
    theme.radius_lg = metrics::kRadiusLg;
    theme.radius_xl = metrics::kRadiusCard;
    theme.radius_panel = metrics::kRadiusPane;
    theme.radius_input = metrics::kRadiusControl;

    theme.font_size = 13.5f;
    theme.line_height = 1.4f;
    theme.shadow_color = to_bamboo_color(p.shadow_color());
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
    schedule_bg_poll(ui);
    ui.request_repaint();

    std::thread([&state, api = std::move(api), include_providers]() {
        auto projects_res = api->list_projects();
        std::optional<ApiResult<std::vector<SupportedProvider>>> providers_res;
        std::optional<ApiResult<std::vector<ProviderConnection>>> connections_res;
        if (include_providers) {
            providers_res = api->list_supported_providers();
            connections_res = api->list_connections();
        }

        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.loading_projects = false;

            if (projects_res.ok()) {
                state.projects = std::move(*projects_res.value);
                state.server_unreachable = false;
                state.last_error.reset();

                if (state.selected_project_id.has_value()) {
                    const auto it = std::find_if(
                        state.projects.begin(),
                        state.projects.end(),
                        [&](const Project& p) { return p.id == *state.selected_project_id; });
                    if (it == state.projects.end()) {
                        state.selected_project_id.reset();
                        if (state.active_tab != WorkspaceTab::Landing &&
                            state.active_tab != WorkspaceTab::Settings) {
                            state.active_tab = WorkspaceTab::Landing;
                        }
                    }
                }
            } else if (projects_res.error.has_value()) {
                state.server_unreachable = projects_res.error->is_unreachable();
                state.last_error = projects_res.error->message;
            } else {
                state.server_unreachable = true;
                state.last_error = "Failed to load projects";
            }

            if (providers_res.has_value() && providers_res->ok()) {
                state.supported_providers = std::move(*providers_res->value);
            }
            if (connections_res.has_value() && connections_res->ok()) {
                state.connections = std::move(*connections_res->value);
                if (!state.selected_connection_id.has_value()) {
                    for (const auto& conn : state.connections) {
                        if (conn.status == ConnectionStatus::Connected) {
                            state.selected_connection_id = conn.id;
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
        persist_prefs_locked(state);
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
    Palette pal;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        state.dark_mode = !state.dark_mode;
        pal = state.palette();
        persist_prefs_locked(state);
    }
    bamboo::Theme::set(make_bamboo_theme(pal));
    ui.request_repaint();
}

void toggle_sidebar_collapsed(AppState& state, bamboo::Ui& ui) {
    {
        std::lock_guard<std::mutex> lock(state.mu);
        state.sidebar_collapsed = !state.sidebar_collapsed;
        persist_prefs_locked(state);
    }
    ui.request_repaint();
}

std::string format_display_path(const std::string& raw_path) {
    if (raw_path.empty()) return raw_path;
    if (const char* home = std::getenv("HOME"); home && *home != '\0') {
        const std::string home_str(home);
        if (raw_path == home_str) {
            return "~";
        }
        if (raw_path.size() > home_str.size() &&
            raw_path.compare(0, home_str.size(), home_str) == 0 &&
            raw_path[home_str.size()] == '/') {
            return "~" + raw_path.substr(home_str.size());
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
    char dash1 = 0;
    char dash2 = 0;
    std::istringstream iss(iso_timestamp.substr(0, 10));
    if (!(iss >> year >> dash1 >> month >> dash2 >> day) || dash1 != '-' || dash2 != '-') {
        return iso_timestamp.substr(0, 10);
    }

    const std::time_t now_t = std::time(nullptr);
    std::tm now_tm{};
    localtime_r(&now_t, &now_tm);

    std::tm ts_tm{};
    ts_tm.tm_year = year - 1900;
    ts_tm.tm_mon = month - 1;
    ts_tm.tm_mday = day;
    ts_tm.tm_isdst = -1;
    const std::time_t ts_t = std::mktime(&ts_tm);

    if (ts_t != static_cast<std::time_t>(-1)) {
        const long diff_days = static_cast<long>((now_t - ts_t) / 86400);
        if (diff_days <= 0 && now_tm.tm_mday == day && (now_tm.tm_mon + 1) == month &&
            (now_tm.tm_year + 1900) == year) {
            return "Today";
        }
        if (diff_days == 1) return "Yesterday";
        if (diff_days > 1 && diff_days < 7) {
            return std::to_string(diff_days) + "d ago";
        }
    }

    static constexpr const char* kMonths[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    if (month >= 1 && month <= 12) {
        if ((now_tm.tm_year + 1900) == year) {
            return std::string(kMonths[month - 1]) + " " + std::to_string(day);
        }
        return std::string(kMonths[month - 1]) + " " + std::to_string(day) + ", " +
               std::to_string(year);
    }
    return iso_timestamp.substr(0, 10);
}

bamboo::Element build_shell(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    ensure_initial_load(state, ui);
    g_painted_version.store(g_fetch_version.load(std::memory_order_acquire),
                            std::memory_order_release);
    schedule_bg_poll(ui);

    WorkspaceTab effective_tab = WorkspaceTab::Landing;
    Palette pal;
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
        pal = state.palette();
        collapsed = state.sidebar_collapsed;
        dark_mode = state.dark_mode;
        server_unreachable = state.server_unreachable;
        loading_projects = state.loading_projects;
        last_error = state.last_error;
        if (const Project* proj = state.selected_project_locked()) {
            project_title = proj->title;
            project_path_missing = proj->path_missing;
        }
        api_base_url = state.api ? state.api->base_url() : resolve_api_base_url();
    }

    // Keep BamboUI's global theme synchronized if dark_mode changed externally.
    static std::optional<bool> last_synced_dark;
    if (!last_synced_dark.has_value() || *last_synced_dark != dark_mode) {
        bamboo::Theme::set(make_bamboo_theme(pal));
        last_synced_dark = dark_mode;
    }

    Element root = div().flex().size_full().bg(to_bamboo_color(pal.sidebar));

    if (!collapsed) {
        root.child(build_sidebar(ui, state));
        resize::ResizeProps bar;
        bar.axis = resize::ResizeAxis::Horizontal;
        bar.handle = resize::ResizeHandle::Hairline;
        bar.thickness = 6.0f;
        bar.line_thickness = 1.0f;
        bar.line_color = "border";
        bar.ratio = 0.21f;
        bar.min_a = 180.0f;
        bar.min_b = 520.0f;
        bar.radius = 0.0f;
        bar.key = "cowriter_sidebar_split";
        root.child(resize::build(bar, ui));
    }

    Element workspace_col =
        div().flex_col().grow(1.0f).basis(px(0.0f)).bg(to_bamboo_color(pal.sidebar));

    workspace_col.child(build_header_bar(
        ui,
        state,
        pal,
        effective_tab,
        settings_open,
        collapsed,
        dark_mode,
        server_unreachable,
        loading_projects,
        project_title,
        project_path_missing));

    if (server_unreachable) {
        workspace_col.child(
            build_server_down_banner(ui, state, pal, loading_projects, api_base_url));
    } else if (last_error.has_value() && !last_error->empty() &&
               effective_tab != WorkspaceTab::Landing) {
        workspace_col.child(build_error_banner(ui, state, pal, *last_error));
    }

    // Linear-style inset rounded content frame.
    Element pane_outer = div()
                             .flex_col()
                             .grow(1.0f)
                             .basis(px(0.0f))
                             .pr(8.0f)
                             .pb(8.0f)
                             .pl(collapsed ? 8.0f : 0.0f);

    Element pane = div()
                       .flex_col()
                       .size_full()
                       .rounded(metrics::kRadiusPane)
                       .border(1.0f, to_bamboo_color(pal.border_soft))
                       .bg(to_bamboo_color(pal.bg));

    switch (effective_tab) {
        case WorkspaceTab::Landing:
            pane.child(build_landing(ui, state));
            break;
        case WorkspaceTab::Chat:
            pane.child(build_chat_view(ui, state));
            break;
        case WorkspaceTab::Settings:
            pane.child(build_settings_view(ui, state));
            break;
        case WorkspaceTab::Work:
        case WorkspaceTab::Documents:
        case WorkspaceTab::Memories:
        case WorkspaceTab::Instructions:
        case WorkspaceTab::Citations:
            pane.child(build_wave2_placeholder(ui, state, pal, effective_tab, project_title));
            break;
    }

    pane_outer.child(pane);
    workspace_col.child(pane_outer);
    root.child(workspace_col);
    return root;
}

}  // namespace cowriter::ui
