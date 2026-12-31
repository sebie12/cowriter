#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cowriter {

struct RgbHex {
    std::uint32_t rgb = 0;
    std::uint8_t alpha = 255;

    bool operator==(const RgbHex&) const = default;
};

struct IssuePalette {
    RgbHex ink;
    RgbHex background;
};

constexpr RgbHex with_alpha(RgbHex color, std::uint8_t percent) {
    const std::uint8_t clamped_percent = percent > 100 ? 100 : percent;
    return RgbHex{color.rgb, static_cast<std::uint8_t>(clamped_percent * 255 / 100)};
}

RgbHex mix_rgb(RgbHex first_color, RgbHex second_color, float weight);

enum class EditorThemeChoice {
    White,
    Sepia,
    Dark,
    MatchApp,
};

const char* editor_theme_label(EditorThemeChoice choice) noexcept;
const char* editor_theme_short_label(EditorThemeChoice choice) noexcept;

enum class ThemeChoiceKind {
    System,
    Light,
    Dark,
    Custom,
};

struct Palette {
    bool dark = true;
    RgbHex bg;
    RgbHex sidebar;
    RgbHex elevated;
    RgbHex hover;
    RgbHex active;
    RgbHex border;
    RgbHex border_soft;
    RgbHex text;
    RgbHex text_2;
    RgbHex text_3;
    RgbHex focus;
    RgbHex accent;
    RgbHex accent_ink;
    RgbHex danger;
    RgbHex danger_surface;
    RgbHex danger_border;
    RgbHex status_running;
    RgbHex status_completed;
    RgbHex status_failed;
    RgbHex status_pending;
    RgbHex status_warning;
    RgbHex field_bg;
    RgbHex field_border;
    RgbHex field_border_hover;
    RgbHex wordmark;
    RgbHex close_hover = RgbHex{0xc4473f, 255};
    RgbHex close_hover_ink = RgbHex{0xffffff, 255};
    RgbHex dialog;
    RgbHex dialog_border;
    IssuePalette spelling;
    IssuePalette grammar;
    IssuePalette claim;
    IssuePalette style;
    IssuePalette source;

    static Palette dark_palette();
    static Palette light_palette();
    static Palette editor_white();
    static Palette editor_sepia();
    static Palette for_editor(EditorThemeChoice choice, const Palette& app_palette);

    RgbHex accent_surface() const;
    RgbHex warning_surface() const;
    RgbHex warning_border() const;
    RgbHex shadow_color() const;
    RgbHex border_alpha() const;
    RgbHex border_alpha_strong() const;
};

float ease_out_quint(float progress) noexcept;
float ease_out_expo(float progress) noexcept;
std::string resolve_serif_family(const std::vector<std::string>& available_families);

namespace metrics {
inline constexpr std::string_view kUiFont = "SN Pro";
inline constexpr std::string_view kProseFont = "Atkinson Hyperlegible";
inline constexpr std::string_view kWordmarkFont = "Miniver";

inline constexpr float kRadiusSm = 5.0f;
inline constexpr float kRadiusControl = 7.0f;
inline constexpr float kRadiusMd = 8.0f;
inline constexpr float kRadiusPane = 10.0f;
inline constexpr float kRadiusLg = 12.0f;
inline constexpr float kRadiusCard = 14.0f;
inline constexpr float kHeaderHeight = 42.0f;
inline constexpr float kSidebarWidth = 248.0f;
inline constexpr float kSidebarRailWidth = 56.0f;
inline constexpr float kSidebarAutoCollapseWidth = 900.0f;
inline constexpr int kHoverTransitionMs = 120;
inline constexpr int kPanelTransitionMs = 160;
}  // namespace metrics

}  // namespace cowriter
