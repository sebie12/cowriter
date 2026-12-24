//! The project sidebar (`components/Sidebar.tsx`): the brand, the project
//! switcher and its menu, the tabs with live status, the chat model, and
//! Settings, Help and the collapse toggle. Collapsed it is a 56px icon rail.

use gpui_kit::component::input::Input;
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, Context, Div, ElementId, FontWeight, InteractiveElement, IntoElement, MouseButton, ParentElement,
    SharedString, Stateful, StatefulInteractiveElement, Styled, Window, anchored, deferred, div, px,
};

use crate::app::{CowriterApp, SidebarMode};
use crate::format::{MOD_KEY, display_path};
use crate::project_fs::{EntryKind, FileTreeNode};
use crate::theme::{Palette, PaletteExt, RADIUS_MD, RADIUS_SM, SIDEBAR_RAIL_WIDTH, SIDEBAR_WIDTH, WORDMARK_FONT};
use crate::ui::FocusRing as _;
use crate::ui::window_frame::on_drag_press;
use crate::ui::{StatusTone, Tip, fade, icon, mix, r, shortcut, status_glyph};
use crate::views::instructions::ConfirmKind;
use crate::views::project_views::{ProjectView, TabTone};

const RECENT_LIMIT: usize = 6;

impl CowriterApp {
    pub fn render_sidebar(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let collapsed = self.sidebar_collapsed(window);
        let palette = *cx.palette();
        let Some(project) = self.selected_project().cloned() else { return div().into_any_element() };
        let icon_size = if collapsed { 18. } else { 16. };
        let path = project.path.as_deref().map(display_path);

        // Brand: returns to all projects.
        let brand = div()
            .h(r(48.))
            .flex_none()
            .flex()
            .items_center()
            .px(r(8.))
            .when(collapsed, |this| this.justify_center())
            .on_mouse_down(MouseButton::Left, on_drag_press)
            .child(
                div()
                    .id("sidebar-brand")
                    .h(r(38.))
                    .flex()
                    .items_center()
                    .gap(r(7.))
                    .rounded(r(RADIUS_MD))
                    .when(collapsed, |this| this.w(r(38.)).justify_center())
                    .when(!collapsed, |this| this.pl(r(6.)).pr(r(10.)))
                    .cursor_pointer()
                    .hover(move |style| style.bg(palette.hover))
                    .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                    .tooltip(Tip::text("All projects").build())
                    .focus_ring()
                    .on_click(cx.listener(|this, _, _, cx| this.show_all_projects(cx)))
                    .child(icon("quill-mark").size(if collapsed { 26. } else { 22. }).color(palette.accent))
                    .when(!collapsed, |this| {
                        this.child(
                            div()
                                .font_family(WORDMARK_FONT)
                                .text_size(r(24.))
                                .line_height(r(24.))
                                .text_color(palette.wordmark)
                                .truncate()
                                .child("Cowriter"),
                        )
                    }),
            );

        // The project switcher, with its menu.
        let switcher_open = self.sidebar.switcher_open;
        let mut switcher = div()
            .id("project-switcher")
            .relative()
            .flex()
            .items_center()
            .rounded(r(RADIUS_MD))
            .cursor_pointer()
            .text_color(if collapsed { palette.text_2 } else { palette.text_3 })
            .when(switcher_open, |this| {
                this.bg(palette.hover)
                    .text_color(palette.text)
                    .child(menu_bounds_probe(self.menu_trigger_bounds.clone()))
            })
            .hover(move |style| style.bg(palette.hover).text_color(palette.text))
            .focus_ring()
            .on_click(cx.listener(|this, _, _, cx| {
                this.sidebar.switcher_open = !this.sidebar.switcher_open;
                this.sidebar.help_open = false;
                cx.notify();
            }));
        if !switcher_open {
            let tip = if collapsed {
                let tip = Tip::default().title(project.title.clone());
                if project.path_missing {
                    tip.warning("Folder not found")
                } else {
                    match &path {
                        Some(path) => Tip::text(path.clone()).title(project.title.clone()),
                        None => tip,
                    }
                }
            } else {
                Tip::text("Switch project")
            };
            switcher = switcher.tooltip(tip.build());
        }
        let switcher = if collapsed {
            switcher.size(r(38.)).justify_center().child(
                div()
                    .relative()
                    .child(icon("projects").size(18.))
                    .when(project.path_missing, |this| this.child(status_dot(palette.status_warning, &palette))),
            )
        } else {
            switcher
                .w_full()
                .h(r(48.))
                .gap(r(8.))
                .pl(r(10.))
                .pr(r(8.))
                .child(
                    div()
                        .min_w_0()
                        .flex_1()
                        .flex()
                        .flex_col()
                        .gap(r(2.))
                        .child(
                            div()
                                .text_color(palette.text)
                                .text_size(r(13.5))
                                .font_weight(FontWeight::SEMIBOLD)
                                .line_height(r(17.5))
                                .truncate()
                                .child(project.title.clone()),
                        )
                        .when(project.path_missing, |this| {
                            this.child(
                                div()
                                    .flex()
                                    .items_center()
                                    .gap(r(5.))
                                    .text_color(palette.status_warning)
                                    .text_size(r(12.))
                                    .child(status_glyph(StatusTone::Warning, 13., palette.status_warning))
                                    .child("Folder not found"),
                            )
                        })
                        .when_some(path.clone().filter(|_| !project.path_missing), |this, path| {
                            this.child(div().text_color(palette.text_3).text_size(r(12.)).truncate().child(path))
                        }),
                )
                .child(icon("chevron-up-down").size(14.))
        };
        let switcher_menu = switcher_open.then(|| self.render_switcher_menu(collapsed, path.clone(), cx));
        let project_row = div()
            .h(r(60.))
            .flex_none()
            .flex()
            .items_center()
            .px(r(8.))
            .border_b_1()
            .border_color(palette.border_soft)
            .when(collapsed, |this| this.justify_center())
            .child(div().relative().when(!collapsed, |this| this.w_full()).child(switcher).children(switcher_menu));

        let is_latex = self.sidebar.is_latex_project;
        let show_files = is_latex && self.sidebar.mode == SidebarMode::Files && !collapsed;
        let mode_selector = is_latex.then(|| self.render_sidebar_mode_selector(collapsed, &palette, cx));
        let main_area = if show_files {
            self.render_file_tree(&palette, cx)
        } else {
            div()
                .id("sidebar-tabs")
                .flex_1()
                .min_h_0()
                .overflow_y_scroll()
                .child(
                    div()
                        .flex()
                        .flex_col()
                        .gap(r(2.))
                        .py(r(10.))
                        .px(r(8.))
                        .when(collapsed, |this| this.items_center())
                        .children(ProjectView::ALL.map(|view| self.render_tab(view, collapsed, icon_size, cx))),
                )
                .into_any_element()
        };

        let foot = self.render_sidebar_foot(collapsed, icon_size, cx);

        // The width eases between rail and full width (`transition: width 160ms`); the content switches at once.
        let (from, to) =
            if collapsed { (SIDEBAR_WIDTH, SIDEBAR_RAIL_WIDTH) } else { (SIDEBAR_RAIL_WIDTH, SIDEBAR_WIDTH) };
        let progress = self
            .sidebar
            .toggled
            .filter(|_| !cx.reduce_motion())
            .map(|at| at.elapsed().as_secs_f32() / 0.16)
            .filter(|t| *t < 1.);
        if progress.is_some() {
            window.request_animation_frame();
        }
        let width = progress.map_or(to, |t| from + (to - from) * crate::motion::EASE_OUT_QUICK.at(t));

        div()
            .relative()
            .h_full()
            .w(r(width))
            .when(progress.is_some(), |this| this.overflow_hidden())
            .flex_none()
            .flex()
            .flex_col()
            .border_r_1()
            .border_color(palette.border_soft)
            .bg(palette.sidebar)
            .child(brand)
            .child(project_row)
            .children(mode_selector)
            .child(main_area)
            .child(foot)
            .into_any_element()
    }

    fn render_sidebar_mode_selector(&self, collapsed: bool, palette: &Palette, cx: &mut Context<Self>) -> AnyElement {
        let palette = *palette;
        if collapsed {
            return div()
                .flex_none()
                .flex()
                .justify_center()
                .pt(r(8.))
                .child(
                    div()
                        .id("sidebar-files-rail")
                        .size(r(38.))
                        .flex()
                        .items_center()
                        .justify_center()
                        .rounded(r(RADIUS_MD))
                        .cursor_pointer()
                        .text_color(if self.sidebar.mode == SidebarMode::Files {
                            palette.accent
                        } else {
                            palette.text_2
                        })
                        .hover(move |s| s.bg(palette.hover).text_color(palette.text))
                        .tooltip(Tip::text("Project files").build())
                        .focus_ring()
                        .on_click(cx.listener(|this, _, window, cx| {
                            this.sidebar.mode = SidebarMode::Files;
                            this.toggle_sidebar(window, cx);
                        }))
                        .child(icon("folder").size(18.)),
                )
                .into_any_element();
        }
        let segment = |id: &'static str, label: &'static str, mode: SidebarMode| {
            let active = self.sidebar.mode == mode;
            div()
                .id(id)
                .flex_1()
                .h(r(26.))
                .flex()
                .items_center()
                .justify_center()
                .rounded(r(RADIUS_SM))
                .text_size(r(12.))
                .font_weight(if active { FontWeight::SEMIBOLD } else { FontWeight::MEDIUM })
                .cursor_pointer()
                .map(|this| {
                    if active {
                        this.bg(palette.elevated).border_1().border_color(palette.border_soft).text_color(palette.text)
                    } else {
                        this.text_color(palette.text_2).hover(move |s| s.text_color(palette.text))
                    }
                })
                .focus_ring()
                .on_click(cx.listener(move |this, _, _, cx| {
                    if this.sidebar.mode != mode {
                        this.sidebar.mode = mode;
                        this.sidebar.creating = None;
                        cx.notify();
                    }
                }))
                .child(label)
        };
        div()
            .flex_none()
            .px(r(8.))
            .pt(r(8.))
            .pb(r(2.))
            .child(
                div()
                    .w_full()
                    .p(r(2.))
                    .flex()
                    .gap(r(2.))
                    .rounded(r(RADIUS_MD))
                    .border_1()
                    .border_color(palette.border_soft)
                    .bg(palette.bg)
                    .child(segment("sidebar-mode-tabs", "Tabs", SidebarMode::Tabs))
                    .child(segment("sidebar-mode-files", "Files", SidebarMode::Files)),
            )
            .into_any_element()
    }

    fn render_file_tree(&self, palette: &Palette, cx: &mut Context<Self>) -> AnyElement {
        let palette = *palette;
        let action_btn = |id: &'static str, glyph: &'static str, tip: &'static str| {
            div()
                .id(id)
                .size(r(24.))
                .flex()
                .items_center()
                .justify_center()
                .rounded(r(RADIUS_SM))
                .text_color(palette.text_3)
                .cursor_pointer()
                .hover(move |s| s.bg(palette.hover).text_color(palette.text))
                .tooltip(Tip::text(tip).build())
                .focus_ring()
                .child(icon(glyph).size(14.))
        };
        let header = div()
            .flex_none()
            .flex()
            .items_center()
            .justify_between()
            .px(r(12.))
            .pt(r(10.))
            .pb(r(6.))
            .child(div().text_size(r(10.5)).font_weight(FontWeight::BOLD).text_color(palette.text_3).child("FILES"))
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(r(2.))
                    .child(action_btn("tree-new-file", "plus", "New file").on_click(cx.listener(
                        |this, _, window, cx| this.start_sidebar_create(EntryKind::File, String::new(), window, cx),
                    )))
                    .child(action_btn("tree-new-folder", "folder-plus", "New folder").on_click(cx.listener(
                        |this, _, window, cx| {
                            this.start_sidebar_create(EntryKind::Directory, String::new(), window, cx)
                        },
                    )))
                    .child(
                        action_btn("tree-refresh", "refresh", "Refresh files")
                            .on_click(cx.listener(|this, _, _, cx| this.refresh_project_files(cx))),
                    ),
            );
        let create_row = self.sidebar.creating.as_ref().map(|creating| {
            let glyph = if creating.kind == EntryKind::Directory { "folder" } else { "file" };
            div()
                .px(r(8.))
                .pb(r(6.))
                .flex()
                .items_center()
                .gap(r(6.))
                .child(icon(glyph).size(14.).color(palette.text_3))
                .child(div().flex_1().min_w_0().child(Input::new(&creating.input).text_size(r(12.))))
        });
        let active_file = self.active_latex_file().map(str::to_owned);
        let dirty_file = self.dirty_latex_file().map(str::to_owned);
        let mut rows = Vec::new();
        self.collect_tree_rows(
            &self.sidebar.file_tree,
            0,
            active_file.as_deref(),
            dirty_file.as_deref(),
            &palette,
            cx,
            &mut rows,
        );
        let body = if let Some(error) = &self.sidebar.file_tree_error {
            div()
                .px(r(12.))
                .py(r(8.))
                .text_size(r(12.))
                .text_color(palette.danger)
                .child(error.clone())
                .into_any_element()
        } else if rows.is_empty() {
            div()
                .px(r(12.))
                .py(r(12.))
                .text_size(r(12.))
                .text_color(palette.text_3)
                .child("No files found.")
                .into_any_element()
        } else {
            div().flex().flex_col().gap(r(1.)).px(r(6.)).pb(r(12.)).children(rows).into_any_element()
        };
        div()
            .flex_1()
            .min_h_0()
            .flex()
            .flex_col()
            .child(header)
            .children(create_row)
            .child(div().id("sidebar-file-tree").flex_1().min_h_0().overflow_y_scroll().child(body))
            .into_any_element()
    }

    #[allow(clippy::too_many_arguments)]
    fn collect_tree_rows(
        &self,
        nodes: &[FileTreeNode],
        depth: usize,
        active_file: Option<&str>,
        dirty_file: Option<&str>,
        palette: &Palette,
        cx: &mut Context<Self>,
        out: &mut Vec<AnyElement>,
    ) {
        let palette = *palette;
        for node in nodes {
            let rel = node.relative_path.clone();
            let indent = (depth as f32) * 14. + 8.;
            if node.kind == EntryKind::Directory {
                let expanded = self.sidebar.expanded_dirs.contains(&rel);
                let rel_toggle = rel.clone();
                let rel_del = rel.clone();
                let row = div()
                    .id(ElementId::Name(format!("tree-dir-{rel}").into()))
                    .group("tree-row")
                    .w_full()
                    .h(r(28.))
                    .pl(r(indent))
                    .pr(r(6.))
                    .flex()
                    .items_center()
                    .gap(r(5.))
                    .rounded(r(RADIUS_SM))
                    .text_size(r(12.5))
                    .text_color(palette.text_2)
                    .cursor_pointer()
                    .hover(move |s| s.bg(palette.hover).text_color(palette.text))
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| {
                        if !this.sidebar.expanded_dirs.remove(&rel_toggle) {
                            this.sidebar.expanded_dirs.insert(rel_toggle.clone());
                        }
                        cx.notify();
                    }))
                    .child(
                        icon(if expanded { "chevron-down" } else { "chevron-right" }).size(12.).color(palette.text_3),
                    )
                    .child(icon("folder").size(14.).color(palette.text_3))
                    .child(div().flex_1().min_w_0().truncate().child(node.name.clone()))
                    .child(
                        div()
                            .id(ElementId::Name(format!("tree-del-{rel}").into()))
                            .size(r(20.))
                            .flex_none()
                            .flex()
                            .items_center()
                            .justify_center()
                            .rounded(r(RADIUS_SM))
                            .opacity(0.)
                            .group_hover("tree-row", |s| s.opacity(1.))
                            .text_color(palette.text_3)
                            .hover(move |s| s.bg(palette.active).text_color(palette.danger))
                            .on_click(cx.listener(move |this, _, _, cx| {
                                cx.stop_propagation();
                                this.confirm = Some(ConfirmKind::DeleteProjectFile(rel_del.clone()));
                                cx.notify();
                            }))
                            .child(icon("close").size(12.)),
                    );
                out.push(row.into_any_element());
                if expanded {
                    self.collect_tree_rows(&node.children, depth + 1, active_file, dirty_file, &palette, cx, out);
                }
            } else {
                let active = active_file == Some(rel.as_str());
                let dirty = dirty_file == Some(rel.as_str());
                let is_tex = crate::project_fs::is_tex_file(&rel);
                let rel_open = rel.clone();
                let rel_del = rel.clone();
                let row = div()
                    .id(ElementId::Name(format!("tree-file-{rel}").into()))
                    .group("tree-row")
                    .w_full()
                    .h(r(28.))
                    .pl(r(indent + 16.))
                    .pr(r(6.))
                    .flex()
                    .items_center()
                    .gap(r(6.))
                    .rounded(r(RADIUS_SM))
                    .text_size(r(12.5))
                    .cursor_pointer()
                    .map(|this| {
                        if active {
                            this.bg(mix(palette.accent, palette.sidebar, 0.13))
                                .border_1()
                                .border_color(fade(palette.accent, 0.34))
                                .text_color(palette.text)
                                .font_weight(FontWeight::MEDIUM)
                        } else {
                            this.text_color(palette.text_2).hover(move |s| s.bg(palette.hover).text_color(palette.text))
                        }
                    })
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, window, cx| {
                        this.active_view = ProjectView::Work;
                        this.open_latex_file(rel_open.clone(), window, cx);
                    }))
                    .child(icon("file").size(13.).color(if is_tex { palette.accent } else { palette.text_3 }))
                    .child(div().flex_1().min_w_0().truncate().child(node.name.clone()))
                    .when(dirty, |this| {
                        this.child(div().size(r(7.)).flex_none().rounded_full().bg(palette.status_warning))
                    })
                    .child(
                        div()
                            .id(ElementId::Name(format!("tree-del-{rel}").into()))
                            .size(r(20.))
                            .flex_none()
                            .flex()
                            .items_center()
                            .justify_center()
                            .rounded(r(RADIUS_SM))
                            .opacity(0.)
                            .group_hover("tree-row", |s| s.opacity(1.))
                            .text_color(palette.text_3)
                            .hover(move |s| s.bg(palette.active).text_color(palette.danger))
                            .on_click(cx.listener(move |this, _, _, cx| {
                                cx.stop_propagation();
                                this.confirm = Some(ConfirmKind::DeleteProjectFile(rel_del.clone()));
                                cx.notify();
                            }))
                            .child(icon("close").size(12.)),
                    );
                out.push(row.into_any_element());
            }
        }
    }

    fn render_tab(&self, view: ProjectView, collapsed: bool, icon_size: f32, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let active = self.active_view == view;
        let status = self.tab_status(view);
        let name = match &status {
            Some(status) => format!("{}, {}", view.label(), status.label),
            None => view.label().to_owned(),
        };
        let number = view.number().to_string();
        let tip =
            Tip::text(view.description()).maybe_title(collapsed.then_some(name)).keys(&[MOD_KEY, number.as_str()]);
        let tone_color = |tone: TabTone| match tone {
            TabTone::Running => palette.status_running,
            TabTone::Failed => palette.status_failed,
            TabTone::Unsaved => palette.status_warning,
        };

        let glyph = div()
            .relative()
            .flex_none()
            .text_color(if active { palette.accent } else { palette.text_2 })
            .child(icon(view.icon()).size(icon_size))
            .when_some(status.as_ref().filter(|_| collapsed), |this, status| {
                this.child(status_dot(tone_color(status.tone), &palette))
            });

        div()
            .id(ElementId::Name(format!("tab-{}", view.label()).into()))
            .flex()
            .items_center()
            .rounded(r(RADIUS_MD))
            .text_size(r(13.5))
            .cursor_pointer()
            .map(|this| {
                if collapsed {
                    this.size(r(38.)).justify_center()
                } else {
                    this.w_full().h(r(34.)).gap(r(10.)).px(r(10.))
                }
            })
            .map(|this| {
                if active {
                    this.bg(mix(palette.accent, palette.sidebar, 0.13))
                        .border_1()
                        .border_color(fade(palette.accent, 0.34))
                        .text_color(palette.text)
                        .font_weight(FontWeight::SEMIBOLD)
                } else {
                    this.text_color(palette.text_2).hover(move |style| style.bg(palette.hover).text_color(palette.text))
                }
            })
            .tooltip(tip.build())
            .focus_ring()
            .on_click(cx.listener(move |this, _, _, cx| this.select_view(view, cx)))
            .child(glyph)
            .when(!collapsed, |this| {
                this.child(div().min_w_0().flex_1().truncate().child(view.label())).when_some(status, |this, status| {
                    let color = tone_color(status.tone);
                    this.child(
                        div()
                            .flex_none()
                            .flex()
                            .items_center()
                            .gap(r(4.))
                            .text_color(color)
                            .text_size(r(12.))
                            .font_weight(FontWeight::MEDIUM)
                            .child(match status.tone {
                                TabTone::Unsaved => {
                                    div().size(r(8.)).m(r(3.)).rounded_full().bg(color).into_any_element()
                                }
                                TabTone::Running => status_glyph(StatusTone::Running, 14., color),
                                TabTone::Failed => status_glyph(StatusTone::Failed, 14., color),
                            })
                            .children(status.count.map(|count| count.to_string())),
                    )
                })
            })
            .into_any_element()
    }

    fn render_sidebar_foot(&self, collapsed: bool, icon_size: f32, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let model = self.model_summary();
        let (glyph, where_) = match &model {
            Some(model) if model.no_tools => ("warning", "Can't use tools: choose another"),
            Some(model) if model.local => ("local", "On this computer"),
            Some(_) => ("cloud", "Online service"),
            None => ("local", "Choose a chat model"),
        };
        let warn = model.as_ref().is_some_and(|model| model.no_tools);
        let model_tip = match &model {
            Some(model) => {
                Tip::text(format!("{} · {where_}", model.id)).maybe_title(collapsed.then(|| model.name.clone()))
            }
            None => Tip::text("Choose a chat model").maybe_title(collapsed.then_some("No chat model chosen")),
        };
        let model_button = button("sidebar-model", collapsed, &palette)
            .min_h(r(if collapsed { 38. } else { 44. }))
            .when(!collapsed, |this| this.w_full().py(r(4.)))
            .tooltip(model_tip.build())
            .focus_ring()
            .on_click(cx.listener(|this, _, _, cx| this.open_settings(cx)))
            .child(icon(glyph).size(icon_size).color(if warn { palette.status_warning } else { palette.text_2 }))
            .when(!collapsed, |this| {
                this.child(
                    div()
                        .min_w_0()
                        .flex()
                        .flex_col()
                        .gap(r(1.))
                        .child(
                            div()
                                .truncate()
                                .text_size(r(12.5))
                                .when_some(model.as_ref(), |this, model| {
                                    this.text_color(palette.text)
                                        .font_weight(FontWeight::MEDIUM)
                                        .child(model.name.clone())
                                })
                                .when(model.is_none(), |this| {
                                    this.text_color(palette.text_2).child("No chat model chosen")
                                }),
                        )
                        .child(
                            div()
                                .text_size(r(12.))
                                .text_color(if warn { palette.status_warning } else { palette.text_3 })
                                .child(where_),
                        ),
                )
            });

        let help_open = self.sidebar.help_open;
        let settings = button("sidebar-settings", collapsed, &palette)
            .h(r(if collapsed { 38. } else { 36. }))
            .when(!collapsed, |this| this.flex_1().min_w_0())
            .text_size(r(13.5))
            .tooltip(Tip::text("Settings").keys(&[MOD_KEY, ","]).build())
            .focus_ring()
            .on_click(cx.listener(|this, _, _, cx| this.open_settings(cx)))
            .child(icon("settings").size(icon_size))
            .when(!collapsed, |this| this.child("Settings"));
        let mut help = icon_button("sidebar-help", &palette)
            .relative()
            .when(help_open, |this| this.bg(palette.hover).child(menu_bounds_probe(self.menu_trigger_bounds.clone())))
            .focus_ring()
            .on_click(cx.listener(|this, _, _, cx| {
                this.sidebar.help_open = !this.sidebar.help_open;
                this.sidebar.switcher_open = false;
                cx.notify();
            }))
            .child(icon("help").size(icon_size));
        if !help_open {
            help = help.tooltip(Tip::text("Help & shortcuts").build());
        }
        let help_panel = help_open.then(|| self.render_help(cx));
        let toggle = icon_button("sidebar-toggle", &palette)
            .tooltip(
                Tip::text(if collapsed { "Expand sidebar" } else { "Collapse sidebar" }).keys(&[MOD_KEY, "\\"]).build(),
            )
            .focus_ring()
            .on_click(cx.listener(|this, _, window, cx| this.toggle_sidebar(window, cx)))
            .child(icon("panel").size(icon_size));

        div()
            .flex_none()
            .flex()
            .flex_col()
            .gap(r(4.))
            .p(r(8.))
            .border_t_1()
            .border_color(palette.border_soft)
            .when(collapsed, |this| this.items_center())
            .child(model_button)
            .child(
                div()
                    .flex()
                    .items_center()
                    .gap(r(2.))
                    .when(collapsed, |this| this.flex_col())
                    .child(settings)
                    .child(div().relative().child(help).children(help_panel))
                    .child(toggle),
            )
            .into_any_element()
    }

    fn render_switcher_menu(&self, collapsed: bool, path: Option<String>, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let Some(project) = self.selected_project() else { return div().into_any_element() };
        let recent: Vec<(String, String)> = self
            .projects
            .items
            .iter()
            .filter(|other| other.id != project.id)
            .take(RECENT_LIMIT)
            .map(|other| (other.id.clone(), other.title.clone()))
            .collect();

        let mut panel_body = menu_scroll_list("switcher-menu-scroll");
        if project.path_missing {
            panel_body = panel_body.child(
                div()
                    .flex()
                    .flex_col()
                    .gap(r(6.))
                    .p(r(8.))
                    .mb(r(4.))
                    .rounded(r(RADIUS_MD))
                    .bg(fade(palette.status_warning, 0.08))
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap(r(6.))
                            .text_color(palette.status_warning)
                            .font_weight(FontWeight::SEMIBOLD)
                            .child(status_glyph(StatusTone::Warning, 14., palette.status_warning))
                            .child("Folder not found"),
                    )
                    .when_some(path, |this, path| {
                        this.child(div().text_color(palette.text_3).text_size(r(12.)).truncate().child(path))
                    })
                    .child(
                        menu_item("locate-folder", &palette)
                            .focus_ring()
                            .on_click(cx.listener(|this, _, _, cx| this.locate_folder(cx)))
                            .child(icon("folder").size(15.))
                            .child("Locate folder…"),
                    ),
            );
        }
        panel_body = panel_body.child(menu_category("Recent projects", &palette));
        if recent.is_empty() {
            panel_body = panel_body.child(
                div().px(r(10.)).py(r(8.)).text_size(r(13.)).text_color(palette.text_3).child("No other projects yet"),
            );
        }
        for (id, title) in recent {
            panel_body = panel_body.child(
                menu_item(SharedString::from(format!("switch-{id}")), &palette)
                    .focus_ring()
                    .on_click(cx.listener(move |this, _, _, cx| this.select_project(id.clone(), cx)))
                    .child(div().truncate().child(title)),
            );
        }
        panel_body = panel_body
            .child(div().h_px().my(r(4.)).bg(palette.border_soft))
            .child(
                menu_item("all-projects", &palette)
                    .focus_ring()
                    .on_click(cx.listener(|this, _, _, cx| this.show_all_projects(cx)))
                    .child(icon("projects").size(15.))
                    .child("All projects"),
            )
            .child(
                menu_item("new-project", &palette)
                    .focus_ring()
                    .on_click(cx.listener(|this, _, window, cx| this.open_new_project(window, cx)))
                    .child(icon("folder-plus").size(15.))
                    .child("New project"),
            );

        let panel = menu_panel(&palette, &self.menu_focus)
            .w(r(276.))
            .max_h(r(320.))
            .child(menu_header("Switch project", &palette))
            .child(panel_body)
            .on_mouse_down_out(cx.listener(|this, event: &gpui_kit::MouseDownEvent, _, cx| {
                if this.menu_trigger_bounds.get().is_some_and(|b| point_in_bounds(event.position, b, 2.0)) {
                    return;
                }
                this.sidebar.switcher_open = false;
                cx.notify();
            }));
        // Below the switcher, or to the right of the rail.
        let anchor = div().absolute();
        let anchor = if collapsed { anchor.top_0().left(r(46.)) } else { anchor.top(r(52.)).left_0() };
        anchor
            .child(deferred(
                anchored().snap_to_window_with_margin(px(8.)).child(crate::motion::pop_in("switcher-in", panel)),
            ))
            .into_any_element()
    }

    fn render_help(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let heading = |text: &'static str| {
            div()
                .mt(r(6.))
                .mb(r(4.))
                .text_size(r(12.))
                .font_weight(FontWeight::SEMIBOLD)
                .text_color(palette.text_3)
                .child(text)
        };
        let key_row = |label: &'static str, keys: &[&str]| {
            div()
                .flex()
                .items_center()
                .justify_between()
                .gap(r(12.))
                .py(r(3.))
                .child(div().text_color(palette.text_2).child(label))
                .child(shortcut(keys, &palette))
        };
        let views = ProjectView::ALL.map(|view| {
            let number = view.number().to_string();
            div()
                .flex()
                .items_start()
                .gap(r(10.))
                .py(r(4.))
                .child(div().mt(r(2.)).text_color(palette.text_2).child(icon(view.icon()).size(15.)))
                .child(
                    div()
                        .flex_1()
                        .min_w_0()
                        .flex()
                        .flex_col()
                        .child(div().font_weight(FontWeight::SEMIBOLD).child(view.label()))
                        .child(div().text_color(palette.text_3).text_size(r(12.)).child(view.description())),
                )
                .child(shortcut(&[MOD_KEY, number.as_str()], &palette))
        });
        let panel = menu_panel(&palette, &self.menu_focus)
            .w(r(320.))
            .p(r(14.))
            .child(heading("Tabs"))
            .children(views)
            .child(heading("Shortcuts"))
            .child(key_row("Show or hide the sidebar", &[MOD_KEY, "\\"]))
            .child(key_row("Go to a tab", &[MOD_KEY, "1–5"]))
            .child(key_row("Start a new project", &[MOD_KEY, "N"]))
            .child(key_row("Open settings", &[MOD_KEY, ","]))
            .child(key_row("Zoom in, out, reset", &[MOD_KEY, "+ − 0"]))
            .child(
                div()
                    .id("help-close")
                    .mt(r(10.))
                    .h(r(32.))
                    .flex()
                    .items_center()
                    .justify_center()
                    .rounded(r(7.))
                    .border_1()
                    .border_color(palette.border)
                    .cursor_pointer()
                    .hover(move |style| style.bg(palette.hover))
                    .focus_ring()
                    .on_click(cx.listener(|this, _, _, cx| {
                        this.sidebar.help_open = false;
                        cx.notify();
                    }))
                    .child("Close"),
            )
            .on_mouse_down_out(cx.listener(|this, event: &gpui_kit::MouseDownEvent, _, cx| {
                if this.menu_trigger_bounds.get().is_some_and(|b| point_in_bounds(event.position, b, 2.0)) {
                    return;
                }
                this.sidebar.help_open = false;
                cx.notify();
            }));
        // To the right of the sidebar, its bottom at the button.
        div()
            .absolute()
            .bottom_0()
            .left(r(46.))
            .child(deferred(
                anchored()
                    .anchor(gpui_kit::Anchor::BottomLeft)
                    .snap_to_window_with_margin(px(8.))
                    .child(crate::motion::pop_in("help-in", panel)),
            ))
            .into_any_element()
    }
}

/// A sidebar button: full width with a label, or a 38px square in the rail.
fn button(id: &'static str, collapsed: bool, palette: &Palette) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .flex()
        .items_center()
        .rounded(r(RADIUS_MD))
        .text_color(palette.text_2)
        .cursor_pointer()
        .hover(move |style| style.bg(palette.hover).text_color(palette.text))
        .map(|this| if collapsed { this.size(r(38.)).justify_center() } else { this.gap(r(10.)).px(r(10.)) })
}

fn icon_button(id: &'static str, palette: &Palette) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .size(r(36.))
        .flex_none()
        .flex()
        .items_center()
        .justify_center()
        .rounded(r(RADIUS_MD))
        .text_color(palette.text_2)
        .cursor_pointer()
        .hover(move |style| style.bg(palette.hover).text_color(palette.text))
}

/// The small dot on a rail icon that marks live status.
fn status_dot(color: gpui_kit::Hsla, palette: &Palette) -> Div {
    div()
        .absolute()
        .top(r(-3.))
        .right(r(-4.))
        .size(r(8.))
        .rounded_full()
        .bg(color)
        .border_2()
        .border_color(palette.sidebar)
}

/// A floating menu. `focus` is the app's menu handle: the menu takes focus when it
/// opens, so the arrow keys move between its items.
pub fn menu_bounds_probe(slot: std::rc::Rc<std::cell::Cell<Option<gpui_kit::Bounds<gpui_kit::Pixels>>>>) -> AnyElement {
    gpui_kit::canvas(move |bounds, _, _| slot.set(Some(bounds)), |_, _, _, _| ())
        .absolute()
        .inset_0()
        .into_any_element()
}

pub fn point_in_bounds(
    pos: gpui_kit::Point<gpui_kit::Pixels>,
    bounds: gpui_kit::Bounds<gpui_kit::Pixels>,
    pad: f32,
) -> bool {
    let x = f32::from(pos.x);
    let y = f32::from(pos.y);
    x >= f32::from(bounds.left()) - pad
        && x <= f32::from(bounds.right()) + pad
        && y >= f32::from(bounds.top()) - pad
        && y <= f32::from(bounds.bottom()) + pad
}

pub fn menu_panel(palette: &Palette, focus: &gpui_kit::FocusHandle) -> Div {
    div()
        .track_focus(focus)
        .key_context(crate::actions::MENU_CONTEXT)
        .occlude()
        .on_scroll(|_, _, cx| cx.stop_propagation())
        .flex()
        .flex_col()
        .overflow_hidden()
        .rounded(r(10.))
        .border_1()
        .border_color(palette.dialog_border)
        .bg(palette.elevated)
        .text_size(r(13.5))
        .shadow_md()
}

pub fn menu_header(title: impl Into<SharedString>, palette: &Palette) -> Div {
    div()
        .h(r(38.))
        .flex_none()
        .px(r(12.))
        .flex()
        .items_center()
        .border_b_1()
        .border_color(palette.border_soft)
        .text_size(r(12.5))
        .text_color(palette.text_3)
        .opacity(0.5)
        .child(title.into())
}

pub fn menu_scroll_list(id: impl Into<ElementId>) -> Stateful<Div> {
    div().id(id).flex_1().min_h_0().overflow_y_scroll().p(r(5.)).flex().flex_col().gap(r(2.))
}

pub fn menu_category(text: &'static str, palette: &Palette) -> Div {
    div()
        .px(r(10.))
        .pt(r(8.))
        .pb(r(3.))
        .text_size(r(11.))
        .font_weight(FontWeight::MEDIUM)
        .text_color(palette.text_3)
        .child(text)
}

pub fn menu_item(id: impl Into<ElementId>, palette: &Palette) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .h(r(38.))
        .px(r(10.))
        .flex()
        .items_center()
        .gap(r(10.))
        .rounded(r(7.))
        .text_size(r(13.5))
        .text_color(palette.text)
        .cursor_pointer()
        .hover(move |style| style.bg(palette.hover))
}
