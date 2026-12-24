//! The open project (`components/Workspace.tsx`): a header with the title,
//! the error banner, and the active tab. Tabs not yet ported show what they
//! will hold.

use gpui_kit::{
    AnyElement, Context, FontWeight, InteractiveElement, IntoElement, MouseButton, ParentElement, Styled, Window, div,
};

use crate::app::CowriterApp;
use crate::theme::{HEADER_HEIGHT, PaletteExt};
use crate::ui::r;
use crate::ui::window_frame::on_drag_press;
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
