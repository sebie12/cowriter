#include "ui/settings_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/custom_theme.hpp"
#include "core/prefs.hpp"
#include "core/providers.hpp"
#include "core/text_utils.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct SettingsLayoutConfig {
    float stage_padding = 24.0f;
    float stage_max_width = 840.0f;
    float stage_max_width_with_panel = 1180.0f;
    float sidebar_width = 190.0f;
    float provider_panel_width = 340.0f;
    float content_padding_top = 28.0f;
    float content_padding_x = 30.0f;
    float content_padding_bottom = 30.0f;
    float text_field_height = 36.0f;
    float text_field_padding_x = 12.0f;
    float text_field_font_size = 13.5f;
    float poll_interval_seconds = 0.05f;
    const char* poll_armed_state_key = "cowriter.settings.poll_armed";
    const char* active_section_state_key = "cowriter.settings.section";
    const char* panel_provider_state_key = "cowriter.settings.panel_provider";
    const char* gemini_auth_method_state_key = "cowriter.settings.gemini_auth_method";
    const char* confirm_disconnect_state_key = "cowriter.settings.confirm_disconnect";
    const char* models_more_open_state_key = "cowriter.settings.models_more_open";
    const char* settings_scroll_key = "cowriter_settings_scroll";
};

inline constexpr SettingsLayoutConfig kSettingsLayoutConfig{};

namespace settings_icons {
inline constexpr const char* kData =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><ellipse cx="8" cy="4" rx="5" ry="2" stroke="#fff" stroke-width="1.3"/><path d="M3 4v4c0 1.1 2.24 2 5 2s5-.9 5-2V4M3 8v4c0 1.1 2.24 2 5 2s5-.9 5-2V8" stroke="#fff" stroke-width="1.3"/></svg>)";
inline constexpr const char* kCheck =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m3.5 8.2 3 3 6-6.2" stroke="#fff" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kChevronDown =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m4 6 4 4 4-4" stroke="#fff" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kTrash =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M3 4.5h10M6 4.5V3h4v1.5M4.5 4.5l.6 8.5h5.8l.6-8.5" stroke="#fff" stroke-width="1.3" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
}  // namespace settings_icons

struct AppearanceSessionCache {
    std::mutex mutex;
    bool prefs_loaded = false;
    bool custom_themes_loaded = false;
    ThemeChoiceKind theme_choice = ThemeChoiceKind::Dark;
    std::string custom_theme_name;
    EditorThemeChoice editor_theme_choice = EditorThemeChoice::MatchApp;
    std::optional<Palette> active_custom_palette;
    std::vector<custom_theme::ThemeFileEntry> custom_themes;
    std::string custom_theme_path_input;
    std::optional<std::string> custom_theme_error;
};

AppearanceSessionCache& appearance_cache() {
    static AppearanceSessionCache instance;
    return instance;
}

std::atomic<int> g_openai_input_round{0};
std::atomic<int> g_gemini_input_round{0};
std::atomic<int> g_custom_theme_input_round{0};
std::atomic<std::uint64_t> g_last_painted_settings_revision{0};

bool detect_system_dark_mode() {
    if (const char* gtk_theme = std::getenv("GTK_THEME"); gtk_theme && *gtk_theme != '\0') {
        const std::string lower_theme = TextUtils::to_lower_ascii(gtk_theme);
        if (lower_theme.find("light") != std::string::npos) {
            return false;
        }
        if (lower_theme.find("dark") != std::string::npos) {
            return true;
        }
    }
    return true;
}

void ensure_appearance_cache_loaded() {
    AppearanceSessionCache& cache = appearance_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (!cache.prefs_loaded) {
        const DesktopPrefs preferences = load_prefs();
        if (preferences.appearance == "system") {
            cache.theme_choice = ThemeChoiceKind::System;
        } else if (preferences.appearance == "light") {
            cache.theme_choice = ThemeChoiceKind::Light;
        } else {
            cache.theme_choice = ThemeChoiceKind::Dark;
        }
        cache.prefs_loaded = true;
    }
    if (!cache.custom_themes_loaded) {
        cache.custom_themes =
            custom_theme::load_themes_from_dir(custom_theme::default_themes_dir());
        cache.custom_themes_loaded = true;
    }
}

void save_current_preferences_locked(const AppState& state_locked) {
    DesktopPrefs preferences = load_prefs();
    ThemeChoiceKind current_choice = state_locked.dark_mode ? ThemeChoiceKind::Dark
                                                            : ThemeChoiceKind::Light;
    {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        if (cache.prefs_loaded) {
            current_choice = cache.theme_choice;
        }
    }
    if (current_choice == ThemeChoiceKind::System) {
        preferences.appearance = "system";
    } else if (current_choice == ThemeChoiceKind::Light) {
        preferences.appearance = "light";
    } else if (current_choice == ThemeChoiceKind::Dark) {
        preferences.appearance = "dark";
    } else {
        preferences.appearance = state_locked.dark_mode ? "dark" : "light";
    }
    preferences.sidebar_collapsed = state_locked.sidebar_collapsed;
    preferences.last_project_id = state_locked.selected_project_id;
    preferences.last_connection_id = state_locked.selected_connection_id;
    preferences.last_model_id = state_locked.selected_model_id;
    save_prefs(preferences);
}

void open_url_in_browser(const std::string& authorization_url) {
    const std::string trimmed_url = TextUtils::trim(authorization_url);
    if (trimmed_url.empty()) {
        return;
    }
    if (!trimmed_url.starts_with("http://") && !trimmed_url.starts_with("https://")) {
        return;
    }
    // Reject quotes/control characters before passing URL to shell launcher.
    for (const char character : trimmed_url) {
        const unsigned char byte_value = static_cast<unsigned char>(character);
        if (byte_value < 0x20 || character == '\'' || character == '\"' || character == '\\' ||
            character == '`' || character == '$') {
            return;
        }
    }
    const std::string command = "xdg-open '" + trimmed_url + "' >/dev/null 2>&1 &";
    const int exit_code = std::system(command.c_str());
    (void)exit_code;
}

void sync_provider_snapshot_to_app_state(
    AppState& app_state,
    const ProviderSnapshot& provider_snapshot,
    const std::optional<std::int64_t>& preferred_connection_id = std::nullopt) {
    std::lock_guard<std::mutex> lock(app_state.mu);
    if (!provider_snapshot.supported_providers.empty()) {
        app_state.supported_providers = provider_snapshot.supported_providers;
    }
    if (provider_snapshot.has_loaded) {
        app_state.connections = provider_snapshot.connections;
        app_state.models_by_connection = provider_snapshot.models_by_connection;
        ProviderController::resolve_selected_model(
            app_state.connections,
            app_state.models_by_connection,
            preferred_connection_id,
            app_state.selected_connection_id,
            app_state.selected_model_id);
        save_current_preferences_locked(app_state);
    }
    app_state.settings_busy = provider_snapshot.busy;
    app_state.settings_status_message = provider_snapshot.status_message;
    app_state.settings_error_message = provider_snapshot.error_message;
}

void arm_settings_poll(
    bamboo::Ui& ui, const std::shared_ptr<ProviderController>& provider_controller) {
    if (!provider_controller) {
        return;
    }
    const std::uint64_t current_revision = provider_controller->revision();
    const bool needs_poll =
        provider_controller->has_inflight_work() ||
        g_last_painted_settings_revision.load(std::memory_order_acquire) != current_revision;
    if (!needs_poll) {
        return;
    }
    if (ui.state().get_bool(kSettingsLayoutConfig.poll_armed_state_key, false)) {
        return;
    }
    ui.state().set_bool(kSettingsLayoutConfig.poll_armed_state_key, true);
    const std::uint64_t timer_id =
        ui.schedule_after(kSettingsLayoutConfig.poll_interval_seconds, [&ui]() {
            ui.state().set_bool(kSettingsLayoutConfig.poll_armed_state_key, false);
            ui.request_repaint();
        });
    if (timer_id == 0) {
        ui.state().set_bool(kSettingsLayoutConfig.poll_armed_state_key, false);
    }
}

bamboo::ShadowLayer make_dialog_shadow(const Palette& palette) {
    bamboo::ShadowLayer layer;
    layer.dx = 0.0f;
    layer.dy = 24.0f;
    layer.blur = 64.0f;
    layer.spread = 0.0f;
    layer.color = to_bamboo_color(palette.shadow_color());
    return layer;
}

const ProviderConnection* find_connection(
    const std::vector<ProviderConnection>& connections, const std::string& provider_id) {
    for (const auto& connection : connections) {
        if (connection.provider_id == provider_id) {
            return &connection;
        }
    }
    return nullptr;
}

const ProviderConnection* find_connection_by_id(
    const std::vector<ProviderConnection>& connections, std::int64_t connection_id) {
    for (const auto& connection : connections) {
        if (connection.id == connection_id) {
            return &connection;
        }
    }
    return nullptr;
}

enum class SettingsButtonKind {
    Primary,
    Accent,
    Secondary,
    Danger,
    Quiet,
};

bamboo::Element build_settings_button(
    const std::string& label,
    const Palette& palette,
    SettingsButtonKind kind,
    bool disabled) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = 13.0f;
    button_props.weight = "medium";
    button_props.fit_content = true;
    button_props.height = 30.0f;
    button_props.padding_x = 12.0f;
    button_props.radius = metrics::kRadiusControl;
    button_props.border = (kind != SettingsButtonKind::Accent && kind != SettingsButtonKind::Quiet);
    button_props.border_width = 1.0f;

    switch (kind) {
        case SettingsButtonKind::Primary:
            button_props.background = TextUtils::format_hex_rgb(palette.text.rgb);
            button_props.border_color = TextUtils::format_hex_rgb(palette.text.rgb);
            button_props.text_color = TextUtils::format_hex_rgb(palette.bg.rgb);
            button_props.hover_background = TextUtils::format_hex_rgb(palette.text_2.rgb);
            break;
        case SettingsButtonKind::Accent:
            button_props.background = TextUtils::format_hex_rgb(palette.accent.rgb);
            button_props.text_color = TextUtils::format_hex_rgb(palette.accent_ink.rgb);
            button_props.hover_background = TextUtils::format_hex_rgb(palette.focus.rgb);
            break;
        case SettingsButtonKind::Secondary:
            button_props.background = TextUtils::format_hex_rgb(palette.dialog.rgb);
            button_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
            button_props.text_color = TextUtils::format_hex_rgb(palette.text_2.rgb);
            button_props.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
            button_props.hover_text_color = TextUtils::format_hex_rgb(palette.text.rgb);
            break;
        case SettingsButtonKind::Danger:
            button_props.background = TextUtils::format_hex_rgb(palette.danger_surface.rgb);
            button_props.border_color = TextUtils::format_hex_rgb(palette.danger_border.rgb);
            button_props.text_color = TextUtils::format_hex_rgb(palette.danger.rgb);
            button_props.hover_background = TextUtils::format_hex_rgb(palette.danger_border.rgb);
            break;
        case SettingsButtonKind::Quiet:
            button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
            button_props.text_color = TextUtils::format_hex_rgb(palette.text_2.rgb);
            button_props.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
            button_props.hover_text_color = TextUtils::format_hex_rgb(palette.text.rgb);
            break;
    }

    if (disabled) {
        button_props.hover = false;
    }

    Element button_element = button::build(button_props);
    button_element.shrink(0.0f);
    if (disabled) {
        button_element.opacity(0.55f);
    } else {
        button_element.cursor(Cursor::Hand);
    }
    return button_element;
}

bamboo::Element build_close_button(const Palette& palette, std::function<void()> on_close) {
    using namespace bamboo;
    Element close_button = div()
                               .size(px(30.0f), px(30.0f))
                               .flex()
                               .items_center()
                               .justify_center()
                               .rounded(metrics::kRadiusControl)
                               .cursor(Cursor::Hand)
                               .shrink(0.0f)
                               .on_click(std::move(on_close));
    Style hover_style;
    hover_style.bg = to_bamboo_color(palette.hover);
    close_button.hover_style(hover_style);
    close_button.child(svg_icon(icons::kClose, 16.0f, to_bamboo_color(palette.text_3)));
    return close_button;
}

bamboo::Element build_text_field(
    const Palette& palette,
    const std::string& field_name,
    const std::string& field_value,
    const std::string& placeholder,
    bool disabled) {
    using namespace bamboo;
    field::InputProps input_props;
    input_props.name = field_name;
    input_props.value = field_value;
    input_props.placeholder = placeholder;
    input_props.size = kSettingsLayoutConfig.text_field_font_size;
    input_props.height = kSettingsLayoutConfig.text_field_height;
    input_props.padding_x = kSettingsLayoutConfig.text_field_padding_x;
    input_props.radius = metrics::kRadiusControl;
    input_props.border_width = 1.0f;
    input_props.border_color = TextUtils::format_hex_rgb(palette.field_border.rgb);
    input_props.background = TextUtils::format_hex_rgb(palette.field_bg.rgb);
    input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    input_props.disabled = disabled;
    Element input_field = field::build(input_props);
    input_field.full_width();
    return input_field;
}

bamboo::Element build_theme_swatch(const Palette& preview_palette) {
    using namespace bamboo;
    Element swatch = div()
                         .flex()
                         .full_width()
                         .h(px(64.0f))
                         .rounded(6.0f)
                         .border(1.0f, to_bamboo_color(with_alpha(Palette::dark_palette().border, 50)))
                         .bg(to_bamboo_color(preview_palette.bg));

    Element mini_sidebar = div()
                               .w(px(18.0f))
                               .h(pct(100.0f))
                               .bg(to_bamboo_color(preview_palette.sidebar))
                               .rounded_tl(5.0f)
                               .rounded_bl(5.0f)
                               .shrink(0.0f);
    swatch.child(mini_sidebar);
    swatch.child(div()
                     .w(px(1.0f))
                     .h(pct(100.0f))
                     .bg(to_bamboo_color(preview_palette.border_soft))
                     .shrink(0.0f));

    Element mini_content = div()
                               .flex_col()
                               .grow(1.0f)
                               .basis(px(0.0f))
                               .gap(5.0f)
                               .p(8.0f);
    mini_content.child(div()
                           .w(px(34.0f))
                           .h(px(5.0f))
                           .rounded(3.0f)
                           .bg(to_bamboo_color(preview_palette.text)));
    mini_content.child(div()
                           .w(px(52.0f))
                           .h(px(4.0f))
                           .rounded(3.0f)
                           .bg(to_bamboo_color(preview_palette.text_3)));
    mini_content.child(div()
                           .w(px(44.0f))
                           .h(px(4.0f))
                           .rounded(3.0f)
                           .bg(to_bamboo_color(preview_palette.text_3)));
    mini_content.child(div()
                           .pt(3.0f)
                           .child(div()
                                      .w(px(22.0f))
                                      .h(px(7.0f))
                                      .rounded(4.0f)
                                      .bg(to_bamboo_color(preview_palette.accent))));
    swatch.child(mini_content);
    return swatch;
}

bamboo::Element build_dual_theme_swatch(
    const Palette& left_palette, const Palette& right_palette) {
    using namespace bamboo;
    Element swatch = div()
                         .flex()
                         .full_width()
                         .h(px(64.0f))
                         .rounded(6.0f)
                         .border(1.0f, to_bamboo_color(with_alpha(Palette::dark_palette().border, 50)));
    Element left_half = div()
                            .flex_col()
                            .grow(1.0f)
                            .basis(px(0.0f))
                            .h(pct(100.0f))
                            .p(8.0f)
                            .gap(5.0f)
                            .rounded_tl(5.0f)
                            .rounded_bl(5.0f)
                            .bg(to_bamboo_color(left_palette.bg));
    left_half.child(div()
                        .w(px(28.0f))
                        .h(px(5.0f))
                        .rounded(3.0f)
                        .bg(to_bamboo_color(left_palette.text)));
    left_half.child(div()
                        .w(px(40.0f))
                        .h(px(4.0f))
                        .rounded(3.0f)
                        .bg(to_bamboo_color(left_palette.text_3)));
    left_half.child(div()
                        .pt(4.0f)
                        .child(div()
                                   .w(px(20.0f))
                                   .h(px(7.0f))
                                   .rounded(4.0f)
                                   .bg(to_bamboo_color(left_palette.accent))));

    Element right_half = div()
                             .flex_col()
                             .grow(1.0f)
                             .basis(px(0.0f))
                             .h(pct(100.0f))
                             .p(8.0f)
                             .gap(5.0f)
                             .rounded_tr(5.0f)
                             .rounded_br(5.0f)
                             .bg(to_bamboo_color(right_palette.bg));
    right_half.child(div()
                         .w(px(28.0f))
                         .h(px(5.0f))
                         .rounded(3.0f)
                         .bg(to_bamboo_color(right_palette.text)));
    right_half.child(div()
                         .w(px(40.0f))
                         .h(px(4.0f))
                         .rounded(3.0f)
                         .bg(to_bamboo_color(right_palette.text_3)));
    right_half.child(div()
                         .pt(4.0f)
                         .child(div()
                                    .w(px(20.0f))
                                    .h(px(7.0f))
                                    .rounded(4.0f)
                                    .bg(to_bamboo_color(right_palette.accent))));

    swatch.child(left_half);
    swatch.child(div()
                     .w(px(1.0f))
                     .h(pct(100.0f))
                     .bg(to_bamboo_color(Palette::dark_palette().border))
                     .shrink(0.0f));
    swatch.child(right_half);
    return swatch;
}

std::string provider_display_title(const std::string& provider_id) {
    if (provider_id == "openai") return "OpenAI";
    if (provider_id == "gemini") return "Google Gemini";
    if (provider_id == "ollama") return "Ollama";
    return provider_id;
}

}  // namespace

SettingsView::SettingsView(AppState& app_state) : app_state_(app_state) {}

SettingsView::ViewModel SettingsView::build_view_model() const {
    ensure_appearance_cache_loaded();

    ViewModel view_model;
    const auto provider_controller = app_state_.provider_controller;
    const ProviderSnapshot provider_snapshot =
        provider_controller ? provider_controller->snapshot() : ProviderSnapshot{};

    {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        view_model.theme_choice = cache.theme_choice;
        view_model.custom_theme_name = cache.custom_theme_name;
        view_model.editor_theme_choice = cache.editor_theme_choice;
        view_model.custom_themes = cache.custom_themes;
        view_model.custom_theme_path_input = cache.custom_theme_path_input;
        view_model.custom_theme_error = cache.custom_theme_error;
        if (cache.theme_choice == ThemeChoiceKind::Custom &&
            cache.active_custom_palette.has_value()) {
            view_model.palette = *cache.active_custom_palette;
        }
    }

    std::lock_guard<std::mutex> lock(app_state_.mu);
    if (view_model.theme_choice != ThemeChoiceKind::Custom) {
        view_model.palette = app_state_.palette();
    }
    view_model.dark_mode = app_state_.dark_mode;
    view_model.busy = provider_snapshot.busy || app_state_.settings_busy;
    view_model.selected_connection_id = app_state_.selected_connection_id;
    view_model.selected_model_id = app_state_.selected_model_id;
    view_model.oauth_session = provider_snapshot.oauth_session;
    view_model.openai_api_key = app_state_.openai_api_key_input;
    view_model.gemini_api_key = app_state_.gemini_api_key_input;
    view_model.ollama_server_url = app_state_.ollama_url_input;

    if (provider_snapshot.has_loaded) {
        view_model.connections = provider_snapshot.connections;
        view_model.models_by_connection = provider_snapshot.models_by_connection;
    } else {
        view_model.connections = app_state_.connections;
        view_model.models_by_connection = app_state_.models_by_connection;
    }

    view_model.status_message = provider_snapshot.status_message.has_value()
                                    ? provider_snapshot.status_message
                                    : app_state_.settings_status_message;
    view_model.error_message = provider_snapshot.error_message.has_value()
                                   ? provider_snapshot.error_message
                                   : app_state_.settings_error_message;
    return view_model;
}

void SettingsView::apply_theme_choice(
    bamboo::Ui& ui,
    ThemeChoiceKind choice_kind,
    const std::string& custom_theme_name) const {
    ensure_appearance_cache_loaded();

    Palette next_palette = Palette::dark_palette();
    bool resolved_dark_mode = true;
    std::optional<std::string> theme_error;

    {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        if (choice_kind == ThemeChoiceKind::Custom) {
            bool found_valid = false;
            for (const auto& entry : cache.custom_themes) {
                if (entry.name == custom_theme_name) {
                    if (entry.result.ok()) {
                        next_palette = *entry.result.palette;
                        resolved_dark_mode = next_palette.dark;
                        cache.theme_choice = ThemeChoiceKind::Custom;
                        cache.custom_theme_name = custom_theme_name;
                        cache.active_custom_palette = next_palette;
                        found_valid = true;
                    } else {
                        theme_error = entry.result.error.value_or("Theme file is invalid.");
                    }
                    break;
                }
            }
            if (!found_valid) {
                cache.custom_theme_error =
                    theme_error.value_or("The selected custom theme could not be found.");
                ui.request_repaint();
                return;
            }
        } else if (choice_kind == ThemeChoiceKind::System) {
            resolved_dark_mode = detect_system_dark_mode();
            next_palette = resolved_dark_mode ? Palette::dark_palette() : Palette::light_palette();
            cache.theme_choice = ThemeChoiceKind::System;
            cache.custom_theme_name.clear();
            cache.active_custom_palette = std::nullopt;
        } else if (choice_kind == ThemeChoiceKind::Light) {
            resolved_dark_mode = false;
            next_palette = Palette::light_palette();
            cache.theme_choice = ThemeChoiceKind::Light;
            cache.custom_theme_name.clear();
            cache.active_custom_palette = std::nullopt;
        } else {
            resolved_dark_mode = true;
            next_palette = Palette::dark_palette();
            cache.theme_choice = ThemeChoiceKind::Dark;
            cache.custom_theme_name.clear();
            cache.active_custom_palette = std::nullopt;
        }
        cache.custom_theme_error = std::nullopt;
    }

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        app_state_.dark_mode = resolved_dark_mode;
        save_current_preferences_locked(app_state_);
    }
    bamboo::Theme::set(make_bamboo_theme(next_palette));
    ui.request_repaint();
}

void SettingsView::apply_editor_theme(bamboo::Ui& ui, EditorThemeChoice choice) const {
    {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.editor_theme_choice = choice;
    }
    ui.request_repaint();
}

void SettingsView::reload_custom_themes(bamboo::Ui& ui) const {
    AppearanceSessionCache& cache = appearance_cache();
    std::lock_guard<std::mutex> cache_lock(cache.mutex);
    cache.custom_themes = custom_theme::load_themes_from_dir(custom_theme::default_themes_dir());
    cache.custom_themes_loaded = true;
    cache.custom_theme_error = std::nullopt;
    ui.request_repaint();
}

void SettingsView::import_custom_theme_from_path(bamboo::Ui& ui) const {
    ensure_appearance_cache_loaded();
    std::string raw_path;
    {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        raw_path = TextUtils::trim(cache.custom_theme_path_input);
    }

    if (raw_path.empty()) {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_theme_error = "Enter the path to a Ghostty theme file first.";
        ui.request_repaint();
        return;
    }

    const std::filesystem::path source_path(raw_path);
    std::error_code filesystem_error;
    if (!std::filesystem::is_regular_file(source_path, filesystem_error) || filesystem_error) {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_theme_error = "No theme file was found at that path.";
        ui.request_repaint();
        return;
    }

    std::ifstream input_stream(source_path, std::ios::in | std::ios::binary);
    if (!input_stream.is_open()) {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_theme_error = "Couldn't read that theme file.";
        ui.request_repaint();
        return;
    }

    const std::string theme_text(
        (std::istreambuf_iterator<char>(input_stream)), std::istreambuf_iterator<char>());
    const custom_theme::ThemeParseResult parse_result =
        custom_theme::parse_ghostty_theme(theme_text);
    if (!parse_result.ok()) {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_theme_error =
            "Couldn't add that theme. " + parse_result.error.value_or("Invalid format.");
        ui.request_repaint();
        return;
    }
    const custom_theme::PaletteBuildResult palette_result =
        custom_theme::derive_palette(*parse_result.theme);
    if (!palette_result.ok()) {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_theme_error =
            "Couldn't add that theme. " + palette_result.error.value_or("Invalid palette.");
        ui.request_repaint();
        return;
    }

    const std::filesystem::path themes_directory = custom_theme::default_themes_dir();
    std::filesystem::create_directories(themes_directory, filesystem_error);
    if (filesystem_error) {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_theme_error = "Couldn't create the themes folder.";
        ui.request_repaint();
        return;
    }

    const std::string theme_filename = source_path.filename().string();
    const std::filesystem::path destination_path = themes_directory / theme_filename;
    std::filesystem::copy_file(
        source_path,
        destination_path,
        std::filesystem::copy_options::overwrite_existing,
        filesystem_error);
    if (filesystem_error) {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_theme_error = "Couldn't copy the theme file into the themes folder.";
        ui.request_repaint();
        return;
    }

    {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_themes = custom_theme::load_themes_from_dir(themes_directory);
        cache.custom_themes_loaded = true;
        cache.custom_theme_path_input.clear();
        cache.custom_theme_error = std::nullopt;
        g_custom_theme_input_round.fetch_add(1, std::memory_order_acq_rel);
    }
    apply_theme_choice(ui, ThemeChoiceKind::Custom, theme_filename);
}

void SettingsView::delete_custom_theme(bamboo::Ui& ui, const std::string& theme_name) const {
    const std::filesystem::path themes_directory = custom_theme::default_themes_dir();
    const std::filesystem::path target_path = themes_directory / theme_name;
    std::error_code filesystem_error;
    std::filesystem::remove(target_path, filesystem_error);
    if (filesystem_error) {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_theme_error = "Couldn't delete “" + theme_name + "”.";
        ui.request_repaint();
        return;
    }

    bool deleted_active_theme = false;
    {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        deleted_active_theme =
            (cache.theme_choice == ThemeChoiceKind::Custom &&
             cache.custom_theme_name == theme_name);
        cache.custom_themes = custom_theme::load_themes_from_dir(themes_directory);
        cache.custom_themes_loaded = true;
        cache.custom_theme_error = std::nullopt;
    }
    if (deleted_active_theme) {
        apply_theme_choice(ui, ThemeChoiceKind::Dark);
        return;
    }
    ui.request_repaint();
}

void SettingsView::select_connection(bamboo::Ui& ui, std::int64_t connection_id) const {
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        app_state_.selected_connection_id = connection_id;
        ProviderController::resolve_selected_model(
            app_state_.connections,
            app_state_.models_by_connection,
            connection_id,
            app_state_.selected_connection_id,
            app_state_.selected_model_id);
        save_current_preferences_locked(app_state_);
    }
    ui.request_repaint();
}

void SettingsView::select_model(
    bamboo::Ui& ui, std::int64_t connection_id, const std::string& model_id) const {
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        app_state_.selected_connection_id = connection_id;
        app_state_.selected_model_id = model_id;
        save_current_preferences_locked(app_state_);
    }
    ui.request_repaint();
}

void SettingsView::dispatch_refresh_providers(bamboo::Ui& ui) const {
    const auto provider_controller = app_state_.provider_controller;
    if (!provider_controller) {
        return;
    }

    AppState& state_reference = app_state_;
    const bool dispatched = provider_controller->refresh_all_async(
        [&state_reference](bool, const ProviderSnapshot& provider_snapshot) {
            sync_provider_snapshot_to_app_state(state_reference, provider_snapshot);
        });
    if (dispatched) {
        arm_settings_poll(ui, provider_controller);
    }
    ui.request_repaint();
}

void SettingsView::dispatch_connect_api_key(
    bamboo::Ui& ui, const std::string& provider_id) const {
    const auto provider_controller = app_state_.provider_controller;
    if (!provider_controller) {
        return;
    }

    std::string raw_api_key;
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        raw_api_key = (provider_id == "openai") ? app_state_.openai_api_key_input
                                                : app_state_.gemini_api_key_input;
    }

    AppState& state_reference = app_state_;
    const bool dispatched = provider_controller->connect_api_key_async(
        provider_id,
        raw_api_key,
        [&state_reference, provider_id](
            const ApiResult<ConnectResult>& connect_result,
            const ProviderSnapshot& provider_snapshot) {
            std::optional<std::int64_t> connected_id;
            if (connect_result.ok() && connect_result.value->connected.has_value()) {
                connected_id = connect_result.value->connected->id;
            }
            if (connect_result.ok()) {
                std::lock_guard<std::mutex> lock(state_reference.mu);
                if (provider_id == "openai") {
                    state_reference.openai_api_key_input.clear();
                    g_openai_input_round.fetch_add(1, std::memory_order_acq_rel);
                } else if (provider_id == "gemini") {
                    state_reference.gemini_api_key_input.clear();
                    g_gemini_input_round.fetch_add(1, std::memory_order_acq_rel);
                }
            }
            sync_provider_snapshot_to_app_state(state_reference, provider_snapshot, connected_id);
        });
    if (dispatched) {
        arm_settings_poll(ui, provider_controller);
    } else {
        sync_provider_snapshot_to_app_state(app_state_, provider_controller->snapshot());
    }
    ui.request_repaint();
}

void SettingsView::dispatch_connect_ollama(bamboo::Ui& ui) const {
    const auto provider_controller = app_state_.provider_controller;
    if (!provider_controller) {
        return;
    }

    std::string raw_server_url;
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        raw_server_url = app_state_.ollama_url_input;
    }

    AppState& state_reference = app_state_;
    const bool dispatched = provider_controller->connect_ollama_async(
        raw_server_url,
        [&state_reference](
            const ApiResult<ConnectResult>& connect_result,
            const ProviderSnapshot& provider_snapshot,
            const std::string& normalized_server_url) {
            std::optional<std::int64_t> connected_id;
            if (connect_result.ok() && connect_result.value->connected.has_value()) {
                connected_id = connect_result.value->connected->id;
            }
            {
                std::lock_guard<std::mutex> lock(state_reference.mu);
                state_reference.ollama_url_input = normalized_server_url;
            }
            sync_provider_snapshot_to_app_state(state_reference, provider_snapshot, connected_id);
        });
    if (dispatched) {
        arm_settings_poll(ui, provider_controller);
    } else {
        sync_provider_snapshot_to_app_state(app_state_, provider_controller->snapshot());
    }
    ui.request_repaint();
}

void SettingsView::dispatch_connect_oauth(
    bamboo::Ui& ui, const std::string& provider_id) const {
    const auto provider_controller = app_state_.provider_controller;
    if (!provider_controller) {
        return;
    }

    AppState& state_reference = app_state_;
    const bool dispatched = provider_controller->connect_oauth_async(
        provider_id,
        [&state_reference](
            const ApiResult<ConnectResult>& connect_result,
            const ProviderSnapshot& provider_snapshot) {
            std::optional<std::int64_t> connected_id;
            if (connect_result.ok() && connect_result.value->connected.has_value()) {
                connected_id = connect_result.value->connected->id;
            }
            sync_provider_snapshot_to_app_state(state_reference, provider_snapshot, connected_id);
        });
    if (dispatched) {
        arm_settings_poll(ui, provider_controller);
    } else {
        sync_provider_snapshot_to_app_state(app_state_, provider_controller->snapshot());
    }
    ui.request_repaint();
}

void SettingsView::dispatch_cancel_oauth(bamboo::Ui& ui) const {
    const auto provider_controller = app_state_.provider_controller;
    if (!provider_controller) {
        return;
    }
    provider_controller->cancel_oauth();
    sync_provider_snapshot_to_app_state(app_state_, provider_controller->snapshot());
    ui.request_repaint();
}

void SettingsView::dispatch_disconnect_provider(
    bamboo::Ui& ui, std::int64_t connection_id) const {
    const auto provider_controller = app_state_.provider_controller;
    if (!provider_controller) {
        return;
    }

    ui.state().set_bool(kSettingsLayoutConfig.confirm_disconnect_state_key, false);
    ui.state().set_string(kSettingsLayoutConfig.panel_provider_state_key, "");

    AppState& state_reference = app_state_;
    const bool dispatched = provider_controller->disconnect_async(
        connection_id,
        [&state_reference](bool, const ProviderSnapshot& provider_snapshot) {
            sync_provider_snapshot_to_app_state(state_reference, provider_snapshot);
        });
    if (dispatched) {
        arm_settings_poll(ui, provider_controller);
    }
    ui.request_repaint();
}

bamboo::Element SettingsView::render_sidebar(
    bamboo::Ui& ui, const ViewModel& view_model, const std::string& active_section) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;

    Element sidebar = div()
                          .flex_col()
                          .w(px(kSettingsLayoutConfig.sidebar_width))
                          .h(pct(100.0f))
                          .shrink(0.0f)
                          .py(24.0f)
                          .px(10.0f)
                          .gap(2.0f)
                          .rounded_tl(metrics::kRadiusLg)
                          .rounded_bl(metrics::kRadiusLg)
                          .bg(to_bamboo_color(palette.sidebar));

    sidebar.child(div()
                      .px(10.0f)
                      .pb(16.0f)
                      .child(text("Settings")
                                 .text_size(18.0f)
                                 .font_weight(FontWeight::SemiBold)
                                 .text_color(to_bamboo_color(palette.text))
                                 .text_selectable(false)));

    auto build_nav_item = [&ui, &palette, &active_section](
                              const std::string& section_id,
                              const std::string& label,
                              const char* icon_svg) {
        const bool is_active = (active_section == section_id);
        Element nav_item = div()
                               .flex()
                               .items_center()
                               .gap(9.0f)
                               .min_h(px(34.0f))
                               .px(10.0f)
                               .rounded(metrics::kRadiusControl)
                               .cursor(Cursor::Hand)
                               .on_click([&ui, section_id]() {
                                   ui.state().set_string(
                                       kSettingsLayoutConfig.active_section_state_key, section_id);
                                   if (section_id != "ai_model") {
                                       ui.state().set_string(
                                           kSettingsLayoutConfig.panel_provider_state_key, "");
                                       ui.state().set_bool(
                                           kSettingsLayoutConfig.confirm_disconnect_state_key,
                                           false);
                                   }
                                   ui.request_repaint();
                               });
        if (is_active) {
            nav_item.bg(to_bamboo_color(palette.active));
        } else {
            Style hover_style;
            hover_style.bg = to_bamboo_color(palette.hover);
            nav_item.hover_style(hover_style);
        }

        nav_item.child(svg_icon(
            icon_svg,
            16.0f,
            to_bamboo_color(is_active ? palette.text : palette.text_2)));
        nav_item.child(text(label)
                           .text_size(13.5f)
                           .font_weight(FontWeight::Medium)
                           .text_color(to_bamboo_color(is_active ? palette.text : palette.text_2))
                           .text_selectable(false));
        return nav_item;
    };

    sidebar.child(build_nav_item("ai_model", "AI model", settings_icons::kData));
    sidebar.child(build_nav_item("appearance", "Appearance", icons::kAppearance));
    return sidebar;
}

bamboo::Element SettingsView::render_feedback_banners(
    bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element banners_column = div().flex_col().full_width().gap(10.0f).pt(16.0f);

    if (view_model.error_message.has_value() && !view_model.error_message->empty()) {
        Element error_callout = div()
                                    .flex()
                                    .items_center()
                                    .justify_between()
                                    .gap(12.0f)
                                    .full_width()
                                    .p(12.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .bg(to_bamboo_color(palette.danger_surface))
                                    .border(1.0f, to_bamboo_color(palette.danger_border));
        error_callout.child(text(*view_model.error_message)
                                .text_size(13.0f)
                                .text_color(to_bamboo_color(palette.danger))
                                .text_wrap(TextWrap::Wrap)
                                .grow(1.0f));
        Element dismiss_button =
            build_settings_button("Dismiss", palette, SettingsButtonKind::Danger, false);
        dismiss_button.on_click([&state_reference, &ui]() {
            if (const auto provider_controller = state_reference.provider_controller) {
                provider_controller->clear_error_message();
            }
            {
                std::lock_guard<std::mutex> lock(state_reference.mu);
                state_reference.settings_error_message = std::nullopt;
            }
            ui.request_repaint();
        });
        error_callout.child(dismiss_button);
        banners_column.child(error_callout);
    }

    if (view_model.status_message.has_value() && !view_model.status_message->empty()) {
        Element status_callout = div()
                                     .flex()
                                     .items_center()
                                     .justify_between()
                                     .gap(12.0f)
                                     .full_width()
                                     .p(12.0f)
                                     .rounded(metrics::kRadiusMd)
                                     .bg(to_bamboo_color(palette.elevated))
                                     .border(1.0f, to_bamboo_color(palette.status_completed));
        status_callout.child(text(*view_model.status_message)
                                 .text_size(13.0f)
                                 .text_color(to_bamboo_color(palette.text))
                                 .text_wrap(TextWrap::Wrap)
                                 .grow(1.0f));
        Element dismiss_button =
            build_settings_button("Dismiss", palette, SettingsButtonKind::Secondary, false);
        dismiss_button.on_click([&state_reference, &ui]() {
            if (const auto provider_controller = state_reference.provider_controller) {
                provider_controller->clear_status_message();
            }
            {
                std::lock_guard<std::mutex> lock(state_reference.mu);
                state_reference.settings_status_message = std::nullopt;
            }
            ui.request_repaint();
        });
        status_callout.child(dismiss_button);
        banners_column.child(status_callout);
    }

    return banners_column;
}

bamboo::Element SettingsView::render_place_card(
    bamboo::Ui& ui,
    const ViewModel& view_model,
    const std::string& provider_id,
    const std::string& title,
    bool is_local,
    const std::string& privacy_summary) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    const ProviderConnection* connection = find_connection(view_model.connections, provider_id);
    const bool connected = (connection != nullptr);
    const bool chosen =
        connected && view_model.selected_connection_id.has_value() &&
        *view_model.selected_connection_id == connection->id;

    Element card = div()
                       .flex_col()
                       .grow(1.0f)
                       .basis(px(210.0f))
                       .min_w(px(200.0f))
                       .rounded(metrics::kRadiusMd)
                       .border(1.0f, to_bamboo_color(chosen ? palette.accent : palette.border))
                       .bg(to_bamboo_color(
                           chosen ? mix_rgb(palette.accent, palette.elevated, 0.09f)
                                  : palette.elevated));

    Element body = div().flex_col().gap(3.0f).pt(14.0f).px(14.0f).pb(10.0f).grow(1.0f);
    if (connected) {
        const std::int64_t connection_id = connection->id;
        body.cursor(Cursor::Hand);
        body.on_click([&ui, &state_reference, connection_id]() {
            SettingsView(state_reference).select_connection(ui, connection_id);
        });
    }

    Element title_row = div().flex().items_center().gap(7.0f);
    title_row.child(svg_icon(
        is_local ? icons::kLocal : icons::kCloud, 16.0f, to_bamboo_color(palette.text_2)));
    title_row.child(text(title)
                        .text_size(14.5f)
                        .font_weight(FontWeight::SemiBold)
                        .text_color(to_bamboo_color(palette.text))
                        .text_selectable(false));
    body.child(title_row);

    body.child(text(is_local ? "On this computer" : "Cloud service")
                   .text_size(13.0f)
                   .font_weight(FontWeight::Medium)
                   .text_color(to_bamboo_color(palette.text_2))
                   .text_selectable(false));

    body.child(div()
                   .pt(4.0f)
                   .child(text(privacy_summary)
                              .text_size(13.0f)
                              .leading(1.45f)
                              .text_color(to_bamboo_color(palette.text_2))
                              .text_wrap(TextWrap::Wrap)
                              .text_selectable(false)));
    card.child(body);

    Element actions = div()
                          .flex()
                          .items_center()
                          .justify_between()
                          .gap(8.0f)
                          .min_h(px(40.0f))
                          .pl(14.0f)
                          .pr(8.0f)
                          .pb(8.0f);

    const std::string status_label =
        chosen ? "In use" : (connected ? "Connected" : "Not connected");
    actions.child(text(status_label)
                      .text_size(12.5f)
                      .font_weight(chosen ? FontWeight::Medium : FontWeight::Regular)
                      .text_color(to_bamboo_color(chosen ? palette.accent : palette.text_3))
                      .text_selectable(false));

    const std::string action_label = connected ? "Manage" : "Connect";
    Element action_button = build_settings_button(
        action_label,
        palette,
        connected ? SettingsButtonKind::Quiet : SettingsButtonKind::Accent,
        false);
    action_button.on_click([&ui, provider_id]() {
        ui.state().set_string(kSettingsLayoutConfig.panel_provider_state_key, provider_id);
        ui.state().set_bool(kSettingsLayoutConfig.confirm_disconnect_state_key, false);
        ui.request_repaint();
    });
    actions.child(action_button);
    card.child(actions);

    return card;
}

bamboo::Element SettingsView::render_models_section(
    bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element section = div().flex_col().full_width().pt(26.0f).gap(8.0f);
    section.child(text("Model")
                      .text_size(14.0f)
                      .font_weight(FontWeight::SemiBold)
                      .text_color(to_bamboo_color(palette.text))
                      .text_selectable(false));

    const ProviderConnection* active_connection = nullptr;
    if (view_model.selected_connection_id.has_value()) {
        active_connection =
            find_connection_by_id(view_model.connections, *view_model.selected_connection_id);
    }
    if (!active_connection && !view_model.connections.empty()) {
        active_connection = &view_model.connections.front();
    }

    if (!active_connection) {
        section.child(text("Connect where it runs, above, to choose a model.")
                          .text_size(13.0f)
                          .text_color(to_bamboo_color(palette.text_3))
                          .text_selectable(false));
        return section;
    }

    const auto models_entry = view_model.models_by_connection.find(active_connection->id);
    if (models_entry == view_model.models_by_connection.end() || models_entry->second.empty()) {
        section.child(text(view_model.busy ? "Loading models…"
                                           : "No chat models available for this provider.")
                          .text_size(13.0f)
                          .text_color(to_bamboo_color(palette.text_3))
                          .text_selectable(false));
        return section;
    }

    std::vector<ProviderModel> usable_models;
    std::vector<ProviderModel> no_tool_models;
    bool selected_lacks_tools = false;
    for (const auto& model : models_entry->second) {
        const bool is_selected =
            view_model.selected_model_id.has_value() && *view_model.selected_model_id == model.id;
        if (model.can_use_tools()) {
            usable_models.push_back(model);
        } else {
            if (is_selected) {
                selected_lacks_tools = true;
            }
            no_tool_models.push_back(model);
        }
    }

    if (selected_lacks_tools) {
        section.child(div()
                          .full_width()
                          .p(12.0f)
                          .rounded(metrics::kRadiusMd)
                          .bg(to_bamboo_color(palette.warning_surface()))
                          .border(1.0f, to_bamboo_color(palette.warning_border()))
                          .child(text("This model can't use tools, so chat and proofreading "
                                      "won't work with it. Choose another model.")
                                     .text_size(13.0f)
                                     .text_color(to_bamboo_color(palette.status_warning))
                                     .text_wrap(TextWrap::Wrap)));
    }

    const std::int64_t connection_id = active_connection->id;
    auto build_model_row = [&ui, &palette, &view_model, &state_reference, connection_id](
                               const ProviderModel& model) {
        const bool is_selected =
            view_model.selected_model_id.has_value() && *view_model.selected_model_id == model.id;
        const std::string model_id = model.id;

        Element row = div()
                          .flex()
                          .items_center()
                          .gap(10.0f)
                          .min_h(px(38.0f))
                          .pl(12.0f)
                          .pr(10.0f)
                          .rounded(metrics::kRadiusControl)
                          .border(1.0f,
                                  to_bamboo_color(is_selected ? with_alpha(palette.accent, 45)
                                                              : RgbHex{palette.dialog.rgb, 0}))
                          .cursor(Cursor::Hand)
                          .on_click([&ui, &state_reference, connection_id, model_id]() {
                              SettingsView(state_reference)
                                  .select_model(ui, connection_id, model_id);
                          });
        if (is_selected) {
            row.bg(to_bamboo_color(with_alpha(palette.accent, 10)));
        } else {
            Style row_hover;
            row_hover.bg = to_bamboo_color(palette.hover);
            row.hover_style(row_hover);
        }

        row.child(text(providers::display_model_name(model))
                      .text_size(13.5f)
                      .font_weight(is_selected ? FontWeight::Medium : FontWeight::Regular)
                      .text_color(to_bamboo_color(is_selected ? palette.text : palette.text_2))
                      .grow(1.0f)
                      .basis(px(0.0f))
                      .ellipsis());

        if (!model.can_use_tools()) {
            row.child(text("can't use tools")
                          .text_size(12.5f)
                          .text_color(to_bamboo_color(palette.status_warning))
                          .shrink(0.0f)
                          .text_selectable(false));
        }

        if (model.parameter_size.has_value() && !model.parameter_size->empty()) {
            row.child(text(*model.parameter_size + " parameters")
                          .text_size(12.5f)
                          .text_color(to_bamboo_color(palette.text_3))
                          .shrink(0.0f)
                          .text_selectable(false));
        }

        Element check_slot = div().w(px(14.0f)).flex().items_center().justify_center().shrink(0.0f);
        if (is_selected) {
            check_slot.child(
                svg_icon(settings_icons::kCheck, 14.0f, to_bamboo_color(palette.accent)));
        }
        row.child(check_slot);
        return row;
    };

    if (!usable_models.empty()) {
        Element model_list = div().flex_col().full_width().gap(2.0f);
        for (const auto& model : usable_models) {
            model_list.child(build_model_row(model));
        }
        section.child(model_list);
    } else if (!selected_lacks_tools) {
        section.child(
            text("None of these models can use tools, which chat and proofreading need.")
                .text_size(13.0f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_selectable(false));
    }

    if (!no_tool_models.empty()) {
        const std::string stored_toggle =
            ui.state().get_string(kSettingsLayoutConfig.models_more_open_state_key, "");
        const bool is_expanded = stored_toggle.empty() ? usable_models.empty()
                                                       : (stored_toggle == "1");
        const std::size_t folded_count = no_tool_models.size();
        const std::string toggle_label =
            folded_count == 1 ? "1 model can't use tools"
                              : (std::to_string(folded_count) + " models can't use tools");

        Element toggle_row = div()
                                 .flex()
                                 .items_center()
                                 .gap(6.0f)
                                 .px(12.0f)
                                 .py(6.0f)
                                 .rounded(metrics::kRadiusControl)
                                 .cursor(Cursor::Hand)
                                 .on_click([&ui, is_expanded]() {
                                     ui.state().set_string(
                                         kSettingsLayoutConfig.models_more_open_state_key,
                                         is_expanded ? "0" : "1");
                                     ui.request_repaint();
                                 });
        Style toggle_hover;
        toggle_hover.bg = to_bamboo_color(palette.hover);
        toggle_row.hover_style(toggle_hover);
        toggle_row.child(svg_icon(
            is_expanded ? settings_icons::kChevronDown : icons::kChevronRight,
            14.0f,
            to_bamboo_color(palette.text_3)));
        toggle_row.child(text(toggle_label)
                             .text_size(13.0f)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_selectable(false));
        section.child(div().pt(6.0f).child(toggle_row));

        if (is_expanded) {
            Element folded_list = div().flex_col().full_width().gap(2.0f);
            for (const auto& model : no_tool_models) {
                folded_list.child(build_model_row(model));
            }
            section.child(folded_list);
        }
    }

    return section;
}

bamboo::Element SettingsView::render_ai_model_section(
    bamboo::Ui& ui, const ViewModel& view_model, const std::string&) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element page = div().flex_col().full_width();
    page.child(div()
                   .pr(40.0f)
                   .pb(6.0f)
                   .child(text("Which AI writes with you")
                              .text_size(20.0f)
                              .font_weight(FontWeight::SemiBold)
                              .text_color(to_bamboo_color(palette.text))
                              .text_selectable(false)));
    page.child(text("It answers your questions in the chat and proofreads your drafts. "
                    "The writing stays yours.")
                   .text_size(13.5f)
                   .leading(1.48f)
                   .text_color(to_bamboo_color(palette.text_2))
                   .text_wrap(TextWrap::Wrap)
                   .text_selectable(false));

    const bool has_error_banner =
        view_model.error_message.has_value() && !view_model.error_message->empty();
    const bool has_status_banner =
        view_model.status_message.has_value() && !view_model.status_message->empty();
    if (has_error_banner || has_status_banner) {
        page.child(render_feedback_banners(ui, view_model));
    }

    Element places_header =
        div().flex().items_center().justify_between().full_width().pt(26.0f).pb(10.0f);
    places_header.child(text("Where it runs")
                            .text_size(14.0f)
                            .font_weight(FontWeight::SemiBold)
                            .text_color(to_bamboo_color(palette.text))
                            .text_selectable(false));

    Element refresh_button = build_settings_button(
        view_model.busy ? "Refreshing…" : "Refresh",
        palette,
        SettingsButtonKind::Secondary,
        view_model.busy);
    if (!view_model.busy) {
        refresh_button.on_click([&ui, &state_reference]() {
            SettingsView(state_reference).dispatch_refresh_providers(ui);
        });
    }
    places_header.child(refresh_button);
    page.child(places_header);

    Element cards_row = div().flex().wrap().gap(10.0f).full_width();
    cards_row.child(render_place_card(
        ui,
        view_model,
        "openai",
        "OpenAI",
        false,
        "Your messages and the passages Cowriter reads are sent to OpenAI."));
    cards_row.child(render_place_card(
        ui,
        view_model,
        "gemini",
        "Google Gemini",
        false,
        "Your messages and the passages Cowriter reads are sent to Google."));
    cards_row.child(render_place_card(
        ui,
        view_model,
        "ollama",
        "Ollama",
        true,
        "Everything stays on this computer. Nothing is sent over the internet."));
    page.child(cards_row);

    page.child(render_models_section(ui, view_model));
    return page;
}

bamboo::Element SettingsView::render_appearance_section(
    bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element page = div().flex_col().full_width();
    page.child(text("Appearance")
                   .text_size(22.0f)
                   .font_weight(FontWeight::SemiBold)
                   .text_color(to_bamboo_color(palette.text))
                   .text_selectable(false));
    page.child(div()
                   .pt(6.0f)
                   .child(text("How Cowriter looks on this computer.")
                              .text_size(13.5f)
                              .text_color(to_bamboo_color(palette.text_2))
                              .text_selectable(false)));

    page.child(div()
                   .pt(26.0f)
                   .pb(10.0f)
                   .child(text("Theme")
                              .text_size(14.0f)
                              .font_weight(FontWeight::SemiBold)
                              .text_color(to_bamboo_color(palette.text))
                              .text_selectable(false)));

    auto build_theme_card = [&ui, &palette, &state_reference](
                                ThemeChoiceKind choice_kind,
                                const std::string& custom_name,
                                bool is_selected,
                                bool is_usable,
                                const std::string& title,
                                const std::string& description,
                                Element swatch) {
        Element card = div()
                           .flex_col()
                           .w(px(176.0f))
                           .gap(10.0f)
                           .p(12.0f)
                           .rounded(metrics::kRadiusMd)
                           .border(1.0f,
                                   to_bamboo_color(is_selected ? palette.accent : palette.border))
                           .bg(to_bamboo_color(
                               is_selected ? with_alpha(palette.accent, 8) : palette.elevated));
        if (is_usable) {
            card.cursor(Cursor::Hand);
            card.on_click([&ui, &state_reference, choice_kind, custom_name]() {
                SettingsView(state_reference).apply_theme_choice(ui, choice_kind, custom_name);
            });
            if (!is_selected) {
                Style hover_style;
                hover_style.bg = to_bamboo_color(palette.hover);
                card.hover_style(hover_style);
            }
        } else {
            card.opacity(0.72f);
        }

        card.child(swatch);

        Element title_row = div().flex().items_center().justify_between().gap(6.0f);
        title_row.child(text(title)
                            .text_size(13.5f)
                            .font_weight(FontWeight::SemiBold)
                            .text_color(to_bamboo_color(palette.text))
                            .grow(1.0f)
                            .basis(px(0.0f))
                            .ellipsis()
                            .text_selectable(false));
        if (is_selected) {
            title_row.child(
                svg_icon(settings_icons::kCheck, 14.0f, to_bamboo_color(palette.accent)));
        }
        card.child(title_row);

        card.child(text(description)
                       .text_size(12.5f)
                       .leading(1.36f)
                       .text_color(to_bamboo_color(palette.text_2))
                       .text_wrap(TextWrap::Wrap)
                       .text_selectable(false));
        return card;
    };

    Element built_in_row = div().flex().wrap().gap(10.0f);
    built_in_row.child(build_theme_card(
        ThemeChoiceKind::System,
        {},
        view_model.theme_choice == ThemeChoiceKind::System,
        true,
        "Match system",
        "Light or dark, following your computer's setting.",
        build_dual_theme_swatch(Palette::light_palette(), Palette::dark_palette())));
    built_in_row.child(build_theme_card(
        ThemeChoiceKind::Light,
        {},
        view_model.theme_choice == ThemeChoiceKind::Light,
        true,
        "Light",
        "Dark text on a light background.",
        build_theme_swatch(Palette::light_palette())));
    built_in_row.child(build_theme_card(
        ThemeChoiceKind::Dark,
        {},
        view_model.theme_choice == ThemeChoiceKind::Dark,
        true,
        "Dark",
        "Light text on a dark background.",
        build_theme_swatch(Palette::dark_palette())));
    page.child(built_in_row);

    page.child(div()
                   .pt(26.0f)
                   .pb(10.0f)
                   .child(text("Editor theme")
                              .text_size(14.0f)
                              .font_weight(FontWeight::SemiBold)
                              .text_color(to_bamboo_color(palette.text))
                              .text_selectable(false)));

    constexpr std::array<EditorThemeChoice, 4> kEditorChoices = {
        EditorThemeChoice::MatchApp,
        EditorThemeChoice::White,
        EditorThemeChoice::Sepia,
        EditorThemeChoice::Dark,
    };
    Element editor_row = div().flex().wrap().gap(10.0f);
    for (const EditorThemeChoice choice : kEditorChoices) {
        const bool is_selected = (view_model.editor_theme_choice == choice);
        const char* description = "Follows the main app theme.";
        switch (choice) {
            case EditorThemeChoice::MatchApp: description = "Follows the main app theme."; break;
            case EditorThemeChoice::White: description = "Pure white page with dark serif ink."; break;
            case EditorThemeChoice::Sepia: description = "Soft warm paper for long reading."; break;
            case EditorThemeChoice::Dark: description = "Low-glare dark editing canvas."; break;
        }
        Element editor_card =
            div()
                .flex_col()
                .w(px(176.0f))
                .gap(10.0f)
                .p(12.0f)
                .rounded(metrics::kRadiusMd)
                .border(1.0f, to_bamboo_color(is_selected ? palette.accent : palette.border))
                .bg(to_bamboo_color(
                    is_selected ? with_alpha(palette.accent, 8) : palette.elevated))
                .cursor(Cursor::Hand)
                .on_click([&ui, &state_reference, choice]() {
                    SettingsView(state_reference).apply_editor_theme(ui, choice);
                });
        if (!is_selected) {
            Style hover_style;
            hover_style.bg = to_bamboo_color(palette.hover);
            editor_card.hover_style(hover_style);
        }
        editor_card.child(build_theme_swatch(Palette::for_editor(choice, palette)));

        Element title_row = div().flex().items_center().justify_between().gap(6.0f);
        title_row.child(text(editor_theme_label(choice))
                            .text_size(13.5f)
                            .font_weight(FontWeight::SemiBold)
                            .text_color(to_bamboo_color(palette.text))
                            .text_selectable(false));
        if (is_selected) {
            title_row.child(
                svg_icon(settings_icons::kCheck, 14.0f, to_bamboo_color(palette.accent)));
        }
        editor_card.child(title_row);
        editor_card.child(text(description)
                              .text_size(12.5f)
                              .leading(1.36f)
                              .text_color(to_bamboo_color(palette.text_2))
                              .text_wrap(TextWrap::Wrap)
                              .text_selectable(false));
        editor_row.child(editor_card);
    }
    page.child(editor_row);

    const std::string themes_folder_label =
        format_display_path(custom_theme::default_themes_dir().string());

    Element custom_section = div().flex_col().full_width().pt(26.0f).gap(10.0f);
    custom_section.child(text("Custom themes")
                             .text_size(14.0f)
                             .font_weight(FontWeight::SemiBold)
                             .text_color(to_bamboo_color(palette.text))
                             .text_selectable(false));
    custom_section.child(
        text("Terminal colour schemes in Ghostty's format (lines like \"background = #282a36\" "
             "and \"palette = 4=#bd93f9\"). Import a file by path below, or place files in " +
             themes_folder_label + ".")
            .text_size(13.0f)
            .leading(1.46f)
            .text_color(to_bamboo_color(palette.text_2))
            .text_wrap(TextWrap::Wrap)
            .text_selectable(false));

    if (view_model.custom_theme_error.has_value() && !view_model.custom_theme_error->empty()) {
        custom_section.child(
            div()
                .flex()
                .items_center()
                .justify_between()
                .gap(12.0f)
                .full_width()
                .p(12.0f)
                .rounded(metrics::kRadiusMd)
                .bg(to_bamboo_color(palette.danger_surface))
                .border(1.0f, to_bamboo_color(palette.danger_border))
                .child(text(*view_model.custom_theme_error)
                           .text_size(13.0f)
                           .text_color(to_bamboo_color(palette.danger))
                           .text_wrap(TextWrap::Wrap)
                           .grow(1.0f)));
    }

    if (!view_model.custom_themes.empty()) {
        Element custom_row = div().flex().wrap().gap(10.0f);
        for (const auto& entry : view_model.custom_themes) {
            const bool is_valid = entry.result.ok();
            const bool is_selected = is_valid &&
                                     view_model.theme_choice == ThemeChoiceKind::Custom &&
                                     view_model.custom_theme_name == entry.name;
            const std::string description =
                is_valid ? (entry.result.palette->dark ? "Custom, dark." : "Custom, light.")
                         : ("Can't be used: " +
                            entry.result.error.value_or("invalid theme file."));
            Element swatch =
                is_valid ? build_theme_swatch(*entry.result.palette)
                         : div()
                               .full_width()
                               .h(px(64.0f))
                               .rounded(6.0f)
                               .border(1.0f, to_bamboo_color(palette.border));

            Element card = build_theme_card(
                ThemeChoiceKind::Custom,
                entry.name,
                is_selected,
                is_valid,
                entry.name,
                description,
                swatch);

            const std::string theme_name_copy = entry.name;
            Element delete_button =
                div()
                    .flex()
                    .items_center()
                    .gap(5.0f)
                    .px(8.0f)
                    .py(4.0f)
                    .rounded(metrics::kRadiusControl)
                    .border(1.0f, to_bamboo_color(palette.danger_border))
                    .bg(to_bamboo_color(palette.danger_surface))
                    .cursor(Cursor::Hand)
                    .on_click([&ui, &state_reference, theme_name_copy]() {
                        SettingsView(state_reference).delete_custom_theme(ui, theme_name_copy);
                    });
            delete_button.child(
                svg_icon(settings_icons::kTrash, 13.0f, to_bamboo_color(palette.danger)));
            delete_button.child(text("Delete")
                                    .text_size(12.0f)
                                    .font_weight(FontWeight::Medium)
                                    .text_color(to_bamboo_color(palette.danger))
                                    .text_selectable(false));
            card.child(div().flex().justify_end().child(delete_button));
            custom_row.child(card);
        }
        custom_section.child(custom_row);
    }

    const std::string import_field_name =
        "cowriter_settings_custom_theme_path_" + std::to_string(g_custom_theme_input_round.load());
    Element import_row = div().flex().items_center().gap(8.0f).full_width().pt(4.0f);
    Element path_field = build_text_field(
        palette,
        import_field_name,
        view_model.custom_theme_path_input,
        "Path to Ghostty theme file…",
        false);
    path_field.grow(1.0f).basis(px(0.0f));
    path_field.on_text_change([](const std::string& field_text) {
        AppearanceSessionCache& cache = appearance_cache();
        std::lock_guard<std::mutex> cache_lock(cache.mutex);
        cache.custom_theme_path_input = field_text;
    });
    path_field.on_enter([&ui, &state_reference]() {
        SettingsView(state_reference).import_custom_theme_from_path(ui);
    });
    import_row.child(path_field);

    Element import_button =
        build_settings_button("Import theme", palette, SettingsButtonKind::Primary, false);
    import_button.on_click([&ui, &state_reference]() {
        SettingsView(state_reference).import_custom_theme_from_path(ui);
    });
    import_row.child(import_button);

    Element reload_button =
        build_settings_button("Reload", palette, SettingsButtonKind::Secondary, false);
    reload_button.on_click([&ui, &state_reference]() {
        SettingsView(state_reference).reload_custom_themes(ui);
    });
    import_row.child(reload_button);

    custom_section.child(import_row);
    page.child(custom_section);
    return page;
}

bamboo::Element SettingsView::render_gemini_oauth_panel(
    bamboo::Ui& ui, const ViewModel& view_model, bool) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element container = div().flex_col().full_width().gap(12.0f);
    const bool has_gemini_oauth =
        view_model.oauth_session.has_value() &&
        view_model.oauth_session->provider_id == "gemini";
    const bool is_waiting = has_gemini_oauth && view_model.oauth_session->waiting;

    if (is_waiting) {
        const std::string authorization_url = view_model.oauth_session->authorization_url;
        container.child(
            div()
                .flex()
                .items_center()
                .gap(8.0f)
                .child(svg_icon(
                    icons::kStatusRunning, 18.0f, to_bamboo_color(palette.accent)))
                .child(text("Waiting for you to sign in")
                           .text_size(15.5f)
                           .font_weight(FontWeight::SemiBold)
                           .text_color(to_bamboo_color(palette.text))
                           .text_selectable(false)));
        container.child(
            text("Finish signing in with Google in your browser. This panel updates "
                 "automatically when authentication completes.")
                .text_size(13.0f)
                .leading(1.48f)
                .text_color(to_bamboo_color(palette.text_2))
                .text_wrap(TextWrap::Wrap)
                .text_selectable(false));

        if (!authorization_url.empty()) {
            container.child(text("Authorization URL")
                                .text_size(12.5f)
                                .font_weight(FontWeight::Medium)
                                .text_color(to_bamboo_color(palette.text_2))
                                .text_selectable(false));
            container.child(
                div()
                    .full_width()
                    .p(10.0f)
                    .rounded(metrics::kRadiusControl)
                    .border(1.0f, to_bamboo_color(palette.border))
                    .bg(to_bamboo_color(palette.field_bg))
                    .child(text(authorization_url)
                               .text_size(12.0f)
                               .text_color(to_bamboo_color(palette.accent))
                               .text_wrap(TextWrap::Wrap)
                               .text_selectable(true)));
        }

        Element actions_row = div().flex().justify_end().gap(7.0f).pt(4.0f);
        if (!authorization_url.empty()) {
            Element open_browser_button = build_settings_button(
                "Open browser", palette, SettingsButtonKind::Secondary, false);
            open_browser_button.on_click([authorization_url]() {
                open_url_in_browser(authorization_url);
            });
            actions_row.child(open_browser_button);
        }
        Element cancel_button =
            build_settings_button("Cancel", palette, SettingsButtonKind::Danger, false);
        cancel_button.on_click([&ui, &state_reference]() {
            SettingsView(state_reference).dispatch_cancel_oauth(ui);
        });
        actions_row.child(cancel_button);
        container.child(actions_row);
        return container;
    }

    container.child(text("Sign in with Google")
                        .text_size(16.0f)
                        .font_weight(FontWeight::SemiBold)
                        .text_color(to_bamboo_color(palette.text))
                        .text_selectable(false));
    container.child(
        text("You'll authorize Cowriter in your browser on Google's own sign-in page. "
             "Cowriter never sees your password.")
            .text_size(13.0f)
            .leading(1.5f)
            .text_color(to_bamboo_color(palette.text_2))
            .text_wrap(TextWrap::Wrap)
            .text_selectable(false));

    if (has_gemini_oauth && view_model.oauth_session->error_message.has_value() &&
        !view_model.oauth_session->error_message->empty()) {
        container.child(
            div()
                .full_width()
                .p(10.0f)
                .rounded(metrics::kRadiusMd)
                .bg(to_bamboo_color(palette.danger_surface))
                .border(1.0f, to_bamboo_color(palette.danger_border))
                .child(text(*view_model.oauth_session->error_message)
                           .text_size(12.5f)
                           .text_color(to_bamboo_color(palette.danger))
                           .text_wrap(TextWrap::Wrap)));
    }

    Element actions_row = div().flex().justify_end().gap(7.0f).pt(6.0f);
    Element cancel_button =
        build_settings_button("Cancel", palette, SettingsButtonKind::Secondary, view_model.busy);
    if (!view_model.busy) {
        cancel_button.on_click([&ui]() {
            ui.state().set_string(kSettingsLayoutConfig.panel_provider_state_key, "");
            ui.state().set_bool(kSettingsLayoutConfig.confirm_disconnect_state_key, false);
            ui.request_repaint();
        });
    }
    Element sign_in_button = build_settings_button(
        view_model.busy ? "Starting sign-in…" : "Sign in with Google",
        palette,
        SettingsButtonKind::Primary,
        view_model.busy);
    if (!view_model.busy) {
        sign_in_button.on_click([&ui, &state_reference]() {
            SettingsView(state_reference).dispatch_connect_oauth(ui, "gemini");
        });
    }
    actions_row.child(cancel_button);
    actions_row.child(sign_in_button);
    container.child(actions_row);
    return container;
}

bamboo::Element SettingsView::render_provider_panel(
    bamboo::Ui& ui, const ViewModel& view_model, const std::string& provider_id) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    const ProviderConnection* connection = find_connection(view_model.connections, provider_id);
    const bool connected = (connection != nullptr);
    const std::string display_name = provider_display_title(provider_id);
    const bool is_ollama = (provider_id == "ollama");

    Element wrapper = div()
                          .flex()
                          .w(px(kSettingsLayoutConfig.provider_panel_width))
                          .h(pct(100.0f))
                          .shrink(0.0f);
    wrapper.child(div()
                      .w(px(1.0f))
                      .h(pct(100.0f))
                      .bg(to_bamboo_color(palette.border_soft))
                      .shrink(0.0f));

    Element panel = div()
                        .flex_col()
                        .grow(1.0f)
                        .basis(px(0.0f))
                        .h(pct(100.0f))
                        .rounded_tr(metrics::kRadiusLg)
                        .rounded_br(metrics::kRadiusLg)
                        .bg(to_bamboo_color(palette.dialog));

    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .gap(12.0f)
                         .min_h(px(60.0f))
                         .px(16.0f)
                         .py(13.0f)
                         .shrink(0.0f);
    header.child(text((connected ? "Manage " : "Connect ") + display_name)
                     .text_size(16.0f)
                     .font_weight(FontWeight::SemiBold)
                     .text_color(to_bamboo_color(palette.text))
                     .text_selectable(false));
    header.child(build_close_button(palette, [&ui]() {
        ui.state().set_string(kSettingsLayoutConfig.panel_provider_state_key, "");
        ui.state().set_bool(kSettingsLayoutConfig.confirm_disconnect_state_key, false);
        ui.request_repaint();
    }));
    panel.child(header);
    panel.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    Element body = div().flex_col().grow(1.0f).basis(px(0.0f)).px(18.0f).py(20.0f).gap(14.0f);

    if (is_ollama) {
        body.child(text("Ollama server address")
                       .text_size(16.0f)
                       .font_weight(FontWeight::SemiBold)
                       .text_color(to_bamboo_color(palette.text))
                       .text_selectable(false));
        body.child(text("Ollama runs your models on this computer. Leave the address below "
                        "as it is unless you changed it.")
                       .text_size(13.0f)
                       .leading(1.5f)
                       .text_color(to_bamboo_color(palette.text_2))
                       .text_wrap(TextWrap::Wrap)
                       .text_selectable(false));

        body.child(text("Server URL")
                       .text_size(13.0f)
                       .text_color(to_bamboo_color(palette.text_2))
                       .text_selectable(false));

        Element input_field = build_text_field(
            palette,
            "cowriter_settings_ollama_url",
            view_model.ollama_server_url,
            providers::kDefaultOllamaUrl,
            view_model.busy);
        input_field.on_text_change([&state_reference](const std::string& field_text) {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            state_reference.ollama_url_input = field_text;
        });
        input_field.on_enter([&ui, &state_reference]() {
            SettingsView(state_reference).dispatch_connect_ollama(ui);
        });
        body.child(input_field);
        body.child(text("Cowriter checks that the server answers. No key or password is needed.")
                       .text_size(12.5f)
                       .leading(1.44f)
                       .text_color(to_bamboo_color(palette.text_3))
                       .text_wrap(TextWrap::Wrap)
                       .text_selectable(false));

        Element actions_row = div().flex().justify_end().gap(7.0f).pt(6.0f);
        Element cancel_button =
            build_settings_button("Cancel", palette, SettingsButtonKind::Secondary, view_model.busy);
        if (!view_model.busy) {
            cancel_button.on_click([&ui]() {
                ui.state().set_string(kSettingsLayoutConfig.panel_provider_state_key, "");
                ui.state().set_bool(kSettingsLayoutConfig.confirm_disconnect_state_key, false);
                ui.request_repaint();
            });
        }
        Element submit_button = build_settings_button(
            view_model.busy ? "Checking server…" : (connected ? "Save" : "Connect"),
            palette,
            SettingsButtonKind::Primary,
            view_model.busy);
        if (!view_model.busy) {
            submit_button.on_click([&ui, &state_reference]() {
                SettingsView(state_reference).dispatch_connect_ollama(ui);
            });
        }
        actions_row.child(cancel_button);
        actions_row.child(submit_button);
        body.child(actions_row);
    } else {
        const bool is_openai = (provider_id == "openai");
        const std::string gemini_method =
            is_openai ? "api_key"
                      : ui.state().get_string(
                            kSettingsLayoutConfig.gemini_auth_method_state_key, "api_key");
        if (!is_openai) {
            Element method_tabs = div().flex().gap(6.0f).full_width();
            auto build_method_tab = [&ui, &palette, &gemini_method](
                                        const std::string& method_key,
                                        const std::string& label) {
                const bool is_active = (gemini_method == method_key);
                Element tab_button =
                    div()
                        .grow(1.0f)
                        .basis(px(0.0f))
                        .h(px(30.0f))
                        .flex()
                        .items_center()
                        .justify_center()
                        .rounded(metrics::kRadiusControl)
                        .border(1.0f,
                                to_bamboo_color(is_active ? palette.accent : palette.border))
                        .bg(to_bamboo_color(
                            is_active ? with_alpha(palette.accent, 12) : palette.elevated))
                        .cursor(Cursor::Hand)
                        .on_click([&ui, method_key]() {
                            ui.state().set_string(
                                kSettingsLayoutConfig.gemini_auth_method_state_key, method_key);
                            ui.request_repaint();
                        });
                tab_button.child(text(label)
                                     .text_size(12.5f)
                                     .font_weight(FontWeight::Medium)
                                     .text_color(
                                         to_bamboo_color(is_active ? palette.text : palette.text_2))
                                     .text_selectable(false));
                return tab_button;
            };
            method_tabs.child(build_method_tab("api_key", "API key"));
            method_tabs.child(build_method_tab("oauth", "Google sign-in"));
            body.child(method_tabs);
        }

        if (!is_openai && gemini_method == "oauth") {
            body.child(render_gemini_oauth_panel(ui, view_model, connected));
        } else {
        const std::string field_name =
            is_openai ? ("cowriter_settings_openai_key_" + std::to_string(g_openai_input_round.load()))
                      : ("cowriter_settings_gemini_key_" + std::to_string(g_gemini_input_round.load()));
        const std::string& field_value =
            is_openai ? view_model.openai_api_key : view_model.gemini_api_key;
        const std::string placeholder =
            is_openai ? "Paste your OpenAI API key (sk-...)" : "Paste your Google Gemini API key";

        body.child(text((connected ? "Paste a new " : "Paste your ") + display_name + " API key")
                       .text_size(16.0f)
                       .font_weight(FontWeight::SemiBold)
                       .text_color(to_bamboo_color(palette.text))
                       .text_selectable(false));
        body.child(text("Create one in your " + display_name + " account. Using " + display_name +
                        " is billed to that account.")
                       .text_size(13.0f)
                       .leading(1.5f)
                       .text_color(to_bamboo_color(palette.text_2))
                       .text_wrap(TextWrap::Wrap)
                       .text_selectable(false));

        body.child(text("API key")
                       .text_size(13.0f)
                       .text_color(to_bamboo_color(palette.text_2))
                       .text_selectable(false));

        Element input_field =
            build_text_field(palette, field_name, field_value, placeholder, view_model.busy);
        input_field.on_text_change([&state_reference, is_openai](const std::string& field_text) {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            if (is_openai) {
                state_reference.openai_api_key_input = field_text;
            } else {
                state_reference.gemini_api_key_input = field_text;
            }
        });
        input_field.on_enter([&ui, &state_reference, provider_id]() {
            SettingsView(state_reference).dispatch_connect_api_key(ui, provider_id);
        });
        body.child(input_field);
        body.child(text(connected
                            ? "Cowriter keeps the key in your system's keychain on this computer. "
                              "The old key is removed once the new one works."
                            : "Cowriter keeps the key in your system's keychain on this computer, "
                              "not in its own files.")
                       .text_size(12.5f)
                       .leading(1.44f)
                       .text_color(to_bamboo_color(palette.text_3))
                       .text_wrap(TextWrap::Wrap)
                       .text_selectable(false));

        Element actions_row = div().flex().justify_end().gap(7.0f).pt(6.0f);
        Element cancel_button =
            build_settings_button("Cancel", palette, SettingsButtonKind::Secondary, view_model.busy);
        if (!view_model.busy) {
            cancel_button.on_click([&ui]() {
                ui.state().set_string(kSettingsLayoutConfig.panel_provider_state_key, "");
                ui.state().set_bool(kSettingsLayoutConfig.confirm_disconnect_state_key, false);
                ui.request_repaint();
            });
        }
        Element submit_button = build_settings_button(
            view_model.busy ? "Checking key…" : (connected ? "Save key" : "Connect"),
            palette,
            SettingsButtonKind::Primary,
            view_model.busy);
        if (!view_model.busy) {
            submit_button.on_click([&ui, &state_reference, provider_id]() {
                SettingsView(state_reference).dispatch_connect_api_key(ui, provider_id);
            });
        }
        actions_row.child(cancel_button);
        actions_row.child(submit_button);
        body.child(actions_row);
        }
    }

    panel.child(body);

    if (connected) {
        const std::int64_t connection_id = connection->id;
        const bool confirming_disconnect =
            ui.state().get_bool(kSettingsLayoutConfig.confirm_disconnect_state_key, false);

        panel.child(div()
                        .full_width()
                        .h(px(1.0f))
                        .bg(to_bamboo_color(palette.border_soft))
                        .shrink(0.0f));
        Element disconnect_section = div().flex_col().px(18.0f).pt(12.0f).pb(16.0f).shrink(0.0f);
        if (confirming_disconnect) {
            disconnect_section.child(
                div()
                    .pb(10.0f)
                    .child(text("Disconnect " + display_name +
                                "? Projects that search their documents with it will need a "
                                "search model chosen again.")
                               .text_size(13.0f)
                               .leading(1.5f)
                               .text_color(to_bamboo_color(palette.text_2))
                               .text_wrap(TextWrap::Wrap)));
            Element confirm_row = div().flex().justify_end().gap(7.0f);
            Element keep_button = build_settings_button(
                "Keep it", palette, SettingsButtonKind::Secondary, view_model.busy);
            if (!view_model.busy) {
                keep_button.on_click([&ui]() {
                    ui.state().set_bool(kSettingsLayoutConfig.confirm_disconnect_state_key, false);
                    ui.request_repaint();
                });
            }
            Element disconnect_button = build_settings_button(
                view_model.busy ? "Disconnecting…" : "Disconnect",
                palette,
                SettingsButtonKind::Danger,
                view_model.busy);
            if (!view_model.busy) {
                disconnect_button.on_click([&ui, &state_reference, connection_id]() {
                    SettingsView(state_reference).dispatch_disconnect_provider(ui, connection_id);
                });
            }
            confirm_row.child(keep_button);
            confirm_row.child(disconnect_button);
            disconnect_section.child(confirm_row);
        } else {
            Element start_disconnect = div()
                                           .flex()
                                           .items_center()
                                           .h(px(30.0f))
                                           .px(10.0f)
                                           .rounded(metrics::kRadiusControl)
                                           .cursor(Cursor::Hand)
                                           .on_click([&ui]() {
                                               ui.state().set_bool(
                                                   kSettingsLayoutConfig
                                                       .confirm_disconnect_state_key,
                                                   true);
                                               ui.request_repaint();
                                           });
            Style hover_style;
            hover_style.bg = to_bamboo_color(palette.hover);
            start_disconnect.hover_style(hover_style);
            start_disconnect.child(text("Disconnect " + display_name + "…")
                                       .text_size(13.0f)
                                       .font_weight(FontWeight::Medium)
                                       .text_color(to_bamboo_color(palette.danger))
                                       .text_selectable(false));
            disconnect_section.child(start_disconnect);
        }
        panel.child(disconnect_section);
    }

    wrapper.child(panel);
    return wrapper;
}

bamboo::Element SettingsView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    const auto provider_controller = app_state_.provider_controller;
    if (provider_controller && !provider_controller->has_loaded()) {
        AppState& state_reference = app_state_;
        provider_controller->ensure_loaded_async(
            [&state_reference](bool, const ProviderSnapshot& provider_snapshot) {
                sync_provider_snapshot_to_app_state(state_reference, provider_snapshot);
            });
    }

    if (provider_controller) {
        g_last_painted_settings_revision.store(
            provider_controller->revision(), std::memory_order_release);
    }
    arm_settings_poll(ui, provider_controller);

    const ViewModel view_model = build_view_model();
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    const std::string active_section =
        ui.state().get_string(kSettingsLayoutConfig.active_section_state_key, "ai_model");
    const std::string panel_provider_id =
        ui.state().get_string(kSettingsLayoutConfig.panel_provider_state_key, "");
    const bool panel_open = (active_section == "ai_model" && !panel_provider_id.empty());

    Element root = div()
                       .flex()
                       .items_center()
                       .justify_center()
                       .size_full()
                       .p(kSettingsLayoutConfig.stage_padding)
                       .bg(to_bamboo_color(palette.bg));

    Element stage = div()
                        .flex()
                        .full_width()
                        .max_w(px(panel_open ? kSettingsLayoutConfig.stage_max_width_with_panel
                                             : kSettingsLayoutConfig.stage_max_width))
                        .h(pct(100.0f))
                        .max_h(px(640.0f))
                        .rounded(metrics::kRadiusLg)
                        .border(1.0f, to_bamboo_color(palette.dialog_border))
                        .bg(to_bamboo_color(palette.dialog))
                        .shadow(make_dialog_shadow(palette));

    stage.child(render_sidebar(ui, view_model, active_section));
    stage.child(div()
                    .w(px(1.0f))
                    .h(pct(100.0f))
                    .bg(to_bamboo_color(palette.border_soft))
                    .shrink(0.0f));

    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.axis = ScrollAxis::Vertical;
    scroll_options.mode = ScrollbarMode::Auto;

    Element content_viewport = div()
                                   .flex_col()
                                   .grow(1.0f)
                                   .basis(px(0.0f))
                                   .h(pct(100.0f))
                                   .pt(kSettingsLayoutConfig.content_padding_top)
                                   .px(kSettingsLayoutConfig.content_padding_x)
                                   .pb(kSettingsLayoutConfig.content_padding_bottom)
                                   .scroll_enabled(true)
                                   .scroll_options(scroll_options)
                                   .scroll_key(kSettingsLayoutConfig.settings_scroll_key);

    if (!panel_open) {
        content_viewport.child(
            build_close_button(palette, [&state_reference, &ui]() {
                {
                    std::lock_guard<std::mutex> lock(state_reference.mu);
                    state_reference.settings_open = false;
                }
                ui.request_repaint();
            })
                .absolute()
                .top(14.0f)
                .right(14.0f)
                .index(10));
    }

    if (active_section == "appearance") {
        content_viewport.child(render_appearance_section(ui, view_model));
    } else {
        content_viewport.child(render_ai_model_section(ui, view_model, panel_provider_id));
    }

    stage.child(content_viewport);

    if (panel_open) {
        stage.child(render_provider_panel(ui, view_model, panel_provider_id));
    }

    root.child(stage);
    return root;
}

bamboo::Element build_settings_view(bamboo::Ui& ui, AppState& state) {
    return SettingsView(state).render(ui);
}

}  // namespace cowriter::ui
