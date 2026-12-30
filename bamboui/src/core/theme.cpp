#include "core/theme.hpp"

namespace cowriter {

namespace {
constexpr RgbHex hex(std::uint32_t value) { return RgbHex{value, 255}; }
constexpr RgbHex hex_alpha(std::uint32_t value, std::uint8_t pct) {
    return RgbHex{value, static_cast<std::uint8_t>(pct * 255 / 100)};
}
}  // namespace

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
        .dialog = hex(0xffffff),
        .dialog_border = hex(0xd4d4da),
        .spelling = {hex(0x1f63d6), hex_alpha(0x1f63d6, 12)},
        .grammar = {hex(0x7a45cf), hex_alpha(0x7a45cf, 10)},
        .claim = {hex(0xa87400), hex_alpha(0xffc400, 30)},
        .style = {hex(0x66666f), hex_alpha(0x66666f, 8)},
        .source = {hex(0x1f6b3b), hex_alpha(0x2e9e57, 14)},
    };
}

}  // namespace cowriter
