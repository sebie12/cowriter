//! The Documents tab's rules, kept free of UI: how a source is named and what
//! its status says (`documents/sourceFormat.ts`), and the list's filter, sort
//! and reading queue (`DocumentsTab.tsx`, `hooks/useDocuments.ts`).

use std::collections::HashMap;

use crate::api::{DocumentEmbeddingStatus, DocumentIndexStatus, EmbeddingState, ProjectDocument};
use crate::format::parse_timestamp;
use crate::ui::StatusTone;

/// The local OCR model that reads tables, formulas and scans (`backend/documents/vision.py`).
pub const OCR_MODEL: &str = "hf.co/PaddlePaddle/PaddleOCR-VL-1.5-GGUF";
/// The embedding model suggested first when the connection has it (best in the retrieval eval).
pub const RECOMMENDED_EMBEDDING_MODEL: &str = "qwen3-embedding:0.6b";
/// Mirrors the backend's `MAX_CONTENT_LENGTH`, so oversized files fail fast with a clear message.
pub const MAX_UPLOAD_MEGABYTES: u64 = 50;
/// File types the backend can read; drops skip the picker's filter, so they're checked here.
pub const ACCEPTED_EXTENSIONS: [&str; 5] = ["pdf", "docx", "tex", "txt", "md"];

pub const LANGUAGES: [(&str, &str); 3] = [("en", "English"), ("pt", "Portuguese"), ("es", "Spanish")];

pub fn language_name(code: &str) -> String {
    LANGUAGES.iter().find(|(c, _)| *c == code).map_or_else(|| code.to_uppercase(), |(_, name)| (*name).to_owned())
}

pub fn has_accepted_extension(name: &str) -> bool {
    let lower = name.to_lowercase();
    ACCEPTED_EXTENSIONS.iter().any(|ext| lower.ends_with(&format!(".{ext}")))
}

pub fn is_indexing(document: &ProjectDocument) -> bool {
    matches!(document.index_status, DocumentIndexStatus::Pending | DocumentIndexStatus::Extracting)
}

/// PDFs read without the OCR model: searchable, but tables and formulas may be flattened.
pub fn is_flattened(document: &ProjectDocument) -> bool {
    document.index_status == DocumentIndexStatus::Ready
        && document.extension == "pdf"
        && matches!(document.extraction.as_deref(), Some("layout" | "text-layer"))
}

/// "Flores" from "Maria Assunção Flores" or "Flores, Maria A.".
pub fn surname(author: &str) -> String {
    let trimmed = author.trim();
    if let Some((last, _)) = trimmed.split_once(',') {
        return last.trim().to_owned();
    }
    trimmed.split_whitespace().last().unwrap_or(trimmed).to_owned()
}

/// "Flores", "Flores & Simão" or "Flores et al.", or `None` without authors.
pub fn authors_short(authors: &[String]) -> Option<String> {
    match authors {
        [] => None,
        [one] => Some(surname(one)),
        [first, second] => Some(format!("{} & {}", surname(first), surname(second))),
        [first, ..] => Some(format!("{} et al.", surname(first))),
    }
}

/// How a source is named in short, like a citation: "Flores et al. 2021", else its title or filename.
pub fn source_citation(document: &ProjectDocument) -> String {
    if let Some(authors) = authors_short(&document.authors) {
        return match document.year {
            Some(year) => format!("{authors} {year}"),
            None => authors,
        };
    }
    match (&document.title, document.year) {
        (Some(title), Some(year)) => format!("{title} ({year})"),
        (Some(title), None) => title.clone(),
        _ => document.filename.clone(),
    }
}

/// The row's two lines: who and when (strong), then what.
pub fn source_heading(document: &ProjectDocument) -> (String, Option<String>) {
    if let Some(authors) = authors_short(&document.authors) {
        let lead = match document.year {
            Some(year) => format!("{authors} ({year})"),
            None => authors,
        };
        return (lead, document.title.clone());
    }
    match &document.title {
        Some(title) => (title.clone(), document.year.map(|y| y.to_string())),
        None => (document.filename.clone(), None),
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct SourceStatus {
    pub tone: StatusTone,
    pub label: String,
    /// Pages read so far, 0–1, while reading.
    pub progress: Option<f32>,
}

fn ordinal(value: usize) -> String {
    let suffix = match (value % 100, value % 10) {
        (11..=13, _) => "th",
        (_, 1) => "st",
        (_, 2) => "nd",
        (_, 3) => "rd",
        _ => "th",
    };
    format!("{value}{suffix}")
}

pub fn source_status(document: &ProjectDocument, queue_position: Option<usize>) -> SourceStatus {
    let status = |tone, label: String, progress| SourceStatus { tone, label, progress };
    match document.index_status {
        DocumentIndexStatus::Pending => status(
            StatusTone::Running,
            match queue_position {
                Some(position) if position > 1 => format!("Queued, {} in line", ordinal(position)),
                _ => "Queued".into(),
            },
            None,
        ),
        DocumentIndexStatus::Extracting => match document.page_count.filter(|n| *n > 0) {
            Some(count) => status(
                StatusTone::Running,
                format!("Reading p. {} of {count}", (document.pages_done + 1).min(count)),
                Some(document.pages_done as f32 / count as f32),
            ),
            None => status(StatusTone::Running, "Reading…".into(), None),
        },
        DocumentIndexStatus::Failed => status(StatusTone::Failed, "Couldn’t be read".into(), None),
        DocumentIndexStatus::Ready if is_flattened(document) => {
            status(StatusTone::Warning, "Ready, tables flattened".into(), None)
        }
        DocumentIndexStatus::Ready => status(StatusTone::Ready, "Ready".into(), None),
    }
}

/// Why a document failed, in plain words with what to do, from the backend's message.
pub fn failure_help(document: &ProjectDocument) -> String {
    let message = document.index_error.clone().unwrap_or_default();
    let lower = message.to_lowercase();
    if lower.contains("password") {
        return "The PDF is password-protected. Save a copy without the password and add that instead.".into();
    }
    if lower.contains("no text") {
        return "No text was found in it. If it is a scan, install the OCR model (see below) and read it again.".into();
    }
    if lower.contains("could not be read") || lower.contains("not a valid") {
        return "The file looks damaged or isn’t really this type. Try exporting it again, then add the new copy."
            .into();
    }
    if message.is_empty() {
        "Reading stopped unexpectedly. Try reading it again.".into()
    } else {
        format!("{message} Try reading it again; if it keeps failing, export a fresh copy.")
    }
}

pub fn format_size(bytes: i64) -> String {
    if bytes < 1024 {
        return format!("{bytes} B");
    }
    let units = ["KB", "MB", "GB"];
    let mut value = bytes as f64 / 1024.;
    let mut unit = 0;
    while value >= 1024. && unit < units.len() - 1 {
        value /= 1024.;
        unit += 1;
    }
    if value < 10. { format!("{value:.1} {}", units[unit]) } else { format!("{} {}", value.round(), units[unit]) }
}

/// "Dec 8, 2026".
pub fn format_added(value: &str) -> String {
    parse_timestamp(value)
        .map(|t| t.to_zoned_datetime(jiff::tz::TimeZone::system()).strftime("%b %-d, %Y").to_string())
        .unwrap_or_default()
}

pub fn extraction_label(document: &ProjectDocument) -> Option<&'static str> {
    Some(match document.extraction.as_deref()? {
        "layout-ocr" => "Text layer, with tables, formulas and scans read by the OCR model",
        "layout" => "Text layer with page layout; the OCR model wasn’t available",
        "text-layer" => "The PDF’s text layer only",
        "pandoc" => "Converted from the document’s own structure",
        "raw" => "Read as plain text",
        _ => return None,
    })
}

/// "about 4 min left" from pages remaining and measured seconds per page.
pub fn time_left(pages_left: f64, seconds_per_page: Option<f64>) -> Option<String> {
    let rate = seconds_per_page.filter(|r| *r > 0.)?;
    if pages_left <= 0. {
        return None;
    }
    let seconds = pages_left * rate;
    if seconds < 60. {
        return Some("less than a minute left".into());
    }
    let minutes = (seconds / 60.).round();
    Some(if minutes < 90. {
        format!("about {minutes} min left")
    } else {
        format!("about {} h left", (minutes / 60.).round())
    })
}

/// "pp. 3–5" or "p. 3" from the backend's "3-5" or "3".
pub fn pages_label(pages: &str) -> String {
    match pages.split_once('-') {
        Some((first, last)) => format!("pp. {first}–{last}"),
        None => format!("p. {pages}"),
    }
}

// The list

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SortKey {
    Added,
    Author,
    Year,
    Title,
}

impl SortKey {
    pub const ALL: [SortKey; 4] = [SortKey::Added, SortKey::Author, SortKey::Year, SortKey::Title];

    pub fn label(self) -> &'static str {
        match self {
            Self::Added => "Newest first",
            Self::Author => "Author",
            Self::Year => "Year",
            Self::Title => "Title",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum StatusFilter {
    All,
    Reading,
    Failed,
    Flattened,
}

pub fn in_filter(document: &ProjectDocument, filter: StatusFilter) -> bool {
    match filter {
        StatusFilter::All => true,
        StatusFilter::Reading => is_indexing(document),
        StatusFilter::Failed => document.index_status == DocumentIndexStatus::Failed,
        StatusFilter::Flattened => is_flattened(document),
    }
}

/// The filter box: filename, title, authors or year contain the text.
pub fn matches_query(document: &ProjectDocument, needle: &str) -> bool {
    if needle.is_empty() {
        return true;
    }
    [
        document.filename.clone(),
        document.title.clone().unwrap_or_default(),
        document.authors.join(" "),
        document.year.map(|y| y.to_string()).unwrap_or_default(),
    ]
    .iter()
    .any(|value| value.to_lowercase().contains(needle))
}

fn author_key(document: &ProjectDocument) -> String {
    document
        .authors
        .first()
        .and_then(|a| a.split_whitespace().last().map(str::to_owned))
        .or_else(|| document.title.clone())
        .unwrap_or_else(|| document.filename.clone())
        .to_lowercase()
}

/// The rows shown: matching the filter box and status filter, sorted.
pub fn visible_rows<'a>(
    documents: &'a [ProjectDocument],
    query: &str,
    filter: StatusFilter,
    sort: SortKey,
) -> Vec<&'a ProjectDocument> {
    let needle = query.trim().to_lowercase();
    let mut rows: Vec<&ProjectDocument> =
        documents.iter().filter(|d| matches_query(d, &needle) && in_filter(d, filter)).collect();
    let title = |d: &ProjectDocument| d.title.clone().unwrap_or_else(|| d.filename.clone()).to_lowercase();
    rows.sort_by(|a, b| {
        let order = match sort {
            SortKey::Added => b.created_at.cmp(&a.created_at).then(b.id.cmp(&a.id)),
            SortKey::Author => author_key(a).cmp(&author_key(b)),
            SortKey::Year => b.year.unwrap_or(-1).cmp(&a.year.unwrap_or(-1)),
            SortKey::Title => title(a).cmp(&title(b)),
        };
        order.then(a.id.cmp(&b.id))
    });
    rows
}

/// Queue order is upload order: the indexer takes documents first come, first served.
pub fn queue_positions(documents: &[ProjectDocument]) -> HashMap<i64, usize> {
    let reading = documents.iter().filter(|d| d.index_status == DocumentIndexStatus::Extracting).count();
    let mut pending: Vec<&ProjectDocument> =
        documents.iter().filter(|d| d.index_status == DocumentIndexStatus::Pending).collect();
    pending.sort_by_key(|d| d.id);
    pending.iter().enumerate().map(|(index, d)| (d.id, index + 1 + reading)).collect()
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Counts {
    pub total: usize,
    pub ready: usize,
    pub reading: usize,
    pub failed: usize,
    pub flattened: usize,
}

pub fn counts(documents: &[ProjectDocument]) -> Counts {
    Counts {
        total: documents.len(),
        ready: documents.iter().filter(|d| d.index_status == DocumentIndexStatus::Ready).count(),
        reading: documents.iter().filter(|d| is_indexing(d)).count(),
        failed: documents.iter().filter(|d| d.index_status == DocumentIndexStatus::Failed).count(),
        flattened: documents.iter().filter(|d| is_flattened(d)).count(),
    }
}

/// The toolbar's lead: "3 sources, all ready" or "1 of 3 sources ready".
pub fn summary_lead(counts: Counts) -> String {
    let noun = if counts.total == 1 { "source" } else { "sources" };
    match counts.total {
        0 => "Sources".into(),
        total if counts.ready == total => format!("{total} {noun}, all ready"),
        total => format!("{} of {total} {noun} ready", counts.ready),
    }
}

/// Year field: empty, or a plausible publication year.
pub fn parse_year(text: &str, this_year: i64) -> Result<Option<i64>, &'static str> {
    let text = text.trim();
    if text.is_empty() {
        return Ok(None);
    }
    match text.parse::<i64>() {
        Ok(year) if (1000..=this_year + 1).contains(&year) => Ok(Some(year)),
        _ => Err("Enter a year such as 2021, or leave it empty."),
    }
}

/// One line on whether chat can search the sources by meaning. `where_` says where the model runs.
pub fn embedding_summary(status: &DocumentEmbeddingStatus, where_: &str) -> String {
    let count = |n: i64| crate::conversation::group_digits(n.max(0) as u64);
    match status.state {
        EmbeddingState::Off => "Off. Chat finds passages by their exact words only.".into(),
        EmbeddingState::Embedding if status.embedded < status.total => {
            format!("Preparing {} of {} passages {where_}…", count(status.embedded), count(status.total))
        }
        EmbeddingState::Embedding => "Waiting for sources to be read…".into(),
        EmbeddingState::Ready => format!(
            "On, {where_}, for {} {}.",
            count(status.total),
            if status.total == 1 { "passage" } else { "passages" }
        ),
        EmbeddingState::Failed => status.error.clone().unwrap_or_else(|| "Preparing the search failed.".into()),
    }
}

/// Splits a file name after `_`, `-` and `.` so it wraps there rather than mid-word.
pub fn breakable(name: &str) -> String {
    let mut out = String::with_capacity(name.len() + 8);
    for c in name.chars() {
        out.push(c);
        if matches!(c, '_' | '-' | '.') {
            out.push('\u{200B}');
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    pub fn document(id: i64) -> ProjectDocument {
        ProjectDocument {
            id,
            filename: format!("paper-{id}.pdf"),
            extension: "pdf".into(),
            content_type: "application/pdf".into(),
            size_bytes: 2048,
            created_at: format!("2026-12-0{id}T10:00:00"),
            index_status: DocumentIndexStatus::Ready,
            index_error: None,
            extraction: Some("layout-ocr".into()),
            pages_done: 0,
            page_count: Some(10),
            title: None,
            authors: Vec::new(),
            year: None,
            language: None,
            details_source: None,
        }
    }

    #[test]
    fn names() {
        let mut d = document(1);
        assert_eq!(source_citation(&d), "paper-1.pdf");
        d.title = Some("Remote teaching".into());
        d.year = Some(2021);
        assert_eq!(source_citation(&d), "Remote teaching (2021)");
        assert_eq!(source_heading(&d), ("Remote teaching".into(), Some("2021".into())));
        d.authors = vec!["Maria Assunção Flores".into(), "Simão, Ana".into(), "C. Pereira".into()];
        assert_eq!(source_citation(&d), "Flores et al. 2021");
        d.authors.truncate(2);
        assert_eq!(source_heading(&d).0, "Flores & Simão (2021)");
    }

    #[test]
    fn statuses() {
        let mut d = document(1);
        d.index_status = DocumentIndexStatus::Pending;
        assert_eq!(source_status(&d, Some(3)).label, "Queued, 3rd in line");
        assert_eq!(source_status(&d, Some(1)).label, "Queued");
        d.index_status = DocumentIndexStatus::Extracting;
        d.pages_done = 4;
        let status = source_status(&d, None);
        assert_eq!((status.label.as_str(), status.progress), ("Reading p. 5 of 10", Some(0.4)));
        d.index_status = DocumentIndexStatus::Ready;
        d.extraction = Some("text-layer".into());
        assert_eq!(source_status(&d, None).tone, StatusTone::Warning);
        assert_eq!(ordinal(11), "11th");
        assert_eq!(ordinal(22), "22nd");
    }

    #[test]
    fn formats() {
        assert_eq!(format_size(512), "512 B");
        assert_eq!(format_size(2048), "2.0 KB");
        assert_eq!(format_size(30 * 1024 * 1024), "30 MB");
        assert_eq!(time_left(3., Some(4.)), Some("less than a minute left".into()));
        assert_eq!(time_left(100., Some(3.)), Some("about 5 min left".into()));
        assert_eq!(time_left(10., None), None);
        assert_eq!(pages_label("3-5"), "pp. 3–5");
        assert_eq!(parse_year("2021", 2026), Ok(Some(2021)));
        assert!(parse_year("21", 2026).is_err());
        assert!(has_accepted_extension("A.PDF") && !has_accepted_extension("a.png"));
    }

    #[test]
    fn list() {
        let mut docs: Vec<ProjectDocument> = (1..=4).map(document).collect();
        docs[0].index_status = DocumentIndexStatus::Extracting;
        docs[2].index_status = DocumentIndexStatus::Pending;
        docs[1].index_status = DocumentIndexStatus::Pending;
        let positions = queue_positions(&docs);
        assert_eq!((positions[&2], positions[&3]), (2, 3));
        let rows = visible_rows(&docs, "", StatusFilter::All, SortKey::Added);
        assert_eq!(rows.iter().map(|d| d.id).collect::<Vec<_>>(), [4, 3, 2, 1]);
        assert_eq!(visible_rows(&docs, "paper-2", StatusFilter::All, SortKey::Added).len(), 1);
        assert_eq!(visible_rows(&docs, "", StatusFilter::Reading, SortKey::Added).len(), 3);
        assert_eq!(summary_lead(counts(&docs)), "1 of 4 sources ready");
    }
}
