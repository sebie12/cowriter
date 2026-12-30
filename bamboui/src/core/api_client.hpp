#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/types.hpp"

namespace cowriter {

std::string resolve_api_base_url();

class CowriterApi {
public:
    explicit CowriterApi(std::string base_url = resolve_api_base_url());
    ~CowriterApi();

    const std::string& base_url() const { return base_url_; }

    // Projects
    ApiResult<std::vector<Project>> list_projects() const;
    ApiResult<Project> create_project(const CreateProjectInput& input) const;
    ApiResult<Project> update_project(const std::string& project_id, const ProjectUpdate& update) const;
    EmptyResult mark_project_opened(const std::string& project_id) const;
    EmptyResult delete_conversation(const std::string& project_id) const;
    ApiResult<ConversationStats> get_conversation_stats(const std::string& project_id) const;

    // Chat NDJSON streaming (blocking; call on worker thread)
    EmptyResult stream_chat(
        const ChatRequest& request,
        const std::function<void(const ChatStreamEvent&)>& on_event,
        const std::atomic<bool>* cancel_flag = nullptr) const;

    // Documents & memories
    ApiResult<std::vector<ProjectDocument>> list_documents(const std::string& project_id) const;
    ApiResult<ProjectDocument> upload_document(
        const std::string& project_id,
        const std::string& file_path) const;
    ApiResult<std::vector<Memory>> list_memories(const std::string& project_id) const;

    // Providers & models
    ApiResult<std::vector<SupportedProvider>> list_supported_providers() const;
    ApiResult<std::vector<ProviderConnection>> list_connections() const;
    ApiResult<std::vector<ProviderModel>> list_models(std::int64_t connection_id) const;
    ApiResult<ConnectResult> connect_provider(const ConnectProviderInput& input) const;
    EmptyResult disconnect_provider(std::int64_t connection_id) const;
    ApiResult<OAuthConnectionStatus> poll_oauth_status(
        const std::string& provider_id,
        const std::string& attempt_id) const;

private:
    std::string base_url_;
};

}  // namespace cowriter
