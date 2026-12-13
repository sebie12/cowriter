//! The window's root view. For now (phase 0 of the GPUI port) it draws the
//! frame and checks the backend connection; the landing screen, sidebar and
//! tabs replace the body in the next phases.

use gpui_kit::component::window_border;
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    Context, FontWeight, InteractiveElement, IntoElement, MouseButton, ParentElement, Render,
    StatefulInteractiveElement, Styled, Subscription, Window, div, px,
};

use crate::api::{ApiError, Client, Project};
use crate::theme::{self, PaletteExt, RADIUS_CONTROL, UI_FONT, WORDMARK_FONT};
use crate::ui::window_frame::{WindowControls, on_drag_press};

enum Connection {
    Checking,
    Connected(Vec<Project>),
    Failed(ApiError),
}

pub struct CowriterApp {
    client: Client,
    connection: Connection,
    _appearance: Subscription,
}

impl CowriterApp {
    pub fn new(window: &mut Window, cx: &mut Context<Self>) -> Self {
        let appearance = cx.observe_window_appearance(window, |_, window, cx| {
            theme::sync_appearance(window, cx);
        });
        let mut app = Self { client: Client::from_env(), connection: Connection::Checking, _appearance: appearance };
        app.load_projects(cx);
        app
    }

    fn load_projects(&mut self, cx: &mut Context<Self>) {
        self.connection = Connection::Checking;
        cx.notify();
        let client = self.client.clone();
        let task = cx.background_executor().spawn(async move { client.list_projects() });
        cx.spawn(async move |this, cx| {
            let result = task.await;
            this.update(cx, |this, cx| {
                this.connection = match result {
                    Ok(projects) => Connection::Connected(projects),
                    Err(error) => Connection::Failed(error),
                };
                cx.notify();
            })
            .ok();
        })
        .detach();
    }
}

impl Render for CowriterApp {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let palette = *cx.palette();
        let status: String = match &self.connection {
            Connection::Checking => "Connecting to Cowriter's local server…".into(),
            Connection::Connected(projects) => match projects.len() {
                1 => "Connected. 1 project.".into(),
                count => format!("Connected. {count} projects."),
            },
            Connection::Failed(error) => error.to_string(),
        };
        let failed = matches!(self.connection, Connection::Failed(_));

        let body = div()
            .flex_1()
            .flex()
            .flex_col()
            .items_center()
            .justify_center()
            .gap(px(14.))
            .child(
                div()
                    .font_family(WORDMARK_FONT)
                    .text_size(px(64.))
                    .line_height(px(64.))
                    .text_color(palette.wordmark)
                    .child("Cowriter"),
            )
            .child(
                div()
                    .text_size(px(13.5))
                    .text_color(if failed { palette.danger } else { palette.text_2 })
                    .child(status),
            )
            .when(failed, |this| {
                this.child(
                    div()
                        .id("retry")
                        .px(px(12.))
                        .h(px(32.))
                        .flex()
                        .items_center()
                        .rounded(RADIUS_CONTROL)
                        .bg(palette.accent)
                        .text_color(palette.accent_ink)
                        .font_weight(FontWeight::SEMIBOLD)
                        .text_size(px(13.))
                        .cursor_pointer()
                        .on_click(cx.listener(|this, _, _, cx| this.load_projects(cx)))
                        .child("Try again"),
                )
            })
            .when_some(
                match &self.connection {
                    Connection::Connected(projects) => Some(projects),
                    _ => None,
                },
                |this, projects| {
                    this.child(div().flex().flex_col().gap(px(4.)).children(projects.iter().take(6).map(|project| {
                        div().text_size(px(13.)).text_color(palette.text_3).child(project.title.clone())
                    })))
                },
            );

        window_border().child(
            div()
                .relative()
                .size_full()
                .flex()
                .flex_col()
                .bg(palette.bg)
                .text_color(palette.text)
                .font_family(UI_FONT)
                .text_size(px(13.))
                // The landing screen has no header: an invisible strip along
                // the top drags the window (`.window-drag-strip`).
                .child(
                    div()
                        .id("drag-strip")
                        .h(px(40.))
                        .w_full()
                        .flex_none()
                        .on_mouse_down(MouseButton::Left, on_drag_press),
                )
                .child(body)
                .child(WindowControls::new()),
        )
    }
}
