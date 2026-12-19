use std::ops::Range;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct VisualMarks(u8);

impl VisualMarks {
    pub const NONE: VisualMarks = VisualMarks(0);
    pub const BOLD: VisualMarks = VisualMarks(1);
    pub const ITALIC: VisualMarks = VisualMarks(2);
    pub const UNDERLINE: VisualMarks = VisualMarks(4);
    pub const CODE: VisualMarks = VisualMarks(8);
    pub const STRIKE: VisualMarks = VisualMarks(16);
    pub const CITE: VisualMarks = VisualMarks(32);
    pub const REF: VisualMarks = VisualMarks(64);
    pub const MATH: VisualMarks = VisualMarks(128);

    pub fn contains(self, other: VisualMarks) -> bool {
        self.0 & other.0 == other.0
    }

    pub fn with(self, other: VisualMarks, on: bool) -> VisualMarks {
        if on { VisualMarks(self.0 | other.0) } else { VisualMarks(self.0 & !other.0) }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct InlineMathSpan {
    pub tex: String,
    pub display_range: Range<usize>,
    pub full_source_range: Range<usize>,
    pub inner_source_range: Range<usize>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VisualRun {
    pub display_range: Range<usize>,
    pub source_range: Range<usize>,
    pub marks: VisualMarks,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum VisualReferenceKind {
    Cite { key: String, note: Option<String> },
    Ref { label: String },
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VisualReferenceSpan {
    pub display_range: Range<usize>,
    pub source_range: Range<usize>,
    pub kind: VisualReferenceKind,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct VisualText {
    pub display: String,
    pub runs: Vec<VisualRun>,
    pub inline_math: Vec<InlineMathSpan>,
    pub references: Vec<VisualReferenceSpan>,
    pub byte_map: Vec<(usize, usize)>,
}

impl VisualText {
    pub fn display_to_source(&self, display_offset: usize, fallback_start: usize, fallback_end: usize) -> usize {
        if self.display.is_empty() || self.byte_map.is_empty() {
            return fallback_start;
        }
        let clamped = display_offset.min(self.display.len());
        if clamped == 0 {
            return self.byte_map[0].0;
        }
        if clamped >= self.display.len() {
            return self.byte_map.last().map_or(fallback_end, |p| p.1);
        }
        self.byte_map[clamped].0
    }

    pub fn source_to_display(&self, source_offset: usize) -> Option<usize> {
        if self.byte_map.is_empty() {
            return None;
        }
        let first_start = self.byte_map[0].0;
        let last_end = self.byte_map.last().map_or(first_start, |p| p.1);
        if source_offset < first_start || source_offset > last_end {
            return None;
        }
        if source_offset == last_end {
            return Some(self.display.len());
        }
        for (idx, &(s, e)) in self.byte_map.iter().enumerate() {
            if !self.display.is_char_boundary(idx) {
                continue;
            }
            if source_offset >= s && source_offset < e {
                return Some(idx);
            }
            if source_offset < s {
                return Some(idx);
            }
        }
        Some(self.display.len())
    }

    pub fn source_range_to_display(&self, range: Range<usize>) -> Option<Range<usize>> {
        if self.byte_map.is_empty() {
            return None;
        }
        let first = self.byte_map[0].0;
        let last = self.byte_map.last()?.1;
        if range.end <= first || range.start >= last {
            return None;
        }
        let clamped_start = range.start.max(first);
        let clamped_end = range.end.min(last);
        let mut d_start = None;
        let mut d_end = 0usize;
        for (idx, ch) in self.display.char_indices() {
            let (s, e) = self.byte_map[idx];
            if e > clamped_start && s < clamped_end {
                if d_start.is_none() {
                    d_start = Some(idx);
                }
                d_end = idx + ch.len_utf8();
            }
        }
        let start = d_start?;
        (start < d_end).then_some(start..d_end)
    }

    fn push_mapped(&mut self, text: &str, src_start: usize, src_end: usize, marks: VisualMarks) {
        if text.is_empty() {
            return;
        }
        let d_start = self.display.len();
        self.display.push_str(text);
        let d_end = self.display.len();
        self.byte_map.reserve(text.len());
        for _ in 0..text.len() {
            self.byte_map.push((src_start, src_end));
        }
        if let Some(last) = self.runs.last_mut()
            && last.marks == marks
            && last.display_range.end == d_start
            && last.source_range.end == src_start
        {
            last.display_range.end = d_end;
            last.source_range.end = src_end;
        } else {
            self.runs.push(VisualRun { display_range: d_start..d_end, source_range: src_start..src_end, marks });
        }
    }

    fn push_char_mapped(&mut self, ch: char, src_start: usize, src_end: usize, marks: VisualMarks) {
        let mut buf = [0u8; 4];
        let s = ch.encode_utf8(&mut buf);
        self.push_mapped(s, src_start, src_end, marks);
    }
}

#[derive(Clone, Debug, PartialEq)]
pub enum VisualBlock {
    Heading {
        level: u8,
        starred: bool,
        number: Option<String>,
        command_range: Range<usize>,
        content_range: Range<usize>,
        inline: VisualText,
    },
    Paragraph {
        range: Range<usize>,
        inline: VisualText,
    },
    Abstract {
        range: Range<usize>,
        paragraphs: Vec<(Range<usize>, VisualText)>,
    },
    ListItem {
        ordered: bool,
        ordinal: usize,
        depth: usize,
        item_range: Range<usize>,
        content_range: Range<usize>,
        inline: VisualText,
    },
    Quote {
        range: Range<usize>,
        content_range: Range<usize>,
        inline: VisualText,
    },
    DisplayMath {
        range: Range<usize>,
        inner_range: Range<usize>,
        tex: String,
    },
    Table {
        range: Range<usize>,
        caption: Option<VisualText>,
        rows: Vec<Vec<VisualText>>,
    },
    Figure {
        range: Range<usize>,
        images: Vec<String>,
        plots: Vec<crate::latex::pgfplots::PgfPlot>,
        caption: Option<VisualText>,
    },
    InputRef {
        range: Range<usize>,
        target: String,
    },
}

impl VisualBlock {
    pub fn content_range(&self) -> Option<Range<usize>> {
        match self {
            Self::Heading { content_range, .. } => Some(content_range.clone()),
            Self::Paragraph { range, .. } => Some(range.clone()),
            Self::Abstract { paragraphs, .. } => paragraphs.first().map(|(r, _)| r.clone()),
            Self::ListItem { content_range, .. } => Some(content_range.clone()),
            Self::Quote { content_range, .. } => Some(content_range.clone()),
            _ => None,
        }
    }

    pub fn visual_text(&self) -> Option<&VisualText> {
        match self {
            Self::Heading { inline, .. }
            | Self::Paragraph { inline, .. }
            | Self::ListItem { inline, .. }
            | Self::Quote { inline, .. } => Some(inline),
            Self::Abstract { paragraphs, .. } => paragraphs.first().map(|(_, v)| v),
            _ => None,
        }
    }

    pub fn full_range(&self) -> Range<usize> {
        match self {
            Self::Paragraph { range, .. }
            | Self::Abstract { range, .. }
            | Self::Quote { range, .. }
            | Self::DisplayMath { range, .. }
            | Self::Table { range, .. }
            | Self::Figure { range, .. }
            | Self::InputRef { range, .. } => range.clone(),
            Self::Heading { command_range, .. } => command_range.clone(),
            Self::ListItem { item_range, .. } => item_range.clone(),
        }
    }
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct VisualDoc {
    pub title: Option<(Range<usize>, VisualText)>,
    pub author: Option<String>,
    pub date: Option<String>,
    pub graphics_paths: Vec<String>,
    pub blocks: Vec<VisualBlock>,
}

const MATH_ENVS: &[&str] = &[
    "equation",
    "equation*",
    "align",
    "align*",
    "gather",
    "gather*",
    "multline",
    "multline*",
    "eqnarray",
    "eqnarray*",
];

const CITE_COMMANDS: &[&str] =
    &["cite", "citep", "citet", "citealt", "citealp", "citeauthor", "citeyear", "autocite", "textcite", "parencite"];

const REF_COMMANDS: &[&str] = &["ref", "eqref", "autoref", "pageref", "cref", "Cref"];

const SKIP_INLINE_BARE: &[&str] = &[
    "noindent",
    "centering",
    "raggedright",
    "raggedleft",
    "small",
    "footnotesize",
    "scriptsize",
    "normalsize",
    "large",
    "Large",
    "LARGE",
    "huge",
    "Huge",
    "phantomsection",
    "hfill",
    "vfill",
    "par",
];

const SKIP_INLINE_ARG: &[&str] = &["label", "hspace", "vspace", "index", "phantom"];

fn skip_block_command_spec(name: &str) -> Option<(usize, usize)> {
    match name {
        "documentclass" | "usepackage" | "geometry" | "newgeometry" | "babelprovide" | "hypersetup" | "lstset"
        | "graphicspath" | "includepdf" | "bibliographystyle" | "bibliography" | "addbibresource" | "label"
        | "pagestyle" | "thispagestyle" | "pagenumbering" | "vspace" | "hspace" | "selectlanguage" | "fancyhead"
        | "fancyfoot" | "titlerunning" | "authorrunning" | "runningtitle" | "runningauthor" | "affiliation"
        | "memoid" | "theyear" | "mydate" | "date" | "title" | "author" | "caption" => Some((1, 1)),
        "setlength" | "addtolength" | "setcounter" | "addtocounter" | "fancypagestyle" | "renewcommand"
        | "newcommand" | "providecommand" => Some((2, 2)),
        "addcontentsline" => Some((3, 0)),
        "fancyhf" | "restoregeometry" | "tableofcontents" | "listoftables" | "listoffigures" | "maketitle"
        | "newpage" | "clearpage" | "cleardoublepage" | "pagebreak" | "bigskip" | "medskip" | "smallskip"
        | "noindent" | "centering" | "raggedright" | "raggedleft" | "hfill" | "vfill" | "phantomsection" | "small"
        | "footnotesize" | "scriptsize" | "normalsize" | "large" | "Large" | "LARGE" | "huge" | "Huge" | "par"
        | "toprule" | "midrule" | "bottomrule" | "hline" | "allowdisplaybreaks" | "sloppy" | "fussy" => Some((0, 0)),
        _ => None,
    }
}

fn match_delimiter(source: &str, open_pos: usize, open: u8, close: u8) -> Option<usize> {
    let bytes = source.as_bytes();
    if open_pos >= bytes.len() || bytes[open_pos] != open {
        return None;
    }
    let mut depth = 0usize;
    let mut i = open_pos;
    while i < bytes.len() {
        if bytes[i] == b'\\' {
            i += 2;
            continue;
        }
        if bytes[i] == open {
            depth += 1;
        } else if bytes[i] == close {
            depth -= 1;
            if depth == 0 {
                return Some(i);
            }
        }
        i += 1;
    }
    None
}

fn read_command_name(source: &str, slash_pos: usize) -> Option<(&str, usize, bool)> {
    let bytes = source.as_bytes();
    if slash_pos >= bytes.len() || bytes[slash_pos] != b'\\' {
        return None;
    }
    let start = slash_pos + 1;
    if start >= bytes.len() || (!bytes[start].is_ascii_alphabetic() && bytes[start] != b'@') {
        return None;
    }
    let mut end = start + 1;
    while end < bytes.len() && (bytes[end].is_ascii_alphabetic() || bytes[end] == b'@') {
        end += 1;
    }
    let name = &source[start..end];
    let mut next = end;
    let starred = if next < bytes.len() && bytes[next] == b'*' {
        next += 1;
        true
    } else {
        false
    };
    Some((name, next, starred))
}

fn skip_ws_inline(source: &str, mut pos: usize, limit: usize) -> usize {
    let bytes = source.as_bytes();
    while pos < limit && (bytes[pos] == b' ' || bytes[pos] == b'\t') {
        pos += 1;
    }
    pos
}

fn skip_command_args(source: &str, mut pos: usize, limit: usize, required_args: usize, max_opt: usize) -> usize {
    let bytes = source.as_bytes();
    let mut opt_left = max_opt;
    let mut req_left = required_args;
    loop {
        let p = skip_ws_inline(source, pos, limit);
        if p >= limit {
            break;
        }
        if opt_left > 0
            && bytes[p] == b'['
            && let Some(close) = match_delimiter(source, p, b'[', b']')
            && close < limit
        {
            pos = close + 1;
            opt_left -= 1;
            continue;
        }
        if req_left > 0
            && bytes[p] == b'{'
            && let Some(close) = match_delimiter(source, p, b'{', b'}')
            && close < limit
        {
            pos = close + 1;
            req_left -= 1;
            continue;
        }
        break;
    }
    pos
}

fn decode_accent(accent: u8, letter: &str) -> Option<char> {
    let base = letter.trim().trim_start_matches('\\');
    match (accent, base) {
        (b'\'', "a") => Some('á'),
        (b'\'', "e") => Some('é'),
        (b'\'', "i") => Some('í'),
        (b'\'', "o") => Some('ó'),
        (b'\'', "u") => Some('ú'),
        (b'\'', "A") => Some('Á'),
        (b'\'', "E") => Some('É'),
        (b'\'', "I") => Some('Í'),
        (b'\'', "O") => Some('Ó'),
        (b'\'', "U") => Some('Ú'),
        (b'`', "a") => Some('à'),
        (b'`', "e") => Some('è'),
        (b'`', "i") => Some('ì'),
        (b'`', "o") => Some('ò'),
        (b'`', "u") => Some('ù'),
        (b'`', "A") => Some('À'),
        (b'`', "E") => Some('È'),
        (b'`', "I") => Some('Ì'),
        (b'`', "O") => Some('Ò'),
        (b'`', "U") => Some('Ù'),
        (b'^', "a") => Some('â'),
        (b'^', "e") => Some('ê'),
        (b'^', "i") => Some('î'),
        (b'^', "o") => Some('ô'),
        (b'^', "u") => Some('û'),
        (b'^', "A") => Some('Â'),
        (b'^', "E") => Some('Ê'),
        (b'^', "I") => Some('Î'),
        (b'^', "O") => Some('Ô'),
        (b'^', "U") => Some('Û'),
        (b'~', "a") => Some('ã'),
        (b'~', "o") => Some('õ'),
        (b'~', "n") => Some('ñ'),
        (b'~', "A") => Some('Ã'),
        (b'~', "O") => Some('Õ'),
        (b'~', "N") => Some('Ñ'),
        (b'"', "a") => Some('ä'),
        (b'"', "e") => Some('ë'),
        (b'"', "i") => Some('ï'),
        (b'"', "o") => Some('ö'),
        (b'"', "u") => Some('ü'),
        (b'"', "A") => Some('Ä'),
        (b'"', "E") => Some('Ë'),
        (b'"', "I") => Some('Ï'),
        (b'"', "O") => Some('Ö'),
        (b'"', "U") => Some('Ü'),
        (b'c', "c") => Some('ç'),
        (b'c', "C") => Some('Ç'),
        _ => None,
    }
}

fn superscript_char(ch: char) -> Option<char> {
    match ch {
        '0' => Some('⁰'),
        '1' => Some('¹'),
        '2' => Some('²'),
        '3' => Some('³'),
        '4' => Some('⁴'),
        '5' => Some('⁵'),
        '6' => Some('⁶'),
        '7' => Some('⁷'),
        '8' => Some('⁸'),
        '9' => Some('⁹'),
        '+' => Some('⁺'),
        '-' => Some('⁻'),
        'n' => Some('ⁿ'),
        'i' => Some('ⁱ'),
        'T' => Some('ᵀ'),
        _ => None,
    }
}

fn subscript_char(ch: char) -> Option<char> {
    match ch {
        '0' => Some('₀'),
        '1' => Some('₁'),
        '2' => Some('₂'),
        '3' => Some('₃'),
        '4' => Some('₄'),
        '5' => Some('₅'),
        '6' => Some('₆'),
        '7' => Some('₇'),
        '8' => Some('₈'),
        '9' => Some('₉'),
        '+' => Some('₊'),
        '-' => Some('₋'),
        'i' => Some('ᵢ'),
        'j' => Some('ⱼ'),
        'k' => Some('ₖ'),
        'n' => Some('ₙ'),
        't' => Some('ₜ'),
        _ => None,
    }
}

fn prettify_math_tex(tex: &str) -> String {
    let replacements: &[(&str, &str)] = &[
        ("\\alpha", "α"),
        ("\\beta", "β"),
        ("\\gamma", "γ"),
        ("\\delta", "δ"),
        ("\\epsilon", "ε"),
        ("\\varepsilon", "ε"),
        ("\\zeta", "ζ"),
        ("\\eta", "η"),
        ("\\theta", "θ"),
        ("\\lambda", "λ"),
        ("\\mu", "μ"),
        ("\\nu", "ν"),
        ("\\xi", "ξ"),
        ("\\pi", "π"),
        ("\\rho", "ρ"),
        ("\\sigma", "σ"),
        ("\\tau", "τ"),
        ("\\phi", "φ"),
        ("\\varphi", "φ"),
        ("\\chi", "χ"),
        ("\\psi", "ψ"),
        ("\\omega", "ω"),
        ("\\Gamma", "Γ"),
        ("\\Delta", "Δ"),
        ("\\Theta", "Θ"),
        ("\\Lambda", "Λ"),
        ("\\Sigma", "Σ"),
        ("\\Omega", "Ω"),
        ("\\sum", "∑"),
        ("\\prod", "∏"),
        ("\\int", "∫"),
        ("\\infty", "∞"),
        ("\\leq", "≤"),
        ("\\le", "≤"),
        ("\\geq", "≥"),
        ("\\ge", "≥"),
        ("\\neq", "≠"),
        ("\\ne", "≠"),
        ("\\approx", "≈"),
        ("\\equiv", "≡"),
        ("\\times", "×"),
        ("\\cdot", "·"),
        ("\\pm", "±"),
        ("\\mp", "∓"),
        ("\\rightarrow", "→"),
        ("\\to", "→"),
        ("\\leftarrow", "←"),
        ("\\Rightarrow", "⇒"),
        ("\\in", "∈"),
        ("\\notin", "∉"),
        ("\\subset", "⊂"),
        ("\\partial", "∂"),
        ("\\nabla", "∇"),
        ("\\forall", "∀"),
        ("\\exists", "∃"),
    ];
    let mut out = String::with_capacity(tex.len());
    let mut i = 0;
    let bytes = tex.as_bytes();
    while i < bytes.len() {
        if bytes[i] == b'\\' {
            let mut matched = false;
            for &(cmd, sym) in replacements {
                if tex[i..].starts_with(cmd) {
                    let after = i + cmd.len();
                    if after >= bytes.len() || !bytes[after].is_ascii_alphabetic() {
                        out.push_str(sym);
                        i = after;
                        if i < bytes.len() && bytes[i] == b' ' {
                            i += 1;
                        }
                        matched = true;
                        break;
                    }
                }
            }
            if matched {
                continue;
            }
        }
        if (bytes[i] == b'^' || bytes[i] == b'_') && i + 1 < bytes.len() {
            let is_sup = bytes[i] == b'^';
            let map_fn = if is_sup { superscript_char } else { subscript_char };
            if bytes[i + 1] == b'{'
                && let Some(close) = match_delimiter(tex, i + 1, b'{', b'}')
            {
                let inner = &tex[i + 2..close];
                let converted: Option<String> = inner.chars().map(map_fn).collect();
                if let Some(s) = converted
                    && !s.is_empty()
                {
                    out.push_str(&s);
                    i = close + 1;
                    continue;
                }
            } else {
                let ch = tex[i + 1..].chars().next().unwrap();
                if let Some(mapped) = map_fn(ch) {
                    out.push(mapped);
                    i += 1 + ch.len_utf8();
                    continue;
                }
            }
        }
        let ch = tex[i..].chars().next().unwrap();
        out.push(ch);
        i += ch.len_utf8();
    }
    out
}

pub fn parse_inline(source: &str, range: Range<usize>) -> VisualText {
    let mut out = VisualText::default();
    parse_inline_into(source, range.start, range.end, VisualMarks::NONE, &mut out);
    out
}

fn parse_inline_into(source: &str, start: usize, end: usize, marks: VisualMarks, out: &mut VisualText) {
    let bytes = source.as_bytes();
    let mut i = start;

    while i < end {
        let b = bytes[i];
        if b == b'%' {
            let nl = source[i..end].find('\n').map_or(end, |off| i + off);
            let mut next = if nl < end { nl + 1 } else { end };
            while next < end && matches!(bytes[next], b' ' | b'\t') {
                next += 1;
            }
            i = next;
            continue;
        }
        if b == b'~' {
            out.push_char_mapped('\u{00A0}', i, i + 1, marks);
            i += 1;
            continue;
        }
        if b == b'-' && i + 2 < end && bytes[i + 1] == b'-' && bytes[i + 2] == b'-' {
            out.push_char_mapped('—', i, i + 3, marks);
            i += 3;
            continue;
        }
        if b == b'-' && i + 1 < end && bytes[i + 1] == b'-' {
            out.push_char_mapped('–', i, i + 2, marks);
            i += 2;
            continue;
        }
        if b == b'`' && i + 1 < end && bytes[i + 1] == b'`' {
            out.push_char_mapped('“', i, i + 2, marks);
            i += 2;
            continue;
        }
        if b == b'\'' && i + 1 < end && bytes[i + 1] == b'\'' {
            out.push_char_mapped('”', i, i + 2, marks);
            i += 2;
            continue;
        }
        if b == b'$'
            && !(i + 1 < end && bytes[i + 1] == b'$')
            && let Some(close) = find_closing_dollar(source, i + 1, end)
        {
            let inner = &source[i + 1..close];
            let pretty = prettify_math_tex(inner);
            let shown = if pretty.trim().is_empty() { inner } else { pretty.trim() };
            let d_start = out.display.len();
            out.push_mapped(shown, i, close + 1, marks.with(VisualMarks::MATH, true));
            let d_end = out.display.len();
            out.inline_math.push(InlineMathSpan {
                tex: inner.to_owned(),
                display_range: d_start..d_end,
                full_source_range: i..close + 1,
                inner_source_range: i + 1..close,
            });
            i = close + 1;
            continue;
        }
        if b == b'\\' && i + 1 < end {
            let next = bytes[i + 1];
            if matches!(next, b'\'' | b'`' | b'^' | b'~' | b'"') {
                let arg_pos = i + 2;
                if arg_pos < end
                    && bytes[arg_pos] == b'{'
                    && let Some(close) = match_delimiter(source, arg_pos, b'{', b'}')
                    && close < end
                {
                    if let Some(ch) = decode_accent(next, &source[arg_pos + 1..close]) {
                        out.push_char_mapped(ch, i, close + 1, marks);
                        i = close + 1;
                        continue;
                    }
                } else if arg_pos < end && bytes[arg_pos].is_ascii_alphabetic() {
                    let letter = &source[arg_pos..arg_pos + 1];
                    if let Some(ch) = decode_accent(next, letter) {
                        out.push_char_mapped(ch, i, arg_pos + 1, marks);
                        i = arg_pos + 1;
                        continue;
                    }
                }
            }
            if next == b'('
                && let Some(rel) = source[i + 2..end].find("\\)")
            {
                let close = i + 2 + rel;
                let inner = &source[i + 2..close];
                let pretty = prettify_math_tex(inner);
                let shown = if pretty.trim().is_empty() { inner } else { pretty.trim() };
                let d_start = out.display.len();
                out.push_mapped(shown, i, close + 2, marks.with(VisualMarks::MATH, true));
                let d_end = out.display.len();
                out.inline_math.push(InlineMathSpan {
                    tex: inner.to_owned(),
                    display_range: d_start..d_end,
                    full_source_range: i..close + 2,
                    inner_source_range: i + 2..close,
                });
                i = close + 2;
                continue;
            }
            if matches!(next, b'%' | b'$' | b'&' | b'_' | b'{' | b'}' | b'#') {
                out.push_char_mapped(next as char, i, i + 2, marks);
                i += 2;
                continue;
            }
            if next == b'\\' {
                out.push_char_mapped('\n', i, i + 2, marks);
                i += 2;
                continue;
            }
            if let Some((name, after, _)) = read_command_name(source, i) {
                let after_ws = skip_ws_inline(source, after, end);
                if name == "c"
                    && after_ws < end
                    && bytes[after_ws] == b'{'
                    && let Some(close) = match_delimiter(source, after_ws, b'{', b'}')
                    && close < end
                    && let Some(ch) = decode_accent(b'c', &source[after_ws + 1..close])
                {
                    out.push_char_mapped(ch, i, close + 1, marks);
                    i = close + 1;
                    continue;
                }
                if SKIP_INLINE_BARE.contains(&name) {
                    i = after;
                    continue;
                }
                if SKIP_INLINE_ARG.contains(&name) {
                    i = skip_command_args(source, after, end, 1, 1);
                    continue;
                }
                let format_mark = match name {
                    "textbf" | "bf" => Some(VisualMarks::BOLD),
                    "textit" | "emph" | "it" => Some(VisualMarks::ITALIC),
                    "underline" => Some(VisualMarks::UNDERLINE),
                    "texttt" => Some(VisualMarks::CODE),
                    "sout" => Some(VisualMarks::STRIKE),
                    _ => None,
                };
                if let Some(mark) = format_mark
                    && after_ws < end
                    && bytes[after_ws] == b'{'
                    && let Some(close) = match_delimiter(source, after_ws, b'{', b'}')
                    && close < end
                {
                    parse_inline_into(source, after_ws + 1, close, marks.with(mark, true), out);
                    i = close + 1;
                    continue;
                }
                if CITE_COMMANDS.contains(&name) {
                    let mut pos = after_ws;
                    let mut note = None;
                    while pos < end && bytes[pos] == b'[' {
                        if let Some(close_br) = match_delimiter(source, pos, b'[', b']')
                            && close_br < end
                        {
                            note = Some(source[pos + 1..close_br].trim());
                            pos = skip_ws_inline(source, close_br + 1, end);
                        } else {
                            break;
                        }
                    }
                    if pos < end
                        && bytes[pos] == b'{'
                        && let Some(close) = match_delimiter(source, pos, b'{', b'}')
                        && close < end
                    {
                        let keys = source[pos + 1..close].trim();
                        let clean_note = note.filter(|n| !n.is_empty()).map(str::to_owned);
                        let label = match &clean_note {
                            Some(n) => format!("[{keys}, {n}]"),
                            None => format!("[{keys}]"),
                        };
                        let d_start = out.display.len();
                        out.push_mapped(&label, i, close + 1, marks.with(VisualMarks::CITE, true));
                        let d_end = out.display.len();
                        let parsed_keys: Vec<&str> = keys.split(',').map(str::trim).filter(|k| !k.is_empty()).collect();
                        if parsed_keys.len() == 1 {
                            out.references.push(VisualReferenceSpan {
                                display_range: d_start..d_end,
                                source_range: i..close + 1,
                                kind: VisualReferenceKind::Cite { key: parsed_keys[0].to_owned(), note: clean_note },
                            });
                        } else if parsed_keys.len() > 1 {
                            let mut cursor = d_start + 1;
                            let mut key_starts = Vec::with_capacity(parsed_keys.len());
                            for k in &parsed_keys {
                                if let Some(rel) = out.display[cursor..d_end].find(k) {
                                    let abs = cursor + rel;
                                    key_starts.push(abs);
                                    cursor = abs + k.len();
                                } else {
                                    key_starts.push(cursor);
                                }
                            }
                            for (idx, k) in parsed_keys.into_iter().enumerate() {
                                let span_start = if idx == 0 { d_start } else { key_starts[idx] };
                                let span_end = if idx + 1 < key_starts.len() { key_starts[idx + 1] } else { d_end };
                                out.references.push(VisualReferenceSpan {
                                    display_range: span_start..span_end,
                                    source_range: i..close + 1,
                                    kind: VisualReferenceKind::Cite { key: k.to_owned(), note: clean_note.clone() },
                                });
                            }
                        }
                        i = close + 1;
                        continue;
                    }
                }
                if REF_COMMANDS.contains(&name)
                    && after_ws < end
                    && bytes[after_ws] == b'{'
                    && let Some(close) = match_delimiter(source, after_ws, b'{', b'}')
                    && close < end
                {
                    let lbl = source[after_ws + 1..close].trim();
                    let label = format!("§{lbl}");
                    let d_start = out.display.len();
                    out.push_mapped(&label, i, close + 1, marks.with(VisualMarks::REF, true));
                    let d_end = out.display.len();
                    if !lbl.is_empty() {
                        out.references.push(VisualReferenceSpan {
                            display_range: d_start..d_end,
                            source_range: i..close + 1,
                            kind: VisualReferenceKind::Ref { label: lbl.to_owned() },
                        });
                    }
                    i = close + 1;
                    continue;
                }
                out.push_mapped(&source[i..after], i, after, marks);
                i = after;
                continue;
            }
        }
        if matches!(b, b' ' | b'\t' | b'\r' | b'\n') {
            let mut ws_end = i;
            let mut has_break = false;
            while ws_end < end && matches!(bytes[ws_end], b' ' | b'\t' | b'\r' | b'\n') {
                if matches!(bytes[ws_end], b'\r' | b'\n') {
                    has_break = true;
                }
                ws_end += 1;
            }
            if has_break {
                let suppress = out.display.is_empty()
                    || out.display.ends_with('\n')
                    || out.display.ends_with(' ')
                    || ws_end == end;
                if !suppress {
                    out.push_char_mapped(' ', i, ws_end, marks);
                }
                i = ws_end;
                continue;
            }
        }
        let ch = source[i..end].chars().next().unwrap();
        let next = i + ch.len_utf8();
        out.push_char_mapped(ch, i, next, marks);
        i = next;
    }
}

fn find_closing_dollar(source: &str, from: usize, limit: usize) -> Option<usize> {
    let bytes = source.as_bytes();
    let mut i = from;
    while i < limit {
        if bytes[i] == b'\\' {
            i += 2;
            continue;
        }
        if bytes[i] == b'$' {
            return Some(i);
        }
        if bytes[i] == b'\n' && i + 1 < limit && bytes[i + 1] == b'\n' {
            return None;
        }
        i += 1;
    }
    None
}

fn extract_command_arg_range(source: &str, command: &str, skip_opt: bool) -> Option<Range<usize>> {
    extract_all_command_arg_ranges(source, command, skip_opt).into_iter().next()
}

fn extract_all_command_arg_ranges(source: &str, command: &str, skip_opt: bool) -> Vec<Range<usize>> {
    let needle = format!("\\{command}");
    let mut found = Vec::new();
    let mut search_from = 0;
    while let Some(rel) = source[search_from..].find(&needle) {
        let pos = search_from + rel;
        let line_start = source[..pos].rfind('\n').map_or(0, |n| n + 1);
        let prefix = &source[line_start..pos];
        let in_comment = {
            let b = prefix.as_bytes();
            let mut k = 0;
            let mut c = false;
            while k < b.len() {
                if b[k] == b'\\' {
                    k += 2;
                    continue;
                }
                if b[k] == b'%' {
                    c = true;
                    break;
                }
                k += 1;
            }
            c
        };
        if in_comment {
            search_from = pos + needle.len();
            continue;
        }
        let mut after = pos + needle.len();
        if after < source.len() && source.as_bytes()[after].is_ascii_alphabetic() {
            search_from = after;
            continue;
        }
        if after < source.len() && source.as_bytes()[after] == b'*' {
            after += 1;
        }
        let mut open = skip_ws_inline(source, after, source.len());
        if skip_opt
            && open < source.len()
            && source.as_bytes()[open] == b'['
            && let Some(close_br) = match_delimiter(source, open, b'[', b']')
        {
            open = skip_ws_inline(source, close_br + 1, source.len());
        }
        if open < source.len()
            && source.as_bytes()[open] == b'{'
            && let Some(close) = match_delimiter(source, open, b'{', b'}')
        {
            found.push(open + 1..close);
            search_from = close + 1;
            continue;
        }
        search_from = after;
    }
    found
}

fn extract_graphics_paths(source: &str) -> Vec<String> {
    let mut paths = Vec::new();
    for range in extract_all_command_arg_ranges(source, "graphicspath", false) {
        let raw = &source[range];
        let bytes = raw.as_bytes();
        let mut i = 0;
        while i < bytes.len() {
            if bytes[i] == b'{'
                && let Some(close) = match_delimiter(raw, i, b'{', b'}')
            {
                let item = raw[i + 1..close].trim();
                if !item.is_empty() {
                    paths.push(item.to_owned());
                }
                i = close + 1;
                continue;
            }
            i += 1;
        }
    }
    paths
}

fn extract_newcommand_value_range(source: &str, macro_name: &str) -> Option<Range<usize>> {
    let needle = format!("\\newcommand{{\\{macro_name}}}");
    let mut search_from = 0;
    while let Some(rel) = source[search_from..].find(&needle) {
        let pos = search_from + rel;
        let line_start = source[..pos].rfind('\n').map_or(0, |n| n + 1);
        if source[line_start..pos].contains('%') {
            search_from = pos + needle.len();
            continue;
        }
        let open = skip_ws_inline(source, pos + needle.len(), source.len());
        if open < source.len()
            && source.as_bytes()[open] == b'{'
            && let Some(close) = match_delimiter(source, open, b'{', b'}')
        {
            return Some(open + 1..close);
        }
        search_from = pos + needle.len();
    }
    None
}

fn extract_caption(source: &str, offset: usize) -> Option<VisualText> {
    let rel = extract_command_arg_range(source, "caption", true)?;
    let abs = offset + rel.start..offset + rel.end;
    let parsed = parse_inline(source, rel);
    let _ = abs;
    (!parsed.display.trim().is_empty()).then_some(parsed)
}

fn find_uncommented_marker(source: &str, marker: &str) -> Option<usize> {
    let mut pos = 0;
    for line in source.split_inclusive('\n') {
        let bytes = line.as_bytes();
        let mut i = 0;
        let mut comment_at = bytes.len();
        while i < bytes.len() {
            if bytes[i] == b'\\' {
                i += 2;
                continue;
            }
            if bytes[i] == b'%' {
                comment_at = i;
                break;
            }
            i += 1;
        }
        if let Some(rel) = line[..comment_at].find(marker) {
            return Some(pos + rel);
        }
        pos += line.len();
    }
    None
}

fn find_env_end(source: &str, env_name: &str, from: usize) -> Option<(usize, usize)> {
    let begin_pat = format!("\\begin{{{env_name}}}");
    let end_pat = format!("\\end{{{env_name}}}");
    let mut depth = 1usize;
    let mut i = from;
    while i < source.len() {
        let line_start = source[..i].rfind('\n').map_or(0, |n| n + 1);
        let prefix = &source[line_start..i];
        let in_comment = {
            let b = prefix.as_bytes();
            let mut k = 0;
            let mut c = false;
            while k < b.len() {
                if b[k] == b'\\' {
                    k += 2;
                    continue;
                }
                if b[k] == b'%' {
                    c = true;
                    break;
                }
                k += 1;
            }
            c
        };
        if in_comment {
            i = source[i..].find('\n').map_or(source.len(), |n| i + n + 1);
            continue;
        }
        if source[i..].starts_with(&begin_pat) {
            depth += 1;
            i += begin_pat.len();
            continue;
        }
        if source[i..].starts_with(&end_pat) {
            depth -= 1;
            if depth == 0 {
                return Some((i, i + end_pat.len()));
            }
            i += end_pat.len();
            continue;
        }
        let step = source[i..].chars().next().map_or(1, char::len_utf8);
        i += step;
    }
    None
}

fn heading_level(name: &str) -> Option<u8> {
    match name {
        "part" | "chapter" => Some(0),
        "section" => Some(1),
        "subsection" => Some(2),
        "subsubsection" => Some(3),
        "paragraph" => Some(4),
        _ => None,
    }
}

fn is_non_prose_line(line: &str) -> bool {
    let trimmed = line.trim();
    if trimmed.is_empty() || trimmed.starts_with('%') {
        return true;
    }
    if !trimmed.starts_with('\\') {
        return false;
    }
    let Some((name, after, _)) = read_command_name(trimmed, 0) else { return false };
    if let Some((req, opt)) = skip_block_command_spec(name) {
        let end = skip_command_args(trimmed, after, trimmed.len(), req, opt);
        return trimmed[end..].trim().is_empty();
    }
    false
}

fn trim_range(source: &str, mut start: usize, mut end: usize) -> Option<Range<usize>> {
    while start < end && source[start..end].starts_with(|c: char| c.is_whitespace()) {
        start += source[start..end].chars().next().unwrap().len_utf8();
    }
    while end > start && source[start..end].ends_with(|c: char| c.is_whitespace()) {
        end -= source[start..end].chars().next_back().unwrap().len_utf8();
    }
    (start < end).then_some(start..end)
}

fn parse_tabular_rows(source: &str, inner_start: usize, inner_end: usize) -> Vec<Vec<VisualText>> {
    let mut rows = Vec::new();
    let bytes = source.as_bytes();
    let mut i = inner_start;
    let mut row_start = inner_start;
    let mut brace_depth = 0usize;
    let mut row_slices = Vec::new();

    while i < inner_end {
        if bytes[i] == b'%' {
            i = source[i..inner_end].find('\n').map_or(inner_end, |n| i + n + 1);
            continue;
        }
        if bytes[i] == b'\\' && i + 1 < inner_end {
            if bytes[i + 1] == b'\\' && brace_depth == 0 {
                row_slices.push(row_start..i);
                let mut next = i + 2;
                let p = skip_ws_inline(source, next, inner_end);
                if p < inner_end
                    && bytes[p] == b'['
                    && let Some(close) = match_delimiter(source, p, b'[', b']')
                    && close < inner_end
                {
                    next = close + 1;
                }
                row_start = next;
                i = next;
                continue;
            }
            i += 2;
            continue;
        }
        if bytes[i] == b'{' {
            brace_depth += 1;
        } else if bytes[i] == b'}' {
            brace_depth = brace_depth.saturating_sub(1);
        }
        i += 1;
    }
    if row_start < inner_end {
        row_slices.push(row_start..inner_end);
    }

    for slice in row_slices {
        let mut s = slice.start;
        let e = slice.end;
        let cleaned_start = loop {
            let trimmed_s = trim_range(source, s, e).map(|r| r.start).unwrap_or(e);
            if trimmed_s >= e {
                break e;
            }
            if source[trimmed_s..e].starts_with('%') {
                s = source[trimmed_s..e].find('\n').map_or(e, |n| trimmed_s + n + 1);
                continue;
            }
            if let Some((cmd, after, _)) = read_command_name(source, trimmed_s) {
                if matches!(cmd, "toprule" | "midrule" | "bottomrule" | "hline") {
                    s = after;
                    continue;
                }
                if matches!(cmd, "cline" | "cmidrule" | "specialrule" | "label") {
                    s = skip_command_args(source, after, e, 1, 1);
                    continue;
                }
                if matches!(cmd, "centering" | "small" | "footnotesize" | "raggedright") {
                    s = after;
                    continue;
                }
            }
            break trimmed_s;
        };
        if cleaned_start >= e {
            continue;
        }
        let mut cells = Vec::new();
        let mut cell_start = cleaned_start;
        let mut j = cleaned_start;
        let mut bd = 0usize;
        while j < e {
            if bytes[j] == b'\\' && j + 1 < e {
                j += 2;
                continue;
            }
            if bytes[j] == b'{' {
                bd += 1;
            } else if bytes[j] == b'}' {
                bd = bd.saturating_sub(1);
            } else if bytes[j] == b'&' && bd == 0 {
                let range = trim_range(source, cell_start, j).unwrap_or(j..j);
                cells.push(parse_inline(source, range));
                cell_start = j + 1;
            }
            j += 1;
        }
        let tail = trim_range(source, cell_start, e).unwrap_or(e..e);
        cells.push(parse_inline(source, tail));
        if cells.iter().any(|c| !c.display.trim().is_empty()) {
            rows.push(cells);
        }
    }
    rows
}

fn parse_table_env(
    source: &str,
    range: Range<usize>,
    inner_start: usize,
    inner_end: usize,
    is_direct_tabular: bool,
) -> VisualBlock {
    let inner = &source[inner_start..inner_end];
    let caption = extract_caption(inner, inner_start);
    let rows = if is_direct_tabular {
        let content_start = skip_command_args(source, inner_start, inner_end, 1, 1);
        parse_tabular_rows(source, content_start, inner_end)
    } else {
        let mut found = Vec::new();
        for env in ["tabular", "tabularx", "longtable"] {
            let pat = format!("\\begin{{{env}}}");
            if let Some(rel) = inner.find(&pat) {
                let after = inner_start + rel + pat.len();
                let body_start = if env == "tabularx" {
                    skip_command_args(source, after, inner_end, 2, 1)
                } else {
                    skip_command_args(source, after, inner_end, 1, 1)
                };
                if let Some((tab_end, _)) = find_env_end(&source[..inner_end], env, after) {
                    found = parse_tabular_rows(source, body_start, tab_end);
                    break;
                }
            }
        }
        found
    };
    VisualBlock::Table { range, caption, rows }
}

fn parse_figure_env(
    source: &str,
    range: Range<usize>,
    inner_start: usize,
    inner_end: usize,
    pgf_styles: &crate::latex::pgfplots::PgfStyleMap,
) -> VisualBlock {
    let inner = &source[inner_start..inner_end];
    let caption = extract_caption(inner, inner_start);
    let images = extract_all_command_arg_ranges(inner, "includegraphics", true)
        .into_iter()
        .map(|r| inner[r].trim().to_owned())
        .filter(|s| !s.is_empty())
        .collect();
    let plots = crate::latex::pgfplots::extract_plots(inner, pgf_styles);
    VisualBlock::Figure { range, images, plots, caption }
}

pub fn parse_visual(source: &str) -> VisualDoc {
    let mut blocks = Vec::new();
    let mut body_start = 0usize;

    if let Some(begin_pos) = find_uncommented_marker(source, "\\begin{document}") {
        let line_end = source[begin_pos..].find('\n').map_or(source.len(), |n| begin_pos + n);
        body_start = if line_end < source.len() { line_end + 1 } else { line_end };
    }

    let title = extract_command_arg_range(source, "title", false)
        .or_else(|| extract_newcommand_value_range(source, "titulotrabalho"))
        .map(|r| {
            let vt = parse_inline(source, r.clone());
            (r, vt)
        })
        .filter(|(_, vt)| !vt.display.trim().is_empty());

    let author = extract_command_arg_range(source, "author", false)
        .or_else(|| extract_newcommand_value_range(source, "autorestrabalho"))
        .map(|r| parse_inline(source, r).display.trim().to_owned())
        .filter(|s| !s.is_empty());

    let date = extract_command_arg_range(source, "date", false)
        .or_else(|| extract_command_arg_range(source, "mydate", false))
        .map(|r| parse_inline(source, r).display.trim().to_owned())
        .filter(|s| !s.is_empty());

    let graphics_paths = extract_graphics_paths(source);
    let pgf_styles = crate::latex::pgfplots::extract_pgfplotsset_styles(source);
    parse_body(source, body_start, source.len(), 0, &pgf_styles, &mut blocks);
    assign_heading_numbers(&mut blocks);

    VisualDoc { title, author, date, graphics_paths, blocks }
}

fn assign_heading_numbers(blocks: &mut [VisualBlock]) {
    let has_chapter = blocks.iter().any(|b| matches!(b, VisualBlock::Heading { level: 0, starred: false, .. }));
    let mut c = [0usize; 5];
    for block in blocks.iter_mut() {
        if let VisualBlock::Heading { level, starred, number, .. } = block {
            if *starred || *level >= 4 {
                *number = None;
                continue;
            }
            let lvl = *level as usize;
            c[lvl] += 1;
            for item in c.iter_mut().skip(lvl + 1) {
                *item = 0;
            }
            let start = if has_chapter { 0 } else { 1 };
            if lvl < start {
                *number = None;
                continue;
            }
            let parts: Vec<String> = c[start..=lvl].iter().map(|n| n.to_string()).collect();
            *number = Some(parts.join("."));
        }
    }
}

fn parse_abstract_paragraphs(source: &str, start: usize, end: usize) -> Vec<(Range<usize>, VisualText)> {
    let mut paras = Vec::new();
    let mut pos = start;
    let mut p_start: Option<usize> = None;
    let flush = |s: &mut Option<usize>, cut: usize, out: &mut Vec<(Range<usize>, VisualText)>| {
        if let Some(a) = s.take()
            && let Some(r) = trim_range(source, a, cut)
        {
            let vt = parse_inline(source, r.clone());
            if !vt.display.trim().is_empty() {
                out.push((r, vt));
            }
        }
    };
    while pos < end {
        let line_end = source[pos..end].find('\n').map_or(end, |n| pos + n);
        let next = if line_end < end { line_end + 1 } else { line_end };
        let line = &source[pos..line_end];
        if is_non_prose_line(line) {
            flush(&mut p_start, pos, &mut paras);
            pos = next;
            continue;
        }
        if p_start.is_none() {
            let lead = line.len() - line.trim_start().len();
            p_start = Some(pos + lead);
        }
        pos = next;
    }
    flush(&mut p_start, end, &mut paras);
    paras
}

fn parse_body(
    source: &str,
    mut pos: usize,
    limit: usize,
    list_depth: usize,
    pgf_styles: &crate::latex::pgfplots::PgfStyleMap,
    blocks: &mut Vec<VisualBlock>,
) {
    let mut para_start: Option<usize> = None;

    let flush_para = |source: &str, start: &mut Option<usize>, end: usize, blocks: &mut Vec<VisualBlock>| {
        if let Some(s) = start.take()
            && let Some(range) = trim_range(source, s, end)
        {
            let inline = parse_inline(source, range.clone());
            if !inline.display.trim().is_empty() {
                blocks.push(VisualBlock::Paragraph { range, inline });
            }
        }
    };

    while pos < limit {
        let line_end = source[pos..limit].find('\n').map_or(limit, |off| pos + off);
        let next_pos = if line_end < limit { line_end + 1 } else { line_end };
        let line = &source[pos..line_end];
        let trimmed = line.trim();

        if trimmed.is_empty() || trimmed.starts_with('%') {
            flush_para(source, &mut para_start, pos, blocks);
            pos = next_pos;
            continue;
        }

        let leading_ws = line.len() - line.trim_start().len();
        let content_pos = pos + leading_ws;

        if trimmed.starts_with("\\end{document}") {
            flush_para(source, &mut para_start, pos, blocks);
            break;
        }

        if trimmed.starts_with("$$") {
            flush_para(source, &mut para_start, pos, blocks);
            let inner_start = content_pos + 2;
            if let Some(rel) = source[inner_start..limit].find("$$") {
                let inner_end = inner_start + rel;
                let block_end = inner_end + 2;
                let tex = source[inner_start..inner_end].trim().to_owned();
                blocks.push(VisualBlock::DisplayMath {
                    range: content_pos..block_end,
                    inner_range: inner_start..inner_end,
                    tex,
                });
                let after = source[block_end..limit].find('\n').map_or(limit, |n| block_end + n + 1);
                pos = after;
                continue;
            }
        }

        if trimmed.starts_with("\\[") {
            flush_para(source, &mut para_start, pos, blocks);
            let inner_start = content_pos + 2;
            if let Some(rel) = source[inner_start..limit].find("\\]") {
                let inner_end = inner_start + rel;
                let block_end = inner_end + 2;
                let tex = source[inner_start..inner_end].trim().to_owned();
                blocks.push(VisualBlock::DisplayMath {
                    range: content_pos..block_end,
                    inner_range: inner_start..inner_end,
                    tex,
                });
                let after = source[block_end..limit].find('\n').map_or(limit, |n| block_end + n + 1);
                pos = after;
                continue;
            }
        }

        if let Some((name, after, starred)) = read_command_name(source, content_pos) {
            if let Some(level) = heading_level(name) {
                let mut arg_pos = skip_ws_inline(source, after, limit);
                if arg_pos < limit
                    && source.as_bytes()[arg_pos] == b'['
                    && let Some(close_br) = match_delimiter(source, arg_pos, b'[', b']')
                    && close_br < limit
                {
                    arg_pos = skip_ws_inline(source, close_br + 1, limit);
                }
                if arg_pos < limit
                    && source.as_bytes()[arg_pos] == b'{'
                    && let Some(close) = match_delimiter(source, arg_pos, b'{', b'}')
                    && close < limit
                {
                    flush_para(source, &mut para_start, pos, blocks);
                    let content_range = arg_pos + 1..close;
                    let inline = parse_inline(source, content_range.clone());
                    blocks.push(VisualBlock::Heading {
                        level,
                        starred,
                        number: None,
                        command_range: content_pos..close + 1,
                        content_range,
                        inline,
                    });
                    pos = next_pos;
                    continue;
                }
            }

            if name == "pgfplotsset" || name == "tikzset" {
                let open = skip_ws_inline(source, after, limit);
                if open < limit
                    && source.as_bytes()[open] == b'{'
                    && let Some(close) = match_delimiter(source, open, b'{', b'}')
                    && close < limit
                {
                    flush_para(source, &mut para_start, pos, blocks);
                    let after_set = source[close + 1..limit].find('\n').map_or(limit, |n| close + 1 + n + 1);
                    pos = after_set;
                    continue;
                }
            }

            if name == "input" || name == "include" {
                let open = skip_ws_inline(source, after, limit);
                if open < limit
                    && source.as_bytes()[open] == b'{'
                    && let Some(close) = match_delimiter(source, open, b'{', b'}')
                    && close < limit
                {
                    flush_para(source, &mut para_start, pos, blocks);
                    let target = source[open + 1..close].trim().to_owned();
                    if !target.is_empty() {
                        blocks.push(VisualBlock::InputRef { range: content_pos..close + 1, target });
                    }
                    pos = next_pos;
                    continue;
                }
            }

            if name == "begin" {
                let open = skip_ws_inline(source, after, limit);
                if open < limit
                    && source.as_bytes()[open] == b'{'
                    && let Some(close) = match_delimiter(source, open, b'{', b'}')
                    && close < limit
                {
                    let env_name = source[open + 1..close].trim().to_owned();
                    let inner_start = close + 1;
                    if let Some((inner_end, env_end)) = find_env_end(&source[..limit], &env_name, inner_start) {
                        flush_para(source, &mut para_start, pos, blocks);
                        if MATH_ENVS.contains(&env_name.as_str()) {
                            let tex = source[inner_start..inner_end].trim().to_owned();
                            blocks.push(VisualBlock::DisplayMath {
                                range: content_pos..env_end,
                                inner_range: inner_start..inner_end,
                                tex,
                            });
                        } else if env_name == "abstract" {
                            let paragraphs = parse_abstract_paragraphs(source, inner_start, inner_end);
                            if !paragraphs.is_empty() {
                                blocks.push(VisualBlock::Abstract { range: content_pos..env_end, paragraphs });
                            }
                        } else if env_name == "itemize" || env_name == "enumerate" {
                            parse_list_env(source, inner_start, inner_end, env_name == "enumerate", list_depth, blocks);
                        } else if env_name == "quote" || env_name == "quotation" {
                            let content_range =
                                trim_range(source, inner_start, inner_end).unwrap_or(inner_start..inner_start);
                            let inline = parse_inline(source, content_range.clone());
                            blocks.push(VisualBlock::Quote { range: content_pos..env_end, content_range, inline });
                        } else if matches!(env_name.as_str(), "table" | "table*" | "tabular" | "tabularx" | "longtable")
                        {
                            let direct = matches!(env_name.as_str(), "tabular" | "tabularx" | "longtable");
                            blocks.push(parse_table_env(source, content_pos..env_end, inner_start, inner_end, direct));
                        } else if matches!(env_name.as_str(), "figure" | "figure*" | "wrapfigure") {
                            blocks.push(parse_figure_env(
                                source,
                                content_pos..env_end,
                                inner_start,
                                inner_end,
                                pgf_styles,
                            ));
                        } else if matches!(env_name.as_str(), "tikzpicture" | "axis") {
                            let plots =
                                crate::latex::pgfplots::extract_plots(&source[content_pos..env_end], pgf_styles);
                            if !plots.is_empty() {
                                blocks.push(VisualBlock::Figure {
                                    range: content_pos..env_end,
                                    images: Vec::new(),
                                    plots,
                                    caption: None,
                                });
                            }
                        } else if matches!(
                            env_name.as_str(),
                            "center"
                                | "flushleft"
                                | "flushright"
                                | "minipage"
                                | "frame"
                                | "columns"
                                | "column"
                                | "subfigure"
                        ) {
                            let body_inner_start = skip_env_header_args(source, inner_start, inner_end);
                            if body_inner_start <= inner_end {
                                parse_body(source, body_inner_start, inner_end, list_depth, pgf_styles, blocks);
                            }
                        }
                        let after_env = source[env_end..limit].find('\n').map_or(limit, |n| env_end + n + 1);
                        pos = after_env;
                        continue;
                    }
                }
            }

            let line_images = extract_all_command_arg_ranges(line, "includegraphics", true);
            if !line_images.is_empty() {
                flush_para(source, &mut para_start, pos, blocks);
                let images =
                    line_images.into_iter().map(|r| line[r].trim().to_owned()).filter(|s| !s.is_empty()).collect();
                blocks.push(VisualBlock::Figure {
                    range: content_pos..line_end,
                    images,
                    plots: Vec::new(),
                    caption: None,
                });
                pos = next_pos;
                continue;
            }

            if is_non_prose_line(line) {
                flush_para(source, &mut para_start, pos, blocks);
                pos = next_pos;
                continue;
            }
        }

        if para_start.is_none() {
            para_start = Some(content_pos);
        }
        pos = next_pos;
    }

    flush_para(source, &mut para_start, limit, blocks);
}

fn skip_env_header_args(source: &str, mut pos: usize, limit: usize) -> usize {
    let bytes = source.as_bytes();
    loop {
        while pos < limit && matches!(bytes[pos], b' ' | b'\t') {
            pos += 1;
        }
        if pos < limit
            && bytes[pos] == b'['
            && let Some(close) = match_delimiter(source, pos, b'[', b']')
            && close < limit
        {
            pos = close + 1;
            continue;
        }
        if pos < limit
            && bytes[pos] == b'{'
            && let Some(close) = match_delimiter(source, pos, b'{', b'}')
            && close < limit
        {
            pos = close + 1;
            continue;
        }
        break;
    }
    pos
}

fn parse_list_env(source: &str, start: usize, end: usize, ordered: bool, depth: usize, blocks: &mut Vec<VisualBlock>) {
    let mut item_starts: Vec<(usize, usize)> = Vec::new();
    let mut i = start;
    let mut env_nesting = 0usize;

    while i < end {
        if source[i..end].starts_with("\\begin{")
            && let Some(close) = match_delimiter(source, i + 6, b'{', b'}')
            && close < end
        {
            env_nesting += 1;
            i = close + 1;
            continue;
        }
        if source[i..end].starts_with("\\end{")
            && let Some(close) = match_delimiter(source, i + 4, b'{', b'}')
            && close < end
        {
            env_nesting = env_nesting.saturating_sub(1);
            i = close + 1;
            continue;
        }
        if env_nesting == 0 && source[i..end].starts_with("\\item") {
            let after = i + 5;
            if after >= end || !source.as_bytes()[after].is_ascii_alphabetic() {
                let mut content = skip_ws_inline(source, after, end);
                if content < end
                    && source.as_bytes()[content] == b'['
                    && let Some(close_br) = match_delimiter(source, content, b'[', b']')
                    && close_br < end
                {
                    content = close_br + 1;
                }
                item_starts.push((i, content));
                i = content;
                continue;
            }
        }
        let step = source[i..end].chars().next().map_or(1, char::len_utf8);
        i += step;
    }

    for (idx, &(item_start, raw_content_start)) in item_starts.iter().enumerate() {
        let item_end = item_starts.get(idx + 1).map_or(end, |&(s, _)| s);
        let content_range =
            trim_range(source, raw_content_start, item_end).unwrap_or(raw_content_start..raw_content_start);
        let inline = parse_inline(source, content_range.clone());
        blocks.push(VisualBlock::ListItem {
            ordered,
            ordinal: idx + 1,
            depth,
            item_range: item_start..item_end,
            content_range,
            inline,
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hides_preamble_layout_comments_and_extracts_title_and_numbered_headings() {
        let src = "\\documentclass{article}\n\\usepackage{amsmath}\n\\title{\\textbf{Test Paper}}\n\\author{Ada}\n\\begin{document}\n\\pagestyle{fancy}\n\\fancyhead[CO]{Header}\n\\pagenumbering{roman}\n\\maketitle\n\\tableofcontents\n% hidden comment\n\\begin{abstract}\n\\noindent First summary line.\n\\end{abstract}\n\\section{Introduction}\n\\label{sec:intro}\nHello \\textbf{\\textit{world}} -- nice --- test \\cite{smith2020} with $x^2 + \\alpha_i$.\n\\subsection{Background}\nText with \\'{I}ndice and \\^{e}.\n\\begin{equation}\nE = mc^2\n\\end{equation}\n\\input{Capitulos/intro}\n\\end{document}\n";
        let doc = parse_visual(src);
        assert_eq!(doc.title.as_ref().map(|(_, v)| v.display.as_str()), Some("Test Paper"));
        assert_eq!(doc.author.as_deref(), Some("Ada"));
        assert!(matches!(&doc.blocks[0], VisualBlock::Abstract { paragraphs, .. } if paragraphs.len() == 1));
        assert!(matches!(
            &doc.blocks[1],
            VisualBlock::Heading { level: 1, number: Some(n), inline, .. } if n == "1" && inline.display == "Introduction"
        ));
        if let VisualBlock::Paragraph { inline, .. } = &doc.blocks[2] {
            assert!(inline.display.contains("world"));
            assert!(inline.display.contains('–'));
            assert!(inline.display.contains('—'));
            assert!(inline.display.contains("[smith2020]"));
            assert!(inline.display.contains("x² + αᵢ"));
            assert!(!inline.display.contains("\\label"));
            let world_src = src.find("world").unwrap();
            let mapped = inline.source_to_display(world_src).unwrap();
            assert!(inline.display[mapped..].starts_with("world"));
        } else {
            panic!("expected paragraph");
        }
        assert!(matches!(
            &doc.blocks[3],
            VisualBlock::Heading { level: 2, number: Some(n), .. } if n == "1.1"
        ));
        assert!(matches!(
            &doc.blocks[4],
            VisualBlock::Paragraph { inline, .. } if inline.display.contains("Índice") && inline.display.contains('ê')
        ));
        assert!(matches!(&doc.blocks[5], VisualBlock::DisplayMath { tex, .. } if tex == "E = mc^2"));
        assert!(matches!(&doc.blocks[6], VisualBlock::InputRef { target, .. } if target == "Capitulos/intro"));
    }

    #[test]
    fn parses_table_and_figure_with_optional_caption() {
        let src = "\\begin{table}[h]\n\\centering\n\\caption[Short]{Full \\textbf{Table}}\n\\begin{tabular}{lc}\n\\toprule\nA & B \\\\\n\\midrule\n1 & 2 \\\\\n\\bottomrule\n\\end{tabular}\n\\end{table}\n\n\\begin{figure}[H]\n\\includegraphics[width=0.6\\textwidth]{Figuras/plot.png}\n\\caption[S]{Figure caption}\n\\end{figure}\n";
        let doc = parse_visual(src);
        assert!(matches!(
            &doc.blocks[0],
            VisualBlock::Table { caption: Some(c), rows, .. } if c.display == "Full Table" && rows.len() == 2 && rows[0][0].display == "A"
        ));
        assert!(matches!(
            &doc.blocks[1],
            VisualBlock::Figure { images, caption: Some(c), .. } if images == &vec!["Figuras/plot.png".to_owned()] && c.display == "Figure caption"
        ));
    }

    #[test]
    fn parses_standalone_wrapped_container_and_multi_images() {
        let src = "\\graphicspath{{./Figuras/}{images/}}\n\\begin{document}\n\\includegraphics[width=0.5\\textwidth]{a.png}\n\\rotatebox{-90}{\\includegraphics[width=4cm]{b.jpg}}\n\\begin{center}\n\\includegraphics{c.png}\n\\end{center}\n\\begin{figure}\n\\begin{subfigure}[t]{0.48\\textwidth}\n\\includegraphics{d1.png}\n\\end{subfigure}\n\\begin{subfigure}[t]{0.48\\textwidth}\n\\includegraphics{d2.png}\n\\end{subfigure}\n\\caption{Both}\n\\end{figure}\n\\end{document}\n";
        let doc = parse_visual(src);
        assert_eq!(doc.graphics_paths, vec!["./Figuras/", "images/"]);
        assert!(matches!(&doc.blocks[0], VisualBlock::Figure { images, .. } if images == &vec!["a.png".to_owned()]));
        assert!(matches!(&doc.blocks[1], VisualBlock::Figure { images, .. } if images == &vec!["b.jpg".to_owned()]));
        assert!(matches!(&doc.blocks[2], VisualBlock::Figure { images, .. } if images == &vec!["c.png".to_owned()]));
        assert!(matches!(
            &doc.blocks[3],
            VisualBlock::Figure { images, caption: Some(c), .. }
                if images == &vec!["d1.png".to_owned(), "d2.png".to_owned()] && c.display == "Both"
        ));
    }

    #[test]
    fn maps_display_range_to_source_and_back() {
        let src = "See \\textbf{important} claim.";
        let vt = parse_inline(src, 0..src.len());
        let src_start = src.find("important").unwrap();
        let src_end = src_start + "important".len();
        let disp = vt.source_range_to_display(src_start..src_end).unwrap();
        assert_eq!(&vt.display[disp.clone()], "important");
        assert_eq!(vt.display_to_source(disp.start, 0, src.len()), src_start);
    }

    #[test]
    fn records_single_noted_multi_cite_and_ref_spans() {
        let src = "A \\cite{foo}, B \\cite[p. 10]{baz}, C \\cite{foo, bar}, and \\ref{sec:intro}.";
        let vt = parse_inline(src, 0..src.len());
        assert_eq!(vt.references.len(), 5);

        let r0 = &vt.references[0];
        assert_eq!(&vt.display[r0.display_range.clone()], "[foo]");
        assert_eq!(r0.kind, VisualReferenceKind::Cite { key: "foo".into(), note: None });

        let r1 = &vt.references[1];
        assert_eq!(&vt.display[r1.display_range.clone()], "[baz, p. 10]");
        assert_eq!(r1.kind, VisualReferenceKind::Cite { key: "baz".into(), note: Some("p. 10".into()) });

        let r2 = &vt.references[2];
        let r3 = &vt.references[3];
        assert_eq!(r2.display_range.end, r3.display_range.start);
        assert_eq!(&vt.display[r2.display_range.start..r3.display_range.end], "[foo, bar]");
        assert_eq!(&vt.display[r2.display_range.clone()], "[foo, ");
        assert_eq!(&vt.display[r3.display_range.clone()], "bar]");
        assert_eq!(r2.kind, VisualReferenceKind::Cite { key: "foo".into(), note: None });
        assert_eq!(r3.kind, VisualReferenceKind::Cite { key: "bar".into(), note: None });

        let r4 = &vt.references[4];
        assert_eq!(&vt.display[r4.display_range.clone()], "§sec:intro");
        assert_eq!(r4.kind, VisualReferenceKind::Ref { label: "sec:intro".into() });
    }

    #[test]
    fn hides_pgfplotsset_and_extracts_axis_figure() {
        let src = "\\begin{document}\nIntro paragraph.\n\n\\pgfplotsset{\n    curvas/.style={height=3.4cm, grid=major, xlabel={X}}\n}\n\n\\begin{figure}[H]\n\\begin{tikzpicture}\n\\begin{axis}[curvas, ylabel={Y}]\n    \\addplot[blue, solid] coordinates {(1,2)(2,3)};\n    \\addlegendentry{Train}\n\\end{axis}\n\\end{tikzpicture}\n\\caption{Curve}\n\\end{figure}\n\\end{document}\n";
        let doc = parse_visual(src);
        assert_eq!(doc.blocks.len(), 2);
        assert!(
            matches!(&doc.blocks[0], VisualBlock::Paragraph { inline, .. } if inline.display == "Intro paragraph.")
        );
        assert!(matches!(
            &doc.blocks[1],
            VisualBlock::Figure { plots, caption: Some(c), .. }
                if plots.len() == 1 && plots[0].xlabel.as_deref() == Some("X") && plots[0].ylabel.as_deref() == Some("Y") && c.display == "Curve"
        ));
    }

    #[test]
    fn collapses_linebreak_whitespace_and_indentation() {
        let src = "Hello world.\n    Next line.";
        let vt = parse_inline(src, 0..src.len());
        assert_eq!(vt.display, "Hello world. Next line.");
        let next_src = src.find("Next").unwrap();
        let next_disp = vt.source_to_display(next_src).unwrap();
        assert!(vt.display[next_disp..].starts_with("Next"));
        assert_eq!(vt.display_to_source(next_disp, 0, src.len()), next_src);

        let crlf = "First   \r\n\t\t  second";
        assert_eq!(parse_inline(crlf, 0..crlf.len()).display, "First second");

        let explicit_break = "Line one\\\\\n    Line two";
        assert_eq!(parse_inline(explicit_break, 0..explicit_break.len()).display, "Line one\nLine two");

        let comment_tight = "foo%\n    bar";
        assert_eq!(parse_inline(comment_tight, 0..comment_tight.len()).display, "foobar");

        let comment_spaced = "foo %\n    bar";
        assert_eq!(parse_inline(comment_spaced, 0..comment_spaced.len()).display, "foo bar");

        let wrapped = "\\label{a}\n    Hello\n    ";
        assert_eq!(parse_inline(wrapped, 0..wrapped.len()).display, "Hello");

        let typing = "Hello ";
        assert_eq!(parse_inline(typing, 0..typing.len()).display, "Hello ");
    }
}
