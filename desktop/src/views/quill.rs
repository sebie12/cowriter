//! The start screen's quill and inkwell in text (`components/ui/AsciiQuill.tsx`).
//! Each object's characters appear once, from its centre outwards; then a
//! highlight travels once around each object's outline and the drawing rests.
//! The colours are worked out per frame from the time since the screen opened,
//! following the `ascii-quill-reveal` and `ascii-quill-shimmer` keyframes.

use std::sync::OnceLock;
use std::time::Instant;

use gpui_kit::{App, Hsla, IntoElement, ParentElement, SharedString, Styled, StyledText, TextRun, Window, div, font};

use crate::motion::EASE_OUT;
use crate::theme::{Palette, mono_font};
use crate::ui::{mix, r};

const ART: &str = include_str!("../../assets/ascii-quill.txt");

/// The inkwell sits in the lower right; everything else belongs to the quill.
const INKWELL_TOP_ROW: usize = 25;
const INKWELL_LEFT_COL: usize = 20;
/// Character cells are roughly twice as tall as they are wide.
const CELL_ASPECT: f32 = 2.;

const REVEAL_MS: f32 = 2200.;
const GLYPH_REVEAL_MS: f32 = 900.;
/// One lap around each outline.
const SHIMMER_MS: f32 = 4800.;

#[derive(Clone, Debug, PartialEq)]
struct Glyph {
    row: usize,
    col: usize,
    reveal_delay: f32,
    /// Only outline characters shimmer, starting at their place along the lap.
    shimmer_delay: Option<f32>,
}

/// Deterministic noise so the reveal shimmers instead of growing as a perfect oval.
fn jitter(row: usize, col: usize) -> f32 {
    let value = ((row as f64 * 12.9898 + col as f64 * 78.233).sin() * 43758.5453) as f32;
    value - value.floor()
}

fn lines() -> Vec<Vec<char>> {
    ART.trim_end_matches('\n').split('\n').map(|line| line.chars().collect()).collect()
}

fn build_glyphs() -> Vec<Glyph> {
    let lines = lines();
    let blank = |row: isize, col: isize| {
        row < 0 || col < 0 || lines.get(row as usize).and_then(|line| line.get(col as usize)).is_none_or(|c| *c == ' ')
    };
    let mut objects: [Vec<(usize, usize)>; 2] = [Vec::new(), Vec::new()];
    for (row, line) in lines.iter().enumerate() {
        for (col, c) in line.iter().enumerate() {
            if *c != ' ' {
                let inkwell = row >= INKWELL_TOP_ROW && col >= INKWELL_LEFT_COL;
                objects[usize::from(inkwell)].push((row, col));
            }
        }
    }
    let shimmer_start = REVEAL_MS + GLYPH_REVEAL_MS;
    let mut glyphs = Vec::new();
    for cells in &objects {
        let count = cells.len() as f32;
        let centre_row = cells.iter().map(|c| c.0 as f32).sum::<f32>() / count;
        let centre_col = cells.iter().map(|c| c.1 as f32).sum::<f32>() / count;
        let offset = |(row, col): (usize, usize)| (col as f32 - centre_col, (row as f32 - centre_row) * CELL_ASPECT);
        let distance = |cell| {
            let (x, y) = offset(cell);
            x.hypot(y)
        };
        let farthest = cells.iter().map(|c| distance(*c)).fold(0f32, f32::max);
        for &(row, col) in cells {
            // Both objects finish together regardless of their size.
            let progress = distance((row, col)) / farthest * 0.85 + jitter(row, col) * 0.15;
            let (r, c) = (row as isize, col as isize);
            let outline = blank(r - 1, c) || blank(r + 1, c) || blank(r, c - 1) || blank(r, c + 1);
            let shimmer_delay = outline.then(|| {
                // Position along the lap: the angle around the centre, clockwise from the top.
                let (x, y) = offset((row, col));
                let turn = (x.atan2(-y) / std::f32::consts::TAU + 1.) % 1.;
                (shimmer_start + turn * SHIMMER_MS).round()
            });
            glyphs.push(Glyph { row, col, reveal_delay: (progress * REVEAL_MS).round(), shimmer_delay });
        }
    }
    glyphs.sort_by_key(|g| (g.row, g.col));
    glyphs
}

fn glyphs() -> &'static [Glyph] {
    static GLYPHS: OnceLock<Vec<Glyph>> = OnceLock::new();
    GLYPHS.get_or_init(build_glyphs)
}

/// When the last highlight has finished its lap.
fn end_ms() -> f32 {
    glyphs().iter().filter_map(|g| g.shimmer_delay).fold(0f32, f32::max) + SHIMMER_MS
}

/// A glyph's colour `elapsed` ms after the reveal started (`None`: the finished drawing).
fn glyph_color(glyph: &Glyph, elapsed: Option<f32>, rest: Hsla, accent: Hsla) -> Hsla {
    let Some(t) = elapsed else { return rest };
    if let Some(delay) = glyph.shimmer_delay {
        let lap = (t - delay) / SHIMMER_MS;
        if (0. ..1.).contains(&lap) {
            // Keyframes 0% and 32%: rest; 10%: accent. Linear between them.
            return if lap < 0.1 {
                mix(accent, rest, lap / 0.1)
            } else if lap < 0.32 {
                mix(rest, accent, (lap - 0.1) / 0.22)
            } else {
                rest
            };
        }
    }
    let local = (t - glyph.reveal_delay) / GLYPH_REVEAL_MS;
    if local < 0. {
        // `animation-fill-mode: both` holds the first keyframe until the glyph's turn.
        return gpui_kit::transparent_black();
    }
    if local >= 1. {
        return rest;
    }
    // Keyframes 0%: hidden accent; 25%: accent; 100%: rest; `ease-out` within each step.
    if local < 0.25 {
        let mut color = accent;
        color.a *= EASE_OUT.at(local / 0.25);
        color
    } else {
        mix(rest, accent, EASE_OUT.at((local - 0.25) / 0.75))
    }
}

/// The quill as text rows, `font_size` CSS pixels tall. `started`: when the
/// start screen opened; the drawing keeps asking for frames until it rests.
pub fn ascii_quill(
    started: Instant,
    font_size: f32,
    palette: &Palette,
    window: &mut Window,
    cx: &App,
) -> impl IntoElement {
    let elapsed = started.elapsed().as_secs_f32() * 1000.;
    let animating = !cx.reduce_motion() && elapsed < end_ms();
    if animating {
        window.request_animation_frame();
    }
    let elapsed = animating.then_some(elapsed);
    let family: SharedString = mono_font(cx);
    let base = font(family.clone());
    let lines = lines();
    let mut glyphs = glyphs().iter().peekable();
    let rows = lines.into_iter().enumerate().map(|(row, line)| {
        let text: String = line.iter().collect();
        let mut runs: Vec<TextRun> = Vec::new();
        for (col, c) in line.iter().enumerate() {
            let color = if *c == ' ' {
                gpui_kit::transparent_black()
            } else {
                // Glyphs are sorted by row and column, like this walk.
                while glyphs.peek().is_some_and(|g| (g.row, g.col) < (row, col)) {
                    glyphs.next();
                }
                match glyphs.peek() {
                    Some(g) if (g.row, g.col) == (row, col) => glyph_color(g, elapsed, palette.text_2, palette.accent),
                    _ => palette.text_2,
                }
            };
            let len = c.len_utf8();
            match runs.last_mut() {
                Some(last) if last.color == color => last.len += len,
                _ => runs.push(TextRun {
                    len,
                    font: base.clone(),
                    color,
                    background_color: None,
                    underline: None,
                    strikethrough: None,
                }),
            }
        }
        // An empty row still takes a line.
        let text = if text.is_empty() { " ".to_owned() } else { text };
        if runs.is_empty() {
            runs.push(TextRun {
                len: text.len(),
                font: base.clone(),
                color: gpui_kit::transparent_black(),
                background_color: None,
                underline: None,
                strikethrough: None,
            });
        }
        div().whitespace_nowrap().child(StyledText::new(text).with_runs(runs))
    });
    div()
        .flex_none()
        .flex()
        .flex_col()
        .font_family(family)
        .text_size(r(font_size))
        .line_height(r(font_size * 1.15))
        .children(rows)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_character_reveals_within_the_reveal() {
        let glyphs = build_glyphs();
        let drawn = lines().iter().flatten().filter(|c| **c != ' ').count();
        assert_eq!(glyphs.len(), drawn);
        assert!(glyphs.iter().all(|g| (0. ..=REVEAL_MS).contains(&g.reveal_delay)));
        // Outlines start their lap after the reveal and spread over one lap.
        let laps: Vec<f32> = glyphs.iter().filter_map(|g| g.shimmer_delay).collect();
        assert!(!laps.is_empty() && laps.len() < glyphs.len());
        assert!(
            laps.iter().all(|d| (REVEAL_MS + GLYPH_REVEAL_MS..REVEAL_MS + GLYPH_REVEAL_MS + SHIMMER_MS).contains(d))
        );
    }

    #[test]
    fn colours_follow_the_keyframes() {
        let rest = gpui_kit::hsla(0., 0., 0.6, 1.);
        let accent = gpui_kit::hsla(0.6, 0.8, 0.7, 1.);
        let glyph = Glyph { row: 0, col: 0, reveal_delay: 100., shimmer_delay: Some(4000.) };
        assert_eq!(glyph_color(&glyph, Some(50.), rest, accent).a, 0.);
        assert_eq!(glyph_color(&glyph, Some(100. + 225.), rest, accent), accent);
        assert_eq!(glyph_color(&glyph, Some(1100.), rest, accent), rest);
        // The highlight peaks a tenth of the way into the lap.
        assert_eq!(glyph_color(&glyph, Some(4000. + 480.), rest, accent), accent);
        assert_eq!(glyph_color(&glyph, Some(9000.), rest, accent), rest);
        assert_eq!(glyph_color(&glyph, None, rest, accent), rest);
    }
}
