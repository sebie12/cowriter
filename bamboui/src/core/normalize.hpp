#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/types.hpp"

namespace cowriter::normalize {

std::string normalize_provider_id(std::string_view raw_provider_id);
std::string normalize_auth_method(std::string_view raw_auth_method);

Project normalize_project(const nlohmann::json& project_json);
std::vector<Project> normalize_projects(const nlohmann::json& projects_json);
ToolCall normalize_tool_call(const nlohmann::json& tool_call_json);
ConversationStats normalize_conversation_stats(const nlohmann::json& stats_json);
ProjectDocument normalize_document(const nlohmann::json& document_json);
std::vector<ProjectDocument> normalize_documents(const nlohmann::json& documents_json);
Memory normalize_memory(const nlohmann::json& memory_json);
std::vector<Memory> normalize_memories(const nlohmann::json& memories_json);
Citation normalize_citation(const nlohmann::json& citation_json);
std::vector<Citation> normalize_citations(const nlohmann::json& citations_json);
SupportedProvider normalize_supported_provider(const nlohmann::json& provider_json);
std::vector<SupportedProvider> normalize_supported_providers(const nlohmann::json& providers_json);
ProviderConnection normalize_connection(const nlohmann::json& connection_json);
std::vector<ProviderConnection> normalize_connections(const nlohmann::json& connections_json);
ProviderModel normalize_model(
    const nlohmann::json& model_json,
    const std::string& fallback_provider_id = "");
std::vector<ProviderModel> normalize_models(const nlohmann::json& models_json);
ConnectResult normalize_connect_result(const nlohmann::json& connect_result_json);
OAuthConnectionStatus normalize_oauth_status(const nlohmann::json& oauth_status_json);
std::optional<ChatStreamEvent> normalize_chat_event(const nlohmann::json& event_json);

}  // namespace cowriter::normalize
