use std::collections::HashSet;
use std::path::Path;

use crate::api::{Citation, ProjectDocument};

const TITLE_MATCH: f64 = 0.85;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BibEntry {
    pub key: String,
    pub offset: usize,
    pub title: Option<String>,
    pub authors: Vec<String>,
    pub year: Option<i64>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ResolvedCitation {
    Document { document_id: i64, page: Option<u32> },
    BibEntry { relative_path: String, offset: usize },
}

fn read_braced_value(source: &str, start: usize) -> (String, usize) {
    let bytes = source.as_bytes();
    if start >= bytes.len() {
        return (String::new(), start);
    }
    let opener = bytes[start];
    if opener == b'{' {
        let mut depth = 0usize;
        let mut i = start;
        while i < bytes.len() {
            if bytes[i] == b'\\' && i + 1 < bytes.len() {
                i += 2;
                continue;
            }
            if bytes[i] == b'{' {
                depth += 1;
            } else if bytes[i] == b'}' {
                depth -= 1;
                if depth == 0 {
                    return (source[start + 1..i].to_owned(), i + 1);
                }
            }
            i += 1;
        }
        return (source[start + 1..].to_owned(), bytes.len());
    }
    if opener == b'"' {
        let mut depth = 0usize;
        let mut i = start + 1;
        while i < bytes.len() {
            if bytes[i] == b'\\' && i + 1 < bytes.len() {
                i += 2;
                continue;
            }
            if bytes[i] == b'{' {
                depth += 1;
            } else if bytes[i] == b'}' {
                depth = depth.saturating_sub(1);
            } else if bytes[i] == b'"' && depth == 0 {
                return (source[start + 1..i].to_owned(), i + 1);
            }
            i += 1;
        }
        return (source[start + 1..].to_owned(), bytes.len());
    }
    let mut end = start;
    while end < bytes.len() && !matches!(bytes[end], b',' | b'}' | b')') && !bytes[end].is_ascii_whitespace() {
        end += 1;
    }
    (source[start..end].to_owned(), end)
}

fn clean_field_value(raw: &str) -> String {
    let mut cleaned = String::with_capacity(raw.len());
    for ch in raw.chars() {
        if ch != '{' && ch != '}' {
            cleaned.push(ch);
        }
    }
    cleaned.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn parse_entry_fields(body: &str) -> Vec<(String, String)> {
    let mut fields = Vec::new();
    let bytes = body.as_bytes();
    let mut pos = 0usize;
    while pos < bytes.len() {
        while pos < bytes.len() && (bytes[pos].is_ascii_whitespace() || bytes[pos] == b',') {
            pos += 1;
        }
        let name_start = pos;
        while pos < bytes.len() && (bytes[pos].is_ascii_alphanumeric() || matches!(bytes[pos], b'_' | b'-')) {
            pos += 1;
        }
        if pos == name_start {
            break;
        }
        let name = body[name_start..pos].to_ascii_lowercase();
        while pos < bytes.len() && bytes[pos].is_ascii_whitespace() {
            pos += 1;
        }
        if pos >= bytes.len() || bytes[pos] != b'=' {
            break;
        }
        pos += 1;
        while pos < bytes.len() && bytes[pos].is_ascii_whitespace() {
            pos += 1;
        }
        let (raw, next) = read_braced_value(body, pos);
        pos = next;
        fields.push((name, clean_field_value(&raw)));
    }
    fields
}

fn split_authors(raw: &str) -> Vec<String> {
    let mut authors = Vec::new();
    let mut current = Vec::new();
    for word in raw.split_whitespace() {
        if word.eq_ignore_ascii_case("and") {
            let joined = current.join(" ");
            if !joined.is_empty() {
                authors.push(joined);
                current.clear();
            }
        } else {
            current.push(word);
        }
    }
    let joined = current.join(" ");
    if !joined.is_empty() {
        authors.push(joined);
    }
    authors
}

fn extract_year(value: &str) -> Option<i64> {
    let bytes = value.as_bytes();
    if bytes.len() < 4 {
        return None;
    }
    for i in 0..=bytes.len() - 4 {
        if bytes[i..i + 4].iter().all(u8::is_ascii_digit) {
            return value[i..i + 4].parse::<i64>().ok();
        }
    }
    None
}

pub fn parse_bib(source: &str) -> Vec<BibEntry> {
    let mut entries = Vec::new();
    let bytes = source.as_bytes();
    let mut i = 0usize;
    while i < bytes.len() {
        if bytes[i] != b'@' {
            i += 1;
            continue;
        }
        let offset = i;
        i += 1;
        while i < bytes.len() && bytes[i].is_ascii_whitespace() {
            i += 1;
        }
        let type_start = i;
        while i < bytes.len() && bytes[i].is_ascii_alphabetic() {
            i += 1;
        }
        if i == type_start {
            continue;
        }
        let kind = source[type_start..i].to_ascii_lowercase();
        while i < bytes.len() && bytes[i].is_ascii_whitespace() {
            i += 1;
        }
        if i >= bytes.len() || !matches!(bytes[i], b'{' | b'(') {
            continue;
        }
        let open_pos = i;
        let open_char = bytes[i];
        let close_char = if open_char == b'{' { b'}' } else { b')' };
        let mut body_cursor = open_pos + 1;
        while body_cursor < bytes.len() && bytes[body_cursor].is_ascii_whitespace() {
            body_cursor += 1;
        }
        let key_start = body_cursor;
        while body_cursor < bytes.len() && bytes[body_cursor] != b',' && !bytes[body_cursor].is_ascii_whitespace() {
            if bytes[body_cursor] == close_char {
                break;
            }
            body_cursor += 1;
        }
        let key = source[key_start..body_cursor].to_owned();
        while body_cursor < bytes.len() && bytes[body_cursor].is_ascii_whitespace() {
            body_cursor += 1;
        }
        let has_comma = body_cursor < bytes.len() && bytes[body_cursor] == b',';
        let mut depth = 1usize;
        let mut scan = open_pos + 1;
        while scan < bytes.len() && depth > 0 {
            if bytes[scan] == b'\\' && scan + 1 < bytes.len() {
                scan += 2;
                continue;
            }
            if bytes[scan] == b'{' || bytes[scan] == b'(' {
                depth += 1;
            } else if bytes[scan] == b'}' || bytes[scan] == b')' {
                depth -= 1;
            }
            scan += 1;
        }
        let entry_end = if depth == 0 { scan - 1 } else { bytes.len() };
        i = scan;
        if !has_comma || key.is_empty() || matches!(kind.as_str(), "comment" | "string" | "preamble") {
            continue;
        }
        let fields = parse_entry_fields(&source[body_cursor + 1..entry_end]);
        let title = fields.iter().find(|(k, _)| k == "title").map(|(_, v)| v.clone()).filter(|v| !v.is_empty());
        let authors = fields.iter().find(|(k, _)| k == "author").map(|(_, v)| split_authors(v)).unwrap_or_default();
        let year = fields
            .iter()
            .find(|(k, _)| k == "year")
            .and_then(|(_, v)| extract_year(v))
            .or_else(|| fields.iter().find(|(k, _)| k == "date").and_then(|(_, v)| extract_year(v)));
        entries.push(BibEntry { key, offset, title, authors, year });
    }
    entries
}

fn fold_latin_char(ch: char) -> char {
    match ch {
        'á' | 'à' | 'â' | 'ã' | 'ä' | 'å' | 'Á' | 'À' | 'Â' | 'Ã' | 'Ä' | 'Å' => 'a',
        'é' | 'è' | 'ê' | 'ë' | 'É' | 'È' | 'Ê' | 'Ë' => 'e',
        'í' | 'ì' | 'î' | 'ï' | 'Í' | 'Ì' | 'Î' | 'Ï' => 'i',
        'ó' | 'ò' | 'ô' | 'õ' | 'ö' | 'Ó' | 'Ò' | 'Ô' | 'Õ' | 'Ö' => 'o',
        'ú' | 'ù' | 'û' | 'ü' | 'Ú' | 'Ù' | 'Û' | 'Ü' => 'u',
        'ç' | 'Ç' => 'c',
        'ñ' | 'Ñ' => 'n',
        'ý' | 'ÿ' | 'Ý' => 'y',
        other => other.to_ascii_lowercase(),
    }
}

fn decode_tex_accent_letter(ch: char) -> Option<char> {
    if ch.is_ascii_alphabetic() { Some(ch.to_ascii_lowercase()) } else { None }
}

pub fn fold(text: &str) -> String {
    let chars: Vec<char> = text.chars().collect();
    let mut cleaned = String::with_capacity(text.len());
    let mut i = 0usize;
    while i < chars.len() {
        let ch = chars[i];
        if ch == '\\' && i + 1 < chars.len() {
            let next = chars[i + 1];
            if matches!(next, '"' | '\'' | '`' | '^' | '~') {
                let mut k = i + 2;
                if k < chars.len() && chars[k] == '{' {
                    k += 1;
                    if k < chars.len()
                        && let Some(letter) = decode_tex_accent_letter(chars[k])
                    {
                        cleaned.push(letter);
                        k += 1;
                        if k < chars.len() && chars[k] == '}' {
                            k += 1;
                        }
                        i = k;
                        continue;
                    }
                } else if k < chars.len()
                    && let Some(letter) = decode_tex_accent_letter(chars[k])
                {
                    cleaned.push(letter);
                    i = k + 1;
                    continue;
                }
            }
            if next == 'c' && i + 2 < chars.len() && chars[i + 2] == '{' {
                let mut k = i + 3;
                if k < chars.len() && matches!(chars[k], 'c' | 'C') {
                    cleaned.push('c');
                    k += 1;
                    if k < chars.len() && chars[k] == '}' {
                        k += 1;
                    }
                    i = k;
                    continue;
                }
            }
            if next.is_ascii_alphabetic() {
                let mut k = i + 1;
                while k < chars.len() && chars[k].is_ascii_alphabetic() {
                    k += 1;
                }
                while k < chars.len() && chars[k].is_ascii_whitespace() {
                    k += 1;
                }
                cleaned.push(' ');
                i = k;
                continue;
            }
            i += 2;
            continue;
        }
        if ch == '{' || ch == '}' {
            i += 1;
            continue;
        }
        cleaned.push(fold_latin_char(ch));
        i += 1;
    }
    let mut words = Vec::new();
    let mut current = String::new();
    for ch in cleaned.chars() {
        if ch.is_alphanumeric() {
            current.push(ch);
        } else if !current.is_empty() {
            words.push(std::mem::take(&mut current));
        }
    }
    if !current.is_empty() {
        words.push(current);
    }
    words.join(" ")
}

fn longest_common_block(
    a: &[char],
    a_lo: usize,
    a_hi: usize,
    b: &[char],
    b_lo: usize,
    b_hi: usize,
) -> (usize, usize, usize) {
    let mut best_i = a_lo;
    let mut best_j = b_lo;
    let mut best_len = 0usize;
    let b_len = b_hi - b_lo;
    let mut prev = vec![0usize; b_len + 1];
    let mut curr = vec![0usize; b_len + 1];
    for (ai, &ac) in a[a_lo..a_hi].iter().enumerate() {
        curr.fill(0);
        for (bj, &bc) in b[b_lo..b_hi].iter().enumerate() {
            if ac == bc {
                let len = prev[bj] + 1;
                curr[bj + 1] = len;
                if len > best_len {
                    best_len = len;
                    best_i = a_lo + ai + 1 - len;
                    best_j = b_lo + bj + 1 - len;
                }
            }
        }
        std::mem::swap(&mut prev, &mut curr);
    }
    (best_i, best_j, best_len)
}

fn sequence_ratio(a: &str, b: &str) -> f64 {
    let ac: Vec<char> = a.chars().collect();
    let bc: Vec<char> = b.chars().collect();
    let total = ac.len() + bc.len();
    if total == 0 {
        return 1.0;
    }
    let mut matched = 0usize;
    let mut queue = vec![(0usize, ac.len(), 0usize, bc.len())];
    while let Some((a_lo, a_hi, b_lo, b_hi)) = queue.pop() {
        if a_lo >= a_hi || b_lo >= b_hi {
            continue;
        }
        let (mi, mj, mlen) = longest_common_block(&ac, a_lo, a_hi, &bc, b_lo, b_hi);
        if mlen == 0 {
            continue;
        }
        matched += mlen;
        if a_lo < mi && b_lo < mj {
            queue.push((a_lo, mi, b_lo, mj));
        }
        if mi + mlen < a_hi && mj + mlen < b_hi {
            queue.push((mi + mlen, a_hi, mj + mlen, b_hi));
        }
    }
    (2.0 * matched as f64) / (total as f64)
}

fn surname(author: &str) -> String {
    let trimmed = author.trim();
    if let Some((before_comma, _)) = trimmed.split_once(',') {
        return fold(before_comma);
    }
    fold(trimmed).split_whitespace().next_back().unwrap_or("").to_owned()
}

fn document_titles(document: &ProjectDocument) -> Vec<String> {
    if let Some(title) = document.title.as_deref().map(str::trim).filter(|t| !t.is_empty()) {
        return vec![title.to_owned()];
    }
    let stem = Path::new(&document.filename).file_stem().and_then(|s| s.to_str()).unwrap_or("");
    let spaced = stem.replace(['_', '-'], " ");
    if fold(&spaced).split_whitespace().count() >= 3 { vec![spaced] } else { Vec::new() }
}

pub fn match_document<'a>(entry: &BibEntry, documents: &'a [ProjectDocument]) -> Option<&'a ProjectDocument> {
    let entry_surnames: HashSet<String> = entry.authors.iter().map(|a| surname(a)).filter(|s| !s.is_empty()).collect();

    if let Some(raw_title) = entry.title.as_deref() {
        let folded_title = fold(raw_title);
        if !folded_title.is_empty() {
            let mut best: Option<(f64, &'a ProjectDocument)> = None;
            for document in documents {
                let mut ratio = 0.0f64;
                for candidate in document_titles(document) {
                    ratio = ratio.max(sequence_ratio(&folded_title, &fold(&candidate)));
                }
                if ratio < TITLE_MATCH {
                    continue;
                }
                let mut score = ratio;
                if entry.year.is_some() && entry.year == document.year {
                    score += 0.05;
                }
                if !entry_surnames.is_empty()
                    && document.authors.iter().map(|a| surname(a)).any(|s| entry_surnames.contains(&s))
                {
                    score += 0.05;
                }
                if best.is_none_or(|(best_score, _)| score > best_score) {
                    best = Some((score, document));
                }
            }
            if let Some((_, doc)) = best {
                return Some(doc);
            }
        }
    }

    if let Some(year) = entry.year
        && !entry_surnames.is_empty()
    {
        let mut matches = documents.iter().filter(|doc| {
            doc.year == Some(year) && doc.authors.iter().map(|a| surname(a)).any(|s| entry_surnames.contains(&s))
        });
        if let Some(only) = matches.next()
            && matches.next().is_none()
        {
            return Some(only);
        }
    }

    None
}

pub fn parse_page_from_note(note: &str) -> Option<u32> {
    let trimmed = note.trim();
    if trimmed.is_empty() {
        return None;
    }
    if let Ok(num) = trimmed.parse::<u32>() {
        return (num > 0).then_some(num);
    }
    let lower = trimmed.to_ascii_lowercase();
    let after_prefix = if let Some(rest) = lower.strip_prefix("pp.") {
        Some(rest)
    } else if let Some(rest) = lower.strip_prefix("p.") {
        Some(rest)
    } else if let Some(rest) = lower.strip_prefix("pages") {
        Some(rest)
    } else if let Some(rest) = lower.strip_prefix("page") {
        Some(rest)
    } else if let Some(rest) = lower.strip_prefix("pp") {
        rest.chars().next().is_some_and(|c| c.is_whitespace() || c == '~').then_some(rest)
    } else if let Some(rest) = lower.strip_prefix('p') {
        rest.chars().next().is_some_and(|c| c.is_whitespace() || c == '~').then_some(rest)
    } else {
        None
    }?;
    let rest = after_prefix.trim_start_matches(|c: char| c.is_whitespace() || c == '~');
    let digits: String = rest.chars().take_while(char::is_ascii_digit).collect();
    let num = digits.parse::<u32>().ok()?;
    (num > 0).then_some(num)
}

fn normalize_key_or_stem(value: &str) -> String {
    value.chars().filter(char::is_ascii_alphanumeric).map(|c| c.to_ascii_lowercase()).collect()
}

fn find_matching_citation<'a>(
    key: &str,
    citations: &'a [Citation],
    doc_ids: &HashSet<i64>,
    prefer_page: bool,
) -> Option<&'a Citation> {
    let exact: Vec<&Citation> =
        citations.iter().filter(|c| doc_ids.contains(&c.document_id) && c.cite_key.as_deref() == Some(key)).collect();
    let matches: Vec<&Citation> = if !exact.is_empty() {
        exact
    } else {
        citations
            .iter()
            .filter(|c| {
                doc_ids.contains(&c.document_id) && c.cite_key.as_deref().is_some_and(|ck| ck.eq_ignore_ascii_case(key))
            })
            .collect()
    };
    if matches.is_empty() {
        return None;
    }
    if prefer_page && let Some(with_page) = matches.iter().copied().find(|c| c.page.is_some()) {
        return Some(with_page);
    }
    matches.into_iter().next()
}

fn find_bib_entry(key: &str, bib_sources: &[(String, String)]) -> Option<(String, BibEntry)> {
    let mut case_insensitive: Option<(String, BibEntry)> = None;
    for (rel_path, source) in bib_sources {
        let entries = parse_bib(source);
        for entry in entries {
            if entry.key == key {
                return Some((rel_path.clone(), entry));
            }
            if case_insensitive.is_none() && entry.key.eq_ignore_ascii_case(key) {
                case_insensitive = Some((rel_path.clone(), entry));
            }
        }
    }
    case_insensitive
}

pub fn resolve_citation(
    key: &str,
    note: Option<&str>,
    citations: &[Citation],
    documents: &[ProjectDocument],
    bib_sources: &[(String, String)],
) -> Option<ResolvedCitation> {
    let trimmed_key = key.trim();
    if trimmed_key.is_empty() {
        return None;
    }
    let note_page = note.and_then(parse_page_from_note);
    let doc_ids: HashSet<i64> = documents.iter().map(|d| d.id).collect();

    if let Some(citation) = find_matching_citation(trimmed_key, citations, &doc_ids, note_page.is_none()) {
        let page = note_page.or_else(|| citation.page.and_then(|p| u32::try_from(p).ok()));
        return Some(ResolvedCitation::Document { document_id: citation.document_id, page });
    }

    let bib_match = find_bib_entry(trimmed_key, bib_sources);
    if let Some((_, ref entry)) = bib_match
        && let Some(doc) = match_document(entry, documents)
    {
        return Some(ResolvedCitation::Document { document_id: doc.id, page: note_page });
    }

    let norm_key = normalize_key_or_stem(trimmed_key);
    if !norm_key.is_empty() {
        let mut stem_matches = documents.iter().filter(|doc| {
            let stem = Path::new(&doc.filename).file_stem().and_then(|s| s.to_str()).unwrap_or("");
            normalize_key_or_stem(stem) == norm_key
        });
        if let Some(only) = stem_matches.next()
            && stem_matches.next().is_none()
        {
            return Some(ResolvedCitation::Document { document_id: only.id, page: note_page });
        }
    }

    bib_match.map(|(relative_path, entry)| ResolvedCitation::BibEntry { relative_path, offset: entry.offset })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::api::{CitationOrigin, DocumentIndexStatus};

    fn make_doc(id: i64, filename: &str, title: Option<&str>, authors: &[&str], year: Option<i64>) -> ProjectDocument {
        ProjectDocument {
            id,
            filename: filename.to_owned(),
            extension: "pdf".to_owned(),
            content_type: "application/pdf".to_owned(),
            size_bytes: 100,
            created_at: String::new(),
            index_status: DocumentIndexStatus::Ready,
            index_error: None,
            extraction: None,
            pages_done: 1,
            page_count: Some(1),
            title: title.map(str::to_owned),
            authors: authors.iter().map(|a| (*a).to_owned()).collect(),
            year,
            language: None,
            details_source: None,
        }
    }

    fn make_citation(id: i64, document_id: i64, cite_key: Option<&str>, page: Option<i64>) -> Citation {
        Citation {
            id,
            document_id,
            number: 1,
            claim: "claim".to_owned(),
            passage: None,
            page,
            origin: CitationOrigin::Draft,
            cite_key: cite_key.map(str::to_owned),
            bib_file: None,
            bib_registered: false,
        }
    }

    #[test]
    fn parses_bib_entries_with_nested_braces_comments_and_offsets() {
        let bib = "@comment{ignored, title={No}}\n@string{foo = \"bar\"}\n@inproceedings{perez2018film,\n  author    = {Perez, Ethan and Strub, Florian},\n  title     = {{FiLM}: Visual Reasoning with a General Conditioning Approach},\n  year      = {2018}\n}\n@article{cap2:sensors,\n  title = \"Driver {Distraction} on\n           Edge Devices\",\n  date = {2024-03-01}\n}\n@misc{573,\n  title = {Numeric Key}\n}\n";
        let entries = parse_bib(bib);
        assert_eq!(entries.len(), 3);
        assert_eq!(entries[0].key, "perez2018film");
        assert_eq!(entries[0].offset, bib.find("@inproceedings").unwrap());
        assert_eq!(entries[0].title.as_deref(), Some("FiLM: Visual Reasoning with a General Conditioning Approach"));
        assert_eq!(entries[0].authors, vec!["Perez, Ethan", "Strub, Florian"]);
        assert_eq!(entries[0].year, Some(2018));

        assert_eq!(entries[1].key, "cap2:sensors");
        assert_eq!(entries[1].title.as_deref(), Some("Driver Distraction on Edge Devices"));
        assert_eq!(entries[1].year, Some(2024));

        assert_eq!(entries[2].key, "573");
        assert_eq!(entries[2].title.as_deref(), Some("Numeric Key"));
    }

    #[test]
    fn folds_tex_accents_and_commands() {
        assert_eq!(fold("J{\\\"u}rgen {\\'{I}}ndice & \\textbf{Cr\\^{e}me} \\c{c}a"), "jurgen indice creme ca");
    }

    #[test]
    fn matches_expected_documents_and_rejects_unrelated_books() {
        let docs = vec![
            make_doc(
                14,
                "abadi2015.pdf",
                Some("TensorFlow: Large-Scale Machine Learning on Heterogeneous Systems"),
                &["Martín Abadi"],
                Some(2015),
            ),
            make_doc(
                16,
                "boets2022.pdf",
                Some("Road Safety Thematic Report: Driver Distraction"),
                &["Sofie Boets"],
                Some(2022),
            ),
            make_doc(
                20,
                "perez2018.pdf",
                Some("FiLM: Visual Reasoning with a General Conditioning Approach"),
                &["Ethan Perez", "Florian Strub"],
                Some(2018),
            ),
        ];

        let perez = BibEntry {
            key: "perez2018film".into(),
            offset: 0,
            title: Some("FiLM: Visual Reasoning with a General Conditioning Approach".into()),
            authors: vec!["Perez, Ethan".into()],
            year: Some(2018),
        };
        assert_eq!(match_document(&perez, &docs).map(|d| d.id), Some(20));

        let erso = BibEntry {
            key: "ERSO2022DriverDistraction".into(),
            offset: 0,
            title: Some("Road Safety Thematic Report: Driver Distraction".into()),
            authors: vec!["European Road Safety Observatory".into()],
            year: Some(2022),
        };
        assert_eq!(match_document(&erso, &docs).map(|d| d.id), Some(16));

        let tf = BibEntry {
            key: "tensorflow2015".into(),
            offset: 0,
            title: Some("TensorFlow: Large-Scale Machine Learning on Heterogeneous Systems".into()),
            authors: vec!["Abadi, Martin".into()],
            year: Some(2015),
        };
        assert_eq!(match_document(&tf, &docs).map(|d| d.id), Some(14));

        let goodfellow = BibEntry {
            key: "goodfellow2016deep".into(),
            offset: 0,
            title: Some("Deep Learning".into()),
            authors: vec!["Goodfellow, Ian".into()],
            year: Some(2016),
        };
        assert_eq!(match_document(&goodfellow, &docs), None);
    }

    #[test]
    fn parses_page_numbers_from_latex_cite_notes() {
        assert_eq!(parse_page_from_note("p. 10"), Some(10));
        assert_eq!(parse_page_from_note("p.~14"), Some(14));
        assert_eq!(parse_page_from_note("pp. 12--15"), Some(12));
        assert_eq!(parse_page_from_note("page 7"), Some(7));
        assert_eq!(parse_page_from_note("42"), Some(42));
        assert_eq!(parse_page_from_note("see also"), None);
        assert_eq!(parse_page_from_note("0"), None);
    }

    #[test]
    fn resolves_citations_in_priority_order() {
        let docs = vec![
            make_doc(
                16,
                "boets2022.pdf",
                Some("Road Safety Thematic Report: Driver Distraction"),
                &["Sofie Boets"],
                Some(2022),
            ),
            make_doc(
                20,
                "perez2018.pdf",
                Some("FiLM: Visual Reasoning with a General Conditioning Approach"),
                &["Ethan Perez"],
                Some(2018),
            ),
            make_doc(30, "custom_key.pdf", Some("Unrelated Title"), &["Someone"], Some(2020)),
        ];
        let citations = vec![
            make_citation(1, 16, Some("ERSO2022DriverDistraction"), None),
            make_citation(2, 16, Some("ERSO2022DriverDistraction"), Some(10)),
        ];
        let bib = "@inproceedings{perez2018film,\n  title = {{FiLM}: Visual Reasoning with a General Conditioning Approach},\n  year = {2018}\n}\n@book{goodfellow2016deep,\n  title = {Deep Learning},\n  year = {2016}\n}\n";
        let bib_sources = vec![("bibliografia.bib".to_owned(), bib.to_owned())];

        assert_eq!(
            resolve_citation("ERSO2022DriverDistraction", None, &citations, &docs, &bib_sources),
            Some(ResolvedCitation::Document { document_id: 16, page: Some(10) })
        );
        assert_eq!(
            resolve_citation("ERSO2022DriverDistraction", Some("p. 5"), &citations, &docs, &bib_sources),
            Some(ResolvedCitation::Document { document_id: 16, page: Some(5) })
        );
        assert_eq!(
            resolve_citation("perez2018film", Some("p.~3"), &citations, &docs, &bib_sources),
            Some(ResolvedCitation::Document { document_id: 20, page: Some(3) })
        );
        assert_eq!(
            resolve_citation("customkey", None, &citations, &docs, &bib_sources),
            Some(ResolvedCitation::Document { document_id: 30, page: None })
        );
        assert_eq!(
            resolve_citation("goodfellow2016deep", None, &citations, &docs, &bib_sources),
            Some(ResolvedCitation::BibEntry {
                relative_path: "bibliografia.bib".into(),
                offset: bib.find("@book").unwrap(),
            })
        );
        assert_eq!(resolve_citation("missing2099", None, &citations, &docs, &bib_sources), None);
    }
}
