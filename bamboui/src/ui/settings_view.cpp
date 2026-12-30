#include "ui/settings_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/switch/SwitchApi.hpp>

#include <atomic>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/prefs.hpp"
#include "core/providers.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

std::atomic<int> g_openai_input_round{0};
std::atomic<int> g_gemini_input_round{0};

bamboo::Color to_color(RgbHex color_value) {
    if (color_value.alpha == 255) {
        return bamboo::rgb(color_value.rgb);
    }
    return bamboo::rgba(color_value.rgb, color_value.alpha);
}

std::string format_hex_color(RgbHex color_value) {
    char hex_buffer[16];
    std::snprintf(hex_buffer, sizeof(hex_buffer), "#%06x", color_value.rgb & 0xFFFFFFu);
    return std::string(hex_buffer);
}

std::string trim_whitespace(std::string_view text) {
    std::size_t start_offset = 0;
    while (start_offset < text.size() &&
           (text[start_offset] == ' ' || text[start_offset] == '\t' ||
            text[start_offset] == '\n' || text[start_offset] == '\r')) {
        ++start_offset;
    }
    std::size_t end_offset = text.size();
    while (end_offset > start_offset &&
           (text[end_offset - 1] == ' ' || text[end_offset - 1] == '\t' ||
            text[end_offset - 1] == '\n' || text[end_offset - 1] == '\r')) {
        --end_offset;
    }
    return std::string(text.substr(start_offset, end_offset - start_offset));
}

void arm_settings_poll(bamboo::Ui& ui) {
    constexpr const char* kPollArmedKey = "cowriter.settings.poll_armed";
    if (ui.state().get_bool(kPollArmedKey, false)) {
        return;
    }
    ui.state().set_bool(kPollArmedKey, true);
    ui.schedule_after(0.05f, [&ui]() {
        ui.state().set_bool("cowriter.settings.poll_armed", false);
        ui.request_repaint();
    });
}

void save_current_preferences_locked(const AppState& state) {
    DesktopPrefs preferences = load_prefs();
    preferences.appearance = state.dark_mode ? "dark" : "light";
    preferences.sidebar_collapsed = state.sidebar_collapsed;
    preferences.last_project_id = state.selected_project_id;
    preferences.last_connection_id = state.selected_connection_id;
    preferences.last_model_id = state.selected_model_id;
    save_prefs(preferences);
}

void apply_appearance(bamboo::Ui& ui, AppState& state, bool dark_mode) {
    Palette next_palette;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        state.dark_mode = dark_mode;
        next_palette = state.palette();
        save_current_preferences_locked(state);
    }
    bamboo::Theme::set(make_bamboo_theme(next_palette));
    ui.request_repaint();
}

void reload_connections_and_models(
    AppState& state,
    const std::shared_ptr<CowriterApi>& api_client,
    const std::optional<std::int64_t>& preferred_connection_id = std::nullopt) {
    const auto connections_result = api_client->list_connections();
    if (!connections_result.ok()) {
        return;
    }
    std::map<std::int64_t, std::vector<ProviderModel>> fetched_models;
    for (const auto& connection : *connections_result.value) {
        const auto models_result = api_client->list_models(connection.id);
        if (models_result.ok()) {
            fetched_models[connection.id] = *models_result.value;
        }
    }

    std::lock_guard<std::mutex> lock(state.mu);
    state.connections = *connections_result.value;
    state.models_by_connection = std::move(fetched_models);

    auto pick_first_model = [&](std::int64_t connection_id) -> std::optional<std::string> {
        const auto models_entry = state.models_by_connection.find(connection_id);
        if (models_entry == state.models_by_connection.end() || models_entry->second.empty()) {
            return std::nullopt;
        }
        const auto chat_models = providers::filter_chat_models(models_entry->second);
        if (!chat_models.empty()) return chat_models.front().id;
        return models_entry->second.front().id;
    };

    if (preferred_connection_id.has_value()) {
        state.selected_connection_id = preferred_connection_id;
        state.selected_model_id = pick_first_model(*preferred_connection_id);
        save_current_preferences_locked(state);
        return;
    }

    bool selected_still_exists = false;
    if (state.selected_connection_id.has_value()) {
        for (const auto& connection : state.connections) {
            if (connection.id == *state.selected_connection_id) {
                selected_still_exists = true;
                break;
            }
        }
    }
    if (!selected_still_exists) {
        if (!state.connections.empty()) {
            state.selected_connection_id = state.connections.front().id;
            state.selected_model_id = pick_first_model(state.connections.front().id);
        } else {
            state.selected_connection_id = std::nullopt;
            state.selected_model_id = std::nullopt;
        }
        save_current_preferences_locked(state);
    }
}

void spawn_refresh_providers(bamboo::Ui& ui, AppState& state) {
    std::shared_ptr<CowriterApi> api_client;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.settings_busy) return;
        state.settings_busy = true;
        state.settings_error_message = std::nullopt;
        state.settings_status_message = std::nullopt;
        api_client = state.api;
    }
    arm_settings_poll(ui);
    ui.request_repaint();

    if (!api_client) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.settings_busy = false;
        state.settings_error_message = "API client is not configured.";
        return;
    }

    std::thread([&state, api_client = std::move(api_client)]() {
        const auto supported_providers_result = api_client->list_supported_providers();
        if (supported_providers_result.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.supported_providers = *supported_providers_result.value;
        }
        reload_connections_and_models(state, api_client);
        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_status_message = "Provider connections refreshed.";
        }
    }).detach();
}

void spawn_connect_api_key(bamboo::Ui& ui,
                           AppState& state,
                           const std::string& provider_id,
                           const std::string& display_name) {
    std::shared_ptr<CowriterApi> api_client;
    std::string trimmed_api_key;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.settings_busy) return;
        const std::string& raw_api_key = (provider_id == "openai") ? state.openai_api_key_input
                                                                   : state.gemini_api_key_input;
        trimmed_api_key = trim_whitespace(raw_api_key);
        if (trimmed_api_key.empty()) {
            state.settings_error_message = "Enter an API key for " + display_name + " first.";
            state.settings_status_message = std::nullopt;
            ui.request_repaint();
            return;
        }
        state.settings_busy = true;
        state.settings_error_message = std::nullopt;
        state.settings_status_message = std::nullopt;
        api_client = state.api;
    }

    arm_settings_poll(ui);
    ui.request_repaint();

    if (!api_client) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.settings_busy = false;
        state.settings_error_message = "API client is not configured.";
        return;
    }

    std::thread([&state, api_client = std::move(api_client), provider_id, display_name,
                 api_key = std::move(trimmed_api_key)]() {
        ConnectProviderInput connect_input;
        connect_input.provider_id = provider_id;
        connect_input.auth_method = ConnectableAuthMethod::ApiKey;
        connect_input.api_key = api_key;

        const auto connect_result = api_client->connect_provider(connect_input);
        if (!connect_result.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_error_message =
                connect_result.error.has_value() ? connect_result.error->message
                                                 : ("Failed to connect " + display_name + ".");
            return;
        }

        std::optional<std::int64_t> connected_id;
        if (connect_result.value->connected.has_value()) {
            connected_id = connect_result.value->connected->id;
        }

        {
            std::lock_guard<std::mutex> lock(state.mu);
            if (provider_id == "openai") {
                state.openai_api_key_input.clear();
                g_openai_input_round.fetch_add(1);
            } else if (provider_id == "gemini") {
                state.gemini_api_key_input.clear();
                g_gemini_input_round.fetch_add(1);
            }
        }

        reload_connections_and_models(state, api_client, connected_id);

        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_status_message = display_name + " connected.";
        }
    }).detach();
}

void spawn_connect_ollama(bamboo::Ui& ui, AppState& state) {
    std::shared_ptr<CowriterApi> api_client;
    std::string normalized_url;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.settings_busy) return;
        const std::string trimmed_url = trim_whitespace(state.ollama_url_input);
        if (trimmed_url.empty()) {
            state.settings_error_message =
                "Enter an Ollama server URL (e.g. http://127.0.0.1:11434).";
            state.settings_status_message = std::nullopt;
            ui.request_repaint();
            return;
        }
        if (const auto validation_error = providers::validate_ollama_url(trimmed_url);
            validation_error.has_value()) {
            state.settings_error_message = *validation_error;
            state.settings_status_message = std::nullopt;
            ui.request_repaint();
            return;
        }
        normalized_url = providers::normalize_ollama_url(trimmed_url);
        state.ollama_url_input = normalized_url;
        state.settings_busy = true;
        state.settings_error_message = std::nullopt;
        state.settings_status_message = std::nullopt;
        api_client = state.api;
    }

    arm_settings_poll(ui);
    ui.request_repaint();

    if (!api_client) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.settings_busy = false;
        state.settings_error_message = "API client is not configured.";
        return;
    }

    std::thread([&state, api_client = std::move(api_client),
                 server_url = std::move(normalized_url)]() {
        ConnectProviderInput connect_input;
        connect_input.provider_id = "ollama";
        connect_input.auth_method = ConnectableAuthMethod::Local;
        connect_input.server_url = server_url;

        const auto connect_result = api_client->connect_provider(connect_input);
        if (!connect_result.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_error_message = connect_result.error.has_value()
                                               ? connect_result.error->message
                                               : "Failed to connect Ollama.";
            return;
        }

        std::optional<std::int64_t> connected_id;
        if (connect_result.value->connected.has_value()) {
            connected_id = connect_result.value->connected->id;
        }

        reload_connections_and_models(state, api_client, connected_id);

        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_status_message = "Ollama connected at " + server_url + ".";
        }
    }).detach();
}

void spawn_disconnect_provider(bamboo::Ui& ui,
                               AppState& state,
                               std::int64_t connection_id,
                               const std::string& display_name) {
    std::shared_ptr<CowriterApi> api_client;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.settings_busy) return;
        state.settings_busy = true;
        state.settings_error_message = std::nullopt;
        state.settings_status_message = std::nullopt;
        api_client = state.api;
    }

    arm_settings_poll(ui);
    ui.request_repaint();

    if (!api_client) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.settings_busy = false;
        state.settings_error_message = "API client is not configured.";
        return;
    }

    std::thread([&state, api_client = std::move(api_client), connection_id, display_name]() {
        const EmptyResult disconnect_result = api_client->disconnect_provider(connection_id);
        if (!disconnect_result.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_error_message =
                disconnect_result.error.has_value()
                    ? disconnect_result.error->message
                    : ("Failed to disconnect " + display_name + ".");
            return;
        }

        reload_connections_and_models(state, api_client);

        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_status_message = display_name + " disconnected.";
        }
    }).detach();
}

bamboo::Element build_action_button(const std::string& label,
                                    const Palette& palette,
                                    bool primary,
                                    bool danger,
                                    bool active,
                                    bool disabled) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = 13.0f;
    button_props.weight = primary ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = 34.0f;
    button_props.padding_x = 14.0f;
    button_props.radius = metrics::kRadiusControl;
    button_props.border = !primary;
    button_props.border_width = 1.0f;
    if (disabled) {
        button_props.background = format_hex_color(palette.elevated);
        button_props.border_color = format_hex_color(palette.border_soft);
        button_props.text_color = format_hex_color(palette.text_3);
        button_props.hover = false;
    } else if (danger) {
        button_props.background = format_hex_color(palette.danger_surface);
        button_props.border_color = format_hex_color(palette.danger_border);
        button_props.text_color = format_hex_color(palette.danger);
        button_props.hover_background = format_hex_color(palette.danger_border);
    } else if (primary) {
        button_props.background = format_hex_color(palette.accent);
        button_props.text_color = format_hex_color(palette.accent_ink);
        button_props.hover_background = format_hex_color(palette.focus);
    } else if (active) {
        button_props.background = format_hex_color(palette.active);
        button_props.border_color = format_hex_color(palette.accent);
        button_props.text_color = format_hex_color(palette.text);
        button_props.hover_background = format_hex_color(palette.hover);
    } else {
        button_props.background = format_hex_color(palette.elevated);
        button_props.border_color = format_hex_color(palette.border);
        button_props.text_color = format_hex_color(palette.text_2);
        button_props.hover_background = format_hex_color(palette.hover);
        button_props.hover_text_color = format_hex_color(palette.text);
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
            .bg(to_color(palette.bg))
            .border(1.0f, to_color(connected ? palette.status_completed : palette.border_soft))
            .shrink(0.0f);
    status_badge.child(div()
                           .size(px(7.0f), px(7.0f))
                           .rounded_full()
                           .bg(to_color(connected ? palette.status_completed : palette.text_3)));
    status_badge.child(text(connected ? "Connected" : "Disconnected")
                           .text_size(12.0f)
                           .font_weight(FontWeight::Medium)
                           .text_color(to_color(connected ? palette.status_completed : palette.text_3))
                           .text_selectable(false));
    return status_badge;
}

const ProviderConnection* find_connection(const std::vector<ProviderConnection>& connections,
                                          const std::string& provider_id) {
    for (const auto& connection : connections) {
        if (connection.provider_id == provider_id) {
            return &connection;
        }
    }
    return nullptr;
}

}  // namespace

bamboo::Element build_settings_view(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    Palette palette;
    bool dark_mode = true;
    bool settings_busy = false;
    std::vector<ProviderConnection> connections;
    std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection;
    std::string openai_api_key;
    std::string gemini_api_key;
    std::string ollama_server_url;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        palette = state.palette();
        dark_mode = state.dark_mode;
        settings_busy = state.settings_busy;
        connections = state.connections;
        models_by_connection = state.models_by_connection;
        openai_api_key = state.openai_api_key_input;
        gemini_api_key = state.gemini_api_key_input;
        ollama_server_url = state.ollama_url_input;
        status_message = state.settings_status_message;
        error_message = state.settings_error_message;
    }

    if (settings_busy) {
        arm_settings_poll(ui);
    }

    Element root = div().flex_col().size_full().bg(to_color(palette.bg));

    // ── Header ──────────────────────────────────────────────────────────────
    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .px(24.0f)
                         .py(14.0f)
                         .shrink(0.0f)
                         .bg(to_color(palette.elevated));

    Element title_column = div().flex_col().gap(2.0f);
    title_column.child(text("Settings")
                           .text_size(19.0f)
                           .font_weight(FontWeight::SemiBold)
                           .text_color(to_color(palette.text))
                           .text_selectable(false));
    title_column.child(text("Appearance and AI provider connections.")
                           .text_size(12.5f)
                           .text_color(to_color(palette.text_3))
                           .text_selectable(false));
    header.child(title_column);

    Element header_actions = div().flex().items_center().gap(8.0f).shrink(0.0f);
    if (settings_busy) {
        header_actions.child(text("Updating...")
                                 .text_size(12.5f)
                                 .text_color(to_color(palette.status_running))
                                 .text_selectable(false));
    }
    Element back_button = build_action_button("Back", palette, false, false, false, false);
    back_button.on_click([&state, &ui]() {
        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_open = false;
        }
        ui.request_repaint();
    });
    header_actions.child(back_button);
    header.child(header_actions);

    root.child(header);
    root.child(div().full_width().h(px(1.0f)).bg(to_color(palette.border_soft)).shrink(0.0f));

    // ── Scrollable content ──────────────────────────────────────────────────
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
                           .scroll_key("cowriter_settings_scroll");

    Element content = div()
                          .flex_col()
                          .full_width()
                          .max_w(px(760.0f))
                          .margin_auto_x()
                          .px(24.0f)
                          .py(24.0f)
                          .gap(20.0f);

    // ── Status / error feedback banners ─────────────────────────────────────
    if (error_message.has_value() && !error_message->empty()) {
        Element error_banner = div()
                                   .flex()
                                   .items_center()
                                   .justify_between()
                                   .gap(12.0f)
                                   .full_width()
                                   .px(14.0f)
                                   .py(10.0f)
                                   .rounded(metrics::kRadiusMd)
                                   .bg(to_color(palette.danger_surface))
                                   .border(1.0f, to_color(palette.danger_border));
        error_banner.child(text(*error_message)
                               .text_size(13.0f)
                               .text_color(to_color(palette.danger))
                               .text_wrap(TextWrap::Wrap)
                               .grow(1.0f));
        Element dismiss_button =
            build_action_button("Dismiss", palette, false, true, false, false);
        dismiss_button.on_click([&state, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.settings_error_message = std::nullopt;
            }
            ui.request_repaint();
        });
        error_banner.child(dismiss_button);
        content.child(error_banner);
    }

    if (status_message.has_value() && !status_message->empty()) {
        Element status_banner = div()
                                    .flex()
                                    .items_center()
                                    .justify_between()
                                    .gap(12.0f)
                                    .full_width()
                                    .px(14.0f)
                                    .py(10.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .bg(to_color(palette.elevated))
                                    .border(1.0f, to_color(palette.status_completed));
        status_banner.child(text(*status_message)
                                .text_size(13.0f)
                                .text_color(to_color(palette.text))
                                .text_wrap(TextWrap::Wrap)
                                .grow(1.0f));
        Element dismiss_button =
            build_action_button("Dismiss", palette, false, false, false, false);
        dismiss_button.on_click([&state, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.settings_status_message = std::nullopt;
            }
            ui.request_repaint();
        });
        status_banner.child(dismiss_button);
        content.child(status_banner);
    }

    // ── Appearance section ──────────────────────────────────────────────────
    Element appearance_card = div()
                                  .flex_col()
                                  .full_width()
                                  .p(18.0f)
                                  .gap(14.0f)
                                  .rounded(metrics::kRadiusCard)
                                  .border(1.0f, to_color(palette.border_soft))
                                  .bg(to_color(palette.elevated));

    Element appearance_header = div().flex_col().gap(3.0f);
    appearance_header.child(text("Appearance")
                                .text_size(16.0f)
                                .font_weight(FontWeight::SemiBold)
                                .text_color(to_color(palette.text))
                                .text_selectable(false));
    appearance_header.child(text("Switch between dark and light themes for the workspace.")
                                .text_size(13.0f)
                                .text_color(to_color(palette.text_3))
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
    switch_props.checked = dark_mode;
    switch_props.width = 44.0f;
    switch_props.height = 24.0f;
    switch_props.track_color = format_hex_color(palette.border);
    switch_props.track_on_color = format_hex_color(palette.accent);
    switch_props.thumb_color = format_hex_color(palette.elevated);
    switch_props.thumb_on_color = format_hex_color(palette.accent_ink);
    switch_props.on_change = [&ui, &state](bool next_dark_mode) {
        apply_appearance(ui, state, next_dark_mode);
    };
    toggle_group.child(toggle::build(switch_props, ui));
    toggle_group.child(text(dark_mode ? "Dark mode" : "Light mode")
                           .text_size(14.0f)
                           .font_weight(FontWeight::Medium)
                           .text_color(to_color(palette.text))
                           .text_selectable(false));
    theme_row.child(toggle_group);

    Element mode_pills = div().flex().items_center().gap(6.0f).shrink(0.0f);
    Element light_mode_button =
        build_action_button("Light", palette, false, false, !dark_mode, false);
    light_mode_button.on_click([&ui, &state]() { apply_appearance(ui, state, false); });
    Element dark_mode_button = build_action_button("Dark", palette, false, false, dark_mode, false);
    dark_mode_button.on_click([&ui, &state]() { apply_appearance(ui, state, true); });
    mode_pills.child(light_mode_button);
    mode_pills.child(dark_mode_button);
    theme_row.child(mode_pills);

    appearance_card.child(theme_row);
    content.child(appearance_card);

    // ── Provider Connections section ────────────────────────────────────────
    Element providers_header = div().flex().items_center().justify_between().full_width().gap(12.0f);
    Element providers_title_column = div().flex_col().gap(3.0f);
    providers_title_column.child(text("Provider Connections")
                                     .text_size(16.0f)
                                     .font_weight(FontWeight::SemiBold)
                                     .text_color(to_color(palette.text))
                                     .text_selectable(false));
    providers_title_column.child(text("Connect OpenAI, Google Gemini, or a local Ollama server.")
                                     .text_size(13.0f)
                                     .text_color(to_color(palette.text_3))
                                     .text_selectable(false));
    providers_header.child(providers_title_column);

    Element refresh_button =
        build_action_button("Refresh", palette, false, false, false, settings_busy);
    if (!settings_busy) {
        refresh_button.on_click([&ui, &state]() { spawn_refresh_providers(ui, state); });
    }
    providers_header.child(refresh_button);
    content.child(providers_header);

    auto build_text_field = [&palette](const std::string& field_name,
                                       const std::string& field_value,
                                       const std::string& placeholder,
                                       bool disabled) {
        field::InputProps input_props;
        input_props.name = field_name;
        input_props.value = field_value;
        input_props.placeholder = placeholder;
        input_props.size = 13.5f;
        input_props.height = 36.0f;
        input_props.padding_x = 12.0f;
        input_props.radius = metrics::kRadiusControl;
        input_props.border_width = 1.0f;
        input_props.border_color = format_hex_color(palette.field_border);
        input_props.background = format_hex_color(palette.field_bg);
        input_props.text_color = format_hex_color(palette.text);
        input_props.placeholder_color = format_hex_color(palette.text_3);
        input_props.disabled = disabled;
        Element input_field = field::build(input_props);
        input_field.grow(1.0f).basis(px(0.0f));
        return input_field;
    };

    auto build_provider_card = [&](const std::string& provider_id,
                                   const std::string& title,
                                   const std::string& subtitle,
                                   const std::string& field_label,
                                   Element input_field,
                                   const std::string& connect_label,
                                   std::function<void()> on_connect) {
        const ProviderConnection* connection = find_connection(connections, provider_id);
        const bool connected = (connection != nullptr);

        Element card = div()
                           .flex_col()
                           .full_width()
                           .p(18.0f)
                           .gap(12.0f)
                           .rounded(metrics::kRadiusCard)
                           .border(1.0f, to_color(connected ? palette.border : palette.border_soft))
                           .bg(to_color(palette.elevated));

        Element top_row = div().flex().items_center().justify_between().full_width().gap(12.0f);

        Element provider_details = div().flex_col().gap(2.0f).grow(1.0f).basis(px(0.0f));
        provider_details.child(text(title)
                                   .text_size(15.0f)
                                   .font_weight(FontWeight::SemiBold)
                                   .text_color(to_color(palette.text))
                                   .text_selectable(false));
        provider_details.child(text(subtitle)
                                   .text_size(12.5f)
                                   .text_color(to_color(palette.text_3))
                                   .text_selectable(false));
        top_row.child(provider_details);

        Element status_group = div().flex().items_center().gap(8.0f).shrink(0.0f);
        status_group.child(build_status_badge(connected, palette));
        if (connected) {
            const std::int64_t connection_id = connection->id;
            Element disconnect_button =
                build_action_button("Disconnect", palette, false, true, false, settings_busy);
            if (!settings_busy) {
                disconnect_button.on_click([&ui, &state, connection_id, title]() {
                    spawn_disconnect_provider(ui, state, connection_id, title);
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
            if (const auto models_entry = models_by_connection.find(connection->id);
                models_entry != models_by_connection.end()) {
                model_count = models_entry->second.size();
            }

            Element connection_metadata_row = div()
                                                  .flex()
                                                  .items_center()
                                                  .gap(10.0f)
                                                  .px(10.0f)
                                                  .py(6.0f)
                                                  .rounded(metrics::kRadiusSm)
                                                  .bg(to_color(palette.bg));
            if (!account_detail.empty()) {
                connection_metadata_row.child(text("Account: " + account_detail)
                                                  .text_size(12.5f)
                                                  .text_color(to_color(palette.text_2))
                                                  .ellipsis());
            }
            if (model_count > 0) {
                connection_metadata_row.child(
                    text(std::to_string(model_count) + (model_count == 1 ? " model" : " models"))
                        .text_size(12.0f)
                        .text_color(to_color(palette.text_3))
                        .text_selectable(false));
            }
            card.child(connection_metadata_row);
        }

        card.child(text(field_label)
                       .text_size(12.0f)
                       .font_weight(FontWeight::Medium)
                       .text_color(to_color(palette.text_2))
                       .text_selectable(false));

        Element form_row = div().flex().items_center().full_width().gap(10.0f);
        form_row.child(input_field);

        Element connect_button = build_action_button(
            connect_label, palette, !connected, false, false, settings_busy);
        if (!settings_busy) {
            connect_button.on_click(std::move(on_connect));
        }
        form_row.child(connect_button);
        card.child(form_row);

        return card;
    };

    // 1. OpenAI
    {
        const std::string field_name =
            "cowriter_settings_openai_key_" + std::to_string(g_openai_input_round.load());
        Element input_field = build_text_field(
            field_name, openai_api_key, "Paste your OpenAI API key (sk-...)", settings_busy);
        input_field.on_text_change([&state](const std::string& field_text) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.openai_api_key_input = field_text;
        });
        input_field.on_enter([&ui, &state]() {
            spawn_connect_api_key(ui, state, "openai", "OpenAI");
        });
        const bool connected = (find_connection(connections, "openai") != nullptr);
        content.child(build_provider_card(
            "openai", "OpenAI", "Cloud models via OpenAI API key.", "API Key",
            std::move(input_field), connected ? "Update Key" : "Connect",
            [&ui, &state]() { spawn_connect_api_key(ui, state, "openai", "OpenAI"); }));
    }

    // 2. Google Gemini
    {
        const std::string field_name =
            "cowriter_settings_gemini_key_" + std::to_string(g_gemini_input_round.load());
        Element input_field = build_text_field(
            field_name, gemini_api_key, "Paste your Google Gemini API key", settings_busy);
        input_field.on_text_change([&state](const std::string& field_text) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.gemini_api_key_input = field_text;
        });
        input_field.on_enter([&ui, &state]() {
            spawn_connect_api_key(ui, state, "gemini", "Google Gemini");
        });
        const bool connected = (find_connection(connections, "gemini") != nullptr);
        content.child(build_provider_card(
            "gemini", "Google Gemini", "Cloud models via Google AI Studio API key.", "API Key",
            std::move(input_field), connected ? "Update Key" : "Connect",
            [&ui, &state]() { spawn_connect_api_key(ui, state, "gemini", "Google Gemini"); }));
    }

    // 3. Ollama
    {
        Element input_field = build_text_field(
            "cowriter_settings_ollama_url", ollama_server_url, "http://127.0.0.1:11434",
            settings_busy);
        input_field.on_text_change([&state](const std::string& field_text) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.ollama_url_input = field_text;
        });
        input_field.on_enter([&ui, &state]() { spawn_connect_ollama(ui, state); });
        const bool connected = (find_connection(connections, "ollama") != nullptr);
        content.child(build_provider_card(
            "ollama", "Ollama", "Run local models on your own machine.", "Server URL",
            std::move(input_field), connected ? "Reconnect" : "Connect",
            [&ui, &state]() { spawn_connect_ollama(ui, state); }));
    }

    viewport.child(content);
    root.child(viewport);
    return root;
}

}  // namespace cowriter::ui
