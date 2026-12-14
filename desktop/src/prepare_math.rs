//! A port of `prepareMath` from the web app's `MarkdownContent.tsx`: rewrites
//! the TeX delimiters our sources and models use into the `$$` that the
//! markdown parser reads as math.
//!
//! - `\( … \)` (OCR'd PDFs, many models) becomes inline math, and so does
//!   `\\( … \\)`: the same delimiters with markdown-escaped backslashes, as
//!   OCR'd table cells store them.
//! - `\[ … \]` becomes display math only when it fills its own lines: LaTeX
//!   converted by pandoc also has escaped brackets that are not math.
//! - Single `$ … $` (many models) becomes inline math under Pandoc's rule: the
//!   opening `$` is followed by a non-space, the closing one follows a
//!   non-space and is not followed by a digit, both on one line. So prices
//!   (`$150/hour`, `$5 and $10`) stay as written; `\$` is never a delimiter.
//! - Pandoc writes subscripts as `r_(g)`; those underscores are escaped so two
//!   of them don't turn the text between into emphasis.
//! - A table cell that is only bare TeX (`94 \\pm 2`) becomes math.
//!
//! Code blocks and inline code are left alone.

/// Splits off fenced code blocks (to the closing fence or the end) and
/// single-line inline code: `(prose, is_code)` pieces in order.
fn split_code(content: &str) -> Vec<(&str, bool)> {
    let mut parts = Vec::new();
    let mut prose_start = 0;
    let mut i = 0;
    let bytes = content.as_bytes();
    while i < bytes.len() {
        // Bytes, so `i` may sit inside a character; slices happen only at backticks.
        if bytes[i..].starts_with(b"```") {
            let end = content[i + 3..].find("```").map_or(content.len(), |at| i + 3 + at + 3);
            parts.push((&content[prose_start..i], false));
            parts.push((&content[i..end], true));
            i = end;
            prose_start = end;
        } else if bytes[i] == b'`' {
            match content[i + 1..].find(['`', '\n']) {
                Some(at) if bytes[i + 1 + at] == b'`' => {
                    let end = i + 1 + at + 1;
                    parts.push((&content[prose_start..i], false));
                    parts.push((&content[i..end], true));
                    i = end;
                    prose_start = end;
                }
                _ => i += 1,
            }
        } else {
            i += 1;
        }
    }
    parts.push((&content[prose_start..], false));
    parts
}

/// Inline math for `inner`; `escaped` when it came from markdown that
/// doubled each backslash.
fn inline_math(inner: &str, escaped: bool) -> String {
    let tex = if escaped { inner.replace("\\\\", "\\") } else { inner.to_owned() };
    let joined = tex.lines().map(str::trim).collect::<Vec<_>>().join(" ");
    format!("$${}$$", joined.trim())
}

fn has_tex_command(value: &str) -> bool {
    let bytes = value.as_bytes();
    bytes
        .windows(2)
        .any(|w| (w[0] == b'\\' && w[1].is_ascii_alphabetic()) || ((w[0] == b'^' || w[0] == b'_') && w[1] == b'{'))
}

/// True for a cell that is only a TeX value: no words once the commands
/// are removed.
fn is_bare_tex(value: &str) -> bool {
    if value.is_empty() || value.contains("$$") || value.contains("\\(") || !has_tex_command(value) {
        return false;
    }
    // Drop `\\+[A-Za-z]+` commands, then `{…}` groups.
    let mut stripped = String::new();
    let chars: Vec<char> = value.chars().collect();
    let mut i = 0;
    while i < chars.len() {
        if chars[i] == '\\' {
            let mut j = i;
            while j < chars.len() && chars[j] == '\\' {
                j += 1;
            }
            let mut k = j;
            while k < chars.len() && chars[k].is_ascii_alphabetic() {
                k += 1;
            }
            if k > j {
                i = k;
                continue;
            }
        }
        stripped.push(chars[i]);
        i += 1;
    }
    let mut without_groups = String::new();
    let mut rest = stripped.as_str();
    while let Some(open) = rest.find('{') {
        match rest[open..].find('}') {
            Some(close) => {
                without_groups.push_str(&rest[..open]);
                rest = &rest[open + close + 1..];
            }
            None => break,
        }
    }
    without_groups.push_str(rest);
    let mut run = 0;
    for c in without_groups.chars() {
        run = if c.is_ascii_alphabetic() { run + 1 } else { 0 };
        if run >= 3 {
            return false;
        }
    }
    true
}

fn is_separator_row(line: &str) -> bool {
    let rest = line.trim_end();
    rest.starts_with('|') && rest.len() > 1 && rest[1..].chars().all(|c| matches!(c, ' ' | '\t' | ':' | '|' | '-'))
}

/// Splits a table row on `|` not preceded by a backslash.
fn split_cells(line: &str) -> Vec<&str> {
    let mut cells = Vec::new();
    let mut start = 0;
    let bytes = line.as_bytes();
    for (i, &b) in bytes.iter().enumerate() {
        if b == b'|' && (i == 0 || bytes[i - 1] != b'\\') {
            cells.push(&line[start..i]);
            start = i + 1;
        }
    }
    cells.push(&line[start..]);
    cells
}

/// OCR'd tables write values like `94 \\pm 2` as bare TeX without
/// delimiters: a cell that is only that becomes math.
fn table_row_math(line: &str) -> String {
    if !line.starts_with('|') || is_separator_row(line) {
        return line.to_owned();
    }
    split_cells(line)
        .into_iter()
        .map(|cell| {
            let trimmed = cell.trim();
            if is_bare_tex(trimmed) {
                format!(" {} ", inline_math(trimmed, cell.contains("\\\\")))
            } else {
                cell.to_owned()
            }
        })
        .collect::<Vec<_>>()
        .join("|")
}

/// `_(` not preceded by a backslash becomes `\_(`.
fn escape_pandoc_subscripts(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut previous = None;
    let mut chars = text.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '_' && chars.peek() == Some(&'(') && previous != Some('\\') {
            out.push('\\');
        }
        out.push(c);
        previous = Some(c);
    }
    out
}

/// `\[ … \]` filling its own lines (spaces and tabs around allowed) becomes
/// a display block; the math may span lines and ends at the first `\]` that
/// closes a line.
fn display_brackets(text: &str) -> String {
    let mut out = String::new();
    let mut rest = text;
    'outer: loop {
        // Find a line whose first non-blank characters are `\[`.
        let mut line_start = 0;
        loop {
            let line = &rest[line_start..];
            let indent = line.len() - line.trim_start_matches([' ', '\t']).len();
            if line[indent..].starts_with("\\[") {
                let math_start = line_start + indent + 2;
                // The first `\]` followed by blanks to the end of its line.
                let mut search = math_start;
                while let Some(at) = rest[search..].find("\\]") {
                    let close = search + at;
                    let after = &rest[close + 2..];
                    let blanks = after.len() - after.trim_start_matches([' ', '\t']).len();
                    let line_end = close + 2 + blanks;
                    if close > math_start && (line_end == rest.len() || rest.as_bytes()[line_end] == b'\n') {
                        out.push_str(&rest[..line_start]);
                        out.push_str(&format!("\n$$\n{}\n$$\n", rest[math_start..close].trim()));
                        rest = &rest[line_end..];
                        continue 'outer;
                    }
                    search = close + 2;
                }
            }
            match rest[line_start..].find('\n') {
                Some(nl) => line_start += nl + 1,
                None => break 'outer,
            }
        }
    }
    out.push_str(rest);
    out
}

/// `\( … \)` and `\\( … \\)` become inline math.
fn inline_parens(text: &str) -> String {
    let mut out = String::new();
    let mut i = 0;
    while i < text.len() {
        let rest = &text[i..];
        let found = if let Some(after) = rest.strip_prefix("\\\\(") {
            after.find("\\\\)").filter(|at| *at > 0).map(|at| (3, at, true))
        } else if let Some(after) = rest.strip_prefix("\\(") {
            after.find("\\)").filter(|at| *at > 0).map(|at| (2, at, false))
        } else {
            None
        };
        match found {
            Some((open, len, escaped)) => {
                out.push_str(&inline_math(&rest[open..open + len], escaped));
                i += open + len + open;
            }
            None => {
                let c = rest.chars().next().unwrap_or(' ');
                out.push(c);
                i += c.len_utf8();
            }
        }
    }
    out
}

/// Single-dollar inline math becomes `$$…$$`; existing `$$` pairs are copied
/// as they are.
fn single_dollars(text: &str) -> String {
    let bytes = text.as_bytes();
    let mut out = String::with_capacity(text.len());
    let mut copied = 0;
    let mut i = 0;
    while i < bytes.len() {
        match bytes[i] {
            b'\\' => i += 2,
            b'$' if bytes.get(i + 1) == Some(&b'$') => {
                i = text[i + 2..].find("$$").map_or(bytes.len(), |at| i + 2 + at + 2);
            }
            b'$' => {
                let open = i;
                let mut close = None;
                if bytes.get(open + 1).is_some_and(|b| !b.is_ascii_whitespace()) {
                    let mut j = open + 1;
                    while j < bytes.len() && bytes[j] != b'\n' {
                        match bytes[j] {
                            b'\\' => j += 2,
                            b'$' if !bytes[j - 1].is_ascii_whitespace()
                                && !bytes.get(j + 1).is_some_and(u8::is_ascii_digit) =>
                            {
                                close = Some(j);
                                break;
                            }
                            _ => j += 1,
                        }
                    }
                }
                match close {
                    Some(end) => {
                        out.push_str(&text[copied..open]);
                        out.push_str(&format!("$${}$$", &text[open + 1..end]));
                        i = end + 1;
                        copied = i;
                    }
                    None => i += 1,
                }
            }
            _ => i += 1,
        }
    }
    out.push_str(&text[copied..]);
    out
}

pub fn prepare_math(content: &str) -> String {
    split_code(content)
        .into_iter()
        .map(|(part, code)| {
            if code {
                return part.to_owned();
            }
            let text = display_brackets(&escape_pandoc_subscripts(part));
            let text = text.split('\n').map(table_row_math).collect::<Vec<_>>().join("\n");
            inline_parens(&single_dollars(&text))
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::prepare_math;

    #[test]
    fn inline_delimiters() {
        assert_eq!(prepare_math(r"Energy \(E = mc^2\) holds."), "Energy $$E = mc^2$$ holds.");
        assert_eq!(prepare_math(r"cell \\(x \\pm 1\\) end"), r"cell $$x \pm 1$$ end");
        assert_eq!(prepare_math("costs $150/hour"), "costs $150/hour");
    }

    #[test]
    fn single_dollar_math() {
        assert_eq!(
            prepare_math(r"the pool $P_t(\boldsymbol{s})$ under QLE"),
            r"the pool $$P_t(\boldsymbol{s})$$ under QLE"
        );
        assert_eq!(prepare_math("$x$ and $y^2$."), "$$x$$ and $$y^2$$.");
        // Prices: a space after the opening `$` or before the closing one, or a digit after it.
        assert_eq!(prepare_math("$5 and $10"), "$5 and $10");
        assert_eq!(prepare_math("from $5 to $10 today"), "from $5 to $10 today");
        assert_eq!(prepare_math("costs $5$10"), "costs $5$10");
        assert_eq!(prepare_math("a $ b $ c"), "a $ b $ c");
        // Not across lines, not escaped, and display math is left as it is.
        assert_eq!(prepare_math("$a\nb$"), "$a\nb$");
        assert_eq!(prepare_math(r"\$x\$"), r"\$x\$");
        assert_eq!(prepare_math("$$\na$b\n$$ then $c$"), "$$\na$b\n$$ then $$c$$");
        assert_eq!(prepare_math("`$x$` and $y$"), "`$x$` and $$y$$");
    }

    #[test]
    fn display_only_on_own_lines() {
        assert_eq!(prepare_math("before\n\\[\na+b\n\\]\nafter"), "before\n\n$$\na+b\n$$\n\nafter");
        assert_eq!(prepare_math("  \\[x\\]  "), "\n$$\nx\n$$\n");
        let link = r"[\[sec:intro\]](#sec:intro)";
        assert_eq!(prepare_math(link), link);
    }

    #[test]
    fn non_ascii_text() {
        assert_eq!(prepare_math("it’s `x` and \\(é\\) ’"), "it’s `x` and $$é$$ ’");
    }

    #[test]
    fn code_is_left_alone() {
        assert_eq!(prepare_math("`\\(x\\)` and \\(y\\)"), "`\\(x\\)` and $$y$$");
        assert_eq!(prepare_math("```\n\\(x\\)\n```"), "```\n\\(x\\)\n```");
    }

    #[test]
    fn pandoc_subscripts_and_tables() {
        assert_eq!(prepare_math("r_(g) and s_(t)"), r"r\_(g) and s\_(t)");
        assert_eq!(prepare_math(r"| a | 94 \\pm 2 |"), r"| a | $$94 \pm 2$$ |");
        assert_eq!(prepare_math("|---|---|"), "|---|---|");
        // Words outside commands and groups keep a cell as text, as in the web app.
        assert_eq!(prepare_math(r"| mean \pm 2 |"), r"| mean \pm 2 |");
        assert_eq!(prepare_math(r"| 166.0^{+5}_{-3} |"), "| $$166.0^{+5}_{-3}$$ |");
    }
}
