#pragma once

#include <cstdint>

namespace cowriter {

struct RgbHex {
    std::uint32_t rgb = 0;
    std::uint8_t alpha = 255;
};

struct IssuePalette {
    RgbHex ink;
    RgbHex background;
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
    RgbHex dialog;
    RgbHex dialog_border;
    IssuePalette spelling;
    IssuePalette grammar;
    IssuePalette claim;
    IssuePalette style;
    IssuePalette source;

    static Palette dark_palette();
    static Palette light_palette();
};

namespace metrics {
inline constexpr float kRadiusSm = 5.0f;
inline constexpr float kRadiusControl = 7.0f;
inline constexpr float kRadiusMd = 8.0f;
inline constexpr float kRadiusPane = 10.0f;
inline constexpr float kRadiusLg = 12.0f;
inline constexpr float kRadiusCard = 14.0f;
inline constexpr float kHeaderHeight = 42.0f;
inline constexpr float kSidebarWidth = 248.0f;
inline constexpr float kSidebarRailWidth = 56.0f;
}  // namespace metrics

}  // namespace cowriter
