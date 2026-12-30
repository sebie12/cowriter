#include "ui/landing.hpp"

#include <algorithm>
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
    std::size_t conversation_item_count = 0;
    std::string essay_type;
    std::string writing_style;
};

struct LandingLayoutMetrics {
    bool is_horizontal = true;
    bool is_compact = false;
    bool use_two_project_columns = false;
    float container_max_width = 1040.0f;
    float container_padding_x = 36.0f;
    float container_padding_y = 40.0f;
    float section_gap = 36.0f;
    float hero_column_width = 270.0f;
    float projects_column_gap = 18.0f;
    float project_list_gap = 10.0f;
    float quill_box_size = 64.0f;
    float quill_icon_size = 36.0f;
    float wordmark_font_size = 30.0f;
    float subtitle_font_size = 14.0f;
    float card_padding = 16.0f;
    float state_card_padding = 24.0f;
    float empty_card_padding = 26.0f;
};

struct LandingLayoutConfig {
    float horizontal_min_width = 820.0f;
    float two_column_projects_min_width = 1080.0f;
    float compact_max_width = 520.0f;
    float default_window_width = 1280.0f;

    LandingLayoutMetrics wide{
        .is_horizontal = true,
        .is_compact = false,
        .use_two_project_columns = false,
        .container_max_width = 1040.0f,
        .container_padding_x = 36.0f,
        .container_padding_y = 40.0f,
        .section_gap = 36.0f,
        .hero_column_width = 270.0f,
        .projects_column_gap = 18.0f,
        .project_list_gap = 10.0f,
        .quill_box_size = 64.0f,
        .quill_icon_size = 36.0f,
        .wordmark_font_size = 30.0f,
        .subtitle_font_size = 14.0f,
        .card_padding = 16.0f,
        .state_card_padding = 22.0f,
        .empty_card_padding = 26.0f,
    };

    LandingLayoutMetrics medium{
        .is_horizontal = false,
        .is_compact = false,
        .use_two_project_columns = false,
        .container_max_width = 720.0f,
        .container_padding_x = 24.0f,
        .container_padding_y = 24.0f,
        .section_gap = 20.0f,
        .hero_column_width = 0.0f,
        .projects_column_gap = 18.0f,
        .project_list_gap = 10.0f,
        .quill_box_size = 38.0f,
        .quill_icon_size = 20.0f,
        .wordmark_font_size = 22.0f,
        .subtitle_font_size = 13.0f,
        .card_padding = 14.0f,
        .state_card_padding = 20.0f,
        .empty_card_padding = 24.0f,
    };

    LandingLayoutMetrics compact{
        .is_horizontal = false,
        .is_compact = true,
        .use_two_project_columns = false,
        .container_max_width = 720.0f,
        .container_padding_x = 14.0f,
        .container_padding_y = 16.0f,
        .section_gap = 14.0f,
        .hero_column_width = 0.0f,
        .projects_column_gap = 14.0f,
        .project_list_gap = 8.0f,
        .quill_box_size = 28.0f,
        .quill_icon_size = 15.0f,
        .wordmark_font_size = 19.0f,
        .subtitle_font_size = 12.5f,
        .card_padding = 12.0f,
        .state_card_padding = 16.0f,
        .empty_card_padding = 18.0f,
    };
};

constexpr LandingLayoutConfig kLandingLayoutConfig{};

float compute_available_content_width(bamboo::Ui& ui, bool sidebar_collapsed) {
    const float window_width =
        ui.width() > 0.0f ? ui.width() : kLandingLayoutConfig.default_window_width;
    const float frame_chrome_width = kSidebarSplitConfig.content_frame_inset * 2.0f;
    if (sidebar_collapsed) {
        return std::max(0.0f, window_width - frame_chrome_width);
    }

    const auto split_ratios = ui.get_splits();
    const auto split_entry = split_ratios.find(kSidebarSplitConfig.split_key);
    const float sidebar_ratio = (split_entry != split_ratios.end())
                                    ? split_entry->second
                                    : kSidebarSplitConfig.default_ratio;
    const float sidebar_width =
        std::max(kSidebarSplitConfig.min_sidebar_width, window_width * sidebar_ratio);
    return std::max(0.0f, window_width - sidebar_width - frame_chrome_width);
}

LandingLayoutMetrics compute_landing_layout_metrics(float available_width) {
    if (available_width >= kLandingLayoutConfig.horizontal_min_width) {
        LandingLayoutMetrics layout = kLandingLayoutConfig.wide;
        layout.use_two_project_columns =
            (available_width >= kLandingLayoutConfig.two_column_projects_min_width);
        return layout;
    }
    if (available_width < kLandingLayoutConfig.compact_max_width) {
        return kLandingLayoutConfig.compact;
    }
    return kLandingLayoutConfig.medium;
}

bamboo::Element build_refresh_button(
    bool loading_projects,
    const Palette& palette,
    bamboo::Ui& ui,
    AppState& state) {
    using namespace bamboo;

    Element refresh_button = div()
                                 .flex()
                                 .items_center()
                                 .gap(6.0f)
                                 .h(px(30.0f))
                                 .px(11.0f)
                                 .fit_width()
                                 .rounded(metrics::kRadiusControl)
                                 .bg(to_bamboo_color(palette.elevated))
                                 .border(1.0f, to_bamboo_color(palette.border_soft))
                                 .cursor(Cursor::Hand)
                                 .shrink(0.0f);
    Style refresh_hover_style = refresh_button.style();
    refresh_hover_style.bg = to_bamboo_color(palette.hover);
    refresh_button.hover_style(refresh_hover_style);
    refresh_button.child(svg_icon(icons::kRefresh, 13.0f, to_bamboo_color(palette.text_2)));
    refresh_button.child(ui_label(
        loading_projects ? "Refreshing..." : "Refresh",
        12.5f,
        to_bamboo_color(palette.text_2),
        FontWeight::Medium));
    refresh_button.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });
    return refresh_button;
}

bamboo::Element build_quill_emblem(const LandingLayoutMetrics& layout, const Palette& palette) {
    using namespace bamboo;

    const float radius = layout.is_horizontal ? metrics::kRadiusCard : metrics::kRadiusMd;
    Element emblem = div()
                         .size(px(layout.quill_box_size), px(layout.quill_box_size))
                         .rounded(radius)
                         .bg(to_bamboo_color(palette.accent_surface()))
                         .border(1.0f, to_bamboo_color(palette.border_soft))
                         .flex()
                         .items_center()
                         .justify_center()
                         .shrink(0.0f);
    emblem.child(svg_icon(icons::kQuill, layout.quill_icon_size, to_bamboo_color(palette.accent)));
    return emblem;
}

bamboo::Element build_hero_section(
    const LandingLayoutMetrics& layout,
    bool loading_projects,
    const Palette& palette,
    bamboo::Ui& ui,
    AppState& state) {
    using namespace bamboo;

    if (layout.is_horizontal) {
        Element hero_column = div()
                                  .flex_col()
                                  .items_start()
                                  .w(px(layout.hero_column_width))
                                  .shrink(0.0f)
                                  .gap(16.0f);
        hero_column.child(build_quill_emblem(layout, palette));

        Element title_block = div().flex_col().gap(8.0f).full_width();
        title_block.child(ui_label(
            "Cowriter",
            layout.wordmark_font_size,
            to_bamboo_color(palette.wordmark),
            FontWeight::SemiBold));
        title_block.child(
            ui_label(
                "Write from your own sources — search, cite, and refine with full control.",
                layout.subtitle_font_size,
                to_bamboo_color(palette.text_2))
                .leading(1.45f));
        hero_column.child(title_block);
        hero_column.child(build_refresh_button(loading_projects, palette, ui, state));
        return hero_column;
    }

    Element hero_header = div().flex_col().gap(10.0f).full_width();
    Element brand_row = layout.is_compact
                            ? div().flex_col().items_start().gap(10.0f).full_width()
                            : div()
                                  .flex()
                                  .items_center()
                                  .justify_between()
                                  .gap(12.0f)
                                  .full_width();

    Element title_group = div().flex().items_center().gap(layout.is_compact ? 10.0f : 12.0f);
    if (!layout.is_compact) {
        title_group.grow(1.0f).basis(px(0.0f));
    } else {
        title_group.full_width();
    }
    title_group.child(build_quill_emblem(layout, palette));

    Element hero_copy = div().flex_col().gap(2.0f).grow(1.0f).basis(px(0.0f));
    hero_copy.child(ui_label(
        "Cowriter",
        layout.wordmark_font_size,
        to_bamboo_color(palette.wordmark),
        FontWeight::SemiBold));
    hero_copy.child(
        ui_label(
            "Write from your own sources — search, cite, and refine with full control.",
            layout.subtitle_font_size,
            to_bamboo_color(palette.text_2))
            .leading(1.4f));
    title_group.child(hero_copy);
    brand_row.child(title_group);
    brand_row.child(build_refresh_button(loading_projects, palette, ui, state));
    hero_header.child(brand_row);
    return hero_header;
}

bamboo::Element build_model_strip(
    const LandingLayoutMetrics& layout,
    bool has_model,
    const std::string& model_summary,
    const Palette& palette,
    bamboo::Ui& ui,
    AppState& state) {
    using namespace bamboo;

    Element model_strip =
        (layout.is_compact ? div().flex_col().items_start().gap(6.0f)
                           : div().flex().items_center().justify_between().gap(12.0f))
            .px(14.0f)
            .py(10.0f)
            .full_width()
            .rounded(metrics::kRadiusMd)
            .bg(to_bamboo_color(palette.elevated))
            .border(1.0f, to_bamboo_color(palette.border_soft))
            .cursor(Cursor::Hand);
    Style strip_hover_style = model_strip.style();
    strip_hover_style.bg = to_bamboo_color(palette.hover);
    model_strip.hover_style(strip_hover_style);

    Element strip_left = div().flex().items_center().gap(8.0f);
    if (!layout.is_compact) {
        strip_left.grow(1.0f).basis(px(0.0f));
    } else {
        strip_left.full_width();
    }
    strip_left.child(div()
                         .size(px(8.0f), px(8.0f))
                         .shrink(0.0f)
                         .rounded_full()
                         .bg(to_bamboo_color(has_model ? palette.status_completed
                                                       : palette.status_warning)));
    if (has_model) {
        strip_left.child(
            ui_label(
                "Chat model: " + model_summary,
                13.0f,
                to_bamboo_color(palette.text),
                FontWeight::Medium)
                .grow(1.0f)
                .basis(px(0.0f)));
    } else {
        strip_left.child(
            ui_label(
                "Connect an AI provider in Settings to enable writing assistance",
                13.0f,
                to_bamboo_color(palette.text_2),
                FontWeight::Medium)
                .grow(1.0f)
                .basis(px(0.0f)));
    }
    model_strip.child(strip_left);
    model_strip.child(ui_label(
                          "Settings",
                          12.5f,
                          to_bamboo_color(palette.accent),
                          FontWeight::Medium)
                          .shrink(0.0f));
    model_strip.on_click([&state, &ui]() { toggle_settings(state, ui); });
    return model_strip;
}

bamboo::Element build_project_card(
    const LandingProjectCard& project_card,
    const LandingLayoutMetrics& layout,
    const Palette& palette,
    bool is_selected,
    bamboo::Ui& ui,
    AppState& state) {
    using namespace bamboo;

    Element card_element = div()
                               .flex_col()
                               .gap(8.0f)
                               .p(layout.card_padding)
                               .full_width()
                               .rounded(metrics::kRadiusLg)
                               .bg(to_bamboo_color(palette.elevated))
                               .border(
                                   1.0f,
                                   to_bamboo_color(
                                       is_selected ? palette.accent : palette.border_soft))
                               .cursor(Cursor::Hand);

    Style hover_style = card_element.style();
    hover_style.bg = to_bamboo_color(palette.hover);
    hover_style.border_color =
        to_bamboo_color(is_selected ? palette.accent : palette.border);
    card_element.hover_style(hover_style);

    // Top row: title + relative date
    Element top_row = div().flex().items_center().justify_between().gap(12.0f).full_width();
    top_row.child(
        ui_label(project_card.title, 14.5f, to_bamboo_color(palette.text), FontWeight::SemiBold)
            .grow(1.0f)
            .basis(px(0.0f))
            .ellipsis());
    if (!project_card.updated_at.empty()) {
        top_row.child(ui_label(
                          format_relative_time(project_card.updated_at),
                          11.5f,
                          to_bamboo_color(palette.text_3),
                          FontWeight::Medium)
                          .shrink(0.0f));
    }
    card_element.child(top_row);

    // Path row
    Element path_row = div().flex().items_center().gap(6.0f).full_width();
    if (project_card.path_missing) {
        path_row.child(
            svg_icon(icons::kWarning, 13.0f, to_bamboo_color(palette.status_warning)));
        const std::string display_path = project_card.path.has_value()
                                             ? format_display_path(*project_card.path)
                                             : std::string("Unknown folder");
        path_row.child(ui_label(
                           "Folder not found: " + display_path,
                           12.0f,
                           to_bamboo_color(palette.status_warning))
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .ellipsis());
    } else if (project_card.path.has_value() && !project_card.path->empty()) {
        path_row.child(svg_icon(icons::kFolder, 13.0f, to_bamboo_color(palette.text_3)));
        path_row.child(ui_label(
                           format_display_path(*project_card.path),
                           12.0f,
                           to_bamboo_color(palette.text_3))
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .ellipsis());
    } else {
        path_row.child(ui_label("No project folder", 12.0f, to_bamboo_color(palette.text_3)));
    }
    card_element.child(path_row);

    // Footer tags + Open cue
    Element footer_row =
        div().flex().items_center().justify_between().gap(8.0f).pt(4.0f).full_width();
    Element tags_row = div().flex().items_center().gap(6.0f);

    if (!project_card.essay_type.empty()) {
        Element essay_tag = div()
                                .px(7.0f)
                                .py(2.0f)
                                .rounded(4.0f)
                                .bg(to_bamboo_color(palette.bg))
                                .border(1.0f, to_bamboo_color(palette.border_soft));
        essay_tag.child(
            ui_label(project_card.essay_type, 11.0f, to_bamboo_color(palette.text_2)));
        tags_row.child(essay_tag);
    }

    if (project_card.conversation_item_count > 0) {
        const std::string message_count_label =
            std::to_string(project_card.conversation_item_count) +
            (project_card.conversation_item_count == 1 ? " message" : " messages");
        tags_row.child(ui_label(message_count_label, 11.5f, to_bamboo_color(palette.text_3)));
    }
    footer_row.child(tags_row);

    footer_row.child(ui_label(
        is_selected ? "Active" : "Open",
        12.0f,
        to_bamboo_color(palette.accent),
        FontWeight::Medium));
    card_element.child(footer_row);

    const std::string project_id = project_card.id;
    card_element.on_click(
        [&state, &ui, project_id]() { select_project_and_open(state, ui, project_id); });
    return card_element;
}

}  // namespace

bamboo::Element build_landing(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    Palette palette;
    bool sidebar_collapsed = false;
    bool loading_projects = false;
    bool server_unreachable = false;
    std::optional<std::string> last_error;
    std::optional<std::string> selected_project_id;
    std::vector<LandingProjectCard> project_cards;
    std::string model_summary;
    bool has_model = false;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        palette = state.palette();
        sidebar_collapsed = state.sidebar_collapsed;
        loading_projects = state.loading_projects;
        server_unreachable = state.server_unreachable;
        last_error = state.last_error;
        selected_project_id = state.selected_project_id;

        project_cards.reserve(state.projects.size());
        for (const auto& project : state.projects) {
            LandingProjectCard project_card;
            project_card.id = project.id;
            project_card.title = project.title;
            project_card.path = project.path;
            project_card.path_missing = project.path_missing;
            project_card.updated_at = project.updated_at;
            project_card.conversation_item_count = project.conversation_items.size();
            if (project.settings.has_value()) {
                project_card.essay_type = project.settings->essay_type;
                project_card.writing_style = project.settings->writing_style;
            }
            project_cards.push_back(std::move(project_card));
        }

        if (!state.connections.empty()) {
            has_model = true;
            const ProviderConnection* active_connection = &state.connections.front();
            if (state.selected_connection_id.has_value()) {
                for (const auto& connection : state.connections) {
                    if (connection.id == *state.selected_connection_id) {
                        active_connection = &connection;
                        break;
                    }
                }
            }
            if (state.selected_model_id.has_value() && !state.selected_model_id->empty()) {
                model_summary = *state.selected_model_id + " · " +
                                providers::provider_display_name(active_connection->provider_id);
            } else {
                model_summary =
                    providers::provider_display_name(active_connection->provider_id) + " connected";
            }
        }
    }

    const float available_width = compute_available_content_width(ui, sidebar_collapsed);
    const LandingLayoutMetrics layout = compute_landing_layout_metrics(available_width);

    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.mode = ScrollbarMode::Auto;
    scroll_options.width = 5.0f;
    scroll_options.hover_width = 8.0f;
    scroll_options.inset = 2.0f;
    scroll_options.reserve_space = false;

    Element viewport = div()
                           .flex_col()
                           .items_center()
                           .size_full()
                           .bg(to_bamboo_color(palette.bg))
                           .scroll_options(scroll_options)
                           .scroll_key("cowriter_landing_scroll");

    Element container = (layout.is_horizontal ? div().flex().items_start() : div().flex_col())
                            .w(pct(100.0f))
                            .max_w(px(layout.container_max_width))
                            .px(layout.container_padding_x)
                            .py(layout.container_padding_y)
                            .gap(layout.section_gap);

    container.child(build_hero_section(layout, loading_projects, palette, ui, state));

    // Right column (horizontal) or stacked body (vertical): model readiness + projects
    Element projects_column = div().flex_col().gap(layout.projects_column_gap);
    if (layout.is_horizontal) {
        projects_column.grow(1.0f).basis(px(0.0f));
    } else {
        projects_column.full_width();
    }

    projects_column.child(
        build_model_strip(layout, has_model, model_summary, palette, ui, state));

    // Projects section header
    Element section_header = div().flex().items_center().justify_between().full_width();
    section_header.child(
        ui_label("Recent projects", 14.0f, to_bamboo_color(palette.text_2), FontWeight::SemiBold));
    if (!project_cards.empty()) {
        section_header.child(ui_label(
            std::to_string(project_cards.size()) +
                (project_cards.size() == 1 ? " project" : " projects"),
            12.0f,
            to_bamboo_color(palette.text_3)));
    }
    projects_column.child(section_header);

    // Projects body: loading / server-unreachable / error / empty / project cards
    if (loading_projects && project_cards.empty()) {
        Element loading_card = div()
                                   .flex_col()
                                   .gap(6.0f)
                                   .p(layout.state_card_padding)
                                   .full_width()
                                   .rounded(metrics::kRadiusCard)
                                   .bg(to_bamboo_color(palette.elevated))
                                   .border(1.0f, to_bamboo_color(palette.border_soft));
        loading_card.child(ui_label(
            "Loading your projects...",
            14.5f,
            to_bamboo_color(palette.text),
            FontWeight::Medium));
        loading_card.child(ui_label(
            "Fetching projects and provider connections from the local Cowriter server.",
            13.0f,
            to_bamboo_color(palette.text_3)));
        projects_column.child(loading_card);
    } else if (server_unreachable && project_cards.empty()) {
        Element unreachable_card = div()
                                       .flex_col()
                                       .gap(12.0f)
                                       .p(layout.state_card_padding)
                                       .full_width()
                                       .rounded(metrics::kRadiusCard)
                                       .bg(to_bamboo_color(palette.warning_surface()))
                                       .border(1.0f, to_bamboo_color(palette.warning_border()));

        Element title_row = div().flex().items_center().gap(8.0f);
        title_row.child(
            svg_icon(icons::kWarning, 17.0f, to_bamboo_color(palette.status_warning)));
        title_row.child(ui_label(
            "Can't reach Cowriter's local server",
            15.0f,
            to_bamboo_color(palette.text),
            FontWeight::SemiBold));
        unreachable_card.child(title_row);

        unreachable_card.child(
            ui_label(
                "Your projects, chats, and AI tools run through the local Flask server on "
                "this computer. Start it, then retry to load your projects.",
                13.5f,
                to_bamboo_color(palette.text_2))
                .leading(1.45f));

        Element retry_button = div()
                                   .flex()
                                   .items_center()
                                   .justify_center()
                                   .gap(7.0f)
                                   .h(px(34.0f))
                                   .px(14.0f)
                                   .fit_width()
                                   .rounded(metrics::kRadiusControl)
                                   .bg(to_bamboo_color(palette.accent))
                                   .cursor(Cursor::Hand);
        Style retry_hover_style = retry_button.style();
        retry_hover_style.bg = to_bamboo_color(palette.focus);
        retry_button.hover_style(retry_hover_style);
        retry_button.child(svg_icon(icons::kRefresh, 14.0f, to_bamboo_color(palette.accent_ink)));
        retry_button.child(ui_label(
            loading_projects ? "Checking..." : "Retry connection",
            13.0f,
            to_bamboo_color(palette.accent_ink),
            FontWeight::SemiBold));
        retry_button.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });
        unreachable_card.child(retry_button);

        projects_column.child(unreachable_card);
    } else if (last_error.has_value() && !last_error->empty() && project_cards.empty()) {
        Element error_card = div()
                                 .flex_col()
                                 .gap(10.0f)
                                 .p(layout.state_card_padding)
                                 .full_width()
                                 .rounded(metrics::kRadiusCard)
                                 .bg(to_bamboo_color(palette.danger_surface))
                                 .border(1.0f, to_bamboo_color(palette.danger_border));
        error_card.child(ui_label(
            "Couldn't load your projects",
            14.5f,
            to_bamboo_color(palette.danger),
            FontWeight::SemiBold));
        error_card.child(ui_label(*last_error, 13.0f, to_bamboo_color(palette.text_2)));
        Element retry_button = div()
                                   .flex()
                                   .items_center()
                                   .justify_center()
                                   .gap(6.0f)
                                   .h(px(32.0f))
                                   .px(12.0f)
                                   .fit_width()
                                   .rounded(metrics::kRadiusControl)
                                   .bg(to_bamboo_color(palette.elevated))
                                   .border(1.0f, to_bamboo_color(palette.border))
                                   .cursor(Cursor::Hand);
        Style retry_hover_style = retry_button.style();
        retry_hover_style.bg = to_bamboo_color(palette.hover);
        retry_button.hover_style(retry_hover_style);
        retry_button.child(
            ui_label("Try again", 12.5f, to_bamboo_color(palette.text), FontWeight::Medium));
        retry_button.on_click([&state, &ui]() { trigger_refresh(state, ui, true); });
        error_card.child(retry_button);
        projects_column.child(error_card);
    } else if (project_cards.empty()) {
        Element empty_card = div()
                                 .flex_col()
                                 .gap(12.0f)
                                 .p(layout.empty_card_padding)
                                 .full_width()
                                 .rounded(metrics::kRadiusCard)
                                 .bg(to_bamboo_color(palette.elevated))
                                 .border(1.0f, to_bamboo_color(palette.border_soft));
        empty_card.child(ui_label(
            "Write your thesis from your own sources",
            layout.is_compact ? 15.5f : 17.0f,
            to_bamboo_color(palette.text),
            FontWeight::SemiBold));
        empty_card.child(
            ui_label(
                "No projects yet. Cowriter searches and cites the papers you add, and "
                "checks your draft against them. The writing stays yours.",
                13.5f,
                to_bamboo_color(palette.text_2))
                .leading(1.5f));

        Element action_row = div().flex().items_center().gap(8.0f).pt(4.0f);
        Element setup_button = div()
                                   .flex()
                                   .items_center()
                                   .justify_center()
                                   .gap(7.0f)
                                   .h(px(34.0f))
                                   .px(14.0f)
                                   .rounded(metrics::kRadiusControl)
                                   .bg(to_bamboo_color(palette.accent))
                                   .cursor(Cursor::Hand);
        Style setup_hover_style = setup_button.style();
        setup_hover_style.bg = to_bamboo_color(palette.focus);
        setup_button.hover_style(setup_hover_style);
        setup_button.child(svg_icon(icons::kSettings, 14.0f, to_bamboo_color(palette.accent_ink)));
        setup_button.child(ui_label(
            "Configure AI Providers",
            13.0f,
            to_bamboo_color(palette.accent_ink),
            FontWeight::SemiBold));
        setup_button.on_click([&state, &ui]() { toggle_settings(state, ui); });
        action_row.child(setup_button);

        empty_card.child(action_row);
        projects_column.child(empty_card);
    } else if (layout.use_two_project_columns) {
        Element project_grid = div().grid().grid_cols(2).gap(12.0f).full_width();
        for (const auto& project_card : project_cards) {
            const bool is_selected =
                selected_project_id.has_value() && *selected_project_id == project_card.id;
            project_grid.child(
                build_project_card(project_card, layout, palette, is_selected, ui, state));
        }
        projects_column.child(project_grid);
    } else {
        Element project_list =
            div().flex_col().gap(layout.project_list_gap).full_width();
        for (const auto& project_card : project_cards) {
            const bool is_selected =
                selected_project_id.has_value() && *selected_project_id == project_card.id;
            project_list.child(
                build_project_card(project_card, layout, palette, is_selected, ui, state));
        }
        projects_column.child(project_list);
    }

    container.child(projects_column);
    viewport.child(container);
    return viewport;
}

}  // namespace cowriter::ui
