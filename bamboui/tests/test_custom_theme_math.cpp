#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "core/custom_theme.hpp"
#include "core/prepare_math.hpp"

namespace {

using cowriter::Palette;
using cowriter::RgbHex;
using cowriter::custom_theme::contrast_ratio;
using cowriter::custom_theme::default_themes_dir;
using cowriter::custom_theme::derive_palette;
using cowriter::custom_theme::load_themes_from_dir;
using cowriter::custom_theme::parse_ghostty_theme;
using cowriter::custom_theme::relative_luminance;
using cowriter::custom_theme::TerminalTheme;
using cowriter::math::prepare_math;

constexpr const char* kDraculaTheme = R"(background = #282a36
foreground = #f8f8f2
selection-background = #44475a
selection-foreground = #f8f8f2
cursor-color = #f8f8f2
cursor-text = #282a36
palette = 0=#21222c
palette = 1=#ff5555
palette = 2=#50fa7b
palette = 3=#f1fa8c
palette = 4=#bd93f9
palette = 5=#ff79c6
palette = 6=#8be9fd
palette = 7=#f8f8f2
palette = 8=#6272a4
palette = 9=#ff6e6e
palette = 10=#69ff94
palette = 11=#ffffa5
palette = 12=#d6acff
palette = 13=#ff92df
palette = 14=#a4ffff
palette = 15=#ffffff
)";

constexpr const char* kSolarizedLightTheme = R"(# Solarized Light
background = #fdf6e3
foreground = #657b83
selection-background = #eee8d5
cursor = #657b83
palette = 0=#073642
palette = 1=#dc322f
palette = 2=#859900
palette = 3=#b58900
palette = 4=#268bd2
palette = 5=#d33682
palette = 6=#2aa198
palette = 7=#eee8d5
palette = 8=#002b36
palette = 9=#cb4b16
palette = 10=#586e75
palette = 11=#657b83
palette = 12=#839496
palette = 13=#6c71c4
palette = 14=#93a1a1
palette = 15=#fdf6e3
)";

class ScopedTempDirectory {
public:
    ScopedTempDirectory() {
        static std::atomic<unsigned long long> counter{0};
        const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
        directory_path_ = std::filesystem::temp_directory_path() /
                          ("cowriter_theme_test_" + std::to_string(timestamp) + "_" +
                           std::to_string(counter.fetch_add(1)));
        std::filesystem::create_directories(directory_path_);
    }

    ~ScopedTempDirectory() {
        std::error_code cleanup_error;
        std::filesystem::remove_all(directory_path_, cleanup_error);
    }

    const std::filesystem::path& path() const { return directory_path_; }

    void write_text_file(const std::string& filename, const std::string& contents) const {
        std::ofstream output_stream(directory_path_ / filename, std::ios::out | std::ios::binary);
        output_stream << contents;
    }

private:
    std::filesystem::path directory_path_;
};

}  // namespace

// ── Custom Themes (Ghostty parser + WCAG palette derivation) ───────────────

TEST_CASE("parse_ghostty_theme parses full Dracula theme and derives dark palette", "[theme]") {
    const auto parse_result = parse_ghostty_theme(kDraculaTheme);
    REQUIRE(parse_result.ok());
    REQUIRE(parse_result.theme.has_value());

    const TerminalTheme& terminal_theme = *parse_result.theme;
    REQUIRE(terminal_theme.background == RgbHex{0x282a36u, 255});
    REQUIRE(terminal_theme.foreground == RgbHex{0xf8f8f2u, 255});
    REQUIRE(terminal_theme.selection_background == RgbHex{0x44475au, 255});
    REQUIRE(terminal_theme.cursor == RgbHex{0xf8f8f2u, 255});
    REQUIRE(terminal_theme.ansi[4] == RgbHex{0xbd93f9u, 255});
    for (const auto& ansi_slot : terminal_theme.ansi) {
        REQUIRE(ansi_slot.has_value());
    }

    const auto palette_result = derive_palette(terminal_theme);
    REQUIRE(palette_result.ok());
    const Palette& palette = *palette_result.palette;
    REQUIRE(palette.dark);
    REQUIRE(palette.bg == RgbHex{0x282a36u, 255});
    REQUIRE(palette.text == RgbHex{0xf8f8f2u, 255});
    REQUIRE(palette.accent == RgbHex{0xbd93f9u, 255});
    REQUIRE(palette.focus == palette.accent);
    REQUIRE(palette.danger == RgbHex{0xff5555u, 255});
    // Purple accent on dark background reads better with dark background ink.
    REQUIRE(palette.accent_ink == RgbHex{0x282a36u, 255});
    REQUIRE(palette.status_running == palette.accent);
    REQUIRE(palette.status_completed == RgbHex{0x50fa7bu, 255});
    REQUIRE(palette.status_failed == palette.danger);
    REQUIRE(palette.status_warning == RgbHex{0xf1fa8cu, 255});
    REQUIRE(palette.spelling.ink == RgbHex{0xbd93f9u, 255});
    REQUIRE(palette.spelling.background == cowriter::with_alpha(palette.spelling.ink, 16));
    REQUIRE(palette.grammar.ink == RgbHex{0xff79c6u, 255});
    REQUIRE(palette.grammar.background == cowriter::with_alpha(palette.grammar.ink, 14));
    REQUIRE(palette.claim.ink == RgbHex{0xf1fa8cu, 255});
    REQUIRE(palette.claim.background == cowriter::with_alpha(palette.claim.ink, 18));
    REQUIRE(palette.style.ink == RgbHex{0x6272a4u, 255});
    REQUIRE(palette.style.background == cowriter::with_alpha(palette.style.ink, 12));
    REQUIRE(palette.source.ink == RgbHex{0x50fa7bu, 255});
    REQUIRE(palette.source.background == cowriter::with_alpha(palette.source.ink, 14));
    REQUIRE(contrast_ratio(palette.accent, palette.bg) >= 3.0f);
    REQUIRE(contrast_ratio(palette.danger, palette.bg) >= 3.0f);

    // Surface and text shade luminance ordering on a dark theme.
    REQUIRE(relative_luminance(palette.sidebar) < relative_luminance(palette.bg));
    REQUIRE(relative_luminance(palette.bg) < relative_luminance(palette.elevated));
    REQUIRE(relative_luminance(palette.elevated) < relative_luminance(palette.hover));
    REQUIRE(relative_luminance(palette.hover) < relative_luminance(palette.active));
    REQUIRE(relative_luminance(palette.bg) < relative_luminance(palette.text_3));
    REQUIRE(relative_luminance(palette.text_3) < relative_luminance(palette.text_2));
    REQUIRE(relative_luminance(palette.text_2) < relative_luminance(palette.text));
}

TEST_CASE("parse_ghostty_theme handles light themes, shorthand hex, and bare hex", "[theme]") {
    const auto parse_result =
        parse_ghostty_theme("# Paper\nbackground = #fafafa\nforeground = #222\npalette = 1=c33\n");
    REQUIRE(parse_result.ok());
    REQUIRE(parse_result.theme->foreground == RgbHex{0x222222u, 255});
    REQUIRE(parse_result.theme->ansi[1] == RgbHex{0xcc3333u, 255});

    const auto palette_result = derive_palette(*parse_result.theme);
    REQUIRE(palette_result.ok());
    REQUIRE_FALSE(palette_result.palette->dark);
    // No ANSI blue provided: falls back to built-in light accent.
    REQUIRE(palette_result.palette->accent == Palette::light_palette().accent);
    REQUIRE(palette_result.palette->danger == RgbHex{0xcc3333u, 255});
}

TEST_CASE("derive_palette handles Solarized Light contrast and cursor key", "[theme]") {
    const auto parse_result = parse_ghostty_theme(kSolarizedLightTheme);
    REQUIRE(parse_result.ok());
    REQUIRE(parse_result.theme->cursor == RgbHex{0x657b83u, 255});

    const auto palette_result = derive_palette(*parse_result.theme);
    REQUIRE(palette_result.ok());
    const Palette& palette = *palette_result.palette;
    REQUIRE_FALSE(palette.dark);
    REQUIRE(palette.bg == RgbHex{0xfdf6e3u, 255});
    REQUIRE(palette.text == RgbHex{0x657b83u, 255});
    // ANSI blue #268bd2 has >= 3:1 contrast against Solarized Light #fdf6e3.
    REQUIRE(palette.accent == RgbHex{0x268bd2u, 255});
    REQUIRE(contrast_ratio(palette.accent, palette.bg) >= 3.0f);
    // ANSI green #859900 is < 3:1 on #fdf6e3, so bright green #586e75 (index 10) is chosen.
    REQUIRE(contrast_ratio(RgbHex{0x859900u, 255}, palette.bg) < 3.0f);
    REQUIRE(palette.status_completed == RgbHex{0x586e75u, 255});
    REQUIRE(contrast_ratio(palette.status_completed, palette.bg) >= 3.0f);
}

TEST_CASE("parse_ghostty_theme handles UTF-8 BOM and CRLF line endings", "[theme]") {
    const std::string windows_theme =
        "\xEF\xBB\xBF"
        "background = #282a36\r\n"
        "foreground = f8f8f2\r\n"
        "palette = 4=#bd93f9\r\n";

    const auto parse_result = parse_ghostty_theme(windows_theme);
    REQUIRE(parse_result.ok());
    const auto palette_result = derive_palette(*parse_result.theme);
    REQUIRE(palette_result.ok());
    REQUIRE(palette_result.palette->bg == RgbHex{0x282a36u, 255});
    REQUIRE(palette_result.palette->text == RgbHex{0xf8f8f2u, 255});
    REQUIRE(palette_result.palette->accent == RgbHex{0xbd93f9u, 255});
}

TEST_CASE("parse_ghostty_theme reports descriptive errors and ignores unknown keys", "[theme]") {
    const auto missing_background = parse_ghostty_theme("foreground = #ffffff\n");
    REQUIRE_FALSE(missing_background.ok());
    REQUIRE(missing_background.error->find("background") != std::string::npos);

    const auto bad_color = parse_ghostty_theme("background = #000\nforeground = blue\n");
    REQUIRE_FALSE(bad_color.ok());
    REQUIRE(bad_color.error->find("Line 2") != std::string::npos);

    const auto missing_equals = parse_ghostty_theme("background #000\n");
    REQUIRE_FALSE(missing_equals.ok());
    REQUIRE(missing_equals.error->find("Line 1") != std::string::npos);

    const auto invalid_palette_index =
        parse_ghostty_theme("background = #000\nforeground = #fff\npalette = -1=#ffffff\n");
    REQUIRE_FALSE(invalid_palette_index.ok());
    REQUIRE(invalid_palette_index.error->find("Line 3") != std::string::npos);

    const auto out_of_range_palette_index =
        parse_ghostty_theme("background = #000\nforeground = #fff\npalette = 300=#ffffff\n");
    REQUIRE_FALSE(out_of_range_palette_index.ok());
    REQUIRE(out_of_range_palette_index.error->find("Line 3") != std::string::npos);

    const auto malformed_palette_entry =
        parse_ghostty_theme("background = #000\nforeground = #fff\npalette = 4 #ffffff\n");
    REQUIRE_FALSE(malformed_palette_entry.ok());
    REQUIRE(malformed_palette_entry.error->find("Line 3") != std::string::npos);

    // Unknown keys and 256-colour Ghostty entries (16..255) are accepted cleanly.
    const auto with_extras = parse_ghostty_theme(
        "background = #000\nforeground = #fff\nfont-size = 12\npalette = 200=#123456\n");
    REQUIRE(with_extras.ok());
}

TEST_CASE("derive_palette requires background and foreground and falls back on low contrast",
          "[theme]") {
    TerminalTheme missing_colors;
    missing_colors.background = RgbHex{0x111111u, 255};
    REQUIRE_FALSE(derive_palette(missing_colors).ok());

    // ANSI blue (4) vanishes on #000080, so bright blue (12) is chosen instead.
    const auto parse_result = parse_ghostty_theme(
        "background = #000080\nforeground = #ffffff\npalette = 4=#000090\npalette = 12=#88aaff\n");
    REQUIRE(parse_result.ok());
    const auto palette_result = derive_palette(*parse_result.theme);
    REQUIRE(palette_result.ok());
    REQUIRE(palette_result.palette->accent == RgbHex{0x88aaffu, 255});

    // When both regular and bright ANSI blue fail contrast, fall back to built-in accent.
    const auto low_contrast_both = parse_ghostty_theme(
        "background = #000080\nforeground = #ffffff\npalette = 4=#000090\npalette = 12=#000099\n");
    REQUIRE(low_contrast_both.ok());
    const auto fallback_palette = derive_palette(*low_contrast_both.theme);
    REQUIRE(fallback_palette.ok());
    REQUIRE(fallback_palette.palette->accent == Palette::dark_palette().accent);

    // Luminance sanity checks (black = 0, white = 1, contrast = 21:1).
    REQUIRE(relative_luminance(RgbHex{0x000000u, 255}) == Catch::Approx(0.0f));
    REQUIRE(relative_luminance(RgbHex{0xffffffu, 255}) == Catch::Approx(1.0f));
    REQUIRE(contrast_ratio(RgbHex{0x000000u, 255}, RgbHex{0xffffffu, 255}) ==
            Catch::Approx(21.0f));
}

TEST_CASE("load_themes_from_dir loads sorted non-hidden files and tolerates missing dir",
          "[theme]") {
    REQUIRE(!default_themes_dir().empty());

    const auto missing_entries =
        load_themes_from_dir("/nonexistent/cowriter/themes/directory/path");
    REQUIRE(missing_entries.empty());

    ScopedTempDirectory temp_directory;
    temp_directory.write_text_file(".hidden-theme", kDraculaTheme);
    temp_directory.write_text_file("zeta", kDraculaTheme);
    temp_directory.write_text_file("Alpha", kSolarizedLightTheme);
    temp_directory.write_text_file("broken", "not valid content\n");
    std::filesystem::create_directory(temp_directory.path() / "subfolder");

    const auto loaded_entries = load_themes_from_dir(temp_directory.path());
    REQUIRE(loaded_entries.size() == 3);
    REQUIRE(loaded_entries[0].name == "Alpha");
    REQUIRE(loaded_entries[0].result.ok());
    REQUIRE_FALSE(loaded_entries[0].result.palette->dark);

    REQUIRE(loaded_entries[1].name == "broken");
    REQUIRE_FALSE(loaded_entries[1].result.ok());
    REQUIRE(loaded_entries[1].result.error.has_value());
    REQUIRE(loaded_entries[1].result.error->find("Line 1") != std::string::npos);

    REQUIRE(loaded_entries[2].name == "zeta");
    REQUIRE(loaded_entries[2].result.ok());
    REQUIRE(loaded_entries[2].result.palette->dark);
}

// ── TeX Math Preprocessor (prepare_math) ───────────────────────────────────

TEST_CASE("prepare_math rewrites inline paren and OCR double-escaped delimiters", "[math]") {
    REQUIRE(prepare_math(R"(Energy \(E = mc^2\) holds.)") == "Energy $$E = mc^2$$ holds.");
    REQUIRE(prepare_math(R"(cell \\(x \\pm 1\\) end)") == R"(cell $$x \pm 1$$ end)");
    REQUIRE(prepare_math("costs $150/hour") == "costs $150/hour");
    // Multiline inline paren joins trimmed lines with spaces.
    REQUIRE(prepare_math("sum \\(a +\n  b\\) done") == "sum $$a + b$$ done");
}

TEST_CASE("prepare_math applies Pandoc single-dollar rules while preserving prices", "[math]") {
    REQUIRE(prepare_math(R"(the pool $P_t(\boldsymbol{s})$ under QLE)") ==
            R"(the pool $$P_t(\boldsymbol{s})$$ under QLE)");
    REQUIRE(prepare_math("$x$ and $y^2$.") == "$$x$$ and $$y^2$$.");

    // Prices stay untouched.
    REQUIRE(prepare_math("$5 and $10") == "$5 and $10");
    REQUIRE(prepare_math("from $5 to $10 today") == "from $5 to $10 today");
    REQUIRE(prepare_math("costs $5$10") == "costs $5$10");
    REQUIRE(prepare_math("a $ b $ c") == "a $ b $ c");

    // Not across lines, not escaped, existing $$ preserved, inline code untouched.
    REQUIRE(prepare_math("$a\nb$") == "$a\nb$");
    REQUIRE(prepare_math(R"(\$x\$)") == R"(\$x\$)");
    REQUIRE(prepare_math("$$\na$b\n$$ then $c$") == "$$\na$b\n$$ then $$c$$");
    REQUIRE(prepare_math("`$x$` and $y$") == "`$x$` and $$y$$");
}

TEST_CASE("prepare_math rewrites display brackets only when filling their own lines", "[math]") {
    REQUIRE(prepare_math("before\n\\[\na+b\n\\]\nafter") == "before\n\n$$\na+b\n$$\n\nafter");
    REQUIRE(prepare_math("  \\[x\\]  ") == "\n$$\nx\n$$\n");
    const std::string pandoc_link = R"([\[sec:intro\]](#sec:intro))";
    REQUIRE(prepare_math(pandoc_link) == pandoc_link);
    // Empty delimiters and inline brackets with trailing prose are left untouched.
    REQUIRE(prepare_math(R"(\[\])") == R"(\[\])");
    REQUIRE(prepare_math(R"(\(\))") == R"(\(\))");
    REQUIRE(prepare_math(R"(\[a\] trailing)") == R"(\[a\] trailing)");
    REQUIRE(prepare_math("text \\[a\\] trailing\n\\[\nb\n\\]") ==
            "text \\[a\\] trailing\n\n$$\nb\n$$\n");
}

TEST_CASE("prepare_math preserves non-ASCII text and fenced or inline code", "[math]") {
    REQUIRE(prepare_math("it’s `x` and \\(é\\) ’") == "it’s `x` and $$é$$ ’");
    REQUIRE(prepare_math("`\\(x\\)` and \\(y\\)") == "`\\(x\\)` and $$y$$");
    REQUIRE(prepare_math("```\n\\(x\\)\n```") == "```\n\\(x\\)\n```");
    // Unclosed code fence still protects the rest of the document.
    REQUIRE(prepare_math("text \\(a\\)\n```\n\\(b\\)\n$c$") == "text $$a$$\n```\n\\(b\\)\n$c$");
    // A stray backtick without a closing backtick on the same line is not inline code.
    REQUIRE(prepare_math("`unclosed\n$x$") == "`unclosed\n$$x$$");
}

TEST_CASE("prepare_math escapes Pandoc subscripts and converts bare-TeX table cells", "[math]") {
    REQUIRE(prepare_math("r_(g) and s_(t)") == R"(r\_(g) and s\_(t))");
    // Already-escaped underscore is not double-escaped.
    REQUIRE(prepare_math(R"(r\_(g))") == R"(r\_(g))");

    REQUIRE(prepare_math(R"(| a | 94 \\pm 2 |)") == R"(| a | $$94 \pm 2$$ |)");
    REQUIRE(prepare_math(R"(| a | 94 \pm 2 |)") == R"(| a | $$94 \pm 2$$ |)");
    REQUIRE(prepare_math("|---|---|") == "|---|---|");
    // Words outside TeX commands and groups keep the cell as plain text.
    REQUIRE(prepare_math(R"(| mean \pm 2 |)") == R"(| mean \pm 2 |)");
    REQUIRE(prepare_math(R"(| 166.0^{+5}_{-3} |)") == "| $$166.0^{+5}_{-3}$$ |");
    // Escaped pipe inside a table cell does not split the cell.
    REQUIRE(prepare_math(R"(| a \| b | 94 \pm 2 |)") == R"(| a \| b | $$94 \pm 2$$ |)");
    // Cells already wrapped in math delimiters are not double-wrapped.
    REQUIRE(prepare_math(R"(| $$94 \pm 2$$ | \(x + 1\) |)") == R"(| $$94 \pm 2$$ | $$x + 1$$ |)");
    // Single-pass bare-TeX edge cases: unclosed brace with word stays text; joined letters across
    // command + group stay text; escaped backslash before brace does not trigger a command.
    REQUIRE(prepare_math(R"(| \pm{word |)") == R"(| \pm{word |)");
    REQUIRE(prepare_math(R"(| ab\pm{}c |)") == R"(| ab\pm{}c |)");
    REQUIRE(prepare_math(R"(| a\{x}bc |)") == R"(| a\{x}bc |)");
}

TEST_CASE("prepare_math fast paths return plain prose and trigger-free markdown unchanged",
          "[math]") {
    const std::string plain_prose =
        "This is a regular academic paragraph with punctuation, numbers (123.45), "
        "and quotes — without any TeX markers.";
    REQUIRE(prepare_math(plain_prose) == plain_prose);

    const std::string code_only_markdown =
        "Plain prose with `inline code` and:\n```cpp\nint count = 42;\n```\nDone.";
    REQUIRE(prepare_math(code_only_markdown) == code_only_markdown);

    const std::string plain_table = "| Column A | Column B |\n|---|---|\n| 12 | 34 |";
    REQUIRE(prepare_math(plain_table) == plain_table);
}
