//! Tooltip content (`components/ui/Tooltip.tsx`): an optional bold title,
//! a line of text, and a shortcut.

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyView, App, AppContext as _, BoxShadow, Context, FontWeight, IntoElement, ParentElement, Render, SharedString,
    Styled, Window, div, point, px,
};

use gpui_kit::AnimationExt as _;

use crate::theme::{PaletteExt, UI_FONT};
use crate::ui::{r, shortcut};

#[derive(Clone, Default)]
pub struct Tip {
    title: Option<SharedString>,
    text: Option<SharedString>,
    warning: Option<SharedString>,
    keys: Vec<SharedString>,
}

impl Tip {
    pub fn text(text: impl Into<SharedString>) -> Self {
        Self { text: Some(text.into()), ..Default::default() }
    }

    pub fn title(mut self, title: impl Into<SharedString>) -> Self {
        self.title = Some(title.into());
        self
    }

    pub fn maybe_title(mut self, title: Option<impl Into<SharedString>>) -> Self {
        self.title = title.map(Into::into);
        self
    }

    pub fn warning(mut self, warning: impl Into<SharedString>) -> Self {
        self.warning = Some(warning.into());
        self
    }

    pub fn keys(mut self, keys: &[&str]) -> Self {
        self.keys = keys.iter().map(|key| SharedString::from(key.to_string())).collect();
        self
    }

    /// A builder for `.tooltip(...)` on an element.
    pub fn build(self) -> impl Fn(&mut Window, &mut App) -> AnyView + 'static {
        move |_, cx| cx.new(|_| self.clone()).into()
    }
}

impl Render for Tip {
    fn render(&mut self, _: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        let palette = *cx.palette();
        let keys: Vec<&str> = self.keys.iter().map(|key| key.as_ref()).collect();
        div()
            .font_family(UI_FONT)
            .max_w(r(260.))
            .flex()
            .flex_col()
            .gap(r(4.))
            .px(r(10.))
            .py(r(7.))
            .rounded(r(8.))
            .border_1()
            .border_color(palette.border)
            .bg(palette.elevated)
            .text_color(palette.text_2)
            .text_size(r(12.5))
            .line_height(r(17.))
            .shadow(vec![BoxShadow {
                color: palette.shadow,
                offset: point(px(0.), px(6.)),
                blur_radius: px(20.),
                spread_radius: px(0.),
                inset: false,
            }])
            .when_some(self.title.clone(), |this, title| {
                this.child(div().text_color(palette.text).font_weight(FontWeight::SEMIBOLD).child(title))
            })
            .when_some(self.text.clone(), |this, text| this.child(div().child(text)))
            .when_some(self.warning.clone(), |this, warning| {
                this.child(div().text_color(palette.status_warning).child(warning))
            })
            .when(!keys.is_empty(), |this| this.child(shortcut(&keys, &palette)))
            // `sidebar-tooltip-in`: a quick fade while it settles 4 px into place.
            .relative()
            .with_animation("tooltip-in", crate::motion::EASE_OUT_QUICK.animation(140), |tip, t| {
                tip.opacity(t).left(px(-4. * (1. - t)))
            })
    }
}
