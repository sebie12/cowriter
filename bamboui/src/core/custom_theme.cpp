#include "core/custom_theme.hpp"

#include <cstdlib>

namespace cowriter::custom_theme {

std::filesystem::path default_themes_dir() {
    if (const char* xdg_config = std::getenv("XDG_CONFIG_HOME");
        xdg_config && *xdg_config != '\0') {
        return std::filesystem::path(xdg_config) / "cowriter" / "themes";
    }
    if (const char* home_dir = std::getenv("HOME"); home_dir && *home_dir != '\0') {
        return std::filesystem::path(home_dir) / ".config" / "cowriter" / "themes";
    }
    return "themes";
}

ThemeParseResult parse_ghostty_theme(std::string_view) {
    return ThemeParseResult{std::nullopt, "not implemented"};
}

PaletteBuildResult derive_palette(const TerminalTheme&) {
    return PaletteBuildResult{std::nullopt, "not implemented"};
}

std::vector<ThemeFileEntry> load_themes_from_dir(const std::filesystem::path&) { return {}; }

}  // namespace cowriter::custom_theme
