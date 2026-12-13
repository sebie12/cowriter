//! The chat's rules, kept free of UI: how messages and document tool calls
//! group into blocks (`Conversation.tsx`), what a document tool's result
//! shows as cards (`SourceCards.tsx`, `SourcesStrip.tsx`), the phrase shown
//! while a tool runs (`toolActivity.ts`), and the statistics panel's numbers
//! (`ChatStatsPanel.tsx`, `useConversationStats.ts`).

use std::collections::BTreeMap;

use serde_json::Value;

use crate::api::{
    ConversationItem, ConversationStats, Message, ModelStats, ModelUsage, Role, ToolCall, ToolCallStatus,
};
use crate::format::parse_timestamp;

/// The document tools whose results are shown as cards.
pub const SOURCE_TOOLS: [&str; 3] = ["find_in_documents", "search_documents", "read_document"];

pub fn is_source_tool(name: &str) -> bool {
    SOURCE_TOOLS.contains(&name)
}

/// What the chat says while a tool runs, by tool name. Edit the phrases
/// here; a tool that isn't listed shows the fallback.
pub fn tool_activity(tool_name: &str) -> &'static str {
    match tool_name {
        "find_in_documents" => "Looking through your documents…",
        "search_documents" => "Searching your sources for related ideas…",
        "read_document" => "Reading the source…",
        "list_documents" => "Checking which sources you've uploaded…",
        "read_file" => "Reading your project files…",
        "list_files" => "Looking at your project's folder…",
        "save_memory" => "Saving this to the project's memories…",
        "update_project_settings" => "Updating the project settings…",
        _ => "Working on it…",
    }
}

/// A new project's title from its first message.
pub fn title_from_message(message: &str) -> String {
    let normalized = message.split_whitespace().collect::<Vec<_>>().join(" ");
    if normalized.is_empty() {
        return "Untitled project".into();
    }
    if normalized.chars().count() > 42 {
        format!("{}...", normalized.chars().take(42).collect::<String>())
    } else {
        normalized
    }
}

pub enum Block<'a> {
    Message { message: &'a Message, sources: Vec<&'a ToolCall> },
    Sources { id: String, sources: Vec<&'a ToolCall> },
}

/// Messages, with the finished document tool calls of each turn folded
/// under the reply that follows them (or the turn's last reply). Tool calls
/// themselves aren't shown: their details are in the statistics panel.
pub fn blocks(items: &[ConversationItem], is_sending: bool) -> Vec<Block<'_>> {
    let mut result: Vec<Block> = Vec::new();
    let mut pending: Vec<&ToolCall> = Vec::new();
    let mut last_reply: Option<usize> = None;

    fn settle<'a>(result: &mut Vec<Block<'a>>, pending: &mut Vec<&'a ToolCall>, last_reply: Option<usize>) {
        if pending.is_empty() {
            return;
        }
        match last_reply.and_then(|index| result.get_mut(index)) {
            Some(Block::Message { sources, .. }) => sources.append(pending),
            _ => {
                let id = format!("sources-{}", pending[0].id);
                result.push(Block::Sources { id, sources: std::mem::take(pending) });
            }
        }
    }

    for item in items {
        match item {
            ConversationItem::ToolCall(call) => {
                if is_source_tool(&call.tool_name) && call.status == ToolCallStatus::Completed {
                    pending.push(call);
                }
            }
            ConversationItem::Message(message) if message.role == Role::User => {
                settle(&mut result, &mut pending, last_reply);
                last_reply = None;
                result.push(Block::Message { message, sources: Vec::new() });
            }
            ConversationItem::Message(message) => {
                last_reply = Some(result.len());
                result.push(Block::Message { message, sources: std::mem::take(&mut pending) });
            }
        }
    }
    // While the reply is on its way, its sources wait for it.
    if !is_sending {
        settle(&mut result, &mut pending, last_reply);
    }
    result
}

/// This turn's tool calls: those after the last user message.
pub fn turn_tool_calls(items: &[ConversationItem]) -> Vec<&ToolCall> {
    let last_user = items
        .iter()
        .rposition(|item| matches!(item, ConversationItem::Message(m) if m.role == Role::User))
        .map_or(0, |index| index + 1);
    items[last_user..]
        .iter()
        .filter_map(|item| match item {
            ConversationItem::ToolCall(call) => Some(call.as_ref()),
            _ => None,
        })
        .collect()
}

// Source cards

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum CardKind {
    Passage,
    Reading,
    Table,
    Formula,
}

impl CardKind {
    pub fn label(self) -> &'static str {
        match self {
            Self::Table => "Table",
            Self::Formula => "Formula",
            Self::Passage => "Passage",
            Self::Reading => "Reading",
        }
    }

    fn names(self) -> (&'static str, &'static str) {
        match self {
            Self::Passage => ("passage", "passages"),
            Self::Reading => ("reading", "readings"),
            Self::Table => ("table", "tables"),
            Self::Formula => ("formula", "formulas"),
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct SourceCard {
    pub key: String,
    pub kind: CardKind,
    pub document_id: Option<i64>,
    pub filename: String,
    pub pages: Option<String>,
    pub page: Option<u32>,
    pub text: String,
    pub continues: bool,
}

#[derive(Clone, Debug, PartialEq)]
pub struct SourceResult {
    pub search: Option<String>,
    pub cards: Vec<SourceCard>,
    pub note: Option<String>,
}

/// Results past this many are behind "Show N more".
pub const VISIBLE_HITS: usize = 3;
/// Longer passages start folded so a search doesn't push the answer away.
pub const FOLD_CHARS: usize = 700;

fn as_object(value: &Value) -> Option<serde_json::Map<String, Value>> {
    match value {
        Value::Object(map) => Some(map.clone()),
        Value::String(text) => serde_json::from_str::<Value>(text).ok().and_then(|v| as_object(&v)),
        _ => None,
    }
}

fn text(value: Option<&Value>) -> Option<String> {
    value.and_then(Value::as_str).filter(|s| !s.trim().is_empty()).map(str::to_owned)
}

fn plain(value: Option<&Value>) -> String {
    match value {
        Some(Value::String(s)) => s.clone(),
        Some(Value::Null) | None => String::new(),
        Some(other) => other.to_string(),
    }
}

fn first_page(pages: Option<&Value>) -> Option<u32> {
    let value = match pages? {
        Value::Number(n) => n.as_f64().filter(|f| f.fract() == 0.).map(|f| f as i64),
        other => {
            let s = plain(Some(other));
            let digits: String = s.trim_start().chars().take_while(|c| c.is_ascii_digit()).collect();
            digits.parse().ok()
        }
    }?;
    u32::try_from(value).ok().filter(|v| *v > 0)
}

fn page_label(pages: Option<&Value>) -> Option<String> {
    let value = match pages? {
        Value::Number(n) => n.to_string(),
        other => text(Some(other))?,
    };
    let mut parts = value.splitn(3, '-');
    let first = parts.next().unwrap_or_default();
    match parts.next() {
        Some(last) if last != first => Some(format!("pp. {first}–{last}")),
        _ => Some(format!("p. {first}")),
    }
}

/// A passage that is only display math (OCR'd formulas are `$$ … $$`).
fn is_formula(content: &str) -> bool {
    let trimmed = content.trim();
    if !trimmed.starts_with("$$") || trimmed.len() < 5 {
        return false;
    }
    let Some(close) = trimmed[2..].find("$$").map(|at| at + 2) else { return false };
    if close == 2 || trimmed.rfind("$$") != Some(close) {
        return false;
    }
    let tail = trimmed[close + 2..].trim();
    tail.is_empty()
        || (tail.starts_with('(')
            && tail.ends_with(')')
            && tail.len() > 2
            && tail[1..tail.len() - 1].chars().all(|c| c.is_ascii_digit()))
}

fn search_label(call: &ToolCall) -> Option<String> {
    let input = as_object(&call.input);
    let get = |key: &str| input.as_ref().and_then(|m| text(m.get(key)));
    match call.tool_name.as_str() {
        "find_in_documents" => get("text").map(|q| format!("Exact words: “{q}”")),
        "search_documents" => get("query").map(|q| format!("By meaning: “{q}”")),
        _ => None,
    }
}

/// The cards for a finished document tool call, or `None` when it isn't one
/// or can't be read.
pub fn source_result(call: &ToolCall) -> Option<SourceResult> {
    if !is_source_tool(&call.tool_name) || call.status != ToolCallStatus::Completed {
        return None;
    }
    let output = as_object(&call.output)?;
    let note = text(output.get("note"));
    let search = search_label(call);
    let document_id = |value: Option<&Value>| value.and_then(Value::as_i64);

    if call.tool_name == "read_document" {
        let content = text(output.get("content"))?;
        let filename = text(output.get("filename"))?;
        let offset = output.get("offset").map_or("0".into(), |v| plain(Some(v)));
        return Some(SourceResult {
            search,
            note,
            cards: vec![SourceCard {
                key: format!("{filename}-{offset}"),
                kind: CardKind::Reading,
                document_id: document_id(output.get("document_id")),
                filename,
                pages: page_label(output.get("page")),
                page: first_page(output.get("page")),
                text: content,
                continues: output.get("truncated") == Some(&Value::Bool(true)),
            }],
        });
    }

    let results = output.get("results")?.as_array()?;
    let cards = results
        .iter()
        .enumerate()
        .filter_map(|(index, item)| {
            let hit = item.as_object()?;
            let content = text(hit.get("text"))?;
            let filename = text(hit.get("filename"))?;
            let doc = hit.get("document_id").map_or(filename.clone(), |v| plain(Some(v)));
            let offset = hit.get("offset").map_or(index.to_string(), |v| plain(Some(v)));
            let kind = if hit.get("kind").and_then(Value::as_str) == Some("table") {
                CardKind::Table
            } else if is_formula(&content) {
                CardKind::Formula
            } else {
                CardKind::Passage
            };
            Some(SourceCard {
                key: format!("{doc}-{offset}"),
                kind,
                document_id: document_id(hit.get("document_id")),
                filename,
                pages: page_label(hit.get("pages")),
                page: first_page(hit.get("pages")),
                text: content,
                continues: false,
            })
        })
        .collect();
    Some(SourceResult { search, cards, note })
}

/// Each document tool's result, with cards an earlier result of the turn
/// already showed removed.
pub fn deduped_results(calls: &[&ToolCall]) -> Vec<SourceResult> {
    let mut seen = std::collections::HashSet::new();
    calls
        .iter()
        .filter_map(|call| {
            let result = source_result(call)?;
            let total = result.cards.len();
            let cards: Vec<SourceCard> = result
                .cards
                .into_iter()
                .filter(|card| {
                    let prefix = if card.kind == CardKind::Reading { "r" } else { "h" };
                    seen.insert(format!("{prefix}:{}", card.key))
                })
                .collect();
            if cards.is_empty() && total > 0 && result.note.is_none() {
                return None;
            }
            Some(SourceResult { cards, ..result })
        })
        .collect()
}

/// The strip's summary line: counts per kind, and up to two source names.
pub fn sources_summary(results: &[SourceResult], name_of: impl Fn(&SourceCard) -> String) -> (String, String) {
    let mut counts: BTreeMap<CardKind, usize> = BTreeMap::new();
    let mut files: Vec<String> = Vec::new();
    for card in results.iter().flat_map(|r| &r.cards) {
        *counts.entry(card.kind).or_default() += 1;
        let name = name_of(card);
        if !files.contains(&name) {
            files.push(name);
        }
    }
    let parts: Vec<String> = counts
        .iter()
        .map(|(kind, count)| {
            let (one, many) = kind.names();
            format!("{count} {}", if *count == 1 { one } else { many })
        })
        .collect();
    let counts = if parts.is_empty() { "No matching passages".to_owned() } else { parts.join(", ") };
    let named = files.iter().take(2).cloned().collect::<Vec<_>>().join(", ");
    let files = if files.len() > 2 { format!("{named} +{}", files.len() - 2) } else { named };
    (counts, files)
}

// Statistics

/// Counts one model call's tokens as it streams in.
pub fn add_usage(stats: &mut ConversationStats, usage: &ModelUsage) {
    let prompt = usage.prompt_tokens.unwrap_or(0);
    let completion = usage.completion_tokens.unwrap_or(0);
    let entry = stats.models.iter_mut().find(|e| {
        e.model.as_deref() == Some(usage.model.as_str()) && e.provider.as_deref() == Some(usage.provider.as_str())
    });
    match entry {
        Some(entry) => {
            entry.calls += 1;
            entry.prompt_tokens += prompt;
            entry.completion_tokens += completion;
            entry.total_tokens += prompt + completion;
        }
        None => stats.models.push(ModelStats {
            provider: Some(usage.provider.clone()),
            model: Some(usage.model.clone()),
            calls: 1,
            prompt_tokens: prompt,
            completion_tokens: completion,
            total_tokens: prompt + completion,
            tools: BTreeMap::new(),
        }),
    }
    stats.prompt_tokens += prompt;
    stats.completion_tokens += completion;
    stats.total_tokens += prompt + completion;
}

/// Tool names with how often each was called, most used first.
pub fn count_tools(calls: &[&ToolCall]) -> Vec<(String, usize)> {
    let mut counts: BTreeMap<&str, usize> = BTreeMap::new();
    for call in calls {
        *counts.entry(call.tool_name.as_str()).or_default() += 1;
    }
    let mut list: Vec<(String, usize)> = counts.into_iter().map(|(k, v)| (k.to_owned(), v)).collect();
    list.sort_by(|a, b| b.1.cmp(&a.1).then(a.0.cmp(&b.0)));
    list
}

#[derive(Clone, Debug, PartialEq)]
pub struct ModelRow {
    pub key: String,
    pub provider: Option<String>,
    pub model: Option<String>,
    pub prompt_tokens: u64,
    pub completion_tokens: u64,
    pub total_tokens: u64,
    pub calls: u64,
    pub tools: Vec<(String, usize)>,
}

/// Tokens from the recorded model calls (plus live usage); tool counts from
/// the chat's own tool calls, so they update as calls stream in.
pub fn model_rows(stats: Option<&ConversationStats>, calls: &[&ToolCall]) -> Vec<ModelRow> {
    let key =
        |provider: Option<&str>, model: Option<&str>| format!("{}|{}", provider.unwrap_or(""), model.unwrap_or(""));
    let mut rows: Vec<ModelRow> = Vec::new();
    for entry in stats.map(|s| s.models.as_slice()).unwrap_or_default() {
        if entry.model.is_none() && entry.calls == 0 {
            continue;
        }
        rows.push(ModelRow {
            key: key(entry.provider.as_deref(), entry.model.as_deref()),
            provider: entry.provider.clone(),
            model: entry.model.clone(),
            prompt_tokens: entry.prompt_tokens,
            completion_tokens: entry.completion_tokens,
            total_tokens: entry.total_tokens,
            calls: entry.calls,
            tools: Vec::new(),
        });
    }
    let mut by_model: Vec<(String, Vec<&ToolCall>)> = Vec::new();
    for call in calls {
        let k = key(call.provider.as_deref(), call.model.as_deref());
        match by_model.iter_mut().find(|(existing, _)| *existing == k) {
            Some((_, list)) => list.push(call),
            None => by_model.push((k, vec![call])),
        }
    }
    for (k, list) in by_model {
        let tools = count_tools(&list);
        match rows.iter_mut().find(|row| row.key == k) {
            Some(row) => row.tools = tools,
            None => rows.push(ModelRow {
                key: k,
                provider: list[0].provider.clone(),
                model: list[0].model.clone(),
                prompt_tokens: 0,
                completion_tokens: 0,
                total_tokens: 0,
                calls: 0,
                tools,
            }),
        }
    }
    rows.sort_by(|a, b| a.model.is_none().cmp(&b.model.is_none()).then(b.total_tokens.cmp(&a.total_tokens)));
    rows
}

/// `12,345`.
pub fn group_digits(value: u64) -> String {
    let digits = value.to_string();
    let mut out = String::new();
    for (i, c) in digits.chars().enumerate() {
        if i > 0 && (digits.len() - i).is_multiple_of(3) {
            out.push(',');
        }
        out.push(c);
    }
    out
}

/// `12.3K`, `4.1M`, like `Intl.NumberFormat`'s compact notation.
pub fn compact(value: u64) -> String {
    let (scaled, suffix) = match value {
        0..=999 => return value.to_string(),
        1_000..=999_999 => (value as f64 / 1e3, "K"),
        1_000_000..=999_999_999 => (value as f64 / 1e6, "M"),
        _ => (value as f64 / 1e9, "B"),
    };
    let rounded = (scaled * 10.).round() / 10.;
    if rounded.fract() == 0. || rounded >= 100. {
        format!("{}{suffix}", rounded.round())
    } else {
        format!("{rounded:.1}{suffix}")
    }
}

/// How long a tool call took.
pub fn format_duration(start: &str, end: Option<&str>) -> String {
    let Some(end) = end else { return "In progress".into() };
    let (Some(start), Some(end)) = (parse_timestamp(start), parse_timestamp(end)) else {
        return "Unavailable".into();
    };
    let ms = end.as_millisecond() - start.as_millisecond();
    if ms < 0 {
        return "Unavailable".into();
    }
    if ms < 1000 {
        return format!("{ms} ms");
    }
    if ms < 60_000 {
        let seconds = ms as f64 / 1000.;
        return if ms < 10_000 { format!("{seconds:.1} s") } else { format!("{seconds:.0} s") };
    }
    format!("{} min {} s", ms / 60_000, ((ms % 60_000) as f64 / 1000.).round() as i64)
}

/// A JSON value as the details show it: objects pretty-printed, strings
/// that hold JSON parsed first.
pub fn structured(value: &Value) -> Option<String> {
    match value {
        Value::Null => None,
        Value::String(s) => Some(match serde_json::from_str::<Value>(s) {
            Ok(parsed @ (Value::Object(_) | Value::Array(_))) => {
                serde_json::to_string_pretty(&parsed).unwrap_or_else(|_| s.clone())
            }
            _ => s.clone(),
        }),
        other => Some(serde_json::to_string_pretty(other).unwrap_or_else(|_| other.to_string())),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::api::MessageStatus;
    use serde_json::json;

    fn message(id: &str, role: Role) -> ConversationItem {
        ConversationItem::Message(Message {
            id: id.into(),
            role,
            content: "x".into(),
            created_at: "2026-12-13T10:00:00".into(),
            status: MessageStatus::Complete,
        })
    }

    fn call(id: &str, tool: &str, output: Value) -> ToolCall {
        ToolCall {
            id: id.into(),
            provider_call_id: None,
            tool_name: tool.into(),
            input: json!({"text": "energy"}),
            output,
            status: ToolCallStatus::Completed,
            error: None,
            called_at: "2026-12-13T10:00:00".into(),
            finished_at: Some("2026-12-13T10:00:01.5".into()),
            provider: Some("ollama".into()),
            model: Some("qwen".into()),
        }
    }

    fn hit(text: &str, offset: i64) -> Value {
        json!({"text": text, "filename": "a.pdf", "document_id": 4, "offset": offset, "pages": "3-4"})
    }

    #[test]
    fn sources_fold_under_the_next_reply() {
        let find = call("t1", "find_in_documents", json!({"results": [hit("p", 1)]}));
        let list = call("t2", "list_files", json!({}));
        let items = vec![
            message("u1", Role::User),
            ConversationItem::ToolCall(Box::new(find)),
            ConversationItem::ToolCall(Box::new(list)),
            message("a1", Role::Assistant),
        ];
        let result = blocks(&items, false);
        assert_eq!(result.len(), 2);
        match &result[1] {
            Block::Message { sources, .. } => assert_eq!(sources.len(), 1),
            _ => panic!("expected the reply"),
        }
        // Without a reply yet, sources wait while sending and stand alone after.
        assert_eq!(blocks(&items[..3], true).len(), 1);
        assert!(matches!(blocks(&items[..3], false)[1], Block::Sources { .. }));
    }

    #[test]
    fn parses_and_dedupes_cards() {
        let first = call("t1", "find_in_documents", json!({"results": [hit("one", 1), hit("$$x$$ (2)", 2)]}));
        let again = call("t2", "find_in_documents", json!(json!({"results": [hit("one", 1)]}).to_string()));
        let result = source_result(&first).unwrap();
        assert_eq!(result.search.as_deref(), Some("Exact words: “energy”"));
        assert_eq!(result.cards[0].pages.as_deref(), Some("pp. 3–4"));
        assert_eq!(result.cards[0].page, Some(3));
        assert_eq!(result.cards[1].kind, CardKind::Formula);
        let deduped = deduped_results(&[&first, &again]);
        assert_eq!(deduped.len(), 1);
        let (counts, files) = sources_summary(&deduped, |c| c.filename.clone());
        assert_eq!(counts, "1 passage, 1 formula");
        assert_eq!(files, "a.pdf");
    }

    #[test]
    fn reading_cards() {
        let read = call(
            "t3",
            "read_document",
            json!({"content": "text", "filename": "b.pdf", "page": 7, "offset": 100, "truncated": true}),
        );
        let card = &source_result(&read).unwrap().cards[0];
        assert_eq!((card.kind, card.pages.as_deref(), card.continues), (CardKind::Reading, Some("p. 7"), true));
    }

    #[test]
    fn stats_and_formats() {
        let mut stats = ConversationStats::default();
        let usage = ModelUsage {
            provider: "ollama".into(),
            model: "qwen".into(),
            prompt_tokens: Some(1200),
            completion_tokens: Some(34),
        };
        add_usage(&mut stats, &usage);
        add_usage(&mut stats, &usage);
        assert_eq!((stats.total_tokens, stats.models[0].calls), (2468, 2));
        let find = call("t1", "find_in_documents", json!({}));
        let rows = model_rows(Some(&stats), &[&find, &find]);
        assert_eq!(rows[0].tools, [("find_in_documents".to_owned(), 2)]);
        assert_eq!(group_digits(1234567), "1,234,567");
        assert_eq!((compact(999), compact(12_345), compact(2_000_000)), ("999".into(), "12.3K".into(), "2M".into()));
        assert_eq!(format_duration("2026-12-13T10:00:00", Some("2026-12-13T10:00:01.5")), "1.5 s");
        assert_eq!(format_duration("2026-12-13T10:00:00", Some("2026-12-13T10:02:05")), "2 min 5 s");
        assert_eq!(title_from_message("  What   is energy? "), "What is energy?");
        assert_eq!(tool_activity("nope"), "Working on it…");
    }
}
