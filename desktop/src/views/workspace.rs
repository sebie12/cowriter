//! The open project (`components/Workspace.tsx`): a header with the title,
//! the error banner, and the active tab. Tabs not yet ported show what they
//! will hold.

use gpui_kit::{
    AnyElement, Context, FontWeight, InteractiveElement, IntoElement, MouseButton, ParentElement, Styled, Window, div,
};

use crate::app::CowriterApp;
use crate::theme::{HEADER_HEIGHT, PaletteExt, RADIUS_LG};
use crate::ui::window_frame::on_drag_press;
use crate::ui::{icon, r};
use crate::views::landing::error_banner;
use crate::views::project_views::ProjectView;

impl CowriterApp {
    pub fn render_workspace(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let title = self.selected_project().map(|project| project.title.clone()).unwrap_or_default();
        let header = div()
            .id("workspace-header")
            .h(r(HEADER_HEIGHT))
            .flex_none()
            .flex()
            .items_center()
            .pl(r(22.))
            // Room for the window buttons.
            .pr(r(132.))
            .border_b_1()
            .border_color(palette.border_soft)
            .on_mouse_down(MouseButton::Left, on_drag_press)
            .child(div().min_w_0().truncate().text_size(r(13.)).font_weight(FontWeight::SEMIBOLD).child(title));

        div()
            .relative()
            .flex_1()
            .min_w_0()
            .h_full()
            .flex()
            .flex_col()
            .overflow_hidden()
            .bg(palette.bg)
            .child(header)
            .child(div().flex_1().min_h_0().flex().flex_col().child(self.render_tab_body(self.active_view, window, cx)))
            .children(self.error.clone().map(|error| error_banner(error, &palette)))
            .into_any_element()
    }

    fn render_tab_body(&mut self, view: ProjectView, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        if view == ProjectView::Chat {
            return self.render_chat(window, cx);
        }
        if view == ProjectView::Documents {
            return self.render_documents(window, cx);
        }
        if view == ProjectView::Memories {
            return self.render_memories(window, cx);
        }
        if view == ProjectView::Instructions {
            return self.render_instructions(window, cx);
        }
        let palette = *cx.palette();
        let phase = match view {
            ProjectView::Work => 7,
            ProjectView::Documents => 4,
            ProjectView::Chat => 3,
            ProjectView::Memories | ProjectView::Instructions => 5,
        };
        div()
            .flex_1()
            .flex()
            .items_center()
            .justify_center()
            .p(r(32.))
            .child(
                div()
                    .max_w(r(420.))
                    .flex()
                    .flex_col()
                    .items_center()
                    .gap(r(10.))
                    .p(r(28.))
                    .rounded(r(RADIUS_LG))
                    .border_1()
                    .border_color(palette.border_soft)
                    .bg(palette.elevated)
                    .child(div().text_color(palette.accent).child(icon(view.icon()).size(24.)))
                    .child(div().text_size(r(16.)).font_weight(FontWeight::SEMIBOLD).child(view.label()))
                    .child(div().text_color(palette.text_2).text_size(r(13.5)).child(view.description()))
                    .child(
                        div()
                            .mt(r(4.))
                            .text_color(palette.text_3)
                            .text_size(r(12.5))
                            .child(format!("Not in the native app yet (phase {phase}). Use the web app for this tab.")),
                    ),
            )
            .into_any_element()
    }
}
