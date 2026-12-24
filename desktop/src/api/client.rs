//! Every `CowriterApi` method of the web app, over blocking HTTP.

use std::io::{BufRead, BufReader, Read};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use serde_json::{Value, json};
use ureq::http::{Method, Request, Response};

use super::types::*;
use super::{ApiError, multipart, normalize};

type Result<T> = std::result::Result<T, ApiError>;

pub const DEFAULT_BASE_URL: &str = "http://127.0.0.1:5000";

/// Largest response body read into memory (document pages can be big).
const BODY_LIMIT: u64 = 256 * 1024 * 1024;

/// A cancellation flag shared with a running request. Long calls check it
/// between chunks; a cancelled call returns `ApiError::Cancelled`.
#[derive(Clone, Debug, Default)]
pub struct Cancel(Arc<AtomicBool>);

impl Cancel {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn cancel(&self) {
        self.0.store(true, Ordering::SeqCst);
    }

    pub fn is_cancelled(&self) -> bool {
        self.0.load(Ordering::SeqCst)
    }
}

#[derive(Clone)]
pub struct Client {
    base_url: String,
    agent: ureq::Agent,
}

enum Body {
    Empty,
    Json(Value),
    Raw { content_type: String, bytes: Vec<u8> },
}

/// `encodeURIComponent`.
pub fn encode_component(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    for byte in text.bytes() {
        match byte {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' | b'.' | b'!' | b'~' | b'*' | b'\'' | b'(' | b')' => {
                out.push(byte as char)
            }
            _ => out.push_str(&format!("%{byte:02X}")),
        }
    }
    out
}

fn settings_json(settings: &ProjectSettings) -> Value {
    json!({
        "tone": settings.tone,
        "writing_style": settings.writing_style,
        "academic_level": settings.academic_level,
        "language": settings.language,
        "essay_type": settings.essay_type,
        "additional_instructions": settings.additional_instructions,
    })
}

fn array<'a>(value: &'a Value, what: &str) -> Result<&'a Vec<Value>> {
    value.as_array().ok_or_else(|| ApiError::Invalid(format!("Backend returned an invalid {what} list.")))
}

impl Client {
    /// The base URL comes from `COWRITER_API_BASE_URL`, like the web app's
    /// `VITE_API_BASE_URL`.
    pub fn from_env() -> Self {
        let base = std::env::var("COWRITER_API_BASE_URL")
            .ok()
            .filter(|url| !url.trim().is_empty())
            .unwrap_or_else(|| DEFAULT_BASE_URL.to_owned());
        Self::new(base)
    }

    pub fn new(base_url: impl Into<String>) -> Self {
        let config = ureq::Agent::config_builder()
            .http_status_as_error(false)
            .timeout_connect(Some(Duration::from_secs(5)))
            .build();
        Self { base_url: base_url.into().trim_end_matches('/').to_owned(), agent: ureq::Agent::new_with_config(config) }
    }

    pub fn base_url(&self) -> &str {
        &self.base_url
    }

    fn send(&self, method: Method, path: &str, body: Body) -> Result<Response<ureq::Body>> {
        let uri = format!("{}{}", self.base_url, path);
        let builder = Request::builder().method(method).uri(uri);
        let request = match body {
            Body::Empty => builder.body(Vec::new()),
            Body::Json(value) => builder
                .header("Content-Type", "application/json")
                .body(serde_json::to_vec(&value).expect("JSON values serialize")),
            Body::Raw { content_type, bytes } => builder.header("Content-Type", content_type).body(bytes),
        }
        .map_err(|error| ApiError::Invalid(error.to_string()))?;

        let mut response = self.agent.run(request).map_err(|error| match error {
            ureq::Error::StatusCode(status) => {
                ApiError::Http { status, message: format!("Backend request failed with status {status}."), body: None }
            }
            _ => ApiError::Unreachable,
        })?;

        let status = response.status().as_u16();
        if !(200..300).contains(&status) {
            let body: Option<Value> = response
                .body_mut()
                .with_config()
                .limit(BODY_LIMIT)
                .read_to_string()
                .ok()
                .and_then(|text| serde_json::from_str(&text).ok());
            let message = body
                .as_ref()
                .and_then(|body| body.get("error"))
                .and_then(Value::as_str)
                .map(str::to_owned)
                .unwrap_or_else(|| format!("Backend request failed with status {status}."));
            return Err(ApiError::Http { status, message, body });
        }
        Ok(response)
    }

    fn json(&self, method: Method, path: &str, body: Body) -> Result<Value> {
        let mut response = self.send(method, path, body)?;
        let text =
            response.body_mut().with_config().limit(BODY_LIMIT).read_to_string().map_err(|_| ApiError::Unreachable)?;
        serde_json::from_str(&text).map_err(|_| ApiError::Invalid("Backend returned invalid JSON.".into()))
    }

    fn get(&self, path: &str) -> Result<Value> {
        self.json(Method::GET, path, Body::Empty)
    }

    fn discard(&self, method: Method, path: &str, body: Body) -> Result<()> {
        let mut response = self.send(method, path, body)?;
        // Drain so the connection can be reused.
        let _ = std::io::copy(&mut response.body_mut().as_reader(), &mut std::io::sink());
        Ok(())
    }

    fn project_path(project_id: &str) -> String {
        format!("/api/projects/{}", encode_component(project_id))
    }

    fn document_path(project_id: &str, document_id: i64) -> String {
        format!("{}/documents/{document_id}", Self::project_path(project_id))
    }

    // Projects

    pub fn list_projects(&self) -> Result<Vec<Project>> {
        let value = self.get("/api/projects")?;
        array(&value, "project")?.iter().map(normalize::project).collect()
    }

    pub fn create_project(&self, input: &CreateProjectInput) -> Result<Project> {
        let body = json!({
            "name": input.name,
            "description": input.settings.as_ref().map(settings_json),
            "path": input.path,
        });
        normalize::project(&self.json(Method::POST, "/api/projects", Body::Json(body))?)
    }

    pub fn open_project(&self, project_id: &str) -> Result<()> {
        self.discard(Method::POST, &format!("{}/open", Self::project_path(project_id)), Body::Empty)
    }

    pub fn save_draft(&self, project_id: &str, draft: Option<&Value>) -> Result<()> {
        self.discard(
            Method::PUT,
            &format!("{}/draft", Self::project_path(project_id)),
            Body::Json(json!({ "draft": draft })),
        )
    }

    pub fn update_project(&self, project_id: &str, update: &ProjectUpdate) -> Result<Project> {
        let mut body = serde_json::Map::new();
        if let Some(title) = &update.title {
            body.insert("name".into(), json!(title));
        }
        if let Some(settings) = &update.settings {
            body.insert("description".into(), settings_json(settings));
        }
        if let Some(overrides) = &update.prompt_overrides {
            body.insert("prompt_overrides".into(), json!(overrides));
        }
        if let Some(path) = &update.path {
            body.insert("path".into(), json!(path));
        }
        normalize::project(&self.json(Method::PUT, &Self::project_path(project_id), Body::Json(Value::Object(body)))?)
    }

    pub fn suggest_project_settings(&self, input: &SuggestSettingsRequest) -> Result<ProjectSettingsSuggestion> {
        let body = json!({
            "connection_id": input.connection_id,
            "provider": input.provider,
            "model": input.model,
            "brief": input.brief,
            "path": input.path,
        });
        normalize::settings_suggestion(&self.json(Method::POST, "/api/projects/suggest-settings", Body::Json(body))?)
    }

    pub fn proofread(&self, input: &ProofreadRequest) -> Result<ProofreadResult> {
        let body = json!({
            "connection_id": input.connection_id,
            "provider": input.provider,
            "model": input.model,
            "text": input.text,
        });
        let path = format!("{}/proofread", Self::project_path(&input.project_id));
        normalize::proofread_result(&self.json(Method::POST, &path, Body::Json(body))?)
    }

    /// Checks the draft's claims against the project's sources (same request as a review).
    pub fn corroborate(&self, input: &ProofreadRequest) -> Result<CorroborationResult> {
        let body = json!({
            "connection_id": input.connection_id,
            "provider": input.provider,
            "model": input.model,
            "text": input.text,
        });
        let path = format!("{}/corroborate", Self::project_path(&input.project_id));
        normalize::corroboration_result(&self.json(Method::POST, &path, Body::Json(body))?)
    }

    // Citations

    pub fn list_citations(&self, project_id: &str) -> Result<Vec<Citation>> {
        normalize::citations(&self.get(&format!("{}/citations", Self::project_path(project_id)))?)
    }

    pub fn create_citation(&self, project_id: &str, input: &NewCitation) -> Result<Citation> {
        let body = json!({
            "document_id": input.document_id,
            "claim": input.claim,
            "passage": input.passage,
            "chunk_id": input.chunk_id,
            "page": input.page,
        });
        let path = format!("{}/citations", Self::project_path(project_id));
        normalize::citation(&self.json(Method::POST, &path, Body::Json(body))?)
    }

    pub fn delete_citation(&self, project_id: &str, citation_id: i64) -> Result<()> {
        self.discard(
            Method::DELETE,
            &format!("{}/citations/{citation_id}", Self::project_path(project_id)),
            Body::Empty,
        )
    }

    pub fn import_essay_citations(&self, project_id: &str) -> Result<CitationImport> {
        let path = format!("{}/citations/import-essay", Self::project_path(project_id));
        normalize::citation_import(&self.json(Method::POST, &path, Body::Empty)?)
    }

    // Conversation

    pub fn delete_chat(&self, project_id: &str) -> Result<()> {
        self.discard(Method::DELETE, &format!("{}/conversation", Self::project_path(project_id)), Body::Empty)
    }

    pub fn conversation_stats(&self, project_id: &str) -> Result<ConversationStats> {
        normalize::conversation_stats(&self.get(&format!("{}/conversation/stats", Self::project_path(project_id)))?)
    }

    pub fn list_prompt_sections(&self) -> Result<Vec<PromptSection>> {
        let value = self.get("/api/chat/prompt-sections")?;
        array(&value, "prompt section")?.iter().map(normalize::prompt_section).collect()
    }

    /// Posts a chat message and calls `on_event` for each streamed event
    /// until `done`. Checks `cancel` between lines.
    pub fn stream_chat(
        &self,
        input: &ChatRequest,
        cancel: &Cancel,
        mut on_event: impl FnMut(ChatStreamEvent),
    ) -> Result<()> {
        let project_id: Value =
            input.project_id.parse::<i64>().map(Value::from).unwrap_or_else(|_| Value::from(input.project_id.clone()));
        let history: Vec<Value> = input
            .history
            .iter()
            .map(|message| {
                json!({
                    "role": match message.role { Role::User => "user", Role::Assistant => "assistant" },
                    "content": message.content,
                })
            })
            .collect();
        let body = json!({
            "project_id": project_id,
            "connection_id": input.connection_id,
            "provider": input.provider,
            "model": input.model,
            "message": input.message,
            "title": input.project_title,
            "description": input.project_description,
            "system_prompt": input.system_prompt,
            "history": history,
        });
        let response = self.send(Method::POST, "/api/chat", Body::Json(body))?;
        read_chat_stream(response.into_body().into_reader(), cancel, &mut on_event)
    }

    // Documents

    pub fn list_documents(&self, project_id: &str) -> Result<Vec<ProjectDocument>> {
        let value = self.get(&format!("{}/documents", Self::project_path(project_id)))?;
        array(&value, "document")?.iter().map(normalize::document).collect()
    }

    pub fn upload_document(&self, project_id: &str, filename: &str, bytes: &[u8]) -> Result<ProjectDocument> {
        let boundary = multipart::boundary_for(bytes);
        let (content_type, body) = multipart::file_body(filename, bytes, &boundary);
        let path = format!("{}/documents", Self::project_path(project_id));
        match self.json(Method::POST, &path, Body::Raw { content_type, bytes: body }) {
            Ok(value) => normalize::document(&value),
            Err(ApiError::Http { status: 409, message, body }) => {
                let existing = body
                    .as_ref()
                    .and_then(|body| body.get("document"))
                    .map(normalize::document)
                    .transpose()?
                    .map(Box::new);
                Err(ApiError::Duplicate { message, existing })
            }
            Err(error) => Err(error),
        }
    }

    pub fn reindex_document(&self, project_id: &str, document_id: i64) -> Result<ProjectDocument> {
        let path = format!("{}/reindex", Self::document_path(project_id, document_id));
        normalize::document(&self.json(Method::POST, &path, Body::Empty)?)
    }

    pub fn delete_document(&self, project_id: &str, document_id: i64) -> Result<()> {
        self.discard(Method::DELETE, &Self::document_path(project_id, document_id), Body::Empty)
    }

    pub fn update_document_details(
        &self,
        project_id: &str,
        document_id: i64,
        details: &DocumentDetailsInput,
    ) -> Result<ProjectDocument> {
        let mut body = serde_json::Map::new();
        if let Some(title) = &details.title {
            body.insert("title".into(), json!(title));
        }
        if let Some(authors) = &details.authors {
            body.insert("authors".into(), json!(authors));
        }
        if let Some(year) = &details.year {
            body.insert("year".into(), json!(year));
        }
        if let Some(language) = &details.language {
            body.insert("language".into(), json!(language));
        }
        let path = format!("{}/details", Self::document_path(project_id, document_id));
        normalize::document(&self.json(Method::PUT, &path, Body::Json(Value::Object(body)))?)
    }

    pub fn document_pages(&self, project_id: &str, document_id: i64) -> Result<Vec<DocumentPage>> {
        normalize::pages(&self.get(&format!("{}/pages", Self::document_path(project_id, document_id)))?)
    }

    pub fn search_document(&self, project_id: &str, document_id: i64, query: &str) -> Result<Vec<DocumentSearchHit>> {
        let path = format!("{}/search?q={}", Self::document_path(project_id, document_id), encode_component(query));
        normalize::search_hits(&self.get(&path)?)
    }

    /// Asks the backend to open the original file with the system app.
    pub fn open_document(&self, project_id: &str, document_id: i64) -> Result<()> {
        self.discard(Method::POST, &format!("{}/open", Self::document_path(project_id, document_id)), Body::Empty)
    }

    pub fn document_embedding(&self, project_id: &str) -> Result<DocumentEmbeddingStatus> {
        normalize::embedding_status(&self.get(&format!("{}/documents/embedding", Self::project_path(project_id)))?)
    }

    /// `None` turns semantic search off.
    pub fn set_document_embedding(
        &self,
        project_id: &str,
        choice: Option<(i64, &str)>,
    ) -> Result<DocumentEmbeddingStatus> {
        let body = match choice {
            Some((connection_id, model)) => json!({ "connection_id": connection_id, "model": model }),
            None => json!({ "connection_id": null }),
        };
        let path = format!("{}/documents/embedding", Self::project_path(project_id));
        normalize::embedding_status(&self.json(Method::PUT, &path, Body::Json(body))?)
    }

    // Memories

    pub fn list_memories(&self, project_id: &str) -> Result<Vec<Memory>> {
        let value = self.get(&format!("{}/memories", Self::project_path(project_id)))?;
        array(&value, "memory")?.iter().map(normalize::memory).collect()
    }

    pub fn create_memory(&self, project_id: &str, topic: &str, content: &str, hidden: bool) -> Result<Memory> {
        let body = json!({ "topic": topic, "content": content, "hidden": hidden });
        let path = format!("{}/memories", Self::project_path(project_id));
        normalize::memory(&self.json(Method::POST, &path, Body::Json(body))?)
    }

    pub fn update_memory(&self, project_id: &str, memory_id: i64, changes: &MemoryChanges) -> Result<Memory> {
        let mut body = serde_json::Map::new();
        if let Some(topic) = &changes.topic {
            body.insert("topic".into(), json!(topic));
        }
        if let Some(content) = &changes.content {
            body.insert("content".into(), json!(content));
        }
        if let Some(hidden) = changes.hidden {
            body.insert("hidden".into(), json!(hidden));
        }
        let path = format!("{}/memories/{memory_id}", Self::project_path(project_id));
        normalize::memory(&self.json(Method::PUT, &path, Body::Json(Value::Object(body)))?)
    }

    pub fn delete_memory(&self, project_id: &str, memory_id: i64) -> Result<()> {
        self.discard(Method::DELETE, &format!("{}/memories/{memory_id}", Self::project_path(project_id)), Body::Empty)
    }

    // Providers

    pub fn list_providers(&self) -> Result<Vec<SupportedProvider>> {
        let value = self.get("/api/providers/")?;
        array(&value, "provider")?.iter().map(normalize::provider).collect()
    }

    pub fn list_provider_connections(&self) -> Result<Vec<ProviderConnection>> {
        let value = self.get("/api/provider-connections/")?;
        array(&value, "provider connection")?.iter().map(normalize::provider_connection).collect()
    }

    pub fn list_models(&self, connection_id: i64) -> Result<Vec<ProviderModel>> {
        normalize::model_list(&self.get(&format!("/api/provider-connections/{connection_id}/models"))?)
    }

    pub fn list_embedding_models(&self, connection_id: i64) -> Result<Vec<ProviderModel>> {
        normalize::model_list(&self.get(&format!("/api/provider-connections/{connection_id}/embedding-models"))?)
    }

    pub fn delete_provider_connection(&self, connection_id: i64) -> Result<()> {
        self.discard(Method::DELETE, &format!("/api/provider-connections/{connection_id}"), Body::Empty)
    }

    pub fn connect_provider(&self, input: &ConnectProviderInput) -> Result<ConnectResult> {
        let body = json!({
            "auth_method": input.auth_method.wire(),
            "api_key": input.api_key,
            "account_label": input.account_label,
            "server_url": input.server_url,
        });
        let path = format!("/api/providers/{}/connect", encode_component(&input.provider_id));
        normalize::connect_result(&self.json(Method::POST, &path, Body::Json(body))?)
    }

    pub fn oauth_connection_status(&self, provider_id: &str, attempt_id: &str) -> Result<OAuthConnectionStatus> {
        let path =
            format!("/api/providers/{}/oauth/status/{}", encode_component(provider_id), encode_component(attempt_id));
        normalize::oauth_status(&self.get(&path)?)
    }
}

/// Reads NDJSON events until `done`, like the web app's `streamChat`: stops
/// at `done` even if more follows, and fails if the stream ends without it.
pub(crate) fn read_chat_stream(
    reader: impl Read,
    cancel: &Cancel,
    on_event: &mut impl FnMut(ChatStreamEvent),
) -> Result<()> {
    let mut reader = BufReader::new(reader);
    let mut line = Vec::new();
    loop {
        if cancel.is_cancelled() {
            return Err(ApiError::Cancelled);
        }
        line.clear();
        let read = reader
            .read_until(b'\n', &mut line)
            .map_err(|_| if cancel.is_cancelled() { ApiError::Cancelled } else { ApiError::Unreachable })?;
        if read == 0 {
            return Err(ApiError::Stream("Backend chat stream ended unexpectedly.".into()));
        }
        let text = String::from_utf8_lossy(&line);
        if let Some(event) = normalize::stream_line(&text)? {
            let done = event == ChatStreamEvent::Done;
            on_event(event);
            if done {
                return Ok(());
            }
        }
    }
}
