//! The start screen (`components/Landing.tsx`): the wordmark, the project
//! list with a filter past six projects, server-down and first-run states,
//! the chat model, and Settings.

use gpui_kit::component::input::Input;
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, BoxShadow, Context, FontWeight, InteractiveElement, IntoElement, MouseButton, ParentElement,
    SharedString, StatefulInteractiveElement, Styled, Window, div, point, px,
};

use crate::actions::{ListFirst, ListLast, ListNext, ListPrev};
use crate::api::Project;
use crate::app::CowriterApp;
use crate::format::{MOD_KEY, display_path, project_time};
use crate::theme::{PaletteExt, RADIUS_LG, RADIUS_MD, WORDMARK_FONT};
use crate::ui::FocusRing as _;
use crate::ui::window_frame::on_drag_press;
use crate::ui::{Step, step_focus};
use crate::ui::{Tip, fade, icon, r, shortcut};

/// Past this many projects the menu gets a filter box.
const FILTER_THRESHOLD: usize = 6;

impl CowriterApp {
    pub fn render_landing(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let viewport = window.viewport_size();
        let wordmark_size = (f32::from(viewport.width) * 0.05).clamp(48., 88.) / 16.;
        // `clamp(7px, min(0.62vw, 1.1vh), 10px)`: the quill is text, so its font size sets its size.
        let quill_size = (f32::from(viewport.width) * 0.0062).min(f32::from(viewport.height) * 0.011).clamp(7., 10.);
        let list_max = (f32::from(viewport.height) * 0.55).min(440.);

        let state = &self.projects;
        let first_run = !state.loading && state.error.is_none() && state.items.is_empty();
        let now = jiff::ZonedDateTime::now();

        // The list area: loading, a problem, the first-run intro, or projects.
        let list: AnyElement = if state.loading {
            empty_line("Loading projects…", &palette)
        } else if let Some(error) = &state.error {
            let server_down = state.server_down();
            let (title, text): (SharedString, SharedString) = if server_down {
                (
                    "Can't reach Cowriter's local server".into(),
                    "Your projects, chats and AI help all run through a server on this computer. Start it, and this \
                     page reconnects on its own."
                        .into(),
                )
            } else {
                ("Couldn't load your projects".into(), error.to_string().into())
            };
            div()
                .flex()
                .gap(r(12.))
                .mx(r(6.))
                .min_w_0()
                .overflow_hidden()
                .mt(r(8.))
                .mb(r(10.))
                .p(r(14.))
                .border_1()
                .border_color(fade(palette.status_warning, 0.45))
                .rounded(r(RADIUS_MD))
                .bg(fade(palette.status_warning, 0.08))
                .text_color(palette.text_2)
                .text_size(r(13.5))
                .line_height(r(20.))
                .child(icon("warning").size(18.).color(palette.status_warning))
                .child(
                    div()
                        .flex_1()
                        .min_w_0()
                        .flex()
                        .flex_col()
                        .gap(r(3.))
                        .child(div().text_color(palette.text).font_weight(FontWeight::SEMIBOLD).child(title))
                        .child(div().child(text)),
                )
                .into_any_element()
        } else if first_run {
            // Say what Cowriter is for before asking for a project.
            div()
                .p(r(12.))
                .flex()
                .flex_col()
                .gap(r(6.))
                .child(
                    div()
                        .text_size(r(17.))
                        .font_weight(FontWeight::SEMIBOLD)
                        .child("Write your thesis from your own sources"),
                )
                .child(div().text_color(palette.text_2).text_size(r(14.)).line_height(r(21.7)).child(
                    "Cowriter searches and cites the papers you add, and checks your draft against them. The \
                         writing stays yours. Start with a project for your essay.",
                ))
                .into_any_element()
        } else {
            let visible = self.filtered_projects(cx);
            if visible.is_empty() {
                empty_line("No matching projects", &palette)
            } else {
                let rows: Vec<AnyElement> =
                    visible.into_iter().map(|project| project_row(project, &now, &palette, cx)).collect();
                div().flex().flex_col().gap(r(2.)).children(rows).into_any_element()
            }
        };

        let menu = div()
            .w_full()
            .flex()
            .flex_col()
            .border_1()
            .border_color(palette.border_soft)
            .rounded(r(RADIUS_LG))
            .bg(palette.elevated)
            .shadow(vec![BoxShadow {
                color: palette.shadow,
                offset: point(px(0.), px(18.)),
                blur_radius: px(48.),
                spread_radius: px(0.),
                inset: false,
            }])
            .when(!first_run, |this| {
                this.child(
                    div()
                        .min_h(r(52.))
                        .flex()
                        .items_center()
                        .justify_between()
                        .gap(r(12.))
                        .pt(r(12.))
                        .pr(r(14.))
                        .pb(r(6.))
                        .pl(r(20.))
                        .child(
                            div().text_color(palette.text_2).font_weight(FontWeight::SEMIBOLD).child("Your projects"),
                        )
                        .when(state.items.len() > FILTER_THRESHOLD, |this| {
                            this.child(
                                div().w(r(180.)).child(
                                    Input::new(&self.landing_filter)
                                        .prefix(icon("search").size(14.).color(palette.text_3))
                                        .cleanable(true),
                                ),
                            )
                        }),
                )
            })
            .child(
                div()
                    .id("landing-projects")
                    .track_focus(&self.list_focus)
                    .tab_group()
                    .key_context(crate::actions::LIST_CONTEXT)
                    .on_action(cx.listener(|this, _: &ListNext, window, cx| {
                        step_focus(&this.list_focus, Step::Next, false, window, cx)
                    }))
                    .on_action(cx.listener(|this, _: &ListPrev, window, cx| {
                        step_focus(&this.list_focus, Step::Prev, false, window, cx)
                    }))
                    .on_action(cx.listener(|this, _: &ListFirst, window, cx| {
                        step_focus(&this.list_focus, Step::First, false, window, cx)
                    }))
                    .on_action(cx.listener(|this, _: &ListLast, window, cx| {
                        step_focus(&this.list_focus, Step::Last, false, window, cx)
                    }))
                    .max_h(r(list_max))
                    .overflow_y_scroll()
                    .overflow_x_hidden()
                    .pt(r(4.))
                    .px(r(8.))
                    .pb(r(8.))
                    .child(list),
            )
            .child(self.landing_menu_button(first_run, cx));

        let model_row = (!state.error.is_some() && !self.model_loading()).then(|| self.landing_model_button(cx));

        let error_banner = self.error.clone().map(|error| error_banner(error, &palette));

        div()
            .relative()
            .size_full()
            .flex()
            .items_center()
            .justify_center()
            .gap(r(64.))
            .px(r(64.))
            .pt(r(40.))
            .pb(r(72.))
            .bg(palette.bg)
            // The start screen has no header: a strip along the top drags the window.
            .child(
                div()
                    .id("drag-strip")
                    .absolute()
                    .top_0()
                    .left_0()
                    .w_full()
                    .h(r(40.))
                    .on_mouse_down(MouseButton::Left, on_drag_press),
            )
            .child(
                div()
                    .flex_none()
                    .flex()
                    .items_center()
                    .gap(r(28.))
                    .child(crate::views::quill::ascii_quill(
                        self.landing_opened.unwrap_or_else(std::time::Instant::now),
                        quill_size,
                        &palette,
                        window,
                        cx,
                    ))
                    .child(
                        div()
                            .flex_none()
                            .font_family(WORDMARK_FONT)
                            .text_size(gpui_kit::rems(wordmark_size))
                            .line_height(gpui_kit::rems(wordmark_size))
                            .text_color(palette.text)
                            .child("Cowriter"),
                    ),
            )
            .child(
                div()
                    .w(r(500.))
                    .flex_shrink(1.)
                    .min_w_0()
                    .flex()
                    .flex_col()
                    .gap(r(10.))
                    .child(menu)
                    .children(model_row),
            )
            .child(
                div()
                    .id("landing-settings")
                    .absolute()
                    .right(r(20.))
                    .bottom(r(20.))
                    .h(r(38.))
                    .px(r(12.))
                    .flex()
                    .items_center()
                    .gap(r(8.))
                    .rounded(r(10.))
                    .text_color(palette.text_2)
                    .text_size(r(13.5))
                    .font_weight(FontWeight::MEDIUM)
                    .cursor_pointer()
                    .hover(move |style| style.bg(palette.hover).text_color(palette.text))
                    .tooltip(Tip::text("Settings").keys(&[MOD_KEY, ","]).build())
                    .focus_ring()
                    .on_click(cx.listener(|this, _, _, cx| this.open_settings(cx)))
                    .child(icon("settings").size(18.))
                    .child("Settings"),
            )
            .children(error_banner)
            .into_any_element()
    }

    /// "New project", or "Try again" while the projects can't load (a new
    /// project couldn't be saved then anyway).
    fn landing_menu_button(&self, primary: bool, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let retry = self.projects.error.is_some();
        let retrying = self.projects.retrying;
        let (bg, fg) =
            if primary && !retry { (Some(palette.accent), palette.accent_ink) } else { (None, palette.accent) };
        div()
            .id("landing-new-project")
            .h(r(50.))
            .flex_none()
            .flex()
            .items_center()
            .justify_center()
            .gap(r(8.))
            .border_t_1()
            .border_color(palette.border_soft)
            .rounded_b(r(RADIUS_LG))
            .when_some(bg, |this, bg| this.bg(bg))
            .text_color(if retrying { palette.text_3 } else { fg })
            .text_size(r(14.))
            .font_weight(FontWeight::SEMIBOLD)
            .cursor_pointer()
            .when(bg.is_none(), |this| this.hover(move |style| style.bg(palette.hover)))
            .when(retry, |this| {
                this.focus_ring()
                    .on_click(cx.listener(|this, _, _, cx| {
                        if !this.projects.retrying {
                            this.retry_projects(cx);
                        }
                    }))
                    .child(icon("refresh"))
                    .child(if retrying { "Checking…" } else { "Try again" })
            })
            .when(!retry, |this| {
                this.focus_ring()
                    .on_click(cx.listener(|this, _, window, cx| this.open_new_project(window, cx)))
                    .child(icon("plus"))
                    .child("New project")
                    .child(div().ml(r(4.)).child(shortcut(&[MOD_KEY, "N"], &palette)))
            })
            .into_any_element()
    }

    /// Whether AI help is ready, and where it runs, before a project is opened.
    fn landing_model_button(&self, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let button = div()
            .id("landing-model")
            .self_center()
            .min_h(r(32.))
            .px(r(10.))
            .flex()
            .items_center()
            .gap(r(7.))
            .rounded(r(RADIUS_MD))
            .text_color(palette.text_2)
            .cursor_pointer()
            .hover(move |style| style.bg(palette.hover))
            .focus_ring()
            .on_click(cx.listener(|this, _, _, cx| this.open_settings(cx)));
        match self.model_summary() {
            Some(model) => {
                let (glyph, where_, color) = if model.no_tools {
                    ("warning", "can't use tools, choose another", palette.status_warning)
                } else if model.local {
                    ("local", "on this computer", palette.text_3)
                } else {
                    ("cloud", "cloud provider", palette.text_3)
                };
                button
                    .child(icon(glyph).size(15.).color(if model.no_tools { color } else { palette.text_2 }))
                    .child(
                        div()
                            .flex()
                            .gap(r(4.))
                            .child("Chat model:")
                            .child(div().text_color(palette.text).font_weight(FontWeight::MEDIUM).child(model.name)),
                    )
                    .child(div().text_color(color).child(format!("· {where_}")))
                    .into_any_element()
            }
            None => button
                .text_color(palette.status_warning)
                .font_weight(FontWeight::MEDIUM)
                .child(icon("warning").size(15.))
                .child("Connect a model to use AI help")
                .child(icon("chevron-right").size(14.))
                .into_any_element(),
        }
    }
}

fn empty_line(text: &'static str, palette: &crate::theme::Palette) -> AnyElement {
    div().m(r(12.)).text_color(palette.text_3).text_size(r(13.5)).child(text).into_any_element()
}

fn project_row(
    project: &Project,
    now: &jiff::ZonedDateTime,
    palette: &crate::theme::Palette,
    cx: &mut Context<CowriterApp>,
) -> AnyElement {
    let palette = *palette;
    let id = project.id.clone();
    let path = project.path.as_deref().map(display_path);
    // Every row has a second line, so rows keep one rhythm.
    let second_line = if project.path_missing {
        div()
            .flex()
            .items_center()
            .gap(r(4.))
            .text_color(palette.status_warning)
            .child(icon("warning").size(12.))
            .child(div().truncate().child(format!("Folder not found: {}", path.clone().unwrap_or_default())))
    } else {
        match &path {
            Some(path) => div().truncate().child(path.clone()),
            None => div().italic().child("No project folder"),
        }
    };
    let tip = match &path {
        Some(path) => Tip::text(path.clone()).title(project.title.clone()),
        None => Tip::text(project.title.clone()),
    };
    div()
        .id(SharedString::from(format!("landing-project-{}", project.id)))
        .flex()
        .flex_col()
        .gap(r(3.))
        .px(r(12.))
        .py(r(9.))
        .rounded(r(9.))
        .cursor_pointer()
        .hover(move |style| style.bg(palette.hover))
        .tooltip(tip.build())
        .focus_ring()
        .on_click(cx.listener(move |this, _, _, cx| this.select_project(id.clone(), cx)))
        .child(
            div()
                .flex()
                .items_baseline()
                .justify_between()
                .gap(r(16.))
                .child(
                    div()
                        .min_w_0()
                        .flex_1()
                        .text_size(r(14.5))
                        .line_height(r(19.6))
                        .line_clamp(2)
                        .child(project.title.clone()),
                )
                .child(
                    div()
                        .flex_none()
                        .text_color(palette.text_3)
                        .text_size(r(12.))
                        .child(project_time(&project.updated_at, now)),
                ),
        )
        .child(second_line.text_color(palette.text_3).text_size(r(12.)).min_w_0())
        .into_any_element()
}

/// A dismissable-by-navigation error message at the top of the window.
pub fn error_banner(error: String, palette: &crate::theme::Palette) -> gpui_kit::Div {
    div().absolute().top(r(12.)).left_0().right_0().flex().justify_center().child(
        div()
            .max_w(r(680.))
            .mx(r(16.))
            .px(r(12.))
            .py(r(9.))
            .border_1()
            .border_color(palette.danger_border)
            .rounded(r(8.))
            .bg(palette.danger_surface)
            .text_color(palette.danger)
            .text_size(r(12.))
            .child(error),
    )
}
