#include <catch2/catch_test_macros.hpp>

#include "core/text_utils.hpp"

using cowriter::TextUtils;

TEST_CASE("TextUtils trims leading, trailing, and full whitespace views", "[utils][text]") {
    REQUIRE(TextUtils::trim_leading_view("  \t hello ") == "hello ");
    REQUIRE(TextUtils::trim_trailing_view(" hello \r\n ") == " hello");
    REQUIRE(TextUtils::trim_view(" \t\n cowriter \r ") == "cowriter");
    REQUIRE(TextUtils::trim("   ") == "");
    REQUIRE(!TextUtils::has_non_whitespace(" \t\r\n "));
    REQUIRE(TextUtils::has_non_whitespace("  x "));
}

TEST_CASE("TextUtils performs ASCII case folding and comparisons", "[utils][text]") {
    REQUIRE(TextUtils::to_lower_ascii("OpenAI-GPT4") == "openai-gpt4");
    REQUIRE(TextUtils::equals_ignore_case_ascii("Ollama", "OLLAMA"));
    REQUIRE(!TextUtils::equals_ignore_case_ascii("Ollama", "OpenAI"));
    REQUIRE(TextUtils::contains_ignore_case_ascii("Academic Paper.PDF", "paper.pdf"));
    REQUIRE(TextUtils::contains_ignore_case_ascii("Anything", ""));
    REQUIRE(!TextUtils::contains_ignore_case_ascii("Short", "MuchLongerNeedle"));
}

TEST_CASE("TextUtils counts and truncates UTF-8 codepoints safely", "[utils][text]") {
    const std::string accented = "Café naïve — résumé";
    REQUIRE(TextUtils::utf8_codepoint_count(accented) == 19);
    REQUIRE(TextUtils::truncate_utf8(accented, 4) == "Café");
    REQUIRE(TextUtils::truncate_utf8(accented, 0).empty());
    REQUIRE(TextUtils::truncate_utf8(accented, 50) == accented);
}

TEST_CASE("TextUtils collapses whitespace and builds truncated previews", "[utils][text]") {
    REQUIRE(TextUtils::collapse_whitespace("  hello \n\t  world  ") == "hello world");
    REQUIRE(TextUtils::collapse_and_truncate_utf8("short text", 20) == "short text");
    REQUIRE(TextUtils::collapse_and_truncate_utf8("alpha   beta   gamma", 10) == "alpha b...");
}

TEST_CASE("TextUtils produces valid ISO-8601 UTC timestamps", "[utils][text]") {
    const std::string timestamp = TextUtils::current_iso_utc_timestamp();
    REQUIRE(timestamp.size() == 20);
    REQUIRE(timestamp[4] == '-');
    REQUIRE(timestamp[7] == '-');
    REQUIRE(timestamp[10] == 'T');
    REQUIRE(timestamp[19] == 'Z');
    REQUIRE(TextUtils::format_hex_rgb(0x9bbcffu) == "#9bbcff");
    REQUIRE(TextUtils::format_hex_rgb(0x00000fu) == "#00000f");
}
