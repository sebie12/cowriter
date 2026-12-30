#include "core/normalize.hpp"

namespace cowriter::normalize {

Project normalize_project(const nlohmann::json&) { return Project{}; }
std::vector<Project> normalize_projects(const nlohmann::json&) { return {}; }
ToolCall normalize_tool_call(const nlohmann::json&) { return ToolCall{}; }
ConversationStats normalize_conversation_stats(const nlohmann::json&) { return ConversationStats{}; }
ProjectDocument normalize_document(const nlohmann::json&) { return ProjectDocument{}; }
std::vector<ProjectDocument> normalize_documents(const nlohmann::json&) { return {}; }
Memory normalize_memory(const nlohmann::json&) { return Memory{}; }
std::vector<Memory> normalize_memories(const nlohmann::json&) { return {}; }
Citation normalize_citation(const nlohmann::json&) { return Citation{}; }
SupportedProvider normalize_supported_provider(const nlohmann::json&) { return SupportedProvider{}; }
ProviderConnection normalize_connection(const nlohmann::json&) { return ProviderConnection{}; }
ProviderModel normalize_model(const nlohmann::json&, const std::string&) { return ProviderModel{}; }
ConnectResult normalize_connect_result(const nlohmann::json&) { return ConnectResult{}; }
OAuthConnectionStatus normalize_oauth_status(const nlohmann::json&) { return OAuthConnectionStatus{}; }
std::optional<ChatStreamEvent> normalize_chat_event(const nlohmann::json&) { return std::nullopt; }

}  // namespace cowriter::normalize
