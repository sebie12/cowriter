#include "ui/latex_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>
#include <bamboo/components/resize/ResizeApi.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/project_fs.hpp"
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
    const char* quick_open_query_key = "cowriter.latex.quick_open_query";
    const char* collapsed_dir_prefix_key = "cowriter.latex.collapsed_dir:";
    const char* show_create_file_key = "cowriter.latex.show_create_file";
    const char* create_file_path_key = "cowriter.latex.create_file_path";
    const char* rename_target_path_key = "cowriter.latex.rename_target_path";
    const char* rename_input_value_key = "cowriter.latex.rename_input_value";
    const char* pending_delete_path_key = "cowriter.latex.pending_delete_path";
    const char* show_diagnostics_drawer_key = "cowriter.latex.show_diagnostics_drawer";
    const char* focused_line_key = "cowriter.latex.focused_line";
    const char* diagnostics_scroll_key = "cowriter_latex_diagnostics_scroll";
    const char* preview_mode_key = "cowriter.latex.preview_mode";
    const char* preview_scroll_key = "cowriter_latex_preview_scroll";
    const char* show_cite_strip_key = "cowriter.latex.show_cite_strip";
    const char* cite_filter_query_key = "cowriter.latex.cite_filter_query";
    const char* show_ref_strip_key = "cowriter.latex.show_ref_strip";
    const char* ref_filter_query_key = "cowriter.latex.ref_filter_query";
    float diagnostics_drawer_max_height = 170.0f;
    float preview_line_number_width = 44.0f;
    std::size_t max_autocomplete_results = 12;
    float autocomplete_max_height = 180.0f;
    float default_sidebar_ratio = 0.25f;
    float min_sidebar_width = 210.0f;
    float min_editor_pane_width = 320.0f;
    float split_handle_thickness = 6.0f;
    float split_line_thickness = 1.0f;
    float tree_indent_step = 12.0f;
    std::size_t max_quick_open_results = 40;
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

std::string build_section_indent_prefix(int section_level) {
    if (section_level <= kLatexWorkspaceConfig.section_level) {
        return "";
    }
    if (section_level == kLatexWorkspaceConfig.subsection_level) {
        return "  ";
    }
    return "    ";
}

std::vector<bamboo::TextRun> build_syntax_line_runs(
    std::string_view line_text,
    const std::vector<LatexSyntaxToken>& tokens,
    const Palette& palette) {
    using namespace bamboo;

    std::vector<TextRun> runs;
    if (line_text.empty()) {
        runs.push_back(TextRun{.text = " ", .color = to_bamboo_color(palette.text)});
        return runs;
    }

    runs.reserve(tokens.size());
    std::size_t brace_depth = 0;

    for (const LatexSyntaxToken& token : tokens) {
        if (token.start >= line_text.size() || token.length == 0) {
            continue;
        }
        const std::size_t clamped_length = std::min(token.length, line_text.size() - token.start);
        const std::string_view slice = line_text.substr(token.start, clamped_length);

        TextRun run;
        run.text = std::string(slice);
        run.color = to_bamboo_color(palette.text);

        switch (token.kind) {
            case LatexTokenKind::Command:
                run.color = to_bamboo_color(palette.accent);
                run.weight = FontWeight::Medium;
                break;
            case LatexTokenKind::Comment:
                run.color = to_bamboo_color(palette.text_3);
                run.italic = true;
                break;
            case LatexTokenKind::MathDelimiter:
                run.color = to_bamboo_color(palette.source.ink);
                run.weight = FontWeight::SemiBold;
                break;
            case LatexTokenKind::Brace:
                run.color = to_bamboo_color(palette.claim.ink);
                run.weight = FontWeight::Medium;
                if (slice == "{" || slice == "[") {
                    ++brace_depth;
                } else if ((slice == "}" || slice == "]") && brace_depth > 0) {
                    --brace_depth;
                }
                break;
            case LatexTokenKind::PlainText:
                if (brace_depth > 0) {
                    run.color = to_bamboo_color(palette.grammar.ink);
                } else {
                    run.color = to_bamboo_color(palette.text);
                }
                break;
        }
        runs.push_back(std::move(run));
    }

    if (runs.empty()) {
        runs.push_back(TextRun{.text = std::string(line_text), .color = to_bamboo_color(palette.text)});
    }
    return runs;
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
    if (workspace_snapshot.autosave_pending) {
        const bool saved_now = latex_controller->tick_autosave();
        if (saved_now) {
            ui.request_repaint();
        } else {
            constexpr const char* kLatexAutosaveArmedKey = "cowriter.latex.autosave_poll_armed";
            if (!ui.state().get_bool(kLatexAutosaveArmedKey, false)) {
                const float delay_seconds = std::clamp(
                    static_cast<float>(workspace_snapshot.autosave_remaining_ms) / 1000.0f,
                    0.05f,
                    0.85f);
                ui.state().set_bool(kLatexAutosaveArmedKey, true);
                const std::uint64_t timer_id = ui.schedule_after(delay_seconds, [&ui]() {
                    ui.state().set_bool("cowriter.latex.autosave_poll_armed", false);
                    ui.request_repaint();
                });
                if (timer_id == 0) {
                    ui.state().set_bool(kLatexAutosaveArmedKey, false);
                }
            }
        }
    }
    const std::size_t line_count = latex_controller->line_count();
    const std::uint64_t source_revision = latex_controller->source_revision();

    root.child(render_toolbar(
        ui,
        latex_controller,
        workspace_snapshot,
        project_folder,
        line_count,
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
    root.child(render_diagnostics_bar(
        ui, latex_controller, workspace_snapshot, line_count, source_revision, palette));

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

    // Compact Source | Preview pill matching desktop/src/views/work/mod.rs render_latex_toolbar.
    const bool is_preview_mode = ui.state().get_bool(kLatexLayoutConfig.preview_mode_key, false);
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
                             .bg(to_bamboo_color(is_preview_mode ? palette.sidebar : palette.elevated))
                             .border(
                                 1.0f,
                                 to_bamboo_color(
                                     is_preview_mode ? palette.sidebar : palette.border_soft))
                             .cursor(Cursor::Hand);
    source_tab.child(ui_label(
        "Source",
        11.0f,
        to_bamboo_color(is_preview_mode ? palette.text_3 : palette.text),
        is_preview_mode ? FontWeight::Medium : FontWeight::SemiBold));
    source_tab.on_click([&ui]() {
        ui.state().set_bool(kLatexLayoutConfig.preview_mode_key, false);
        ui.request_repaint();
    });

    Element preview_tab = div()
                              .flex()
                              .items_center()
                              .h(px(22.0f))
                              .px(9.0f)
                              .rounded(metrics::kRadiusSm)
                              .bg(to_bamboo_color(is_preview_mode ? palette.elevated : palette.sidebar))
                              .border(
                                  1.0f,
                                  to_bamboo_color(
                                      is_preview_mode ? palette.border_soft : palette.sidebar))
                              .cursor(Cursor::Hand);
    preview_tab.child(ui_label(
        "Preview",
        11.0f,
        to_bamboo_color(is_preview_mode ? palette.text : palette.text_3),
        is_preview_mode ? FontWeight::SemiBold : FontWeight::Medium));
    preview_tab.on_click([&ui]() {
        ui.state().set_bool(kLatexLayoutConfig.preview_mode_key, true);
        ui.request_repaint();
    });
    mode_pill.child(source_tab);
    mode_pill.child(preview_tab);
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

    if (workspace_snapshot.active_tex_file.has_value() && workspace_snapshot.is_dirty) {
        Element dirty_badge = div()
                                  .flex()
                                  .items_center()
                                  .gap(5.0f)
                                  .px(7.0f)
                                  .py(2.0f)
                                  .rounded_full()
                                  .bg(to_bamboo_color(palette.accent_surface()))
                                  .border(1.0f, to_bamboo_color(with_alpha(palette.accent, 60)))
                                  .shrink(0.0f);
        dirty_badge.child(div()
                              .size(px(6.0f), px(6.0f))
                              .rounded_full()
                              .bg(to_bamboo_color(palette.accent))
                              .shrink(0.0f));
        dirty_badge.child(ui_label(
            "Unsaved", 10.5f, to_bamboo_color(palette.accent), FontWeight::Medium));
        left_cluster.child(dirty_badge);
    }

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

    const bool has_active_file = workspace_snapshot.active_tex_file.has_value();
    const bool can_save = has_active_file && workspace_snapshot.is_dirty;
    Element save_button = build_latex_button("Save", palette, false, !can_save);
    if (can_save) {
        save_button.on_click([&ui, latex_controller, active_file_label]() {
            if (latex_controller->save_active_file()) {
                ui.state().set_string(
                    kLatexLayoutConfig.diagnostics_notice_key,
                    "Saved " + active_file_label);
            }
            ui.request_repaint();
        });
    }
    right_cluster.child(save_button);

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

    if (workspace_snapshot.last_pdf_path.has_value()) {
        const std::filesystem::path pdf_path = *workspace_snapshot.last_pdf_path;
        Element open_pdf_button = build_latex_button("Open PDF", palette, false, false);
        open_pdf_button.on_click([&ui, pdf_path]() {
            if (!LatexController::open_pdf_file(pdf_path)) {
                ui.state().set_string(
                    kLatexLayoutConfig.diagnostics_notice_key,
                    "Failed to open PDF: " + pdf_path.filename().string());
            } else {
                ui.state().set_string(
                    kLatexLayoutConfig.diagnostics_notice_key,
                    "Opened " + pdf_path.filename().string());
            }
            ui.request_repaint();
        });
        right_cluster.child(open_pdf_button);
    }

    const bool is_compiling = workspace_snapshot.is_compiling;
    const bool can_build = (has_active_file || !workspace_snapshot.tex_files.empty()) && !is_compiling;
    Element build_button = build_latex_button(
        is_compiling ? "Building..." : "Build", palette, true, !can_build);
    if (can_build) {
        build_button.on_click([&ui, latex_controller, active_file_label]() {
            const bool started = latex_controller->build_project_async();
            if (started) {
                ui.state().set_string(
                    kLatexLayoutConfig.diagnostics_notice_key,
                    "Compiling " + active_file_label + "...");
                ui.state().set_bool(kLatexLayoutConfig.show_diagnostics_drawer_key, true);
            } else {
                ui.state().set_string(
                    kLatexLayoutConfig.diagnostics_notice_key,
                    "Could not start LaTeX build.");
                ui.state().set_bool(kLatexLayoutConfig.show_diagnostics_drawer_key, true);
            }
            ui.request_repaint();
        });
    }
    right_cluster.child(build_button);

    toolbar.child(right_cluster);
    return toolbar;
}

bamboo::Element LatexView::render_tree_nodes(
    bamboo::Ui& ui,
    const std::shared_ptr<LatexController>& latex_controller,
    const std::vector<project_fs::FileTreeNode>& nodes,
    const std::optional<std::string>& active_file_path,
    std::size_t depth,
    const Palette& palette) const {
    using namespace bamboo;

    Element container = div().flex_col().gap(2.0f).full_width().shrink(0.0f);
    const float indent_px = static_cast<float>(depth) * kLatexLayoutConfig.tree_indent_step;

    for (const project_fs::FileTreeNode& node : nodes) {
        if (node.kind == project_fs::EntryKind::Directory) {
            const std::string collapse_key =
                std::string(kLatexLayoutConfig.collapsed_dir_prefix_key) + node.relative_path;
            const bool is_collapsed = ui.state().get_bool(collapse_key, false);

            Element dir_row = div()
                                  .flex()
                                  .items_center()
                                  .gap(6.0f)
                                  .full_width()
                                  .pl(8.0f + indent_px)
                                  .pr(8.0f)
                                  .py(4.0f)
                                  .rounded(metrics::kRadiusSm)
                                  .cursor(Cursor::Hand)
                                  .shrink(0.0f);
            Style hover_style = dir_row.style();
            hover_style.bg = to_bamboo_color(palette.hover);
            dir_row.hover_style(hover_style);

            dir_row.child(ui_label(
                is_collapsed ? ">" : "v",
                10.0f,
                to_bamboo_color(palette.text_3),
                FontWeight::SemiBold));
            Element dir_label = ui_label(
                node.name + "/",
                12.0f,
                to_bamboo_color(palette.text_2),
                FontWeight::Medium);
            dir_label.font_family("monospace");
            dir_row.child(dir_label);

            dir_row.on_click([&ui, collapse_key, is_collapsed]() {
                ui.state().set_bool(collapse_key, !is_collapsed);
                ui.request_repaint();
            });
            container.child(dir_row);

            if (!is_collapsed && !node.children.empty()) {
                container.child(render_tree_nodes(
                    ui,
                    latex_controller,
                    node.children,
                    active_file_path,
                    depth + 1,
                    palette));
            }
            continue;
        }

        const bool is_active =
            active_file_path.has_value() && *active_file_path == node.relative_path;
        const bool is_editable = project_fs::is_text_editable(node.relative_path);
        const bool is_bib_file =
            TextUtils::to_lower_ascii(std::filesystem::path(node.name).extension().string()) ==
            ".bib";

        Element file_row = div()
                               .flex()
                               .items_center()
                               .justify_between()
                               .gap(6.0f)
                               .full_width()
                               .pl(8.0f + indent_px)
                               .pr(8.0f)
                               .py(4.5f)
                               .rounded(metrics::kRadiusSm)
                               .bg(to_bamboo_color(is_active ? palette.active : palette.sidebar))
                               .border(
                                   1.0f,
                                   to_bamboo_color(is_active ? palette.accent : palette.sidebar))
                               .cursor(Cursor::Hand)
                               .shrink(0.0f);
        Style hover_style = file_row.style();
        hover_style.bg = to_bamboo_color(palette.hover);
        file_row.hover_style(hover_style);

        Element left_part = div().flex().items_center().gap(6.0f).grow(1.0f).basis(px(0.0f));
        const char* icon_path = is_bib_file ? icons::kCite : icons::kFile;
        const RgbHex icon_color = is_active
                                      ? palette.accent
                                      : (is_bib_file ? palette.source.ink : palette.text_3);
        left_part.child(svg_icon(icon_path, 12.0f, to_bamboo_color(icon_color)));
        Element label = ui_label(
            node.name,
            12.0f,
            to_bamboo_color(is_active ? palette.text : (is_editable ? palette.text_2 : palette.text_3)),
            is_active ? FontWeight::SemiBold : FontWeight::Regular);
        label.font_family("monospace");
        left_part.child(label);
        file_row.child(left_part);

        if (is_bib_file) {
            file_row.child(build_count_pill("bib", palette));
        }

        const std::string relative_path = node.relative_path;
        file_row.on_click([&ui, latex_controller, relative_path]() {
            const bool opened = latex_controller->open_tex_file(relative_path);
            ui.state().set_string(
                kLatexLayoutConfig.editor_reload_epoch_key,
                std::to_string(latex_controller->source_revision()));
            ui.state().set_string(
                kLatexLayoutConfig.diagnostics_notice_key,
                opened ? ("Opened " + relative_path) : ("Cannot open " + relative_path));
            ui.request_repaint();
        });
        container.child(file_row);
    }

    return container;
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
    const std::string quick_open_query =
        ui.state().get_string(kLatexLayoutConfig.quick_open_query_key, "");
    const bool show_create_file =
        ui.state().get_bool(kLatexLayoutConfig.show_create_file_key, false);
    const std::string create_file_path =
        ui.state().get_string(kLatexLayoutConfig.create_file_path_key, "");
    const std::string rename_target_path =
        ui.state().get_string(kLatexLayoutConfig.rename_target_path_key, "");
    const std::string rename_input_value =
        ui.state().get_string(kLatexLayoutConfig.rename_input_value_key, "");
    const std::string pending_delete_path =
        ui.state().get_string(kLatexLayoutConfig.pending_delete_path_key, "");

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

    // ── Quick-open search input ─────────────────────────────────────────────
    Element quick_open_section = div().flex_col().gap(6.0f).full_width().shrink(0.0f);
    field::InputProps search_props;
    search_props.name = "cowriter_latex_quick_open";
    search_props.value = quick_open_query;
    search_props.placeholder = "Quick open file...";
    search_props.size = 12.0f;
    search_props.height = 30.0f;
    search_props.padding_x = 10.0f;
    search_props.radius = metrics::kRadiusControl;
    search_props.border_width = 1.0f;
    search_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
    search_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
    search_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    search_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    Element search_input = field::build(search_props);
    search_input.full_width();
    search_input.on_text_change([&ui](const std::string& next_query) {
        ui.state().set_string(kLatexLayoutConfig.quick_open_query_key, next_query);
        ui.request_repaint();
    });
    quick_open_section.child(search_input);

    const bool has_search_query = TextUtils::has_non_whitespace(quick_open_query);
    if (has_search_query) {
        const std::vector<project_fs::QuickOpenEntry> matches = latex_controller->search_files(
            TextUtils::trim_view(quick_open_query), kLatexLayoutConfig.max_quick_open_results);
        Element search_header = div()
                                    .flex()
                                    .items_center()
                                    .justify_between()
                                    .full_width()
                                    .px(4.0f);
        search_header.child(ui_label(
            "SEARCH RESULTS", 10.5f, to_bamboo_color(palette.text_3), FontWeight::SemiBold));
        search_header.child(build_count_pill(std::to_string(matches.size()), palette));
        quick_open_section.child(search_header);

        if (matches.empty()) {
            quick_open_section.child(
                div()
                    .px(8.0f)
                    .py(6.0f)
                    .child(ui_label(
                        "No matching files.", 11.5f, to_bamboo_color(palette.text_3))));
        } else {
            for (const project_fs::QuickOpenEntry& match_entry : matches) {
                const bool is_editable = project_fs::is_text_editable(match_entry.relative_path);
                const bool is_active =
                    workspace_snapshot.active_tex_file.has_value() &&
                    *workspace_snapshot.active_tex_file == match_entry.relative_path;

                Element result_row = div()
                                         .flex_col()
                                         .gap(1.0f)
                                         .full_width()
                                         .px(8.0f)
                                         .py(5.0f)
                                         .rounded(metrics::kRadiusSm)
                                         .bg(to_bamboo_color(
                                             is_active ? palette.active : palette.elevated))
                                         .border(
                                             1.0f,
                                             to_bamboo_color(
                                                 is_active ? palette.accent : palette.border_soft))
                                         .cursor(Cursor::Hand)
                                         .shrink(0.0f);
                Style hover_style = result_row.style();
                hover_style.bg = to_bamboo_color(palette.hover);
                result_row.hover_style(hover_style);

                Element name_label = ui_label(
                    match_entry.name,
                    12.0f,
                    to_bamboo_color(is_editable ? palette.text : palette.text_3),
                    is_active ? FontWeight::SemiBold : FontWeight::Medium);
                name_label.font_family("monospace");
                result_row.child(name_label);

                Element path_label = ui_label(
                    match_entry.relative_path,
                    10.5f,
                    to_bamboo_color(palette.text_3));
                path_label.font_family("monospace");
                result_row.child(path_label);

                const std::string target_path = match_entry.relative_path;
                result_row.on_click([&ui, latex_controller, target_path]() {
                    const bool opened = latex_controller->open_tex_file(target_path);
                    ui.state().set_string(
                        kLatexLayoutConfig.editor_reload_epoch_key,
                        std::to_string(latex_controller->source_revision()));
                    ui.state().set_string(
                        kLatexLayoutConfig.quick_open_query_key, "");
                    ui.state().set_string(
                        kLatexLayoutConfig.diagnostics_notice_key,
                        opened ? ("Opened " + target_path) : ("Cannot open " + target_path));
                    ui.request_repaint();
                });
                quick_open_section.child(result_row);
            }
        }
    }
    sidebar.child(quick_open_section);

    // ── Files section (hierarchical tree + inline CRUD) ─────────────────────
    Element files_group = div().flex_col().gap(6.0f).full_width().shrink(0.0f);
    const std::size_t total_file_count =
        workspace_snapshot.tex_files.size() + workspace_snapshot.bib_files.size();

    Element files_header_row = div()
                                   .flex()
                                   .items_center()
                                   .justify_between()
                                   .gap(6.0f)
                                   .full_width()
                                   .px(4.0f)
                                   .shrink(0.0f);
    Element files_title_cluster = div().flex().items_center().gap(6.0f);
    files_title_cluster.child(ui_label(
        "FILES", 10.5f, to_bamboo_color(palette.text_3), FontWeight::SemiBold));
    files_title_cluster.child(build_count_pill(std::to_string(total_file_count), palette));
    files_header_row.child(files_title_cluster);

    Element new_file_button = build_latex_button(
        show_create_file ? "Close" : "+ New",
        palette,
        false,
        false,
        kLatexLayoutConfig.compact_button_height);
    new_file_button.on_click([&ui, show_create_file]() {
        ui.state().set_bool(kLatexLayoutConfig.show_create_file_key, !show_create_file);
        if (!show_create_file) {
            ui.state().set_string(kLatexLayoutConfig.rename_target_path_key, "");
            ui.state().set_string(kLatexLayoutConfig.pending_delete_path_key, "");
        }
        ui.request_repaint();
    });
    files_header_row.child(new_file_button);
    files_group.child(files_header_row);

    // Inline create-file form
    if (show_create_file) {
        Element create_card = div()
                                  .flex_col()
                                  .gap(6.0f)
                                  .full_width()
                                  .p(8.0f)
                                  .rounded(metrics::kRadiusSm)
                                  .bg(to_bamboo_color(palette.elevated))
                                  .border(1.0f, to_bamboo_color(palette.border_soft))
                                  .shrink(0.0f);
        field::InputProps create_input_props;
        create_input_props.name = "cowriter_latex_create_file";
        create_input_props.value = create_file_path;
        create_input_props.placeholder = "chapters/new.tex";
        create_input_props.size = 11.5f;
        create_input_props.height = 28.0f;
        create_input_props.padding_x = 8.0f;
        create_input_props.radius = metrics::kRadiusControl;
        create_input_props.border_width = 1.0f;
        create_input_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
        create_input_props.background = TextUtils::format_hex_rgb(palette.bg.rgb);
        create_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        create_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        Element create_input = field::build(create_input_props);
        create_input.full_width();
        create_input.on_text_change([&ui](const std::string& next_path) {
            ui.state().set_string(kLatexLayoutConfig.create_file_path_key, next_path);
            ui.request_repaint();
        });
        create_card.child(create_input);

        Element create_actions = div().flex().items_center().justify_end().gap(6.0f);
        Element cancel_create_button = build_latex_button(
            "Cancel", palette, false, false, kLatexLayoutConfig.compact_button_height);
        cancel_create_button.on_click([&ui]() {
            ui.state().set_bool(kLatexLayoutConfig.show_create_file_key, false);
            ui.state().set_string(kLatexLayoutConfig.create_file_path_key, "");
            ui.request_repaint();
        });
        const bool can_create = TextUtils::has_non_whitespace(create_file_path);
        Element confirm_create_button = build_latex_button(
            "Create", palette, true, !can_create, kLatexLayoutConfig.compact_button_height);
        if (can_create) {
            confirm_create_button.on_click([&ui, latex_controller, create_file_path]() {
                const std::string trimmed_path = TextUtils::trim(create_file_path);
                if (latex_controller->create_file(trimmed_path)) {
                    ui.state().set_bool(kLatexLayoutConfig.show_create_file_key, false);
                    ui.state().set_string(kLatexLayoutConfig.create_file_path_key, "");
                    ui.state().set_string(
                        kLatexLayoutConfig.editor_reload_epoch_key,
                        std::to_string(latex_controller->source_revision()));
                    ui.state().set_string(
                        kLatexLayoutConfig.diagnostics_notice_key,
                        "Created " + trimmed_path);
                }
                ui.request_repaint();
            });
        }
        create_actions.child(cancel_create_button);
        create_actions.child(confirm_create_button);
        create_card.child(create_actions);
        files_group.child(create_card);
    }

    // Active-file Rename / Delete action strip
    if (workspace_snapshot.active_tex_file.has_value()) {
        const std::string active_path = *workspace_snapshot.active_tex_file;
        Element action_strip = div()
                                   .flex()
                                   .items_center()
                                   .gap(6.0f)
                                   .full_width()
                                   .px(4.0f)
                                   .shrink(0.0f);
        Element rename_button = build_latex_button(
            "Rename", palette, false, false, kLatexLayoutConfig.compact_button_height);
        rename_button.on_click([&ui, active_path]() {
            ui.state().set_string(kLatexLayoutConfig.rename_target_path_key, active_path);
            ui.state().set_string(kLatexLayoutConfig.rename_input_value_key, active_path);
            ui.state().set_string(kLatexLayoutConfig.pending_delete_path_key, "");
            ui.state().set_bool(kLatexLayoutConfig.show_create_file_key, false);
            ui.request_repaint();
        });
        Element delete_button = build_latex_button(
            "Delete", palette, false, false, kLatexLayoutConfig.compact_button_height);
        delete_button.on_click([&ui, active_path]() {
            ui.state().set_string(kLatexLayoutConfig.pending_delete_path_key, active_path);
            ui.state().set_string(kLatexLayoutConfig.rename_target_path_key, "");
            ui.state().set_bool(kLatexLayoutConfig.show_create_file_key, false);
            ui.request_repaint();
        });
        action_strip.child(rename_button);
        action_strip.child(delete_button);
        files_group.child(action_strip);
    }

    // Inline rename form
    if (!rename_target_path.empty()) {
        Element rename_card = div()
                                  .flex_col()
                                  .gap(6.0f)
                                  .full_width()
                                  .p(8.0f)
                                  .rounded(metrics::kRadiusSm)
                                  .bg(to_bamboo_color(palette.elevated))
                                  .border(1.0f, to_bamboo_color(palette.border_soft))
                                  .shrink(0.0f);
        field::InputProps rename_input_props;
        rename_input_props.name = "cowriter_latex_rename_file";
        rename_input_props.value = rename_input_value;
        rename_input_props.placeholder = "New relative path...";
        rename_input_props.size = 11.5f;
        rename_input_props.height = 28.0f;
        rename_input_props.padding_x = 8.0f;
        rename_input_props.radius = metrics::kRadiusControl;
        rename_input_props.border_width = 1.0f;
        rename_input_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
        rename_input_props.background = TextUtils::format_hex_rgb(palette.bg.rgb);
        rename_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        rename_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        Element rename_input = field::build(rename_input_props);
        rename_input.full_width();
        rename_input.on_text_change([&ui](const std::string& next_name) {
            ui.state().set_string(kLatexLayoutConfig.rename_input_value_key, next_name);
            ui.request_repaint();
        });
        rename_card.child(rename_input);

        Element rename_actions = div().flex().items_center().justify_end().gap(6.0f);
        Element cancel_rename_button = build_latex_button(
            "Cancel", palette, false, false, kLatexLayoutConfig.compact_button_height);
        cancel_rename_button.on_click([&ui]() {
            ui.state().set_string(kLatexLayoutConfig.rename_target_path_key, "");
            ui.state().set_string(kLatexLayoutConfig.rename_input_value_key, "");
            ui.request_repaint();
        });
        const bool can_rename = TextUtils::has_non_whitespace(rename_input_value);
        Element apply_rename_button = build_latex_button(
            "Apply", palette, true, !can_rename, kLatexLayoutConfig.compact_button_height);
        if (can_rename) {
            apply_rename_button.on_click(
                [&ui, latex_controller, rename_target_path, rename_input_value]() {
                    const std::string trimmed_destination = TextUtils::trim(rename_input_value);
                    if (latex_controller->rename_entry(rename_target_path, trimmed_destination)) {
                        ui.state().set_string(kLatexLayoutConfig.rename_target_path_key, "");
                        ui.state().set_string(kLatexLayoutConfig.rename_input_value_key, "");
                        ui.state().set_string(
                            kLatexLayoutConfig.editor_reload_epoch_key,
                            std::to_string(latex_controller->source_revision()));
                        ui.state().set_string(
                            kLatexLayoutConfig.diagnostics_notice_key,
                            "Renamed to " + trimmed_destination);
                    }
                    ui.request_repaint();
                });
        }
        rename_actions.child(cancel_rename_button);
        rename_actions.child(apply_rename_button);
        rename_card.child(rename_actions);
        files_group.child(rename_card);
    }

    // Inline delete confirmation
    if (!pending_delete_path.empty()) {
        Element confirm_card = div()
                                   .flex_col()
                                   .gap(6.0f)
                                   .full_width()
                                   .p(8.0f)
                                   .rounded(metrics::kRadiusSm)
                                   .bg(to_bamboo_color(palette.danger_surface))
                                   .border(1.0f, to_bamboo_color(palette.danger))
                                   .shrink(0.0f);
        confirm_card.child(text("Delete \"" + pending_delete_path + "\"?")
                               .text_size(11.5f)
                               .text_color(to_bamboo_color(palette.danger))
                               .text_wrap(TextWrap::Wrap));
        Element confirm_actions = div().flex().items_center().justify_end().gap(6.0f);
        Element cancel_delete_button = build_latex_button(
            "Cancel", palette, false, false, kLatexLayoutConfig.compact_button_height);
        cancel_delete_button.on_click([&ui]() {
            ui.state().set_string(kLatexLayoutConfig.pending_delete_path_key, "");
            ui.request_repaint();
        });
        Element confirm_delete_button = build_latex_button(
            "Confirm", palette, true, false, kLatexLayoutConfig.compact_button_height);
        confirm_delete_button.on_click([&ui, latex_controller, pending_delete_path]() {
            if (latex_controller->delete_entry(pending_delete_path)) {
                ui.state().set_string(kLatexLayoutConfig.pending_delete_path_key, "");
                ui.state().set_string(
                    kLatexLayoutConfig.editor_reload_epoch_key,
                    std::to_string(latex_controller->source_revision()));
                ui.state().set_string(
                    kLatexLayoutConfig.diagnostics_notice_key,
                    "Deleted " + pending_delete_path);
            }
            ui.request_repaint();
        });
        confirm_actions.child(cancel_delete_button);
        confirm_actions.child(confirm_delete_button);
        confirm_card.child(confirm_actions);
        files_group.child(confirm_card);
    }

    if (!has_search_query) {
        if (workspace_snapshot.file_tree.empty()) {
            files_group.child(
                div()
                    .px(8.0f)
                    .py(6.0f)
                    .child(ui_label(
                        "No files found.",
                        11.5f,
                        to_bamboo_color(palette.text_3))));
        } else {
            files_group.child(render_tree_nodes(
                ui,
                latex_controller,
                workspace_snapshot.file_tree,
                workspace_snapshot.active_tex_file,
                0,
                palette));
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
                                          .cursor(Cursor::Hand)
                                          .shrink(0.0f);
                Style section_hover = section_row.style();
                section_hover.bg = to_bamboo_color(palette.hover);
                section_row.hover_style(section_hover);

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
                        "#" + *section_entry.label + "  (\\ref)",
                        10.0f,
                        to_bamboo_color(palette.accent));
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

                const std::optional<std::string> target_label = section_entry.label;
                const std::size_t target_line = section_entry.line_number;
                section_row.on_click(
                    [&ui, latex_controller, target_label, target_line]() {
                        ui.state().set_string(
                            kLatexLayoutConfig.focused_line_key,
                            std::to_string(target_line));
                        if (target_label.has_value() && !target_label->empty()) {
                            if (latex_controller->insert_ref_label(*target_label)) {
                                ui.state().set_string(
                                    kLatexLayoutConfig.editor_reload_epoch_key,
                                    std::to_string(latex_controller->source_revision()));
                                ui.state().set_string(
                                    kLatexLayoutConfig.diagnostics_notice_key,
                                    "Inserted \\ref{" + *target_label + "}");
                            }
                        } else {
                            ui.state().set_string(
                                kLatexLayoutConfig.diagnostics_notice_key,
                                "Focused line " + std::to_string(target_line));
                        }
                        ui.request_repaint();
                    });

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
                                         .cursor(Cursor::Hand)
                                         .shrink(0.0f);
                Style bib_hover = entry_card.style();
                bib_hover.bg = to_bamboo_color(palette.hover);
                entry_card.hover_style(bib_hover);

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

                const std::string cite_key = bib_entry.cite_key;
                entry_card.on_click([&ui, latex_controller, cite_key]() {
                    if (latex_controller->insert_cite_key(cite_key)) {
                        ui.state().set_string(
                            kLatexLayoutConfig.editor_reload_epoch_key,
                            std::to_string(latex_controller->source_revision()));
                        ui.state().set_string(
                            kLatexLayoutConfig.diagnostics_notice_key,
                            "Inserted \\cite{" + cite_key + "}");
                        ui.request_repaint();
                    }
                });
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
        if (workspace_snapshot.active_image_preview_path.has_value()) {
            const std::string relative_path =
                workspace_snapshot.selected_relative_path.value_or("");
            const std::string image_file_path =
                workspace_snapshot.active_image_preview_path->string();
            Element preview_card = div()
                                       .flex_col()
                                       .items_center()
                                       .justify_center()
                                       .grow(1.0f)
                                       .basis(px(0.0f))
                                       .full_width()
                                       .p(24.0f)
                                       .gap(12.0f)
                                       .rounded(metrics::kRadiusPane)
                                       .border(1.0f, to_bamboo_color(palette.border_soft))
                                       .bg(to_bamboo_color(palette.bg));
            Element image_element = div()
                                        .grow(1.0f)
                                        .basis(px(0.0f))
                                        .max_w(pct(100.0f))
                                        .max_h(pct(100.0f))
                                        .full_width()
                                        .rounded(8.0f)
                                        .image_path(image_file_path)
                                        .image_key(image_file_path)
                                        .image_fit(ImageFit::Contain);
            preview_card.child(image_element);
            Element path_caption = ui_label(
                relative_path,
                12.0f,
                to_bamboo_color(palette.text_3),
                FontWeight::Regular);
            path_caption.font_family("monospace");
            path_caption.shrink(0.0f);
            preview_card.child(path_caption);
            editor_pane.child(preview_card);
            return editor_pane;
        }

        if (workspace_snapshot.open_error.has_value()) {
            const std::string relative_path =
                workspace_snapshot.selected_relative_path.value_or("");
            const bool is_binary = workspace_snapshot.is_binary_file;
            Element error_card = div()
                                     .flex_col()
                                     .items_center()
                                     .justify_center()
                                     .grow(1.0f)
                                     .basis(px(0.0f))
                                     .full_width()
                                     .px(24.0f)
                                     .gap(8.0f)
                                     .rounded(metrics::kRadiusPane)
                                     .border(1.0f, to_bamboo_color(palette.border_soft))
                                     .bg(to_bamboo_color(palette.bg));
            Element path_heading = ui_label(
                relative_path,
                13.0f,
                to_bamboo_color(palette.text),
                FontWeight::SemiBold);
            path_heading.font_family("monospace");
            error_card.child(path_heading);
            error_card.child(
                text(*workspace_snapshot.open_error)
                    .text_size(12.5f)
                    .text_color(to_bamboo_color(is_binary ? palette.text_3 : palette.danger))
                    .text_align(TextAlign::Center)
                    .text_wrap(TextWrap::Wrap));
            editor_pane.child(error_card);
            return editor_pane;
        }

        editor_pane.child(
            div()
                .flex_col()
                .items_center()
                .justify_center()
                .grow(1.0f)
                .basis(px(0.0f))
                .full_width()
                .rounded(metrics::kRadiusPane)
                .border(1.0f, to_bamboo_color(palette.border_soft))
                .bg(to_bamboo_color(palette.bg))
                .child(text("Select a file from the Manuscript sidebar to edit.")
                           .text_size(13.0f)
                           .text_color(to_bamboo_color(palette.text_3))
                           .text_align(TextAlign::Center)));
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
    const bool is_preview_mode = ui.state().get_bool(kLatexLayoutConfig.preview_mode_key, false);
    const bool show_cite_strip =
        ui.state().get_bool(kLatexLayoutConfig.show_cite_strip_key, false);
    const bool show_ref_strip =
        ui.state().get_bool(kLatexLayoutConfig.show_ref_strip_key, false);

    Element editor_header = div()
                                .flex()
                                .items_center()
                                .justify_between()
                                .wrap()
                                .gap(8.0f)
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
    Element header_left = div().flex().items_center().gap(8.0f);
    header_left.child(source_label);
    const std::string focused_line_str =
        ui.state().get_string(kLatexLayoutConfig.focused_line_key, "");
    if (!focused_line_str.empty()) {
        header_left.child(build_count_pill("Line " + focused_line_str, palette, true));
    }
    if (is_preview_mode) {
        header_left.child(build_count_pill("Read-only preview", palette));
    }
    editor_header.child(header_left);

    Element header_right = div().flex().items_center().gap(8.0f).shrink(0.0f);
    Element insert_cite_button = build_latex_button(
        show_cite_strip ? "Close \\cite" : "Insert \\cite",
        palette,
        show_cite_strip,
        false,
        kLatexLayoutConfig.compact_button_height);
    insert_cite_button.on_click([&ui, show_cite_strip]() {
        ui.state().set_bool(kLatexLayoutConfig.show_cite_strip_key, !show_cite_strip);
        if (!show_cite_strip) {
            ui.state().set_bool(kLatexLayoutConfig.show_ref_strip_key, false);
        }
        ui.request_repaint();
    });
    header_right.child(insert_cite_button);

    Element insert_ref_button = build_latex_button(
        show_ref_strip ? "Close \\ref" : "Insert \\ref",
        palette,
        show_ref_strip,
        false,
        kLatexLayoutConfig.compact_button_height);
    insert_ref_button.on_click([&ui, show_ref_strip]() {
        ui.state().set_bool(kLatexLayoutConfig.show_ref_strip_key, !show_ref_strip);
        if (!show_ref_strip) {
            ui.state().set_bool(kLatexLayoutConfig.show_cite_strip_key, false);
        }
        ui.request_repaint();
    });
    header_right.child(insert_ref_button);

    header_right.child(ui_label(
        std::to_string(line_count) + (line_count == 1 ? " line" : " lines") + "  \xE2\x80\xA2  rev " +
            std::to_string(source_revision),
        11.0f,
        to_bamboo_color(palette.text_3)));
    editor_header.child(header_right);
    editor_card.child(editor_header);
    editor_card.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    if (show_cite_strip) {
        editor_card.child(render_autocomplete_strip(ui, latex_controller, true, palette));
        editor_card.child(
            div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
    } else if (show_ref_strip) {
        editor_card.child(render_autocomplete_strip(ui, latex_controller, false, palette));
        editor_card.child(
            div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
    }

    if (is_preview_mode) {
        editor_card.child(render_syntax_preview(
            ui, latex_controller, workspace_snapshot.source_text, focused_line_str, palette));
        editor_pane.child(editor_card);
        return editor_pane;
    }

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

bamboo::Element LatexView::render_autocomplete_strip(
    bamboo::Ui& ui,
    const std::shared_ptr<LatexController>& latex_controller,
    bool is_cite_mode,
    const Palette& palette) const {
    using namespace bamboo;

    const char* query_key = is_cite_mode
                                ? kLatexLayoutConfig.cite_filter_query_key
                                : kLatexLayoutConfig.ref_filter_query_key;
    const char* strip_key = is_cite_mode
                                ? kLatexLayoutConfig.show_cite_strip_key
                                : kLatexLayoutConfig.show_ref_strip_key;
    const std::string query = ui.state().get_string(query_key, "");

    Element strip = div()
                        .flex_col()
                        .gap(6.0f)
                        .full_width()
                        .px(14.0f)
                        .py(8.0f)
                        .bg(to_bamboo_color(palette.sidebar))
                        .shrink(0.0f);

    Element top_row = div().flex().items_center().gap(8.0f).full_width();
    top_row.child(ui_label(
        is_cite_mode ? "\\cite{...}" : "\\ref{...}",
        11.5f,
        to_bamboo_color(palette.accent),
        FontWeight::SemiBold));

    field::InputProps filter_props;
    filter_props.name = is_cite_mode ? "cowriter_latex_cite_filter" : "cowriter_latex_ref_filter";
    filter_props.value = query;
    filter_props.placeholder = is_cite_mode
                                   ? "Filter citations by key, author, title, or year..."
                                   : "Filter labels by key or section title...";
    filter_props.size = 12.0f;
    filter_props.height = 28.0f;
    filter_props.padding_x = 10.0f;
    filter_props.radius = metrics::kRadiusControl;
    filter_props.border_width = 1.0f;
    filter_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
    filter_props.background = TextUtils::format_hex_rgb(palette.bg.rgb);
    filter_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    filter_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    Element filter_input = field::build(filter_props);
    filter_input.grow(1.0f).basis(px(0.0f));
    filter_input.on_text_change([&ui, query_key](const std::string& next_query) {
        ui.state().set_string(query_key, next_query);
        ui.request_repaint();
    });
    top_row.child(filter_input);
    strip.child(top_row);

    Element results_box = div()
                              .flex_col()
                              .gap(3.0f)
                              .full_width()
                              .max_h(px(kLatexLayoutConfig.autocomplete_max_height));

    if (is_cite_mode) {
        const auto matches =
            latex_controller->filter_bib_entries(query, kLatexLayoutConfig.max_autocomplete_results);
        if (matches.empty()) {
            results_box.child(ui_label(
                "No matching bibliography entries.",
                11.0f,
                to_bamboo_color(palette.text_3)));
        } else {
            for (const BibEntry& bib_entry : matches) {
                Element item_row = div()
                                       .flex()
                                       .items_center()
                                       .justify_between()
                                       .gap(10.0f)
                                       .full_width()
                                       .px(8.0f)
                                       .py(4.0f)
                                       .rounded(metrics::kRadiusSm)
                                       .bg(to_bamboo_color(palette.elevated))
                                       .border(1.0f, to_bamboo_color(palette.border_soft))
                                       .cursor(Cursor::Hand)
                                       .shrink(0.0f);
                Style item_hover = item_row.style();
                item_hover.bg = to_bamboo_color(palette.hover);
                item_row.hover_style(item_hover);

                Element item_left = div().flex().items_center().gap(8.0f).grow(1.0f).basis(px(0.0f));
                Element key_text = ui_label(
                    bib_entry.cite_key,
                    11.0f,
                    to_bamboo_color(palette.source.ink),
                    FontWeight::SemiBold);
                key_text.font_family("monospace");
                key_text.shrink(0.0f);
                item_left.child(key_text);

                std::string summary;
                if (bib_entry.author.has_value() && !bib_entry.author->empty()) {
                    summary = *bib_entry.author;
                }
                if (bib_entry.title.has_value() && !bib_entry.title->empty()) {
                    if (!summary.empty()) {
                        summary += " \xE2\x80\x94 ";
                    }
                    summary += TextUtils::collapse_and_truncate_utf8(
                        *bib_entry.title, kLatexLayoutConfig.max_bib_title_chars);
                }
                if (!summary.empty()) {
                    item_left.child(text(summary)
                                        .text_size(11.0f)
                                        .text_color(to_bamboo_color(palette.text_2))
                                        .text_wrap(TextWrap::Wrap)
                                        .grow(1.0f)
                                        .basis(px(0.0f)));
                }
                item_row.child(item_left);

                if (bib_entry.year.has_value() && !bib_entry.year->empty()) {
                    item_row.child(ui_label(
                        *bib_entry.year, 10.0f, to_bamboo_color(palette.text_3)));
                }

                const std::string cite_key = bib_entry.cite_key;
                item_row.on_click([&ui, latex_controller, cite_key, strip_key]() {
                    if (latex_controller->insert_cite_key(cite_key)) {
                        ui.state().set_string(
                            kLatexLayoutConfig.editor_reload_epoch_key,
                            std::to_string(latex_controller->source_revision()));
                        ui.state().set_string(
                            kLatexLayoutConfig.diagnostics_notice_key,
                            "Inserted \\cite{" + cite_key + "}");
                        ui.state().set_bool(strip_key, false);
                        ui.request_repaint();
                    }
                });
                results_box.child(item_row);
            }
        }
    } else {
        const auto matches =
            latex_controller->filter_labels(query, kLatexLayoutConfig.max_autocomplete_results);
        if (matches.empty()) {
            results_box.child(ui_label(
                "No matching \\label{...} markers found.",
                11.0f,
                to_bamboo_color(palette.text_3)));
        } else {
            for (const LatexLabelEntry& label_entry : matches) {
                Element item_row = div()
                                       .flex()
                                       .items_center()
                                       .justify_between()
                                       .gap(10.0f)
                                       .full_width()
                                       .px(8.0f)
                                       .py(4.0f)
                                       .rounded(metrics::kRadiusSm)
                                       .bg(to_bamboo_color(palette.elevated))
                                       .border(1.0f, to_bamboo_color(palette.border_soft))
                                       .cursor(Cursor::Hand)
                                       .shrink(0.0f);
                Style item_hover = item_row.style();
                item_hover.bg = to_bamboo_color(palette.hover);
                item_row.hover_style(item_hover);

                Element item_left = div().flex().items_center().gap(8.0f).grow(1.0f).basis(px(0.0f));
                Element label_text = ui_label(
                    label_entry.label,
                    11.0f,
                    to_bamboo_color(palette.accent),
                    FontWeight::SemiBold);
                label_text.font_family("monospace");
                label_text.shrink(0.0f);
                item_left.child(label_text);

                if (label_entry.context_title.has_value() && !label_entry.context_title->empty()) {
                    item_left.child(text(*label_entry.context_title)
                                        .text_size(11.0f)
                                        .text_color(to_bamboo_color(palette.text_2))
                                        .text_wrap(TextWrap::Wrap)
                                        .grow(1.0f)
                                        .basis(px(0.0f)));
                }
                item_row.child(item_left);

                Element line_text = ui_label(
                    "L" + std::to_string(label_entry.line_number),
                    10.0f,
                    to_bamboo_color(palette.text_3));
                line_text.font_family("monospace");
                line_text.shrink(0.0f);
                item_row.child(line_text);

                const std::string label_key = label_entry.label;
                item_row.on_click([&ui, latex_controller, label_key, strip_key]() {
                    if (latex_controller->insert_ref_label(label_key)) {
                        ui.state().set_string(
                            kLatexLayoutConfig.editor_reload_epoch_key,
                            std::to_string(latex_controller->source_revision()));
                        ui.state().set_string(
                            kLatexLayoutConfig.diagnostics_notice_key,
                            "Inserted \\ref{" + label_key + "}");
                        ui.state().set_bool(strip_key, false);
                        ui.request_repaint();
                    }
                });
                results_box.child(item_row);
            }
        }
    }

    strip.child(results_box);
    return strip;
}

bamboo::Element LatexView::render_syntax_preview(
    bamboo::Ui& ui,
    const std::shared_ptr<LatexController>& latex_controller,
    const std::string& source_text,
    const std::string& focused_line_str,
    const Palette& palette) const {
    using namespace bamboo;
    (void)ui;

    ScrollOptions preview_scroll;
    preview_scroll.enabled = true;
    preview_scroll.axis = ScrollAxis::Vertical;
    preview_scroll.mode = ScrollbarMode::Auto;

    Element scroll_area = div()
                              .flex_col()
                              .grow(1.0f)
                              .basis(px(0.0f))
                              .full_width()
                              .px(10.0f)
                              .py(10.0f)
                              .gap(2.0f)
                              .bg(to_bamboo_color(palette.bg))
                              .scroll_enabled(true)
                              .scroll_options(preview_scroll)
                              .scroll_key(kLatexLayoutConfig.preview_scroll_key);

    if (source_text.empty()) {
        scroll_area.child(ui_label(
            "Nothing to preview.", 12.5f, to_bamboo_color(palette.text_3)));
        return scroll_area;
    }

    std::size_t focused_line = 0;
    if (!focused_line_str.empty()) {
        try {
            focused_line = static_cast<std::size_t>(std::stoull(focused_line_str));
        } catch (...) {
            focused_line = 0;
        }
    }

    const std::string_view source_view(source_text);
    std::size_t line_start = 0;
    std::size_t line_number = 1;

    while (line_start <= source_view.size()) {
        const std::size_t newline_offset = source_view.find('\n', line_start);
        const std::size_t line_end =
            (newline_offset == std::string_view::npos) ? source_view.size() : newline_offset;
        const std::string_view line_slice = source_view.substr(line_start, line_end - line_start);

        // Uses LatexController's cached per-line tokens (zero per-frame re-tokenization).
        const std::vector<LatexSyntaxToken> cached_tokens =
            latex_controller->tokenized_line(line_number);
        const bool is_focused = (focused_line > 0 && focused_line == line_number);

        Element line_row = div()
                               .flex()
                               .items_start()
                               .gap(12.0f)
                               .full_width()
                               .px(6.0f)
                               .py(1.5f)
                               .rounded(metrics::kRadiusSm)
                               .bg(to_bamboo_color(is_focused ? palette.accent_surface() : palette.bg))
                               .shrink(0.0f);

        Element gutter = ui_label(
            std::to_string(line_number),
            12.0f,
            to_bamboo_color(is_focused ? palette.accent : palette.text_3),
            is_focused ? FontWeight::SemiBold : FontWeight::Regular);
        gutter.w(px(kLatexLayoutConfig.preview_line_number_width))
            .text_align(TextAlign::End)
            .font_family("monospace")
            .shrink(0.0f);
        line_row.child(gutter);

        Element code_text = text(std::string(line_slice.empty() ? " " : line_slice))
                                .text_size(kLatexLayoutConfig.editor_font_size)
                                .leading(1.45f)
                                .font_family("monospace")
                                .text_wrap(TextWrap::Wrap)
                                .text_runs(build_syntax_line_runs(line_slice, cached_tokens, palette))
                                .grow(1.0f)
                                .basis(px(0.0f));
        line_row.child(code_text);
        scroll_area.child(line_row);

        if (newline_offset == std::string_view::npos) {
            break;
        }
        line_start = newline_offset + 1;
        ++line_number;
    }

    return scroll_area;
}

bamboo::Element LatexView::render_diagnostics_bar(
    bamboo::Ui& ui,
    const std::shared_ptr<LatexController>& latex_controller,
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

    std::size_t error_count = 0;
    std::size_t warning_count = 0;
    for (const LatexDiagnostic& diagnostic : workspace_snapshot.diagnostics) {
        if (diagnostic.severity == LatexDiagnosticSeverity::Error) {
            ++error_count;
        } else {
            ++warning_count;
        }
    }

    const bool has_diagnostics = !workspace_snapshot.diagnostics.empty();
    const bool drawer_open =
        ui.state().get_bool(kLatexLayoutConfig.show_diagnostics_drawer_key, has_diagnostics);

    Element wrapper = div().flex_col().full_width().shrink(0.0f);

    if (drawer_open && has_diagnostics) {
        ScrollOptions drawer_scroll;
        drawer_scroll.enabled = true;
        drawer_scroll.axis = ScrollAxis::Vertical;
        drawer_scroll.mode = ScrollbarMode::Auto;

        Element drawer = div()
                             .flex_col()
                             .gap(4.0f)
                             .full_width()
                             .max_h(px(kLatexLayoutConfig.diagnostics_drawer_max_height))
                             .px(kLatexLayoutConfig.toolbar_padding_x)
                             .py(8.0f)
                             .bg(to_bamboo_color(palette.sidebar))
                             .scroll_enabled(true)
                             .scroll_options(drawer_scroll)
                             .scroll_key(kLatexLayoutConfig.diagnostics_scroll_key);

        for (const LatexDiagnostic& diagnostic : workspace_snapshot.diagnostics) {
            const bool is_error = diagnostic.severity == LatexDiagnosticSeverity::Error;
            const RgbHex severity_color = is_error ? palette.danger : palette.status_warning;
            const RgbHex row_bg = is_error ? palette.danger_surface : palette.warning_surface();
            const RgbHex row_border = is_error ? palette.danger_border : palette.warning_border();

            Element row = div()
                              .flex()
                              .items_center()
                              .justify_between()
                              .gap(10.0f)
                              .full_width()
                              .px(10.0f)
                              .py(5.0f)
                              .rounded(metrics::kRadiusSm)
                              .bg(to_bamboo_color(row_bg))
                              .border(1.0f, to_bamboo_color(row_border))
                              .cursor(Cursor::Hand)
                              .shrink(0.0f);

            Element row_left = div().flex().items_center().gap(8.0f).grow(1.0f).basis(px(0.0f));
            row_left.child(ui_label(
                is_error ? "ERROR" : "WARN",
                9.5f,
                to_bamboo_color(severity_color),
                FontWeight::SemiBold));
            row_left.child(text(diagnostic.message)
                               .text_size(11.5f)
                               .text_color(to_bamboo_color(palette.text))
                               .text_wrap(TextWrap::Wrap)
                               .grow(1.0f)
                               .basis(px(0.0f)));
            row.child(row_left);

            std::string location_label;
            if (diagnostic.file.has_value() && !diagnostic.file->empty()) {
                location_label = *diagnostic.file;
            }
            if (diagnostic.line.has_value()) {
                if (!location_label.empty()) {
                    location_label.push_back(':');
                }
                location_label += std::to_string(*diagnostic.line);
            }
            if (!location_label.empty()) {
                Element loc_text = ui_label(
                    location_label,
                    10.5f,
                    to_bamboo_color(palette.text_2),
                    FontWeight::Medium);
                loc_text.font_family("monospace");
                loc_text.shrink(0.0f);
                row.child(loc_text);
            }

            const std::optional<std::string> target_file = diagnostic.file;
            const std::optional<std::size_t> target_line = diagnostic.line;
            row.on_click([&ui, latex_controller, target_file, target_line, location_label]() {
                if (target_file.has_value() && !target_file->empty()) {
                    if (latex_controller->open_tex_file(*target_file)) {
                        ui.state().set_string(
                            kLatexLayoutConfig.editor_reload_epoch_key,
                            std::to_string(latex_controller->source_revision()));
                    }
                }
                if (target_line.has_value()) {
                    ui.state().set_string(
                        kLatexLayoutConfig.focused_line_key,
                        std::to_string(*target_line));
                } else {
                    ui.state().set_string(kLatexLayoutConfig.focused_line_key, "");
                }
                if (!location_label.empty()) {
                    ui.state().set_string(
                        kLatexLayoutConfig.diagnostics_notice_key,
                        "Focused diagnostic at " + location_label);
                }
                ui.request_repaint();
            });
            drawer.child(row);
        }

        wrapper.child(drawer);
        wrapper.child(
            div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
    }

    RgbHex bar_background = palette.elevated;
    RgbHex status_dot_color = palette.status_completed;
    RgbHex message_color = palette.text_2;
    std::string status_text;

    if (workspace_snapshot.is_compiling) {
        status_dot_color = palette.status_running;
        message_color = palette.text;
        status_text = "Compiling LaTeX project...";
    } else if (has_error) {
        bar_background = palette.danger_surface;
        status_dot_color = palette.danger;
        message_color = palette.danger;
        status_text = *workspace_snapshot.error_message;
    } else if (!diagnostics_notice.empty()) {
        status_dot_color = palette.status_running;
        message_color = palette.text;
        status_text = diagnostics_notice;
    } else if (workspace_snapshot.last_build_ok.has_value() && *workspace_snapshot.last_build_ok) {
        status_dot_color = palette.status_completed;
        message_color = palette.text;
        status_text = "Build succeeded";
        if (workspace_snapshot.last_pdf_path.has_value()) {
            status_text += "  •  " + workspace_snapshot.last_pdf_path->filename().string();
        }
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

    Element right_controls = div().flex().items_center().gap(8.0f).shrink(0.0f);
    if (has_diagnostics) {
        const std::string summary_label =
            std::to_string(error_count) + (error_count == 1 ? " error" : " errors") +
            "  •  " + std::to_string(warning_count) +
            (warning_count == 1 ? " warning" : " warnings") +
            (drawer_open ? "  v" : "  ^");
        Element toggle_button = build_latex_button(
            summary_label, palette, false, false, kLatexLayoutConfig.compact_button_height);
        toggle_button.on_click([&ui, drawer_open]() {
            ui.state().set_bool(kLatexLayoutConfig.show_diagnostics_drawer_key, !drawer_open);
            ui.request_repaint();
        });
        right_controls.child(toggle_button);
    }

    if (!has_error && !diagnostics_notice.empty()) {
        Element clear_button = build_latex_button(
            "Clear", palette, false, false, kLatexLayoutConfig.compact_button_height);
        clear_button.on_click([&ui]() {
            ui.state().set_string(kLatexLayoutConfig.diagnostics_notice_key, "");
            ui.state().set_string(kLatexLayoutConfig.focused_line_key, "");
            ui.request_repaint();
        });
        right_controls.child(clear_button);
    }
    diagnostics_bar.child(right_controls);
    wrapper.child(diagnostics_bar);

    return wrapper;
}

}  // namespace cowriter::ui
