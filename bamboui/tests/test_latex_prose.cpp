#include "core/latex_prose.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace {

std::size_t utf16_length(std::string_view text) {
    std::size_t units = 0;
    std::size_t index = 0;
    while (index < text.size()) {
        const auto byte = static_cast<unsigned char>(text[index]);
        if (byte < 0x80u) {
            units += 1;
            index += 1;
        } else if ((byte & 0xE0u) == 0xC0u) {
            units += 1;
            index += 2;
        } else if ((byte & 0xF0u) == 0xE0u) {
            units += 1;
            index += 3;
        } else {
            units += 2;
            index += 4;
        }
    }
    return units;
}

std::pair<std::size_t, std::size_t> utf16_span_of(
    std::string_view haystack, std::string_view needle) {
    const std::size_t byte_pos = haystack.find(needle);
    REQUIRE(byte_pos != std::string_view::npos);
    const std::size_t start_unit = utf16_length(haystack.substr(0, byte_pos));
    const std::size_t end_unit = start_unit + utf16_length(needle);
    return {start_unit, end_unit};
}

}  // namespace

using namespace cowriter::latex_prose;

TEST_CASE("extract_document strips preamble and comments and maps utf16 offsets", "[latex_prose]") {
    constexpr std::string_view source =
        "\\documentclass{article}\n"
        "\\begin{document}\n"
        "\\section{Intro}\n"
        "This is \\textbf{bold} text with a typo: recieve.\n"
        "% ignored comment\n"
        "\\end{document}\n";

    const LatexProse prose = extract_document(source);

    CHECK(prose.text.find("documentclass") == std::string::npos);
    CHECK(prose.text.find("ignored comment") == std::string::npos);
    CHECK(prose.text.find("Intro") != std::string::npos);
    CHECK(prose.text.find("bold") != std::string::npos);

    const auto [start_unit, end_unit] = utf16_span_of(prose.text, "recieve");
    const auto mapped = prose.map_utf16_range(start_unit, end_unit);
    REQUIRE(mapped.has_value());
    CHECK(source.substr(mapped->start, mapped->end - mapped->start) == "recieve");
}

TEST_CASE("extract_range preserves global offsets with accented UTF-8 characters", "[latex_prose]") {
    constexpr std::string_view source =
        "First paragraph.\n\n"
        "Second paragraph has \\emph{accented} caf\xC3\xA9 word.\n\n"
        "Third.";

    const std::size_t selection_start = source.find("Second");
    const std::size_t selection_end = source.find("Third");
    const LatexProse prose = extract_range(source, selection_start, selection_end);

    CHECK(prose.text.find("First") == std::string::npos);
    CHECK(prose.text.find("Third") == std::string::npos);

    const auto [start_unit, end_unit] = utf16_span_of(prose.text, "caf\xC3\xA9");
    const auto mapped = prose.map_utf16_range(start_unit, end_unit);
    REQUIRE(mapped.has_value());
    CHECK(source.substr(mapped->start, mapped->end - mapped->start) == "caf\xC3\xA9");
}

TEST_CASE("corroboration extraction keeps citations and maps subsequent text", "[latex_prose]") {
    constexpr std::string_view source =
        "\\begin{document}\n"
        "Claim one~\\cite{smith2020}. Claim two.\n"
        "\\end{document}\n";

    const LatexProse plain = extract_document(source);
    CHECK(plain.text.find("\\cite{smith2020}") == std::string::npos);

    const LatexProse corroborated = extract_document_for_corroboration(source);
    CHECK(corroborated.text.find("\\cite{smith2020}") != std::string::npos);

    const auto [start_unit, end_unit] = utf16_span_of(corroborated.text, "Claim two");
    const auto mapped = corroborated.map_utf16_range(start_unit, end_unit);
    REQUIRE(mapped.has_value());
    CHECK(source.substr(mapped->start, mapped->end - mapped->start) == "Claim two");
}

TEST_CASE("extract_range_for_corroboration keeps optional citation args", "[latex_prose]") {
    constexpr std::string_view source = "See \\citep[see][p.~4]{doe2021} for details.";

    const LatexProse plain = extract_range(source, 0, source.size());
    CHECK(plain.text.find("\\citep") == std::string::npos);
    CHECK(plain.text.find("for details.") != std::string::npos);

    const LatexProse corroborated = extract_range_for_corroboration(source, 0, source.size());
    CHECK(corroborated.text.find("\\citep[see][p.~4]{doe2021}") != std::string::npos);

    const auto [start_unit, end_unit] = utf16_span_of(corroborated.text, "details");
    const auto mapped = corroborated.map_utf16_range(start_unit, end_unit);
    REQUIRE(mapped.has_value());
    CHECK(source.substr(mapped->start, mapped->end - mapped->start) == "details");
}

TEST_CASE("handles surrogate-pair UTF-8 characters with exact UTF-16 mapping", "[latex_prose]") {
    // U+1F600 (😀) is 4 bytes in UTF-8 and 2 code units in UTF-16.
    constexpr std::string_view source =
        "Prefix \xF0\x9F\x98\x80 and target word.";

    const LatexProse prose = extract_range(source, 0, source.size());
    const auto [start_unit, end_unit] = utf16_span_of(prose.text, "target");
    const auto mapped = prose.map_utf16_range(start_unit, end_unit);
    REQUIRE(mapped.has_value());
    CHECK(source.substr(mapped->start, mapped->end - mapped->start) == "target");

    const auto [emoji_start, emoji_end] = utf16_span_of(prose.text, "\xF0\x9F\x98\x80");
    CHECK(emoji_end - emoji_start == 2);
    const auto emoji_mapped = prose.map_utf16_range(emoji_start, emoji_end);
    REQUIRE(emoji_mapped.has_value());
    CHECK(source.substr(emoji_mapped->start, emoji_mapped->end - emoji_mapped->start) ==
          "\xF0\x9F\x98\x80");
}

TEST_CASE("handles refs, labels, escaped chars, bare commands, and math text", "[latex_prose]") {
    constexpr std::string_view source =
        "\\begin{document}\n"
        "\\section*[Short]{Long Title}\\label{sec:intro}\n"
        "\\centering\n"
        "Cost is \\$50\\% and $E=mc^2$ in \\ref{sec:intro} and \\eqref{eq:one}.\n"
        "\\begin{itemize}\n"
        "\\item[First] Alpha item\\\\\n"
        "\\item Beta item\n"
        "\\end{itemize}\n"
        "\\end{document}\n";

    const LatexProse prose = extract_document(source);
    CHECK(prose.text.find("Long Title") != std::string::npos);
    CHECK(prose.text.find("Short") == std::string::npos);
    CHECK(prose.text.find("sec:intro") == std::string::npos);
    CHECK(prose.text.find("eq:one") == std::string::npos);
    CHECK(prose.text.find("centering") == std::string::npos);
    CHECK(prose.text.find("$50%") != std::string::npos);
    CHECK(prose.text.find("$E=mc^2$") != std::string::npos);
    CHECK(prose.text.find("Alpha item") != std::string::npos);
    CHECK(prose.text.find("Beta item") != std::string::npos);
    CHECK(prose.text.find("First") == std::string::npos);

    const auto [start_unit, end_unit] = utf16_span_of(prose.text, "Beta item");
    const auto mapped = prose.map_utf16_range(start_unit, end_unit);
    REQUIRE(mapped.has_value());
    CHECK(source.substr(mapped->start, mapped->end - mapped->start) == "Beta item");
}

TEST_CASE("map_utf16_range returns nullopt for empty, inverted, or out-of-bounds ranges",
    "[latex_prose]") {
    const LatexProse prose = extract_range("Hello world", 0, 11);
    CHECK_FALSE(prose.map_utf16_range(0, 0).has_value());
    CHECK_FALSE(prose.map_utf16_range(5, 3).has_value());
    CHECK_FALSE(prose.map_utf16_range(0, prose.starts.size() + 1).has_value());
}

TEST_CASE("find_body_range ignores begin and end document inside comments", "[latex_prose]") {
    constexpr std::string_view source =
        "% \\begin{document}\n"
        "Preamble text\n"
        "\\begin{document}\n"
        "Actual body % \\end{document}\n"
        "still body\n"
        "\\end{document}\n";

    const LatexProse prose = extract_document(source);
    CHECK(prose.text.find("Preamble text") == std::string::npos);
    CHECK(prose.text.find("Actual body") != std::string::npos);
    CHECK(prose.text.find("still body") != std::string::npos);
}
