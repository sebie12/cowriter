use std::ops::Range;

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct LatexProse {
    pub text: String,
    starts: Vec<usize>,
    ends: Vec<usize>,
}

const UNWRAP_COMMANDS: &[&str] = &[
    "textbf",
    "textit",
    "emph",
    "underline",
    "texttt",
    "sout",
    "textsc",
    "textrm",
    "textsf",
    "section",
    "subsection",
    "subsubsection",
    "paragraph",
    "subparagraph",
    "chapter",
    "part",
    "title",
    "caption",
];

const CITE_COMMANDS: &[&str] = &["cite", "citep", "citet", "citealt", "citealp", "autocite", "textcite", "parencite"];

const SKIP_ARG_COMMANDS: &[&str] = &[
    "label",
    "ref",
    "eqref",
    "autoref",
    "pageref",
    "cref",
    "Cref",
    "usepackage",
    "documentclass",
    "begin",
    "end",
    "includegraphics",
    "bibliographystyle",
    "bibliography",
    "addbibresource",
    "input",
    "include",
];

const SKIP_BARE_COMMANDS: &[&str] = &[
    "centering",
    "maketitle",
    "tableofcontents",
    "listoffigures",
    "listoftables",
    "newpage",
    "clearpage",
    "cleardoublepage",
    "noindent",
    "medskip",
    "bigskip",
    "smallskip",
    "hfill",
    "vfill",
];

impl LatexProse {
    fn push_char(&mut self, ch: char, start: usize, end: usize) {
        self.text.push(ch);
        for _ in 0..ch.len_utf16() {
            self.starts.push(start);
            self.ends.push(end);
        }
    }

    fn push_separator(&mut self, sep: &str, at: usize) {
        if self.text.is_empty() || self.text.ends_with('\n') {
            return;
        }
        for ch in sep.chars() {
            self.push_char(ch, at, at);
        }
    }

    pub fn map_utf16_range(&self, start: usize, end: usize) -> Option<(usize, usize)> {
        if end <= start || end > self.starts.len() {
            return None;
        }
        let s = self.starts[start];
        let e = self.ends[end - 1];
        (s < e).then_some((s, e))
    }
}

fn match_delim(bytes: &[u8], open_pos: usize, open: u8, close: u8) -> Option<usize> {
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

fn find_body_range(source: &str) -> Range<usize> {
    let mut start = 0;
    let mut end = source.len();
    let mut pos = 0;
    for line in source.split_inclusive('\n') {
        let bytes = line.as_bytes();
        let mut i = 0;
        let mut comment = bytes.len();
        while i < bytes.len() {
            if bytes[i] == b'\\' {
                i += 2;
                continue;
            }
            if bytes[i] == b'%' {
                comment = i;
                break;
            }
            i += 1;
        }
        let code = &line[..comment];
        if start == 0
            && let Some(rel) = code.find("\\begin{document}")
        {
            start = pos + rel + "\\begin{document}".len();
        }
        if let Some(rel) = code.find("\\end{document}") {
            end = (pos + rel).max(start);
            break;
        }
        pos += line.len();
    }
    start..end
}

pub fn extract_document(source: &str) -> LatexProse {
    let range = find_body_range(source);
    extract_range_with_mode(source, range, false)
}

pub fn extract_range(source: &str, range: Range<usize>) -> LatexProse {
    extract_range_with_mode(source, range, false)
}

pub fn extract_document_for_corroboration(source: &str) -> LatexProse {
    let range = find_body_range(source);
    extract_range_with_mode(source, range, true)
}

pub fn extract_range_for_corroboration(source: &str, range: Range<usize>) -> LatexProse {
    extract_range_with_mode(source, range, true)
}

fn extract_range_with_mode(source: &str, range: Range<usize>, keep_citations: bool) -> LatexProse {
    let mut start = range.start.min(source.len());
    let mut end = range.end.min(source.len());
    while start < end && !source.is_char_boundary(start) {
        start -= 1;
    }
    while end > start && !source.is_char_boundary(end) {
        end += 1;
    }
    let mut prose = LatexProse::default();
    scan(source, start, end, keep_citations, &mut prose);
    while prose.text.ends_with(char::is_whitespace) {
        let ch = prose.text.pop().unwrap();
        for _ in 0..ch.len_utf16() {
            prose.starts.pop();
            prose.ends.pop();
        }
    }
    prose
}

fn scan(source: &str, start: usize, end: usize, keep_citations: bool, prose: &mut LatexProse) {
    let bytes = source.as_bytes();
    let mut i = start;

    while i < end {
        let b = bytes[i];
        if b == b'%' {
            let nl = source[i..end].find('\n').map_or(end, |off| i + off);
            i = nl;
            continue;
        }
        if b == b'\\' {
            if i + 1 < end {
                let next = bytes[i + 1];
                if matches!(next, b'%' | b'$' | b'&' | b'_' | b'{' | b'}' | b'#') {
                    prose.push_char(next as char, i, i + 2);
                    i += 2;
                    continue;
                }
                if next == b'\\' {
                    prose.push_separator("\n", i);
                    i += 2;
                    continue;
                }
                if next.is_ascii_alphabetic() || next == b'@' {
                    let mut name_end = i + 2;
                    while name_end < end && (bytes[name_end].is_ascii_alphabetic() || bytes[name_end] == b'@') {
                        name_end += 1;
                    }
                    let name = &source[i + 1..name_end];
                    let mut after = name_end;
                    if after < end && bytes[after] == b'*' {
                        after += 1;
                    }
                    if name == "item" {
                        prose.push_separator("\n", i);
                        let mut p = after;
                        while p < end && (bytes[p] == b' ' || bytes[p] == b'\t') {
                            p += 1;
                        }
                        if p < end
                            && bytes[p] == b'['
                            && let Some(close_br) = match_delim(bytes, p, b'[', b']')
                            && close_br < end
                        {
                            p = close_br + 1;
                        }
                        i = p;
                        continue;
                    }
                    if SKIP_BARE_COMMANDS.contains(&name) {
                        i = after;
                        continue;
                    }
                    if CITE_COMMANDS.contains(&name) {
                        let mut p = after;
                        while p < end && (bytes[p] == b' ' || bytes[p] == b'\t') {
                            p += 1;
                        }
                        while p < end && bytes[p] == b'[' {
                            if let Some(close_br) = match_delim(bytes, p, b'[', b']')
                                && close_br < end
                            {
                                p = close_br + 1;
                                while p < end && (bytes[p] == b' ' || bytes[p] == b'\t') {
                                    p += 1;
                                }
                            } else {
                                break;
                            }
                        }
                        if p < end
                            && bytes[p] == b'{'
                            && let Some(close) = match_delim(bytes, p, b'{', b'}')
                            && close < end
                        {
                            p = close + 1;
                        }
                        if keep_citations {
                            let mut pos = i;
                            while pos < p {
                                let ch = source[pos..p].chars().next().unwrap();
                                let next = pos + ch.len_utf8();
                                prose.push_char(ch, pos, next);
                                pos = next;
                            }
                        }
                        i = p;
                        continue;
                    }
                    if SKIP_ARG_COMMANDS.contains(&name) {
                        let mut p = after;
                        while p < end && (bytes[p] == b' ' || bytes[p] == b'\t') {
                            p += 1;
                        }
                        while p < end && bytes[p] == b'[' {
                            if let Some(close_br) = match_delim(bytes, p, b'[', b']')
                                && close_br < end
                            {
                                p = close_br + 1;
                                while p < end && (bytes[p] == b' ' || bytes[p] == b'\t') {
                                    p += 1;
                                }
                            } else {
                                break;
                            }
                        }
                        if p < end
                            && bytes[p] == b'{'
                            && let Some(close) = match_delim(bytes, p, b'{', b'}')
                            && close < end
                        {
                            p = close + 1;
                        }
                        if matches!(name, "begin" | "end") {
                            prose.push_separator("\n", i);
                        }
                        i = p;
                        continue;
                    }
                    if UNWRAP_COMMANDS.contains(&name) {
                        let mut p = after;
                        while p < end && (bytes[p] == b' ' || bytes[p] == b'\t') {
                            p += 1;
                        }
                        if p < end
                            && bytes[p] == b'['
                            && let Some(close_br) = match_delim(bytes, p, b'[', b']')
                            && close_br < end
                        {
                            p = close_br + 1;
                            while p < end && (bytes[p] == b' ' || bytes[p] == b'\t') {
                                p += 1;
                            }
                        }
                        if p < end
                            && bytes[p] == b'{'
                            && let Some(close) = match_delim(bytes, p, b'{', b'}')
                            && close < end
                        {
                            let is_heading = matches!(
                                name,
                                "section"
                                    | "subsection"
                                    | "subsubsection"
                                    | "paragraph"
                                    | "subparagraph"
                                    | "chapter"
                                    | "part"
                                    | "title"
                                    | "caption"
                            );
                            if is_heading {
                                prose.push_separator("\n\n", i);
                            }
                            scan(source, p + 1, close, keep_citations, prose);
                            if is_heading {
                                prose.push_separator("\n\n", close + 1);
                            }
                            i = close + 1;
                            continue;
                        }
                    }
                    i = after;
                    continue;
                }
            }
            i += 1;
            continue;
        }
        if b == b'~' {
            prose.push_char(' ', i, i + 1);
            i += 1;
            continue;
        }
        if b == b'{' || b == b'}' {
            i += 1;
            continue;
        }
        if b == b'\n' {
            let mut p = i + 1;
            while p < end && (bytes[p] == b' ' || bytes[p] == b'\t') {
                p += 1;
            }
            if p < end && bytes[p] == b'\n' {
                prose.push_separator("\n\n", i);
                i = p + 1;
                continue;
            }
            if !prose.text.is_empty() && !prose.text.ends_with('\n') && !prose.text.ends_with(' ') {
                prose.push_char(' ', i, i + 1);
            }
            i += 1;
            continue;
        }
        let ch = source[i..end].chars().next().unwrap();
        let next = i + ch.len_utf8();
        prose.push_char(ch, i, next);
        i = next;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn extracts_body_and_maps_utf16_offsets_to_raw_tex() {
        let src = "\\documentclass{article}\n\\begin{document}\n\\section{Intro}\nThis is \\textbf{bold} text with a typo: recieve.\n% ignored comment\n\\end{document}\n";
        let prose = extract_document(src);
        assert!(!prose.text.contains("documentclass"));
        assert!(!prose.text.contains("ignored comment"));
        let idx = prose.text.find("recieve").unwrap();
        let u16_start = prose.text[..idx].encode_utf16().count();
        let u16_end = u16_start + "recieve".encode_utf16().count();
        let (s, e) = prose.map_utf16_range(u16_start, u16_end).unwrap();
        assert_eq!(&src[s..e], "recieve");
    }

    #[test]
    fn extracts_selected_range_with_global_offsets() {
        let src = "First paragraph.\n\nSecond paragraph has \\emph{accented} café word.\n\nThird.";
        let sel_start = src.find("Second").unwrap();
        let sel_end = src.find("Third").unwrap();
        let prose = extract_range(src, sel_start..sel_end);
        assert!(!prose.text.contains("First"));
        assert!(!prose.text.contains("Third"));
        let idx = prose.text.find("café").unwrap();
        let u16_start = prose.text[..idx].encode_utf16().count();
        let u16_end = u16_start + "café".encode_utf16().count();
        let (s, e) = prose.map_utf16_range(u16_start, u16_end).unwrap();
        assert_eq!(&src[s..e], "café");
    }

    #[test]
    fn corroboration_extraction_keeps_citations() {
        let src = "\\begin{document}\nClaim one~\\cite{smith2020}. Claim two.\n\\end{document}\n";
        let plain = extract_document(src);
        assert!(!plain.text.contains("\\cite{smith2020}"));
        let corr = extract_document_for_corroboration(src);
        assert!(corr.text.contains("\\cite{smith2020}"));
        let idx = corr.text.find("Claim two").unwrap();
        let u16_start = corr.text[..idx].encode_utf16().count();
        let u16_end = u16_start + "Claim two".encode_utf16().count();
        let (s, e) = corr.map_utf16_range(u16_start, u16_end).unwrap();
        assert_eq!(&src[s..e], "Claim two");
    }
}
