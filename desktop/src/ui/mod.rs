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
