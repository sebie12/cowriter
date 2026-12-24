//! Cowriter's design tokens, ported from `frontend/src/styles.css`
//! (`--ds-*` and `--issue-*`, dark by default, light under
//! `prefers-color-scheme: light`).
//!
//! The palette is the single source: GPUI Kit's component theme is generated
//! from it, so Kit inputs, menus and popovers match Cowriter's own views.

use std::time::Duration;

use gpui_kit::component::{Theme, ThemeMode, ThemeRegistry};
use gpui_kit::{App, Global, Hsla, Pixels, Rgba, SharedString, Window, WindowAppearance, px, rgb, rgba};
use serde_json::json;

pub const UI_FONT: &str = "SN Pro";
pub const PROSE_FONT: &str = "Atkinson Hyperlegible";
pub const WORDMARK_FONT: &str = "Miniver";

/// Radii and fixed sizes in CSS pixels; views pass them through `ui::r`.
pub const RADIUS_SM: f32 = 5.;
pub const RADIUS_CONTROL: f32 = 7.;
pub const RADIUS_MD: f32 = 8.;
pub const RADIUS_PANE: f32 = 10.;
pub const RADIUS_LG: f32 = 12.;
pub const RADIUS_CARD: f32 = 14.;

pub const HEADER_HEIGHT: f32 = 42.;
pub const SIDEBAR_WIDTH: f32 = 248.;
pub const SIDEBAR_RAIL_WIDTH: f32 = 56.;
/// Below this window width the sidebar collapses on its own.
pub const SIDEBAR_AUTO_COLLAPSE_WIDTH: Pixels = px(900.);

/// `cubic-bezier(0.22, 1, 0.36, 1)`, the app's main ease-out.
pub fn ease_out_quint(t: f32) -> f32 {
    1. - (1. - t).powi(5)
}

/// `cubic-bezier(0.16, 1, 0.3, 1)`, the slower settle.
pub fn ease_out_expo(t: f32) -> f32 {
    if t >= 1. { 1. } else { 1. - 2f32.powf(-10. * t) }
}

pub const HOVER_TRANSITION: Duration = Duration::from_millis(120);
pub const PANEL_TRANSITION: Duration = Duration::from_millis(160);

#[derive(Clone, Copy, Debug)]
pub struct IssueColors {
    pub ink: Hsla,
    pub background: Hsla,
}

#[derive(Clone, Copy, Debug)]
pub struct Palette {
    pub dark: bool,
    pub bg: Hsla,
    pub sidebar: Hsla,
    pub elevated: Hsla,
    pub hover: Hsla,
    pub active: Hsla,
    pub border: Hsla,
    pub border_soft: Hsla,
    pub border_alpha: Hsla,
    pub border_alpha_strong: Hsla,
    pub text: Hsla,
    pub text_2: Hsla,
    pub text_3: Hsla,
    pub focus: Hsla,
    pub accent: Hsla,
    pub accent_ink: Hsla,
    pub danger: Hsla,
    pub danger_surface: Hsla,
    pub danger_border: Hsla,
    pub status_running: Hsla,
    pub status_completed: Hsla,
    pub status_failed: Hsla,
    pub status_pending: Hsla,
    pub status_warning: Hsla,
    pub field_bg: Hsla,
    pub field_border: Hsla,
    pub field_border_hover: Hsla,
    pub wordmark: Hsla,
    pub close_hover: Hsla,
    pub close_hover_ink: Hsla,
    /// Dialog surfaces (Settings) and their border.
    pub dialog: Hsla,
    pub dialog_border: Hsla,
    pub shadow: Hsla,
    pub spelling: IssueColors,
    pub grammar: IssueColors,
    pub claim: IssueColors,
    pub style: IssueColors,
    /// Claims a source backs up ("Check sources").
    pub source: IssueColors,
}

fn hex(value: u32) -> Hsla {
    rgb(value).into()
}

/// `rgb(r g b / alpha%)`.
fn alpha(value: u32, percent: u32) -> Hsla {
    rgba((value << 8) | (percent * 255 / 100)).into()
}

impl Palette {
    pub fn dark() -> Self {
        Self {
            dark: true,
            bg: hex(0x171719),
            sidebar: hex(0x111113),
            elevated: hex(0x202023),
            hover: hex(0x27272b),
            active: hex(0x2d2d32),
            border: hex(0x303036),
            border_soft: hex(0x28282d),
            border_alpha: alpha(0xffffff, 8),
            border_alpha_strong: alpha(0xffffff, 13),
            text: hex(0xe7e7e9),
            text_2: hex(0xb2b2ba),
            text_3: hex(0x92929c),
            focus: hex(0x9bbcff),
            accent: hex(0x9bbcff),
            accent_ink: hex(0x111113),
            danger: hex(0xe2a0a0),
            danger_surface: hex(0x291b1e),
            danger_border: hex(0x623b40),
            status_running: hex(0xa8c7ff),
            status_completed: hex(0x91d5a4),
            status_failed: hex(0xe2a0a0),
            status_pending: hex(0xb2b2ba),
            status_warning: hex(0xe3c27a),
            field_bg: hex(0x171719),
            field_border: hex(0x71717c),
            field_border_hover: hex(0x8a8a95),
            wordmark: hex(0xf3f3f4),
            close_hover: hex(0xc4473f),
            close_hover_ink: hex(0xffffff),
            dialog: hex(0x1b1b1e),
            dialog_border: hex(0x38383f),
            shadow: alpha(0x000000, 32),
            spelling: IssueColors { ink: hex(0x78aeff), background: alpha(0x78aeff, 16) },
            grammar: IssueColors { ink: hex(0xc7a2ff), background: alpha(0xc7a2ff, 14) },
            claim: IssueColors { ink: hex(0xf2c94c), background: alpha(0xf2c94c, 18) },
            style: IssueColors { ink: hex(0xa0a0aa), background: alpha(0xa0a0aa, 10) },
            source: IssueColors { ink: hex(0x91d5a4), background: alpha(0x91d5a4, 14) },
        }
    }

    pub fn light() -> Self {
        Self {
            dark: false,
            bg: hex(0xf5f5f7),
            sidebar: hex(0xeeeef1),
            elevated: hex(0xffffff),
            hover: hex(0xe3e3e8),
            active: hex(0xd9d9e0),
            border: hex(0xc8c8d0),
            border_soft: hex(0xd8d8de),
            border_alpha: alpha(0x000000, 9),
            border_alpha_strong: alpha(0x000000, 15),
            text: hex(0x242428),
            text_2: hex(0x494952),
            text_3: hex(0x5f5f69),
            focus: hex(0x076bd8),
            accent: hex(0x1f63d6),
            accent_ink: hex(0xffffff),
            danger: hex(0xa12c35),
            danger_surface: hex(0xfbeff0),
            danger_border: hex(0xe3b8bc),
            status_running: hex(0x245ea8),
            status_completed: hex(0x1f6b3b),
            status_failed: hex(0xa12c35),
            status_pending: hex(0x5f5f69),
            status_warning: hex(0x85590a),
            field_bg: hex(0xf5f5f7),
            field_border: hex(0x8a8a94),
            field_border_hover: hex(0x6e6e78),
            wordmark: hex(0x242428),
            close_hover: hex(0xc4473f),
            close_hover_ink: hex(0xffffff),
            dialog: hex(0xffffff),
            dialog_border: hex(0xd4d4da),
            shadow: alpha(0x000000, 16),
            spelling: IssueColors { ink: hex(0x1f63d6), background: alpha(0x1f63d6, 12) },
            grammar: IssueColors { ink: hex(0x7a45cf), background: alpha(0x7a45cf, 10) },
            claim: IssueColors { ink: hex(0xa87400), background: alpha(0xffc400, 30) },
            style: IssueColors { ink: hex(0x66666f), background: alpha(0x66666f, 8) },
            source: IssueColors { ink: hex(0x1f6b3b), background: alpha(0x2e9e57, 14) },
        }
    }

    pub fn for_appearance(appearance: WindowAppearance) -> Self {
        match appearance {
            WindowAppearance::Light | WindowAppearance::VibrantLight => Self::light(),
            WindowAppearance::Dark | WindowAppearance::VibrantDark => Self::dark(),
        }
    }

    pub fn editor_white() -> Self {
        Self {
            dark: false,
            bg: hex(0xffffff),
            sidebar: hex(0xf6f6f8),
            elevated: hex(0xffffff),
            hover: hex(0xededf1),
            active: hex(0xe2e2e8),
            border: hex(0xd4d4dc),
            border_soft: hex(0xe8e8ee),
            text: hex(0x1a1a1e),
            text_2: hex(0x45454e),
            text_3: hex(0x70707c),
            focus: hex(0x2563eb),
            accent: hex(0x1d4ed8),
            accent_ink: hex(0xffffff),
            status_running: hex(0x2563eb),
            status_completed: hex(0x15803d),
            status_warning: hex(0xb45309),
            ..Self::light()
        }
    }

    pub fn editor_sepia() -> Self {
        Self {
            dark: false,
            bg: hex(0xfaf6ee),
            sidebar: hex(0xf2ece0),
            elevated: hex(0xfffdf9),
            hover: hex(0xeae2d2),
            active: hex(0xdfd5c1),
            border: hex(0xd5cab6),
            border_soft: hex(0xe6dece),
            text: hex(0x29231b),
            text_2: hex(0x554b3e),
            text_3: hex(0x807362),
            focus: hex(0x9a5b13),
            accent: hex(0x8c4f0f),
            accent_ink: hex(0xffffff),
            status_running: hex(0x8c4f0f),
            status_completed: hex(0x2f6b3c),
            status_warning: hex(0xa15c07),
            ..Self::light()
        }
    }

    pub fn for_editor(choice: EditorThemeChoice, app_palette: Palette) -> Self {
        match choice {
            EditorThemeChoice::White => Self::editor_white(),
            EditorThemeChoice::Sepia => Self::editor_sepia(),
            EditorThemeChoice::Dark => Self::dark(),
            EditorThemeChoice::MatchApp => app_palette,
        }
    }

    /// The GPUI Kit theme for this palette, as a `ThemeConfig` JSON object.
    fn kit_theme(&self, name: &str) -> serde_json::Value {
        let c = |color: Hsla| css(color);
        let selection = Hsla { a: if self.dark { 0.32 } else { 0.24 }, ..self.accent };
        let colors: serde_json::Map<String, serde_json::Value> = [
            ("background", c(self.bg)),
            ("foreground", c(self.text)),
            ("border", c(self.border)),
            ("caret", c(self.text)),
            ("ring", c(self.focus)),
            ("selection.background", c(selection)),
            ("muted.background", c(self.hover)),
            ("muted.foreground", c(self.text_3)),
            ("accent.background", c(self.hover)),
            ("accent.foreground", c(self.text)),
            ("popover.background", c(self.elevated)),
            ("popover.foreground", c(self.text)),
            ("primary.background", c(self.accent)),
            ("primary.hover.background", c(self.focus)),
            ("primary.active.background", c(self.accent)),
            ("primary.foreground", c(self.accent_ink)),
            ("secondary.background", c(self.hover)),
            ("secondary.hover.background", c(self.active)),
            ("secondary.active.background", c(self.active)),
            ("secondary.foreground", c(self.text)),
            ("danger.background", c(self.danger)),
            ("danger.foreground", c(self.accent_ink)),
            ("warning.background", c(self.status_warning)),
            ("warning.foreground", c(self.accent_ink)),
            ("success.background", c(self.status_completed)),
            ("success.foreground", c(self.accent_ink)),
            ("info.background", c(self.status_running)),
            ("info.foreground", c(self.accent_ink)),
            ("input.border", c(self.field_border)),
            ("link", c(self.accent)),
            ("link.hover", c(self.focus)),
            ("link.active", c(self.accent)),
            ("list.background", c(self.bg)),
            ("list.hover.background", c(self.hover)),
            ("list.active.background", c(self.active)),
            ("list.active.border", c(self.focus)),
            ("list.even.background", c(self.bg)),
            ("list.head.background", c(self.elevated)),
            ("table.background", c(self.bg)),
            ("table.head.background", c(self.elevated)),
            ("table.head.foreground", c(self.text_2)),
            ("table.row.border", c(self.border_soft)),
            ("table.hover.background", c(self.hover)),
            ("table.even.background", c(self.bg)),
            ("sidebar.background", c(self.sidebar)),
            ("sidebar.foreground", c(self.text)),
            ("sidebar.border", c(self.border_soft)),
            ("sidebar.accent.background", c(self.hover)),
            ("sidebar.accent.foreground", c(self.text)),
            ("sidebar.primary.background", c(self.active)),
            ("sidebar.primary.foreground", c(self.text)),
            ("tab.background", c(self.bg)),
            ("tab.active.background", c(self.active)),
            ("tab.foreground", c(self.text_2)),
            ("tab.active.foreground", c(self.text)),
            ("tab_bar.background", c(self.bg)),
            ("title_bar.background", c(self.bg)),
            ("title_bar.border", c(self.border_soft)),
            ("window.border", c(self.border)),
            ("overlay", c(Hsla { a: 0.45, ..hex(0x000000) })),
            ("progress_bar.background", c(self.accent)),
            ("skeleton.background", c(self.hover)),
            ("switch.background", c(self.field_border)),
            ("slider.bar.background", c(self.accent)),
            ("slider.thumb.background", c(self.elevated)),
            ("scrollbar.background", c(Hsla::transparent_black())),
            ("scrollbar.thumb.background", c(Hsla { a: 0.45, ..self.text_3 })),
            ("scrollbar.thumb.hover.background", c(self.text_3)),
            ("drag_border", c(self.focus)),
            ("drop_target.background", c(Hsla { a: 0.14, ..self.accent })),
        ]
        .into_iter()
        .map(|(key, value)| (key.to_owned(), serde_json::Value::String(value)))
        .collect();
        json!({
            "name": name,
            "mode": if self.dark { "dark" } else { "light" },
            "font.family": UI_FONT,
            "font.size": 13,
            "radius": 7,
            "radius.lg": 12,
            "shadow": true,
            "colors": colors,
        })
    }
}

/// `#rrggbbaa`, the color form GPUI Kit's theme files read.
fn css(color: Hsla) -> String {
    let Rgba { r, g, b, a } = color.to_rgb();
    let byte = |value: f32| (value.clamp(0., 1.) * 255.).round() as u8;
    format!("#{:02x}{:02x}{:02x}{:02x}", byte(r), byte(g), byte(b), byte(a))
}

const DARK_THEME: &str = "Cowriter Dark";
const LIGHT_THEME: &str = "Cowriter Light";

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum EditorThemeChoice {
    #[default]
    White,
    Sepia,
    Dark,
    MatchApp,
}

impl EditorThemeChoice {
    pub const ALL: [EditorThemeChoice; 4] = [Self::White, Self::Sepia, Self::Dark, Self::MatchApp];

    pub fn label(self) -> &'static str {
        match self {
            Self::White => "White",
            Self::Sepia => "Warm paper",
            Self::Dark => "Dark",
            Self::MatchApp => "Match app",
        }
    }

    pub fn short_label(self) -> &'static str {
        match self {
            Self::White => "White",
            Self::Sepia => "Warm",
            Self::Dark => "Dark",
            Self::MatchApp => "App",
        }
    }
}

pub struct ChosenEditorTheme(pub EditorThemeChoice);

impl Global for ChosenEditorTheme {}

pub struct ActiveEditorPalette(pub Palette);

impl Global for ActiveEditorPalette {}

struct VisualSerifFont(SharedString);

impl Global for VisualSerifFont {}

pub fn resolve_serif_family(available: &[String]) -> String {
    let candidates = [
        "Times New Roman",
        "Times",
        "Liberation Serif",
        "Nimbus Roman",
        "TeX Gyre Termes",
        "Noto Serif",
        "DejaVu Serif",
        "Georgia",
    ];
    for candidate in candidates {
        if let Some(found) = available.iter().find(|name| name.eq_ignore_ascii_case(candidate)) {
            return found.clone();
        }
    }
    PROSE_FONT.to_owned()
}

pub fn visual_serif_font(cx: &App) -> SharedString {
    cx.try_global::<VisualSerifFont>().map_or_else(|| SharedString::from(PROSE_FONT), |f| f.0.clone())
}

pub struct ActivePalette(pub Palette);

impl Global for ActivePalette {}

pub trait PaletteExt {
    fn palette(&self) -> &Palette;
    fn editor_palette(&self) -> &Palette;
}

impl PaletteExt for App {
    fn palette(&self) -> &Palette {
        &self.global::<ActivePalette>().0
    }

    fn editor_palette(&self) -> &Palette {
        &self.global::<ActiveEditorPalette>().0
    }
}

/// Registers the fonts and both Kit themes. Call once, after `gpui_kit::init`.
pub fn init(cx: &mut App) {
    if let Err(error) = cx.text_system().add_fonts(crate::assets::fonts()) {
        eprintln!("cowriter: could not load the bundled fonts: {error}");
    }
    let themes = json!({
        "name": "Cowriter",
        "author": "Cowriter",
        "themes": [Palette::dark().kit_theme(DARK_THEME), Palette::light().kit_theme(LIGHT_THEME)],
    });
    let registry = ThemeRegistry::global_mut(cx);
    if let Err(error) = registry.load_themes_from_str(&themes.to_string()) {
        eprintln!("cowriter: could not load the theme: {error}");
    }
    let dark = registry.themes().get(DARK_THEME).cloned();
    let light = registry.themes().get(LIGHT_THEME).cloned();
    Theme::update(cx, |theme| {
        if let Some(dark) = dark {
            theme.dark_theme = dark;
        }
        if let Some(light) = light {
            theme.light_theme = light;
        }
    });
    let available = cx.text_system().all_font_names();
    cx.set_global(VisualSerifFont(SharedString::from(resolve_serif_family(&available))));
    cx.set_global(ActivePalette(Palette::dark()));
    cx.set_global(ChosenEditorTheme(EditorThemeChoice::White));
    cx.set_global(ActiveEditorPalette(Palette::editor_white()));
}

/// The theme chosen in Settings → Appearance.
#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ThemeChoice {
    /// Follow the system's light or dark setting.
    #[default]
    System,
    Light,
    Dark,
    /// A theme file in the themes folder, by name (`custom_theme`).
    Custom(String),
}

impl ThemeChoice {
    pub const BUILT_IN: [ThemeChoice; 3] = [ThemeChoice::System, ThemeChoice::Light, ThemeChoice::Dark];
}

/// What [`sync_appearance`] applies: the choice, and a custom theme's palette
/// (`None` while a custom theme can't be read: the system's look stands in).
#[derive(Clone, Default)]
pub struct ChosenTheme {
    pub choice: ThemeChoice,
    pub custom: Option<Palette>,
}

impl Global for ChosenTheme {}

/// Applies the chosen theme (or the window's appearance) to the palette and
/// the Kit theme. `COWRITER_APPEARANCE=light` (or `dark`) overrides both.
pub fn sync_appearance(window: &mut Window, cx: &mut App) {
    let chosen = cx.try_global::<ChosenTheme>().cloned().unwrap_or_default();
    let palette = match (std::env::var("COWRITER_APPEARANCE").as_deref().map(str::trim), &chosen.choice) {
        (Ok("light"), _) | (_, ThemeChoice::Light) => Palette::light(),
        (Ok("dark"), _) | (_, ThemeChoice::Dark) => Palette::dark(),
        (_, ThemeChoice::Custom(_)) if chosen.custom.is_some() => chosen.custom.unwrap_or_else(Palette::dark),
        _ => Palette::for_appearance(window.appearance()),
    };
    let editor_choice = cx.try_global::<ChosenEditorTheme>().map(|c| c.0).unwrap_or_default();
    crate::ui::FOCUS_COLOR.with(|c| c.set(palette.focus));
    let mode = if palette.dark { ThemeMode::Dark } else { ThemeMode::Light };
    cx.set_global(ActivePalette(palette));
    cx.set_global(ActiveEditorPalette(Palette::for_editor(editor_choice, palette)));
    Theme::change(mode, Some(window), cx);
    window.refresh();
}

/// The system's monospace family, as the kit resolved it (GPUI matches family
/// names literally, so the generic name "monospace" finds nothing).
pub fn mono_font(cx: &gpui_kit::App) -> gpui_kit::SharedString {
    use gpui_kit::component::ActiveTheme as _;
    cx.theme().mono_font_family.clone()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn css_round_trips_hex() {
        assert_eq!(css(hex(0x9bbcff)), "#9bbcffff");
        assert_eq!(css(alpha(0xffffff, 8)), "#ffffff14");
    }

    #[test]
    fn easing_ends() {
        assert_eq!(ease_out_quint(0.), 0.);
        assert_eq!(ease_out_quint(1.), 1.);
        assert_eq!(ease_out_expo(1.), 1.);
    }

    #[test]
    fn resolves_serif_family_with_fallbacks() {
        let with_tnr = vec!["SN Pro".into(), "Liberation Serif".into(), "times new roman".into()];
        assert_eq!(resolve_serif_family(&with_tnr), "times new roman");

        let linux_only = vec!["SN Pro".into(), "Liberation Serif".into(), "DejaVu Serif".into()];
        assert_eq!(resolve_serif_family(&linux_only), "Liberation Serif");

        let none = vec!["SN Pro".into(), "Atkinson Hyperlegible".into()];
        assert_eq!(resolve_serif_family(&none), PROSE_FONT);
    }

    #[test]
    fn editor_palette_defaults_to_white_and_can_match_app() {
        let app_dark = Palette::dark();
        let white = Palette::for_editor(EditorThemeChoice::White, app_dark);
        assert_eq!(css(white.bg), "#ffffffff");
        assert!(!white.dark);
        let matched = Palette::for_editor(EditorThemeChoice::MatchApp, app_dark);
        assert_eq!(css(matched.bg), css(app_dark.bg));
        assert!(matched.dark);
    }
}
