#include "core/prefs.hpp"

#include <cstdlib>

namespace cowriter {

std::filesystem::path default_prefs_path() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg != '\0') {
        return std::filesystem::path(xdg) / "cowriter" / "desktop-prefs.json";
    }
    if (const char* home = std::getenv("HOME"); home && *home != '\0') {
        return std::filesystem::path(home) / ".config" / "cowriter" / "desktop-prefs.json";
    }
    return "desktop-prefs.json";
}

DesktopPrefs load_prefs(const std::filesystem::path&) { return DesktopPrefs{}; }
bool save_prefs(const DesktopPrefs&, const std::filesystem::path&) { return false; }

}  // namespace cowriter
