//! Cowriter's 16×16 line icons (`components/ui/Icons.tsx`), tinted with the
//! current text color.

use gpui_kit::{App, IntoElement, Pixels, RenderOnce, Styled, Svg, Window, px, svg};

use crate::assets::icon_path;

#[derive(IntoElement)]
pub struct Icon {
    name: &'static str,
    size: Pixels,
    color: Option<gpui_kit::Hsla>,
}

/// An icon by file name under `assets/icons/`, e.g. `icon("settings")`.
pub fn icon(name: &'static str) -> Icon {
    Icon { name, size: px(16.), color: None }
}

impl Icon {
    pub fn size(mut self, size: Pixels) -> Self {
        self.size = size;
        self
    }

    pub fn color(mut self, color: impl Into<gpui_kit::Hsla>) -> Self {
        self.color = Some(color.into());
        self
    }
}

impl RenderOnce for Icon {
    fn render(self, window: &mut Window, _: &mut App) -> impl IntoElement {
        let color = self.color.unwrap_or_else(|| window.text_style().color);
        let element: Svg = svg().path(icon_path(self.name)).size(self.size).flex_none().text_color(color);
        element
    }
}
