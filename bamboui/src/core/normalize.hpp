#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/types.hpp"

namespace cowriter::normalize {

std::string normalize_provider_id(std::string_view value);
std::string normalize_auth_method(std::string_view value);

Project normalize_project(const nlohmann::json& j);
std::vector<Project> normalize_projects(const nlohmann::json& j);
ToolCall normalize_tool_call(const nlohmann::json& j);
ConversationStats normalize_conversation_stats(const nlohmann::json& j);
ProjectDocument normalize_document(const nlohmann::json& j);
std::vector<ProjectDocument> normalize_documents(const nlohmann::json& j);
Memory normalize_memory(const nlohmann::json& j);
std::vector<Memory> normalize_memories(const nlohmann::json& j);
Citation normalize_citation(const nlohmann::json& j);
std::vector<Citation> normalize_citations(const nlohmann::json& j);
SupportedProvider normalize_supported_provider(const nlohmann::json& j);
std::vector<SupportedProvider> normalize_supported_providers(const nlohmann::json& j);
ProviderConnection normalize_connection(const nlohmann::json& j);
std::vector<ProviderConnection> normalize_connections(const nlohmann::json& j);
ProviderModel normalize_model(const nlohmann::json& j, const std::string& fallback_provider_id = "");
std::vector<ProviderModel> normalize_models(const nlohmann::json& j);
ConnectResult normalize_connect_result(const nlohmann::json& j);
OAuthConnectionStatus normalize_oauth_status(const nlohmann::json& j);
std::optional<ChatStreamEvent> normalize_chat_event(const nlohmann::json& j);

}  // namespace cowriter::normalize
