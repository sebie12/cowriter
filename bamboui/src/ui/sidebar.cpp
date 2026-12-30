#include "ui/sidebar.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "core/providers.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct WorkspaceTabSpec {
    WorkspaceTab tab;
    const char* label;
    const char* icon;
};

constexpr std::array<WorkspaceTabSpec, 6> kWorkspaceTabs = {{
    {WorkspaceTab::Chat, "Chat", icons::kChat},
    {WorkspaceTab::Work, "Work", icons::kPen},
    {WorkspaceTab::Documents, "Documents", icons::kFile},
    {WorkspaceTab::Memories, "Memories", icons::kNotebook},
    {WorkspaceTab::Instructions, "Instructions", icons::kBrief},
    {WorkspaceTab::Citations, "Citations", icons::kCite},
}};

bamboo::Element build_section_header(
    const char* title,
    const Palette& palette,
    std::optional<std::size_t> count = std::nullopt) {
    using namespace bamboo;

    Element header_row = div()
                             .flex()
                             .items_center()
                             .justify_between()
                             .px(8.0f)
                             .pt(8.0f)
                             .pb(4.0f)
                             .full_width();
    header_row.child(ui_label(title, 11.0f, to_bamboo_color(palette.text_3), FontWeight::SemiBold)
                         .letter_spacing(0.4f));

    if (count.has_value()) {
        Element count_badge = div()
                                  .px(6.0f)
                                  .py(1.0f)
                                  .rounded(4.0f)
                                  .bg(to_bamboo_color(palette.hover));
        count_badge.child(ui_label(
            std::to_string(*count), 10.5f, to_bamboo_color(palette.text_3), FontWeight::Medium));
        header_row.child(count_badge);
    }
    return header_row;
}

bamboo::Element build_navigation_row(
    const char* icon_svg,
    const std::string& title,
    bool active,
    const Palette& palette,
    std::function<void()> on_click,
    bool show_warning_dot = false) {
    using namespace bamboo;

    const Color background_color =
        active ? to_bamboo_color(palette.accent_surface()) : colors::transparent;
    const Color foreground_color =
        active ? to_bamboo_color(palette.text) : to_bamboo_color(palette.text_2);
    const Color icon_tint = active
                                ? to_bamboo_color(palette.accent)
                                : (show_warning_dot ? to_bamboo_color(palette.status_warning)
                                                    : to_bamboo_color(palette.text_3));

    Element navigation_row = div()
                                 .flex()
                                 .items_center()
                                 .gap(8.0f)
                                 .h(px(30.0f))
                                 .px(8.0f)
                                 .full_width()
                                 .rounded(metrics::kRadiusSm)
                                 .bg(background_color)
                                 .cursor(Cursor::Hand);

    if (!active) {
        Style hover_style = navigation_row.style();
        hover_style.bg = to_bamboo_color(palette.hover);
        navigation_row.hover_style(hover_style);
    }

    navigation_row.child(svg_icon(icon_svg, 14.5f, icon_tint));
    navigation_row.child(
        ui_label(
            title, 13.0f, foreground_color, active ? FontWeight::Medium : FontWeight::Regular)
            .grow(1.0f)
            .basis(px(0.0f))
            .ellipsis());

    if (show_warning_dot) {
        navigation_row.child(div()
                                 .size(px(6.0f), px(6.0f))
                                 .shrink(0.0f)
                                 .rounded_full()
                                 .bg(to_bamboo_color(palette.status_warning)));
    }

    navigation_row.on_click(std::move(on_click));
    return navigation_row;
}

}  // namespace

bamboo::Element build_sidebar(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    struct SidebarProjectSummary {
        std::string id;
        std::string title;
        bool path_missing = false;
    };

    Palette palette;
    WorkspaceTab active_tab = WorkspaceTab::Landing;
    bool settings_open = false;
    bool dark_mode = true;
    bool loading_projects = false;
    bool server_unreachable = false;
    std::optional<std::string> selected_project_id;
    std::vector<SidebarProjectSummary> projects;
    std::string model_label;
    std::string model_subtitle;
    bool has_connection = false;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        palette = state.palette();
        active_tab = state.active_tab;
        settings_open = state.settings_open || state.active_tab == WorkspaceTab::Settings;
        dark_mode = state.dark_mode;
        loading_projects = state.loading_projects;
        server_unreachable = state.server_unreachable;
        selected_project_id = state.selected_project_id;
        projects.reserve(state.projects.size());
        for (const auto& project : state.projects) {
            projects.push_back(
                SidebarProjectSummary{project.id, project.title, project.path_missing});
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
            has_connection = true;
            if (state.selected_model_id.has_value() && !state.selected_model_id->empty()) {
                model_label = *state.selected_model_id;
            } else if (!active_connection->account_label.empty()) {
                model_label = active_connection->account_label;
            } else {
                model_label = providers::provider_display_name(active_connection->provider_id);
            }
            model_subtitle =
                (active_connection->provider_id == "ollama") ? "Local model" : "Cloud provider";
        } else {
            model_label = "No model connected";
            model_subtitle = "Open Settings to connect";
        }
    }

    Element sidebar = div()
                          .flex_col()
                          .w(px(metrics::kSidebarWidth))
                          .h(pct(100.0f))
                          .bg(to_bamboo_color(palette.sidebar));

    // Top brand header
    Element brand_row = div()
                            .flex()
                            .items_center()
                            .justify_between()
                            .h(px(metrics::kHeaderHeight))
                            .px(10.0f)
                            .full_width()
                            .shrink(0.0f);

    Element wordmark_button = div()
                                  .flex()
                                  .items_center()
                                  .gap(8.0f)
                                  .h(px(30.0f))
                                  .px(6.0f)
                                  .rounded(metrics::kRadiusControl)
                                  .cursor(Cursor::Hand);
    Style wordmark_hover_style = wordmark_button.style();
    wordmark_hover_style.bg = to_bamboo_color(palette.hover);
    wordmark_button.hover_style(wordmark_hover_style);
    wordmark_button.child(svg_icon(icons::kQuill, 17.0f, to_bamboo_color(palette.accent)));
    wordmark_button.child(
        ui_label("Cowriter", 15.0f, to_bamboo_color(palette.wordmark), FontWeight::SemiBold));
    wordmark_button.on_click([&state, &ui]() { open_landing(state, ui); });
    brand_row.child(wordmark_button);

    Element refresh_button = div()
                                 .size(px(26.0f), px(26.0f))
                                 .rounded(metrics::kRadiusSm)
                                 .flex()
                                 .items_center()
                                 .justify_center()
                                 .cursor(Cursor::Hand)
                                 .shrink(0.0f);
    Style refresh_hover_style = refresh_button.style();
    refresh_hover_style.bg = to_bamboo_color(palette.hover);
    refresh_button.hover_style(refresh_hover_style);
    refresh_button.child(svg_icon(
        icons::kRefresh,
        13.5f,
        to_bamboo_color(loading_projects ? palette.status_running : palette.text_3)));
    refresh_button.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });
    brand_row.child(refresh_button);

    sidebar.child(brand_row);

    // Scrollable navigation & projects body
    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.mode = ScrollbarMode::Auto;
    scroll_options.width = 4.0f;
    scroll_options.hover_width = 7.0f;
    scroll_options.inset = 2.0f;
    scroll_options.reserve_space = false;

    Element body = div()
                       .flex_col()
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .px(8.0f)
                       .pb(12.0f)
                       .gap(2.0f)
                       .scroll_options(scroll_options)
                       .scroll_key("cowriter_sidebar_scroll");

    // Home navigation item
    body.child(build_navigation_row(
        icons::kProjects,
        "Home",
        !settings_open && active_tab == WorkspaceTab::Landing,
        palette,
        [&state, &ui]() { open_landing(state, ui); }));

    // Workspace tabs for the currently open project
    if (selected_project_id.has_value()) {
        body.child(build_section_header("WORKSPACE", palette));
        for (const auto& tab_spec : kWorkspaceTabs) {
            const bool is_active = !settings_open && active_tab == tab_spec.tab;
            const WorkspaceTab target_tab = tab_spec.tab;
            body.child(build_navigation_row(
                tab_spec.icon, tab_spec.label, is_active, palette, [&state, &ui, target_tab]() {
                    select_workspace_tab(state, ui, target_tab);
                }));
        }
    }

    // Projects section
    body.child(build_section_header("PROJECTS", palette, projects.size()));

    if (loading_projects && projects.empty()) {
        body.child(div()
                       .px(8.0f)
                       .py(6.0f)
                       .child(ui_label(
                           "Loading projects...", 12.5f, to_bamboo_color(palette.text_3))));
    } else if (server_unreachable && projects.empty()) {
        Element offline_row = div().flex().items_center().gap(6.0f).px(8.0f).py(6.0f);
        offline_row.child(
            svg_icon(icons::kWarning, 13.0f, to_bamboo_color(palette.status_warning)));
        offline_row.child(
            ui_label("Server unreachable", 12.5f, to_bamboo_color(palette.status_warning)));
        body.child(offline_row);
    } else if (projects.empty()) {
        body.child(div()
                       .px(8.0f)
                       .py(6.0f)
                       .child(ui_label("No projects yet", 12.5f, to_bamboo_color(palette.text_3))));
    } else {
        for (const auto& project : projects) {
            const bool is_selected =
                selected_project_id.has_value() && *selected_project_id == project.id;
            const std::string project_id = project.id;
            body.child(build_navigation_row(
                icons::kFolder,
                project.title,
                is_selected,
                palette,
                [&state, &ui, project_id]() { select_project_and_open(state, ui, project_id); },
                project.path_missing));
        }
    }

    sidebar.child(body);

    // Footer divider
    sidebar.child(
        div().h(px(1.0f)).full_width().bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // Footer: model summary + Settings & Dark/Light toggle
    Element footer = div().flex_col().gap(4.0f).p(8.0f).full_width().shrink(0.0f);

    Element model_button = div()
                               .flex()
                               .items_center()
                               .gap(8.0f)
                               .px(8.0f)
                               .py(6.0f)
                               .full_width()
                               .rounded(metrics::kRadiusControl)
                               .cursor(Cursor::Hand);
    Style model_hover_style = model_button.style();
    model_hover_style.bg = to_bamboo_color(palette.hover);
    model_button.hover_style(model_hover_style);
    model_button.child(div()
                           .size(px(7.0f), px(7.0f))
                           .shrink(0.0f)
                           .rounded_full()
                           .bg(to_bamboo_color(has_connection ? palette.status_completed
                                                              : palette.status_warning)));
    Element model_text_column = div().flex_col().gap(1.0f).grow(1.0f).basis(px(0.0f));
    model_text_column.child(ui_label(
                                model_label,
                                12.0f,
                                to_bamboo_color(has_connection ? palette.text : palette.text_2),
                                FontWeight::Medium)
                                .ellipsis());
    model_text_column.child(
        ui_label(model_subtitle, 11.0f, to_bamboo_color(palette.text_3)).ellipsis());
    model_button.child(model_text_column);
    model_button.on_click([&state, &ui]() { toggle_settings(state, ui); });
    footer.child(model_button);

    Element controls_row = div().flex().items_center().gap(4.0f).full_width();

    Element settings_button = div()
                                  .flex()
                                  .items_center()
                                  .gap(7.0f)
                                  .h(px(32.0f))
                                  .px(8.0f)
                                  .grow(1.0f)
                                  .basis(px(0.0f))
                                  .rounded(metrics::kRadiusControl)
                                  .bg(settings_open ? to_bamboo_color(palette.accent_surface())
                                                    : colors::transparent)
                                  .cursor(Cursor::Hand);
    if (!settings_open) {
        Style settings_hover_style = settings_button.style();
        settings_hover_style.bg = to_bamboo_color(palette.hover);
        settings_button.hover_style(settings_hover_style);
    }
    settings_button.child(svg_icon(
        icons::kSettings,
        14.5f,
        to_bamboo_color(settings_open ? palette.accent : palette.text_2)));
    settings_button.child(ui_label(
        "Settings",
        13.0f,
        to_bamboo_color(settings_open ? palette.text : palette.text_2),
        settings_open ? FontWeight::Medium : FontWeight::Regular));
    settings_button.on_click([&state, &ui]() { toggle_settings(state, ui); });
    controls_row.child(settings_button);

    Element theme_button = div()
                               .flex()
                               .items_center()
                               .justify_center()
                               .gap(5.0f)
                               .h(px(32.0f))
                               .px(9.0f)
                               .rounded(metrics::kRadiusControl)
                               .border(1.0f, to_bamboo_color(palette.border_soft))
                               .cursor(Cursor::Hand)
                               .shrink(0.0f);
    Style theme_hover_style = theme_button.style();
    theme_hover_style.bg = to_bamboo_color(palette.hover);
    theme_button.hover_style(theme_hover_style);
    theme_button.child(svg_icon(icons::kAppearance, 13.5f, to_bamboo_color(palette.text_2)));
    theme_button.child(ui_label(
        dark_mode ? "Dark" : "Light",
        12.0f,
        to_bamboo_color(palette.text_2),
        FontWeight::Medium));
    theme_button.on_click([&state, &ui]() { toggle_dark_mode(state, ui); });
    controls_row.child(theme_button);

    footer.child(controls_row);
    sidebar.child(footer);
    return sidebar;
}

}  // namespace cowriter::ui
