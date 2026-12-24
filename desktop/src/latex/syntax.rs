use std::ops::Range;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TokenKind {
    Plain,
    Command,
    Environment,
    Brace,
    Bracket,
    MathDelimiter,
    MathContent,
    Comment,
    Reference,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SyntaxToken {
    pub start: usize,
    pub end: usize,
    pub kind: TokenKind,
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
    "math",
    "displaymath",
];

const REF_COMMANDS: &[&str] = &[
    "cite",
    "citep",
    "citet",
    "citealt",
    "citealp",
    "citeauthor",
    "citeyear",
    "autocite",
    "textcite",
    "parencite",
    "ref",
    "eqref",
    "label",
    "autoref",
    "pageref",
    "cref",
    "Cref",
];

fn push_token(tokens: &mut Vec<SyntaxToken>, start: usize, end: usize, kind: TokenKind) {
    if start >= end {
        return;
    }
    if let Some(last) = tokens.last_mut()
        && last.kind == kind
        && last.end == start
    {
        last.end = end;
        return;
    }
    tokens.push(SyntaxToken { start, end, kind });
}

fn find_char_end(bytes: &[u8], mut i: usize, target: u8) -> Option<usize> {
    while i < bytes.len() {
        if bytes[i] == b'\\' {
            i += 2;
            continue;
        }
        if bytes[i] == target {
            return Some(i);
        }
        i += 1;
    }
    None
}

fn char_len_at(source: &str, i: usize) -> usize {
    source[i..].chars().next().map_or(1, char::len_utf8)
}

pub fn tokenize(source: &str) -> Vec<SyntaxToken> {
    let mut tokens = Vec::new();
    let bytes = source.as_bytes();
    let len = bytes.len();
    let mut i = 0;
    let mut math_mode: Option<MathMode> = None;

    while i < len {
        if let Some(mode) = math_mode {
            match mode {
                MathMode::DoubleDollar => {
                    if i + 1 < len && bytes[i] == b'$' && bytes[i + 1] == b'$' {
                        push_token(&mut tokens, i, i + 2, TokenKind::MathDelimiter);
                        i += 2;
                        math_mode = None;
                        continue;
                    }
                }
                MathMode::SingleDollar => {
                    if bytes[i] == b'$' {
                        push_token(&mut tokens, i, i + 1, TokenKind::MathDelimiter);
                        i += 1;
                        math_mode = None;
                        continue;
                    }
                    if bytes[i] == b'\n' && i + 1 < len && bytes[i + 1] == b'\n' {
                        math_mode = None;
                        push_token(&mut tokens, i, i + 2, TokenKind::Plain);
                        i += 2;
                        continue;
                    }
                }
                MathMode::Paren => {
                    if i + 1 < len && bytes[i] == b'\\' && bytes[i + 1] == b')' {
                        push_token(&mut tokens, i, i + 2, TokenKind::MathDelimiter);
                        i += 2;
                        math_mode = None;
                        continue;
                    }
                }
                MathMode::Bracket => {
                    if i + 1 < len && bytes[i] == b'\\' && bytes[i + 1] == b']' {
                        push_token(&mut tokens, i, i + 2, TokenKind::MathDelimiter);
                        i += 2;
                        math_mode = None;
                        continue;
                    }
                }
                MathMode::Env => {
                    if source[i..].starts_with("\\end{")
                        && let Some(close) = find_char_end(bytes, i + 5, b'}')
                    {
                        let env_name = source[i + 5..close].trim();
                        if MATH_ENVS.contains(&env_name) {
                            push_token(&mut tokens, i, i + 4, TokenKind::Command);
                            push_token(&mut tokens, i + 4, i + 5, TokenKind::Brace);
                            push_token(&mut tokens, i + 5, close, TokenKind::Environment);
                            push_token(&mut tokens, close, close + 1, TokenKind::Brace);
                            i = close + 1;
                            math_mode = None;
                            continue;
                        }
                    }
                }
            }
            if bytes[i] == b'%' {
                let end = source[i..].find('\n').map_or(len, |off| i + off);
                push_token(&mut tokens, i, end, TokenKind::Comment);
                i = end;
                continue;
            }
            if bytes[i] == b'\\' && i + 1 < len {
                let next = i + 1;
                if bytes[next].is_ascii_alphabetic() || bytes[next] == b'@' {
                    let mut end = next + 1;
                    while end < len && (bytes[end].is_ascii_alphabetic() || bytes[end] == b'@') {
                        end += 1;
                    }
                    if end < len && bytes[end] == b'*' {
                        end += 1;
                    }
                    push_token(&mut tokens, i, end, TokenKind::Command);
                    i = end;
                    continue;
                }
                let step = char_len_at(source, next);
                push_token(&mut tokens, i, next + step, TokenKind::MathContent);
                i = next + step;
                continue;
            }
            let step = char_len_at(source, i);
            push_token(&mut tokens, i, i + step, TokenKind::MathContent);
            i += step;
            continue;
        }

        match bytes[i] {
            b'%' => {
                let end = source[i..].find('\n').map_or(len, |off| i + off);
                push_token(&mut tokens, i, end, TokenKind::Comment);
                i = end;
            }
            b'$' => {
                if i + 1 < len && bytes[i + 1] == b'$' {
                    push_token(&mut tokens, i, i + 2, TokenKind::MathDelimiter);
                    i += 2;
                    math_mode = Some(MathMode::DoubleDollar);
                } else {
                    push_token(&mut tokens, i, i + 1, TokenKind::MathDelimiter);
                    i += 1;
                    math_mode = Some(MathMode::SingleDollar);
                }
            }
            b'{' | b'}' => {
                push_token(&mut tokens, i, i + 1, TokenKind::Brace);
                i += 1;
            }
            b'[' | b']' => {
                push_token(&mut tokens, i, i + 1, TokenKind::Bracket);
                i += 1;
            }
            b'\\' => {
                if i + 1 >= len {
                    push_token(&mut tokens, i, len, TokenKind::Command);
                    break;
                }
                let next = bytes[i + 1];
                if next == b'(' {
                    push_token(&mut tokens, i, i + 2, TokenKind::MathDelimiter);
                    i += 2;
                    math_mode = Some(MathMode::Paren);
                    continue;
                }
                if next == b'[' {
                    push_token(&mut tokens, i, i + 2, TokenKind::MathDelimiter);
                    i += 2;
                    math_mode = Some(MathMode::Bracket);
                    continue;
                }
                if next.is_ascii_alphabetic() || next == b'@' {
                    let mut end = i + 2;
                    while end < len && (bytes[end].is_ascii_alphabetic() || bytes[end] == b'@') {
                        end += 1;
                    }
                    let name = &source[i + 1..end];
                    if end < len && bytes[end] == b'*' {
                        end += 1;
                    }
                    push_token(&mut tokens, i, end, TokenKind::Command);
                    i = end;
                    if name == "begin" || name == "end" {
                        let mut j = i;
                        while j < len && (bytes[j] == b' ' || bytes[j] == b'\t') {
                            j += 1;
                        }
                        if j < len
                            && bytes[j] == b'{'
                            && let Some(close) = find_char_end(bytes, j + 1, b'}')
                        {
                            push_token(&mut tokens, i, j, TokenKind::Plain);
                            push_token(&mut tokens, j, j + 1, TokenKind::Brace);
                            push_token(&mut tokens, j + 1, close, TokenKind::Environment);
                            push_token(&mut tokens, close, close + 1, TokenKind::Brace);
                            let env_name = source[j + 1..close].trim();
                            i = close + 1;
                            if name == "begin" && MATH_ENVS.contains(&env_name) {
                                math_mode = Some(MathMode::Env);
                            }
                        }
                    } else if REF_COMMANDS.contains(&name) {
                        let mut j = i;
                        while j < len && (bytes[j] == b' ' || bytes[j] == b'\t') {
                            j += 1;
                        }
                        while j < len && bytes[j] == b'[' {
                            if let Some(close_br) = find_char_end(bytes, j + 1, b']') {
                                push_token(&mut tokens, i, j, TokenKind::Plain);
                                push_token(&mut tokens, j, j + 1, TokenKind::Bracket);
                                push_token(&mut tokens, j + 1, close_br, TokenKind::Plain);
                                push_token(&mut tokens, close_br, close_br + 1, TokenKind::Bracket);
                                i = close_br + 1;
                                j = i;
                                while j < len && (bytes[j] == b' ' || bytes[j] == b'\t') {
                                    j += 1;
                                }
                            } else {
                                break;
                            }
                        }
                        if j < len
                            && bytes[j] == b'{'
                            && let Some(close) = find_char_end(bytes, j + 1, b'}')
                        {
                            push_token(&mut tokens, i, j, TokenKind::Plain);
                            push_token(&mut tokens, j, j + 1, TokenKind::Brace);
                            push_token(&mut tokens, j + 1, close, TokenKind::Reference);
                            push_token(&mut tokens, close, close + 1, TokenKind::Brace);
                            i = close + 1;
                        }
                    }
                    continue;
                }
                let step = char_len_at(source, i + 1);
                push_token(&mut tokens, i, i + 1 + step, TokenKind::Command);
                i += 1 + step;
            }
            _ => {
                let step = char_len_at(source, i);
                push_token(&mut tokens, i, i + step, TokenKind::Plain);
                i += step;
            }
        }
    }

    tokens
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum MathMode {
    SingleDollar,
    DoubleDollar,
    Paren,
    Bracket,
    Env,
}

pub fn tokenize_lines(source: &str) -> Vec<(Range<usize>, Vec<SyntaxToken>)> {
    let all = tokenize(source);
    let mut lines = Vec::new();
    let mut line_start = 0;
    let bytes = source.as_bytes();
    let mut ranges = Vec::new();
    for (idx, &b) in bytes.iter().enumerate() {
        if b == b'\n' {
            ranges.push(line_start..idx);
            line_start = idx + 1;
        }
    }
    ranges.push(line_start..bytes.len());

    let mut tok_idx = 0;
    for range in ranges {
        while tok_idx < all.len() && all[tok_idx].end <= range.start {
            tok_idx += 1;
        }
        let mut line_tokens = Vec::new();
        let mut k = tok_idx;
        while k < all.len() && all[k].start < range.end {
            let s = all[k].start.max(range.start) - range.start;
            let e = all[k].end.min(range.end) - range.start;
            push_token(&mut line_tokens, s, e, all[k].kind);
            if all[k].end <= range.end {
                k += 1;
            } else {
                break;
            }
        }
        tok_idx = k;
        lines.push((range, line_tokens));
    }
    lines
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tokenizes_commands_envs_refs_math_and_comments() {
        let src = "\\begin{document}\nHello \\textbf{world} \\cite[p.2]{knuth} $x^2 + \\alpha$ % note\n\\end{document}";
        let tokens = tokenize(src);
        let has = |kind: TokenKind, text: &str| tokens.iter().any(|t| t.kind == kind && &src[t.start..t.end] == text);
        assert!(has(TokenKind::Command, "\\begin"));
        assert!(has(TokenKind::Environment, "document"));
        assert!(has(TokenKind::Command, "\\textbf"));
        assert!(has(TokenKind::Reference, "knuth"));
        assert!(has(TokenKind::MathDelimiter, "$"));
        assert!(has(TokenKind::Command, "\\alpha"));
        assert!(has(TokenKind::Comment, "% note"));
    }

    #[test]
    fn tokenizes_display_math_env_and_splits_lines_losslessly() {
        let src = "\\begin{equation}\na + b\n\\end{equation}\n";
        let lines = tokenize_lines(src);
        assert_eq!(lines.len(), 4);
        assert_eq!(&src[lines[1].0.clone()], "a + b");
        assert!(lines[1].1.iter().all(|t| t.kind == TokenKind::MathContent));
        for (range, toks) in &lines {
            let line = &src[range.clone()];
            let mut cursor = 0;
            for tok in toks {
                assert_eq!(tok.start, cursor);
                assert!(line.is_char_boundary(tok.start));
                assert!(line.is_char_boundary(tok.end));
                cursor = tok.end;
            }
            assert_eq!(cursor, line.len());
        }
    }

    #[test]
    fn escaped_percent_is_not_comment() {
        let src = "50\\% done";
        let tokens = tokenize(src);
        assert!(!tokens.iter().any(|t| t.kind == TokenKind::Comment));
    }
}
