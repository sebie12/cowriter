//! Citations in the draft: where `[n]` goes after a claim, and how the
//! Citations tab groups a project's citations by source.

use std::collections::HashMap;

use crate::api::{Citation, ProofreadIssue, Verdict};

const CLOSING_PUNCTUATION: [char; 6] = ['.', ',', ';', ':', '!', '?'];

const NON_TERMINAL_ABBREVS: &[&str] = &[
    "fig", "figs", "eq", "eqs", "sec", "secs", "tab", "tabs", "dr", "mr", "mrs", "ms", "prof", "st", "no", "nos",
    "vol", "pp", "p", "vs", "cf", "approx", "resp", "ref", "refs", "ch", "chap", "art", "e.g", "i.e",
];

const LATEX_BLOCK_COMMANDS: &[&str] =
    &["section", "subsection", "subsubsection", "chapter", "paragraph", "subparagraph", "item", "begin", "end", "part"];

const LATEX_SKIP_ARG_COMMANDS: &[&str] = &[
    "cite",
    "citep",
    "citet",
    "citealt",
    "citealp",
    "autocite",
    "textcite",
    "parencite",
    "ref",
    "eqref",
    "autoref",
    "pageref",
    "cref",
    "Cref",
    "label",
    "url",
    "href",
    "texttt",
    "includegraphics",
    "input",
    "include",
    "footnote",
];

fn clamp_boundary(text: &str, mut offset: usize) -> usize {
    offset = offset.min(text.len());
    while offset > 0 && !text.is_char_boundary(offset) {
        offset -= 1;
    }
    offset
}

fn trim_hws_before(bytes: &[u8], mut offset: usize) -> usize {
    while offset > 0 && matches!(bytes[offset - 1], b' ' | b'\t') {
        offset -= 1;
    }
    offset
}

fn trim_ws_and_hws_before(bytes: &[u8], mut offset: usize) -> usize {
    while offset > 0 && matches!(bytes[offset - 1], b' ' | b'\t' | b'\r' | b'\n') {
        offset -= 1;
    }
    offset
}

fn skip_balanced(bytes: &[u8], open_pos: usize, open: u8, close: u8) -> Option<usize> {
    if open_pos >= bytes.len() || bytes[open_pos] != open {
        return None;
    }
    let mut depth = 0usize;
    let mut i = open_pos;
    while i < bytes.len() {
        if bytes[i] == b'\\' {
            i = (i + 2).min(bytes.len());
            continue;
        }
        if bytes[i] == open {
            depth += 1;
        } else if bytes[i] == close {
            depth -= 1;
            if depth == 0 {
                return Some(i + 1);
            }
        }
        i += 1;
    }
    None
}

fn has_more_in_paragraph(bytes: &[u8], mut pos: usize) -> bool {
    while pos < bytes.len() {
        match bytes[pos] {
            b' ' | b'\t' | b'\r' => pos += 1,
            b'\n' => {
                let mut p = pos + 1;
                while p < bytes.len() && matches!(bytes[p], b' ' | b'\t' | b'\r') {
                    p += 1;
                }
                if p >= bytes.len() || bytes[p] == b'\n' {
                    return false;
                }
                return true;
            }
            _ => return true,
        }
    }
    false
}

fn is_paragraph_break(bytes: &[u8], nl_pos: usize) -> bool {
    let mut p = nl_pos + 1;
    while p < bytes.len() && matches!(bytes[p], b' ' | b'\t' | b'\r') {
        p += 1;
    }
    p < bytes.len() && bytes[p] == b'\n'
}

fn line_starts_with_block_command(text: &str, line_start: usize) -> bool {
    let bytes = text.as_bytes();
    let mut p = line_start;
    while p < bytes.len() && matches!(bytes[p], b' ' | b'\t') {
        p += 1;
    }
    if p >= bytes.len() || bytes[p] != b'\\' {
        return false;
    }
    let name_start = p + 1;
    let mut name_end = name_start;
    while name_end < bytes.len() && bytes[name_end].is_ascii_alphabetic() {
        name_end += 1;
    }
    name_end > name_start && LATEX_BLOCK_COMMANDS.contains(&&text[name_start..name_end])
}

fn preceding_word_lower(text: &str, dot_pos: usize) -> String {
    let bytes = text.as_bytes();
    let mut s = dot_pos;
    while s > 0 && (bytes[s - 1].is_ascii_alphabetic() || bytes[s - 1] == b'.') {
        s -= 1;
    }
    text[s..dot_pos].to_ascii_lowercase()
}

fn is_sentence_period(text: &str, dot_pos: usize) -> bool {
    let bytes = text.as_bytes();
    if dot_pos + 1 < bytes.len() && bytes[dot_pos + 1].is_ascii_alphanumeric() {
        return false;
    }
    let word = preceding_word_lower(text, dot_pos);
    if NON_TERMINAL_ABBREVS.contains(&word.as_str()) && has_more_in_paragraph(bytes, dot_pos + 1) {
        return false;
    }
    if matches!(word.as_str(), "al" | "etc") {
        let mut p = dot_pos + 1;
        if p < bytes.len() && matches!(bytes[p], b',' | b';' | b')' | b'~') {
            return false;
        }
        if p < bytes.len() && bytes[p].is_ascii_digit() {
            return false;
        }
        let had_hws = p < bytes.len() && matches!(bytes[p], b' ' | b'\t');
        while p < bytes.len() && matches!(bytes[p], b' ' | b'\t') {
            p += 1;
        }
        if had_hws && p < bytes.len() && bytes[p].is_ascii_lowercase() {
            return false;
        }
    }
    true
}

fn trailing_terminator_offset(text: &str, start: usize, end: usize) -> Option<usize> {
    let bytes = text.as_bytes();
    let mut pos = trim_hws_before(bytes, end);
    if pos <= start {
        return None;
    }
    while pos > start {
        let Some(ch) = text[start..pos].chars().next_back() else { break };
        if matches!(ch, '"' | '\'' | ')' | ']' | '”' | '’' | '}') {
            pos -= ch.len_utf8();
        } else {
            break;
        }
    }
    let mut found = false;
    while pos > start {
        let ch = bytes[pos - 1];
        if matches!(ch, b'!' | b'?') || (ch == b'.' && (found || is_sentence_period(text, pos - 1))) {
            found = true;
            pos -= 1;
        } else {
            break;
        }
    }
    found.then_some(pos)
}

fn skip_latex_math(bytes: &[u8], dollar_pos: usize) -> usize {
    let is_double = dollar_pos + 1 < bytes.len() && bytes[dollar_pos + 1] == b'$';
    let mut p = dollar_pos + if is_double { 2 } else { 1 };
    while p < bytes.len() {
        if bytes[p] == b'\\' {
            p = (p + 2).min(bytes.len());
            continue;
        }
        if bytes[p] == b'\n' && is_paragraph_break(bytes, p) {
            return p;
        }
        if bytes[p] == b'$' {
            if is_double {
                if p + 1 < bytes.len() && bytes[p + 1] == b'$' {
                    return p + 2;
                }
            } else {
                return p + 1;
            }
        }
        p += 1;
    }
    bytes.len()
}

pub fn sentence_citation_offset(text: &str, highlight_start: usize, highlight_end: usize, is_latex: bool) -> usize {
    let start = clamp_boundary(text, highlight_start);
    let end = clamp_boundary(text, highlight_end).max(start);
    if let Some(pos) = trailing_terminator_offset(text, start, end) {
        return pos;
    }
    let bytes = text.as_bytes();
    let mut i = end;
    while i < bytes.len() {
        let b = bytes[i];
        if b == b'\n' {
            if is_paragraph_break(bytes, i) {
                return trim_hws_before(bytes, if i > 0 && bytes[i - 1] == b'\r' { i - 1 } else { i });
            }
            if is_latex && line_starts_with_block_command(text, i + 1) {
                return trim_hws_before(bytes, if i > 0 && bytes[i - 1] == b'\r' { i - 1 } else { i });
            }
            i += 1;
            continue;
        }
        if is_latex {
            if b == b'%' {
                let mut nl = i + 1;
                while nl < bytes.len() && bytes[nl] != b'\n' {
                    nl += 1;
                }
                if nl >= bytes.len() || is_paragraph_break(bytes, nl) || line_starts_with_block_command(text, nl + 1) {
                    return trim_ws_and_hws_before(bytes, i);
                }
                i = nl + 1;
                continue;
            }
            if b == b'$' {
                i = skip_latex_math(bytes, i);
                continue;
            }
            if b == b'\\' && i + 1 < bytes.len() {
                let next = bytes[i + 1];
                if next == b'\\' {
                    let mut p = i + 2;
                    while p < bytes.len() && matches!(bytes[p], b' ' | b'\t' | b'\r') {
                        p += 1;
                    }
                    if p < bytes.len()
                        && bytes[p] == b'\n'
                        && (is_paragraph_break(bytes, p) || line_starts_with_block_command(text, p + 1))
                    {
                        return trim_hws_before(bytes, i);
                    }
                    i += 2;
                    continue;
                }
                if next.is_ascii_alphabetic() {
                    let name_start = i + 1;
                    let mut name_end = name_start;
                    while name_end < bytes.len() && bytes[name_end].is_ascii_alphabetic() {
                        name_end += 1;
                    }
                    let name = &text[name_start..name_end];
                    let mut line_start = i;
                    while line_start > 0 && bytes[line_start - 1] != b'\n' {
                        line_start -= 1;
                    }
                    let only_hws_before = bytes[line_start..i].iter().all(|c| matches!(c, b' ' | b'\t'));
                    if only_hws_before && LATEX_BLOCK_COMMANDS.contains(&name) && i > end {
                        return trim_ws_and_hws_before(bytes, line_start);
                    }
                    let mut after = name_end;
                    if after < bytes.len() && bytes[after] == b'*' {
                        after += 1;
                    }
                    if LATEX_SKIP_ARG_COMMANDS.contains(&name) {
                        let mut p = after;
                        while p < bytes.len() && matches!(bytes[p], b' ' | b'\t') {
                            p += 1;
                        }
                        while p < bytes.len() && bytes[p] == b'[' {
                            if let Some(next_p) = skip_balanced(bytes, p, b'[', b']') {
                                p = next_p;
                                while p < bytes.len() && matches!(bytes[p], b' ' | b'\t') {
                                    p += 1;
                                }
                            } else {
                                break;
                            }
                        }
                        let max_braces = if name == "href" { 2 } else { 1 };
                        for _ in 0..max_braces {
                            if p < bytes.len() && bytes[p] == b'{' {
                                if let Some(next_p) = skip_balanced(bytes, p, b'{', b'}') {
                                    p = next_p;
                                    while p < bytes.len() && matches!(bytes[p], b' ' | b'\t') {
                                        p += 1;
                                    }
                                } else {
                                    break;
                                }
                            } else {
                                break;
                            }
                        }
                        i = p;
                        continue;
                    }
                    i = after;
                    continue;
                }
                let ch = text[i..].chars().next().unwrap_or('\\');
                i += ch.len_utf8();
                continue;
            }
        }
        if matches!(b, b'!' | b'?') {
            return i;
        }
        if b == b'.' && is_sentence_period(text, i) {
            return i;
        }
        let ch = text[i..].chars().next().unwrap();
        i += ch.len_utf8();
    }
    trim_hws_before(bytes, bytes.len())
}

pub fn draft_citation_mark(prefix: &str, number: i64) -> String {
    if prefix.ends_with(char::is_whitespace) { format!("[{number}]") } else { format!(" [{number}]") }
}

pub fn latex_citation_mark(prefix: &str, number: i64, cite_key: Option<&str>) -> String {
    match cite_key.map(str::trim).filter(|key| !key.is_empty()) {
        Some(key) => {
            if prefix.ends_with(char::is_whitespace) || prefix.ends_with('~') {
                format!("\\cite{{{key}}}")
            } else {
                format!("~\\cite{{{key}}}")
            }
        }
        None => draft_citation_mark(prefix, number),
    }
}

pub fn citation_insertion(quote: &str, number: i64) -> (usize, String) {
    let body = quote.trim_end_matches(CLOSING_PUNCTUATION);
    let back = quote.len() - body.len();
    let mark = draft_citation_mark(body, number);
    (back, mark)
}

pub fn latex_citation_insertion(quote: &str, number: i64, cite_key: Option<&str>) -> (usize, String) {
    let body = quote.trim_end_matches(CLOSING_PUNCTUATION);
    let back = quote.len() - body.len();
    let mark = latex_citation_mark(body, number, cite_key);
    (back, mark)
}

/// A source's citations under its number, in number order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CitedSource {
    pub number: i64,
    pub document_id: i64,
    pub citations: Vec<Citation>,
}

pub fn group_by_source(citations: &[Citation]) -> Vec<CitedSource> {
    let mut groups: Vec<CitedSource> = Vec::new();
    for citation in citations {
        match groups.iter_mut().find(|group| group.document_id == citation.document_id) {
            Some(group) => group.citations.push(citation.clone()),
            None => groups.push(CitedSource {
                number: citation.number,
                document_id: citation.document_id,
                citations: vec![citation.clone()],
            }),
        }
    }
    groups.sort_by_key(|group| group.number);
    groups
}

/// Gives the Work tab's supported claims the numbers they'd be cited with:
/// a source already cited keeps its number, the others take the next free
/// ones in the order they appear in `issues`. The server decides the real
/// number on citing; this keeps the cards' "Cite as [n]" in step with it.
pub fn renumber(issues: &mut [ProofreadIssue], citations: &[Citation]) {
    let mut numbers: HashMap<i64, i64> = HashMap::new();
    let mut keys: HashMap<i64, String> = HashMap::new();
    for citation in citations {
        numbers.entry(citation.document_id).or_insert(citation.number);
        if let Some(key) = citation.cite_key.as_deref().map(str::trim).filter(|k| !k.is_empty()) {
            keys.entry(citation.document_id).or_insert_with(|| key.to_owned());
        }
    }
    let mut next = citations.iter().map(|c| c.number).max().unwrap_or(0) + 1;
    for issue in issues.iter_mut() {
        let Some(source) = issue.source.as_mut().filter(|s| s.verdict == Verdict::Supports) else { continue };
        let number = *numbers.entry(source.document_id).or_insert_with(|| {
            next += 1;
            next - 1
        });
        source.number = Some(number);
        if source.cite_key.is_none()
            && let Some(key) = keys.get(&source.document_id)
        {
            source.cite_key = Some(key.clone());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::api::{CitationOrigin, IssueSource, IssueType};

    #[test]
    fn citation_goes_before_closing_punctuation() {
        assert_eq!(citation_insertion("Rivers carry sediment", 1), (0, " [1]".into()));
        assert_eq!(citation_insertion("Rivers carry sediment.", 2), (1, " [2]".into()));
        assert_eq!(citation_insertion("Is it so?!", 3), (2, " [3]".into()));
        assert_eq!(citation_insertion("ends with a space ", 4), (0, "[4]".into()));
        assert_eq!(citation_insertion("água é vida.", 5), (1, " [5]".into()));
    }

    fn citation(id: i64, document_id: i64, number: i64) -> Citation {
        Citation {
            id,
            document_id,
            number,
            claim: format!("claim {id}"),
            passage: None,
            page: None,
            origin: CitationOrigin::Draft,
            cite_key: None,
            bib_file: None,
            bib_registered: false,
        }
    }

    #[test]
    fn groups_by_source_in_number_order() {
        let groups = group_by_source(&[citation(1, 7, 2), citation(2, 9, 1), citation(3, 7, 2)]);
        assert_eq!(groups.iter().map(|g| (g.number, g.document_id)).collect::<Vec<_>>(), vec![(1, 9), (2, 7)]);
        assert_eq!(groups[1].citations.iter().map(|c| c.id).collect::<Vec<_>>(), vec![1, 3]);
    }

    fn finding(id: &str, document_id: i64, verdict: Verdict) -> ProofreadIssue {
        ProofreadIssue {
            id: id.into(),
            kind: if verdict == Verdict::Supports { IssueType::Source } else { IssueType::Claim },
            start: 0,
            end: 1,
            quote: "q".into(),
            explanation: String::new(),
            suggestion: None,
            source: Some(IssueSource {
                verdict,
                document_id,
                filename: String::new(),
                chunk_id: None,
                page: None,
                passage: String::new(),
                number: Some(99),
                cite_key: None,
            }),
        }
    }

    #[test]
    fn renumbers_after_what_is_already_cited() {
        let mut issues = vec![
            finding("a", 5, Verdict::Supports),
            finding("b", 7, Verdict::Contradicts),
            finding("c", 9, Verdict::Supports),
            finding("d", 5, Verdict::Supports),
            finding("e", 3, Verdict::Supports),
        ];
        // Source 9 was cited as [2] meanwhile (out of order): source 5 moves to [3].
        renumber(&mut issues, &[citation(1, 4, 1), citation(2, 9, 2)]);
        let numbers: Vec<_> = issues.iter().map(|i| i.source.as_ref().unwrap().number).collect();
        assert_eq!(numbers, vec![Some(3), Some(99), Some(2), Some(3), Some(4)]);
    }

    #[test]
    fn latex_citation_prefers_cite_key() {
        assert_eq!(latex_citation_insertion("Claim here.", 3, Some("smith2020")), (1, "~\\cite{smith2020}".into()));
        assert_eq!(latex_citation_insertion("Claim here~", 3, Some("smith2020")), (0, "\\cite{smith2020}".into()));
        assert_eq!(latex_citation_insertion("Claim here ", 3, Some("smith2020")), (0, "\\cite{smith2020}".into()));
        assert_eq!(latex_citation_insertion("Claim here.", 3, Some("  ")), (1, " [3]".into()));
        assert_eq!(latex_citation_insertion("Claim here ", 2, None), (0, "[2]".into()));
    }

    #[test]
    fn sentence_offset_advances_to_end_of_sentence() {
        let plain = "Rivers carry sediment during floods. Next sentence.";
        let end = plain.find("sediment").unwrap() + "sediment".len();
        let off = sentence_citation_offset(plain, 0, end, false);
        assert_eq!(&plain[..off], "Rivers carry sediment during floods");

        let ended = "Rivers carry sediment. Next sentence.";
        let end2 = ended.find('.').unwrap() + 1;
        assert_eq!(&ended[..sentence_citation_offset(ended, 0, end2, false)], "Rivers carry sediment");

        let bang = "Is it so?! Next.";
        let end3 = bang.find('!').unwrap() + 1;
        assert_eq!(&bang[..sentence_citation_offset(bang, 0, end3, false)], "Is it so");

        let tricky = "Accuracy is 0.95, e.g. in Fig. 1, as Smith et al. showed with Dr. Ada.";
        let t_end = tricky.find("0.95").unwrap() + 4;
        assert_eq!(&tricky[..sentence_citation_offset(tricky, 0, t_end, false)], &tricky[..tricky.len() - 1]);

        let latex = "Visit \\textbf{our site} at \\url{https://example.com} with $x = 3.14$ and \\cite[p. 3]{a}. Next.";
        let l_start = latex.find("our site").unwrap();
        let l_end = l_start + "our site".len();
        assert_eq!(
            &latex[..sentence_citation_offset(latex, l_start, l_end, true)],
            "Visit \\textbf{our site} at \\url{https://example.com} with $x = 3.14$ and \\cite[p. 3]{a}"
        );

        let no_period = "First item has no period\n\\end{itemize}";
        assert_eq!(&no_period[..sentence_citation_offset(no_period, 0, 10, true)], "First item has no period");

        let para = "Clause without period   \n\nNext paragraph.";
        assert_eq!(&para[..sentence_citation_offset(para, 0, 6, false)], "Clause without period");

        let comment_end = "Line with note\n% comment\n\\section{Next}";
        assert_eq!(&comment_end[..sentence_citation_offset(comment_end, 0, 9, true)], "Line with note");

        let quoted = "He said \"rivers carry silt.\" Next.";
        let q_end = quoted.find("Next").unwrap() - 1;
        assert_eq!(&quoted[..sentence_citation_offset(quoted, 0, q_end, false)], "He said \"rivers carry silt");
    }
}
