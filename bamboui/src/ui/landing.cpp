#include "ui/landing.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <bamboo/components/input/InputApi.hpp>

#include "core/providers.hpp"
#include "core/text_utils.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

constexpr std::size_t kFilterThreshold = 6;

// Exact art from desktop/assets/ascii-quill.txt.
constexpr std::array<std::string_view, 35> kAsciiQuillLines = {
    "                                            .=+**::",
    "                                         .*-.:%@==+:",
    "                                      -===-+@%*=-*-",
    "                                   .*-+.:#%+-.:-*.",
    "                                .-*-::-**=...=++.",
    "                               #-=-.=*@*=-==-:",
    "                             ++-:+#+%*=---+*-",
    "                           --+-.-#*+-.:-=##",
    "                         -=+:--#+*=:..:=++",
    "                       .*+=.=#%%@+...:=##.",
    "                      *-:.:#*+#+:..::-=+.",
    "                    .#--::=*%#+-...:=++",
    "                   +=--:-*+%+-...:=+#=",
    "                 .=%+-:+*#*+:...:=#%:",
    "                :*:.:=#:@#*-.::-:-*#",
    "              .-:-..=%=%+=....-+#@*",
    "             .+#--.=+#*=-....-=*=",
    "            :==:-:#=%+------=#+-",
    "            *++-=***=:....-+#@:",
    "           -:-+*:#+-..-+++*-:",
    "         ...-++-@*-:..:+==.",
    "          ::+:*#-..==+=.",
    "          .=:#++::..",
    "          -:+. .:.",
    "         :--     .",
    "        :--                ..-=---.",
    "      .:-=                .%@#-:+@@@=",
    "     .+#=                 -@*=-=++*@#",
    "     -:#                  *:--++*#**@:",
    "    ::#.                 :=:==##@@@@@-",
    "   -:+.                  =.::...=*=#@%",
    "   :+                   ::::...:-*-+#@-",
    "  +=.                   =.:....:=+=-*@%",
    " -=.                   .-*+:..:==#+#@@*",
    ".-.                      .-+%#***##%*:",
};

struct LandingProjectItem {
    std::string id;
    std::string title;
    std::optional<std::string> path;
    bool path_missing = false;
    std::string updated_at;
};

struct LandingModelSummary {
    std::string name;
    bool local = false;
    bool no_tools = false;
};

std::string& filter_query_state() {
    static std::string query;
    return query;
}

bamboo::Element build_ascii_quill(float font_size, const Palette& palette) {
    using namespace bamboo;

    Element column = div().flex_col().shrink(0.0f);
    for (const std::string_view line : kAsciiQuillLines) {
        Element row = text(line)
                          .font_family("monospace")
                          .text_size(font_size)
                          .leading(1.15f)
                          .text_color(to_bamboo_color(palette.text_2))
                          .text_wrap(TextWrap::NoWrap)
                          .text_selectable(false);
        column.child(row);
    }
    return column;
}

bamboo::Element build_project_row(
    bamboo::Ui& ui,
    AppState& state,
    const LandingProjectItem& project,
    const Palette& palette) {
    using namespace bamboo;

    Element row = div()
                      .flex_col()
                      .gap(3.0f)
                      .px(12.0f)
                      .py(9.0f)
                      .full_width()
                      .rounded(9.0f)
                      .cursor(Cursor::Hand);
    Style hover_style = row.style();
    hover_style.bg = to_bamboo_color(palette.hover);
    row.hover_style(hover_style);

    Element top_line = div().flex().items_baseline().justify_between().gap(16.0f).full_width();
    top_line.child(ui_label(project.title, 14.5f, to_bamboo_color(palette.text))
                       .leading(1.35f)
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .ellipsis());
    if (!project.updated_at.empty()) {
        top_line.child(ui_label(
                           format_relative_time(project.updated_at),
                           12.0f,
                           to_bamboo_color(palette.text_3))
                           .shrink(0.0f));
    }
    row.child(top_line);

    if (project.path_missing) {
        Element missing_line = div().flex().items_center().gap(4.0f).full_width();
        missing_line.child(
            svg_icon(icons::kWarning, 12.0f, to_bamboo_color(palette.status_warning)));
        const std::string display = project.path.has_value()
                                        ? format_display_path(*project.path)
                                        : std::string();
        missing_line.child(ui_label(
                               "Folder not found: " + display,
                               12.0f,
                               to_bamboo_color(palette.status_warning))
                               .grow(1.0f)
                               .basis(px(0.0f))
                               .ellipsis());
        row.child(missing_line);
    } else if (project.path.has_value() && !project.path->empty()) {
        row.child(ui_label(
                      format_display_path(*project.path),
                      12.0f,
                      to_bamboo_color(palette.text_3))
                      .ellipsis());
    } else {
        row.child(ui_label("No project folder", 12.0f, to_bamboo_color(palette.text_3)));
    }

    const std::string project_id = project.id;
    row.on_click([&state, &ui, project_id]() { select_project_and_open(state, ui, project_id); });
    return row;
}

bamboo::Element build_menu_footer_button(
    bamboo::Ui& ui,
    AppState& state,
    bool primary,
    bool has_error,
    bool loading_projects,
    const Palette& palette) {
    using namespace bamboo;

    const bool accent_fill = primary && !has_error;
    const Color foreground = to_bamboo_color(
        loading_projects && has_error ? palette.text_3
                                      : (accent_fill ? palette.accent_ink : palette.accent));

    Element wrapper = div().flex_col().full_width().shrink(0.0f);
    wrapper.child(
        div().h(px(1.0f)).full_width().bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    Element button = div()
                         .flex()
                         .items_center()
                         .justify_center()
                         .gap(8.0f)
                         .h(px(50.0f))
                         .full_width()
                         .shrink(0.0f)
                         .rounded_bl(metrics::kRadiusLg)
                         .rounded_br(metrics::kRadiusLg)
                         .bg(accent_fill ? to_bamboo_color(palette.accent) : colors::transparent)
                         .cursor(Cursor::Hand);
    if (!accent_fill) {
        Style hover_style = button.style();
        hover_style.bg = to_bamboo_color(palette.hover);
        button.hover_style(hover_style);
    }

    if (has_error) {
        button.child(svg_icon(icons::kRefresh, 15.0f, foreground));
        button.child(ui_label(
            loading_projects ? "Checking…" : "Try again", 14.0f, foreground, FontWeight::SemiBold));
        button.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });
    } else {
        button.child(svg_icon(icons::kPlus, 15.0f, foreground));
        button.child(ui_label("New project", 14.0f, foreground, FontWeight::SemiBold));
        Element keys_wrap = div();
        keys_wrap.style().margin.left = 4.0f;
        keys_wrap.child(shortcut_chips({"Ctrl", "N"}, palette));
        button.child(keys_wrap);
        button.on_click([&state, &ui]() { open_new_project_modal(state, ui); });
    }
    wrapper.child(button);
    return wrapper;
}

bamboo::Element build_model_button(
    bamboo::Ui& ui,
    AppState& state,
    const std::optional<LandingModelSummary>& model,
    const Palette& palette) {
    using namespace bamboo;

    Element button = div()
                         .flex()
                         .items_center()
                         .justify_center()
                         .gap(7.0f)
                         .min_h(px(32.0f))
                         .px(10.0f)
                         .rounded(metrics::kRadiusMd)
                         .cursor(Cursor::Hand);
    Style hover_style = button.style();
    hover_style.bg = to_bamboo_color(palette.hover);
    button.hover_style(hover_style);

    if (model.has_value()) {
        const char* glyph = icons::kCloud;
        const char* where_label = "cloud provider";
        Color detail_color = to_bamboo_color(palette.text_3);
        Color icon_color = to_bamboo_color(palette.text_2);
        if (model->no_tools) {
            glyph = icons::kWarning;
            where_label = "can't use tools, choose another";
            detail_color = to_bamboo_color(palette.status_warning);
            icon_color = detail_color;
        } else if (model->local) {
            glyph = icons::kLocal;
            where_label = "on this computer";
        }
        button.child(svg_icon(glyph, 15.0f, icon_color));
        button.child(ui_label("Chat model:", 13.0f, to_bamboo_color(palette.text_2)));
        button.child(ui_label(model->name, 13.0f, to_bamboo_color(palette.text), FontWeight::Medium));
        button.child(ui_label(std::string("· ") + where_label, 13.0f, detail_color));
    } else {
        button.child(svg_icon(icons::kWarning, 15.0f, to_bamboo_color(palette.status_warning)));
        button.child(ui_label(
            "Connect a model to use AI help",
            13.0f,
            to_bamboo_color(palette.status_warning),
            FontWeight::Medium));
        button.child(svg_icon(icons::kChevronRight, 14.0f, to_bamboo_color(palette.status_warning)));
    }

    button.on_click([&state, &ui]() { toggle_settings(state, ui); });
    return button;
}

}  // namespace

LandingView::LandingView(AppState& state) : state_(state) {}

bamboo::Element LandingView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    AppState& state = state_;
    Palette palette;
    bool loading_projects = false;
    bool server_unreachable = false;
    std::optional<std::string> last_error;
    std::vector<LandingProjectItem> all_projects;
    std::optional<LandingModelSummary> model_summary;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        palette = state.palette();
        loading_projects = state.loading_projects;
        server_unreachable = state.server_unreachable;
        last_error = state.last_error;

        all_projects.reserve(state.projects.size());
        for (const auto& project : state.projects) {
            all_projects.push_back(LandingProjectItem{
                project.id, project.title, project.path, project.path_missing, project.updated_at});
        }

        if (!state.connections.empty()) {
            const ProviderConnection* active_connection = &state.connections.front();
            if (state.selected_connection_id.has_value()) {
                for (const auto& connection : state.connections) {
                    if (connection.id == *state.selected_connection_id) {
                        active_connection = &connection;
                        break;
                    }
                }
            }
            LandingModelSummary summary;
            summary.local = (active_connection->provider_id == "ollama");
            if (state.selected_model_id.has_value() && !state.selected_model_id->empty()) {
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
            }
            model_summary = std::move(summary);
        }
    }

    const float viewport_width = ui.width() > 0.0f ? ui.width() : 1280.0f;
    const float viewport_height = ui.height() > 0.0f ? ui.height() : 800.0f;
    const bool stack_vertically = (viewport_width < metrics::kSidebarAutoCollapseWidth);
    const float wordmark_size = std::clamp(viewport_width * 0.05f, 48.0f, 88.0f);
    const float quill_size =
        std::clamp(std::min(viewport_width * 0.0062f, viewport_height * 0.011f), 7.0f, 10.0f);
    const float list_max_height = std::min(viewport_height * 0.55f, 440.0f);

    const bool has_error = server_unreachable || (last_error.has_value() && !last_error->empty());
    const bool first_run = !loading_projects && !has_error && all_projects.empty();

    std::string& filter_query = filter_query_state();
    const std::string trimmed_filter = TextUtils::trim(filter_query);

    std::vector<const LandingProjectItem*> visible_projects;
    visible_projects.reserve(all_projects.size());
    for (const auto& project : all_projects) {
        if (trimmed_filter.empty() ||
            TextUtils::contains_ignore_case_ascii(project.title, trimmed_filter) ||
            (project.path.has_value() &&
             TextUtils::contains_ignore_case_ascii(*project.path, trimmed_filter))) {
            visible_projects.push_back(&project);
        }
    }

    // Build list content matching desktop/src/views/landing.rs.
    Element list_content = div().flex_col().full_width();
    if (loading_projects && all_projects.empty()) {
        list_content.child(div().m(12.0f).child(
            ui_label("Loading projects…", 13.5f, to_bamboo_color(palette.text_3))));
    } else if (has_error && all_projects.empty()) {
        const std::string error_title = server_unreachable ? "Can't reach Cowriter's local server"
                                                           : "Couldn't load your projects";
        const std::string error_body =
            server_unreachable
                ? "Your projects, chats and AI help all run through a server on this computer. "
                  "Start it, and this page reconnects on its own."
                : last_error.value_or("Unknown error");

        Element warning_box = div()
                                  .flex()
                                  .items_start()
                                  .gap(12.0f)
                                  .mx(6.0f)
                                  .p(14.0f)
                                  .border(1.0f, to_bamboo_color(palette.warning_border()))
                                  .rounded(metrics::kRadiusMd)
                                  .bg(to_bamboo_color(palette.warning_surface()));
        warning_box.style().margin.top = 8.0f;
        warning_box.style().margin.bottom = 10.0f;
        warning_box.child(
            svg_icon(icons::kWarning, 18.0f, to_bamboo_color(palette.status_warning)));
        Element warning_copy = div().flex_col().gap(3.0f).grow(1.0f).basis(px(0.0f));
        warning_copy.child(
            ui_label(error_title, 13.5f, to_bamboo_color(palette.text), FontWeight::SemiBold));
        warning_copy.child(
            ui_label(error_body, 13.5f, to_bamboo_color(palette.text_2)).leading(1.48f));
        warning_box.child(warning_copy);
        list_content.child(warning_box);
    } else if (first_run) {
        Element intro = div().flex_col().gap(6.0f).p(12.0f);
        intro.child(ui_label(
            "Write your thesis from your own sources",
            17.0f,
            to_bamboo_color(palette.text),
            FontWeight::SemiBold));
        intro.child(ui_label(
                        "Cowriter searches and cites the papers you add, and checks your draft "
                        "against them. The writing stays yours. Start with a project for your essay.",
                        14.0f,
                        to_bamboo_color(palette.text_2))
                        .leading(1.55f));
        list_content.child(intro);
    } else if (visible_projects.empty()) {
        list_content.child(div().m(12.0f).child(
            ui_label("No matching projects", 13.5f, to_bamboo_color(palette.text_3))));
    } else {
        Element rows = div().flex_col().gap(2.0f).full_width();
        for (const LandingProjectItem* project : visible_projects) {
            rows.child(build_project_row(ui, state_, *project, palette));
        }
        list_content.child(rows);
    }

    // Elevated menu card.
    Element menu_card = div()
                            .flex_col()
                            .full_width()
                            .border(1.0f, to_bamboo_color(palette.border_soft))
                            .rounded(metrics::kRadiusLg)
                            .bg(to_bamboo_color(palette.elevated))
                            .shadow_lg();

    if (!first_run) {
        Element menu_header = div()
                                  .flex()
                                  .items_center()
                                  .justify_between()
                                  .gap(12.0f)
                                  .min_h(px(52.0f))
                                  .pt(12.0f)
                                  .pr(14.0f)
                                  .pb(6.0f)
                                  .pl(20.0f)
                                  .full_width();
        menu_header.child(
            ui_label("Your projects", 13.5f, to_bamboo_color(palette.text_2), FontWeight::SemiBold));

        if (all_projects.size() > kFilterThreshold) {
            field::InputProps filter_props;
            filter_props.name = "landing_project_filter";
            filter_props.value = filter_query;
            filter_props.placeholder = "Filter projects…";
            filter_props.size = 13.0f;
            filter_props.width = 180.0f;
            filter_props.height = 30.0f;
            filter_props.padding_x = 10.0f;
            filter_props.radius = metrics::kRadiusControl;
            Element filter_input = field::build(filter_props);
            filter_input.on_text_change([&ui](const std::string& next_value) {
                filter_query_state() = next_value;
                ui.request_repaint();
            });
            menu_header.child(filter_input);
        }
        menu_card.child(menu_header);
    }

    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.mode = ScrollbarMode::Auto;
    scroll_options.width = 5.0f;
    scroll_options.reserve_space = false;

    Element list_scroll = div()
                              .flex_col()
                              .full_width()
                              .pt(4.0f)
                              .px(8.0f)
                              .pb(8.0f)
                              .scroll_options(scroll_options)
                              .scroll_key("cowriter_landing_projects");
    list_scroll.max_h(px(list_max_height));
    list_scroll.child(list_content);
    menu_card.child(list_scroll);

    menu_card.child(
        build_menu_footer_button(ui, state_, first_run, has_error && all_projects.empty(), loading_projects, palette));

    // Right column: menu card + model readiness strip.
    Element right_column = div().flex_col().items_center().gap(10.0f).w(px(500.0f)).shrink(1.0f);
    right_column.child(menu_card);
    if (!(has_error && all_projects.empty()) && !loading_projects) {
        right_column.child(build_model_button(ui, state_, model_summary, palette));
    }

    // Left hero: ASCII quill + Miniver wordmark.
    Element hero = div().flex().items_center().gap(28.0f).shrink(0.0f);
    hero.child(build_ascii_quill(quill_size, palette));
    Element wordmark = text("Cowriter")
                           .font_family(std::string(metrics::kWordmarkFont))
                           .text_size(wordmark_size)
                           .leading(1.0f)
                           .text_color(to_bamboo_color(palette.text))
                           .text_selectable(false);
    hero.child(wordmark);

    // Full-screen centered layout.
    Element root = (stack_vertically ? div().flex_col() : div().flex())
                       .size_full()
                       .items_center()
                       .justify_center()
                       .gap(stack_vertically ? 32.0f : 64.0f)
                       .px(stack_vertically ? 24.0f : 64.0f)
                       .pt(40.0f)
                       .pb(72.0f)
                       .bg(to_bamboo_color(palette.bg));
    root.child(hero);
    root.child(right_column);

    // Bottom-right Settings + theme toggle controls.
    Element corner_controls = div()
                                  .absolute()
                                  .right(20.0f)
                                  .bottom(20.0f)
                                  .flex()
                                  .items_center()
                                  .gap(6.0f);

    Element theme_button = div()
                               .flex()
                               .items_center()
                               .justify_center()
                               .size(px(38.0f), px(38.0f))
                               .rounded(metrics::kRadiusPane)
                               .cursor(Cursor::Hand);
    Style theme_hover = theme_button.style();
    theme_hover.bg = to_bamboo_color(palette.hover);
    theme_button.hover_style(theme_hover);
    theme_button.child(svg_icon(icons::kAppearance, 17.0f, to_bamboo_color(palette.text_2)));
    theme_button.on_click([&state, &ui]() { toggle_dark_mode(state, ui); });
    corner_controls.child(theme_button);

    Element settings_button = div()
                                  .flex()
                                  .items_center()
                                  .gap(8.0f)
                                  .h(px(38.0f))
                                  .px(12.0f)
                                  .rounded(metrics::kRadiusPane)
                                  .cursor(Cursor::Hand);
    Style settings_hover = settings_button.style();
    settings_hover.bg = to_bamboo_color(palette.hover);
    settings_button.hover_style(settings_hover);
    settings_button.child(svg_icon(icons::kSettings, 18.0f, to_bamboo_color(palette.text_2)));
    settings_button.child(
        ui_label("Settings", 13.5f, to_bamboo_color(palette.text_2), FontWeight::Medium));
    settings_button.on_click([&state, &ui]() { toggle_settings(state, ui); });
    corner_controls.child(settings_button);

    root.child(corner_controls);
    return root;
}

bamboo::Element build_landing(bamboo::Ui& ui, AppState& state) {
    return LandingView(state).render(ui);
}

}  // namespace cowriter::ui
