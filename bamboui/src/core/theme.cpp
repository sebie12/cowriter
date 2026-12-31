#include "core/theme.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "core/text_utils.hpp"

namespace cowriter {

namespace {
constexpr RgbHex hex(std::uint32_t value) { return RgbHex{value, 255}; }
constexpr RgbHex hex_alpha(std::uint32_t value, std::uint8_t alpha_percent) {
    return with_alpha(RgbHex{value, 255}, alpha_percent);
}
}  // namespace

const char* editor_theme_label(EditorThemeChoice choice) noexcept {
    switch (choice) {
        case EditorThemeChoice::White: return "White";
        case EditorThemeChoice::Sepia: return "Warm paper";
        case EditorThemeChoice::Dark: return "Dark";
        case EditorThemeChoice::MatchApp: return "Match app";
    }
    return "White";
}

const char* editor_theme_short_label(EditorThemeChoice choice) noexcept {
    switch (choice) {
        case EditorThemeChoice::White: return "White";
        case EditorThemeChoice::Sepia: return "Warm";
        case EditorThemeChoice::Dark: return "Dark";
        case EditorThemeChoice::MatchApp: return "App";
    }
    return "White";
}

float ease_out_quint(float progress) noexcept {
    const float clamped = std::clamp(progress, 0.0f, 1.0f);
    const float inverse = 1.0f - clamped;
    return 1.0f - inverse * inverse * inverse * inverse * inverse;
}

float ease_out_expo(float progress) noexcept {
    if (progress >= 1.0f) return 1.0f;
    if (progress <= 0.0f) return 0.0f;
    return 1.0f - std::pow(2.0f, -10.0f * progress);
}

std::string resolve_serif_family(const std::vector<std::string>& available_families) {
    static constexpr std::array<std::string_view, 8> kCandidates = {
        "Times New Roman",
        "Times",
        "Liberation Serif",
        "Nimbus Roman",
        "TeX Gyre Termes",
        "Noto Serif",
        "DejaVu Serif",
        "Georgia",
    };
    for (const std::string_view candidate : kCandidates) {
        for (const std::string& family : available_families) {
            if (TextUtils::equals_ignore_case_ascii(family, candidate)) {
                return family;
            }
        }
    }
    return std::string(metrics::kProseFont);
}

RgbHex mix_rgb(RgbHex first_color, RgbHex second_color, float weight) {
    const float clamped_weight = std::clamp(weight, 0.0f, 1.0f);
    auto blend_channel = [clamped_weight](
                             std::uint32_t first_channel,
                             std::uint32_t second_channel) -> std::uint32_t {
        const float interpolated =
            static_cast<float>(first_channel) +
            (static_cast<float>(second_channel) - static_cast<float>(first_channel)) *
                clamped_weight;
        return static_cast<std::uint32_t>(std::clamp(std::lround(interpolated), 0L, 255L));
    };
    const std::uint32_t red =
        blend_channel((first_color.rgb >> 16) & 0xFFu, (second_color.rgb >> 16) & 0xFFu);
    const std::uint32_t green =
        blend_channel((first_color.rgb >> 8) & 0xFFu, (second_color.rgb >> 8) & 0xFFu);
    const std::uint32_t blue =
        blend_channel(first_color.rgb & 0xFFu, second_color.rgb & 0xFFu);
    const std::uint8_t alpha =
        static_cast<std::uint8_t>(blend_channel(first_color.alpha, second_color.alpha));
    return RgbHex{(red << 16) | (green << 8) | blue, alpha};
}

Palette Palette::dark_palette() {
    return Palette{
        .dark = true,
        .bg = hex(0x171719),
        .sidebar = hex(0x111113),
        .elevated = hex(0x202023),
        .hover = hex(0x27272b),
        .active = hex(0x2d2d32),
        .border = hex(0x303036),
        .border_soft = hex(0x28282d),
        .text = hex(0xe7e7e9),
        .text_2 = hex(0xb2b2ba),
        .text_3 = hex(0x92929c),
        .focus = hex(0x9bbcff),
        .accent = hex(0x9bbcff),
        .accent_ink = hex(0x111113),
        .danger = hex(0xe2a0a0),
        .danger_surface = hex(0x291b1e),
        .danger_border = hex(0x623b40),
        .status_running = hex(0xa8c7ff),
        .status_completed = hex(0x91d5a4),
        .status_failed = hex(0xe2a0a0),
        .status_pending = hex(0xb2b2ba),
        .status_warning = hex(0xe3c27a),
        .field_bg = hex(0x171719),
        .field_border = hex(0x71717c),
        .field_border_hover = hex(0x8a8a95),
        .wordmark = hex(0xf3f3f4),
        .close_hover = hex(0xc4473f),
        .close_hover_ink = hex(0xffffff),
        .dialog = hex(0x1b1b1e),
        .dialog_border = hex(0x38383f),
        .spelling = {hex(0x78aeff), hex_alpha(0x78aeff, 16)},
        .grammar = {hex(0xc7a2ff), hex_alpha(0xc7a2ff, 14)},
        .claim = {hex(0xf2c94c), hex_alpha(0xf2c94c, 18)},
        .style = {hex(0xa0a0aa), hex_alpha(0xa0a0aa, 10)},
        .source = {hex(0x91d5a4), hex_alpha(0x91d5a4, 14)},
    };
}

Palette Palette::light_palette() {
    return Palette{
        .dark = false,
        .bg = hex(0xf5f5f7),
        .sidebar = hex(0xeeeef1),
        .elevated = hex(0xffffff),
        .hover = hex(0xe3e3e8),
        .active = hex(0xd9d9e0),
        .border = hex(0xc8c8d0),
        .border_soft = hex(0xd8d8de),
        .text = hex(0x242428),
        .text_2 = hex(0x494952),
        .text_3 = hex(0x5f5f69),
        .focus = hex(0x076bd8),
        .accent = hex(0x1f63d6),
        .accent_ink = hex(0xffffff),
        .danger = hex(0xa12c35),
        .danger_surface = hex(0xfbeff0),
        .danger_border = hex(0xe3b8bc),
        .status_running = hex(0x245ea8),
        .status_completed = hex(0x1f6b3b),
        .status_failed = hex(0xa12c35),
        .status_pending = hex(0x5f5f69),
        .status_warning = hex(0x85590a),
        .field_bg = hex(0xf5f5f7),
        .field_border = hex(0x8a8a94),
        .field_border_hover = hex(0x6e6e78),
        .wordmark = hex(0x242428),
        .close_hover = hex(0xc4473f),
        .close_hover_ink = hex(0xffffff),
        .dialog = hex(0xffffff),
        .dialog_border = hex(0xd4d4da),
        .spelling = {hex(0x1f63d6), hex_alpha(0x1f63d6, 12)},
        .grammar = {hex(0x7a45cf), hex_alpha(0x7a45cf, 10)},
        .claim = {hex(0xa87400), hex_alpha(0xffc400, 30)},
        .style = {hex(0x66666f), hex_alpha(0x66666f, 8)},
        .source = {hex(0x1f6b3b), hex_alpha(0x2e9e57, 14)},
    };
}

Palette Palette::editor_white() {
    Palette palette = light_palette();
    palette.bg = hex(0xffffff);
    palette.sidebar = hex(0xf6f6f8);
    palette.elevated = hex(0xffffff);
    palette.hover = hex(0xededf1);
    palette.active = hex(0xe2e2e8);
    palette.border = hex(0xd4d4dc);
    palette.border_soft = hex(0xe8e8ee);
    palette.text = hex(0x1a1a1e);
    palette.text_2 = hex(0x45454e);
    palette.text_3 = hex(0x70707c);
    palette.focus = hex(0x2563eb);
    palette.accent = hex(0x1d4ed8);
    palette.accent_ink = hex(0xffffff);
    palette.status_running = hex(0x2563eb);
    palette.status_completed = hex(0x15803d);
    palette.status_warning = hex(0xb45309);
    return palette;
}

Palette Palette::editor_sepia() {
    Palette palette = light_palette();
    palette.bg = hex(0xfaf6ee);
    palette.sidebar = hex(0xf2ece0);
    palette.elevated = hex(0xfffdf9);
    palette.hover = hex(0xeae2d2);
    palette.active = hex(0xdfd5c1);
    palette.border = hex(0xd5cab6);
    palette.border_soft = hex(0xe6dece);
    palette.text = hex(0x29231b);
    palette.text_2 = hex(0x554b3e);
    palette.text_3 = hex(0x807362);
    palette.focus = hex(0x9a5b13);
    palette.accent = hex(0x8c4f0f);
    palette.accent_ink = hex(0xffffff);
    palette.status_running = hex(0x8c4f0f);
    palette.status_completed = hex(0x2f6b3c);
    palette.status_warning = hex(0xa15c07);
    return palette;
}

Palette Palette::for_editor(EditorThemeChoice choice, const Palette& app_palette) {
    switch (choice) {
        case EditorThemeChoice::White: return editor_white();
        case EditorThemeChoice::Sepia: return editor_sepia();
        case EditorThemeChoice::Dark: return dark_palette();
        case EditorThemeChoice::MatchApp: return app_palette;
    }
    return editor_white();
}

RgbHex Palette::accent_surface() const {
    return mix_rgb(sidebar, accent, 0.14f);
}

RgbHex Palette::warning_surface() const {
    return with_alpha(status_warning, 8);
}

RgbHex Palette::warning_border() const {
    return with_alpha(status_warning, 45);
}

RgbHex Palette::shadow_color() const {
    return dark ? hex_alpha(0x000000, 32) : hex_alpha(0x000000, 16);
}

RgbHex Palette::border_alpha() const {
    return dark ? hex_alpha(0xffffff, 8) : hex_alpha(0x000000, 9);
}

RgbHex Palette::border_alpha_strong() const {
    return dark ? hex_alpha(0xffffff, 13) : hex_alpha(0x000000, 15);
}

}  // namespace cowriter
