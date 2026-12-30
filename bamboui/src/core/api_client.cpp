#include "core/api_client.hpp"

#include <cstdlib>

namespace cowriter {

std::string resolve_api_base_url() {
    if (const char* env = std::getenv("COWRITER_API_BASE_URL"); env && *env != '\0') {
        std::string url(env);
        while (!url.empty() && url.back() == '/') url.pop_back();
        return url;
    }
    return "http://127.0.0.1:5000";
}

CowriterApi::CowriterApi(std::string base_url) : base_url_(std::move(base_url)) {}
CowriterApi::~CowriterApi() = default;

ApiResult<std::vector<Project>> CowriterApi::list_projects() const {
    return ApiResult<std::vector<Project>>::failure(0, "not implemented");
}
ApiResult<Project> CowriterApi::create_project(const CreateProjectInput&) const {
    return ApiResult<Project>::failure(0, "not implemented");
}
ApiResult<Project> CowriterApi::update_project(const std::string&, const ProjectUpdate&) const {
    return ApiResult<Project>::failure(0, "not implemented");
}
EmptyResult CowriterApi::mark_project_opened(const std::string&) const {
    return EmptyResult::failure(0, "not implemented");
}
EmptyResult CowriterApi::delete_conversation(const std::string&) const {
    return EmptyResult::failure(0, "not implemented");
}
ApiResult<ConversationStats> CowriterApi::get_conversation_stats(const std::string&) const {
    return ApiResult<ConversationStats>::failure(0, "not implemented");
}
EmptyResult CowriterApi::stream_chat(
    const ChatRequest&,
    const std::function<void(const ChatStreamEvent&)>&,
    const std::atomic<bool>*) const {
    return EmptyResult::failure(0, "not implemented");
}
ApiResult<std::vector<ProjectDocument>> CowriterApi::list_documents(const std::string&) const {
    return ApiResult<std::vector<ProjectDocument>>::failure(0, "not implemented");
}
ApiResult<ProjectDocument> CowriterApi::upload_document(const std::string&, const std::string&) const {
    return ApiResult<ProjectDocument>::failure(0, "not implemented");
}
ApiResult<std::vector<Memory>> CowriterApi::list_memories(const std::string&) const {
    return ApiResult<std::vector<Memory>>::failure(0, "not implemented");
}
ApiResult<std::vector<SupportedProvider>> CowriterApi::list_supported_providers() const {
    return ApiResult<std::vector<SupportedProvider>>::failure(0, "not implemented");
}
ApiResult<std::vector<ProviderConnection>> CowriterApi::list_connections() const {
    return ApiResult<std::vector<ProviderConnection>>::failure(0, "not implemented");
}
ApiResult<std::vector<ProviderModel>> CowriterApi::list_models(std::int64_t) const {
    return ApiResult<std::vector<ProviderModel>>::failure(0, "not implemented");
}
ApiResult<ConnectResult> CowriterApi::connect_provider(const ConnectProviderInput&) const {
    return ApiResult<ConnectResult>::failure(0, "not implemented");
}
EmptyResult CowriterApi::disconnect_provider(std::int64_t) const {
    return EmptyResult::failure(0, "not implemented");
}
ApiResult<OAuthConnectionStatus> CowriterApi::poll_oauth_status(
    const std::string&, const std::string&) const {
    return ApiResult<OAuthConnectionStatus>::failure(0, "not implemented");
}

}  // namespace cowriter
