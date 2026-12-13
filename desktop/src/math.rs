//! TeX math to SVG with `latex-rust` (pure Rust, STIX Two Math), replacing
//! KaTeX. Renders are cached: chat replies and source pages re-render often.

use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};

use latex_rust::{Color, Dim, MathFont, MathStyle, SvgOptions, layout, parse, render_svg_with_metrics};

/// A rendered formula. Sizes are in ems of the surrounding text, so the view
/// multiplies them by its font size.
#[derive(Debug)]
pub struct RenderedMath {
    pub svg: Arc<[u8]>,
    pub width_em: f32,
    pub height_em: f32,
    /// From the top of the image to the math baseline, for inline alignment.
    pub baseline_em: f32,
}

type Key = (String, bool, [u8; 3]);
type Cached = Result<Arc<RenderedMath>, String>;

const CACHE_LIMIT: usize = 4096;

fn font() -> Option<&'static MathFont> {
    static FONT: OnceLock<Option<MathFont>> = OnceLock::new();
    FONT.get_or_init(|| MathFont::stix_two_math().ok()).as_ref()
}

fn em(dim: &Dim) -> f32 {
    dim.to_dec_string().parse().unwrap_or(0.)
}

/// Renders `tex` (without delimiters) in display or text style, filled with
/// `color` (RGB). Errors carry the parser's message; callers show the TeX
/// source instead, as KaTeX's `throwOnError: false` does.
pub fn render(tex: &str, display: bool, color: [u8; 3]) -> Cached {
    static CACHE: OnceLock<Mutex<HashMap<Key, Cached>>> = OnceLock::new();
    let cache = CACHE.get_or_init(Default::default);
    let key = (tex.to_owned(), display, color);
    if let Some(hit) = cache.lock().ok().and_then(|cache| cache.get(&key).cloned()) {
        return hit;
    }
    let result = render_uncached(tex, display, color);
    if let Ok(mut cache) = cache.lock() {
        if cache.len() >= CACHE_LIMIT {
            cache.clear();
        }
        cache.insert(key, result.clone());
    }
    result
}

fn render_uncached(tex: &str, display: bool, [r, g, b]: [u8; 3]) -> Cached {
    let font = font().ok_or("The math font could not be loaded.")?;
    let ast = parse(tex.trim()).map_err(|error| format!("{error:?}"))?;
    let style = if display { MathStyle::Display } else { MathStyle::Text };
    let tree = layout(&ast, font, style).map_err(|error| format!("{error:?}"))?;
    let mut options = SvgOptions::new();
    options.font_size_pt = Dim::from_i64(1);
    options.color = Color::rgb(r, g, b);
    options.display = display;
    let image = render_svg_with_metrics(&tree, font, &options).map_err(|error| format!("{error:?}"))?;
    Ok(Arc::new(RenderedMath {
        width_em: em(&image.width_pt),
        height_em: em(&image.height_pt),
        baseline_em: em(&image.baseline_pt),
        svg: Arc::from(image.svg.into_bytes()),
    }))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn renders_display_and_inline() {
        let display = render(r"A_{i}=\frac{x_{i}+y_{i}}{2}", true, [0, 0, 0]).unwrap();
        let inline = render(r"A_{i}=\frac{x_{i}+y_{i}}{2}", false, [0, 0, 0]).unwrap();
        assert!(std::str::from_utf8(&display.svg).unwrap().contains("<svg"));
        assert!(display.height_em > inline.height_em);
        assert!(inline.baseline_em > 0. && inline.baseline_em < inline.height_em);
    }

    #[test]
    fn colors_glyphs_and_caches() {
        let first = render(r"x^2", false, [0x9b, 0xbc, 0xff]).unwrap();
        assert!(std::str::from_utf8(&first.svg).unwrap().to_lowercase().contains("9bbcff"));
        let second = render(r"x^2", false, [0x9b, 0xbc, 0xff]).unwrap();
        assert!(Arc::ptr_eq(&first, &second));
    }

    #[test]
    fn reports_bad_tex() {
        assert!(render(r"\frac{1}{", true, [0, 0, 0]).is_err());
    }
}
