//! The open project (`components/Workspace.tsx`): a header with the title,
//! the error banner, and the active tab. Tabs not yet ported show what they
//! will hold.

use gpui_kit::{AnyElement, Context, InteractiveElement, IntoElement, MouseButton, ParentElement, Styled, Window, div};

use crate::app::CowriterApp;
use crate::theme::{HEADER_HEIGHT, PaletteExt, RADIUS_PANE};
use crate::ui::r;
use crate::ui::window_frame::{is_client_decorated, on_drag_press};
use crate::views::landing::error_banner;
use crate::views::project_views::ProjectView;

impl CowriterApp {
    pub fn render_workspace(&mut self, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        let palette = *cx.palette();
        let header = if is_client_decorated(window) {
            div()
                .id("workspace-header")
                .h(r(HEADER_HEIGHT))
                .flex_none()
                .on_mouse_down(MouseButton::Left, on_drag_press)
                .into_any_element()
        } else {
            div().h(r(8.)).flex_none().into_any_element()
        };
        let content = if self.active_view == ProjectView::Work {
            div()
                .flex_1()
                .min_h_0()
                .flex()
                .pb(r(8.))
                .child(self.render_tab_body(ProjectView::Work, window, cx))
                .into_any_element()
        } else {
            div()
                .flex_1()
                .min_h_0()
                .pr(r(8.))
                .pb(r(8.))
                .flex()
                .child(
                    div()
                        .flex_1()
                        .min_h_0()
                        .min_w_0()
                        .flex()
                        .flex_col()
                        .rounded(r(RADIUS_PANE))
                        .border_1()
                        .border_color(palette.border_soft)
                        .bg(palette.bg)
                        .overflow_hidden()
                        .child(self.render_tab_body(self.active_view, window, cx)),
                )
                .into_any_element()
        };

        div()
            .relative()
            .flex_1()
            .min_w_0()
            .h_full()
            .flex()
            .flex_col()
            .overflow_hidden()
            .bg(palette.sidebar)
            .child(header)
            .child(content)
            .children(self.error.clone().map(|error| error_banner(error, &palette)))
            .into_any_element()
    }

    fn render_tab_body(&mut self, view: ProjectView, window: &mut Window, cx: &mut Context<Self>) -> AnyElement {
        match view {
            ProjectView::Work => self.render_work(window, cx),
            ProjectView::Chat => self.render_chat(window, cx),
            ProjectView::Documents => self.render_documents(window, cx),
            ProjectView::Memories => self.render_memories(window, cx),
            ProjectView::Instructions => self.render_instructions(window, cx),
            ProjectView::Citations => self.render_citations(window, cx),
        }
    }
}
