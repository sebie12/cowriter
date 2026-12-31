#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace cowriter {

inline constexpr std::array<float, 11> kZoomSteps = {
    0.5f, 0.67f, 0.75f, 0.8f, 0.9f, 1.0f, 1.1f, 1.25f, 1.5f, 1.75f, 2.0f};

struct DesktopPrefs {
    std::optional<std::string> last_project_id;
    std::optional<std::int64_t> last_connection_id;
    std::optional<std::string> last_model_id;
    std::string appearance = "dark";      // "dark" | "light" | "system"
    std::string editor_theme = "white";   // "white" | "sepia" | "dark" | "match_app"
    bool chat_stats_open = false;
    bool sidebar_collapsed = false;
    float sidebar_ratio = 0.21f;
    float zoom = 1.0f;

    bool operator==(const DesktopPrefs&) const = default;
};

float step_zoom(float current_zoom, int direction) noexcept;

std::filesystem::path default_prefs_path();
DesktopPrefs load_prefs(const std::filesystem::path& file_path = default_prefs_path());
bool save_prefs(const DesktopPrefs& preferences,
                const std::filesystem::path& file_path = default_prefs_path());

}  // namespace cowriter
