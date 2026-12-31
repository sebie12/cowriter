#pragma once

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/theme.hpp"

namespace cowriter::custom_theme {

struct TerminalTheme {
    std::optional<RgbHex> background;
    std::optional<RgbHex> foreground;
    std::optional<RgbHex> selection_background;
    std::optional<RgbHex> cursor;
    std::array<std::optional<RgbHex>, 16> ansi{};

    bool operator==(const TerminalTheme&) const = default;
};

struct ThemeParseResult {
    std::optional<TerminalTheme> theme;
    std::optional<std::string> error;
    bool ok() const { return theme.has_value() && !error.has_value(); }
};

struct PaletteBuildResult {
    std::optional<Palette> palette;
    std::optional<std::string> error;
    bool ok() const { return palette.has_value() && !error.has_value(); }
};

struct ThemeFileEntry {
    std::string name;
    PaletteBuildResult result;
};

float relative_luminance(RgbHex color);
float contrast_ratio(RgbHex first_color, RgbHex second_color);

std::filesystem::path default_themes_dir();
ThemeParseResult parse_ghostty_theme(std::string_view text);
PaletteBuildResult derive_palette(const TerminalTheme& terminal_theme);
std::vector<ThemeFileEntry> load_themes_from_dir(
    const std::filesystem::path& themes_dir = default_themes_dir());

}  // namespace cowriter::custom_theme
