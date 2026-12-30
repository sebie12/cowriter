#include "core/ndjson.hpp"

namespace cowriter {

NdjsonStreamParser::NdjsonStreamParser(EventCallback on_event) : on_event_(std::move(on_event)) {}
void NdjsonStreamParser::feed(std::string_view) {}
void NdjsonStreamParser::finish() {}
void NdjsonStreamParser::process_line(std::string_view) {}

}  // namespace cowriter
