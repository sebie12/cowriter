#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cowriter::latex_prose {

struct ByteRange {
    std::size_t start = 0;
    std::size_t end = 0;

    bool operator==(const ByteRange& other) const = default;
};

struct LatexProse {
    std::string text;
    std::vector<std::size_t> starts;
    std::vector<std::size_t> ends;

    void push_codepoint(char32_t codepoint, std::size_t source_start, std::size_t source_end);
    void push_separator(std::string_view separator, std::size_t source_position);
    void trim_trailing_whitespace();

    std::optional<ByteRange> map_utf16_range(std::size_t start, std::size_t end) const noexcept;

    bool operator==(const LatexProse& other) const = default;
};

LatexProse extract_document(std::string_view source);
LatexProse extract_range(std::string_view source, std::size_t range_start, std::size_t range_end);
LatexProse extract_document_for_corroboration(std::string_view source);
LatexProse extract_range_for_corroboration(
    std::string_view source, std::size_t range_start, std::size_t range_end);

}  // namespace cowriter::latex_prose
