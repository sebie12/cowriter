//! Markdown to GPUI elements (`MarkdownContent.tsx`): GFM tables,
//! strikethrough and `$$` math, parsed by `markdown` (markdown-rs) after
//! `prepare_math`, with math drawn by `crate::math`. Single `$` is never math.

use std::collections::HashMap;
use std::rc::Rc;
use std::sync::{Arc, Mutex, OnceLock};

use gpui_kit::component::ActiveTheme as _;
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    AnyElement, App, Div, ElementId, FontStyle, FontWeight, Hsla, Image, ImageFormat, ImageSource,
    InteractiveElement as _, InteractiveText, IntoElement, ParentElement, SharedString,
    StatefulInteractiveElement as _, StrikethroughStyle, Styled, StyledText, TextRun, UnderlineStyle, div, font, img,
    px,
};
use markdown::mdast::{AlignKind, Node};
use markdown::{Constructs, ParseOptions};

use crate::prepare_math::prepare_math;
use crate::theme::Palette;
use crate::ui::{fade, mix, r};

/// How a block of markdown is set: font, size and colors.
#[derive(Clone)]
pub struct MarkdownStyle {
    pub font_family: SharedString,
    /// CSS pixels at the default zoom.
    pub font_size: f32,
    pub line_height: f32,
    pub color: Hsla,
    /// Space after paragraphs, lists, quotes and code blocks.
    pub block_gap: f32,
}

fn options() -> ParseOptions {
    ParseOptions {
        constructs: Constructs { math_flow: true, math_text: true, ..Constructs::gfm() },
        math_text_single_dollar: false,
        ..ParseOptions::gfm()
    }
}

/// Parsed trees by source, so streaming replies and long chats don't parse
/// every message on each frame.
fn parse(source: &str) -> Arc<Node> {
    static CACHE: OnceLock<Mutex<HashMap<String, Arc<Node>>>> = OnceLock::new();
    let cache = CACHE.get_or_init(Default::default);
    if let Some(node) = cache.lock().ok().and_then(|c| c.get(source).cloned()) {
        return node;
    }
    let node = Arc::new(
        markdown::to_mdast(&prepare_math(source), &options())
            .unwrap_or_else(|_| Node::Text(markdown::mdast::Text { value: source.to_owned(), position: None })),
    );
    if let Ok(mut cache) = cache.lock() {
        if cache.len() > 2048 {
            cache.clear();
        }
        cache.insert(source.to_owned(), node.clone());
    }
    node
}

/// Math images by TeX, style and color.
fn math_image(tex: &str, display: bool, color: Hsla) -> Option<(Arc<Image>, Arc<crate::math::RenderedMath>)> {
    type Key = (String, bool, [u8; 3]);
    static IMAGES: OnceLock<Mutex<HashMap<Key, Arc<Image>>>> = OnceLock::new();
    let rgb = color.to_rgb();
    let rgb = [(rgb.r * 255.) as u8, (rgb.g * 255.) as u8, (rgb.b * 255.) as u8];
    let rendered = crate::math::render(tex, display, rgb).ok()?;
    let images = IMAGES.get_or_init(Default::default);
    let key = (tex.to_owned(), display, rgb);
    let mut images = images.lock().ok()?;
    if images.len() > 4096 {
        images.clear();
    }
    let image = images
        .entry(key)
        .or_insert_with(|| Arc::new(Image::from_bytes(ImageFormat::Svg, rasterizable(&rendered))))
        .clone();
    Some((image, rendered))
}

/// Pixels per em the SVG is rasterized at: sharp for body text at 2× scale.
const MATH_RASTER: f32 = 64.;

/// The SVG with its root sized in pixels. It is drawn at a 1 pt font size,
/// and GPUI rasterizes an SVG at its own size, so it is enlarged first.
fn rasterizable(math: &crate::math::RenderedMath) -> Vec<u8> {
    let svg = String::from_utf8_lossy(&math.svg);
    let Some(root) = svg.find("<svg") else { return math.svg.to_vec() };
    let Some(end) = svg[root..].find('>').map(|at| root + at) else { return math.svg.to_vec() };
    let mut head = svg[root..end].to_owned();
    for (name, em) in [("width", math.width_em), ("height", math.height_em)] {
        let key = format!(" {name}=\"");
        if let Some(start) = head.find(&key) {
            let value_start = start + key.len();
            if let Some(len) = head[value_start..].find('"') {
                head.replace_range(value_start..value_start + len, &format!("{:.2}", em * MATH_RASTER));
            }
        }
    }
    format!("{}{}{}", &svg[..root], head, &svg[end..]).into_bytes()
}

#[derive(Clone, Copy, Default)]
struct Marks {
    bold: bool,
    italic: bool,
    strike: bool,
    code: bool,
}

enum Inline {
    Text { text: String, marks: Marks, link: Option<String> },
    Math(String),
    Break,
}

struct Ctx<'a> {
    style: &'a MarkdownStyle,
    palette: Palette,
    mono: SharedString,
    id: SharedString,
    counter: std::cell::Cell<usize>,
}

impl Ctx<'_> {
    fn next_id(&self, kind: &str) -> ElementId {
        let n = self.counter.get();
        self.counter.set(n + 1);
        ElementId::Name(format!("{}-{kind}-{n}", self.id).into())
    }
}

/// Renders `source` as markdown. `id` keeps element ids (scrolling tables,
/// links) unique: pass the message's id.
pub fn render_markdown(
    source: &str,
    id: impl Into<SharedString>,
    style: &MarkdownStyle,
    palette: &Palette,
    cx: &App,
) -> AnyElement {
    let ctx = Ctx {
        style,
        palette: *palette,
        mono: cx.theme().mono_font_family.clone(),
        id: id.into(),
        counter: std::cell::Cell::new(0),
    };
    let root = parse(source);
    let children = match root.as_ref() {
        Node::Root(root) => root.children.as_slice(),
        other => std::slice::from_ref(other),
    };
    blocks(children, &ctx, true)
        .font_family(style.font_family.clone())
        .text_size(r(style.font_size))
        .line_height(r(style.font_size * style.line_height))
        .text_color(style.color)
        .into_any_element()
}

fn blocks(nodes: &[Node], ctx: &Ctx, spaced: bool) -> Div {
    let count = nodes.len();
    div().flex().flex_col().min_w_0().children(nodes.iter().enumerate().filter_map(|(i, node)| {
        let element = block(node, ctx)?;
        let gap = if spaced && i + 1 < count { ctx.style.block_gap } else { 0. };
        Some(div().min_w_0().mb(r(gap)).child(element).into_any_element())
    }))
}

fn block(node: &Node, ctx: &Ctx) -> Option<AnyElement> {
    let palette = ctx.palette;
    let fs = ctx.style.font_size;
    Some(match node {
        Node::Paragraph(p) => paragraph(&p.children, ctx, None),
        Node::Heading(h) => {
            let scale = match h.depth {
                1 => 1.4,
                2 => 1.2,
                _ => 1.05,
            };
            div()
                .text_size(r(fs * scale))
                .line_height(r(fs * scale * 1.35))
                .font_weight(FontWeight::BOLD)
                .text_color(palette.text)
                .child(paragraph(&h.children, ctx, Some(fs * scale)))
                .into_any_element()
        }
        Node::Code(code) => div()
            .id(ctx.next_id("code"))
            .overflow_x_scroll()
            .p(r(14.))
            .border_1()
            .border_color(palette.border)
            .rounded(r(10.))
            .bg(palette.sidebar)
            .font_family(ctx.mono.clone())
            .text_size(r(fs * 0.86))
            .line_height(r(fs * 0.86 * 1.5))
            .text_color(palette.text)
            .child(
                div()
                    .flex()
                    .flex_col()
                    .children(code.value.lines().map(|line| div().whitespace_nowrap().child(line.to_owned()))),
            )
            .into_any_element(),
        Node::Blockquote(q) => div()
            .pl(r(14.))
            .border_l_2()
            .border_color(palette.field_border)
            .text_color(palette.text_2)
            .child(blocks(&q.children, ctx, true))
            .into_any_element(),
        Node::List(list) => {
            let start = list.start.unwrap_or(1);
            div()
                .flex()
                .flex_col()
                .gap(r(5.))
                .children(list.children.iter().enumerate().map(|(i, item)| {
                    let marker = if list.ordered { format!("{}.", start as usize + i) } else { "•".into() };
                    let content = match item {
                        Node::ListItem(li) => blocks(&li.children, ctx, li.spread || list.spread),
                        other => blocks(std::slice::from_ref(other), ctx, false),
                    };
                    div()
                        .flex()
                        .child(div().w(r(22.)).flex_none().text_color(palette.text_2).child(marker))
                        .child(content.flex_1())
                }))
                .into_any_element()
        }
        Node::ThematicBreak(_) => div().h(px(1.)).my(r(4.)).bg(palette.border).into_any_element(),
        Node::Math(math) => display_math(&math.value, ctx),
        Node::Table(table) => table_view(table, ctx),
        Node::Html(html) => div().child(html.value.clone()).into_any_element(),
        Node::Definition(_) | Node::FootnoteDefinition(_) | Node::Yaml(_) | Node::Toml(_) => return None,
        other => match other.children() {
            Some(children) => blocks(children, ctx, true).into_any_element(),
            None => div().child(other.to_string()).into_any_element(),
        },
    })
}

fn display_math(tex: &str, ctx: &Ctx) -> AnyElement {
    let fs = ctx.style.font_size * 1.05;
    match math_image(tex, true, ctx.style.color) {
        Some((image, m)) => div()
            .id(ctx.next_id("math"))
            .overflow_x_scroll()
            .py(r(4.))
            .flex()
            .justify_center()
            .child(img(ImageSource::Image(image)).flex_none().w(r(m.width_em * fs)).h(r(m.height_em * fs)))
            .into_any_element(),
        // As KaTeX's `throwOnError: false`: the source, quietly.
        None => div().text_color(ctx.palette.text_3).child(format!("$${tex}$$")).into_any_element(),
    }
}

fn collect_inline(nodes: &[Node], marks: Marks, link: Option<&str>, out: &mut Vec<Inline>) {
    for node in nodes {
        match node {
            Node::Text(t) => out.push(Inline::Text { text: t.value.clone(), marks, link: link.map(str::to_owned) }),
            Node::Strong(s) => collect_inline(&s.children, Marks { bold: true, ..marks }, link, out),
            Node::Emphasis(e) => collect_inline(&e.children, Marks { italic: true, ..marks }, link, out),
            Node::Delete(d) => collect_inline(&d.children, Marks { strike: true, ..marks }, link, out),
            Node::InlineCode(c) => out.push(Inline::Text {
                text: c.value.clone(),
                marks: Marks { code: true, ..marks },
                link: link.map(str::to_owned),
            }),
            Node::InlineMath(m) => out.push(Inline::Math(m.value.clone())),
            Node::Break(_) => out.push(Inline::Break),
            // Cross-references in converted LaTeX (`#eq:trunc`) point nowhere here.
            Node::Link(l) => {
                let target = (!l.url.starts_with('#')).then_some(l.url.as_str());
                collect_inline(&l.children, marks, target.or(link), out)
            }
            Node::Image(i) => out.push(Inline::Text { text: i.alt.clone(), marks, link: None }),
            Node::Html(h) => out.push(Inline::Text { text: h.value.clone(), marks, link: link.map(str::to_owned) }),
            other => {
                if let Some(children) = other.children() {
                    collect_inline(children, marks, link, out);
                }
            }
        }
    }
}

fn run(len: usize, marks: Marks, link: bool, ctx: &Ctx) -> TextRun {
    let palette = ctx.palette;
    let mut f = font(if marks.code { ctx.mono.clone() } else { ctx.style.font_family.clone() });
    if marks.bold {
        f.weight = FontWeight::BOLD;
    }
    if marks.italic {
        f.style = FontStyle::Italic;
    }
    TextRun {
        len,
        font: f,
        color: if link { palette.accent } else { ctx.style.color },
        background_color: marks.code.then(|| mix(palette.hover, palette.bg, 0.6)),
        underline: link.then_some(UnderlineStyle {
            thickness: px(1.),
            color: Some(fade(palette.accent, 0.6)),
            wavy: false,
        }),
        strikethrough: marks.strike.then_some(StrikethroughStyle { thickness: px(1.), color: Some(ctx.style.color) }),
    }
}

/// Styled text with clickable links.
fn styled_text(pieces: &[(String, Marks, Option<String>)], ctx: &Ctx) -> AnyElement {
    let mut text = String::new();
    let mut runs = Vec::new();
    let mut links: Vec<(std::ops::Range<usize>, String)> = Vec::new();
    for (piece, marks, link) in pieces {
        if piece.is_empty() {
            continue;
        }
        let start = text.len();
        text.push_str(piece);
        runs.push(run(piece.len(), *marks, link.is_some(), ctx));
        if let Some(url) = link {
            links.push((start..text.len(), url.clone()));
        }
    }
    let styled = StyledText::new(text).with_runs(runs);
    if links.is_empty() {
        return styled.into_any_element();
    }
    let ranges = links.iter().map(|(range, _)| range.clone()).collect();
    let urls: Rc<Vec<String>> = Rc::new(links.into_iter().map(|(_, url)| url).collect());
    InteractiveText::new(ctx.next_id("text"), styled)
        .on_click(ranges, move |index, _, cx| {
            if let Some(url) = urls.get(index) {
                cx.open_url(url);
            }
        })
        .into_any_element()
}

/// A paragraph's inline content. Text alone is one wrapping text; with
/// inline math, words and formulas wrap as separate pieces on a shared
/// baseline (GPUI text can't hold images).
fn paragraph(nodes: &[Node], ctx: &Ctx, font_size: Option<f32>) -> AnyElement {
    let mut inlines = Vec::new();
    collect_inline(nodes, Marks::default(), None, &mut inlines);
    let has_math = inlines.iter().any(|i| matches!(i, Inline::Math(_)));
    if !has_math {
        let mut lines: Vec<Vec<(String, Marks, Option<String>)>> = vec![Vec::new()];
        for inline in inlines {
            match inline {
                Inline::Text { text, marks, link } => {
                    // Soft line breaks in the source are spaces.
                    let text = if marks.code { text } else { text.replace('\n', " ") };
                    lines.last_mut().unwrap().push((text, marks, link));
                }
                Inline::Break => lines.push(Vec::new()),
                Inline::Math(_) => {}
            }
        }
        if lines.len() == 1 {
            return styled_text(&lines[0], ctx);
        }
        return div().flex().flex_col().children(lines.iter().map(|line| styled_text(line, ctx))).into_any_element();
    }

    let fs = font_size.unwrap_or(ctx.style.font_size);
    let line = fs * ctx.style.line_height;
    // Text baseline from the top of a line box, roughly: half the leading plus the ascent.
    let baseline = (line - fs) / 2. + fs * 0.8;
    let mut pieces: Vec<AnyElement> = Vec::new();
    for inline in inlines {
        match inline {
            Inline::Text { text, marks, link } => {
                let text = text.replace('\n', " ");
                let mut word = String::new();
                for c in text.chars() {
                    word.push(c);
                    if c == ' ' {
                        pieces.push(styled_text(&[(std::mem::take(&mut word), marks, link.clone())], ctx));
                    }
                }
                if !word.is_empty() {
                    pieces.push(styled_text(&[(word, marks, link.clone())], ctx));
                }
            }
            Inline::Math(tex) => pieces.push(match math_image(&tex, false, ctx.style.color) {
                Some((image, m)) => {
                    let descent = (m.height_em - m.baseline_em) * fs * 1.05;
                    let below = (line - baseline - descent).max(0.);
                    div()
                        .flex_none()
                        .pb(r(below))
                        .child(
                            img(ImageSource::Image(image)).w(r(m.width_em * fs * 1.05)).h(r(m.height_em * fs * 1.05)),
                        )
                        .into_any_element()
                }
                None => styled_text(&[(format!("$${tex}$$"), Marks::default(), None)], ctx),
            }),
            Inline::Break => pieces.push(div().w_full().h_0().into_any_element()),
        }
    }
    div().flex().flex_wrap().items_end().children(pieces).into_any_element()
}

fn table_view(table: &markdown::mdast::Table, ctx: &Ctx) -> AnyElement {
    let palette = ctx.palette;
    let columns = table.align.len().max(1);
    let fs = ctx.style.font_size * 0.88;
    let cell_style = MarkdownStyle { font_size: fs, ..ctx.style.clone() };
    let cell_ctx = Ctx {
        style: &cell_style,
        palette,
        mono: ctx.mono.clone(),
        id: ctx.id.clone(),
        counter: std::cell::Cell::new(ctx.counter.get() + 1000),
    };
    let mut cells: Vec<AnyElement> = Vec::new();
    for (row_index, row) in table.children.iter().enumerate() {
        let Node::TableRow(row) = row else { continue };
        for column in 0..columns {
            let content = match row.children.get(column) {
                Some(Node::TableCell(cell)) => paragraph(&cell.children, &cell_ctx, Some(fs)),
                _ => div().into_any_element(),
            };
            let header = row_index == 0;
            let align = table.align.get(column).copied().unwrap_or(AlignKind::None);
            cells.push(
                div()
                    .px(r(10.))
                    .py(r(6.))
                    .border_r_1()
                    .border_b_1()
                    .border_color(palette.border_alpha_strong)
                    .min_w_0()
                    .map(|this| match align {
                        AlignKind::Center => this.text_center(),
                        AlignKind::Right => this.text_right(),
                        _ => this,
                    })
                    .when(header, |this| {
                        this.bg(palette.hover).text_color(palette.text).font_weight(FontWeight::SEMIBOLD)
                    })
                    .when(!header && row_index % 2 == 0, |this| this.bg(fade(palette.hover, 0.45)))
                    .child(content)
                    .into_any_element(),
            );
        }
    }
    ctx.counter.set(cell_ctx.counter.get() + 1);
    div()
        .id(ctx.next_id("table"))
        .overflow_x_scroll()
        .child(
            div()
                .grid()
                .grid_cols(columns as u16)
                .min_w(r(80. * columns as f32))
                .border_t_1()
                .border_l_1()
                .border_color(palette.border_alpha_strong)
                .text_size(r(fs))
                .line_height(r(fs * 1.45))
                .children(cells),
        )
        .into_any_element()
}
