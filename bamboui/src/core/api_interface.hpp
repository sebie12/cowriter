#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/types.hpp"

namespace cowriter {

// Abstract boundary for all Cowriter backend HTTP operations.
// Controllers depend on IApiClient so they can be unit-tested with FakeApiClient.
class IApiClient {
public:
    virtual ~IApiClient() = default;

    virtual const std::string& base_url() const = 0;

    // Projects
    virtual ApiResult<std::vector<Project>> list_projects() const = 0;
    virtual ApiResult<Project> create_project(const CreateProjectInput& input) const = 0;
    virtual ApiResult<Project> update_project(
        const std::string& project_id, const ProjectUpdate& update) const = 0;
    virtual EmptyResult delete_project(const std::string& project_id) const = 0;
    virtual EmptyResult mark_project_opened(const std::string& project_id) const = 0;
    virtual EmptyResult delete_conversation(const std::string& project_id) const = 0;
    virtual ApiResult<ConversationStats> get_conversation_stats(
        const std::string& project_id) const = 0;
    virtual ApiResult<ProjectSettingsSuggestion> suggest_project_settings(
        const SuggestSettingsRequest& request) const = 0;

    // Chat
    virtual EmptyResult stream_chat(
        const ChatRequest& request,
        const std::function<void(const ChatStreamEvent&)>& on_event,
        const std::atomic<bool>* cancel_flag = nullptr) const = 0;
    virtual ApiResult<std::vector<PromptSection>> list_prompt_sections() const = 0;

    // Documents
    virtual ApiResult<std::vector<ProjectDocument>> list_documents(
        const std::string& project_id) const = 0;
    virtual ApiResult<ProjectDocument> upload_document(
        const std::string& project_id, const std::string& file_path) const = 0;
    virtual EmptyResult delete_document(
        const std::string& project_id, std::int64_t document_id) const = 0;
    virtual ApiResult<ProjectDocument> update_document_details(
        const std::string& project_id,
        std::int64_t document_id,
        const DocumentDetailsInput& details) const = 0;
    virtual EmptyResult open_document(
        const std::string& project_id, std::int64_t document_id) const = 0;
    virtual ApiResult<ProjectDocument> reindex_document(
        const std::string& project_id, std::int64_t document_id) const = 0;
    virtual ApiResult<std::vector<DocumentPage>> list_document_pages(
        const std::string& project_id, std::int64_t document_id) const = 0;
    virtual ApiResult<std::vector<DocumentSearchHit>> search_document(
        const std::string& project_id,
        std::int64_t document_id,
        const std::string& query) const = 0;
    virtual ApiResult<DocumentEmbeddingStatus> get_document_embedding_status(
        const std::string& project_id) const = 0;
    virtual ApiResult<DocumentEmbeddingStatus> set_embedding_model(
        const std::string& project_id,
        std::optional<std::int64_t> connection_id,
        const std::optional<std::string>& model_id = std::nullopt) const = 0;

    // Memories
    virtual ApiResult<std::vector<Memory>> list_memories(
        const std::string& project_id) const = 0;
    virtual ApiResult<Memory> create_memory(
        const std::string& project_id,
        const std::string& topic,
        const std::string& content,
        bool hidden = false) const = 0;
    virtual ApiResult<Memory> update_memory(
        const std::string& project_id,
        std::int64_t memory_id,
        const MemoryChanges& changes) const = 0;
    virtual EmptyResult delete_memory(
        const std::string& project_id, std::int64_t memory_id) const = 0;

    // Work / Draft & Proofread
    virtual ApiResult<std::string> save_draft(
        const std::string& project_id, const std::optional<nlohmann::json>& draft) const = 0;
    virtual ApiResult<ProofreadResult> proofread_draft(
        const ProofreadRequest& request) const = 0;

    // Citations & corroboration
    virtual ApiResult<std::vector<Citation>> list_citations(
        const std::string& project_id) const = 0;
    virtual ApiResult<Citation> create_citation(
        const std::string& project_id, const NewCitationInput& input) const = 0;
    virtual EmptyResult delete_citation(
        const std::string& project_id, std::int64_t citation_id) const = 0;
    virtual ApiResult<CitationImportResult> import_essay_citations(
        const std::string& project_id) const = 0;
    virtual ApiResult<CorroborationResult> corroborate_draft(
        const ProofreadRequest& request) const = 0;

    // Providers & models
    virtual ApiResult<std::vector<SupportedProvider>> list_supported_providers() const = 0;
    virtual ApiResult<std::vector<ProviderConnection>> list_connections() const = 0;
    virtual ApiResult<std::vector<ProviderModel>> list_models(
        std::int64_t connection_id) const = 0;
    virtual ApiResult<ConnectResult> connect_provider(
        const ConnectProviderInput& input) const = 0;
    virtual EmptyResult disconnect_provider(std::int64_t connection_id) const = 0;
    virtual ApiResult<OAuthConnectionStatus> poll_oauth_status(
        const std::string& provider_id, const std::string& attempt_id) const = 0;
};

}  // namespace cowriter
