#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

std::string resolve_api_base_url();

class CowriterApi final : public IApiClient {
public:
    explicit CowriterApi(std::string base_url = resolve_api_base_url());
    ~CowriterApi() override;

    const std::string& base_url() const override { return base_url_; }

    // Projects
    ApiResult<std::vector<Project>> list_projects() const override;
    ApiResult<Project> create_project(const CreateProjectInput& input) const override;
    ApiResult<Project> update_project(
        const std::string& project_id, const ProjectUpdate& update) const override;
    EmptyResult delete_project(const std::string& project_id) const override;
    EmptyResult mark_project_opened(const std::string& project_id) const override;
    EmptyResult delete_conversation(const std::string& project_id) const override;
    ApiResult<ConversationStats> get_conversation_stats(
        const std::string& project_id) const override;
    ApiResult<ProjectSettingsSuggestion> suggest_project_settings(
        const SuggestSettingsRequest& request) const override;

    // Chat NDJSON streaming & prompt sections
    EmptyResult stream_chat(
        const ChatRequest& request,
        const std::function<void(const ChatStreamEvent&)>& on_event,
        const std::atomic<bool>* cancel_flag = nullptr) const override;
    ApiResult<std::vector<PromptSection>> list_prompt_sections() const override;

    // Documents
    ApiResult<std::vector<ProjectDocument>> list_documents(
        const std::string& project_id) const override;
    ApiResult<ProjectDocument> upload_document(
        const std::string& project_id, const std::string& file_path) const override;
    EmptyResult delete_document(
        const std::string& project_id, std::int64_t document_id) const override;
    ApiResult<ProjectDocument> update_document_details(
        const std::string& project_id,
        std::int64_t document_id,
        const DocumentDetailsInput& details) const override;
    EmptyResult open_document(
        const std::string& project_id, std::int64_t document_id) const override;
    ApiResult<ProjectDocument> reindex_document(
        const std::string& project_id, std::int64_t document_id) const override;
    ApiResult<std::vector<DocumentPage>> list_document_pages(
        const std::string& project_id, std::int64_t document_id) const override;
    ApiResult<std::vector<DocumentSearchHit>> search_document(
        const std::string& project_id,
        std::int64_t document_id,
        const std::string& query) const override;
    ApiResult<DocumentEmbeddingStatus> get_document_embedding_status(
        const std::string& project_id) const override;
    ApiResult<DocumentEmbeddingStatus> set_embedding_model(
        const std::string& project_id,
        std::optional<std::int64_t> connection_id,
        const std::optional<std::string>& model_id = std::nullopt) const override;

    // Memories
    ApiResult<std::vector<Memory>> list_memories(const std::string& project_id) const override;
    ApiResult<Memory> create_memory(
        const std::string& project_id,
        const std::string& topic,
        const std::string& content,
        bool hidden = false) const override;
    ApiResult<Memory> update_memory(
        const std::string& project_id,
        std::int64_t memory_id,
        const MemoryChanges& changes) const override;
    EmptyResult delete_memory(
        const std::string& project_id, std::int64_t memory_id) const override;

    // Work / Draft & Proofread
    ApiResult<std::string> save_draft(
        const std::string& project_id, const std::optional<nlohmann::json>& draft) const override;
    ApiResult<ProofreadResult> proofread_draft(const ProofreadRequest& request) const override;

    // Citations & corroboration
    ApiResult<std::vector<Citation>> list_citations(const std::string& project_id) const override;
    ApiResult<Citation> create_citation(
        const std::string& project_id, const NewCitationInput& input) const override;
    EmptyResult delete_citation(
        const std::string& project_id, std::int64_t citation_id) const override;
    ApiResult<CitationImportResult> import_essay_citations(
        const std::string& project_id) const override;
    ApiResult<CorroborationResult> corroborate_draft(
        const ProofreadRequest& request) const override;

    // Providers & models
    ApiResult<std::vector<SupportedProvider>> list_supported_providers() const override;
    ApiResult<std::vector<ProviderConnection>> list_connections() const override;
    ApiResult<std::vector<ProviderModel>> list_models(std::int64_t connection_id) const override;
    ApiResult<ConnectResult> connect_provider(const ConnectProviderInput& input) const override;
    EmptyResult disconnect_provider(std::int64_t connection_id) const override;
    ApiResult<OAuthConnectionStatus> poll_oauth_status(
        const std::string& provider_id, const std::string& attempt_id) const override;

private:
    std::string base_url_;
};

}  // namespace cowriter
