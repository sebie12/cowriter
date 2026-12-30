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

bamboo::Color to_color(RgbHex c) {
    if (c.alpha == 255) {
        return bamboo::rgb(c.rgb);
    }
    return bamboo::rgba(c.rgb, c.alpha);
}

std::string hex_string(RgbHex c) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%06x", c.rgb & 0xFFFFFFu);
    return std::string(buf);
}

std::string trim_copy(std::string_view sv) {
    std::size_t start = 0;
    while (start < sv.size() && (sv[start] == ' ' || sv[start] == '\t' || sv[start] == '\n' ||
                                 sv[start] == '\r')) {
        ++start;
    }
    std::size_t end = sv.size();
    while (end > start && (sv[end - 1] == ' ' || sv[end - 1] == '\t' || sv[end - 1] == '\n' ||
                           sv[end - 1] == '\r')) {
        --end;
    }
    return std::string(sv.substr(start, end - start));
}

void arm_settings_poll(bamboo::Ui& ui) {
    constexpr const char* kPollKey = "cowriter.settings.poll_armed";
    if (ui.state().get_bool(kPollKey, false)) {
        return;
    }
    ui.state().set_bool(kPollKey, true);
    ui.schedule_after(0.05f, [&ui]() {
        ui.state().set_bool("cowriter.settings.poll_armed", false);
        ui.request_repaint();
    });
}

void save_current_prefs_locked(const AppState& state) {
    DesktopPrefs prefs = load_prefs();
    prefs.appearance = state.dark_mode ? "dark" : "light";
    prefs.sidebar_collapsed = state.sidebar_collapsed;
    prefs.last_project_id = state.selected_project_id;
    prefs.last_connection_id = state.selected_connection_id;
    prefs.last_model_id = state.selected_model_id;
    save_prefs(prefs);
}

void apply_appearance(bamboo::Ui& ui, AppState& state, bool dark_mode) {
    Palette next_pal;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        state.dark_mode = dark_mode;
        next_pal = state.palette();
        save_current_prefs_locked(state);
    }
    bamboo::Theme::set(make_bamboo_theme(next_pal));
    ui.request_repaint();
}

void reload_connections_and_models(AppState& state,
                                   const std::shared_ptr<CowriterApi>& api,
                                   const std::optional<std::int64_t>& prefer_conn_id = std::nullopt) {
    const auto conns_res = api->list_connections();
    if (!conns_res.ok()) {
        return;
    }
    std::map<std::int64_t, std::vector<ProviderModel>> fetched_models;
    for (const auto& conn : *conns_res.value) {
        const auto m_res = api->list_models(conn.id);
        if (m_res.ok()) {
            fetched_models[conn.id] = *m_res.value;
        }
    }

    std::lock_guard<std::mutex> lock(state.mu);
    state.connections = *conns_res.value;
    state.models_by_connection = std::move(fetched_models);

    auto pick_first_model = [&](std::int64_t cid) -> std::optional<std::string> {
        const auto it = state.models_by_connection.find(cid);
        if (it == state.models_by_connection.end() || it->second.empty()) {
            return std::nullopt;
        }
        const auto chat_models = providers::filter_chat_models(it->second);
        if (!chat_models.empty()) return chat_models.front().id;
        return it->second.front().id;
    };

    if (prefer_conn_id.has_value()) {
        state.selected_connection_id = prefer_conn_id;
        state.selected_model_id = pick_first_model(*prefer_conn_id);
        save_current_prefs_locked(state);
        return;
    }

    // Ensure selected_connection_id still exists
    bool still_exists = false;
    if (state.selected_connection_id.has_value()) {
        for (const auto& c : state.connections) {
            if (c.id == *state.selected_connection_id) {
                still_exists = true;
                break;
            }
        }
    }
    if (!still_exists) {
        if (!state.connections.empty()) {
            state.selected_connection_id = state.connections.front().id;
            state.selected_model_id = pick_first_model(state.connections.front().id);
        } else {
            state.selected_connection_id = std::nullopt;
            state.selected_model_id = std::nullopt;
        }
        save_current_prefs_locked(state);
    }
}

void spawn_refresh_providers(bamboo::Ui& ui, AppState& state) {
    std::shared_ptr<CowriterApi> api;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.settings_busy) return;
        state.settings_busy = true;
        state.settings_error_message = std::nullopt;
        state.settings_status_message = std::nullopt;
        api = state.api;
    }
    arm_settings_poll(ui);
    ui.request_repaint();

    if (!api) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.settings_busy = false;
        state.settings_error_message = "API client is not configured.";
        return;
    }

    std::thread([&state, api = std::move(api)]() {
        const auto supported_res = api->list_supported_providers();
        if (supported_res.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.supported_providers = *supported_res.value;
        }
        reload_connections_and_models(state, api);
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
    std::shared_ptr<CowriterApi> api;
    std::string raw_key;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.settings_busy) return;
        raw_key = (provider_id == "openai") ? state.openai_api_key_input
                                            : state.gemini_api_key_input;
        const std::string trimmed = trim_copy(raw_key);
        if (trimmed.empty()) {
            state.settings_error_message = "Enter an API key for " + display_name + " first.";
            state.settings_status_message = std::nullopt;
            ui.request_repaint();
            return;
        }
        raw_key = trimmed;
        state.settings_busy = true;
        state.settings_error_message = std::nullopt;
        state.settings_status_message = std::nullopt;
        api = state.api;
    }

    arm_settings_poll(ui);
    ui.request_repaint();

    if (!api) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.settings_busy = false;
        state.settings_error_message = "API client is not configured.";
        return;
    }

    std::thread([&state, api = std::move(api), provider_id, display_name,
                 api_key = std::move(raw_key)]() {
        ConnectProviderInput input;
        input.provider_id = provider_id;
        input.auth_method = ConnectableAuthMethod::ApiKey;
        input.api_key = api_key;

        const auto res = api->connect_provider(input);
        if (!res.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_error_message =
                res.error.has_value() ? res.error->message
                                      : ("Failed to connect " + display_name + ".");
            return;
        }

        std::optional<std::int64_t> connected_id;
        if (res.value->connected.has_value()) {
            connected_id = res.value->connected->id;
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

        reload_connections_and_models(state, api, connected_id);

        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_status_message = display_name + " connected.";
        }
    }).detach();
}

void spawn_connect_ollama(bamboo::Ui& ui, AppState& state) {
    std::shared_ptr<CowriterApi> api;
    std::string normalized_url;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.settings_busy) return;
        const std::string raw = trim_copy(state.ollama_url_input);
        if (raw.empty()) {
            state.settings_error_message = "Enter an Ollama server URL (e.g. http://127.0.0.1:11434).";
            state.settings_status_message = std::nullopt;
            ui.request_repaint();
            return;
        }
        if (const auto err = providers::validate_ollama_url(raw); err.has_value()) {
            state.settings_error_message = *err;
            state.settings_status_message = std::nullopt;
            ui.request_repaint();
            return;
        }
        normalized_url = providers::normalize_ollama_url(raw);
        state.ollama_url_input = normalized_url;
        state.settings_busy = true;
        state.settings_error_message = std::nullopt;
        state.settings_status_message = std::nullopt;
        api = state.api;
    }

    arm_settings_poll(ui);
    ui.request_repaint();

    if (!api) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.settings_busy = false;
        state.settings_error_message = "API client is not configured.";
        return;
    }

    std::thread([&state, api = std::move(api), url = std::move(normalized_url)]() {
        ConnectProviderInput input;
        input.provider_id = "ollama";
        input.auth_method = ConnectableAuthMethod::Local;
        input.server_url = url;

        const auto res = api->connect_provider(input);
        if (!res.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_error_message =
                res.error.has_value() ? res.error->message : "Failed to connect Ollama.";
            return;
        }

        std::optional<std::int64_t> connected_id;
        if (res.value->connected.has_value()) {
            connected_id = res.value->connected->id;
        }

        reload_connections_and_models(state, api, connected_id);

        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_status_message = "Ollama connected at " + url + ".";
        }
    }).detach();
}

void spawn_disconnect_provider(bamboo::Ui& ui,
                               AppState& state,
                               std::int64_t connection_id,
                               const std::string& display_name) {
    std::shared_ptr<CowriterApi> api;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.settings_busy) return;
        state.settings_busy = true;
        state.settings_error_message = std::nullopt;
        state.settings_status_message = std::nullopt;
        api = state.api;
    }

    arm_settings_poll(ui);
    ui.request_repaint();

    if (!api) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.settings_busy = false;
        state.settings_error_message = "API client is not configured.";
        return;
    }

    std::thread([&state, api = std::move(api), connection_id, display_name]() {
        const EmptyResult res = api->disconnect_provider(connection_id);
        if (!res.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_error_message =
                res.error.has_value() ? res.error->message
                                      : ("Failed to disconnect " + display_name + ".");
            return;
        }

        reload_connections_and_models(state, api);

        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_busy = false;
            state.settings_status_message = display_name + " disconnected.";
        }
    }).detach();
}

bamboo::Element build_action_button(const std::string& label,
                                    const Palette& pal,
                                    bool primary,
                                    bool danger,
                                    bool active,
                                    bool disabled) {
    using namespace bamboo;
    button::ButtonProps bp;
    bp.value = label;
    bp.size = 13.0f;
    bp.weight = primary ? "semibold" : "medium";
    bp.fit_content = true;
    bp.height = 34.0f;
    bp.padding_x = 14.0f;
    bp.radius = metrics::kRadiusControl;
    bp.border = !primary;
    bp.border_width = 1.0f;
    if (disabled) {
        bp.background = hex_string(pal.elevated);
        bp.border_color = hex_string(pal.border_soft);
        bp.text_color = hex_string(pal.text_3);
        bp.hover = false;
    } else if (danger) {
        bp.background = hex_string(pal.danger_surface);
        bp.border_color = hex_string(pal.danger_border);
        bp.text_color = hex_string(pal.danger);
        bp.hover_background = hex_string(pal.danger_border);
    } else if (primary) {
        bp.background = hex_string(pal.accent);
        bp.text_color = hex_string(pal.accent_ink);
        bp.hover_background = hex_string(pal.focus);
    } else if (active) {
        bp.background = hex_string(pal.active);
        bp.border_color = hex_string(pal.accent);
        bp.text_color = hex_string(pal.text);
        bp.hover_background = hex_string(pal.hover);
    } else {
        bp.background = hex_string(pal.elevated);
        bp.border_color = hex_string(pal.border);
        bp.text_color = hex_string(pal.text_2);
        bp.hover_background = hex_string(pal.hover);
        bp.hover_text_color = hex_string(pal.text);
    }
    Element el = button::build(bp);
    el.shrink(0.0f);
    if (!disabled) {
        el.cursor(Cursor::Hand);
    }
    return el;
}

bamboo::Element build_status_badge(bool connected, const Palette& pal) {
    using namespace bamboo;
    Element badge = div()
                        .flex()
                        .items_center()
                        .gap(6.0f)
                        .px(10.0f)
                        .py(4.0f)
                        .rounded_full()
                        .bg(to_color(pal.bg))
                        .border(1.0f, to_color(connected ? pal.status_completed : pal.border_soft))
                        .shrink(0.0f);
    badge.child(div()
                    .size(px(7.0f), px(7.0f))
                    .rounded_full()
                    .bg(to_color(connected ? pal.status_completed : pal.text_3)));
    badge.child(text(connected ? "Connected" : "Disconnected")
                    .text_size(12.0f)
                    .font_weight(FontWeight::Medium)
                    .text_color(to_color(connected ? pal.status_completed : pal.text_3))
                    .text_selectable(false));
    return badge;
}

const ProviderConnection* find_connection(const std::vector<ProviderConnection>& connections,
                                          const std::string& provider_id) {
    for (const auto& c : connections) {
        if (c.provider_id == provider_id) {
            return &c;
        }
    }
    return nullptr;
}

}  // namespace

bamboo::Element build_settings_view(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    Palette pal;
    bool dark_mode = true;
    bool settings_busy = false;
    std::vector<ProviderConnection> connections;
    std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection;
    std::string openai_key;
    std::string gemini_key;
    std::string ollama_url;
    std::optional<std::string> status_msg;
    std::optional<std::string> error_msg;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        pal = state.palette();
        dark_mode = state.dark_mode;
        settings_busy = state.settings_busy;
        connections = state.connections;
        models_by_connection = state.models_by_connection;
        openai_key = state.openai_api_key_input;
        gemini_key = state.gemini_api_key_input;
        ollama_url = state.ollama_url_input;
        status_msg = state.settings_status_message;
        error_msg = state.settings_error_message;
    }

    if (settings_busy) {
        arm_settings_poll(ui);
    }

    Element root = div().flex_col().size_full().bg(to_color(pal.bg));

    // ── Header ──────────────────────────────────────────────────────────────
    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .px(24.0f)
                         .py(14.0f)
                         .shrink(0.0f)
                         .bg(to_color(pal.elevated));

    Element title_col = div().flex_col().gap(2.0f);
    title_col.child(text("Settings")
                        .text_size(19.0f)
                        .font_weight(FontWeight::SemiBold)
                        .text_color(to_color(pal.text))
                        .text_selectable(false));
    title_col.child(text("Appearance and AI provider connections.")
                        .text_size(12.5f)
                        .text_color(to_color(pal.text_3))
                        .text_selectable(false));
    header.child(title_col);

    Element header_actions = div().flex().items_center().gap(8.0f).shrink(0.0f);
    if (settings_busy) {
        header_actions.child(text("Updating...")
                                 .text_size(12.5f)
                                 .text_color(to_color(pal.status_running))
                                 .text_selectable(false));
    }
    Element back_btn = build_action_button("Back", pal, false, false, false, false);
    back_btn.on_click([&state, &ui]() {
        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.settings_open = false;
        }
        ui.request_repaint();
    });
    header_actions.child(back_btn);
    header.child(header_actions);

    root.child(header);
    root.child(div().full_width().h(px(1.0f)).bg(to_color(pal.border_soft)).shrink(0.0f));

    // ── Scrollable content ──────────────────────────────────────────────────
    ScrollOptions scroll_opts;
    scroll_opts.enabled = true;
    scroll_opts.axis = ScrollAxis::Vertical;
    scroll_opts.mode = ScrollbarMode::Auto;

    Element viewport = div()
                           .flex_col()
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .full_width()
                           .scroll_enabled(true)
                           .scroll_options(scroll_opts)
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
    if (error_msg.has_value() && !error_msg->empty()) {
        Element err_box = div()
                              .flex()
                              .items_center()
                              .justify_between()
                              .gap(12.0f)
                              .full_width()
                              .px(14.0f)
                              .py(10.0f)
                              .rounded(metrics::kRadiusMd)
                              .bg(to_color(pal.danger_surface))
                              .border(1.0f, to_color(pal.danger_border));
        err_box.child(text(*error_msg)
                          .text_size(13.0f)
                          .text_color(to_color(pal.danger))
                          .text_wrap(TextWrap::Wrap)
                          .grow(1.0f));
        Element dismiss = build_action_button("Dismiss", pal, false, true, false, false);
        dismiss.on_click([&state, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.settings_error_message = std::nullopt;
            }
            ui.request_repaint();
        });
        err_box.child(dismiss);
        content.child(err_box);
    }

    if (status_msg.has_value() && !status_msg->empty()) {
        Element ok_box = div()
                             .flex()
                             .items_center()
                             .justify_between()
                             .gap(12.0f)
                             .full_width()
                             .px(14.0f)
                             .py(10.0f)
                             .rounded(metrics::kRadiusMd)
                             .bg(to_color(pal.elevated))
                             .border(1.0f, to_color(pal.status_completed));
        ok_box.child(text(*status_msg)
                         .text_size(13.0f)
                         .text_color(to_color(pal.text))
                         .text_wrap(TextWrap::Wrap)
                         .grow(1.0f));
        Element dismiss = build_action_button("Dismiss", pal, false, false, false, false);
        dismiss.on_click([&state, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.settings_status_message = std::nullopt;
            }
            ui.request_repaint();
        });
        ok_box.child(dismiss);
        content.child(ok_box);
    }

    // ── Appearance section ──────────────────────────────────────────────────
    Element appearance_card = div()
                                  .flex_col()
                                  .full_width()
                                  .p(18.0f)
                                  .gap(14.0f)
                                  .rounded(metrics::kRadiusCard)
                                  .border(1.0f, to_color(pal.border_soft))
                                  .bg(to_color(pal.elevated));

    Element app_head = div().flex_col().gap(3.0f);
    app_head.child(text("Appearance")
                       .text_size(16.0f)
                       .font_weight(FontWeight::SemiBold)
                       .text_color(to_color(pal.text))
                       .text_selectable(false));
    app_head.child(text("Switch between dark and light themes for the workspace.")
                       .text_size(13.0f)
                       .text_color(to_color(pal.text_3))
                       .text_selectable(false));
    appearance_card.child(app_head);

    Element theme_row = div()
                            .flex()
                            .items_center()
                            .justify_between()
                            .full_width()
                            .pt(4.0f)
                            .gap(12.0f);

    Element toggle_group = div().flex().items_center().gap(10.0f);
    toggle::SwitchProps sw;
    sw.checked = dark_mode;
    sw.width = 44.0f;
    sw.height = 24.0f;
    sw.track_color = hex_string(pal.border);
    sw.track_on_color = hex_string(pal.accent);
    sw.thumb_color = hex_string(pal.elevated);
    sw.thumb_on_color = hex_string(pal.accent_ink);
    sw.on_change = [&ui, &state](bool next_dark) { apply_appearance(ui, state, next_dark); };
    toggle_group.child(toggle::build(sw, ui));
    toggle_group.child(text(dark_mode ? "Dark mode" : "Light mode")
                           .text_size(14.0f)
                           .font_weight(FontWeight::Medium)
                           .text_color(to_color(pal.text))
                           .text_selectable(false));
    theme_row.child(toggle_group);

    Element mode_pills = div().flex().items_center().gap(6.0f).shrink(0.0f);
    Element light_btn = build_action_button("Light", pal, false, false, !dark_mode, false);
    light_btn.on_click([&ui, &state]() { apply_appearance(ui, state, false); });
    Element dark_btn = build_action_button("Dark", pal, false, false, dark_mode, false);
    dark_btn.on_click([&ui, &state]() { apply_appearance(ui, state, true); });
    mode_pills.child(light_btn);
    mode_pills.child(dark_btn);
    theme_row.child(mode_pills);

    appearance_card.child(theme_row);
    content.child(appearance_card);

    // ── Provider Connections section ────────────────────────────────────────
    Element providers_header = div().flex().items_center().justify_between().full_width().gap(12.0f);
    Element prov_titles = div().flex_col().gap(3.0f);
    prov_titles.child(text("Provider Connections")
                          .text_size(16.0f)
                          .font_weight(FontWeight::SemiBold)
                          .text_color(to_color(pal.text))
                          .text_selectable(false));
    prov_titles.child(text("Connect OpenAI, Google Gemini, or a local Ollama server.")
                          .text_size(13.0f)
                          .text_color(to_color(pal.text_3))
                          .text_selectable(false));
    providers_header.child(prov_titles);

    Element refresh_btn = build_action_button("Refresh", pal, false, false, false, settings_busy);
    if (!settings_busy) {
        refresh_btn.on_click([&ui, &state]() { spawn_refresh_providers(ui, state); });
    }
    providers_header.child(refresh_btn);
    content.child(providers_header);

    auto make_field = [&pal](const std::string& name,
                             const std::string& value,
                             const std::string& placeholder,
                             bool disabled) {
        field::InputProps ip;
        ip.name = name;
        ip.value = value;
        ip.placeholder = placeholder;
        ip.size = 13.5f;
        ip.height = 36.0f;
        ip.padding_x = 12.0f;
        ip.radius = metrics::kRadiusControl;
        ip.border_width = 1.0f;
        ip.border_color = hex_string(pal.field_border);
        ip.background = hex_string(pal.field_bg);
        ip.text_color = hex_string(pal.text);
        ip.placeholder_color = hex_string(pal.text_3);
        ip.disabled = disabled;
        Element el = field::build(ip);
        el.grow(1.0f).basis(px(0.0f));
        return el;
    };

    auto build_provider_card = [&](const std::string& provider_id,
                                   const std::string& title,
                                   const std::string& subtitle,
                                   const std::string& field_label,
                                   Element input_el,
                                   const std::string& connect_label,
                                   std::function<void()> on_connect) {
        const ProviderConnection* conn = find_connection(connections, provider_id);
        const bool connected = (conn != nullptr);

        Element card = div()
                           .flex_col()
                           .full_width()
                           .p(18.0f)
                           .gap(12.0f)
                           .rounded(metrics::kRadiusCard)
                           .border(1.0f, to_color(connected ? pal.border : pal.border_soft))
                           .bg(to_color(pal.elevated));

        // Top row: provider title + status badge + disconnect button
        Element top = div().flex().items_center().justify_between().full_width().gap(12.0f);

        Element info = div().flex_col().gap(2.0f).grow(1.0f).basis(px(0.0f));
        info.child(text(title)
                       .text_size(15.0f)
                       .font_weight(FontWeight::SemiBold)
                       .text_color(to_color(pal.text))
                       .text_selectable(false));
        info.child(text(subtitle)
                       .text_size(12.5f)
                       .text_color(to_color(pal.text_3))
                       .text_selectable(false));
        top.child(info);

        Element status_group = div().flex().items_center().gap(8.0f).shrink(0.0f);
        status_group.child(build_status_badge(connected, pal));
        if (connected) {
            const std::int64_t cid = conn->id;
            Element disc_btn =
                build_action_button("Disconnect", pal, false, true, false, settings_busy);
            if (!settings_busy) {
                disc_btn.on_click([&ui, &state, cid, title]() {
                    spawn_disconnect_provider(ui, state, cid, title);
                });
            }
            status_group.child(disc_btn);
        }
        top.child(status_group);
        card.child(top);

        // Connected account / endpoint summary
        if (connected) {
            std::string detail = conn->account_label;
            if (detail.empty() && conn->endpoint_url.has_value()) {
                detail = *conn->endpoint_url;
            }
            std::size_t model_count = 0;
            if (const auto it = models_by_connection.find(conn->id);
                it != models_by_connection.end()) {
                model_count = it->second.size();
            }

            Element meta_row = div()
                                   .flex()
                                   .items_center()
                                   .gap(10.0f)
                                   .px(10.0f)
                                   .py(6.0f)
                                   .rounded(metrics::kRadiusSm)
                                   .bg(to_color(pal.bg));
            if (!detail.empty()) {
                meta_row.child(text("Account: " + detail)
                                   .text_size(12.5f)
                                   .text_color(to_color(pal.text_2))
                                   .ellipsis());
            }
            if (model_count > 0) {
                meta_row.child(text(std::to_string(model_count) +
                                    (model_count == 1 ? " model" : " models"))
                                   .text_size(12.0f)
                                   .text_color(to_color(pal.text_3))
                                   .text_selectable(false));
            }
            card.child(meta_row);
        }

        // Credentials row
        card.child(text(field_label)
                       .text_size(12.0f)
                       .font_weight(FontWeight::Medium)
                       .text_color(to_color(pal.text_2))
                       .text_selectable(false));

        Element form_row = div().flex().items_center().full_width().gap(10.0f);
        form_row.child(input_el);

        Element conn_btn = build_action_button(
            connect_label, pal, !connected, false, false, settings_busy);
        if (!settings_busy) {
            conn_btn.on_click(std::move(on_connect));
        }
        form_row.child(conn_btn);
        card.child(form_row);

        return card;
    };

    // 1. OpenAI
    {
        const std::string field_name =
            "cowriter_settings_openai_key_" + std::to_string(g_openai_input_round.load());
        Element input_el = make_field(field_name, openai_key, "Paste your OpenAI API key (sk-...)",
                                      settings_busy);
        input_el.on_text_change([&state](const std::string& val) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.openai_api_key_input = val;
        });
        input_el.on_enter([&ui, &state]() {
            spawn_connect_api_key(ui, state, "openai", "OpenAI");
        });
        const bool connected = (find_connection(connections, "openai") != nullptr);
        content.child(build_provider_card(
            "openai", "OpenAI", "Cloud models via OpenAI API key.", "API Key", std::move(input_el),
            connected ? "Update Key" : "Connect",
            [&ui, &state]() { spawn_connect_api_key(ui, state, "openai", "OpenAI"); }));
    }

    // 2. Google Gemini
    {
        const std::string field_name =
            "cowriter_settings_gemini_key_" + std::to_string(g_gemini_input_round.load());
        Element input_el = make_field(field_name, gemini_key, "Paste your Google Gemini API key",
                                      settings_busy);
        input_el.on_text_change([&state](const std::string& val) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.gemini_api_key_input = val;
        });
        input_el.on_enter([&ui, &state]() {
            spawn_connect_api_key(ui, state, "gemini", "Google Gemini");
        });
        const bool connected = (find_connection(connections, "gemini") != nullptr);
        content.child(build_provider_card(
            "gemini", "Google Gemini", "Cloud models via Google AI Studio API key.", "API Key",
            std::move(input_el), connected ? "Update Key" : "Connect",
            [&ui, &state]() { spawn_connect_api_key(ui, state, "gemini", "Google Gemini"); }));
    }

    // 3. Ollama
    {
        Element input_el =
            make_field("cowriter_settings_ollama_url", ollama_url, "http://127.0.0.1:11434",
                       settings_busy);
        input_el.on_text_change([&state](const std::string& val) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.ollama_url_input = val;
        });
        input_el.on_enter([&ui, &state]() { spawn_connect_ollama(ui, state); });
        const bool connected = (find_connection(connections, "ollama") != nullptr);
        content.child(build_provider_card(
            "ollama", "Ollama", "Run local models on your own machine.", "Server URL",
            std::move(input_el), connected ? "Reconnect" : "Connect",
            [&ui, &state]() { spawn_connect_ollama(ui, state); }));
    }

    viewport.child(content);
    root.child(viewport);
    return root;
}

}  // namespace cowriter::ui
