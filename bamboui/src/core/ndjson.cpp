#include "core/ndjson.hpp"

#include <cctype>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/normalize.hpp"

namespace cowriter {
namespace {

std::string_view trim_ascii_whitespace(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
    }
    return text;
}

}  // namespace

NdjsonStreamParser::NdjsonStreamParser(EventCallback on_event) : on_event_(std::move(on_event)) {}

void NdjsonStreamParser::feed(std::string_view chunk) {
    if (chunk.empty()) {
        return;
    }

    buffer_.append(chunk.data(), chunk.size());

    std::size_t line_start = 0;
    while (true) {
        const std::size_t newline_index = buffer_.find('\n', line_start);
        if (newline_index == std::string::npos) {
            break;
        }
        std::string_view line(buffer_.data() + line_start, newline_index - line_start);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        process_line(line);
        line_start = newline_index + 1;
    }

    if (line_start > 0) {
        buffer_.erase(0, line_start);
    }
}

void NdjsonStreamParser::finish() {
    if (buffer_.empty()) {
        return;
    }
    std::string remaining_line = std::move(buffer_);
    buffer_.clear();

    std::string_view line(remaining_line);
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    process_line(line);
}

void NdjsonStreamParser::process_line(std::string_view line) {
    const auto trimmed_line = trim_ascii_whitespace(line);
    if (trimmed_line.empty()) {
        return;
    }

    const auto parsed_json =
        nlohmann::json::parse(trimmed_line.begin(), trimmed_line.end(), nullptr, false);
    if (parsed_json.is_discarded()) {
        return;
    }

    if (auto parsed_event = normalize::normalize_chat_event(parsed_json);
        parsed_event.has_value() && on_event_) {
        on_event_(*parsed_event);
    }
}

}  // namespace cowriter
