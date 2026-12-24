//! Frontend domain types: the backend's wire records after normalization
//! (ports of `frontend/src/types/index.ts` and `types/providers.ts`).

use std::collections::BTreeMap;

use serde_json::Value;

/// The project's writing settings. Values are the backend-validated option
/// labels (e.g. "Academic"), kept as strings.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ProjectSettings {
    pub tone: String,
    pub writing_style: String,
    pub academic_level: String,
    pub language: String,
    pub essay_type: String,
    pub additional_instructions: String,
}

#[derive(Clone, Debug, PartialEq)]
pub struct Project {
    pub id: String,
    pub title: String,
    pub path: Option<String>,
    pub path_missing: bool,
    /// The rendered prose of the settings (`description` on the wire).
    pub writing_context: Option<String>,
    pub settings: Option<ProjectSettings>,
    pub prompt_overrides: BTreeMap<String, String>,
    /// ProseMirror JSON (`{"type": "doc", ...}`), stored as-is by the backend.
    pub draft: Option<Value>,
    pub created_at: String,
    pub updated_at: String,
    pub conversation_items: Vec<ConversationItem>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Role {
    User,
    Assistant,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MessageStatus {
    Streaming,
    Complete,
    Stopped,
    Error,
}

#[derive(Clone, Debug, PartialEq)]
pub struct Message {
    pub id: String,
    pub role: Role,
    pub content: String,
    pub created_at: String,
    pub status: MessageStatus,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ToolCallStatus {
    Pending,
    Running,
    Completed,
    Failed,
}

#[derive(Clone, Debug, PartialEq)]
pub struct ToolCall {
    /// `tool-call-<backend id>`.
    pub id: String,
    pub provider_call_id: Option<String>,
    pub tool_name: String,
    pub input: Value,
    pub output: Value,
    pub status: ToolCallStatus,
    pub error: Option<String>,
    pub called_at: String,
    pub finished_at: Option<String>,
    pub provider: Option<String>,
    pub model: Option<String>,
}

#[derive(Clone, Debug, PartialEq)]
pub enum ConversationItem {
    Message(Message),
    ToolCall(Box<ToolCall>),
}

impl ConversationItem {
    pub fn time(&self) -> &str {
        match self {
            ConversationItem::Message(message) => &message.created_at,
            ConversationItem::ToolCall(call) => &call.called_at,
        }
    }

    pub fn id(&self) -> &str {
        match self {
            ConversationItem::Message(message) => &message.id,
            ConversationItem::ToolCall(call) => &call.id,
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct PromptSection {
    pub key: String,
    pub label: String,
    pub description: String,
    pub default_text: String,
    pub tools: Vec<String>,
}

/// Fields to change with `PUT /api/projects/:id`; `None` leaves a field as is.
#[derive(Clone, Debug, Default)]
pub struct ProjectUpdate {
    pub title: Option<String>,
    pub settings: Option<ProjectSettings>,
    pub prompt_overrides: Option<BTreeMap<String, String>>,
    pub path: Option<String>,
}

#[derive(Clone, Debug)]
pub struct CreateProjectInput {
    pub name: String,
    pub settings: Option<ProjectSettings>,
    pub path: Option<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ModelUsage {
    pub provider: String,
    pub model: String,
    pub prompt_tokens: Option<u64>,
    pub completion_tokens: Option<u64>,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ModelStats {
    pub provider: Option<String>,
    pub model: Option<String>,
    pub calls: u64,
    pub prompt_tokens: u64,
    pub completion_tokens: u64,
    pub total_tokens: u64,
    pub tools: BTreeMap<String, u64>,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ConversationStats {
    pub total_tokens: u64,
    pub prompt_tokens: u64,
    pub completion_tokens: u64,
    pub models: Vec<ModelStats>,
    pub tools: BTreeMap<String, u64>,
    pub untracked_replies: u64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DocumentIndexStatus {
    Pending,
    Extracting,
    Ready,
    Failed,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DetailsSource {
    File,
    User,
}

#[derive(Clone, Debug, PartialEq)]
pub struct ProjectDocument {
    pub id: i64,
    pub filename: String,
    pub extension: String,
    pub content_type: String,
    pub size_bytes: i64,
    pub created_at: String,
    pub index_status: DocumentIndexStatus,
    pub index_error: Option<String>,
    pub extraction: Option<String>,
    pub pages_done: i64,
    pub page_count: Option<i64>,
    pub title: Option<String>,
    pub authors: Vec<String>,
    pub year: Option<i64>,
    pub language: Option<String>,
    pub details_source: Option<DetailsSource>,
}

/// Edited source details (`PUT .../details`); `None` fields are left out.
#[derive(Clone, Debug, Default)]
pub struct DocumentDetailsInput {
    pub title: Option<String>,
    pub authors: Option<Vec<String>>,
    pub year: Option<Option<i64>>,
    pub language: Option<Option<String>>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DocumentPage {
    pub number: i64,
    pub text: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DocumentSearchHit {
    pub kind: String,
    pub pages: String,
    pub first_page: i64,
    pub text: String,
    pub offset: i64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EmbeddingState {
    Off,
    Embedding,
    Ready,
    Failed,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DocumentEmbeddingStatus {
    pub state: EmbeddingState,
    pub connection_id: Option<i64>,
    pub model: Option<String>,
    pub embedded: i64,
    pub total: i64,
    pub error: Option<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Memory {
    pub id: i64,
    pub topic: String,
    pub content: String,
    pub hidden: bool,
    pub created_at: String,
    pub updated_at: String,
}

#[derive(Clone, Debug, Default)]
pub struct MemoryChanges {
    pub topic: Option<String>,
    pub content: Option<String>,
    pub hidden: Option<bool>,
}

/// Settings the model suggested for a new project; each is `None` when it
/// had no suggestion.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct SuggestedSettings {
    pub tone: Option<String>,
    pub writing_style: Option<String>,
    pub academic_level: Option<String>,
    pub language: Option<String>,
    pub essay_type: Option<String>,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ProjectSettingsSuggestion {
    pub title: Option<String>,
    pub settings: SuggestedSettings,
    pub essay_file: Option<String>,
}

#[derive(Clone, Debug)]
pub struct SuggestSettingsRequest {
    pub connection_id: i64,
    pub provider: String,
    pub model: String,
    pub brief: Option<String>,
    pub path: Option<String>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum IssueType {
    Spelling,
    Grammar,
    Claim,
    Style,
    /// A claim one of the project's sources backs up ("Check sources").
    Source,
}

impl IssueType {
    pub const ALL: [IssueType; 5] = [Self::Spelling, Self::Grammar, Self::Claim, Self::Style, Self::Source];
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProofreadIssue {
    pub id: String,
    pub kind: IssueType,
    /// UTF-16 offsets into the reviewed text.
    pub start: usize,
    pub end: usize,
    pub quote: String,
    pub explanation: String,
    /// `None`: no fix offered. `Some("")`: remove the quoted text.
    pub suggestion: Option<String>,
    /// For "Check sources" findings: the passage that supports or contradicts the claim.
    pub source: Option<IssueSource>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Verdict {
    Supports,
    Contradicts,
}

/// Where a claim's source passage is, and the number it would be cited with.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct IssueSource {
    pub verdict: Verdict,
    pub document_id: i64,
    pub filename: String,
    pub chunk_id: Option<i64>,
    pub page: Option<i64>,
    pub passage: String,
    /// `[number]` for a supported claim: the source's number, or the next free one.
    pub number: Option<i64>,
    pub cite_key: Option<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CorroborationResult {
    /// As issues: `Source` for supported claims, `Claim` for contradicted ones.
    pub issues: Vec<ProofreadIssue>,
    pub claims_checked: usize,
    pub note: Option<String>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CitationOrigin {
    Draft,
    Essay,
}

/// A claim backed by one of the project's sources, cited as `[number]`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Citation {
    pub id: i64,
    pub document_id: i64,
    pub number: i64,
    pub claim: String,
    pub passage: Option<String>,
    pub page: Option<i64>,
    pub origin: CitationOrigin,
    pub cite_key: Option<String>,
    pub bib_file: Option<String>,
    pub bib_registered: bool,
}

#[derive(Clone, Debug)]
pub struct NewCitation {
    pub document_id: i64,
    pub claim: String,
    pub passage: Option<String>,
    pub chunk_id: Option<i64>,
    pub page: Option<i64>,
}

/// A `\cite` key from the essay with no uploaded source to link it to.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UnmatchedCite {
    pub key: String,
    pub title: Option<String>,
    /// The key has a `.bib` entry, but no uploaded source matches it.
    pub in_bibliography: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CitationImport {
    pub essay_file: String,
    pub imported: usize,
    pub already_imported: usize,
    pub unmatched: Vec<UnmatchedCite>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProofreadTopic {
    pub on_topic: bool,
    pub explanation: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProofreadResult {
    pub issues: Vec<ProofreadIssue>,
    pub topic: Option<ProofreadTopic>,
    pub essay_file: Option<String>,
    pub essay_truncated: bool,
}

#[derive(Clone, Debug)]
pub struct ProofreadRequest {
    pub project_id: String,
    pub connection_id: i64,
    pub provider: String,
    pub model: String,
    pub text: String,
}

#[derive(Clone, Debug)]
pub struct HistoryMessage {
    pub role: Role,
    pub content: String,
}

#[derive(Clone, Debug)]
pub struct ChatRequest {
    pub project_id: String,
    pub connection_id: i64,
    pub provider: String,
    pub model: String,
    pub message: String,
    pub project_title: Option<String>,
    pub project_description: Option<String>,
    pub system_prompt: Option<String>,
    pub history: Vec<HistoryMessage>,
}

#[derive(Clone, Debug, PartialEq)]
pub enum ChatStreamEvent {
    AssistantStart { message_id: String, created_at: String },
    AssistantDelta { message_id: String, content: String },
    AssistantEnd { message_id: String, finished_at: String },
    ToolCall(Box<ToolCall>),
    Usage(ModelUsage),
    Done,
}

// Providers

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ConnectionStatus {
    Disconnected,
    Connecting,
    Connected,
    Error,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProviderConnection {
    pub id: i64,
    pub provider_id: String,
    pub auth_type: String,
    pub account_label: String,
    pub endpoint_url: Option<String>,
    pub created_at: Option<String>,
    pub updated_at: Option<String>,
    pub status: ConnectionStatus,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SupportedProvider {
    pub id: String,
    pub name: String,
    pub description: Option<String>,
    pub auth_methods: Vec<String>,
    pub chat_supported: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProviderModel {
    pub id: String,
    pub name: Option<String>,
    pub provider_id: String,
    /// `None` when the provider didn't say; such models are assumed to use tools.
    pub capabilities: Option<Vec<String>>,
    pub parameter_size: Option<String>,
}

impl ProviderModel {
    /// Chat and proofreading need tools (`canUseTools` in the web app).
    pub fn can_use_tools(&self) -> bool {
        match &self.capabilities {
            None => true,
            Some(capabilities) => capabilities.iter().any(|capability| capability == "tools"),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ConnectableAuthMethod {
    ApiKey,
    OAuth,
    Local,
}

impl ConnectableAuthMethod {
    pub fn wire(self) -> &'static str {
        match self {
            Self::ApiKey => "api_key",
            Self::OAuth => "oauth",
            Self::Local => "local",
        }
    }
}

#[derive(Clone, Debug)]
pub struct ConnectProviderInput {
    pub provider_id: String,
    pub auth_method: ConnectableAuthMethod,
    pub api_key: Option<String>,
    pub account_label: Option<String>,
    pub server_url: Option<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ProviderAuthorization {
    pub provider_id: String,
    pub attempt_id: String,
    pub authorization_url: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ConnectResult {
    Connected(ProviderConnection),
    Authorize(ProviderAuthorization),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OAuthState {
    Connecting,
    Connected,
    Error,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct OAuthConnectionStatus {
    pub provider_id: String,
    pub status: OAuthState,
    pub error: Option<String>,
}
