//! Small building blocks shared by the views.
//!
//! Sizes are written in CSS pixels through [`r`], which turns them into rems:
//! zooming (Ctrl +/-) changes the window's rem size, so everything scales.

pub mod icon;
pub mod tooltip;
pub mod window_frame;

pub use icon::{Icon, icon};
pub use tooltip::Tip;

use std::time::Duration;

use gpui_kit::{
    Animation, AnimationExt as _, Div, Hsla, IntoElement, ParentElement, Rems, Rgba, Styled, Transformation, div,
    percentage, rems,
};

use crate::theme::Palette;

thread_local! {
    /// The palette's focus colour, kept by `theme::sync_appearance` so a focus ring needs no palette.
    pub static FOCUS_COLOR: std::cell::Cell<Hsla> = const { std::cell::Cell::new(gpui_kit::blue()) };
}

/// Keyboard focus for clickable elements: `button:focus-visible` in `styles.css`.
pub trait FocusRing: gpui_kit::InteractiveElement + Sized {
    /// Makes the element a Tab stop (Enter and Space click it) with a 2 px ring
    /// in the focus colour, just inside its edge, when focus came from the keyboard.
    fn focus_ring(self) -> Self {
        let color = FOCUS_COLOR.with(|c| c.get());
        self.tab_index(0).focus_visible(move |style| {
            style.shadow(vec![gpui_kit::BoxShadow {
                color,
                offset: gpui_kit::point(gpui_kit::px(0.), gpui_kit::px(0.)),
                blur_radius: gpui_kit::px(0.),
                spread_radius: gpui_kit::px(2.),
                // Inset: GPUI fills an outer shadow under the whole element, which would
                // cover a transparent button; an inset one is only the ring.
                inset: true,
            }])
        })
    }
}

impl<T: gpui_kit::InteractiveElement> FocusRing for T {}

/// A move between the tab stops inside a container (a menu, the project list).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Step {
    Next,
    Prev,
    First,
    Last,
}

/// Moves focus between the tab stops inside `container`, whose handle is a
/// tab group that is not a stop itself. `wrap`: past either end goes round
/// (menus); otherwise focus stays at the end (the project list).
pub fn step_focus(
    container: &gpui_kit::FocusHandle,
    step: Step,
    wrap: bool,
    window: &mut gpui_kit::Window,
    cx: &mut gpui_kit::App,
) {
    let inside = |window: &gpui_kit::Window, cx: &gpui_kit::App| {
        container.contains_focused(window, cx) && !container.is_focused(window)
    };
    let before = window.focused(cx);
    let first = |window: &mut gpui_kit::Window, cx: &mut gpui_kit::App| {
        window.focus(container, cx);
        window.focus_next(cx);
    };
    let last = |window: &mut gpui_kit::Window, cx: &mut gpui_kit::App| {
        window.focus(container, cx);
        let mut last = None;
        for _ in 0..256 {
            window.focus_next(cx);
            if !inside(window, cx) || window.focused(cx) == last {
                break;
            }
            last = window.focused(cx);
        }
        if let Some(last) = last {
            window.focus(&last, cx);
        }
    };
    match step {
        Step::First => first(window, cx),
        Step::Last => last(window, cx),
        Step::Next => {
            window.focus_next(cx);
            if !inside(window, cx) {
                if wrap {
                    first(window, cx);
                } else if let Some(before) = before {
                    window.focus(&before, cx);
                }
            }
        }
        Step::Prev => {
            window.focus_prev(cx);
            if !inside(window, cx) {
                if wrap {
                    last(window, cx);
                } else if let Some(before) = before {
                    window.focus(&before, cx);
                }
            }
        }
    }
}

/// CSS pixels at the default zoom, as rems.
pub fn r(px: f32) -> Rems {
    rems(px / 16.)
}

/// `color-mix(in srgb, a t, b)`: `t` of `a`, the rest `b`.
pub fn mix(a: Hsla, b: Hsla, t: f32) -> Hsla {
    let (a, b) = (a.to_rgb(), b.to_rgb());
    let lerp = |x: f32, y: f32| x * t + y * (1. - t);
    Rgba { r: lerp(a.r, b.r), g: lerp(a.g, b.g), b: lerp(a.b, b.b), a: lerp(a.a, b.a) }.into()
}

/// The color with its alpha scaled, e.g. `color-mix(c 45%, transparent)`.
pub fn fade(color: Hsla, alpha: f32) -> Hsla {
    Hsla { a: color.a * alpha, ..color }
}

/// Keyboard keys as small chips, e.g. `Ctrl` `N`.
pub fn shortcut(keys: &[&str], palette: &Palette) -> Div {
    div().flex().flex_none().gap(r(3.)).children(keys.iter().map(|key| {
        div()
            .min_w(r(20.))
            .px(r(5.))
            .py(r(1.))
            .flex()
            .justify_center()
            .border_1()
            .border_color(palette.border)
            .rounded(r(5.))
            .bg(palette.bg)
            .text_color(palette.text_2)
            .text_size(r(11.5))
            .font_weight(gpui_kit::FontWeight::MEDIUM)
            .line_height(r(16.))
            .child(key.to_string())
    }))
}

/// A status mark per tone, so a state never rests on color alone
/// (`documents/StatusGlyph.tsx`). The running mark spins.
pub fn status_glyph(tone: StatusTone, size: f32, color: Hsla) -> gpui_kit::AnyElement {
    let name = match tone {
        StatusTone::Ready => "status-ready",
        StatusTone::Running => "status-running",
        StatusTone::Warning => "status-warning",
        StatusTone::Failed => "status-failed",
    };
    let svg = gpui_kit::svg().path(crate::assets::icon_path(name)).size(r(size)).flex_none().text_color(color);
    if tone == StatusTone::Running {
        svg.with_animation("status-spin", Animation::new(Duration::from_millis(1100)).repeat(), |svg, delta| {
            svg.with_transformation(Transformation::rotate(percentage(delta)))
        })
        .into_any_element()
    } else {
        svg.into_any_element()
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum StatusTone {
    Ready,
    Running,
    Warning,
    Failed,
}
