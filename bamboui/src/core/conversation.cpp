#include "core/conversation.hpp"

#include <array>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <unordered_set>

namespace cowriter::conversation {

namespace {

std::string_view trim_whitespace(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return text;
}

std::optional<nlohmann::json> parse_json_object(const nlohmann::json& raw_output) {
    if (raw_output.is_object()) {
        return std::optional<nlohmann::json>(std::in_place, raw_output);
    }
    if (raw_output.is_string()) {
        auto parsed_json = nlohmann::json::parse(raw_output.get<std::string>(), nullptr, false);
        if (!parsed_json.is_discarded() && parsed_json.is_object()) {
            return std::optional<nlohmann::json>(std::in_place, std::move(parsed_json));
        }
    }
    return std::nullopt;
}

std::optional<std::string> read_non_empty_string(const nlohmann::json& json_object,
                                                 const char* field_name) {
    auto field_entry = json_object.find(field_name);
    if (field_entry == json_object.end() || !field_entry->is_string()) {
        return std::nullopt;
    }
    const std::string field_text = field_entry->get<std::string>();
    if (trim_whitespace(field_text).empty()) {
        return std::nullopt;
    }
    return field_text;
}

std::string json_value_to_string(const nlohmann::json& json_value) {
    if (json_value.is_string()) {
        return json_value.get<std::string>();
    }
    if (json_value.is_null()) {
        return {};
    }
    return json_value.dump();
}

std::string format_page_label(const nlohmann::json& json_object, const char* field_name) {
    auto page_entry = json_object.find(field_name);
    if (page_entry == json_object.end() || page_entry->is_null()) {
        return {};
    }

    std::string page_text;
    if (page_entry->is_number_integer()) {
        page_text = std::to_string(page_entry->get<std::int64_t>());
    } else if (page_entry->is_number_unsigned()) {
        page_text = std::to_string(page_entry->get<std::uint64_t>());
    } else if (page_entry->is_number_float()) {
        const double numeric_page = page_entry->get<double>();
        if (std::isfinite(numeric_page) && std::floor(numeric_page) == numeric_page) {
            page_text = std::to_string(static_cast<std::int64_t>(numeric_page));
        } else {
            page_text = page_entry->dump();
        }
    } else if (page_entry->is_string()) {
        const std::string raw_page_string = page_entry->get<std::string>();
        if (trim_whitespace(raw_page_string).empty()) {
            return {};
        }
        page_text = raw_page_string;
    } else {
        return {};
    }

    const auto range_separator_index = page_text.find('-');
    if (range_separator_index != std::string::npos) {
        const std::string first_page = page_text.substr(0, range_separator_index);
        const auto second_separator_index = page_text.find('-', range_separator_index + 1);
        const std::string last_page =
            (second_separator_index == std::string::npos)
                ? page_text.substr(range_separator_index + 1)
                : page_text.substr(range_separator_index + 1,
                                   second_separator_index - range_separator_index - 1);
        if (!last_page.empty() && last_page != first_page) {
            return "pp. " + first_page + "\xE2\x80\x93" + last_page;
        }
        return "p. " + first_page;
    }
    return "p. " + page_text;
}

bool is_formula(std::string_view passage_content) {
    const std::string_view trimmed_content = trim_whitespace(passage_content);
    if (trimmed_content.size() < 5 || trimmed_content.substr(0, 2) != "$$") {
        return false;
    }
    const auto closing_delimiter_index = trimmed_content.find("$$", 2);
    if (closing_delimiter_index == std::string_view::npos || closing_delimiter_index == 2) {
        return false;
    }
    if (trimmed_content.rfind("$$") != closing_delimiter_index) {
        return false;
    }
    const std::string_view trailing_text =
        trim_whitespace(trimmed_content.substr(closing_delimiter_index + 2));
    if (trailing_text.empty()) {
        return true;
    }
    if (trailing_text.size() <= 2 || trailing_text.front() != '(' ||
        trailing_text.back() != ')') {
        return false;
    }
    for (std::size_t char_index = 1; char_index + 1 < trailing_text.size(); ++char_index) {
        if (!std::isdigit(static_cast<unsigned char>(trailing_text[char_index]))) {
            return false;
        }
    }
    return true;
}

}  // namespace

bool is_source_tool(const std::string& tool_name) {
    return tool_name == "find_in_documents" || tool_name == "search_documents" ||
           tool_name == "read_document";
}

std::string tool_activity_phrase(const ToolCall& tool_call) {
    const std::string& tool_name = tool_call.tool_name;
    if (tool_name == "find_in_documents") return "Looking through your documents\xE2\x80\xA6";
    if (tool_name == "search_documents")
        return "Searching your sources for related ideas\xE2\x80\xA6";
    if (tool_name == "read_document") return "Reading the source\xE2\x80\xA6";
    if (tool_name == "list_documents") return "Checking which sources you've uploaded\xE2\x80\xA6";
    if (tool_name == "read_file") return "Reading your project files\xE2\x80\xA6";
    if (tool_name == "list_files") return "Looking at your project's folder\xE2\x80\xA6";
    if (tool_name == "save_memory") return "Saving this to the project's memories\xE2\x80\xA6";
    if (tool_name == "update_project_settings") return "Updating the project settings\xE2\x80\xA6";
    return "Working on it\xE2\x80\xA6";
}

std::vector<SourceCard> extract_source_cards(const std::vector<ToolCall>& tool_calls) {
    std::vector<SourceCard> source_cards;
    std::unordered_set<std::string> seen_card_keys;

    for (const auto& tool_call : tool_calls) {
        if (!is_source_tool(tool_call.tool_name) ||
            tool_call.status != ToolCallStatus::Completed) {
            continue;
        }
        const auto parsed_output = parse_json_object(tool_call.output);
        if (!parsed_output.has_value()) {
            continue;
        }
        const auto& tool_output = *parsed_output;
        const auto note = read_non_empty_string(tool_output, "note");

        if (tool_call.tool_name == "read_document") {
            const auto content = read_non_empty_string(tool_output, "content");
            const auto filename = read_non_empty_string(tool_output, "filename");
            if (!content.has_value() || !filename.has_value()) {
                continue;
            }
            const std::string passage_offset =
                (tool_output.contains("offset") && !tool_output["offset"].is_null())
                    ? json_value_to_string(tool_output["offset"])
                    : "0";
            const std::string deduplication_key = "r:" + *filename + "-" + passage_offset;
            if (!seen_card_keys.insert(deduplication_key).second) {
                continue;
            }
            source_cards.push_back(SourceCard{
                *filename,
                format_page_label(tool_output, "page"),
                "Reading",
                *content,
                note,
            });
            continue;
        }

        auto results_entry = tool_output.find("results");
        if (results_entry == tool_output.end() || !results_entry->is_array()) {
            continue;
        }
        for (std::size_t hit_index = 0; hit_index < results_entry->size(); ++hit_index) {
            const auto& search_hit = (*results_entry)[hit_index];
            if (!search_hit.is_object()) {
                continue;
            }
            const auto content = read_non_empty_string(search_hit, "text");
            const auto filename = read_non_empty_string(search_hit, "filename");
            if (!content.has_value() || !filename.has_value()) {
                continue;
            }
            const std::string document_identifier =
                (search_hit.contains("document_id") && !search_hit["document_id"].is_null())
                    ? json_value_to_string(search_hit["document_id"])
                    : *filename;
            const std::string passage_offset =
                (search_hit.contains("offset") && !search_hit["offset"].is_null())
                    ? json_value_to_string(search_hit["offset"])
                    : std::to_string(hit_index);
            const std::string deduplication_key =
                "h:" + document_identifier + "-" + passage_offset;
            if (!seen_card_keys.insert(deduplication_key).second) {
                continue;
            }

            std::string card_kind = "Passage";
            if (auto kind_entry = search_hit.find("kind");
                kind_entry != search_hit.end() && kind_entry->is_string() &&
                kind_entry->get<std::string>() == "table") {
                card_kind = "Table";
            } else if (is_formula(*content)) {
                card_kind = "Formula";
            }

            source_cards.push_back(SourceCard{
                *filename,
                format_page_label(search_hit, "pages"),
                std::move(card_kind),
                *content,
                note,
            });
        }
    }

    return source_cards;
}

std::vector<GroupedReply> group_conversation(const std::vector<ConversationItem>& items) {
    std::vector<GroupedReply> grouped_replies;
    std::vector<ToolCall> pending_tool_calls;
    std::optional<std::size_t> last_assistant_index;

    auto flush_pending_tool_calls = [&]() {
        if (pending_tool_calls.empty()) {
            return;
        }
        if (last_assistant_index.has_value() && *last_assistant_index < grouped_replies.size()) {
            auto& last_assistant_reply = grouped_replies[*last_assistant_index];
            last_assistant_reply.tool_calls.insert(
                last_assistant_reply.tool_calls.end(),
                std::make_move_iterator(pending_tool_calls.begin()),
                std::make_move_iterator(pending_tool_calls.end()));
            last_assistant_reply.sources = extract_source_cards(last_assistant_reply.tool_calls);
        } else {
            bool has_active_tool_call = false;
            for (const auto& tool_call : pending_tool_calls) {
                if (tool_call.status == ToolCallStatus::Pending ||
                    tool_call.status == ToolCallStatus::Running) {
                    has_active_tool_call = true;
                    break;
                }
            }
            Message placeholder_message;
            placeholder_message.id = "sources-" + pending_tool_calls.front().id;
            placeholder_message.role = Role::Assistant;
            placeholder_message.created_at = pending_tool_calls.front().called_at;
            placeholder_message.status =
                has_active_tool_call ? MessageStatus::Streaming : MessageStatus::Complete;

            auto extracted_sources = extract_source_cards(pending_tool_calls);
            grouped_replies.push_back(GroupedReply{
                std::move(placeholder_message),
                std::move(pending_tool_calls),
                std::move(extracted_sources),
            });
        }
        pending_tool_calls.clear();
    };

    for (const auto& conversation_item : items) {
        if (std::holds_alternative<ToolCall>(conversation_item)) {
            pending_tool_calls.push_back(std::get<ToolCall>(conversation_item));
            continue;
        }

        const auto& message = std::get<Message>(conversation_item);
        if (message.role == Role::User) {
            flush_pending_tool_calls();
            last_assistant_index = std::nullopt;
            grouped_replies.push_back(GroupedReply{message, {}, {}});
        } else {
            auto extracted_sources = extract_source_cards(pending_tool_calls);
            last_assistant_index = grouped_replies.size();
            grouped_replies.push_back(GroupedReply{
                message,
                std::move(pending_tool_calls),
                std::move(extracted_sources),
            });
            pending_tool_calls.clear();
        }
    }

    flush_pending_tool_calls();
    return grouped_replies;
}

std::string format_token_count(std::uint64_t token_count) {
    if (token_count < 1000) {
        return std::to_string(token_count);
    }

    constexpr std::array<const char*, 3> kCompactSuffixes = {"K", "M", "B"};
    double scaled_value = static_cast<double>(token_count) / 1000.0;
    std::size_t suffix_index = 0;
    while (suffix_index + 1 < kCompactSuffixes.size() &&
           std::round(scaled_value * 10.0) / 10.0 >= 1000.0) {
        scaled_value /= 1000.0;
        ++suffix_index;
    }

    const double rounded_value = std::round(scaled_value * 10.0) / 10.0;
    if (std::floor(rounded_value) == rounded_value || rounded_value >= 100.0) {
        return std::to_string(static_cast<std::uint64_t>(std::llround(rounded_value))) +
               kCompactSuffixes[suffix_index];
    }

    std::ostringstream formatted_stream;
    formatted_stream << std::fixed << std::setprecision(1) << rounded_value
                     << kCompactSuffixes[suffix_index];
    return formatted_stream.str();
}

std::string title_from_message(const std::string& message) {
    std::string normalized_title;
    bool previous_was_space = true;
    for (unsigned char character : message) {
        if (std::isspace(character)) {
            if (!previous_was_space && !normalized_title.empty()) {
                normalized_title.push_back(' ');
            }
            previous_was_space = true;
        } else {
            normalized_title.push_back(static_cast<char>(character));
            previous_was_space = false;
        }
    }
    if (!normalized_title.empty() && normalized_title.back() == ' ') {
        normalized_title.pop_back();
    }
    if (normalized_title.empty()) {
        return "Untitled project";
    }

    // Count UTF-8 code points and truncate at 42 code points if longer.
    std::size_t code_point_count = 0;
    std::size_t truncation_byte_offset = 0;
    for (std::size_t byte_index = 0; byte_index < normalized_title.size(); ++byte_index) {
        const unsigned char byte = static_cast<unsigned char>(normalized_title[byte_index]);
        if ((byte & 0xC0) != 0x80) {
            if (code_point_count == 42) {
                truncation_byte_offset = byte_index;
            }
            ++code_point_count;
        }
    }
    if (code_point_count > 42) {
        return normalized_title.substr(0, truncation_byte_offset) + "...";
    }
    return normalized_title;
}

}  // namespace cowriter::conversation
