#include "core/conversation.hpp"

namespace cowriter::conversation {

std::string tool_activity_phrase(const ToolCall& call) { return call.tool_name; }
std::vector<SourceCard> extract_source_cards(const std::vector<ToolCall>&) { return {}; }
std::vector<GroupedReply> group_conversation(const std::vector<ConversationItem>&) { return {}; }
std::string format_token_count(std::uint64_t count) { return std::to_string(count); }

}  // namespace cowriter::conversation
