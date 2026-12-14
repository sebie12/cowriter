//! Custom themes: terminal colour schemes in Ghostty's format, one file per
//! theme in the `cowriter/themes` folder of the system's config directory
//! (`~/.config` on Linux, `~/Library/Application Support` on macOS,
//! `%APPDATA%` on Windows), named after the file:
//!
//! ```text
//! background = #282a36
//! foreground = #f8f8f2
//! selection-background = #44475a
//! palette = 4=#bd93f9
//! ```
//!
//! `background` and `foreground` are required; the 16 `palette` colours (the
//! ANSI ones) and the rest are optional. The app's palette is derived from
//! them: surfaces, borders and text shades are blends of background and
//! foreground, the accent is ANSI blue, statuses use red, green and yellow,
//! and the proofreading issues blue, magenta, yellow and bright black.

use std::path::{Path, PathBuf};

use gpui_kit::{Hsla, Rgba};

use crate::theme::{IssueColors, Palette};

/// The colours a theme file sets.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct TerminalTheme {
    pub background: Option<Rgba>,
    pub foreground: Option<Rgba>,
    pub selection_background: Option<Rgba>,
    pub cursor: Option<Rgba>,
    pub ansi: [Option<Rgba>; 16],
}

/// A theme file in the themes folder: its name, and its palette or what's wrong with it.
#[derive(Clone, Debug)]
pub struct ThemeFile {
    pub name: String,
    pub palette: Result<Palette, String>,
}

/// `#rrggbb`, `rrggbb` or `#rgb`.
fn parse_color(text: &str) -> Option<Rgba> {
    let hex = text.trim().trim_start_matches('#');
    let value = match hex.len() {
        6 => u32::from_str_radix(hex, 16).ok()?,
        3 => {
            let short = u32::from_str_radix(hex, 16).ok()?;
            let (r, g, b) = ((short >> 8) & 0xf, (short >> 4) & 0xf, short & 0xf);
            ((r * 0x11) << 16) | ((g * 0x11) << 8) | (b * 0x11)
        }
        _ => return None,
    };
    Some(gpui_kit::rgb(value))
}

/// Reads a theme file. Unknown keys and comments (`#`) are ignored; a line that
/// can't be read is an error naming it.
pub fn parse(text: &str) -> Result<TerminalTheme, String> {
    let mut theme = TerminalTheme::default();
    // Some Windows editors (Notepad) start UTF-8 files with a byte order mark.
    let text = text.strip_prefix('\u{feff}').unwrap_or(text);
    for (number, line) in text.lines().enumerate() {
        let line = line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let bad = || format!("Line {} isn't a colour setting: “{line}”", number + 1);
        let (key, value) = line.split_once('=').ok_or_else(bad)?;
        let (key, value) = (key.trim(), value.trim());
        let slot = match key {
            "background" => &mut theme.background,
            "foreground" => &mut theme.foreground,
            "selection-background" => &mut theme.selection_background,
            "cursor-color" => &mut theme.cursor,
            "palette" => {
                let (index, color) = value.split_once('=').ok_or_else(bad)?;
                let index: usize = index.trim().parse().map_err(|_| bad())?;
                // Ghostty allows 256 entries; only the 16 ANSI colours are used.
                if index >= 16 {
                    continue;
                }
                theme.ansi[index] = Some(parse_color(color).ok_or_else(bad)?);
                continue;
            }
            _ => continue,
        };
        *slot = Some(parse_color(value).ok_or_else(bad)?);
    }
    if theme.background.is_none() || theme.foreground.is_none() {
        return Err("It needs both a background and a foreground colour.".into());
    }
    Ok(theme)
}

/// Relative luminance (WCAG), 0 for black to 1 for white.
fn luminance(color: Rgba) -> f32 {
    let channel = |c: f32| if c <= 0.04045 { c / 12.92 } else { ((c + 0.055) / 1.055).powf(2.4) };
    0.2126 * channel(color.r) + 0.7152 * channel(color.g) + 0.0722 * channel(color.b)
}

fn contrast(a: Rgba, b: Rgba) -> f32 {
    let (la, lb) = (luminance(a), luminance(b));
    (la.max(lb) + 0.05) / (la.min(lb) + 0.05)
}

/// `t` of `a` blended into `b`.
fn blend(a: Rgba, b: Rgba, t: f32) -> Hsla {
    crate::ui::mix(a.into(), b.into(), t)
}

fn with_alpha(color: Rgba, alpha: f32) -> Hsla {
    Rgba { a: alpha, ..color }.into()
}

impl TerminalTheme {
    /// The app palette for this theme, starting from the built-in light or dark
    /// one for anything the file doesn't decide.
    pub fn palette(&self) -> Palette {
        let bg = self.background.unwrap_or(gpui_kit::rgb(0x171719));
        let fg = self.foreground.unwrap_or(gpui_kit::rgb(0xe7e7e9));
        let dark = luminance(bg) < luminance(fg);
        let base = if dark { Palette::dark() } else { Palette::light() };
        let ansi = |index: usize, fallback: Hsla| self.ansi[index].map_or(fallback, Hsla::from);
        // An ANSI colour readable on the background, or the base palette's.
        let readable = |indexes: &[usize], fallback: Hsla| {
            indexes.iter().filter_map(|i| self.ansi[*i]).find(|c| contrast(*c, bg) >= 3.).map_or(fallback, Hsla::from)
        };
        let black = gpui_kit::rgb(0x000000);
        let accent = readable(&[4, 12], base.accent);
        let accent_rgba = accent.to_rgb();
        // Text on the accent: whichever of background and foreground reads better.
        let accent_ink = if contrast(accent_rgba, bg) >= contrast(accent_rgba, fg) { bg.into() } else { fg.into() };
        let danger = readable(&[1, 9], base.danger);
        let issue = |ink: Hsla, alpha: f32| IssueColors { ink, background: Rgba { a: alpha, ..ink.to_rgb() }.into() };
        Palette {
            dark,
            bg: bg.into(),
            // The sidebar sits a little further from the text than the page.
            sidebar: blend(black, bg, if dark { 0.18 } else { 0.035 }),
            elevated: blend(fg, bg, 0.05),
            hover: blend(fg, bg, 0.08),
            active: blend(fg, bg, 0.12),
            border: blend(fg, bg, 0.15),
            border_soft: blend(fg, bg, 0.10),
            border_alpha: with_alpha(fg, 0.08),
            border_alpha_strong: with_alpha(fg, 0.13),
            text: fg.into(),
            text_2: blend(fg, bg, 0.74),
            text_3: blend(fg, bg, 0.58),
            focus: accent,
            accent,
            accent_ink,
            danger,
            danger_surface: crate::ui::mix(danger, bg.into(), 0.12),
            danger_border: crate::ui::mix(danger, bg.into(), 0.4),
            status_running: accent,
            status_completed: readable(&[2, 10], base.status_completed),
            status_failed: danger,
            status_pending: blend(fg, bg, 0.74),
            status_warning: readable(&[3, 11], base.status_warning),
            field_bg: bg.into(),
            field_border: blend(fg, bg, 0.42),
            field_border_hover: blend(fg, bg, 0.55),
            wordmark: fg.into(),
            dialog: blend(fg, bg, 0.03),
            dialog_border: blend(fg, bg, 0.18),
            spelling: issue(readable(&[4, 12], base.spelling.ink), 0.16),
            grammar: issue(readable(&[5, 13], base.grammar.ink), 0.14),
            claim: issue(readable(&[3, 11], base.claim.ink), 0.18),
            style: issue(ansi(8, base.style.ink), 0.12),
            source: issue(readable(&[2, 10], base.source.ink), 0.14),
            ..base
        }
    }
}

/// `cowriter/themes` in the system's config directory.
pub fn themes_dir() -> Option<PathBuf> {
    dirs::config_dir().map(|dir| dir.join("cowriter").join("themes"))
}

/// The theme called `name`, read from the themes folder.
pub fn load(name: &str) -> Result<Palette, String> {
    let dir = themes_dir().ok_or("No configuration folder on this system.")?;
    read_file(&dir.join(name))
}

fn read_file(path: &Path) -> Result<Palette, String> {
    let text = std::fs::read_to_string(path).map_err(|error| format!("Couldn't read the file: {error}"))?;
    parse(&text).map(|theme| theme.palette())
}

/// Every theme in the themes folder, by name. Hidden files are skipped.
pub fn list() -> Vec<ThemeFile> {
    let Some(dir) = themes_dir() else { return Vec::new() };
    let Ok(entries) = std::fs::read_dir(&dir) else { return Vec::new() };
    let mut themes: Vec<ThemeFile> = entries
        .filter_map(Result::ok)
        .filter(|entry| entry.file_type().is_ok_and(|t| t.is_file()))
        .filter_map(|entry| {
            let name = entry.file_name().to_str()?.to_owned();
            (!name.starts_with('.')).then(|| ThemeFile { palette: read_file(&entry.path()), name })
        })
        .collect();
    themes.sort_by_key(|theme| theme.name.to_lowercase());
    themes
}

/// Copies a theme file into the themes folder; returns its name there.
pub fn import(path: &Path) -> Result<String, String> {
    let text = std::fs::read_to_string(path).map_err(|error| format!("Couldn't read the file: {error}"))?;
    parse(&text)?;
    let dir = themes_dir().ok_or("No configuration folder on this system.")?;
    std::fs::create_dir_all(&dir).map_err(|error| format!("Couldn't create the themes folder: {error}"))?;
    let name = path.file_name().and_then(|n| n.to_str()).ok_or("The file has no usable name.")?.to_owned();
    std::fs::write(dir.join(&name), text).map_err(|error| format!("Couldn't copy the theme: {error}"))?;
    Ok(name)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Colours match within rounding (they pass through HSL).
    fn same(color: Hsla, hex: u32) {
        let (a, b) = (color.to_rgb(), gpui_kit::rgb(hex));
        let close = |x: f32, y: f32| (x - y).abs() <= 2. / 255.;
        assert!(close(a.r, b.r) && close(a.g, b.g) && close(a.b, b.b), "{a:?} is not #{hex:06x}");
    }

    const DRACULA: &str = "background = #282a36
foreground = #f8f8f2
selection-background = #44475a
selection-foreground = #f8f8f2
cursor-color = #f8f8f2
cursor-text = #282a36
palette = 0=#21222c
palette = 1=#ff5555
palette = 2=#50fa7b
palette = 3=#f1fa8c
palette = 4=#bd93f9
palette = 5=#ff79c6
palette = 6=#8be9fd
palette = 7=#f8f8f2
palette = 8=#6272a4
palette = 9=#ff6e6e
palette = 10=#69ff94
palette = 11=#ffffa5
palette = 12=#d6acff
palette = 13=#ff92df
palette = 14=#a4ffff
palette = 15=#ffffff
";

    #[test]
    fn reads_a_ghostty_theme() {
        let theme = parse(DRACULA).unwrap();
        assert_eq!(theme.background, Some(gpui_kit::rgb(0x282a36)));
        assert_eq!(theme.ansi[4], Some(gpui_kit::rgb(0xbd93f9)));
        assert!(theme.ansi.iter().all(Option::is_some));
        let palette = theme.palette();
        assert!(palette.dark);
        same(palette.bg, 0x282a36);
        same(palette.accent, 0xbd93f9);
        same(palette.danger, 0xff5555);
        // Purple accent on a dark page: its text is the dark background.
        same(palette.accent_ink, 0x282a36);
    }

    #[test]
    fn light_themes_and_short_files() {
        let palette = parse("# Paper\nbackground = #fafafa\nforeground = #222\n").unwrap().palette();
        assert!(!palette.dark);
        // No ANSI colours: the built-in light accent.
        assert_eq!(palette.accent, Palette::light().accent);
    }

    #[test]
    fn windows_files_read_too() {
        // A byte order mark and CRLF line endings, as Notepad saves them.
        let theme = parse("\u{feff}background = #282a36\r\nforeground = #f8f8f2\r\npalette = 4=#bd93f9\r\n").unwrap();
        same(theme.palette().bg, 0x282a36);
        same(theme.palette().accent, 0xbd93f9);
    }

    #[test]
    fn unreadable_files_say_why() {
        assert!(parse("foreground = #ffffff\n").unwrap_err().contains("background"));
        assert!(parse("background = #000\nforeground = blue\n").unwrap_err().contains("Line 2"));
        assert!(parse("background #000\n").unwrap_err().contains("Line 1"));
        // Unknown keys and 256-colour entries are fine.
        assert!(parse("background = #000\nforeground = #fff\nfont-size = 12\npalette = 200=#123456\n").is_ok());
    }

    #[test]
    fn unreadable_accents_fall_back() {
        // ANSI blue that vanishes on the background: the bright one is used instead.
        let theme =
            parse("background = #000080\nforeground = #ffffff\npalette = 4=#000090\npalette = 12=#88aaff\n").unwrap();
        same(theme.palette().accent, 0x88aaff);
    }
}
