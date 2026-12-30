#include "ui/sidebar.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "core/providers.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct TabSpec {
    WorkspaceTab tab;
    const char* label;
    const char* icon;
};

constexpr std::array<TabSpec, 6> kWorkspaceTabs = {{
    {WorkspaceTab::Chat, "Chat", icons::kChat},
    {WorkspaceTab::Work, "Work", icons::kPen},
    {WorkspaceTab::Documents, "Documents", icons::kFile},
    {WorkspaceTab::Memories, "Memories", icons::kNotebook},
    {WorkspaceTab::Instructions, "Instructions", icons::kBrief},
    {WorkspaceTab::Citations, "Citations", icons::kCite},
}};

bamboo::Element section_header(
    const char* title,
    const Palette& pal,
    std::optional<std::size_t> count = std::nullopt) {
    using namespace bamboo;

    Element row = div()
                      .flex()
                      .items_center()
                      .justify_between()
                      .px(8.0f)
                      .pt(8.0f)
                      .pb(4.0f)
                      .full_width();
    row.child(ui_label(title, 11.0f, to_bamboo_color(pal.text_3), FontWeight::SemiBold)
                  .letter_spacing(0.4f));

    if (count.has_value()) {
        Element badge = div()
                            .px(6.0f)
                            .py(1.0f)
                            .rounded(4.0f)
                            .bg(to_bamboo_color(pal.hover));
        badge.child(ui_label(
            std::to_string(*count), 10.5f, to_bamboo_color(pal.text_3), FontWeight::Medium));
        row.child(badge);
    }
    return row;
}

bamboo::Element nav_row(
    const char* icon_svg,
    const std::string& title,
    bool active,
    const Palette& pal,
    std::function<void()> on_click,
    bool warn_dot = false) {
    using namespace bamboo;

    const Color bg = active ? to_bamboo_color(pal.accent_surface()) : colors::transparent;
    const Color fg = active ? to_bamboo_color(pal.text) : to_bamboo_color(pal.text_2);
    const Color icon_tint = active
                                ? to_bamboo_color(pal.accent)
                                : (warn_dot ? to_bamboo_color(pal.status_warning)
                                            : to_bamboo_color(pal.text_3));

    Element row = div()
                      .flex()
                      .items_center()
                      .gap(8.0f)
                      .h(px(30.0f))
                      .px(8.0f)
                      .full_width()
                      .rounded(metrics::kRadiusSm)
                      .bg(bg)
                      .cursor(Cursor::Hand);

    if (!active) {
        Style hover = row.style();
        hover.bg = to_bamboo_color(pal.hover);
        row.hover_style(hover);
    }

    row.child(svg_icon(icon_svg, 14.5f, icon_tint));
    row.child(
        ui_label(title, 13.0f, fg, active ? FontWeight::Medium : FontWeight::Regular)
            .grow(1.0f)
            .basis(px(0.0f))
            .ellipsis());

    if (warn_dot) {
        row.child(div()
                      .size(px(6.0f), px(6.0f))
                      .shrink(0.0f)
                      .rounded_full()
                      .bg(to_bamboo_color(pal.status_warning)));
    }

    row.on_click(std::move(on_click));
    return row;
}

}  // namespace

bamboo::Element build_sidebar(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    struct SidebarProjectItem {
        std::string id;
        std::string title;
        bool path_missing = false;
    };

    Palette pal;
    WorkspaceTab active_tab = WorkspaceTab::Landing;
    bool settings_open = false;
    bool dark_mode = true;
    bool loading_projects = false;
    bool server_unreachable = false;
    std::optional<std::string> selected_project_id;
    std::vector<SidebarProjectItem> projects;
    std::string model_label;
    std::string model_subtitle;
    bool has_connection = false;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        pal = state.palette();
        active_tab = state.active_tab;
        settings_open = state.settings_open;
        dark_mode = state.dark_mode;
        loading_projects = state.loading_projects;
        server_unreachable = state.server_unreachable;
        selected_project_id = state.selected_project_id;
        projects.reserve(state.projects.size());
        for (const auto& p : state.projects) {
            projects.push_back(SidebarProjectItem{p.id, p.title, p.path_missing});
        }

        const ProviderConnection* active_conn = nullptr;
        if (state.selected_connection_id.has_value()) {
            for (const auto& c : state.connections) {
                if (c.id == *state.selected_connection_id) {
                    active_conn = &c;
                    break;
                }
            }
        } else if (!state.connections.empty()) {
            active_conn = &state.connections.front();
        }

        if (active_conn != nullptr) {
            has_connection = true;
            if (state.selected_model_id.has_value() && !state.selected_model_id->empty()) {
                model_label = *state.selected_model_id;
            } else if (!active_conn->account_label.empty()) {
                model_label = active_conn->account_label;
            } else {
                model_label = providers::provider_display_name(active_conn->provider_id);
            }
            model_subtitle = (active_conn->provider_id == "ollama") ? "Local model" : "Cloud provider";
        } else {
            model_label = "No model connected";
            model_subtitle = "Open Settings to connect";
        }
    }

    Element sidebar = div()
                          .flex_col()
                          .w(px(metrics::kSidebarWidth))
                          .h(pct(100.0f))
                          .bg(to_bamboo_color(pal.sidebar));

    // Top brand header
    Element brand_row = div()
                            .flex()
                            .items_center()
                            .justify_between()
                            .h(px(metrics::kHeaderHeight))
                            .px(10.0f)
                            .full_width()
                            .shrink(0.0f);

    Element wordmark_btn = div()
                               .flex()
                               .items_center()
                               .gap(8.0f)
                               .h(px(30.0f))
                               .px(6.0f)
                               .rounded(metrics::kRadiusControl)
                               .cursor(Cursor::Hand);
    Style wordmark_hover = wordmark_btn.style();
    wordmark_hover.bg = to_bamboo_color(pal.hover);
    wordmark_btn.hover_style(wordmark_hover);
    wordmark_btn.child(svg_icon(icons::kQuill, 17.0f, to_bamboo_color(pal.accent)));
    wordmark_btn.child(
        ui_label("Cowriter", 15.0f, to_bamboo_color(pal.wordmark), FontWeight::SemiBold));
    wordmark_btn.on_click([&state, &ui]() { open_landing(state, ui); });
    brand_row.child(wordmark_btn);

    Element refresh_btn = div()
                              .size(px(26.0f), px(26.0f))
                              .rounded(metrics::kRadiusSm)
                              .flex()
                              .items_center()
                              .justify_center()
                              .cursor(Cursor::Hand)
                              .shrink(0.0f);
    Style refresh_hover = refresh_btn.style();
    refresh_hover.bg = to_bamboo_color(pal.hover);
    refresh_btn.hover_style(refresh_hover);
    refresh_btn.child(svg_icon(
        icons::kRefresh,
        13.5f,
        to_bamboo_color(loading_projects ? pal.status_running : pal.text_3)));
    refresh_btn.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });
    brand_row.child(refresh_btn);

    sidebar.child(brand_row);

    // Scrollable navigation & projects body
    ScrollOptions scroll_opts;
    scroll_opts.enabled = true;
    scroll_opts.mode = ScrollbarMode::Auto;
    scroll_opts.width = 4.0f;
    scroll_opts.hover_width = 7.0f;
    scroll_opts.inset = 2.0f;
    scroll_opts.reserve_space = false;

    Element body = div()
                       .flex_col()
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .px(8.0f)
                       .pb(12.0f)
                       .gap(2.0f)
                       .scroll_options(scroll_opts)
                       .scroll_key("cowriter_sidebar_scroll");

    // Home navigation item
    body.child(nav_row(
        icons::kProjects,
        "Home",
        !settings_open && active_tab == WorkspaceTab::Landing,
        pal,
        [&state, &ui]() { open_landing(state, ui); }));

    // Workspace tabs for the currently open project
    if (selected_project_id.has_value()) {
        body.child(section_header("WORKSPACE", pal));
        for (const auto& spec : kWorkspaceTabs) {
            const bool is_active = !settings_open && active_tab == spec.tab;
            const WorkspaceTab tab_copy = spec.tab;
            body.child(nav_row(spec.icon, spec.label, is_active, pal, [&state, &ui, tab_copy]() {
                select_workspace_tab(state, ui, tab_copy);
            }));
        }
    }

    // Projects section
    body.child(section_header("PROJECTS", pal, projects.size()));

    if (loading_projects && projects.empty()) {
        body.child(div()
                       .px(8.0f)
                       .py(6.0f)
                       .child(ui_label("Loading projects...", 12.5f, to_bamboo_color(pal.text_3))));
    } else if (server_unreachable && projects.empty()) {
        Element offline = div().flex().items_center().gap(6.0f).px(8.0f).py(6.0f);
        offline.child(svg_icon(icons::kWarning, 13.0f, to_bamboo_color(pal.status_warning)));
        offline.child(ui_label("Server unreachable", 12.5f, to_bamboo_color(pal.status_warning)));
        body.child(offline);
    } else if (projects.empty()) {
        body.child(div()
                       .px(8.0f)
                       .py(6.0f)
                       .child(ui_label("No projects yet", 12.5f, to_bamboo_color(pal.text_3))));
    } else {
        for (const auto& proj : projects) {
            const bool selected =
                selected_project_id.has_value() && *selected_project_id == proj.id;
            const std::string pid = proj.id;
            body.child(nav_row(
                icons::kFolder,
                proj.title,
                selected,
                pal,
                [&state, &ui, pid]() { select_project_and_open(state, ui, pid); },
                proj.path_missing));
        }
    }

    sidebar.child(body);

    // Footer divider
    sidebar.child(div().h(px(1.0f)).full_width().bg(to_bamboo_color(pal.border_soft)).shrink(0.0f));

    // Footer: model summary + Settings & Dark/Light toggle
    Element footer = div().flex_col().gap(4.0f).p(8.0f).full_width().shrink(0.0f);

    Element model_btn = div()
                            .flex()
                            .items_center()
                            .gap(8.0f)
                            .px(8.0f)
                            .py(6.0f)
                            .full_width()
                            .rounded(metrics::kRadiusControl)
                            .cursor(Cursor::Hand);
    Style model_hover = model_btn.style();
    model_hover.bg = to_bamboo_color(pal.hover);
    model_btn.hover_style(model_hover);
    model_btn.child(div()
                        .size(px(7.0f), px(7.0f))
                        .shrink(0.0f)
                        .rounded_full()
                        .bg(to_bamboo_color(has_connection ? pal.status_completed
                                                           : pal.status_warning)));
    Element model_text = div().flex_col().gap(1.0f).grow(1.0f).basis(px(0.0f));
    model_text.child(ui_label(
                         model_label,
                         12.0f,
                         to_bamboo_color(has_connection ? pal.text : pal.text_2),
                         FontWeight::Medium)
                         .ellipsis());
    model_text.child(
        ui_label(model_subtitle, 11.0f, to_bamboo_color(pal.text_3)).ellipsis());
    model_btn.child(model_text);
    model_btn.on_click([&state, &ui]() { toggle_settings(state, ui); });
    footer.child(model_btn);

    Element controls = div().flex().items_center().gap(4.0f).full_width();

    Element settings_btn = div()
                               .flex()
                               .items_center()
                               .gap(7.0f)
                               .h(px(32.0f))
                               .px(8.0f)
                               .grow(1.0f)
                               .basis(px(0.0f))
                               .rounded(metrics::kRadiusControl)
                               .bg(settings_open ? to_bamboo_color(pal.accent_surface())
                                                 : colors::transparent)
                               .cursor(Cursor::Hand);
    if (!settings_open) {
        Style s_hover = settings_btn.style();
        s_hover.bg = to_bamboo_color(pal.hover);
        settings_btn.hover_style(s_hover);
    }
    settings_btn.child(svg_icon(
        icons::kSettings,
        14.5f,
        to_bamboo_color(settings_open ? pal.accent : pal.text_2)));
    settings_btn.child(ui_label(
        "Settings",
        13.0f,
        to_bamboo_color(settings_open ? pal.text : pal.text_2),
        settings_open ? FontWeight::Medium : FontWeight::Regular));
    settings_btn.on_click([&state, &ui]() { toggle_settings(state, ui); });
    controls.child(settings_btn);

    Element theme_btn = div()
                            .flex()
                            .items_center()
                            .justify_center()
                            .gap(5.0f)
                            .h(px(32.0f))
                            .px(9.0f)
                            .rounded(metrics::kRadiusControl)
                            .border(1.0f, to_bamboo_color(pal.border_soft))
                            .cursor(Cursor::Hand)
                            .shrink(0.0f);
    Style t_hover = theme_btn.style();
    t_hover.bg = to_bamboo_color(pal.hover);
    theme_btn.hover_style(t_hover);
    theme_btn.child(svg_icon(icons::kAppearance, 13.5f, to_bamboo_color(pal.text_2)));
    theme_btn.child(
        ui_label(dark_mode ? "Dark" : "Light", 12.0f, to_bamboo_color(pal.text_2), FontWeight::Medium));
    theme_btn.on_click([&state, &ui]() { toggle_dark_mode(state, ui); });
    controls.child(theme_btn);

    footer.child(controls);
    sidebar.child(footer);
    return sidebar;
}

}  // namespace cowriter::ui
