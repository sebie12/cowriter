#include "ui/shell.hpp"

#include <bamboo/components/resize/ResizeApi.hpp>

#include "ui/chat_view.hpp"
#include "ui/landing.hpp"
#include "ui/settings_view.hpp"
#include "ui/sidebar.hpp"

namespace cowriter::ui {

namespace {
bamboo::Color to_color(RgbHex c) {
    if (c.alpha == 255) {
        return bamboo::rgb(c.rgb);
    }
    return bamboo::rgba(c.rgb, c.alpha);
}
}  // namespace

bamboo::Theme make_bamboo_theme(const Palette& p) {
    bamboo::Theme theme = p.dark ? bamboo::Theme::dark() : bamboo::Theme::light();
    theme.bg = to_color(p.bg);
    theme.surface = to_color(p.elevated);
    theme.surface_alt = to_color(p.sidebar);
    theme.fg = to_color(p.text);
    theme.fg_muted = to_color(p.text_3);
    theme.border = to_color(p.border);
    theme.primary = to_color(p.accent);
    theme.primary_fg = to_color(p.accent_ink);
    theme.danger = to_color(p.danger);
    theme.success = to_color(p.status_completed);
    return theme;
}

bamboo::Element build_shell(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    WorkspaceTab tab;
    Palette pal;
    bool collapsed = false;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        tab = state.settings_open ? WorkspaceTab::Settings : state.active_tab;
        pal = state.palette();
        collapsed = state.sidebar_collapsed;
    }

    Element root = div().flex().size_full().bg(to_color(pal.bg));

    if (!collapsed) {
        root.child(build_sidebar(ui, state));
        resize::ResizeProps bar;
        bar.axis = resize::ResizeAxis::Horizontal;
        bar.handle = resize::ResizeHandle::Hairline;
        bar.thickness = 6.0f;
        bar.line_thickness = 1.0f;
        bar.line_color = "border";
        bar.ratio = 0.21f;
        bar.min_a = 180.0f;
        bar.min_b = 520.0f;
        bar.radius = 0.0f;
        bar.key = "cowriter_sidebar_split";
        root.child(resize::build(bar, ui));
    }

    Element content = div().flex_col().grow(1.0f).basis(px(0.0f)).bg(to_color(pal.bg));
    switch (tab) {
        case WorkspaceTab::Chat:
            content.child(build_chat_view(ui, state));
            break;
        case WorkspaceTab::Settings:
            content.child(build_settings_view(ui, state));
            break;
        case WorkspaceTab::Landing:
        default:
            content.child(build_landing(ui, state));
            break;
    }
    root.child(content);
    return root;
}

}  // namespace cowriter::ui
