#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace cowriter {

struct ProjectSettings {
    std::string tone;
    std::string writing_style;
    std::string academic_level;
    std::string language;
    std::string essay_type;
    std::string additional_instructions;

    bool operator==(const ProjectSettings&) const = default;
};

enum class Role { User, Assistant };

enum class MessageStatus { Streaming, Complete, Stopped, Error };

struct Message {
    std::string id;
    Role role = Role::User;
    std::string content;
    std::string created_at;
    MessageStatus status = MessageStatus::Complete;

    bool operator==(const Message&) const = default;
};

enum class ToolCallStatus { Pending, Running, Completed, Failed };

struct ToolCall {
    std::string id;
    std::optional<std::string> provider_call_id;
    std::string tool_name;
    nlohmann::json input = nlohmann::json::object();
    nlohmann::json output = nullptr;
    ToolCallStatus status = ToolCallStatus::Pending;
    std::optional<std::string> error;
    std::string called_at;
    std::optional<std::string> finished_at;
    std::optional<std::string> provider;
    std::optional<std::string> model;

    bool operator==(const ToolCall&) const = default;
};

using ConversationItem = std::variant<Message, ToolCall>;

inline const std::string& conversation_item_id(const ConversationItem& item) {
    if (std::holds_alternative<Message>(item)) {
        return std::get<Message>(item).id;
    }
    return std::get<ToolCall>(item).id;
}

inline const std::string& conversation_item_time(const ConversationItem& item) {
    if (std::holds_alternative<Message>(item)) {
        return std::get<Message>(item).created_at;
    }
    return std::get<ToolCall>(item).called_at;
}

struct Project {
    std::string id;
    std::string title;
    std::optional<std::string> path;
    bool path_missing = false;
    std::optional<std::string> writing_context;
    std::optional<ProjectSettings> settings;
    std::map<std::string, std::string> prompt_overrides;
    std::optional<nlohmann::json> draft;
    std::string created_at;
    std::string updated_at;
    std::vector<ConversationItem> conversation_items;

    bool operator==(const Project&) const = default;
};

struct PromptSection {
    std::string key;
    std::string label;
    std::string description;
    std::string default_text;
    std::vector<std::string> tools;

    bool operator==(const PromptSection&) const = default;
};

struct CreateProjectInput {
    std::string name;
    std::optional<ProjectSettings> settings;
    std::optional<std::string> path;
};

struct ProjectUpdate {
    std::optional<std::string> title;
    std::optional<ProjectSettings> settings;
    std::optional<std::map<std::string, std::string>> prompt_overrides;
    std::optional<std::string> path;
};

struct ModelUsage {
    std::string provider;
    std::string model;
    std::optional<std::uint64_t> prompt_tokens;
    std::optional<std::uint64_t> completion_tokens;

    bool operator==(const ModelUsage&) const = default;
};

struct ModelStats {
    std::optional<std::string> provider;
    std::optional<std::string> model;
    std::uint64_t calls = 0;
    std::uint64_t prompt_tokens = 0;
    std::uint64_t completion_tokens = 0;
    std::uint64_t total_tokens = 0;
    std::map<std::string, std::uint64_t> tools;

    bool operator==(const ModelStats&) const = default;
};

struct ConversationStats {
    std::uint64_t total_tokens = 0;
    std::uint64_t prompt_tokens = 0;
    std::uint64_t completion_tokens = 0;
    std::vector<ModelStats> models;
    std::map<std::string, std::uint64_t> tools;
    std::uint64_t untracked_replies = 0;

    bool operator==(const ConversationStats&) const = default;
};

enum class DocumentIndexStatus { Pending, Extracting, Ready, Failed };
enum class DetailsSource { File, User };

struct ProjectDocument {
    std::int64_t id = 0;
    std::string filename;
    std::string extension;
    std::string content_type;
    std::int64_t size_bytes = 0;
    std::string created_at;
    DocumentIndexStatus index_status = DocumentIndexStatus::Pending;
    std::optional<std::string> index_error;
    std::optional<std::string> extraction;
    std::int64_t pages_done = 0;
    std::optional<std::int64_t> page_count;
    std::optional<std::string> title;
    std::vector<std::string> authors;
    std::optional<std::int64_t> year;
    std::optional<std::string> language;
    std::optional<DetailsSource> details_source;

    bool operator==(const ProjectDocument&) const = default;
};

struct DocumentPage {
    std::int64_t number = 0;
    std::string text;
};

struct DocumentSearchHit {
    std::string kind;
    std::string pages;
    std::int64_t first_page = 1;
    std::string text;
    std::int64_t offset = 0;
};

enum class EmbeddingState { Off, Embedding, Ready, Failed };

struct DocumentEmbeddingStatus {
    EmbeddingState state = EmbeddingState::Off;
    std::optional<std::int64_t> connection_id;
    std::optional<std::string> model;
    std::int64_t embedded = 0;
    std::int64_t total = 0;
    std::optional<std::string> error;
};

struct Memory {
    std::int64_t id = 0;
    std::string topic;
    std::string content;
    bool hidden = false;
    std::string created_at;
    std::string updated_at;

    bool operator==(const Memory&) const = default;
};

struct MemoryChanges {
    std::optional<std::string> topic;
    std::optional<std::string> content;
    std::optional<bool> hidden;
};

struct DocumentDetailsInput {
    std::optional<std::string> title;
    std::optional<std::vector<std::string>> authors;
    std::optional<std::optional<std::int64_t>> year;
    std::optional<std::optional<std::string>> language;
};

struct SuggestedSettings {
    std::optional<std::string> tone;
    std::optional<std::string> writing_style;
    std::optional<std::string> academic_level;
    std::optional<std::string> language;
    std::optional<std::string> essay_type;

    bool operator==(const SuggestedSettings&) const = default;
};

struct ProjectSettingsSuggestion {
    std::optional<std::string> title;
    SuggestedSettings settings;
    std::optional<std::string> essay_file;

    bool operator==(const ProjectSettingsSuggestion&) const = default;
};

struct SuggestSettingsRequest {
    std::int64_t connection_id = 0;
    std::string provider;
    std::string model;
    std::optional<std::string> brief;
    std::optional<std::string> path;
};

enum class IssueType { Spelling, Grammar, Claim, Style, Source };
enum class Verdict { Supports, Contradicts };

struct IssueSource {
    Verdict verdict = Verdict::Supports;
    std::int64_t document_id = 0;
    std::string filename;
    std::optional<std::int64_t> chunk_id;
    std::optional<std::int64_t> page;
    std::string passage;
    std::optional<std::int64_t> number;
    std::optional<std::string> cite_key;

    bool operator==(const IssueSource&) const = default;
};

struct ProofreadIssue {
    std::string id;
    IssueType kind = IssueType::Style;
    std::size_t start = 0;
    std::size_t end = 0;
    std::string quote;
    std::string explanation;
    std::optional<std::string> suggestion;
    std::optional<IssueSource> source;

    bool operator==(const ProofreadIssue&) const = default;
};

struct ProofreadTopic {
    bool on_topic = true;
    std::string explanation;

    bool operator==(const ProofreadTopic&) const = default;
};

struct ProofreadResult {
    std::vector<ProofreadIssue> issues;
    std::optional<ProofreadTopic> topic;
    std::optional<std::string> essay_file;
    bool essay_truncated = false;

    bool operator==(const ProofreadResult&) const = default;
};

struct ProofreadRequest {
    std::string project_id;
    std::int64_t connection_id = 0;
    std::string provider;
    std::string model;
    std::string text;
};

enum class CitationOrigin { Draft, Essay };

struct Citation {
    std::int64_t id = 0;
    std::int64_t document_id = 0;
    std::int64_t number = 0;
    std::string claim;
    std::optional<std::string> passage;
    std::optional<std::int64_t> page;
    CitationOrigin origin = CitationOrigin::Draft;
    std::optional<std::string> cite_key;
    std::optional<std::string> bib_file;
    bool bib_registered = false;

    bool operator==(const Citation&) const = default;
};

struct NewCitationInput {
    std::int64_t document_id = 0;
    std::string claim;
    std::optional<std::string> passage;
    std::optional<std::int64_t> chunk_id;
    std::optional<std::int64_t> page;
};

struct UnmatchedCite {
    std::string key;
    std::optional<std::string> title;
    bool in_bibliography = false;

    bool operator==(const UnmatchedCite&) const = default;
};

struct CitationImportResult {
    std::string essay_file;
    std::size_t imported = 0;
    std::size_t already_imported = 0;
    std::vector<UnmatchedCite> unmatched;

    bool operator==(const CitationImportResult&) const = default;
};

struct CorroborationResult {
    std::vector<ProofreadIssue> issues;
    std::size_t claims_checked = 0;
    std::optional<std::string> note;

    bool operator==(const CorroborationResult&) const = default;
};

struct HistoryMessage {
    Role role = Role::User;
    std::string content;
};

struct ChatRequest {
    std::string project_id;
    std::int64_t connection_id = 0;
    std::string provider;
    std::string model;
    std::string message;
    std::optional<std::string> project_title;
    std::optional<std::string> project_description;
    std::optional<std::string> system_prompt;
    std::vector<HistoryMessage> history;
};

struct AssistantStartEvent {
    std::string message_id;
    std::string created_at;
    bool operator==(const AssistantStartEvent&) const = default;
};

struct AssistantDeltaEvent {
    std::string message_id;
    std::string content;
    bool operator==(const AssistantDeltaEvent&) const = default;
};

struct AssistantEndEvent {
    std::string message_id;
    std::string finished_at;
    bool operator==(const AssistantEndEvent&) const = default;
};

struct ToolCallEvent {
    ToolCall tool_call;
    bool operator==(const ToolCallEvent&) const = default;
};

struct UsageEvent {
    ModelUsage usage;
    bool operator==(const UsageEvent&) const = default;
};

struct StreamErrorEvent {
    std::string error;
    bool operator==(const StreamErrorEvent&) const = default;
};

struct StreamDoneEvent {
    bool operator==(const StreamDoneEvent&) const = default;
};

using ChatStreamEvent = std::variant<
    AssistantStartEvent,
    AssistantDeltaEvent,
    AssistantEndEvent,
    ToolCallEvent,
    UsageEvent,
    StreamErrorEvent,
    StreamDoneEvent>;

// ── Providers ──────────────────────────────────────────────────────────────

enum class ConnectionStatus { Disconnected, Connecting, Connected, Error };

struct ProviderConnection {
    std::int64_t id = 0;
    std::string provider_id;
    std::string auth_type;
    std::string account_label;
    std::optional<std::string> endpoint_url;
    std::optional<std::string> created_at;
    std::optional<std::string> updated_at;
    ConnectionStatus status = ConnectionStatus::Connected;

    bool operator==(const ProviderConnection&) const = default;
};

struct SupportedProvider {
    std::string id;
    std::string name;
    std::optional<std::string> description;
    std::vector<std::string> auth_methods;
    bool chat_supported = true;

    bool operator==(const SupportedProvider&) const = default;
};

struct ProviderModel {
    std::string id;
    std::optional<std::string> name;
    std::string provider_id;
    std::optional<std::vector<std::string>> capabilities;
    std::optional<std::string> parameter_size;

    bool can_use_tools() const {
        if (!capabilities.has_value()) {
            return true;
        }
        for (const auto& cap : *capabilities) {
            if (cap == "tools") return true;
        }
        return false;
    }

    bool operator==(const ProviderModel&) const = default;
};

enum class ConnectableAuthMethod { ApiKey, OAuth, Local };

inline const char* auth_method_wire(ConnectableAuthMethod method) {
    switch (method) {
        case ConnectableAuthMethod::ApiKey: return "api_key";
        case ConnectableAuthMethod::OAuth: return "oauth";
        case ConnectableAuthMethod::Local: return "local";
    }
    return "api_key";
}

struct ConnectProviderInput {
    std::string provider_id;
    ConnectableAuthMethod auth_method = ConnectableAuthMethod::ApiKey;
    std::optional<std::string> api_key;
    std::optional<std::string> account_label;
    std::optional<std::string> server_url;
};

struct ProviderAuthorization {
    std::string provider_id;
    std::string attempt_id;
    std::string authorization_url;
};

struct ConnectResult {
    std::optional<ProviderConnection> connected;
    std::optional<ProviderAuthorization> authorize;
};

enum class OAuthState { Connecting, Connected, Error };

struct OAuthConnectionStatus {
    std::string provider_id;
    OAuthState status = OAuthState::Connecting;
    std::optional<std::string> error;
};

// ── Result wrapper ─────────────────────────────────────────────────────────

struct ApiError {
    int status_code = 0;  // 0 indicates network/transport failure
    std::string message;
    bool is_unreachable() const { return status_code == 0; }
};

template <typename T>
struct ApiResult {
    std::optional<T> value;
    std::optional<ApiError> error;

    bool ok() const { return value.has_value() && !error.has_value(); }

    static ApiResult<T> success(T v) { return ApiResult<T>{std::move(v), std::nullopt}; }
    static ApiResult<T> failure(int code, std::string msg) {
        return ApiResult<T>{std::nullopt, ApiError{code, std::move(msg)}};
    }
};

struct EmptyResult {
    std::optional<ApiError> error;
    bool ok() const { return !error.has_value(); }
    static EmptyResult success() { return EmptyResult{std::nullopt}; }
    static EmptyResult failure(int code, std::string msg) {
        return EmptyResult{ApiError{code, std::move(msg)}};
    }
};

}  // namespace cowriter
