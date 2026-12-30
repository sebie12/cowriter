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

std::string_view trim_view(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
    }
    return s;
}

std::optional<nlohmann::json> as_object(const nlohmann::json& value) {
    if (value.is_object()) {
        return std::optional<nlohmann::json>(std::in_place, value);
    }
    if (value.is_string()) {
        auto parsed = nlohmann::json::parse(value.get<std::string>(), nullptr, false);
        if (!parsed.is_discarded() && parsed.is_object()) {
            return std::optional<nlohmann::json>(std::in_place, std::move(parsed));
        }
    }
    return std::nullopt;
}

std::optional<std::string> non_empty_text(const nlohmann::json& obj, const char* key) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) {
        return std::nullopt;
    }
    const std::string val = it->get<std::string>();
    if (trim_view(val).empty()) {
        return std::nullopt;
    }
    return val;
}

std::string plain_value(const nlohmann::json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_null()) {
        return {};
    }
    return value.dump();
}

std::string format_page_label(const nlohmann::json& obj, const char* key) {
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) {
        return {};
    }

    std::string raw;
    if (it->is_number_integer()) {
        raw = std::to_string(it->get<std::int64_t>());
    } else if (it->is_number_unsigned()) {
        raw = std::to_string(it->get<std::uint64_t>());
    } else if (it->is_number_float()) {
        const double d = it->get<double>();
        if (std::isfinite(d) && std::floor(d) == d) {
            raw = std::to_string(static_cast<std::int64_t>(d));
        } else {
            raw = it->dump();
        }
    } else if (it->is_string()) {
        const std::string s = it->get<std::string>();
        if (trim_view(s).empty()) {
            return {};
        }
        raw = s;
    } else {
        return {};
    }

    const auto dash = raw.find('-');
    if (dash != std::string::npos) {
        const std::string first = raw.substr(0, dash);
        const auto next_dash = raw.find('-', dash + 1);
        const std::string last = (next_dash == std::string::npos)
                                     ? raw.substr(dash + 1)
                                     : raw.substr(dash + 1, next_dash - dash - 1);
        if (!last.empty() && last != first) {
            return "pp. " + first + "\xE2\x80\x93" + last;
        }
        return "p. " + first;
    }
    return "p. " + raw;
}

bool is_formula(std::string_view content) {
    const std::string_view trimmed = trim_view(content);
    if (trimmed.size() < 5 || trimmed.substr(0, 2) != "$$") {
        return false;
    }
    const auto close = trimmed.find("$$", 2);
    if (close == std::string_view::npos || close == 2) {
        return false;
    }
    if (trimmed.rfind("$$") != close) {
        return false;
    }
    const std::string_view tail = trim_view(trimmed.substr(close + 2));
    if (tail.empty()) {
        return true;
    }
    if (tail.size() <= 2 || tail.front() != '(' || tail.back() != ')') {
        return false;
    }
    for (std::size_t i = 1; i + 1 < tail.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(tail[i]))) {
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

std::string tool_activity_phrase(const ToolCall& call) {
    const std::string& name = call.tool_name;
    if (name == "find_in_documents") return "Looking through your documents\xE2\x80\xA6";
    if (name == "search_documents") return "Searching your sources for related ideas\xE2\x80\xA6";
    if (name == "read_document") return "Reading the source\xE2\x80\xA6";
    if (name == "list_documents") return "Checking which sources you've uploaded\xE2\x80\xA6";
    if (name == "read_file") return "Reading your project files\xE2\x80\xA6";
    if (name == "list_files") return "Looking at your project's folder\xE2\x80\xA6";
    if (name == "save_memory") return "Saving this to the project's memories\xE2\x80\xA6";
    if (name == "update_project_settings") return "Updating the project settings\xE2\x80\xA6";
    return "Working on it\xE2\x80\xA6";
}

std::vector<SourceCard> extract_source_cards(const std::vector<ToolCall>& calls) {
    std::vector<SourceCard> cards;
    std::unordered_set<std::string> seen;

    for (const auto& call : calls) {
        if (!is_source_tool(call.tool_name) || call.status != ToolCallStatus::Completed) {
            continue;
        }
        const auto output_opt = as_object(call.output);
        if (!output_opt.has_value()) {
            continue;
        }
        const auto& output = *output_opt;
        const auto note = non_empty_text(output, "note");

        if (call.tool_name == "read_document") {
            const auto content = non_empty_text(output, "content");
            const auto filename = non_empty_text(output, "filename");
            if (!content.has_value() || !filename.has_value()) {
                continue;
            }
            const std::string offset =
                (output.contains("offset") && !output["offset"].is_null())
                    ? plain_value(output["offset"])
                    : "0";
            const std::string dedup_key = "r:" + *filename + "-" + offset;
            if (!seen.insert(dedup_key).second) {
                continue;
            }
            cards.push_back(SourceCard{
                *filename,
                format_page_label(output, "page"),
                "Reading",
                *content,
                note,
            });
            continue;
        }

        auto results_it = output.find("results");
        if (results_it == output.end() || !results_it->is_array()) {
            continue;
        }
        for (std::size_t index = 0; index < results_it->size(); ++index) {
            const auto& hit = (*results_it)[index];
            if (!hit.is_object()) {
                continue;
            }
            const auto content = non_empty_text(hit, "text");
            const auto filename = non_empty_text(hit, "filename");
            if (!content.has_value() || !filename.has_value()) {
                continue;
            }
            const std::string doc =
                (hit.contains("document_id") && !hit["document_id"].is_null())
                    ? plain_value(hit["document_id"])
                    : *filename;
            const std::string offset =
                (hit.contains("offset") && !hit["offset"].is_null())
                    ? plain_value(hit["offset"])
                    : std::to_string(index);
            const std::string dedup_key = "h:" + doc + "-" + offset;
            if (!seen.insert(dedup_key).second) {
                continue;
            }

            std::string kind = "Passage";
            if (auto kind_it = hit.find("kind");
                kind_it != hit.end() && kind_it->is_string() &&
                kind_it->get<std::string>() == "table") {
                kind = "Table";
            } else if (is_formula(*content)) {
                kind = "Formula";
            }

            cards.push_back(SourceCard{
                *filename,
                format_page_label(hit, "pages"),
                std::move(kind),
                *content,
                note,
            });
        }
    }

    return cards;
}

std::vector<GroupedReply> group_conversation(const std::vector<ConversationItem>& items) {
    std::vector<GroupedReply> result;
    std::vector<ToolCall> pending_calls;
    std::optional<std::size_t> last_assistant_index;

    auto settle = [&]() {
        if (pending_calls.empty()) {
            return;
        }
        if (last_assistant_index.has_value() && *last_assistant_index < result.size()) {
            auto& target = result[*last_assistant_index];
            target.tool_calls.insert(
                target.tool_calls.end(),
                std::make_move_iterator(pending_calls.begin()),
                std::make_move_iterator(pending_calls.end()));
            target.sources = extract_source_cards(target.tool_calls);
        } else {
            bool any_active = false;
            for (const auto& call : pending_calls) {
                if (call.status == ToolCallStatus::Pending ||
                    call.status == ToolCallStatus::Running) {
                    any_active = true;
                    break;
                }
            }
            Message placeholder;
            placeholder.id = "sources-" + pending_calls.front().id;
            placeholder.role = Role::Assistant;
            placeholder.created_at = pending_calls.front().called_at;
            placeholder.status = any_active ? MessageStatus::Streaming : MessageStatus::Complete;

            auto sources = extract_source_cards(pending_calls);
            result.push_back(GroupedReply{
                std::move(placeholder),
                std::move(pending_calls),
                std::move(sources),
            });
        }
        pending_calls.clear();
    };

    for (const auto& item : items) {
        if (std::holds_alternative<ToolCall>(item)) {
            pending_calls.push_back(std::get<ToolCall>(item));
            continue;
        }

        const auto& message = std::get<Message>(item);
        if (message.role == Role::User) {
            settle();
            last_assistant_index = std::nullopt;
            result.push_back(GroupedReply{message, {}, {}});
        } else {
            auto sources = extract_source_cards(pending_calls);
            last_assistant_index = result.size();
            result.push_back(GroupedReply{
                message,
                std::move(pending_calls),
                std::move(sources),
            });
            pending_calls.clear();
        }
    }

    settle();
    return result;
}

std::string format_token_count(std::uint64_t count) {
    if (count < 1000) {
        return std::to_string(count);
    }

    constexpr std::array<const char*, 3> kSuffixes = {"K", "M", "B"};
    double scaled = static_cast<double>(count) / 1000.0;
    std::size_t unit = 0;
    while (unit + 1 < kSuffixes.size() && std::round(scaled * 10.0) / 10.0 >= 1000.0) {
        scaled /= 1000.0;
        ++unit;
    }

    const double rounded = std::round(scaled * 10.0) / 10.0;
    if (std::floor(rounded) == rounded || rounded >= 100.0) {
        return std::to_string(static_cast<std::uint64_t>(std::llround(rounded))) + kSuffixes[unit];
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1) << rounded << kSuffixes[unit];
    return oss.str();
}

std::string title_from_message(const std::string& message) {
    std::string normalized;
    bool in_space = true;
    for (unsigned char ch : message) {
        if (std::isspace(ch)) {
            if (!in_space && !normalized.empty()) {
                normalized.push_back(' ');
            }
            in_space = true;
        } else {
            normalized.push_back(static_cast<char>(ch));
            in_space = false;
        }
    }
    if (!normalized.empty() && normalized.back() == ' ') {
        normalized.pop_back();
    }
    if (normalized.empty()) {
        return "Untitled project";
    }

    // Count UTF-8 code points and truncate at 42 code points if longer.
    std::size_t code_points = 0;
    std::size_t cut_byte = 0;
    for (std::size_t i = 0; i < normalized.size(); ++i) {
        const unsigned char byte = static_cast<unsigned char>(normalized[i]);
        if ((byte & 0xC0) != 0x80) {
            if (code_points == 42) {
                cut_byte = i;
            }
            ++code_points;
        }
    }
    if (code_points > 42) {
        return normalized.substr(0, cut_byte) + "...";
    }
    return normalized;
}

}  // namespace cowriter::conversation
