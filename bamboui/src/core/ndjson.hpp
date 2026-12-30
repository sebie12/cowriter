#pragma once

#include <functional>
#include <string>
#include <string_view>

#include "core/types.hpp"

namespace cowriter {

// Incremental NDJSON line splitter + ChatStreamEvent decoder.
class NdjsonStreamParser {
public:
    using EventCallback = std::function<void(const ChatStreamEvent&)>;

    explicit NdjsonStreamParser(EventCallback on_event);

    // Feed arbitrary byte chunk received from libcurl write callback.
    void feed(std::string_view chunk);

    // Flush any remaining buffered trailing line at EOF.
    void finish();

private:
    void process_line(std::string_view line);

    EventCallback on_event_;
    std::string buffer_;
};

}  // namespace cowriter
