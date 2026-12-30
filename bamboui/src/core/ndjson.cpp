#include "core/ndjson.hpp"

#include <cctype>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/normalize.hpp"

namespace cowriter {
namespace {

std::string_view trim_ascii(std::string_view text) {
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

    std::size_t start = 0;
    while (true) {
        const std::size_t nl = buffer_.find('\n', start);
        if (nl == std::string::npos) {
            break;
        }
        std::string_view line(buffer_.data() + start, nl - start);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        process_line(line);
        start = nl + 1;
    }

    if (start > 0) {
        buffer_.erase(0, start);
    }
}

void NdjsonStreamParser::finish() {
    if (buffer_.empty()) {
        return;
    }
    std::string remaining = std::move(buffer_);
    buffer_.clear();

    std::string_view line(remaining);
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    process_line(line);
}

void NdjsonStreamParser::process_line(std::string_view line) {
    const auto trimmed = trim_ascii(line);
    if (trimmed.empty()) {
        return;
    }

    const auto parsed = nlohmann::json::parse(trimmed.begin(), trimmed.end(), nullptr, false);
    if (parsed.is_discarded()) {
        return;
    }

    if (auto event = normalize::normalize_chat_event(parsed); event.has_value() && on_event_) {
        on_event_(*event);
    }
}

}  // namespace cowriter
