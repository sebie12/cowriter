#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/types.hpp"

namespace cowriter::conversation {

struct SourceCard {
    std::string filename;
    std::string pages;
    std::string kind;
    std::string excerpt;
    std::optional<std::string> note;

    bool operator==(const SourceCard&) const = default;
};

struct GroupedReply {
    Message message;
    std::vector<ToolCall> tool_calls;
    std::vector<SourceCard> sources;

    bool operator==(const GroupedReply&) const = default;
};

bool is_source_tool(const std::string& tool_name);
std::string tool_activity_phrase(const ToolCall& tool_call);
std::vector<SourceCard> extract_source_cards(const std::vector<ToolCall>& tool_calls);
std::vector<GroupedReply> group_conversation(const std::vector<ConversationItem>& items);
std::string format_token_count(std::uint64_t token_count);
std::string title_from_message(const std::string& message);

}  // namespace cowriter::conversation
