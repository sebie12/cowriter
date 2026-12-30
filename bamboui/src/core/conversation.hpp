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
};

std::string tool_activity_phrase(const ToolCall& call);
std::vector<SourceCard> extract_source_cards(const std::vector<ToolCall>& calls);
std::vector<GroupedReply> group_conversation(const std::vector<ConversationItem>& items);
std::string format_token_count(std::uint64_t count);

}  // namespace cowriter::conversation
