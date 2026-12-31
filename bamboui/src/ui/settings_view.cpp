#include "ui/settings_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/switch/SwitchApi.hpp>

#include <atomic>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/prefs.hpp"
#include "core/providers.hpp"
#include "core/text_utils.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct SettingsLayoutConfig {
    float content_max_width = 760.0f;
    float content_padding = 24.0f;
    float content_gap = 20.0f;
    float header_padding_x = 24.0f;
    float header_padding_y = 14.0f;
    float card_padding = 18.0f;
    float action_button_height = 34.0f;
    float action_button_padding_x = 14.0f;
    float action_button_font_size = 13.0f;
    float text_field_height = 36.0f;
    float text_field_padding_x = 12.0f;
    float text_field_font_size = 13.5f;
    float switch_width = 44.0f;
    float switch_height = 24.0f;
    float poll_interval_seconds = 0.05f;
    const char* poll_armed_state_key = "cowriter.settings.poll_armed";
    const char* settings_scroll_key = "cowriter_settings_scroll";
};

inline constexpr SettingsLayoutConfig kSettingsLayoutConfig{};

std::atomic<int> g_openai_input_round{0};
std::atomic<int> g_gemini_input_round{0};
std::atomic<std::uint64_t> g_last_painted_settings_revision{0};

void save_current_preferences_locked(const AppState& state_locked) {
    DesktopPrefs preferences = load_prefs();
    preferences.appearance = state_locked.dark_mode ? "dark" : "light";
    preferences.sidebar_collapsed = state_locked.sidebar_collapsed;
    preferences.last_project_id = state_locked.selected_project_id;
    preferences.last_connection_id = state_locked.selected_connection_id;
    preferences.last_model_id = state_locked.selected_model_id;
    save_prefs(preferences);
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

bamboo::Element build_action_button(
    const std::string& label,
    const Palette& palette,
    bool primary,
    bool danger,
    bool active,
    bool disabled) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = kSettingsLayoutConfig.action_button_font_size;
    button_props.weight = primary ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = kSettingsLayoutConfig.action_button_height;
    button_props.padding_x = kSettingsLayoutConfig.action_button_padding_x;
    button_props.radius = metrics::kRadiusControl;
    button_props.border = !primary;
    button_props.border_width = 1.0f;
    if (disabled) {
        button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border_soft.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        button_props.hover = false;
    } else if (danger) {
        button_props.background = TextUtils::format_hex_rgb(palette.danger_surface.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.danger_border.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.danger.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.danger_border.rgb);
    } else if (primary) {
        button_props.background = TextUtils::format_hex_rgb(palette.accent.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.accent_ink.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.focus.rgb);
    } else if (active) {
        button_props.background = TextUtils::format_hex_rgb(palette.active.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.accent.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
    } else {
        button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text_2.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
        button_props.hover_text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    }
    Element button_element = button::build(button_props);
    button_element.shrink(0.0f);
    if (!disabled) {
        button_element.cursor(Cursor::Hand);
    }
    return button_element;
}

bamboo::Element build_status_badge(bool connected, const Palette& palette) {
    using namespace bamboo;
    Element status_badge =
        div()
            .flex()
            .items_center()
            .gap(6.0f)
            .px(10.0f)
            .py(4.0f)
            .rounded_full()
            .bg(to_bamboo_color(palette.bg))
            .border(1.0f, to_bamboo_color(connected ? palette.status_completed : palette.border_soft))
            .shrink(0.0f);
    status_badge.child(
        div()
            .size(px(7.0f), px(7.0f))
            .rounded_full()
            .bg(to_bamboo_color(connected ? palette.status_completed : palette.text_3)));
    status_badge.child(
        text(connected ? "Connected" : "Disconnected")
            .text_size(12.0f)
            .font_weight(FontWeight::Medium)
            .text_color(to_bamboo_color(connected ? palette.status_completed : palette.text_3))
            .text_selectable(false));
    return status_badge;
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
    input_field.grow(1.0f).basis(px(0.0f));
    return input_field;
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

}  // namespace

SettingsView::SettingsView(AppState& app_state) : app_state_(app_state) {}

SettingsView::ViewModel SettingsView::build_view_model() const {
    ViewModel view_model;
    const auto provider_controller = app_state_.provider_controller;
    const ProviderSnapshot provider_snapshot =
        provider_controller ? provider_controller->snapshot() : ProviderSnapshot{};

    std::lock_guard<std::mutex> lock(app_state_.mu);
    view_model.palette = app_state_.palette();
    view_model.dark_mode = app_state_.dark_mode;
    view_model.busy = provider_snapshot.busy || app_state_.settings_busy;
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

void SettingsView::apply_appearance(bamboo::Ui& ui, bool dark_mode) const {
    Palette next_palette;
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        app_state_.dark_mode = dark_mode;
        next_palette = app_state_.palette();
        save_current_preferences_locked(app_state_);
    }
    bamboo::Theme::set(make_bamboo_theme(next_palette));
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

void SettingsView::dispatch_disconnect_provider(
    bamboo::Ui& ui, std::int64_t connection_id) const {
    const auto provider_controller = app_state_.provider_controller;
    if (!provider_controller) {
        return;
    }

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

bamboo::Element SettingsView::render_header(bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .px(kSettingsLayoutConfig.header_padding_x)
                         .py(kSettingsLayoutConfig.header_padding_y)
                         .shrink(0.0f)
                         .bg(to_bamboo_color(palette.elevated));

    Element title_column = div().flex_col().gap(2.0f);
    title_column.child(text("Settings")
                           .text_size(19.0f)
                           .font_weight(FontWeight::SemiBold)
                           .text_color(to_bamboo_color(palette.text))
                           .text_selectable(false));
    title_column.child(text("Appearance and AI provider connections.")
                           .text_size(12.5f)
                           .text_color(to_bamboo_color(palette.text_3))
                           .text_selectable(false));
    header.child(title_column);

    Element header_actions = div().flex().items_center().gap(8.0f).shrink(0.0f);
    if (view_model.busy) {
        header_actions.child(text("Updating...")
                                 .text_size(12.5f)
                                 .text_color(to_bamboo_color(palette.status_running))
                                 .text_selectable(false));
    }
    Element back_button = build_action_button("Back", palette, false, false, false, false);
    back_button.on_click([&state_reference, &ui]() {
        {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            state_reference.settings_open = false;
        }
        ui.request_repaint();
    });
    header_actions.child(back_button);
    header.child(header_actions);
    return header;
}

bamboo::Element SettingsView::render_feedback_banners(
    bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element banners_column = div().flex_col().full_width().gap(10.0f);

    if (view_model.error_message.has_value() && !view_model.error_message->empty()) {
        Element error_banner = div()
                                   .flex()
                                   .items_center()
                                   .justify_between()
                                   .gap(12.0f)
                                   .full_width()
                                   .px(14.0f)
                                   .py(10.0f)
                                   .rounded(metrics::kRadiusMd)
                                   .bg(to_bamboo_color(palette.danger_surface))
                                   .border(1.0f, to_bamboo_color(palette.danger_border));
        error_banner.child(text(*view_model.error_message)
                               .text_size(13.0f)
                               .text_color(to_bamboo_color(palette.danger))
                               .text_wrap(TextWrap::Wrap)
                               .grow(1.0f));
        Element dismiss_button =
            build_action_button("Dismiss", palette, false, true, false, false);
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
        error_banner.child(dismiss_button);
        banners_column.child(error_banner);
    }

    if (view_model.status_message.has_value() && !view_model.status_message->empty()) {
        Element status_banner = div()
                                    .flex()
                                    .items_center()
                                    .justify_between()
                                    .gap(12.0f)
                                    .full_width()
                                    .px(14.0f)
                                    .py(10.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .bg(to_bamboo_color(palette.elevated))
                                    .border(1.0f, to_bamboo_color(palette.status_completed));
        status_banner.child(text(*view_model.status_message)
                                .text_size(13.0f)
                                .text_color(to_bamboo_color(palette.text))
                                .text_wrap(TextWrap::Wrap)
                                .grow(1.0f));
        Element dismiss_button =
            build_action_button("Dismiss", palette, false, false, false, false);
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
        status_banner.child(dismiss_button);
        banners_column.child(status_banner);
    }

    return banners_column;
}

bamboo::Element SettingsView::render_appearance_card(
    bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element appearance_card = div()
                                  .flex_col()
                                  .full_width()
                                  .p(kSettingsLayoutConfig.card_padding)
                                  .gap(14.0f)
                                  .rounded(metrics::kRadiusCard)
                                  .border(1.0f, to_bamboo_color(palette.border_soft))
                                  .bg(to_bamboo_color(palette.elevated));

    Element appearance_header = div().flex_col().gap(3.0f);
    appearance_header.child(text("Appearance")
                                .text_size(16.0f)
                                .font_weight(FontWeight::SemiBold)
                                .text_color(to_bamboo_color(palette.text))
                                .text_selectable(false));
    appearance_header.child(text("Switch between dark and light themes for the workspace.")
                                .text_size(13.0f)
                                .text_color(to_bamboo_color(palette.text_3))
                                .text_selectable(false));
    appearance_card.child(appearance_header);

    Element theme_row = div()
                            .flex()
                            .items_center()
                            .justify_between()
                            .full_width()
                            .pt(4.0f)
                            .gap(12.0f);

    Element toggle_group = div().flex().items_center().gap(10.0f);
    toggle::SwitchProps switch_props;
    switch_props.checked = view_model.dark_mode;
    switch_props.width = kSettingsLayoutConfig.switch_width;
    switch_props.height = kSettingsLayoutConfig.switch_height;
    switch_props.track_color = TextUtils::format_hex_rgb(palette.border.rgb);
    switch_props.track_on_color = TextUtils::format_hex_rgb(palette.accent.rgb);
    switch_props.thumb_color = TextUtils::format_hex_rgb(palette.elevated.rgb);
    switch_props.thumb_on_color = TextUtils::format_hex_rgb(palette.accent_ink.rgb);
    switch_props.on_change = [&ui, &state_reference](bool next_dark_mode) {
        SettingsView(state_reference).apply_appearance(ui, next_dark_mode);
    };
    toggle_group.child(toggle::build(switch_props, ui));
    toggle_group.child(text(view_model.dark_mode ? "Dark mode" : "Light mode")
                           .text_size(14.0f)
                           .font_weight(FontWeight::Medium)
                           .text_color(to_bamboo_color(palette.text))
                           .text_selectable(false));
    theme_row.child(toggle_group);

    Element mode_pills = div().flex().items_center().gap(6.0f).shrink(0.0f);
    Element light_mode_button =
        build_action_button("Light", palette, false, false, !view_model.dark_mode, false);
    light_mode_button.on_click([&ui, &state_reference]() {
        SettingsView(state_reference).apply_appearance(ui, false);
    });
    Element dark_mode_button =
        build_action_button("Dark", palette, false, false, view_model.dark_mode, false);
    dark_mode_button.on_click([&ui, &state_reference]() {
        SettingsView(state_reference).apply_appearance(ui, true);
    });
    mode_pills.child(light_mode_button);
    mode_pills.child(dark_mode_button);
    theme_row.child(mode_pills);

    appearance_card.child(theme_row);
    return appearance_card;
}

bamboo::Element SettingsView::render_provider_card(
    bamboo::Ui& ui,
    const ViewModel& view_model,
    const std::string& provider_id,
    const std::string& title,
    const std::string& subtitle,
    const std::string& field_label,
    bamboo::Element input_field,
    const std::string& connect_label,
    std::function<void()> on_connect) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    const ProviderConnection* connection = find_connection(view_model.connections, provider_id);
    const bool connected = (connection != nullptr);

    Element card = div()
                       .flex_col()
                       .full_width()
                       .p(kSettingsLayoutConfig.card_padding)
                       .gap(12.0f)
                       .rounded(metrics::kRadiusCard)
                       .border(1.0f, to_bamboo_color(connected ? palette.border : palette.border_soft))
                       .bg(to_bamboo_color(palette.elevated));

    Element top_row = div().flex().items_center().justify_between().full_width().gap(12.0f);

    Element provider_details = div().flex_col().gap(2.0f).grow(1.0f).basis(px(0.0f));
    provider_details.child(text(title)
                               .text_size(15.0f)
                               .font_weight(FontWeight::SemiBold)
                               .text_color(to_bamboo_color(palette.text))
                               .text_selectable(false));
    provider_details.child(text(subtitle)
                               .text_size(12.5f)
                               .text_color(to_bamboo_color(palette.text_3))
                               .text_selectable(false));
    top_row.child(provider_details);

    Element status_group = div().flex().items_center().gap(8.0f).shrink(0.0f);
    status_group.child(build_status_badge(connected, palette));
    if (connected) {
        const std::int64_t connection_id = connection->id;
        Element disconnect_button =
            build_action_button("Disconnect", palette, false, true, false, view_model.busy);
        if (!view_model.busy) {
            disconnect_button.on_click([&ui, &state_reference, connection_id]() {
                SettingsView(state_reference).dispatch_disconnect_provider(ui, connection_id);
            });
        }
        status_group.child(disconnect_button);
    }
    top_row.child(status_group);
    card.child(top_row);

    if (connected) {
        std::string account_detail = connection->account_label;
        if (account_detail.empty() && connection->endpoint_url.has_value()) {
            account_detail = *connection->endpoint_url;
        }
        std::size_t model_count = 0;
        if (const auto models_entry = view_model.models_by_connection.find(connection->id);
            models_entry != view_model.models_by_connection.end()) {
            model_count = models_entry->second.size();
        }

        Element connection_metadata_row = div()
                                              .flex()
                                              .items_center()
                                              .gap(10.0f)
                                              .px(10.0f)
                                              .py(6.0f)
                                              .rounded(metrics::kRadiusSm)
                                              .bg(to_bamboo_color(palette.bg));
        if (!account_detail.empty()) {
            connection_metadata_row.child(text("Account: " + account_detail)
                                              .text_size(12.5f)
                                              .text_color(to_bamboo_color(palette.text_2))
                                              .ellipsis());
        }
        if (model_count > 0) {
            connection_metadata_row.child(
                text(std::to_string(model_count) + (model_count == 1 ? " model" : " models"))
                    .text_size(12.0f)
                    .text_color(to_bamboo_color(palette.text_3))
                    .text_selectable(false));
        }
        card.child(connection_metadata_row);
    }

    card.child(text(field_label)
                   .text_size(12.0f)
                   .font_weight(FontWeight::Medium)
                   .text_color(to_bamboo_color(palette.text_2))
                   .text_selectable(false));

    Element form_row = div().flex().items_center().full_width().gap(10.0f);
    form_row.child(std::move(input_field));

    Element connect_button = build_action_button(
        connect_label, palette, !connected, false, false, view_model.busy);
    if (!view_model.busy) {
        connect_button.on_click(std::move(on_connect));
    }
    form_row.child(connect_button);
    card.child(form_row);

    return card;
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

    Element root = div().flex_col().size_full().bg(to_bamboo_color(palette.bg));
    root.child(render_header(ui, view_model));
    root.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.axis = ScrollAxis::Vertical;
    scroll_options.mode = ScrollbarMode::Auto;

    Element viewport = div()
                           .flex_col()
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .full_width()
                           .scroll_enabled(true)
                           .scroll_options(scroll_options)
                           .scroll_key(kSettingsLayoutConfig.settings_scroll_key);

    Element content = div()
                          .flex_col()
                          .full_width()
                          .max_w(px(kSettingsLayoutConfig.content_max_width))
                          .margin_auto_x()
                          .px(kSettingsLayoutConfig.content_padding)
                          .py(kSettingsLayoutConfig.content_padding)
                          .gap(kSettingsLayoutConfig.content_gap);

    const bool has_error_banner =
        view_model.error_message.has_value() && !view_model.error_message->empty();
    const bool has_status_banner =
        view_model.status_message.has_value() && !view_model.status_message->empty();
    if (has_error_banner || has_status_banner) {
        content.child(render_feedback_banners(ui, view_model));
    }

    content.child(render_appearance_card(ui, view_model));

    // ── Provider Connections section ────────────────────────────────────────
    Element providers_header = div().flex().items_center().justify_between().full_width().gap(12.0f);
    Element providers_title_column = div().flex_col().gap(3.0f);
    providers_title_column.child(text("Provider Connections")
                                     .text_size(16.0f)
                                     .font_weight(FontWeight::SemiBold)
                                     .text_color(to_bamboo_color(palette.text))
                                     .text_selectable(false));
    providers_title_column.child(text("Connect OpenAI, Google Gemini, or a local Ollama server.")
                                     .text_size(13.0f)
                                     .text_color(to_bamboo_color(palette.text_3))
                                     .text_selectable(false));
    providers_header.child(providers_title_column);

    Element refresh_button =
        build_action_button("Refresh", palette, false, false, false, view_model.busy);
    if (!view_model.busy) {
        refresh_button.on_click([&ui, &state_reference]() {
            SettingsView(state_reference).dispatch_refresh_providers(ui);
        });
    }
    providers_header.child(refresh_button);
    content.child(providers_header);

    // 1. OpenAI
    {
        const std::string field_name = "cowriter_settings_openai_key_" +
                                       std::to_string(g_openai_input_round.load());
        Element input_field = build_text_field(
            palette,
            field_name,
            view_model.openai_api_key,
            "Paste your OpenAI API key (sk-...)",
            view_model.busy);
        input_field.on_text_change([&state_reference](const std::string& field_text) {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            state_reference.openai_api_key_input = field_text;
        });
        input_field.on_enter([&ui, &state_reference]() {
            SettingsView(state_reference).dispatch_connect_api_key(ui, "openai");
        });
        const bool connected = (find_connection(view_model.connections, "openai") != nullptr);
        content.child(render_provider_card(
            ui,
            view_model,
            "openai",
            "OpenAI",
            "Cloud models via OpenAI API key.",
            "API Key",
            std::move(input_field),
            connected ? "Update Key" : "Connect",
            [&ui, &state_reference]() {
                SettingsView(state_reference).dispatch_connect_api_key(ui, "openai");
            }));
    }

    // 2. Google Gemini
    {
        const std::string field_name = "cowriter_settings_gemini_key_" +
                                       std::to_string(g_gemini_input_round.load());
        Element input_field = build_text_field(
            palette,
            field_name,
            view_model.gemini_api_key,
            "Paste your Google Gemini API key",
            view_model.busy);
        input_field.on_text_change([&state_reference](const std::string& field_text) {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            state_reference.gemini_api_key_input = field_text;
        });
        input_field.on_enter([&ui, &state_reference]() {
            SettingsView(state_reference).dispatch_connect_api_key(ui, "gemini");
        });
        const bool connected = (find_connection(view_model.connections, "gemini") != nullptr);
        content.child(render_provider_card(
            ui,
            view_model,
            "gemini",
            "Google Gemini",
            "Cloud models via Google AI Studio API key.",
            "API Key",
            std::move(input_field),
            connected ? "Update Key" : "Connect",
            [&ui, &state_reference]() {
                SettingsView(state_reference).dispatch_connect_api_key(ui, "gemini");
            }));
    }

    // 3. Ollama
    {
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
        const bool connected = (find_connection(view_model.connections, "ollama") != nullptr);
        content.child(render_provider_card(
            ui,
            view_model,
            "ollama",
            "Ollama",
            "Run local models on your own machine.",
            "Server URL",
            std::move(input_field),
            connected ? "Reconnect" : "Connect",
            [&ui, &state_reference]() {
                SettingsView(state_reference).dispatch_connect_ollama(ui);
            }));
    }

    viewport.child(content);
    root.child(viewport);
    return root;
}

bamboo::Element build_settings_view(bamboo::Ui& ui, AppState& state) {
    return SettingsView(state).render(ui);
}

}  // namespace cowriter::ui
