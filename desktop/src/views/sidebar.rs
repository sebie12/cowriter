//! The project sidebar (`components/Sidebar.tsx`): the brand, the project
//! switcher and its menu, the tabs with live status, the chat model, and
//! Settings, Help and the collapse toggle. Collapsed it is a 56px icon rail.

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, Context, Div, ElementId, FontWeight, InteractiveElement, IntoElement, MouseButton, ParentElement,
    SharedString, Stateful, StatefulInteractiveElement, Styled, Window, anchored, deferred, div, px,
};

use crate::app::{CollapseAnim, CowriterApp, SidebarSectionKey};
use crate::format::{MOD_KEY, display_path};
use crate::project_fs::{ManuscriptFile, ManuscriptGroupKind};
use crate::theme::{HEADER_HEIGHT, Palette, PaletteExt, RADIUS_MD, RADIUS_SM, SIDEBAR_RAIL_WIDTH, SIDEBAR_WIDTH};
use crate::ui::FocusRing as _;
use crate::ui::window_frame::on_drag_press;
use crate::ui::{StatusTone, Tip, fade, icon, mix, r, shortcut, status_glyph};
use crate::views::project_views::{ProjectView, TabTone};

const RECENT_LIMIT: usize = 6;
const COLLAPSE_SECS: f32 = 0.12;

fn animated_collapsible(body: AnyElement, full_h: f32, factor: f32) -> Option<AnyElement> {
    if factor <= 0.001 {
        None
    } else if factor >= 0.999 {
        Some(body)
    } else {
        Some(
            div()
                .h(r((full_h * factor).max(0.0)))
                .overflow_hidden()
                .opacity(0.25 + 0.75 * factor)
                .child(body)
                .into_any_element(),
        )
    }
}

impl CowriterApp {
    fn sidebar_collapse_factor(&self, key: SidebarSectionKey, open: bool, reduce_motion: bool) -> f32 {
        if !reduce_motion && let Some(anim) = self.sidebar.collapse_anims.get(&key) {
            let t = (anim.started_at.elapsed().as_secs_f32() / COLLAPSE_SECS).clamp(0.0, 1.0);
            let eased = crate::motion::EASE_OUT_QUICK.at(t);
            return if anim.opening { eased } else { 1.0 - eased };
        }
        if open { 1.0 } else { 0.0 }
    }

    pub fn render_sidebar(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let collapsed = self.sidebar_collapsed(window);
        let reduce_motion = cx.reduce_motion();
        self.sidebar.collapse_anims.retain(|_, a| a.started_at.elapsed().as_secs_f32() < COLLAPSE_SECS);
        if !self.sidebar.collapse_anims.is_empty() && !reduce_motion {
            window.request_animation_frame();
        }
        let palette = *cx.palette();
        let Some(project) = self.selected_project().cloned() else { return div().into_any_element() };
        let icon_size = if collapsed { 18. } else { 16. };
        let path = project.path.as_deref().map(display_path);

        let switcher_open = self.sidebar.switcher_open;
        let mut switcher = div()
            .id("project-switcher")
            .relative()
            .h(r(34.))
            .flex()
            .items_center()
            .gap(r(7.))
            .rounded(r(RADIUS_MD))
            .cursor_pointer()
            .text_color(if collapsed { palette.text_2 } else { palette.text_3 })
            .when(switcher_open, |this| {
                this.bg(palette.hover)
                    .text_color(palette.text)
                    .child(menu_bounds_probe(self.menu_trigger_bounds.clone()))
            })
            .hover(move |style| style.bg(palette.hover).text_color(palette.text))
            .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
            .focus_ring()
            .on_click(cx.listener(|this, _, _, cx| {
                this.sidebar.switcher_open = !this.sidebar.switcher_open;
                this.sidebar.help_open = false;
                cx.notify();
            }));
        if !switcher_open {
            let tip = {
                let tip = Tip::default().title(project.title.clone());
                if project.path_missing {
                    tip.warning("Folder not found")
                } else {
                    match &path {
                        Some(path) => Tip::text(path.clone()).title(project.title.clone()),
                        None => tip,
                    }
                }
            };
            switcher = switcher.tooltip(tip.build());
        }
        let switcher = if collapsed {
            switcher.size(r(36.)).justify_center().child(
                div()
                    .relative()
                    .child(icon("quill-mark").size(22.).color(palette.accent))
                    .when(project.path_missing, |this| this.child(status_dot(palette.status_warning, &palette))),
            )
        } else {
            switcher
                .max_w_full()
                .pl(r(6.))
                .pr(r(8.))
                .child(
                    div()
                        .relative()
                        .flex_none()
                        .child(icon("quill-mark").size(19.).color(palette.accent))
                        .when(project.path_missing, |this| this.child(status_dot(palette.status_warning, &palette))),
                )
                .child(
                    div()
                        .min_w_0()
                        .truncate()
                        .text_color(palette.text)
                        .text_size(r(13.5))
                        .font_weight(FontWeight::SEMIBOLD)
                        .child(project.title.clone()),
                )
                .child(div().flex_none().text_size(r(10.)).text_color(palette.text_3).child("▾"))
        };
        let switcher_menu = switcher_open.then(|| self.render_switcher_menu(collapsed, path.clone(), cx));
        let header_row = div()
            .h(r(HEADER_HEIGHT))
            .flex_none()
            .flex()
            .items_center()
            .px(r(8.))
            .when(collapsed, |this| this.justify_center())
            .on_mouse_down(MouseButton::Left, on_drag_press)
            .child(div().relative().when(!collapsed, |this| this.w_full()).child(switcher).children(switcher_menu));

        let is_latex = self.sidebar.is_latex_project;
        let main_area = if collapsed {
            div()
                .id("sidebar-tabs")
                .flex_1()
                .min_h_0()
                .overflow_y_scroll()
                .child(
                    div()
                        .flex()
                        .flex_col()
                        .items_center()
                        .gap(r(2.))
                        .py(r(8.))
                        .px(r(8.))
                        .children(ProjectView::ALL.map(|view| self.render_tab(view, true, icon_size, cx))),
                )
                .into_any_element()
        } else {
            let ws_open = self.sidebar.workspace_open;
            let ws_header = div()
                .id("sidebar-sec-workspace")
                .px(r(10.))
                .pt(r(6.))
                .pb(r(4.))
                .flex()
                .items_center()
                .gap(r(5.))
                .text_size(r(11.5))
                .font_weight(FontWeight::MEDIUM)
                .text_color(palette.text_3)
                .cursor_pointer()
                .hover(move |s| s.text_color(palette.text_2))
                .on_click(cx.listener(|this, _, _, cx| {
                    this.sidebar.workspace_open = !this.sidebar.workspace_open;
                    this.sidebar.collapse_anims.insert(
                        SidebarSectionKey::Workspace,
                        CollapseAnim { opening: this.sidebar.workspace_open, started_at: std::time::Instant::now() },
                    );
                    cx.notify();
                }))
                .child("Workspace")
                .child(div().text_size(r(9.)).child(if ws_open { "▾" } else { "▸" }));
            let ws_factor = self.sidebar_collapse_factor(SidebarSectionKey::Workspace, ws_open, reduce_motion);
            let ws_list = div()
                .flex()
                .flex_col()
                .gap(r(1.))
                .children(ProjectView::ALL.map(|view| self.render_tab(view, false, icon_size, cx)))
                .into_any_element();
            let ws_body = animated_collapsible(ws_list, ProjectView::ALL.len() as f32 * 31.0, ws_factor);
            let manuscript_section = is_latex.then(|| self.render_manuscript_section(reduce_motion, &palette, cx));
            div()
                .id("sidebar-scroll")
                .flex_1()
                .min_h_0()
                .overflow_y_scroll()
                .child(
                    div()
                        .flex()
                        .flex_col()
                        .px(r(8.))
                        .pb(r(12.))
                        .child(ws_header)
                        .children(ws_body)
                        .children(manuscript_section),
                )
                .into_any_element()
        };

        let foot = self.render_sidebar_foot(collapsed, icon_size, cx);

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
            .bg(palette.sidebar)
            .child(header_row)
            .child(main_area)
            .child(foot)
            .into_any_element()
    }

    fn render_manuscript_section(&self, reduce_motion: bool, palette: &Palette, cx: &mut Context<Self>) -> AnyElement {
        let palette = *palette;
        let ms_open = self.sidebar.manuscript_open;
        let header = div()
            .id("sidebar-sec-manuscript")
            .mt(r(12.))
            .px(r(10.))
            .pt(r(6.))
            .pb(r(4.))
            .flex()
            .items_center()
            .gap(r(5.))
            .text_size(r(11.5))
            .font_weight(FontWeight::MEDIUM)
            .text_color(palette.text_3)
            .cursor_pointer()
            .hover(move |s| s.text_color(palette.text_2))
            .on_click(cx.listener(|this, _, _, cx| {
                this.sidebar.manuscript_open = !this.sidebar.manuscript_open;
                this.sidebar.collapse_anims.insert(
                    SidebarSectionKey::Manuscript,
                    CollapseAnim { opening: this.sidebar.manuscript_open, started_at: std::time::Instant::now() },
                );
                cx.notify();
            }))
            .child("Manuscript")
            .child(div().text_size(r(9.)).child(if ms_open { "▾" } else { "▸" }));
        let ms_factor = self.sidebar_collapse_factor(SidebarSectionKey::Manuscript, ms_open, reduce_motion);
        if ms_factor <= 0.001 {
            return div().flex().flex_col().child(header).into_any_element();
        }
        if let Some(error) = &self.sidebar.file_tree_error {
            let err_el = div()
                .px(r(10.))
                .py(r(6.))
                .text_size(r(12.))
                .text_color(palette.danger)
                .child(error.clone())
                .into_any_element();
            return div()
                .flex()
                .flex_col()
                .child(header)
                .children(animated_collapsible(err_el, 48.0, ms_factor))
                .into_any_element();
        }
        let groups = &self.sidebar.manuscript_groups;
        let specs: [(ManuscriptGroupKind, &'static str, &'static str, &[ManuscriptFile]); 5] = [
            (ManuscriptGroupKind::Overview, "Overview", "file", &groups.overview),
            (ManuscriptGroupKind::Chapters, "Chapters", "notebook", &groups.chapters),
            (ManuscriptGroupKind::IndicesAndAnnexes, "Indices & Annexes", "brief", &groups.indices_and_annexes),
            (ManuscriptGroupKind::Images, "Images", "appearance", &groups.images),
            (ManuscriptGroupKind::Other, "Other", "folder", &groups.other),
        ];
        let active_file = self.active_latex_file().map(str::to_owned);
        let dirty_file = self.dirty_latex_file().map(str::to_owned);
        let mut group_els = Vec::new();
        let mut ms_full_h = 0.0f32;
        for (kind, label, glyph, files) in specs {
            if files.is_empty() {
                continue;
            }
            let expanded = self.sidebar.expanded_groups.contains(&kind);
            let group_factor = self.sidebar_collapse_factor(SidebarSectionKey::Group(kind), expanded, reduce_motion);
            let count = files.len();
            let row = div()
                .id(ElementId::Name(format!("ms-group-{kind:?}").into()))
                .w_full()
                .h(r(30.))
                .px(r(10.))
                .flex()
                .items_center()
                .gap(r(8.))
                .rounded(r(RADIUS_SM))
                .cursor_pointer()
                .hover(move |s| s.bg(palette.hover))
                .focus_ring()
                .on_click(cx.listener(move |this, _, _, cx| {
                    let opening = if this.sidebar.expanded_groups.remove(&kind) {
                        false
                    } else {
                        this.sidebar.expanded_groups.insert(kind);
                        true
                    };
                    this.sidebar.collapse_anims.insert(
                        SidebarSectionKey::Group(kind),
                        CollapseAnim { opening, started_at: std::time::Instant::now() },
                    );
                    cx.notify();
                }))
                .child(icon(glyph).size(14.5).color(palette.text_2))
                .child(
                    div()
                        .flex()
                        .items_center()
                        .gap(r(5.))
                        .flex_1()
                        .min_w_0()
                        .child(
                            div()
                                .min_w_0()
                                .truncate()
                                .text_size(r(13.))
                                .font_weight(FontWeight::MEDIUM)
                                .text_color(palette.text)
                                .child(label),
                        )
                        .child(div().flex_none().text_size(r(10.)).text_color(palette.text_3).child(if expanded {
                            "▾"
                        } else {
                            "▸"
                        })),
                )
                .child(
                    div()
                        .flex_none()
                        .px(r(5.))
                        .py(r(1.))
                        .rounded(r(4.))
                        .bg(fade(palette.hover, 0.9))
                        .text_size(r(11.))
                        .text_color(palette.text_3)
                        .child(count.to_string()),
                );
            group_els.push(row.into_any_element());
            ms_full_h += 31.0;
            let list_full_h = files.len() as f32 * 29.0 + 4.0;
            if group_factor > 0.001 {
                let items = files.iter().map(|file| {
                    let rel = file.relative_path.clone();
                    let active = self.active_view == ProjectView::Work && active_file.as_deref() == Some(rel.as_str());
                    let dirty = dirty_file.as_deref() == Some(rel.as_str());
                    let rel_open = rel.clone();
                    div()
                        .id(ElementId::Name(format!("ms-file-{rel}").into()))
                        .w_full()
                        .h(r(28.))
                        .px(r(8.))
                        .flex()
                        .items_center()
                        .gap(r(6.))
                        .rounded(r(RADIUS_SM))
                        .text_size(r(12.5))
                        .cursor_pointer()
                        .map(|this| {
                            if active {
                                this.bg(mix(palette.accent, palette.sidebar, 0.14))
                                    .text_color(palette.text)
                                    .font_weight(FontWeight::MEDIUM)
                            } else {
                                this.text_color(palette.text_2)
                                    .hover(move |s| s.bg(palette.hover).text_color(palette.text))
                            }
                        })
                        .tooltip(Tip::text(rel.clone()).build())
                        .focus_ring()
                        .on_click(cx.listener(move |this, _, window, cx| {
                            this.active_view = ProjectView::Work;
                            this.open_latex_file(rel_open.clone(), window, cx);
                        }))
                        .child(div().flex_1().min_w_0().truncate().child(file.display_name.clone()))
                        .when(dirty, |this| {
                            this.child(div().size(r(7.)).flex_none().rounded_full().bg(palette.status_warning))
                        })
                });
                let list_el = div()
                    .ml(r(17.))
                    .pl(r(12.))
                    .border_l_1()
                    .border_color(palette.border_soft)
                    .flex()
                    .flex_col()
                    .gap(r(1.))
                    .my(r(2.))
                    .children(items)
                    .into_any_element();
                if let Some(el) = animated_collapsible(list_el, list_full_h, group_factor) {
                    group_els.push(el);
                    ms_full_h += list_full_h * group_factor;
                }
            }
        }
        let body_el = div().flex().flex_col().gap(r(1.)).children(group_els).into_any_element();
        div()
            .flex()
            .flex_col()
            .child(header)
            .children(animated_collapsible(body_el, ms_full_h, ms_factor))
            .into_any_element()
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
                    this.size(r(36.)).justify_center()
                } else {
                    this.w_full().h(r(30.)).gap(r(9.)).px(r(10.))
                }
            })
            .map(|this| {
                if active {
                    this.bg(mix(palette.accent, palette.sidebar, 0.14))
                        .text_color(palette.text)
                        .font_weight(FontWeight::MEDIUM)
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
        let anchor = if collapsed { anchor.top_0().left(r(46.)) } else { anchor.top(r(40.)).left_0() };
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
