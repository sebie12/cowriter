#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace cowriter {

struct DesktopPrefs {
    std::optional<std::string> last_project_id;
    std::optional<std::int64_t> last_connection_id;
    std::optional<std::string> last_model_id;
    std::string appearance = "dark";  // "dark" | "light" | "system"
    bool sidebar_collapsed = false;
    float sidebar_ratio = 0.21f;

    bool operator==(const DesktopPrefs&) const = default;
};

std::filesystem::path default_prefs_path();
DesktopPrefs load_prefs(const std::filesystem::path& file_path = default_prefs_path());
bool save_prefs(const DesktopPrefs& preferences,
                const std::filesystem::path& file_path = default_prefs_path());

}  // namespace cowriter
