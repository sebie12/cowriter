#pragma once

#include <functional>
#include <string>
#include <vector>

#include "core/api_interface.hpp"

namespace cowriter::testing {

// Configurable in-memory IApiClient double for deterministic Catch2 controller unit tests.
class FakeApiClient : public IApiClient {
public:
    std::string fake_base_url = "http://127.0.0.1:5000";

    std::function<ApiResult<std::vector<Project>>()> on_list_projects;
    std::function<ApiResult<Project>(const CreateProjectInput&)> on_create_project;
    std::function<ApiResult<Project>(const std::string&, const ProjectUpdate&)> on_update_project;
    std::function<EmptyResult(const std::string&)> on_delete_project;
    std::function<ApiResult<ProjectSettingsSuggestion>(const SuggestSettingsRequest&)>
        on_suggest_project_settings;
    std::function<ApiResult<std::vector<PromptSection>>()> on_list_prompt_sections;

    std::function<ApiResult<std::vector<ProjectDocument>>(const std::string&)> on_list_documents;
    std::function<ApiResult<ProjectDocument>(const std::string&, const std::string&)>
        on_upload_document;
    std::function<EmptyResult(const std::string&, std::int64_t)> on_delete_document;
    std::function<ApiResult<ProjectDocument>(
        const std::string&, std::int64_t, const DocumentDetailsInput&)>
        on_update_document_details;
    std::function<EmptyResult(const std::string&, std::int64_t)> on_open_document;
    std::function<ApiResult<ProjectDocument>(const std::string&, std::int64_t)> on_reindex_document;
    std::function<ApiResult<std::vector<DocumentPage>>(const std::string&, std::int64_t)>
        on_list_document_pages;
    std::function<ApiResult<std::vector<DocumentSearchHit>>(
        const std::string&, std::int64_t, const std::string&)>
        on_search_document;
    std::function<ApiResult<DocumentEmbeddingStatus>(const std::string&)>
        on_get_document_embedding_status;
    std::function<ApiResult<DocumentEmbeddingStatus>(
        const std::string&, std::optional<std::int64_t>, const std::optional<std::string>&)>
        on_set_embedding_model;

    std::function<ApiResult<std::vector<Memory>>(const std::string&)> on_list_memories;
    std::function<ApiResult<Memory>(
        const std::string&, const std::string&, const std::string&, bool)>
        on_create_memory;
    std::function<ApiResult<Memory>(const std::string&, std::int64_t, const MemoryChanges&)>
        on_update_memory;
    std::function<EmptyResult(const std::string&, std::int64_t)> on_delete_memory;

    std::function<ApiResult<std::string>(const std::string&, const std::optional<nlohmann::json>&)>
        on_save_draft;
    std::function<ApiResult<ProofreadResult>(const ProofreadRequest&)> on_proofread_draft;

    std::function<ApiResult<std::vector<Citation>>(const std::string&)> on_list_citations;
    std::function<ApiResult<Citation>(const std::string&, const NewCitationInput&)> on_create_citation;
    std::function<EmptyResult(const std::string&, std::int64_t)> on_delete_citation;
    std::function<ApiResult<CitationImportResult>(const std::string&)> on_import_essay_citations;
    std::function<ApiResult<CorroborationResult>(const ProofreadRequest&)> on_corroborate_draft;

    std::function<EmptyResult(
        const ChatRequest&,
        const std::function<void(const ChatStreamEvent&)>&,
        const std::atomic<bool>*)>
        on_stream_chat;
    std::function<EmptyResult(const std::string&)> on_delete_conversation;
    std::function<ApiResult<ConversationStats>(const std::string&)> on_get_conversation_stats;

    std::function<ApiResult<std::vector<SupportedProvider>>()> on_list_supported_providers;
    std::function<ApiResult<std::vector<ProviderConnection>>()> on_list_connections;
    std::function<ApiResult<std::vector<ProviderModel>>(std::int64_t)> on_list_models;
    std::function<ApiResult<ConnectResult>(const ConnectProviderInput&)> on_connect_provider;
    std::function<EmptyResult(std::int64_t)> on_disconnect_provider;
    std::function<ApiResult<OAuthConnectionStatus>(const std::string&, const std::string&)>
        on_poll_oauth_status;

    const std::string& base_url() const override { return fake_base_url; }

    ApiResult<std::vector<Project>> list_projects() const override {
        if (on_list_projects) return on_list_projects();
        return ApiResult<std::vector<Project>>::success({});
    }
    ApiResult<Project> create_project(const CreateProjectInput& input) const override {
        if (on_create_project) return on_create_project(input);
        return ApiResult<Project>::failure(500, "unconfigured create_project");
    }
    ApiResult<Project> update_project(
        const std::string& project_id, const ProjectUpdate& update) const override {
        if (on_update_project) return on_update_project(project_id, update);
        return ApiResult<Project>::failure(500, "unconfigured update_project");
    }
    EmptyResult delete_project(const std::string& project_id) const override {
        if (on_delete_project) return on_delete_project(project_id);
        return EmptyResult::success();
    }
    EmptyResult mark_project_opened(const std::string&) const override {
        return EmptyResult::success();
    }
    EmptyResult delete_conversation(const std::string& project_id) const override {
        if (on_delete_conversation) return on_delete_conversation(project_id);
        return EmptyResult::success();
    }
    ApiResult<ConversationStats> get_conversation_stats(
        const std::string& project_id) const override {
        if (on_get_conversation_stats) return on_get_conversation_stats(project_id);
        return ApiResult<ConversationStats>::success(ConversationStats{});
    }
    ApiResult<ProjectSettingsSuggestion> suggest_project_settings(
        const SuggestSettingsRequest& request) const override {
        if (on_suggest_project_settings) return on_suggest_project_settings(request);
        return ApiResult<ProjectSettingsSuggestion>::failure(
            500, "unconfigured suggest_project_settings");
    }
    EmptyResult stream_chat(
        const ChatRequest& request,
        const std::function<void(const ChatStreamEvent&)>& on_event,
        const std::atomic<bool>* cancel_flag) const override {
        if (on_stream_chat) return on_stream_chat(request, on_event, cancel_flag);
        return EmptyResult::success();
    }
    ApiResult<std::vector<PromptSection>> list_prompt_sections() const override {
        if (on_list_prompt_sections) return on_list_prompt_sections();
        return ApiResult<std::vector<PromptSection>>::success({});
    }
    ApiResult<std::vector<ProjectDocument>> list_documents(
        const std::string& project_id) const override {
        if (on_list_documents) return on_list_documents(project_id);
        return ApiResult<std::vector<ProjectDocument>>::success({});
    }
    ApiResult<ProjectDocument> upload_document(
        const std::string& project_id, const std::string& file_path) const override {
        if (on_upload_document) return on_upload_document(project_id, file_path);
        return ApiResult<ProjectDocument>::failure(500, "unconfigured upload_document");
    }
    EmptyResult delete_document(
        const std::string& project_id, std::int64_t document_id) const override {
        if (on_delete_document) return on_delete_document(project_id, document_id);
        return EmptyResult::success();
    }
    ApiResult<ProjectDocument> update_document_details(
        const std::string& project_id,
        std::int64_t document_id,
        const DocumentDetailsInput& details) const override {
        if (on_update_document_details) {
            return on_update_document_details(project_id, document_id, details);
        }
        return ApiResult<ProjectDocument>::failure(500, "unconfigured update_document_details");
    }
    EmptyResult open_document(
        const std::string& project_id, std::int64_t document_id) const override {
        if (on_open_document) return on_open_document(project_id, document_id);
        return EmptyResult::success();
    }
    ApiResult<ProjectDocument> reindex_document(
        const std::string& project_id, std::int64_t document_id) const override {
        if (on_reindex_document) return on_reindex_document(project_id, document_id);
        return ApiResult<ProjectDocument>::failure(500, "unconfigured reindex_document");
    }
    ApiResult<std::vector<DocumentPage>> list_document_pages(
        const std::string& project_id, std::int64_t document_id) const override {
        if (on_list_document_pages) return on_list_document_pages(project_id, document_id);
        return ApiResult<std::vector<DocumentPage>>::success({});
    }
    ApiResult<std::vector<DocumentSearchHit>> search_document(
        const std::string& project_id,
        std::int64_t document_id,
        const std::string& query) const override {
        if (on_search_document) return on_search_document(project_id, document_id, query);
        return ApiResult<std::vector<DocumentSearchHit>>::success({});
    }
    ApiResult<DocumentEmbeddingStatus> get_document_embedding_status(
        const std::string& project_id) const override {
        if (on_get_document_embedding_status) return on_get_document_embedding_status(project_id);
        return ApiResult<DocumentEmbeddingStatus>::success(DocumentEmbeddingStatus{});
    }
    ApiResult<DocumentEmbeddingStatus> set_embedding_model(
        const std::string& project_id,
        std::optional<std::int64_t> connection_id,
        const std::optional<std::string>& model_id = std::nullopt) const override {
        if (on_set_embedding_model) {
            return on_set_embedding_model(project_id, connection_id, model_id);
        }
        return ApiResult<DocumentEmbeddingStatus>::failure(500, "unconfigured set_embedding_model");
    }
    ApiResult<std::vector<Memory>> list_memories(const std::string& project_id) const override {
        if (on_list_memories) return on_list_memories(project_id);
        return ApiResult<std::vector<Memory>>::success({});
    }
    ApiResult<Memory> create_memory(
        const std::string& project_id,
        const std::string& topic,
        const std::string& content,
        bool hidden) const override {
        if (on_create_memory) return on_create_memory(project_id, topic, content, hidden);
        return ApiResult<Memory>::failure(500, "unconfigured create_memory");
    }
    ApiResult<Memory> update_memory(
        const std::string& project_id,
        std::int64_t memory_id,
        const MemoryChanges& changes) const override {
        if (on_update_memory) return on_update_memory(project_id, memory_id, changes);
        return ApiResult<Memory>::failure(500, "unconfigured update_memory");
    }
    EmptyResult delete_memory(
        const std::string& project_id, std::int64_t memory_id) const override {
        if (on_delete_memory) return on_delete_memory(project_id, memory_id);
        return EmptyResult::success();
    }
    ApiResult<std::string> save_draft(
        const std::string& project_id,
        const std::optional<nlohmann::json>& draft) const override {
        if (on_save_draft) return on_save_draft(project_id, draft);
        return ApiResult<std::string>::success("2026-12-30T20:00:00Z");
    }
    ApiResult<ProofreadResult> proofread_draft(const ProofreadRequest& request) const override {
        if (on_proofread_draft) return on_proofread_draft(request);
        return ApiResult<ProofreadResult>::success(ProofreadResult{});
    }
    ApiResult<std::vector<Citation>> list_citations(const std::string& project_id) const override {
        if (on_list_citations) return on_list_citations(project_id);
        return ApiResult<std::vector<Citation>>::success({});
    }
    ApiResult<Citation> create_citation(
        const std::string& project_id, const NewCitationInput& input) const override {
        if (on_create_citation) return on_create_citation(project_id, input);
        return ApiResult<Citation>::failure(500, "unconfigured create_citation");
    }
    EmptyResult delete_citation(
        const std::string& project_id, std::int64_t citation_id) const override {
        if (on_delete_citation) return on_delete_citation(project_id, citation_id);
        return EmptyResult::success();
    }
    ApiResult<CitationImportResult> import_essay_citations(
        const std::string& project_id) const override {
        if (on_import_essay_citations) return on_import_essay_citations(project_id);
        return ApiResult<CitationImportResult>::failure(500, "unconfigured import_essay_citations");
    }
    ApiResult<CorroborationResult> corroborate_draft(
        const ProofreadRequest& request) const override {
        if (on_corroborate_draft) return on_corroborate_draft(request);
        return ApiResult<CorroborationResult>::success(CorroborationResult{});
    }
    ApiResult<std::vector<SupportedProvider>> list_supported_providers() const override {
        if (on_list_supported_providers) return on_list_supported_providers();
        return ApiResult<std::vector<SupportedProvider>>::success({});
    }
    ApiResult<std::vector<ProviderConnection>> list_connections() const override {
        if (on_list_connections) return on_list_connections();
        return ApiResult<std::vector<ProviderConnection>>::success({});
    }
    ApiResult<std::vector<ProviderModel>> list_models(std::int64_t connection_id) const override {
        if (on_list_models) return on_list_models(connection_id);
        return ApiResult<std::vector<ProviderModel>>::success({});
    }
    ApiResult<ConnectResult> connect_provider(const ConnectProviderInput& input) const override {
        if (on_connect_provider) return on_connect_provider(input);
        return ApiResult<ConnectResult>::failure(500, "unconfigured connect_provider");
    }
    EmptyResult disconnect_provider(std::int64_t connection_id) const override {
        if (on_disconnect_provider) return on_disconnect_provider(connection_id);
        return EmptyResult::success();
    }
    ApiResult<OAuthConnectionStatus> poll_oauth_status(
        const std::string& provider_id, const std::string& attempt_id) const override {
        if (on_poll_oauth_status) return on_poll_oauth_status(provider_id, attempt_id);
        return ApiResult<OAuthConnectionStatus>::failure(500, "unconfigured poll_oauth_status");
    }
};

}  // namespace cowriter::testing
