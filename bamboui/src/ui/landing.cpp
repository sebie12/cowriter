#include "ui/landing.hpp"

#include <optional>
#include <string>
#include <vector>

#include "core/providers.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct LandingProjectCard {
    std::string id;
    std::string title;
    std::optional<std::string> path;
    bool path_missing = false;
    std::string updated_at;
    std::size_t item_count = 0;
    std::string essay_type;
    std::string writing_style;
};

bamboo::Element build_project_card(
    const LandingProjectCard& card,
    const Palette& pal,
    bool is_selected,
    bamboo::Ui& ui,
    AppState& state) {
    using namespace bamboo;

    Element box = div()
                      .flex_col()
                      .gap(8.0f)
                      .p(16.0f)
                      .full_width()
                      .rounded(metrics::kRadiusLg)
                      .bg(to_bamboo_color(pal.elevated))
                      .border(
                          1.0f,
                          to_bamboo_color(is_selected ? pal.accent : pal.border_soft))
                      .cursor(Cursor::Hand);

    Style hover = box.style();
    hover.bg = to_bamboo_color(pal.hover);
    hover.border_color = to_bamboo_color(is_selected ? pal.accent : pal.border);
    box.hover_style(hover);

    // Top row: title + relative date
    Element top = div().flex().items_center().justify_between().gap(12.0f).full_width();
    top.child(ui_label(card.title, 14.5f, to_bamboo_color(pal.text), FontWeight::SemiBold)
                  .grow(1.0f)
                  .basis(px(0.0f))
                  .ellipsis());
    if (!card.updated_at.empty()) {
        top.child(ui_label(
                      format_relative_time(card.updated_at),
                      11.5f,
                      to_bamboo_color(pal.text_3),
                      FontWeight::Medium)
                      .shrink(0.0f));
    }
    box.child(top);

    // Path row
    Element path_row = div().flex().items_center().gap(6.0f).full_width();
    if (card.path_missing) {
        path_row.child(svg_icon(icons::kWarning, 13.0f, to_bamboo_color(pal.status_warning)));
        const std::string display =
            card.path.has_value() ? format_display_path(*card.path) : std::string("Unknown folder");
        path_row.child(ui_label(
                           "Folder not found: " + display,
                           12.0f,
                           to_bamboo_color(pal.status_warning))
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .ellipsis());
    } else if (card.path.has_value() && !card.path->empty()) {
        path_row.child(svg_icon(icons::kFolder, 13.0f, to_bamboo_color(pal.text_3)));
        path_row.child(ui_label(
                           format_display_path(*card.path),
                           12.0f,
                           to_bamboo_color(pal.text_3))
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .ellipsis());
    } else {
        path_row.child(ui_label("No project folder", 12.0f, to_bamboo_color(pal.text_3)));
    }
    box.child(path_row);

    // Footer tags + Open cue
    Element foot = div().flex().items_center().justify_between().gap(8.0f).pt(4.0f).full_width();
    Element tags = div().flex().items_center().gap(6.0f);

    if (!card.essay_type.empty()) {
        Element tag = div()
                          .px(7.0f)
                          .py(2.0f)
                          .rounded(4.0f)
                          .bg(to_bamboo_color(pal.bg))
                          .border(1.0f, to_bamboo_color(pal.border_soft));
        tag.child(ui_label(card.essay_type, 11.0f, to_bamboo_color(pal.text_2)));
        tags.child(tag);
    }

    if (card.item_count > 0) {
        const std::string count_str = std::to_string(card.item_count) +
                                      (card.item_count == 1 ? " message" : " messages");
        tags.child(ui_label(count_str, 11.5f, to_bamboo_color(pal.text_3)));
    }
    foot.child(tags);

    foot.child(ui_label(
        is_selected ? "Active" : "Open",
        12.0f,
        to_bamboo_color(pal.accent),
        FontWeight::Medium));
    box.child(foot);

    const std::string pid = card.id;
    box.on_click([&state, &ui, pid]() { select_project_and_open(state, ui, pid); });
    return box;
}

}  // namespace

bamboo::Element build_landing(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    Palette pal;
    bool loading_projects = false;
    bool server_unreachable = false;
    std::optional<std::string> last_error;
    std::optional<std::string> selected_project_id;
    std::vector<LandingProjectCard> cards;
    std::string model_summary;
    bool has_model = false;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        pal = state.palette();
        loading_projects = state.loading_projects;
        server_unreachable = state.server_unreachable;
        last_error = state.last_error;
        selected_project_id = state.selected_project_id;

        cards.reserve(state.projects.size());
        for (const auto& p : state.projects) {
            LandingProjectCard c;
            c.id = p.id;
            c.title = p.title;
            c.path = p.path;
            c.path_missing = p.path_missing;
            c.updated_at = p.updated_at;
            c.item_count = p.conversation_items.size();
            if (p.settings.has_value()) {
                c.essay_type = p.settings->essay_type;
                c.writing_style = p.settings->writing_style;
            }
            cards.push_back(std::move(c));
        }

        if (!state.connections.empty()) {
            has_model = true;
            const ProviderConnection* conn = &state.connections.front();
            if (state.selected_connection_id.has_value()) {
                for (const auto& item : state.connections) {
                    if (item.id == *state.selected_connection_id) {
                        conn = &item;
                        break;
                    }
                }
            }
            if (state.selected_model_id.has_value() && !state.selected_model_id->empty()) {
                model_summary = *state.selected_model_id + " · " +
                                providers::provider_display_name(conn->provider_id);
            } else {
                model_summary = providers::provider_display_name(conn->provider_id) + " connected";
            }
        }
    }

    ScrollOptions scroll_opts;
    scroll_opts.enabled = true;
    scroll_opts.mode = ScrollbarMode::Auto;
    scroll_opts.width = 5.0f;
    scroll_opts.hover_width = 8.0f;
    scroll_opts.inset = 2.0f;
    scroll_opts.reserve_space = false;

    Element viewport = div()
                           .flex_col()
                           .items_center()
                           .size_full()
                           .bg(to_bamboo_color(pal.bg))
                           .scroll_options(scroll_opts)
                           .scroll_key("cowriter_landing_scroll");

    Element container = div()
                            .flex_col()
                            .w(pct(100.0f))
                            .max_w(px(780.0f))
                            .px(32.0f)
                            .py(36.0f)
                            .gap(24.0f);

    // Hero section
    Element hero = div().flex_col().gap(14.0f).full_width();

    Element brand_line = div().flex().items_center().justify_between().gap(12.0f).full_width();
    Element title_group = div().flex().items_center().gap(12.0f);

    Element emblem = div()
                         .size(px(42.0f), px(42.0f))
                         .rounded(metrics::kRadiusLg)
                         .bg(to_bamboo_color(pal.accent_surface()))
                         .border(1.0f, to_bamboo_color(pal.border_soft))
                         .flex()
                         .items_center()
                         .justify_center()
                         .shrink(0.0f);
    emblem.child(svg_icon(icons::kQuill, 22.0f, to_bamboo_color(pal.accent)));
    title_group.child(emblem);

    Element hero_copy = div().flex_col().gap(2.0f);
    hero_copy.child(
        ui_label("Cowriter", 26.0f, to_bamboo_color(pal.wordmark), FontWeight::SemiBold));
    hero_copy.child(ui_label(
        "Write from your own sources — search, cite, and refine with full control.",
        13.5f,
        to_bamboo_color(pal.text_2)));
    title_group.child(hero_copy);
    brand_line.child(title_group);

    Element refresh_pill = div()
                               .flex()
                               .items_center()
                               .gap(6.0f)
                               .h(px(30.0f))
                               .px(11.0f)
                               .rounded(metrics::kRadiusControl)
                               .bg(to_bamboo_color(pal.elevated))
                               .border(1.0f, to_bamboo_color(pal.border_soft))
                               .cursor(Cursor::Hand)
                               .shrink(0.0f);
    Style refresh_hover = refresh_pill.style();
    refresh_hover.bg = to_bamboo_color(pal.hover);
    refresh_pill.hover_style(refresh_hover);
    refresh_pill.child(svg_icon(icons::kRefresh, 13.0f, to_bamboo_color(pal.text_2)));
    refresh_pill.child(ui_label(
        loading_projects ? "Refreshing..." : "Refresh",
        12.5f,
        to_bamboo_color(pal.text_2),
        FontWeight::Medium));
    refresh_pill.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });
    brand_line.child(refresh_pill);

    hero.child(brand_line);

    // Model readiness strip
    Element model_strip = div()
                              .flex()
                              .items_center()
                              .justify_between()
                              .gap(12.0f)
                              .px(14.0f)
                              .py(10.0f)
                              .full_width()
                              .rounded(metrics::kRadiusMd)
                              .bg(to_bamboo_color(pal.elevated))
                              .border(1.0f, to_bamboo_color(pal.border_soft))
                              .cursor(Cursor::Hand);
    Style strip_hover = model_strip.style();
    strip_hover.bg = to_bamboo_color(pal.hover);
    model_strip.hover_style(strip_hover);

    Element strip_left = div().flex().items_center().gap(8.0f);
    strip_left.child(div()
                         .size(px(8.0f), px(8.0f))
                         .shrink(0.0f)
                         .rounded_full()
                         .bg(to_bamboo_color(has_model ? pal.status_completed
                                                       : pal.status_warning)));
    if (has_model) {
        strip_left.child(ui_label(
            "Chat model: " + model_summary,
            13.0f,
            to_bamboo_color(pal.text),
            FontWeight::Medium));
    } else {
        strip_left.child(ui_label(
            "Connect an AI provider in Settings to enable writing assistance",
            13.0f,
            to_bamboo_color(pal.text_2),
            FontWeight::Medium));
    }
    model_strip.child(strip_left);
    model_strip.child(
        ui_label("Settings", 12.5f, to_bamboo_color(pal.accent), FontWeight::Medium));
    model_strip.on_click([&state, &ui]() { toggle_settings(state, ui); });
    hero.child(model_strip);

    container.child(hero);

    // Projects section header
    Element sec_header = div().flex().items_center().justify_between().full_width();
    sec_header.child(
        ui_label("Recent projects", 14.0f, to_bamboo_color(pal.text_2), FontWeight::SemiBold));
    if (!cards.empty()) {
        sec_header.child(ui_label(
            std::to_string(cards.size()) + (cards.size() == 1 ? " project" : " projects"),
            12.0f,
            to_bamboo_color(pal.text_3)));
    }
    container.child(sec_header);

    // Projects body: loading / server-unreachable / error / empty / project cards
    if (loading_projects && cards.empty()) {
        Element card = div()
                           .flex_col()
                           .gap(6.0f)
                           .p(24.0f)
                           .full_width()
                           .rounded(metrics::kRadiusCard)
                           .bg(to_bamboo_color(pal.elevated))
                           .border(1.0f, to_bamboo_color(pal.border_soft));
        card.child(ui_label(
            "Loading your projects...", 14.5f, to_bamboo_color(pal.text), FontWeight::Medium));
        card.child(ui_label(
            "Fetching projects and provider connections from the local Cowriter server.",
            13.0f,
            to_bamboo_color(pal.text_3)));
        container.child(card);
    } else if (server_unreachable && cards.empty()) {
        Element card = div()
                           .flex_col()
                           .gap(12.0f)
                           .p(22.0f)
                           .full_width()
                           .rounded(metrics::kRadiusCard)
                           .bg(to_bamboo_color(pal.warning_surface()))
                           .border(1.0f, to_bamboo_color(pal.warning_border()));

        Element title_row = div().flex().items_center().gap(8.0f);
        title_row.child(svg_icon(icons::kWarning, 17.0f, to_bamboo_color(pal.status_warning)));
        title_row.child(ui_label(
            "Can't reach Cowriter's local server",
            15.0f,
            to_bamboo_color(pal.text),
            FontWeight::SemiBold));
        card.child(title_row);

        card.child(ui_label(
                       "Your projects, chats, and AI tools run through the local Flask server on "
                       "this computer. Start it, then retry to load your projects.",
                       13.5f,
                       to_bamboo_color(pal.text_2))
                       .leading(1.45f));

        Element retry_btn = div()
                                .flex()
                                .items_center()
                                .justify_center()
                                .gap(7.0f)
                                .h(px(34.0f))
                                .px(14.0f)
                                .fit_width()
                                .rounded(metrics::kRadiusControl)
                                .bg(to_bamboo_color(pal.accent))
                                .cursor(Cursor::Hand);
        Style r_hover = retry_btn.style();
        r_hover.bg = to_bamboo_color(pal.focus);
        retry_btn.hover_style(r_hover);
        retry_btn.child(svg_icon(icons::kRefresh, 14.0f, to_bamboo_color(pal.accent_ink)));
        retry_btn.child(ui_label(
            loading_projects ? "Checking..." : "Retry connection",
            13.0f,
            to_bamboo_color(pal.accent_ink),
            FontWeight::SemiBold));
        retry_btn.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });
        card.child(retry_btn);

        container.child(card);
    } else if (last_error.has_value() && !last_error->empty() && cards.empty()) {
        Element card = div()
                           .flex_col()
                           .gap(10.0f)
                           .p(20.0f)
                           .full_width()
                           .rounded(metrics::kRadiusCard)
                           .bg(to_bamboo_color(pal.danger_surface))
                           .border(1.0f, to_bamboo_color(pal.danger_border));
        card.child(ui_label(
            "Couldn't load your projects", 14.5f, to_bamboo_color(pal.danger), FontWeight::SemiBold));
        card.child(ui_label(*last_error, 13.0f, to_bamboo_color(pal.text_2)));
        Element try_btn = div()
                              .flex()
                              .items_center()
                              .justify_center()
                              .gap(6.0f)
                              .h(px(32.0f))
                              .px(12.0f)
                              .fit_width()
                              .rounded(metrics::kRadiusControl)
                              .bg(to_bamboo_color(pal.elevated))
                              .border(1.0f, to_bamboo_color(pal.border))
                              .cursor(Cursor::Hand);
        Style try_hover = try_btn.style();
        try_hover.bg = to_bamboo_color(pal.hover);
        try_btn.hover_style(try_hover);
        try_btn.child(ui_label("Try again", 12.5f, to_bamboo_color(pal.text), FontWeight::Medium));
        try_btn.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });
        card.child(try_btn);
        container.child(card);
    } else if (cards.empty()) {
        Element empty = div()
                            .flex_col()
                            .gap(12.0f)
                            .p(28.0f)
                            .full_width()
                            .rounded(metrics::kRadiusCard)
                            .bg(to_bamboo_color(pal.elevated))
                            .border(1.0f, to_bamboo_color(pal.border_soft));
        empty.child(ui_label(
            "Write your thesis from your own sources",
            17.0f,
            to_bamboo_color(pal.text),
            FontWeight::SemiBold));
        empty.child(ui_label(
                        "No projects yet. Cowriter searches and cites the papers you add, and "
                        "checks your draft against them. The writing stays yours.",
                        13.5f,
                        to_bamboo_color(pal.text_2))
                        .leading(1.5f));

        Element actions = div().flex().items_center().gap(8.0f).pt(4.0f);
        Element setup_btn = div()
                                .flex()
                                .items_center()
                                .justify_center()
                                .gap(7.0f)
                                .h(px(34.0f))
                                .px(14.0f)
                                .rounded(metrics::kRadiusControl)
                                .bg(to_bamboo_color(pal.accent))
                                .cursor(Cursor::Hand);
        Style setup_hover = setup_btn.style();
        setup_hover.bg = to_bamboo_color(pal.focus);
        setup_btn.hover_style(setup_hover);
        setup_btn.child(svg_icon(icons::kSettings, 14.0f, to_bamboo_color(pal.accent_ink)));
        setup_btn.child(ui_label(
            "Configure AI Providers", 13.0f, to_bamboo_color(pal.accent_ink), FontWeight::SemiBold));
        setup_btn.on_click([&state, &ui]() { toggle_settings(state, ui); });
        actions.child(setup_btn);

        empty.child(actions);
        container.child(empty);
    } else {
        const int cols = (ui.width() >= 960.0f) ? 2 : 1;
        Element grid = div().grid().grid_cols(cols).gap(12.0f).full_width();
        for (const auto& card : cards) {
            const bool selected =
                selected_project_id.has_value() && *selected_project_id == card.id;
            grid.child(build_project_card(card, pal, selected, ui, state));
        }
        container.child(grid);
    }

    viewport.child(container);
    return viewport;
}

}  // namespace cowriter::ui
