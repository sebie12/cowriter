//! A stand-in dialog for Settings and New project until they're ported.

use gpui_kit::{
    AnyElement, BoxShadow, Context, FontWeight, InteractiveElement, IntoElement, ParentElement,
    StatefulInteractiveElement, Styled, div, point, px,
};

use crate::app::{CowriterApp, PendingScreen};
use crate::theme::{PaletteExt, RADIUS_LG};
use crate::ui::{fade, r};

impl CowriterApp {
    pub fn render_pending_screen(&self, screen: PendingScreen, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let (title, phase) = match screen {
            PendingScreen::Settings => ("Settings", 2),
            PendingScreen::NewProject => ("New project", 6),
        };
        div()
            .id("pending-mask")
            .absolute()
            .inset_0()
            .flex()
            .items_center()
            .justify_center()
            .bg(fade(gpui_kit::black(), 0.45))
            .on_click(cx.listener(|this, _, _, cx| {
                this.pending_screen = None;
                cx.notify();
            }))
            .child(
                div()
                    .id("pending-dialog")
                    .w(r(420.))
                    .flex()
                    .flex_col()
                    .gap(r(10.))
                    .p(r(22.))
                    .rounded(r(RADIUS_LG))
                    .border_1()
                    .border_color(palette.border)
                    .bg(palette.elevated)
                    .shadow(vec![BoxShadow {
                        color: palette.shadow,
                        offset: point(px(0.), px(28.)),
                        blur_radius: px(70.),
                        spread_radius: px(0.),
                        inset: false,
                    }])
                    // Clicks inside don't close it.
                    .on_click(|_, _, cx| cx.stop_propagation())
                    .child(div().text_size(r(17.)).font_weight(FontWeight::SEMIBOLD).child(title))
                    .child(div().text_color(palette.text_2).text_size(r(13.5)).line_height(r(20.)).child(format!(
                        "{title} isn't in the native app yet (phase {phase}). Use the web app for it for now."
                    )))
                    .child(
                        div().flex().justify_end().child(
                            div()
                                .id("pending-close")
                                .h(r(32.))
                                .px(r(14.))
                                .flex()
                                .items_center()
                                .rounded(r(7.))
                                .bg(palette.accent)
                                .text_color(palette.accent_ink)
                                .font_weight(FontWeight::SEMIBOLD)
                                .cursor_pointer()
                                .on_click(cx.listener(|this, _, _, cx| {
                                    this.pending_screen = None;
                                    cx.notify();
                                }))
                                .child("Close"),
                        ),
                    ),
            )
            .into_any_element()
    }
}
