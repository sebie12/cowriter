//! Controls shared by the tabs: callouts, labelled fields, select-like
//! buttons, links, checkboxes, character counts and the confirm dialog
//! (`ui/ConfirmDialog.tsx`, `ui/CharacterCount.tsx`).

use std::rc::Rc;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, App, BoxShadow, Div, ElementId, FontWeight, InteractiveElement, IntoElement, MouseButton,
    ParentElement, SharedString, Stateful, StatefulInteractiveElement, Styled, Window, div, point, px, rgba,
};

use crate::instructions;
use crate::theme::{Palette, RADIUS_CONTROL, RADIUS_LG};
use crate::ui::FocusRing as _;
use crate::ui::{fade, icon, r};
use crate::views::settings::{ButtonKind, button};

pub type Handler = Rc<dyn Fn(&mut Window, &mut App)>;

pub fn callout(title: &str, text: String, accent: gpui_kit::Hsla, palette: &Palette) -> Div {
    div()
        .flex()
        .flex_col()
        .gap(r(4.))
        .px(r(12.))
        .py(r(10.))
        .rounded(r(10.))
        .border_1()
        .border_color(fade(accent, 0.45))
        .bg(fade(accent, 0.08))
        .text_size(r(12.5))
        .child(div().font_weight(FontWeight::SEMIBOLD).text_color(palette.text).child(title.to_owned()))
        .child(div().text_color(palette.text_2).child(text))
}

pub fn labelled(label: &'static str, control: impl IntoElement, palette: &Palette) -> Div {
    div()
        .flex()
        .flex_col()
        .gap(r(4.))
        .child(div().text_size(r(11.5)).text_color(palette.text_3).child(label))
        .child(control)
}

/// A select-like button that opens a menu.
pub fn dropdown_button(id: impl Into<ElementId>, label: String, palette: &Palette) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .h(r(30.))
        .min_w(r(140.))
        .px(r(10.))
        .flex()
        .items_center()
        .justify_between()
        .gap(r(8.))
        .rounded(r(RADIUS_CONTROL))
        .border_1()
        .border_color(palette.field_border)
        .bg(palette.field_bg)
        .text_size(r(13.))
        .text_color(palette.text)
        .cursor_pointer()
        .hover(move |s| s.border_color(palette.field_border_hover))
        .child(div().truncate().child(label))
        .child(icon("chevron-up-down").size(13.).color(palette.text_3))
}

pub fn link_button(id: ElementId, label: SharedString, palette: &Palette) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .flex_none()
        .self_start()
        .px(r(8.))
        .py(r(3.))
        .rounded(r(RADIUS_CONTROL))
        .text_size(r(12.5))
        .font_weight(FontWeight::SEMIBOLD)
        .text_color(palette.accent)
        .cursor_pointer()
        .hover(move |s| s.bg(fade(palette.accent, 0.12)))
        .child(label)
}

/// Help under a field, e.g. what the chosen value changes.
pub fn field_hint(text: impl Into<SharedString>, palette: &Palette) -> Div {
    div().text_size(r(12.)).line_height(r(17.)).text_color(palette.text_3).child(text.into())
}

/// The count near a field's limit, red once over it; nothing further from it.
pub fn character_count(text: &str, max: usize, palette: &Palette) -> Option<Div> {
    let (label, over) = instructions::character_count(instructions::text_length(text), max)?;
    Some(
        div()
            .flex_none()
            .text_size(r(12.))
            .text_color(if over { palette.status_failed } else { palette.text_3 })
            .when(over, |this| this.font_weight(FontWeight::SEMIBOLD))
            .child(label),
    )
}

/// A checkbox with its label; the caller adds `on_click`.
pub fn checkbox(
    id: impl Into<ElementId>,
    checked: bool,
    label: &'static str,
    disabled: bool,
    palette: &Palette,
) -> Stateful<Div> {
    let palette = *palette;
    div()
        .id(id)
        .flex()
        .items_center()
        .gap(r(6.))
        .text_size(r(12.))
        .text_color(palette.text_3)
        .map(|this| if disabled { this.opacity(0.55) } else { this.cursor_pointer() })
        .child(div().size(r(14.)).flex().items_center().justify_center().rounded(r(3.)).border_1().map(|this| {
            if checked {
                this.border_color(palette.accent)
                    .bg(palette.accent)
                    .child(icon("check").size(11.).color(palette.accent_ink))
            } else {
                this.border_color(palette.field_border).bg(palette.field_bg)
            }
        }))
        .child(label)
}

/// What a confirm dialog asks, with its two choices. The safe choice is
/// `cancel`; Escape and a click outside pick it too.
pub struct Confirm {
    pub title: SharedString,
    pub body: AnyElement,
    pub cancel_label: &'static str,
    pub confirm_label: &'static str,
    pub on_cancel: Handler,
    pub on_confirm: Handler,
}

pub fn confirm_dialog(confirm: Confirm, palette: &Palette) -> AnyElement {
    let Confirm { title, body, cancel_label, confirm_label, on_cancel, on_confirm } = confirm;
    let cancel_mask = on_cancel.clone();
    div()
        .absolute()
        .inset_0()
        .flex()
        .items_center()
        .justify_center()
        .p(r(24.))
        .child(
            div()
                .id("confirm-mask")
                .absolute()
                .inset_0()
                .bg(rgba(0x0505_079e))
                .on_mouse_down(MouseButton::Left, move |_, window, cx| cancel_mask(window, cx)),
        )
        .child(
            div()
                .id("confirm-dialog")
                .occlude()
                .w(r(440.))
                .flex()
                .flex_col()
                .gap(r(12.))
                .pt(r(22.))
                .px(r(22.))
                .pb(r(18.))
                .rounded(r(RADIUS_LG))
                .border_1()
                .border_color(palette.border)
                .bg(palette.dialog)
                .shadow(vec![BoxShadow {
                    color: fade(gpui_kit::black(), 0.4),
                    offset: point(px(0.), px(28.)),
                    blur_radius: px(70.),
                    spread_radius: px(0.),
                    inset: false,
                }])
                .text_color(palette.text)
                .child(div().text_size(r(16.)).font_weight(FontWeight::SEMIBOLD).child(title))
                .child(
                    div()
                        .flex()
                        .flex_col()
                        .gap(r(8.))
                        .text_size(r(13.5))
                        .line_height(r(20.))
                        .text_color(palette.text_2)
                        .child(body),
                )
                .child(
                    div()
                        .mt(r(4.))
                        .flex()
                        .justify_end()
                        .gap(r(8.))
                        .child(
                            button("confirm-cancel", cancel_label, ButtonKind::Secondary, false, palette)
                                .h(r(36.))
                                .px(r(14.))
                                .text_color(palette.text)
                                .focus_ring()
                                .on_click(move |_, window, cx| on_cancel(window, cx)),
                        )
                        .child(
                            button("confirm-confirm", confirm_label, ButtonKind::Danger, false, palette)
                                .h(r(36.))
                                .px(r(14.))
                                .bg(fade(palette.status_failed, 0.14))
                                .focus_ring()
                                .on_click(move |_, window, cx| on_confirm(window, cx)),
                        ),
                ),
        )
        .into_any_element()
}

/// A bulleted list for dialog bodies.
pub fn bullets(items: impl IntoIterator<Item = AnyElement>, palette: &Palette) -> Div {
    div().flex().flex_col().gap(r(3.)).pl(r(6.)).text_color(palette.text).children(items.into_iter().map(|item| {
        div().flex().gap(r(8.)).child(div().flex_none().child("•")).child(div().flex_1().min_w_0().child(item))
    }))
}
