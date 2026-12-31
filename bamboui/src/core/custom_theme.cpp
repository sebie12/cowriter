#include "core/custom_theme.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace cowriter::custom_theme {

namespace {

struct WcagContrastConfig {
    float channel_divisor = 255.0f;
    float srgb_linear_threshold = 0.04045f;
    float srgb_linear_divisor = 12.92f;
    float srgb_gamma_offset = 0.055f;
    float srgb_gamma_divisor = 1.055f;
    float srgb_gamma_exponent = 2.4f;
    float red_luminance_weight = 0.2126f;
    float green_luminance_weight = 0.7152f;
    float blue_luminance_weight = 0.0722f;
    float contrast_offset = 0.05f;
    float minimum_readable_contrast = 3.0f;
};

struct PaletteBlendWeights {
    float sidebar_dark = 0.18f;
    float sidebar_light = 0.035f;
    float elevated = 0.05f;
    float hover = 0.08f;
    float active = 0.12f;
    float border = 0.15f;
    float border_soft = 0.10f;
    float text_secondary = 0.74f;
    float text_tertiary = 0.58f;
    float danger_surface = 0.12f;
    float danger_border = 0.40f;
    float status_pending = 0.74f;
    float field_border = 0.42f;
    float field_border_hover = 0.55f;
    float dialog = 0.03f;
    float dialog_border = 0.18f;
};

struct IssueAlphaPercentages {
    std::uint8_t spelling = 16;
    std::uint8_t grammar = 14;
    std::uint8_t claim = 18;
    std::uint8_t style = 12;
    std::uint8_t source = 14;
};

struct AnsiPaletteConfig {
    std::size_t ansi_color_count = 16;
    std::size_t ghostty_max_palette_index = 255;
    std::array<std::size_t, 2> accent_candidates{4, 12};
    std::array<std::size_t, 2> danger_candidates{1, 9};
    std::array<std::size_t, 2> completed_candidates{2, 10};
    std::array<std::size_t, 2> warning_candidates{3, 11};
    std::array<std::size_t, 2> spelling_candidates{4, 12};
    std::array<std::size_t, 2> grammar_candidates{5, 13};
    std::array<std::size_t, 2> claim_candidates{3, 11};
    std::size_t style_index = 8;
    std::array<std::size_t, 2> source_candidates{2, 10};
};

inline constexpr WcagContrastConfig kWcagContrast{};
inline constexpr PaletteBlendWeights kPaletteBlends{};
inline constexpr IssueAlphaPercentages kIssueAlphaPercent{};
inline constexpr AnsiPaletteConfig kAnsiConfig{};
inline constexpr RgbHex kPureBlack{0x000000u, 255};
inline constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";

bool is_ascii_whitespace(char character) {
    return character == ' ' || character == '\t' || character == '\r' ||
           character == '\n' || character == '\f' || character == '\v';
}

std::string_view trim_leading_whitespace(std::string_view text) {
    std::size_t first_non_space = 0;
    while (first_non_space < text.size() && is_ascii_whitespace(text[first_non_space])) {
        ++first_non_space;
    }
    return text.substr(first_non_space);
}

std::string_view trim_trailing_whitespace(std::string_view text) {
    std::size_t last_non_space = text.size();
    while (last_non_space > 0 && is_ascii_whitespace(text[last_non_space - 1])) {
        --last_non_space;
    }
    return text.substr(0, last_non_space);
}

std::string_view trim_whitespace(std::string_view text) {
    return trim_trailing_whitespace(trim_leading_whitespace(text));
}

std::optional<std::uint32_t> decode_hex_digit(char character) {
    if (character >= '0' && character <= '9') {
        return static_cast<std::uint32_t>(character - '0');
    }
    if (character >= 'a' && character <= 'f') {
        return static_cast<std::uint32_t>(10 + (character - 'a'));
    }
    if (character >= 'A' && character <= 'F') {
        return static_cast<std::uint32_t>(10 + (character - 'A'));
    }
    return std::nullopt;
}

std::optional<RgbHex> parse_trimmed_hex_color(std::string_view trimmed_color_text) {
    std::string_view hex_digits = trimmed_color_text;
    if (!hex_digits.empty() && hex_digits.front() == '#') {
        hex_digits.remove_prefix(1);
    }

    if (hex_digits.size() == 6) {
        std::uint32_t packed_rgb = 0;
        for (const char digit_char : hex_digits) {
            const auto nibble = decode_hex_digit(digit_char);
            if (!nibble.has_value()) {
                return std::nullopt;
            }
            packed_rgb = (packed_rgb << 4) | *nibble;
        }
        return RgbHex{packed_rgb, 255};
    }

    if (hex_digits.size() == 3) {
        const auto red_nibble = decode_hex_digit(hex_digits[0]);
        const auto green_nibble = decode_hex_digit(hex_digits[1]);
        const auto blue_nibble = decode_hex_digit(hex_digits[2]);
        if (!red_nibble.has_value() || !green_nibble.has_value() || !blue_nibble.has_value()) {
            return std::nullopt;
        }
        const std::uint32_t expanded_red = *red_nibble * 0x11u;
        const std::uint32_t expanded_green = *green_nibble * 0x11u;
        const std::uint32_t expanded_blue = *blue_nibble * 0x11u;
        const std::uint32_t packed_rgb =
            (expanded_red << 16) | (expanded_green << 8) | expanded_blue;
        return RgbHex{packed_rgb, 255};
    }

    return std::nullopt;
}

std::optional<std::size_t> parse_trimmed_unsigned_index(std::string_view trimmed_index) {
    if (trimmed_index.empty()) {
        return std::nullopt;
    }
    for (const char digit_char : trimmed_index) {
        if (digit_char < '0' || digit_char > '9') {
            return std::nullopt;
        }
    }
    std::size_t parsed_index = 0;
    const char* const parse_begin = trimmed_index.data();
    const char* const parse_end = trimmed_index.data() + trimmed_index.size();
    const auto conversion = std::from_chars(parse_begin, parse_end, parsed_index);
    if (conversion.ec != std::errc{} || conversion.ptr != parse_end) {
        return std::nullopt;
    }
    return parsed_index;
}

std::string format_line_error(std::size_t line_number, std::string_view line_text) {
    return "Line " + std::to_string(line_number) + " isn't a colour setting: \"" +
           std::string(line_text) + "\"";
}

float linearize_srgb_channel(float normalized_channel) {
    if (normalized_channel <= kWcagContrast.srgb_linear_threshold) {
        return normalized_channel / kWcagContrast.srgb_linear_divisor;
    }
    return std::pow(
        (normalized_channel + kWcagContrast.srgb_gamma_offset) / kWcagContrast.srgb_gamma_divisor,
        kWcagContrast.srgb_gamma_exponent);
}

float contrast_ratio_from_luminance(float first_luminance, float second_luminance) {
    const float lighter_luminance = std::max(first_luminance, second_luminance);
    const float darker_luminance = std::min(first_luminance, second_luminance);
    return (lighter_luminance + kWcagContrast.contrast_offset) /
           (darker_luminance + kWcagContrast.contrast_offset);
}

RgbHex select_ansi_or_fallback(
    const TerminalTheme& terminal_theme,
    std::size_t ansi_index,
    RgbHex fallback_color) {
    if (ansi_index < terminal_theme.ansi.size() && terminal_theme.ansi[ansi_index].has_value()) {
        return *terminal_theme.ansi[ansi_index];
    }
    return fallback_color;
}

RgbHex select_readable_ansi(
    const TerminalTheme& terminal_theme,
    const std::array<std::size_t, 2>& candidate_indices,
    float background_luminance,
    RgbHex fallback_color) {
    for (const std::size_t ansi_index : candidate_indices) {
        if (ansi_index >= terminal_theme.ansi.size()) {
            continue;
        }
        const auto& candidate_color = terminal_theme.ansi[ansi_index];
        if (candidate_color.has_value() &&
            contrast_ratio_from_luminance(
                relative_luminance(*candidate_color), background_luminance) >=
                kWcagContrast.minimum_readable_contrast) {
            return *candidate_color;
        }
    }
    return fallback_color;
}

IssuePalette make_issue_palette(RgbHex ink_color, std::uint8_t alpha_percent) {
    return IssuePalette{ink_color, with_alpha(ink_color, alpha_percent)};
}

char to_ascii_lowercase_char(char character) {
    if (character >= 'A' && character <= 'Z') {
        return static_cast<char>(character - 'A' + 'a');
    }
    return character;
}

bool compare_theme_filenames(std::string_view left_name, std::string_view right_name) {
    const std::size_t common_length = std::min(left_name.size(), right_name.size());
    for (std::size_t position = 0; position < common_length; ++position) {
        const char left_lower = to_ascii_lowercase_char(left_name[position]);
        const char right_lower = to_ascii_lowercase_char(right_name[position]);
        if (left_lower != right_lower) {
            return left_lower < right_lower;
        }
    }
    if (left_name.size() != right_name.size()) {
        return left_name.size() < right_name.size();
    }
    return left_name < right_name;
}

PaletteBuildResult read_and_build_theme_file(const std::filesystem::path& file_path) {
    std::ifstream input_stream(file_path, std::ios::in | std::ios::binary);
    if (!input_stream.is_open()) {
        return PaletteBuildResult{
            std::nullopt,
            "Couldn't read the theme file: " + file_path.filename().string()};
    }

    std::string file_contents;
    std::error_code size_error;
    const auto reported_size = std::filesystem::file_size(file_path, size_error);
    if (!size_error && reported_size > 0) {
        file_contents.reserve(static_cast<std::size_t>(reported_size));
    }
    file_contents.assign(
        std::istreambuf_iterator<char>(input_stream), std::istreambuf_iterator<char>());
    if (!input_stream.good() && !input_stream.eof()) {
        return PaletteBuildResult{
            std::nullopt,
            "Couldn't read the theme file: " + file_path.filename().string()};
    }

    const ThemeParseResult parse_result = parse_ghostty_theme(file_contents);
    if (!parse_result.ok()) {
        return PaletteBuildResult{std::nullopt, parse_result.error};
    }
    return derive_palette(*parse_result.theme);
}

}  // namespace

float relative_luminance(RgbHex color) {
    const float red_channel =
        static_cast<float>((color.rgb >> 16) & 0xFFu) / kWcagContrast.channel_divisor;
    const float green_channel =
        static_cast<float>((color.rgb >> 8) & 0xFFu) / kWcagContrast.channel_divisor;
    const float blue_channel =
        static_cast<float>(color.rgb & 0xFFu) / kWcagContrast.channel_divisor;
    return kWcagContrast.red_luminance_weight * linearize_srgb_channel(red_channel) +
           kWcagContrast.green_luminance_weight * linearize_srgb_channel(green_channel) +
           kWcagContrast.blue_luminance_weight * linearize_srgb_channel(blue_channel);
}

float contrast_ratio(RgbHex first_color, RgbHex second_color) {
    return contrast_ratio_from_luminance(
        relative_luminance(first_color), relative_luminance(second_color));
}

std::filesystem::path default_themes_dir() {
    if (const char* xdg_config = std::getenv("XDG_CONFIG_HOME");
        xdg_config && *xdg_config != '\0') {
        return std::filesystem::path(xdg_config) / "cowriter" / "themes";
    }
    if (const char* home_directory = std::getenv("HOME");
        home_directory && *home_directory != '\0') {
        return std::filesystem::path(home_directory) / ".config" / "cowriter" / "themes";
    }
    return "themes";
}

ThemeParseResult parse_ghostty_theme(std::string_view text) {
    std::string_view remaining_text = text;
    if (remaining_text.starts_with(kUtf8Bom)) {
        remaining_text.remove_prefix(kUtf8Bom.size());
    }

    TerminalTheme terminal_theme;
    std::size_t line_number = 0;
    std::size_t line_start = 0;

    while (line_start < remaining_text.size()) {
        ++line_number;
        const std::size_t newline_position = remaining_text.find('\n', line_start);
        const std::string_view raw_line =
            newline_position == std::string_view::npos
                ? remaining_text.substr(line_start)
                : remaining_text.substr(line_start, newline_position - line_start);
        line_start = newline_position == std::string_view::npos ? remaining_text.size()
                                                                : newline_position + 1;

        const std::string_view trimmed_line = trim_whitespace(raw_line);
        if (trimmed_line.empty() || trimmed_line.front() == '#') {
            continue;
        }

        const std::size_t equals_position = trimmed_line.find('=');
        if (equals_position == std::string_view::npos) {
            return ThemeParseResult{std::nullopt, format_line_error(line_number, trimmed_line)};
        }

        const std::string_view setting_key =
            trim_trailing_whitespace(trimmed_line.substr(0, equals_position));
        const std::string_view setting_value =
            trim_leading_whitespace(trimmed_line.substr(equals_position + 1));

        if (setting_key == "palette") {
            const std::size_t palette_equals = setting_value.find('=');
            if (palette_equals == std::string_view::npos) {
                return ThemeParseResult{std::nullopt, format_line_error(line_number, trimmed_line)};
            }
            const auto palette_index = parse_trimmed_unsigned_index(
                trim_trailing_whitespace(setting_value.substr(0, palette_equals)));
            if (!palette_index.has_value() ||
                *palette_index > kAnsiConfig.ghostty_max_palette_index) {
                return ThemeParseResult{std::nullopt, format_line_error(line_number, trimmed_line)};
            }
            const auto parsed_color = parse_trimmed_hex_color(
                trim_leading_whitespace(setting_value.substr(palette_equals + 1)));
            if (!parsed_color.has_value()) {
                return ThemeParseResult{std::nullopt, format_line_error(line_number, trimmed_line)};
            }
            if (*palette_index < kAnsiConfig.ansi_color_count) {
                terminal_theme.ansi[*palette_index] = *parsed_color;
            }
            continue;
        }

        std::optional<RgbHex>* target_slot = nullptr;
        if (setting_key == "background") {
            target_slot = &terminal_theme.background;
        } else if (setting_key == "foreground") {
            target_slot = &terminal_theme.foreground;
        } else if (setting_key == "selection-background") {
            target_slot = &terminal_theme.selection_background;
        } else if (setting_key == "cursor-color" || setting_key == "cursor") {
            target_slot = &terminal_theme.cursor;
        } else {
            continue;
        }

        const auto parsed_color = parse_trimmed_hex_color(setting_value);
        if (!parsed_color.has_value()) {
            return ThemeParseResult{std::nullopt, format_line_error(line_number, trimmed_line)};
        }
        *target_slot = *parsed_color;
    }

    if (!terminal_theme.background.has_value() || !terminal_theme.foreground.has_value()) {
        return ThemeParseResult{
            std::nullopt,
            "It needs both a background and a foreground colour."};
    }

    return ThemeParseResult{terminal_theme, std::nullopt};
}

PaletteBuildResult derive_palette(const TerminalTheme& terminal_theme) {
    if (!terminal_theme.background.has_value() || !terminal_theme.foreground.has_value()) {
        return PaletteBuildResult{
            std::nullopt,
            "It needs both a background and a foreground colour."};
    }

    const RgbHex background = *terminal_theme.background;
    const RgbHex foreground = *terminal_theme.foreground;
    const float background_luminance = relative_luminance(background);
    const float foreground_luminance = relative_luminance(foreground);
    const bool is_dark = background_luminance < foreground_luminance;
    const Palette base_palette = is_dark ? Palette::dark_palette() : Palette::light_palette();

    const RgbHex accent = select_readable_ansi(
        terminal_theme, kAnsiConfig.accent_candidates, background_luminance, base_palette.accent);
    const float accent_luminance = relative_luminance(accent);
    const RgbHex accent_ink =
        contrast_ratio_from_luminance(accent_luminance, background_luminance) >=
                contrast_ratio_from_luminance(accent_luminance, foreground_luminance)
            ? background
            : foreground;
    const RgbHex danger = select_readable_ansi(
        terminal_theme, kAnsiConfig.danger_candidates, background_luminance, base_palette.danger);

    const RgbHex spelling_ink = select_readable_ansi(
        terminal_theme,
        kAnsiConfig.spelling_candidates,
        background_luminance,
        base_palette.spelling.ink);
    const RgbHex grammar_ink = select_readable_ansi(
        terminal_theme,
        kAnsiConfig.grammar_candidates,
        background_luminance,
        base_palette.grammar.ink);
    const RgbHex claim_ink = select_readable_ansi(
        terminal_theme, kAnsiConfig.claim_candidates, background_luminance, base_palette.claim.ink);
    const RgbHex style_ink = select_ansi_or_fallback(
        terminal_theme, kAnsiConfig.style_index, base_palette.style.ink);
    const RgbHex source_ink = select_readable_ansi(
        terminal_theme,
        kAnsiConfig.source_candidates,
        background_luminance,
        base_palette.source.ink);

    Palette derived_palette{
        .dark = is_dark,
        .bg = background,
        .sidebar = mix_rgb(
            background,
            kPureBlack,
            is_dark ? kPaletteBlends.sidebar_dark : kPaletteBlends.sidebar_light),
        .elevated = mix_rgb(background, foreground, kPaletteBlends.elevated),
        .hover = mix_rgb(background, foreground, kPaletteBlends.hover),
        .active = mix_rgb(background, foreground, kPaletteBlends.active),
        .border = mix_rgb(background, foreground, kPaletteBlends.border),
        .border_soft = mix_rgb(background, foreground, kPaletteBlends.border_soft),
        .text = foreground,
        .text_2 = mix_rgb(background, foreground, kPaletteBlends.text_secondary),
        .text_3 = mix_rgb(background, foreground, kPaletteBlends.text_tertiary),
        .focus = accent,
        .accent = accent,
        .accent_ink = accent_ink,
        .danger = danger,
        .danger_surface = mix_rgb(background, danger, kPaletteBlends.danger_surface),
        .danger_border = mix_rgb(background, danger, kPaletteBlends.danger_border),
        .status_running = accent,
        .status_completed = select_readable_ansi(
            terminal_theme,
            kAnsiConfig.completed_candidates,
            background_luminance,
            base_palette.status_completed),
        .status_failed = danger,
        .status_pending = mix_rgb(background, foreground, kPaletteBlends.status_pending),
        .status_warning = select_readable_ansi(
            terminal_theme,
            kAnsiConfig.warning_candidates,
            background_luminance,
            base_palette.status_warning),
        .field_bg = background,
        .field_border = mix_rgb(background, foreground, kPaletteBlends.field_border),
        .field_border_hover = mix_rgb(background, foreground, kPaletteBlends.field_border_hover),
        .wordmark = foreground,
        .dialog = mix_rgb(background, foreground, kPaletteBlends.dialog),
        .dialog_border = mix_rgb(background, foreground, kPaletteBlends.dialog_border),
        .spelling = make_issue_palette(spelling_ink, kIssueAlphaPercent.spelling),
        .grammar = make_issue_palette(grammar_ink, kIssueAlphaPercent.grammar),
        .claim = make_issue_palette(claim_ink, kIssueAlphaPercent.claim),
        .style = make_issue_palette(style_ink, kIssueAlphaPercent.style),
        .source = make_issue_palette(source_ink, kIssueAlphaPercent.source),
    };

    return PaletteBuildResult{derived_palette, std::nullopt};
}

std::vector<ThemeFileEntry> load_themes_from_dir(const std::filesystem::path& themes_dir) {
    std::vector<ThemeFileEntry> theme_entries;
    if (themes_dir.empty()) {
        return theme_entries;
    }

    std::error_code filesystem_error;
    if (!std::filesystem::is_directory(themes_dir, filesystem_error) || filesystem_error) {
        return theme_entries;
    }

    std::filesystem::directory_iterator directory_iterator(themes_dir, filesystem_error);
    if (filesystem_error) {
        return theme_entries;
    }

    for (const auto& directory_entry : directory_iterator) {
        std::error_code entry_error;
        if (!directory_entry.is_regular_file(entry_error) || entry_error) {
            continue;
        }
        const std::string filename = directory_entry.path().filename().string();
        if (filename.empty() || filename.front() == '.') {
            continue;
        }
        theme_entries.push_back(
            ThemeFileEntry{filename, read_and_build_theme_file(directory_entry.path())});
    }

    std::sort(
        theme_entries.begin(),
        theme_entries.end(),
        [](const ThemeFileEntry& left_entry, const ThemeFileEntry& right_entry) {
            return compare_theme_filenames(left_entry.name, right_entry.name);
        });

    return theme_entries;
}

}  // namespace cowriter::custom_theme
