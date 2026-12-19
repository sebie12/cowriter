//! Wire JSON to domain types: a port of the `normalize*` functions in
//! `frontend/src/services/backend/cowriterApi.ts`, with the same leniency
//! (optional fields fall back) and the same hard failures.

use std::collections::BTreeMap;

use serde_json::{Map, Value};

use super::ApiError;
use super::types::*;

type Result<T> = std::result::Result<T, ApiError>;

fn invalid(what: &str) -> ApiError {
    ApiError::Invalid(format!("Backend returned {what}."))
}

fn record(value: &Value) -> Option<&Map<String, Value>> {
    value.as_object()
}

fn string(value: Option<&Value>) -> Option<&str> {
    value.and_then(Value::as_str)
}

/// A non-blank string, else `None` (`optionalString`).
fn optional_string(value: Option<&Value>) -> Option<String> {
    string(value).filter(|text| !text.trim().is_empty()).map(str::to_owned)
}

/// Any string, blank included.
fn any_string(value: Option<&Value>) -> Option<String> {
    string(value).map(str::to_owned)
}

/// An integral number (`optionalInteger`).
fn optional_integer(value: Option<&Value>) -> Option<i64> {
    let value = value?;
    if let Some(number) = value.as_i64() {
        return Some(number);
    }
    let number = value.as_f64()?;
    (number.fract() == 0.0 && number.is_finite()).then_some(number as i64)
}

/// A finite, non-negative number (`tokenCount`).
fn token_count(value: Option<&Value>) -> Option<u64> {
    let number = value?.as_f64()?;
    (number.is_finite() && number >= 0.0).then_some(number as u64)
}

/// `null` is allowed; any other non-string makes the record invalid.
fn nullable_string(value: Option<&Value>) -> std::result::Result<Option<String>, ()> {
    match value {
        None | Some(Value::Null) => Ok(None),
        Some(Value::String(text)) => Ok(Some(text.clone())),
        Some(_) => Err(()),
    }
}

pub fn provider_id(value: &str) -> String {
    let lowered = value.trim().to_lowercase();
    collapse_runs(&lowered, |c| c.is_whitespace() || c == '-')
}

pub fn auth_method(value: &str) -> String {
    let lowered = value.trim().to_lowercase();
    let normalized = collapse_runs(&lowered, |c| c.is_whitespace() || c == '.' || c == '-');
    match normalized.as_str() {
        "oauth" | "oauth2" | "oauth_2" | "oauth_2_0" => "oauth".into(),
        "api_key" | "apikey" => "api_key".into(),
        _ => normalized,
    }
}

/// Replaces each run of matching characters with one `_`.
fn collapse_runs(text: &str, matches: impl Fn(char) -> bool) -> String {
    let mut out = String::with_capacity(text.len());
    let mut in_run = false;
    for c in text.chars() {
        if matches(c) {
            if !in_run {
                out.push('_');
            }
            in_run = true;
        } else {
            out.push(c);
            in_run = false;
        }
    }
    out
}

fn connection_status(value: Option<&Value>) -> ConnectionStatus {
    match string(value) {
        Some("connecting") => ConnectionStatus::Connecting,
        Some("connected") => ConnectionStatus::Connected,
        Some("error") => ConnectionStatus::Error,
        _ => ConnectionStatus::Disconnected,
    }
}

fn string_list(value: Option<&Value>) -> Vec<String> {
    value
        .and_then(Value::as_array)
        .map(|items| {
            items.iter().filter_map(Value::as_str).filter(|text| !text.trim().is_empty()).map(str::to_owned).collect()
        })
        .unwrap_or_default()
}

pub fn provider_connection(value: &Value) -> Result<ProviderConnection> {
    let err = || invalid("an invalid provider connection");
    let record = record(value).ok_or_else(err)?;
    let id = record.get("id").and_then(Value::as_i64).ok_or_else(err)?;
    let provider = string(record.get("provider")).ok_or_else(err)?;
    let auth = string(record.get("auth_method")).ok_or_else(err)?;
    let label = string(record.get("account_label")).ok_or_else(err)?;
    Ok(ProviderConnection {
        id,
        provider_id: provider_id(provider),
        auth_type: auth_method(auth),
        account_label: label.to_owned(),
        endpoint_url: any_string(record.get("endpoint_url")),
        created_at: any_string(record.get("created_at")),
        updated_at: any_string(record.get("updated_at")),
        status: connection_status(record.get("status")),
    })
}

fn project_message(value: &Value) -> Option<Message> {
    let record = record(value)?;
    let id = record.get("id").and_then(Value::as_i64)?;
    let role = match string(record.get("role"))? {
        "user" => Role::User,
        "assistant" => Role::Assistant,
        _ => return None,
    };
    Some(Message {
        id: id.to_string(),
        role,
        content: string(record.get("content"))?.to_owned(),
        created_at: string(record.get("created_at"))?.to_owned(),
        status: MessageStatus::Complete,
    })
}

pub fn project_settings(value: Option<&Value>) -> Option<ProjectSettings> {
    let record = record(value?)?;
    Some(ProjectSettings {
        tone: string(record.get("tone"))?.to_owned(),
        writing_style: string(record.get("writing_style"))?.to_owned(),
        academic_level: string(record.get("academic_level"))?.to_owned(),
        language: string(record.get("language"))?.to_owned(),
        essay_type: string(record.get("essay_type"))?.to_owned(),
        additional_instructions: any_string(record.get("additional_instructions")).unwrap_or_default(),
    })
}

fn prompt_overrides(value: Option<&Value>) -> BTreeMap<String, String> {
    value
        .and_then(Value::as_object)
        .map(|map| {
            map.iter().filter_map(|(key, text)| text.as_str().map(|text| (key.clone(), text.to_owned()))).collect()
        })
        .unwrap_or_default()
}

pub fn prompt_section(value: &Value) -> Result<PromptSection> {
    let err = || invalid("an invalid prompt section");
    let record = record(value).ok_or_else(err)?;
    Ok(PromptSection {
        key: string(record.get("key")).ok_or_else(err)?.to_owned(),
        label: string(record.get("label")).ok_or_else(err)?.to_owned(),
        description: any_string(record.get("description")).unwrap_or_default(),
        default_text: string(record.get("default")).ok_or_else(err)?.to_owned(),
        tools: record
            .get("tools")
            .and_then(Value::as_array)
            .map(|tools| tools.iter().filter_map(Value::as_str).map(str::to_owned).collect())
            .unwrap_or_default(),
    })
}

pub fn project(value: &Value) -> Result<Project> {
    let err = || invalid("an invalid project");
    let record = record(value).ok_or_else(err)?;
    let id = record.get("id").and_then(Value::as_i64).ok_or_else(err)?;
    let name = string(record.get("name")).ok_or_else(err)?;
    let description = nullable_string(record.get("description")).map_err(|_| err())?;
    let path = nullable_string(record.get("path")).map_err(|_| err())?;
    let conversations = record.get("conversations").and_then(Value::as_array).ok_or_else(err)?;
    let created_at = string(record.get("created_at")).ok_or_else(err)?;
    let updated_at = string(record.get("updated_at")).ok_or_else(err)?;

    let mut conversation_items = Vec::new();
    for conversation in conversations {
        let conversation_err = || invalid("an invalid project conversation");
        let conversation = conversation.as_object().ok_or_else(conversation_err)?;
        let messages = conversation.get("messages").and_then(Value::as_array).ok_or_else(conversation_err)?;
        let mut items: Vec<ConversationItem> =
            messages.iter().filter_map(project_message).map(ConversationItem::Message).collect();
        if let Some(calls) = conversation.get("tool_calls").and_then(Value::as_array) {
            for call in calls {
                items.push(ConversationItem::ToolCall(Box::new(tool_call(call)?)));
            }
        }
        // Saved timestamps are naive UTC ISO strings, so they sort correctly
        // as text. A stable sort keeps messages before calls on ties, as JS does.
        items.sort_by(|left, right| left.time().cmp(right.time()));
        conversation_items.extend(items);
    }

    let draft = record.get("draft").filter(|draft| draft.get("type").and_then(Value::as_str) == Some("doc")).cloned();

    Ok(Project {
        id: id.to_string(),
        title: name.to_owned(),
        path,
        path_missing: record.get("path_missing") == Some(&Value::Bool(true)),
        writing_context: description,
        settings: project_settings(record.get("settings")),
        prompt_overrides: prompt_overrides(record.get("prompt_overrides")),
        draft,
        created_at: created_at.to_owned(),
        updated_at: updated_at.to_owned(),
        conversation_items,
    })
}

pub fn provider(value: &Value) -> Result<SupportedProvider> {
    let err = || invalid("an invalid provider");
    let record = record(value).ok_or_else(err)?;
    let id = string(record.get("id")).ok_or_else(err)?;
    let name = string(record.get("name")).ok_or_else(err)?;
    let mut auth_methods: Vec<String> = Vec::new();
    for method in string_list(record.get("auth_methods")) {
        let method = auth_method(&method);
        if !auth_methods.contains(&method) {
            auth_methods.push(method);
        }
    }
    Ok(SupportedProvider {
        id: provider_id(id),
        name: name.to_owned(),
        description: any_string(record.get("description")),
        auth_methods,
        chat_supported: record.get("chat_supported") == Some(&Value::Bool(true)),
    })
}

fn tool_call_status(value: Option<&Value>) -> Option<ToolCallStatus> {
    match string(value)? {
        "pending" => Some(ToolCallStatus::Pending),
        "running" => Some(ToolCallStatus::Running),
        "completed" => Some(ToolCallStatus::Completed),
        "failed" => Some(ToolCallStatus::Failed),
        _ => None,
    }
}

pub fn tool_call(value: &Value) -> Result<ToolCall> {
    let err = || invalid("an invalid tool call");
    let record = record(value).ok_or_else(err)?;
    let id = match record.get("id") {
        Some(Value::Number(number)) => number.to_string(),
        Some(Value::String(text)) => text.clone(),
        _ => return Err(err()),
    };
    let status = tool_call_status(record.get("status")).ok_or_else(err)?;
    let tool_name = string(record.get("tool_name")).ok_or_else(err)?;
    let called_at = string(record.get("created_at")).ok_or_else(err)?;
    let provider_call_id = nullable_string(record.get("provider_call_id")).map_err(|_| err())?;
    let error = nullable_string(record.get("error")).map_err(|_| err())?;
    let finished_at = nullable_string(record.get("completed_at")).map_err(|_| err())?;
    Ok(ToolCall {
        id: format!("tool-call-{id}"),
        provider_call_id,
        tool_name: tool_name.to_owned(),
        input: record.get("input_data").cloned().unwrap_or(Value::Null),
        output: record.get("output_data").cloned().unwrap_or(Value::Null),
        status,
        error,
        called_at: called_at.to_owned(),
        finished_at,
        provider: optional_string(record.get("provider")),
        model: optional_string(record.get("model")),
    })
}

fn tool_counts(value: Option<&Value>) -> BTreeMap<String, u64> {
    value
        .and_then(Value::as_object)
        .map(|map| {
            map.iter().filter_map(|(name, count)| token_count(Some(count)).map(|count| (name.clone(), count))).collect()
        })
        .unwrap_or_default()
}

pub fn conversation_stats(value: &Value) -> Result<ConversationStats> {
    let err = || invalid("invalid conversation statistics");
    let record = record(value).ok_or_else(err)?;
    let models = record.get("models").and_then(Value::as_array).ok_or_else(err)?;
    Ok(ConversationStats {
        total_tokens: token_count(record.get("total_tokens")).unwrap_or(0),
        prompt_tokens: token_count(record.get("prompt_tokens")).unwrap_or(0),
        completion_tokens: token_count(record.get("completion_tokens")).unwrap_or(0),
        models: models
            .iter()
            .filter_map(Value::as_object)
            .map(|entry| ModelStats {
                provider: optional_string(entry.get("provider")),
                model: optional_string(entry.get("model")),
                calls: token_count(entry.get("calls")).unwrap_or(0),
                prompt_tokens: token_count(entry.get("prompt_tokens")).unwrap_or(0),
                completion_tokens: token_count(entry.get("completion_tokens")).unwrap_or(0),
                total_tokens: token_count(entry.get("total_tokens")).unwrap_or(0),
                tools: tool_counts(entry.get("tools")),
            })
            .collect(),
        tools: tool_counts(record.get("tools")),
        untracked_replies: token_count(record.get("untracked_replies")).unwrap_or(0),
    })
}

fn index_status(value: Option<&Value>) -> DocumentIndexStatus {
    match string(value) {
        Some("extracting") => DocumentIndexStatus::Extracting,
        Some("ready") => DocumentIndexStatus::Ready,
        Some("failed") => DocumentIndexStatus::Failed,
        _ => DocumentIndexStatus::Pending,
    }
}

pub fn document(value: &Value) -> Result<ProjectDocument> {
    let err = || invalid("an invalid document");
    let record = record(value).ok_or_else(err)?;
    let id = record.get("id").and_then(Value::as_i64).ok_or_else(err)?;
    let filename = string(record.get("filename")).ok_or_else(err)?;
    let created_at = string(record.get("created_at")).ok_or_else(err)?;
    Ok(ProjectDocument {
        id,
        filename: filename.to_owned(),
        extension: any_string(record.get("extension")).unwrap_or_default(),
        content_type: any_string(record.get("content_type")).unwrap_or_default(),
        size_bytes: optional_integer(record.get("size_bytes")).unwrap_or(0),
        created_at: created_at.to_owned(),
        index_status: index_status(record.get("index_status")),
        index_error: any_string(record.get("index_error")),
        extraction: any_string(record.get("extraction")),
        pages_done: optional_integer(record.get("pages_done")).unwrap_or(0),
        page_count: optional_integer(record.get("page_count")),
        title: optional_string(record.get("title")),
        authors: string_list(record.get("authors")),
        year: optional_integer(record.get("year")),
        language: optional_string(record.get("language")),
        details_source: match string(record.get("details_source")) {
            Some("file") => Some(DetailsSource::File),
            Some("user") => Some(DetailsSource::User),
            _ => None,
        },
    })
}

pub fn pages(value: &Value) -> Result<Vec<DocumentPage>> {
    let pages = value.get("pages").and_then(Value::as_array).ok_or_else(|| invalid("invalid pages"))?;
    Ok(pages
        .iter()
        .filter_map(|page| {
            Some(DocumentPage {
                number: page.get("number").and_then(Value::as_i64)?,
                text: page.get("text").and_then(Value::as_str)?.to_owned(),
            })
        })
        .collect())
}

/// `Number.parseInt`: optional sign and leading digits, else `None`.
fn parse_leading_int(text: &str) -> Option<i64> {
    let text = text.trim_start();
    let (sign, digits) = match text.strip_prefix('-') {
        Some(rest) => (-1, rest),
        None => (1, text.strip_prefix('+').unwrap_or(text)),
    };
    let end = digits.find(|c: char| !c.is_ascii_digit()).unwrap_or(digits.len());
    digits[..end].parse::<i64>().ok().map(|number| number * sign)
}

pub fn search_hits(value: &Value) -> Result<Vec<DocumentSearchHit>> {
    let results = value.get("results").and_then(Value::as_array).ok_or_else(|| invalid("invalid search results"))?;
    Ok(results
        .iter()
        .filter_map(|hit| {
            let text = hit.get("text").and_then(Value::as_str)?;
            let pages = match hit.get("pages") {
                Some(Value::String(pages)) => pages.clone(),
                None | Some(Value::Null) => "1".into(),
                Some(other) => other.to_string(),
            };
            let first_page = parse_leading_int(&pages).filter(|page| *page != 0).unwrap_or(1);
            Some(DocumentSearchHit {
                kind: any_string(hit.get("kind")).unwrap_or_else(|| "text".into()),
                pages,
                first_page,
                text: text.to_owned(),
                offset: optional_integer(hit.get("offset")).unwrap_or(0),
            })
        })
        .collect())
}

pub fn embedding_status(value: &Value) -> Result<DocumentEmbeddingStatus> {
    let err = || invalid("an invalid embedding status");
    let state = match value.get("state").and_then(Value::as_str) {
        Some("off") => EmbeddingState::Off,
        Some("embedding") => EmbeddingState::Embedding,
        Some("ready") => EmbeddingState::Ready,
        Some("failed") => EmbeddingState::Failed,
        _ => return Err(err()),
    };
    Ok(DocumentEmbeddingStatus {
        state,
        connection_id: optional_integer(value.get("connection_id")),
        model: any_string(value.get("model")),
        embedded: optional_integer(value.get("embedded")).unwrap_or(0),
        total: optional_integer(value.get("total")).unwrap_or(0),
        error: any_string(value.get("error")),
    })
}

pub fn model_list(value: &Value) -> Result<Vec<ProviderModel>> {
    let err = || invalid("an invalid provider model list");
    let provider = value.get("provider").and_then(Value::as_str).ok_or_else(err)?;
    let models = value.get("models").and_then(Value::as_array).ok_or_else(err)?;
    let provider = provider_id(provider);
    models
        .iter()
        .map(|model| {
            let id = model
                .get("id")
                .and_then(Value::as_str)
                .filter(|id| !id.trim().is_empty())
                .ok_or_else(|| invalid("an invalid provider model"))?;
            Ok(ProviderModel {
                id: id.to_owned(),
                name: any_string(model.get("name")),
                provider_id: provider.clone(),
                capabilities: model
                    .get("capabilities")
                    .and_then(Value::as_array)
                    .map(|items| items.iter().filter_map(Value::as_str).map(str::to_owned).collect()),
                parameter_size: any_string(model.get("parameter_size")),
            })
        })
        .collect()
}

pub fn memory(value: &Value) -> Result<Memory> {
    let err = || invalid("an invalid memory");
    let record = record(value).ok_or_else(err)?;
    let created_at = string(record.get("created_at")).ok_or_else(err)?.to_owned();
    Ok(Memory {
        id: record.get("id").and_then(Value::as_i64).ok_or_else(err)?,
        topic: string(record.get("topic")).ok_or_else(err)?.to_owned(),
        content: string(record.get("content")).ok_or_else(err)?.to_owned(),
        hidden: record.get("hidden").and_then(Value::as_bool).ok_or_else(err)?,
        updated_at: any_string(record.get("updated_at")).unwrap_or_else(|| created_at.clone()),
        created_at,
    })
}

fn proofread_issue(value: &Value) -> Result<ProofreadIssue> {
    let err = || invalid("an invalid proofreading issue");
    let record = record(value).ok_or_else(err)?;
    let kind = match string(record.get("type")) {
        Some("spelling") => IssueType::Spelling,
        Some("grammar") => IssueType::Grammar,
        Some("claim") => IssueType::Claim,
        Some("style") => IssueType::Style,
        _ => return Err(err()),
    };
    let start = record.get("start").and_then(Value::as_f64).ok_or_else(err)?;
    let end = record.get("end").and_then(Value::as_f64).ok_or_else(err)?;
    if end <= start || start < 0.0 {
        return Err(err());
    }
    Ok(ProofreadIssue {
        id: string(record.get("id")).ok_or_else(err)?.to_owned(),
        kind,
        start: start as usize,
        end: end as usize,
        quote: string(record.get("quote")).ok_or_else(err)?.to_owned(),
        explanation: any_string(record.get("explanation")).unwrap_or_default(),
        suggestion: any_string(record.get("suggestion")),
        source: None,
    })
}

/// A "Check sources" finding, as an issue the Work tab shows beside proofreading's.
fn source_finding(value: &Value) -> Result<ProofreadIssue> {
    let err = || invalid("an invalid source check finding");
    let record = record(value).ok_or_else(err)?;
    let (kind, verdict) = match string(record.get("verdict")) {
        Some("supports") => (IssueType::Source, Verdict::Supports),
        Some("contradicts") => (IssueType::Claim, Verdict::Contradicts),
        _ => return Err(err()),
    };
    let start = optional_integer(record.get("start")).filter(|n| *n >= 0).ok_or_else(err)?;
    let end = optional_integer(record.get("end")).filter(|n| *n > start).ok_or_else(err)?;
    let number = optional_integer(record.get("number")).filter(|n| *n > 0);
    Ok(ProofreadIssue {
        id: string(record.get("id")).ok_or_else(err)?.to_owned(),
        kind,
        start: start as usize,
        end: end as usize,
        quote: string(record.get("quote")).ok_or_else(err)?.to_owned(),
        explanation: any_string(record.get("explanation")).unwrap_or_default(),
        suggestion: None,
        source: Some(IssueSource {
            verdict,
            document_id: optional_integer(record.get("document_id")).ok_or_else(err)?,
            filename: any_string(record.get("filename")).unwrap_or_default(),
            chunk_id: optional_integer(record.get("chunk_id")),
            page: optional_integer(record.get("page")).filter(|n| *n > 0),
            passage: any_string(record.get("passage")).unwrap_or_default(),
            // A supported claim without a number can't be cited.
            number: if verdict == Verdict::Supports { Some(number.ok_or_else(err)?) } else { None },
            cite_key: optional_string(record.get("cite_key")),
        }),
    })
}

pub fn corroboration_result(value: &Value) -> Result<CorroborationResult> {
    let findings = value.get("findings").and_then(Value::as_array).ok_or_else(|| invalid("an invalid source check"))?;
    Ok(CorroborationResult {
        // One bad finding doesn't hide the others.
        issues: findings.iter().filter_map(|finding| source_finding(finding).ok()).collect(),
        claims_checked: optional_integer(value.get("claims_checked")).unwrap_or(0).max(0) as usize,
        note: optional_string(value.get("note")),
    })
}

pub fn citation(value: &Value) -> Result<Citation> {
    let err = || invalid("an invalid citation");
    let record = record(value).ok_or_else(err)?;
    Ok(Citation {
        id: optional_integer(record.get("id")).ok_or_else(err)?,
        document_id: optional_integer(record.get("document_id")).ok_or_else(err)?,
        number: optional_integer(record.get("number")).filter(|n| *n > 0).ok_or_else(err)?,
        claim: any_string(record.get("claim")).unwrap_or_default(),
        passage: optional_string(record.get("passage")),
        page: optional_integer(record.get("page")).filter(|n| *n > 0),
        origin: if string(record.get("origin")) == Some("essay") {
            CitationOrigin::Essay
        } else {
            CitationOrigin::Draft
        },
        cite_key: optional_string(record.get("cite_key")),
        bib_file: optional_string(record.get("bib_file")),
        bib_registered: record.get("bib_registered").and_then(Value::as_bool).unwrap_or(false),
    })
}

pub fn citations(value: &Value) -> Result<Vec<Citation>> {
    let items = value.get("citations").and_then(Value::as_array).ok_or_else(|| invalid("an invalid citation list"))?;
    // Skip what can't be read, as the source list does.
    Ok(items.iter().filter_map(|item| citation(item).ok()).collect())
}

pub fn citation_import(value: &Value) -> Result<CitationImport> {
    let err = || invalid("an invalid essay import");
    let record = record(value).ok_or_else(err)?;
    let unmatched = record
        .get("unmatched")
        .and_then(Value::as_array)
        .map(|items| {
            items
                .iter()
                .filter_map(|item| {
                    Some(UnmatchedCite {
                        key: optional_string(item.get("key"))?,
                        title: optional_string(item.get("title")),
                        in_bibliography: string(item.get("reason")) == Some("not_uploaded"),
                    })
                })
                .collect()
        })
        .unwrap_or_default();
    Ok(CitationImport {
        essay_file: any_string(record.get("essay_file")).unwrap_or_default(),
        imported: record.get("imported").and_then(Value::as_array).map_or(0, Vec::len),
        already_imported: optional_integer(record.get("already_imported")).unwrap_or(0).max(0) as usize,
        unmatched,
    })
}

pub fn proofread_result(value: &Value) -> Result<ProofreadResult> {
    let issues = value.get("issues").and_then(Value::as_array).ok_or_else(|| invalid("an invalid review"))?;
    let topic = value.get("topic").and_then(|topic| {
        Some(ProofreadTopic {
            on_topic: topic.get("on_topic")?.as_bool()?,
            explanation: any_string(topic.get("explanation")).unwrap_or_default(),
        })
    });
    Ok(ProofreadResult {
        issues: issues.iter().map(proofread_issue).collect::<Result<_>>()?,
        topic,
        essay_file: optional_string(value.get("essay_file")),
        essay_truncated: value.get("essay_truncated") == Some(&Value::Bool(true)),
    })
}

pub fn settings_suggestion(value: &Value) -> Result<ProjectSettingsSuggestion> {
    let record = record(value).ok_or_else(|| invalid("invalid suggestions"))?;
    let setting = |key: &str| any_string(record.get(key));
    Ok(ProjectSettingsSuggestion {
        title: optional_string(record.get("title")),
        settings: SuggestedSettings {
            tone: setting("tone"),
            writing_style: setting("writing_style"),
            academic_level: setting("academic_level"),
            language: setting("language"),
            essay_type: setting("essay_type"),
        },
        essay_file: optional_string(record.get("essay_file")),
    })
}

pub fn connect_result(value: &Value) -> Result<ConnectResult> {
    if value.get("status").and_then(Value::as_str) == Some("connecting")
        && let (Some(provider), Some(attempt), Some(url)) = (
            value.get("provider").and_then(Value::as_str),
            value.get("attempt_id").and_then(Value::as_str),
            value.get("authorization_url").and_then(Value::as_str),
        )
    {
        return Ok(ConnectResult::Authorize(ProviderAuthorization {
            provider_id: provider_id(provider),
            attempt_id: attempt.to_owned(),
            authorization_url: url.to_owned(),
        }));
    }
    provider_connection(value).map(ConnectResult::Connected)
}

pub fn oauth_status(value: &Value) -> Result<OAuthConnectionStatus> {
    let err = || invalid("an invalid OAuth status");
    let provider = value.get("provider").and_then(Value::as_str).ok_or_else(err)?;
    let status = match value.get("status").and_then(Value::as_str) {
        Some("connecting") => OAuthState::Connecting,
        Some("connected") => OAuthState::Connected,
        Some("error") => OAuthState::Error,
        _ => return Err(err()),
    };
    Ok(OAuthConnectionStatus { provider_id: provider_id(provider), status, error: any_string(value.get("error")) })
}

/// One NDJSON line of the chat stream. Blank lines give `Ok(None)`; an
/// `error` event becomes `Err(ApiError::Stream)`.
pub fn stream_line(line: &str) -> Result<Option<ChatStreamEvent>> {
    if line.trim().is_empty() {
        return Ok(None);
    }
    let err = || invalid("an invalid chat stream");
    let value: Value = serde_json::from_str(line).map_err(|_| err())?;
    let kind = value.get("type").and_then(Value::as_str).ok_or_else(err)?;
    let text = |key: &str| value.get(key).and_then(Value::as_str).map(str::to_owned);
    let event = match kind {
        "assistant_start" => match (text("id"), text("created_at")) {
            (Some(message_id), Some(created_at)) => ChatStreamEvent::AssistantStart { message_id, created_at },
            _ => return Err(err()),
        },
        "assistant_delta" => match (text("id"), text("content")) {
            (Some(message_id), Some(content)) => ChatStreamEvent::AssistantDelta { message_id, content },
            _ => return Err(err()),
        },
        "assistant_end" => match (text("id"), text("finished_at")) {
            (Some(message_id), Some(finished_at)) => ChatStreamEvent::AssistantEnd { message_id, finished_at },
            _ => return Err(err()),
        },
        "tool_call" => ChatStreamEvent::ToolCall(Box::new(tool_call(value.get("tool_call").unwrap_or(&Value::Null))?)),
        "usage" => match (text("provider"), text("model")) {
            (Some(provider), Some(model)) => ChatStreamEvent::Usage(ModelUsage {
                provider,
                model,
                prompt_tokens: token_count(value.get("prompt_tokens")),
                completion_tokens: token_count(value.get("completion_tokens")),
            }),
            _ => return Err(err()),
        },
        "done" => ChatStreamEvent::Done,
        "error" => match text("error") {
            Some(message) => return Err(ApiError::Stream(message)),
            None => return Err(err()),
        },
        _ => return Err(err()),
    };
    Ok(Some(event))
}
