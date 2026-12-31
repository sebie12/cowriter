#include "ui/latex_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>
#include <bamboo/components/resize/ResizeApi.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "core/text_utils.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct LatexLayoutConfig {
    float default_window_height = 800.0f;
    float toolbar_min_height = 44.0f;
    float toolbar_padding_x = 12.0f;
    float toolbar_padding_y = 6.0f;
    float sidebar_padding = 12.0f;
    float editor_padding = 10.0f;
    float editor_font_size = 13.5f;
    float editor_min_width = 240.0f;
    float editor_min_height = 240.0f;
    float chrome_vertical_overhead = 220.0f;
    float status_bar_min_height = 30.0f;
    float button_height = 26.0f;
    float compact_button_height = 24.0f;
    std::size_t max_bib_title_chars = 64;
    const char* sidebar_split_key = "cowriter_latex_sidebar_split";
    const char* sidebar_scroll_key = "cowriter_latex_sidebar_scroll";
    const char* loaded_folder_state_key = "cowriter.latex.loaded_folder";
    const char* editor_reload_epoch_key = "cowriter.latex.editor_reload_epoch";
    const char* diagnostics_notice_key = "cowriter.latex.diagnostics_notice";
    const char* show_bib_state_key = "cowriter.latex.show_bibliography";
    const char* show_outline_state_key = "cowriter.latex.show_outline";
    float default_sidebar_ratio = 0.25f;
    float min_sidebar_width = 210.0f;
    float min_editor_pane_width = 320.0f;
    float split_handle_thickness = 6.0f;
    float split_line_thickness = 1.0f;
};

inline constexpr LatexLayoutConfig kLatexLayoutConfig{};

bamboo::Element build_latex_button(
    const std::string& label,
    const Palette& palette,
    bool primary,
    bool disabled,
    float height = kLatexLayoutConfig.button_height) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = height <= kLatexLayoutConfig.compact_button_height ? 11.5f : 12.0f;
    button_props.weight = primary ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = height;
    button_props.padding_x = 10.0f;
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
        button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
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

bamboo::Element build_count_pill(
    const std::string& label,
    const Palette& palette,
    bool accent_tint = false) {
    using namespace bamboo;
    const RgbHex background_color =
        accent_tint ? palette.accent_surface() : palette.bg;
    const RgbHex border_color =
        accent_tint ? with_alpha(palette.accent, 45) : palette.border_soft;
    const RgbHex text_color = accent_tint ? palette.accent : palette.text_3;

    Element pill = div()
                       .flex()
                       .items_center()
                       .px(7.0f)
                       .py(2.0f)
                       .rounded_full()
                       .bg(to_bamboo_color(background_color))
                       .border(1.0f, to_bamboo_color(border_color))
                       .shrink(0.0f);
    pill.child(ui_label(label, 10.5f, to_bamboo_color(text_color), FontWeight::Medium));
    return pill;
}

bamboo::Element build_section_heading(
    const std::string& title,
    std::size_t item_count,
    const Palette& palette) {
    using namespace bamboo;
    Element heading_row = div()
                              .flex()
                              .items_center()
                              .justify_between()
                              .full_width()
                              .px(6.0f)
                              .py(3.0f)
                              .shrink(0.0f);
    heading_row.child(ui_label(
        title, 10.5f, to_bamboo_color(palette.text_3), FontWeight::SemiBold));
    heading_row.child(build_count_pill(std::to_string(item_count), palette));
    return heading_row;
}

std::string build_section_indent_prefix(int section_level) {
    if (section_level <= kLatexWorkspaceConfig.section_level) {
        return "";
    }
    if (section_level == kLatexWorkspaceConfig.subsection_level) {
        return "  ";
    }
    return "    ";
}

}  // namespace

LatexView::LatexView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element LatexView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    Palette palette;
    std::optional<Project> active_project;
    std::shared_ptr<LatexController> latex_controller;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
        latex_controller = app_state_.latex_controller;
        if (const Project* selected_project = app_state_.selected_project_locked()) {
            active_project = *selected_project;
        }
    }

    Element root = div().flex_col().grow(1.0f).basis(px(0.0f)).full_width().bg(
        to_bamboo_color(palette.bg));

    if (!active_project.has_value() || !latex_controller) {
        root.child(render_empty_state(
            "No project selected",
            "Select a project from the sidebar to inspect and edit its LaTeX workspace.",
            palette));
        return root;
    }

    if (!active_project->path.has_value() || active_project->path->empty()) {
        root.child(render_empty_state(
            "No project folder linked",
            "Link a local folder containing .tex or .bib files to open the LaTeX workspace.",
            palette));
        return root;
    }

    const std::filesystem::path project_folder(*active_project->path);
    const std::string folder_key = project_folder.string();
    const std::string last_loaded_folder =
        ui.state().get_string(kLatexLayoutConfig.loaded_folder_state_key, "");
    if (last_loaded_folder != folder_key) {
        latex_controller->load_project_folder(project_folder);
        ui.state().set_string(kLatexLayoutConfig.loaded_folder_state_key, folder_key);
        const std::string next_epoch =
            std::to_string(latex_controller->source_revision());
        ui.state().set_string(kLatexLayoutConfig.editor_reload_epoch_key, next_epoch);
        ui.state().set_string(kLatexLayoutConfig.diagnostics_notice_key, "");
    }

    const LatexWorkspaceSnapshot workspace_snapshot = latex_controller->snapshot();
    const std::size_t line_count = latex_controller->line_count();
    const std::uint64_t source_revision = latex_controller->source_revision();

    root.child(render_toolbar(
        ui,
        latex_controller,
        workspace_snapshot,
        project_folder,
        line_count,
        source_revision,
        palette));
    root.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // Split workspace: Files / Outline / Bibliography sidebar + Source editor pane.
    Element split_row = div().flex().grow(1.0f).basis(px(0.0f)).full_width().min_h(px(0.0f));
    split_row.child(render_sidebar_pane(ui, latex_controller, workspace_snapshot, palette));

    resize::ResizeProps splitter_props;
    splitter_props.axis = resize::ResizeAxis::Horizontal;
    splitter_props.handle = resize::ResizeHandle::Hairline;
    splitter_props.thickness = kLatexLayoutConfig.split_handle_thickness;
    splitter_props.line_thickness = kLatexLayoutConfig.split_line_thickness;
    splitter_props.line_color = "border";
    splitter_props.ratio = kLatexLayoutConfig.default_sidebar_ratio;
    splitter_props.min_a = kLatexLayoutConfig.min_sidebar_width;
    splitter_props.min_b = kLatexLayoutConfig.min_editor_pane_width;
    splitter_props.radius = 0.0f;
    splitter_props.key = kLatexLayoutConfig.sidebar_split_key;
    split_row.child(resize::build(splitter_props, ui));

    split_row.child(render_editor_pane(
        ui, latex_controller, workspace_snapshot, line_count, source_revision, palette));
    root.child(split_row);

    root.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
    root.child(render_diagnostics_bar(ui, workspace_snapshot, line_count, source_revision, palette));

    return root;
}

bamboo::Element LatexView::render_empty_state(
    const std::string& heading,
    const std::string& description,
    const Palette& palette) const {
    using namespace bamboo;
    return div()
        .flex_col()
        .items_center()
        .justify_center()
        .grow(1.0f)
        .basis(px(0.0f))
        .full_width()
        .p(28.0f)
        .gap(10.0f)
        .bg(to_bamboo_color(palette.bg))
        .child(svg_icon(icons::kFile, 24.0f, to_bamboo_color(palette.text_3)))
        .child(ui_label(heading, 17.0f, to_bamboo_color(palette.text), FontWeight::SemiBold))
        .child(text(description)
                   .text_size(13.0f)
                   .leading(1.5f)
                   .text_color(to_bamboo_color(palette.text_3))
                   .text_align(TextAlign::Center)
                   .text_wrap(TextWrap::Wrap)
                   .max_w(px(440.0f))
                   .text_selectable(false));
}

bamboo::Element LatexView::render_toolbar(
    bamboo::Ui& ui,
    const std::shared_ptr<LatexController>& latex_controller,
    const LatexWorkspaceSnapshot& workspace_snapshot,
    const std::filesystem::path& project_folder,
    std::size_t line_count,
    std::uint64_t source_revision,
    const Palette& palette) const {
    using namespace bamboo;

    Element toolbar = div()
                          .flex()
                          .items_center()
                          .justify_between()
                          .wrap()
                          .gap(10.0f)
                          .full_width()
                          .min_h(px(kLatexLayoutConfig.toolbar_min_height))
                          .px(kLatexLayoutConfig.toolbar_padding_x)
                          .py(kLatexLayoutConfig.toolbar_padding_y)
                          .shrink(0.0f)
                          .bg(to_bamboo_color(palette.sidebar));

    Element left_cluster = div().flex().items_center().wrap().gap(8.0f);

    // Compact Source | Visual pill matching desktop/src/views/work/mod.rs render_latex_toolbar.
    Element mode_pill = div()
                            .flex()
                            .items_center()
                            .gap(2.0f)
                            .p(2.0f)
                            .rounded(metrics::kRadiusMd)
                            .border(1.0f, to_bamboo_color(palette.border_soft))
                            .bg(to_bamboo_color(palette.sidebar))
                            .shrink(0.0f);
    Element source_tab = div()
                             .flex()
                             .items_center()
                             .h(px(22.0f))
                             .px(9.0f)
                             .rounded(metrics::kRadiusSm)
                             .bg(to_bamboo_color(palette.elevated))
                             .border(1.0f, to_bamboo_color(palette.border_soft));
    source_tab.child(
        ui_label("Source", 11.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
    Element visual_tab = div()
                             .flex()
                             .items_center()
                             .h(px(22.0f))
                             .px(9.0f)
                             .rounded(metrics::kRadiusSm);
    visual_tab.child(
        ui_label("Visual", 11.0f, to_bamboo_color(palette.text_3), FontWeight::Medium));
    mode_pill.child(source_tab);
    mode_pill.child(visual_tab);
    left_cluster.child(mode_pill);

    left_cluster.child(svg_icon(icons::kFile, 13.5f, to_bamboo_color(palette.accent)));

    const std::string active_file_label =
        workspace_snapshot.active_tex_file.has_value()
            ? *workspace_snapshot.active_tex_file
            : "No .tex file open";
    Element file_title = ui_label(
        active_file_label, 12.0f, to_bamboo_color(palette.text), FontWeight::SemiBold);
    file_title.font_family("monospace");
    left_cluster.child(file_title);

    left_cluster.child(build_count_pill(
        std::to_string(line_count) + (line_count == 1 ? " line" : " lines"), palette));
    left_cluster.child(build_count_pill(
        std::to_string(workspace_snapshot.sections.size()) +
            (workspace_snapshot.sections.size() == 1 ? " section" : " sections"),
        palette));
    if (!workspace_snapshot.bibliography.empty()) {
        left_cluster.child(build_count_pill(
            std::to_string(workspace_snapshot.bibliography.size()) + " refs",
            palette,
            true));
    }
    toolbar.child(left_cluster);

    Element right_cluster = div().flex().items_center().gap(8.0f).shrink(0.0f);

    Element refresh_button = build_latex_button("Refresh", palette, false, false);
    refresh_button.on_click([&ui, latex_controller, project_folder]() {
        latex_controller->load_project_folder(project_folder);
        ui.state().set_string(
            kLatexLayoutConfig.editor_reload_epoch_key,
            std::to_string(latex_controller->source_revision()));
        ui.state().set_string(
            kLatexLayoutConfig.diagnostics_notice_key,
            "Workspace refreshed from disk.");
        ui.request_repaint();
    });
    right_cluster.child(refresh_button);

    const bool has_active_file = workspace_snapshot.active_tex_file.has_value();
    Element build_button = build_latex_button("Build", palette, true, !has_active_file);
    if (has_active_file) {
        build_button.on_click([&ui,
                               active_file_label,
                               section_count = workspace_snapshot.sections.size(),
                               bib_count = workspace_snapshot.bibliography.size(),
                               line_count,
                               source_revision]() {
            const std::string notice =
                "Compile runner not connected yet — " + active_file_label +
                " ready (" + std::to_string(line_count) + " lines, " +
                std::to_string(section_count) + " sections, " +
                std::to_string(bib_count) + " refs, rev " +
                std::to_string(source_revision) + ").";
            ui.state().set_string(kLatexLayoutConfig.diagnostics_notice_key, notice);
            ui.request_repaint();
        });
    }
    right_cluster.child(build_button);

    toolbar.child(right_cluster);
    return toolbar;
}

bamboo::Element LatexView::render_sidebar_pane(
    bamboo::Ui& ui,
    const std::shared_ptr<LatexController>& latex_controller,
    const LatexWorkspaceSnapshot& workspace_snapshot,
    const Palette& palette) const {
    using namespace bamboo;

    const bool show_outline =
        ui.state().get_bool(kLatexLayoutConfig.show_outline_state_key, true);
    const bool show_bibliography =
        ui.state().get_bool(kLatexLayoutConfig.show_bib_state_key, true);

    ScrollOptions sidebar_scroll;
    sidebar_scroll.enabled = true;
    sidebar_scroll.axis = ScrollAxis::Vertical;
    sidebar_scroll.mode = ScrollbarMode::Auto;

    Element sidebar = div()
                          .flex_col()
                          .w(px(260.0f))
                          .min_w(px(kLatexLayoutConfig.min_sidebar_width))
                          .h(pct(100.0f))
                          .p(kLatexLayoutConfig.sidebar_padding)
                          .gap(12.0f)
                          .bg(to_bamboo_color(palette.sidebar))
                          .scroll_enabled(true)
                          .scroll_options(sidebar_scroll)
                          .scroll_key(kLatexLayoutConfig.sidebar_scroll_key);

    // ── Files section (.tex and .bib) ───────────────────────────────────────
    Element files_group = div().flex_col().gap(4.0f).full_width().shrink(0.0f);
    const std::size_t total_file_count =
        workspace_snapshot.tex_files.size() + workspace_snapshot.bib_files.size();
    files_group.child(build_section_heading("FILES", total_file_count, palette));

    if (total_file_count == 0) {
        files_group.child(
            div()
                .px(8.0f)
                .py(6.0f)
                .child(ui_label(
                    "No .tex or .bib files found.",
                    11.5f,
                    to_bamboo_color(palette.text_3))));
    } else {
        for (const auto& tex_path : workspace_snapshot.tex_files) {
            const bool is_active =
                workspace_snapshot.active_tex_file.has_value() &&
                *workspace_snapshot.active_tex_file == tex_path;
            Element file_row = div()
                                   .flex()
                                   .items_center()
                                   .gap(6.0f)
                                   .full_width()
                                   .px(8.0f)
                                   .py(5.0f)
                                   .rounded(metrics::kRadiusSm)
                                   .bg(to_bamboo_color(
                                       is_active ? palette.active : palette.sidebar))
                                   .border(
                                       1.0f,
                                       to_bamboo_color(
                                           is_active ? palette.accent : palette.sidebar))
                                   .cursor(Cursor::Hand)
                                   .shrink(0.0f);
            Style hover_style = file_row.style();
            hover_style.bg = to_bamboo_color(palette.hover);
            file_row.hover_style(hover_style);

            file_row.child(svg_icon(
                icons::kFile,
                12.5f,
                to_bamboo_color(is_active ? palette.accent : palette.text_3)));
            Element label = ui_label(
                tex_path,
                12.0f,
                to_bamboo_color(is_active ? palette.text : palette.text_2),
                is_active ? FontWeight::SemiBold : FontWeight::Regular);
            label.font_family("monospace");
            file_row.child(label);

            file_row.on_click([&ui, latex_controller, tex_path]() {
                if (latex_controller->open_tex_file(tex_path)) {
                    ui.state().set_string(
                        kLatexLayoutConfig.editor_reload_epoch_key,
                        std::to_string(latex_controller->source_revision()));
                    ui.state().set_string(
                        kLatexLayoutConfig.diagnostics_notice_key,
                        "Opened " + tex_path);
                    ui.request_repaint();
                }
            });
            files_group.child(file_row);
        }

        for (const auto& bib_path : workspace_snapshot.bib_files) {
            Element bib_row = div()
                                  .flex()
                                  .items_center()
                                  .justify_between()
                                  .gap(6.0f)
                                  .full_width()
                                  .px(8.0f)
                                  .py(4.0f)
                                  .rounded(metrics::kRadiusSm)
                                  .shrink(0.0f);
            Element bib_left = div().flex().items_center().gap(6.0f).grow(1.0f).basis(px(0.0f));
            bib_left.child(svg_icon(icons::kCite, 12.0f, to_bamboo_color(palette.source.ink)));
            Element bib_label = ui_label(bib_path, 11.5f, to_bamboo_color(palette.text_2));
            bib_label.font_family("monospace");
            bib_left.child(bib_label);
            bib_row.child(bib_left);
            bib_row.child(build_count_pill("bib", palette));
            files_group.child(bib_row);
        }
    }
    sidebar.child(files_group);
    sidebar.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    // ── Section Outline ─────────────────────────────────────────────────────
    Element outline_group = div().flex_col().gap(4.0f).full_width().shrink(0.0f);
    Element outline_toggle_row = div()
                                     .flex()
                                     .items_center()
                                     .justify_between()
                                     .full_width()
                                     .px(6.0f)
                                     .py(3.0f)
                                     .cursor(Cursor::Hand)
                                     .shrink(0.0f);
    outline_toggle_row.child(ui_label(
        show_outline ? "OUTLINE  v" : "OUTLINE  >",
        10.5f,
        to_bamboo_color(palette.text_3),
        FontWeight::SemiBold));
    outline_toggle_row.child(
        build_count_pill(std::to_string(workspace_snapshot.sections.size()), palette));
    outline_toggle_row.on_click([&ui, show_outline]() {
        ui.state().set_bool(kLatexLayoutConfig.show_outline_state_key, !show_outline);
        ui.request_repaint();
    });
    outline_group.child(outline_toggle_row);

    if (show_outline) {
        if (workspace_snapshot.sections.empty()) {
            outline_group.child(
                div()
                    .px(8.0f)
                    .py(6.0f)
                    .child(ui_label(
                        "No \\section headings found.",
                        11.5f,
                        to_bamboo_color(palette.text_3))));
        } else {
            for (const auto& section_entry : workspace_snapshot.sections) {
                Element section_row = div()
                                          .flex()
                                          .items_start()
                                          .justify_between()
                                          .gap(6.0f)
                                          .full_width()
                                          .px(8.0f)
                                          .py(4.0f)
                                          .rounded(metrics::kRadiusSm)
                                          .shrink(0.0f);

                const std::string display_title =
                    build_section_indent_prefix(section_entry.level) + section_entry.title;
                Element title_column =
                    div().flex_col().gap(1.0f).grow(1.0f).basis(px(0.0f));
                title_column.child(text(display_title)
                                       .text_size(section_entry.level <= 1 ? 12.0f : 11.5f)
                                       .leading(1.35f)
                                       .font_weight(
                                           section_entry.level <= 1
                                               ? FontWeight::Medium
                                               : FontWeight::Regular)
                                       .text_color(to_bamboo_color(
                                           section_entry.level <= 1
                                               ? palette.text
                                               : palette.text_2))
                                       .text_wrap(TextWrap::Wrap));
                if (section_entry.label.has_value() && !section_entry.label->empty()) {
                    Element label_hint = ui_label(
                        "#" + *section_entry.label,
                        10.0f,
                        to_bamboo_color(palette.text_3));
                    label_hint.font_family("monospace");
                    title_column.child(label_hint);
                }
                section_row.child(title_column);

                Element line_badge = ui_label(
                    "L" + std::to_string(section_entry.line_number),
                    10.0f,
                    to_bamboo_color(palette.text_3));
                line_badge.font_family("monospace");
                line_badge.shrink(0.0f);
                section_row.child(line_badge);

                outline_group.child(section_row);
            }
        }
    }
    sidebar.child(outline_group);

    // ── Bibliography entries (when present) ─────────────────────────────────
    if (!workspace_snapshot.bibliography.empty()) {
        sidebar.child(
            div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
        Element bib_group = div().flex_col().gap(4.0f).full_width().shrink(0.0f);
        Element bib_toggle_row = div()
                                     .flex()
                                     .items_center()
                                     .justify_between()
                                     .full_width()
                                     .px(6.0f)
                                     .py(3.0f)
                                     .cursor(Cursor::Hand)
                                     .shrink(0.0f);
        bib_toggle_row.child(ui_label(
            show_bibliography ? "BIBLIOGRAPHY  v" : "BIBLIOGRAPHY  >",
            10.5f,
            to_bamboo_color(palette.text_3),
            FontWeight::SemiBold));
        bib_toggle_row.child(
            build_count_pill(std::to_string(workspace_snapshot.bibliography.size()), palette));
        bib_toggle_row.on_click([&ui, show_bibliography]() {
            ui.state().set_bool(kLatexLayoutConfig.show_bib_state_key, !show_bibliography);
            ui.request_repaint();
        });
        bib_group.child(bib_toggle_row);

        if (show_bibliography) {
            for (const auto& bib_entry : workspace_snapshot.bibliography) {
                Element entry_card = div()
                                         .flex_col()
                                         .gap(2.0f)
                                         .full_width()
                                         .px(8.0f)
                                         .py(5.0f)
                                         .rounded(metrics::kRadiusSm)
                                         .bg(to_bamboo_color(palette.elevated))
                                         .border(1.0f, to_bamboo_color(palette.border_soft))
                                         .shrink(0.0f);
                Element key_row = div().flex().items_center().justify_between().gap(6.0f);
                Element key_label = ui_label(
                    bib_entry.cite_key,
                    11.0f,
                    to_bamboo_color(palette.source.ink),
                    FontWeight::SemiBold);
                key_label.font_family("monospace");
                key_row.child(key_label);
                if (bib_entry.year.has_value() && !bib_entry.year->empty()) {
                    key_row.child(ui_label(
                        *bib_entry.year, 10.0f, to_bamboo_color(palette.text_3)));
                }
                entry_card.child(key_row);
                if (bib_entry.title.has_value() && !bib_entry.title->empty()) {
                    const std::string truncated_title = TextUtils::collapse_and_truncate_utf8(
                        *bib_entry.title, kLatexLayoutConfig.max_bib_title_chars);
                    entry_card.child(text(truncated_title)
                                         .text_size(11.0f)
                                         .leading(1.35f)
                                         .text_color(to_bamboo_color(palette.text_2))
                                         .text_wrap(TextWrap::Wrap));
                }
                bib_group.child(entry_card);
            }
        }
        sidebar.child(bib_group);
    }

    return sidebar;
}

bamboo::Element LatexView::render_editor_pane(
    bamboo::Ui& ui,
    const std::shared_ptr<LatexController>& latex_controller,
    const LatexWorkspaceSnapshot& workspace_snapshot,
    std::size_t line_count,
    std::uint64_t source_revision,
    const Palette& palette) const {
    using namespace bamboo;

    Element editor_pane = div()
                              .flex_col()
                              .grow(1.0f)
                              .basis(px(0.0f))
                              .h(pct(100.0f))
                              .p(kLatexLayoutConfig.editor_padding)
                              .gap(8.0f)
                              .bg(to_bamboo_color(palette.sidebar));

    if (!workspace_snapshot.active_tex_file.has_value()) {
        editor_pane.child(render_empty_state(
            "No .tex file selected",
            "Choose a .tex file from the sidebar or add one to your project folder.",
            palette));
        return editor_pane;
    }

    const float window_height =
        ui.height() > 0.0f ? ui.height() : kLatexLayoutConfig.default_window_height;
    const float computed_height = std::max(
        kLatexLayoutConfig.editor_min_height,
        window_height - kLatexLayoutConfig.chrome_vertical_overhead);

    // Rounded bordered editor card matching desktop/src/views/work/mod.rs (RADIUS_PANE).
    Element editor_card = div()
                              .flex_col()
                              .grow(1.0f)
                              .basis(px(0.0f))
                              .full_width()
                              .rounded(metrics::kRadiusPane)
                              .border(1.0f, to_bamboo_color(palette.border_soft))
                              .bg(to_bamboo_color(palette.bg));

    // Key the editor widget only on active file + explicit reload/open epoch so typing
    // does not recreate the multiline input and lose focus or caret position.
    const std::string reload_epoch =
        ui.state().get_string(kLatexLayoutConfig.editor_reload_epoch_key, "0");

    multilineinput::MultilineInputProps source_props;
    source_props.name =
        "cowriter_latex_editor_" + *workspace_snapshot.active_tex_file + "_" + reload_epoch;
    source_props.value = workspace_snapshot.source_text;
    source_props.placeholder = "\\documentclass{article}\n\\begin{document}\n...\n\\end{document}";
    source_props.size = kLatexLayoutConfig.editor_font_size;
    source_props.height = computed_height;
    source_props.min_width = kLatexLayoutConfig.editor_min_width;
    source_props.min_height = kLatexLayoutConfig.editor_min_height;
    source_props.padding_x = 14.0f;
    source_props.radius = 0.0f;
    source_props.border_width = 0.0f;
    source_props.border_color = TextUtils::format_hex_rgb(palette.bg.rgb);
    source_props.background = TextUtils::format_hex_rgb(palette.bg.rgb);
    source_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    source_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);

    Element editor_header = div()
                                .flex()
                                .items_center()
                                .justify_between()
                                .full_width()
                                .px(14.0f)
                                .py(8.0f)
                                .shrink(0.0f);
    Element source_label = ui_label(
        *workspace_snapshot.active_tex_file,
        11.5f,
        to_bamboo_color(palette.text_2),
        FontWeight::Medium);
    source_label.font_family("monospace");
    editor_header.child(source_label);
    editor_header.child(ui_label(
        std::to_string(line_count) + (line_count == 1 ? " line" : " lines") + "  \xE2\x80\xA2  rev " +
            std::to_string(source_revision),
        11.0f,
        to_bamboo_color(palette.text_3)));
    editor_card.child(editor_header);
    editor_card.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    Element source_input = multilineinput::build(source_props);
    source_input.full_width().grow(1.0f);
    source_input.on_text_change(
        [&ui, latex_controller](const std::string& updated_source) {
            latex_controller->set_source_text(updated_source);
            ui.request_repaint();
        });
    editor_card.child(source_input);
    editor_pane.child(editor_card);

    return editor_pane;
}

bamboo::Element LatexView::render_diagnostics_bar(
    bamboo::Ui& ui,
    const LatexWorkspaceSnapshot& workspace_snapshot,
    std::size_t line_count,
    std::uint64_t source_revision,
    const Palette& palette) const {
    using namespace bamboo;

    const std::string diagnostics_notice =
        ui.state().get_string(kLatexLayoutConfig.diagnostics_notice_key, "");
    const bool has_error =
        workspace_snapshot.error_message.has_value() &&
        !workspace_snapshot.error_message->empty();

    RgbHex bar_background = palette.elevated;
    RgbHex status_dot_color = palette.status_completed;
    RgbHex message_color = palette.text_2;
    std::string status_text;

    if (has_error) {
        bar_background = palette.danger_surface;
        status_dot_color = palette.danger;
        message_color = palette.danger;
        status_text = *workspace_snapshot.error_message;
    } else if (!diagnostics_notice.empty()) {
        status_dot_color = palette.status_running;
        message_color = palette.text;
        status_text = diagnostics_notice;
    } else if (workspace_snapshot.active_tex_file.has_value()) {
        status_text = "Ready  •  " + std::to_string(workspace_snapshot.tex_files.size()) +
                      " .tex  •  " + std::to_string(workspace_snapshot.bib_files.size()) +
                      " .bib  •  " + std::to_string(line_count) + " lines  •  rev " +
                      std::to_string(source_revision);
    } else {
        status_text = "No active LaTeX file";
    }

    Element diagnostics_bar = div()
                                  .flex()
                                  .items_center()
                                  .justify_between()
                                  .gap(12.0f)
                                  .full_width()
                                  .min_h(px(kLatexLayoutConfig.status_bar_min_height))
                                  .px(kLatexLayoutConfig.toolbar_padding_x)
                                  .py(6.0f)
                                  .shrink(0.0f)
                                  .bg(to_bamboo_color(bar_background));

    Element message_cluster =
        div().flex().items_center().gap(8.0f).grow(1.0f).basis(px(0.0f));
    message_cluster.child(div()
                              .size(px(7.0f), px(7.0f))
                              .rounded_full()
                              .bg(to_bamboo_color(status_dot_color))
                              .shrink(0.0f));
    message_cluster.child(text(status_text)
                              .text_size(11.5f)
                              .text_color(to_bamboo_color(message_color))
                              .text_wrap(TextWrap::Wrap)
                              .grow(1.0f)
                              .basis(px(0.0f)));
    diagnostics_bar.child(message_cluster);

    if (!has_error && !diagnostics_notice.empty()) {
        Element clear_button = build_latex_button(
            "Clear", palette, false, false, kLatexLayoutConfig.compact_button_height);
        clear_button.on_click([&ui]() {
            ui.state().set_string(kLatexLayoutConfig.diagnostics_notice_key, "");
            ui.request_repaint();
        });
        diagnostics_bar.child(clear_button);
    }

    return diagnostics_bar;
}

}  // namespace cowriter::ui
