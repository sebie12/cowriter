//! The custom window frame (`components/ui/WindowControls.tsx` and
//! `services/appWindow.ts`): the app draws its own title bar, so it owns
//! dragging, double-click to maximize, and the window buttons.

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    App, Decorations, ElementId, InteractiveElement, IntoElement, MouseButton, MouseDownEvent, ParentElement,
    RenderOnce, StatefulInteractiveElement, Styled, Window, div, px,
};

use crate::theme::{PaletteExt, RADIUS_CONTROL};
use crate::ui::icon;

/// Starts a window move on a left press, or toggles maximize on a double
/// click. Attach to header areas that aren't controls.
pub fn on_drag_press(event: &MouseDownEvent, window: &mut Window, _: &mut App) {
    if event.button != MouseButton::Left {
        return;
    }
    if event.click_count >= 2 {
        window.zoom_window();
    } else {
        window.start_window_move();
    }
}

/// Whether the app draws its own frame (client-side decorations). When the
/// platform kept its own title bar, the app's buttons are hidden.
pub fn is_client_decorated(window: &Window) -> bool {
    !cfg!(target_os = "linux") || matches!(window.window_decorations(), Decorations::Client { .. })
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Control {
    Minimize,
    Maximize,
    Close,
}

/// Minimize, maximize/restore and close: 32×32 buttons, 7px radius,
/// pinned to the top-right corner in a 48px row.
type CloseHandler = Box<dyn Fn(&mut Window, &mut App) + 'static>;

#[derive(IntoElement)]
pub struct WindowControls {
    on_close: Option<CloseHandler>,
}

impl WindowControls {
    pub fn new() -> Self {
        Self { on_close: None }
    }

    /// Replaces closing the window, e.g. to ask about unsaved edits first.
    pub fn on_close(mut self, handler: impl Fn(&mut Window, &mut App) + 'static) -> Self {
        self.on_close = Some(Box::new(handler));
        self
    }
}

impl Default for WindowControls {
    fn default() -> Self {
        Self::new()
    }
}

impl RenderOnce for WindowControls {
    fn render(self, window: &mut Window, cx: &mut App) -> impl IntoElement {
        let palette = *cx.palette();
        let maximized = window.is_maximized();
        let on_close = std::rc::Rc::new(self.on_close);
        let show = is_client_decorated(window);

        let button = |control: Control, glyph: &'static str| {
            let on_close = on_close.clone();
            let id = ElementId::Name(match control {
                Control::Minimize => "window-minimize".into(),
                Control::Maximize => "window-maximize".into(),
                Control::Close => "window-close".into(),
            });
            let (hover_bg, hover_fg) = if control == Control::Close {
                (palette.close_hover, palette.close_hover_ink)
            } else {
                (palette.hover, palette.text)
            };
            div()
                .id(id)
                .size(px(32.))
                .flex()
                .items_center()
                .justify_center()
                .rounded(RADIUS_CONTROL)
                .text_color(palette.text_2)
                .hover(move |style| style.bg(hover_bg).text_color(hover_fg))
                .on_mouse_down(MouseButton::Left, |_, window, cx| {
                    window.prevent_default();
                    cx.stop_propagation();
                })
                .on_click(move |_, window, cx| {
                    cx.stop_propagation();
                    match control {
                        Control::Minimize => window.minimize_window(),
                        Control::Maximize => window.zoom_window(),
                        Control::Close => match on_close.as_ref() {
                            Some(handler) => handler(window, cx),
                            None => window.remove_window(),
                        },
                    }
                })
                .child(icon(glyph).size(px(10.)))
        };

        div()
            .when(!show, |this| this.hidden())
            .absolute()
            .top_0()
            .right_0()
            .h(px(48.))
            .px(px(8.))
            .flex()
            .items_center()
            .gap(px(2.))
            .child(button(Control::Minimize, "window-minimize"))
            .child(button(Control::Maximize, if maximized { "window-restore" } else { "window-maximize" }))
            .child(button(Control::Close, "window-close"))
    }
}
