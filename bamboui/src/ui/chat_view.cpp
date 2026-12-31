#include "ui/chat_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/markdown/MarkdownApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>
#include <bamboo/components/select/SelectApi.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/prefs.hpp"
#include "core/prepare_math.hpp"
#include "core/providers.hpp"
#include "core/text_utils.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct ChatLayoutConfig {
    float toolbar_top = 10.0f;
    float toolbar_right = 16.0f;
    float toolbar_gap = 6.0f;
    float pill_height = 28.0f;
    float pill_padding_x = 12.0f;
    float pill_font_size = 12.5f;
    float model_select_width = 210.0f;
    float model_select_height = 28.0f;
    float model_select_menu_min_width = 240.0f;
    float model_select_menu_item_height = 30.0f;
    std::size_t max_model_menu_items = 24;
    float timeline_max_width = 748.0f;
    float timeline_padding_x = 24.0f;
    float timeline_padding_top = 56.0f;
    float timeline_padding_bottom = 22.0f;
    float timeline_message_gap = 34.0f;
    float timeline_tight_gap = 10.0f;
    float empty_state_max_width = 520.0f;
    float empty_state_padding_top = 120.0f;
    float empty_state_padding_bottom = 80.0f;
    float user_bubble_max_width = 560.0f;
    float user_bubble_radius = 22.0f;
    float footer_padding_x = 24.0f;
    float footer_padding_top = 18.0f;
    float footer_padding_bottom = 22.0f;
    float composer_radius = 24.0f;
    float composer_height = 56.0f;
    float composer_min_height = 44.0f;
    float composer_button_size = 32.0f;
    float stats_panel_width = 300.0f;
    float stats_header_height = 48.0f;
    float poll_interval_seconds = 0.05f;
    const char* poll_armed_state_key = "cowriter.chat.poll_armed";
    const char* compose_round_state_key = "cowriter.chat.compose_round";
    const char* confirm_delete_state_key = "cowriter.chat.confirm_clear";
    const char* confirm_project_state_key = "cowriter.chat.confirm_project_id";
    const char* chat_scroll_key = "cowriter_chat_scroll";
    const char* stats_scroll_key = "cowriter_chat_stats_scroll";
};

inline constexpr ChatLayoutConfig kChatLayoutConfig{};

namespace chat_icons {
inline constexpr const char* kSend =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M8 12.5v-9M4.2 7.2 8 3.5l3.8 3.7" stroke="#fff" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kStats =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M3.5 13V8.5M8 13V3.5M12.5 13V6.5" stroke="#fff" stroke-width="1.5" stroke-linecap="round"/></svg>)";
inline constexpr const char* kChevronDown =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m4 6 4 4 4-4" stroke="#fff" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kCopy =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><rect x="5.5" y="5.5" width="7.5" height="8" rx="1.5" stroke="#fff" stroke-width="1.3"/><path d="M10.5 5.5V4A1.5 1.5 0 0 0 9 2.5H4.5A1.5 1.5 0 0 0 3 4v6.5A1.5 1.5 0 0 0 4.5 12H5.5" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/></svg>)";
inline constexpr const char* kTool =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M9.7 2.8a3.2 3.2 0 0 0-3.9 4.1L2.6 10.1a1.5 1.5 0 0 0 2.1 2.1l3.2-3.2a3.2 3.2 0 0 0 4.1-3.9L10.3 6.8 9.2 5.7l1.7-1.7a3.2 3.2 0 0 0-1.2-1.2Z" stroke="#fff" stroke-width="1.25" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kCheck =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m3.5 8.5 3 3 6-6.5" stroke="#fff" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
}  // namespace chat_icons

std::atomic<std::uint64_t> g_last_painted_chat_revision{0};

std::string friendly_provider_name(
    const std::string& provider_id,
    const std::vector<SupportedProvider>& supported_providers) {
    for (const auto& provider : supported_providers) {
        if (provider.id == provider_id && !provider.name.empty()) {
            return provider.name;
        }
    }
    const std::string domain_display_name = providers::provider_display_name(provider_id);
    if (!domain_display_name.empty() && domain_display_name != provider_id) {
        return domain_display_name;
    }
    if (provider_id == "openai") return "OpenAI";
    if (provider_id == "gemini") return "Google Gemini";
    if (provider_id == "ollama") return "Ollama";
    return provider_id;
}

std::string format_message_time(const std::string& iso_timestamp) {
    const std::size_t time_marker = iso_timestamp.find('T');
    if (time_marker != std::string::npos && iso_timestamp.size() >= time_marker + 6) {
        return iso_timestamp.substr(time_marker + 1, 5);
    }
    return {};
}

std::optional<std::string> format_tool_payload_preview(const nlohmann::json& payload) {
    constexpr std::size_t kMaxPreviewCodepoints = 1200;
    if (payload.is_null()) {
        return std::nullopt;
    }
    std::string formatted;
    if (payload.is_string()) {
        formatted = payload.get<std::string>();
    } else if (payload.is_object() && payload.empty()) {
        return std::nullopt;
    } else {
        formatted = payload.dump(2);
    }
    if (!TextUtils::has_non_whitespace(formatted)) {
        return std::nullopt;
    }
    if (TextUtils::utf8_codepoint_count(formatted) > kMaxPreviewCodepoints) {
        return TextUtils::truncate_utf8(formatted, kMaxPreviewCodepoints) + "\n…";
    }
    return formatted;
}

void persist_selected_model_locked(const AppState& state_locked) {
    DesktopPrefs preferences = load_prefs();
    preferences.appearance = state_locked.dark_mode ? "dark" : "light";
    preferences.sidebar_collapsed = state_locked.sidebar_collapsed;
    preferences.last_project_id = state_locked.selected_project_id;
    preferences.last_connection_id = state_locked.selected_connection_id;
    preferences.last_model_id = state_locked.selected_model_id;
    save_prefs(preferences);
}

void sync_provider_snapshot_to_app_state(
    AppState& app_state, const ProviderSnapshot& provider_snapshot) {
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
            std::nullopt,
            app_state.selected_connection_id,
            app_state.selected_model_id);
        persist_selected_model_locked(app_state);
    }
}

void arm_chat_poll(
    bamboo::Ui& ui,
    const std::shared_ptr<ChatController>& chat_controller,
    const std::shared_ptr<ProviderController>& provider_controller) {
    const std::uint64_t combined_revision =
        (chat_controller ? chat_controller->revision() : 0) +
        (provider_controller ? provider_controller->revision() : 0);
    const bool has_inflight_work =
        (chat_controller && chat_controller->has_inflight_work()) ||
        (provider_controller && provider_controller->has_inflight_work());
    const bool revision_advanced =
        g_last_painted_chat_revision.load(std::memory_order_acquire) != combined_revision;
    if (!has_inflight_work && !revision_advanced) {
        return;
    }

    if (ui.state().get_bool(kChatLayoutConfig.poll_armed_state_key, false)) {
        return;
    }
    ui.state().set_bool(kChatLayoutConfig.poll_armed_state_key, true);
    const std::uint64_t timer_id =
        ui.schedule_after(kChatLayoutConfig.poll_interval_seconds, [&ui]() {
            ui.state().set_bool(kChatLayoutConfig.poll_armed_state_key, false);
            ui.request_repaint();
        });
    if (timer_id == 0) {
        ui.state().set_bool(kChatLayoutConfig.poll_armed_state_key, false);
    }
}

bamboo::ShadowLayer make_soft_shadow(const Palette& palette, float offset_y, float blur) {
    bamboo::ShadowLayer layer;
    layer.dx = 0.0f;
    layer.dy = offset_y;
    layer.blur = blur;
    layer.spread = 0.0f;
    layer.color = to_bamboo_color(palette.shadow_color());
    return layer;
}

bamboo::Element build_toolbar_pill(
    const std::string& label,
    const Palette& palette,
    bool danger,
    bool active,
    bool disabled) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = kChatLayoutConfig.pill_font_size;
    button_props.weight = "medium";
    button_props.fit_content = true;
    button_props.height = kChatLayoutConfig.pill_height;
    button_props.padding_x = kChatLayoutConfig.pill_padding_x;
    button_props.radius = 9999.0f;
    button_props.border = true;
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
    } else if (active) {
        button_props.background = TextUtils::format_hex_rgb(palette.active.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
    } else {
        button_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
        button_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
        button_props.text_color = TextUtils::format_hex_rgb(palette.text_2.rgb);
        button_props.hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
        button_props.hover_text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    }

    Element pill_button = button::build(button_props);
    pill_button.shrink(0.0f);
    if (disabled) {
        pill_button.opacity(0.55f);
    } else {
        pill_button.cursor(Cursor::Hand);
    }
    return pill_button;
}

bamboo::Element build_typing_indicator(const std::string& label, const Palette& palette) {
    using namespace bamboo;
    Element indicator = div().flex().items_center().gap(5.0f).min_h(px(28.0f));
    indicator.child(text(label)
                        .text_size(12.0f)
                        .text_color(to_bamboo_color(palette.text_3))
                        .pr(2.0f)
                        .text_selectable(false));
    for (int dot_index = 0; dot_index < 3; ++dot_index) {
        const std::uint8_t alpha_percent = static_cast<std::uint8_t>(45 + dot_index * 22);
        indicator.child(div()
                            .size(px(4.0f), px(4.0f))
                            .rounded_full()
                            .bg(to_bamboo_color(with_alpha(palette.text_3, alpha_percent))));
    }
    return indicator;
}

bamboo::Element build_stats_eyebrow(std::string_view label, const Palette& palette) {
    using namespace bamboo;
    return div()
        .px(6.0f)
        .pb(6.0f)
        .child(text(std::string(label))
                   .text_size(10.0f)
                   .font_weight(FontWeight::SemiBold)
                   .text_color(to_bamboo_color(palette.text_3))
                   .text_selectable(false));
}

RgbHex source_kind_accent_color(const std::string& kind, const Palette& palette) {
    const std::string lower_kind = TextUtils::to_lower_ascii(kind);
    if (lower_kind.find("table") != std::string::npos) {
        return palette.status_completed;
    }
    if (lower_kind.find("formula") != std::string::npos ||
        lower_kind.find("equation") != std::string::npos) {
        return palette.grammar.ink;
    }
    if (lower_kind.find("reading") != std::string::npos) {
        return palette.text_3;
    }
    return palette.accent;
}

}  // namespace

ChatView::ChatView(AppState& app_state) : app_state_(app_state) {}

ChatView::ViewModel ChatView::build_view_model() const {
    ViewModel view_model;
    const auto chat_controller = app_state_.chat_controller;
    const ChatControllerState controller_state =
        chat_controller ? chat_controller->state_snapshot() : ChatControllerState{};

    std::vector<ProviderConnection> connections;
    std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection;
    std::vector<SupportedProvider> supported_providers;
    std::optional<std::int64_t> selected_connection_id;
    std::optional<std::string> selected_model_id;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        view_model.palette = app_state_.palette();
        view_model.chat_draft = app_state_.chat_draft;
        view_model.chat_streaming =
            chat_controller ? controller_state.streaming : app_state_.chat_streaming;
        view_model.show_chat_stats =
            chat_controller ? controller_state.show_stats : app_state_.show_chat_stats;
        view_model.active_tool_phrase =
            chat_controller ? controller_state.active_tool_phrase : app_state_.active_tool_phrase;
        view_model.error_message = controller_state.error_message.has_value()
                                       ? controller_state.error_message
                                       : app_state_.last_error;

        if (const Project* selected_project = app_state_.selected_project_locked()) {
            view_model.has_project = true;
            view_model.project_id = selected_project->id;
            view_model.project_title =
                selected_project->title.empty() ? "Untitled project" : selected_project->title;
            if (chat_controller) {
                view_model.grouped_replies =
                    chat_controller->grouped_replies_snapshot(*selected_project);
            } else {
                view_model.grouped_replies =
                    conversation::group_conversation(selected_project->conversation_items);
            }

            const auto stats_entry = app_state_.stats_by_project.find(selected_project->id);
            if (stats_entry != app_state_.stats_by_project.end()) {
                view_model.project_stats = stats_entry->second;
            }
        }

        connections = app_state_.connections;
        models_by_connection = app_state_.models_by_connection;
        supported_providers = app_state_.supported_providers;
        selected_connection_id = app_state_.selected_connection_id;
        selected_model_id = app_state_.selected_model_id;
    }

    if (view_model.has_project && !view_model.project_stats.has_value() && chat_controller) {
        view_model.project_stats = chat_controller->cached_stats(view_model.project_id);
    }

    for (const auto& connection : connections) {
        const auto models_entry = models_by_connection.find(connection.id);
        if (models_entry == models_by_connection.end()) {
            continue;
        }
        std::vector<ProviderModel> available_models =
            providers::filter_chat_models(models_entry->second);
        if (available_models.empty()) {
            available_models = models_entry->second;
        }
        const std::string provider_name =
            friendly_provider_name(connection.provider_id, supported_providers);
        for (const auto& model : available_models) {
            const std::string model_label = providers::format_model_label(model);
            view_model.model_choices.push_back(ModelChoice{
                .connection_id = connection.id,
                .provider_id = connection.provider_id,
                .model_id = model.id,
                .display_label =
                    provider_name + " · " + (model_label.empty() ? model.id : model_label),
            });
        }
    }

    if (!view_model.model_choices.empty()) {
        if (selected_connection_id.has_value() && selected_model_id.has_value()) {
            for (std::size_t choice_index = 0; choice_index < view_model.model_choices.size();
                 ++choice_index) {
                if (view_model.model_choices[choice_index].connection_id ==
                        *selected_connection_id &&
                    view_model.model_choices[choice_index].model_id == *selected_model_id) {
                    view_model.active_model_index = choice_index;
                    break;
                }
            }
        }
        if (!view_model.active_model_index.has_value() && selected_connection_id.has_value()) {
            for (std::size_t choice_index = 0; choice_index < view_model.model_choices.size();
                 ++choice_index) {
                if (view_model.model_choices[choice_index].connection_id ==
                    *selected_connection_id) {
                    view_model.active_model_index = choice_index;
                    break;
                }
            }
        }
        if (!view_model.active_model_index.has_value()) {
            view_model.active_model_index = 0;
        }
    }

    return view_model;
}

void ChatView::dispatch_send_message(bamboo::Ui& ui) const {
    const auto chat_controller = app_state_.chat_controller;
    if (!chat_controller) {
        return;
    }

    const ViewModel view_model = build_view_model();
    if (view_model.chat_streaming || !view_model.has_project) {
        return;
    }

    const std::string trimmed_message = TextUtils::trim(view_model.chat_draft);
    if (trimmed_message.empty()) {
        return;
    }

    if (!view_model.active_model_index.has_value()) {
        {
            std::lock_guard<std::mutex> lock(app_state_.mu);
            app_state_.last_error =
                "Connect a provider and select a model before sending a message.";
        }
        ui.request_repaint();
        return;
    }

    const ModelChoice& selected_choice = view_model.model_choices[*view_model.active_model_index];
    ChatRequest chat_request;
    std::string project_id;

    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        Project* active_project = app_state_.selected_project_mut_locked();
        if (!active_project) {
            return;
        }

        app_state_.selected_connection_id = selected_choice.connection_id;
        app_state_.selected_model_id = selected_choice.model_id;
        project_id = active_project->id;

        chat_request = chat_controller->build_chat_request(
            *active_project,
            selected_choice.connection_id,
            selected_choice.provider_id,
            selected_choice.model_id,
            trimmed_message);

        Message user_message = ChatController::make_local_user_message(trimmed_message);
        active_project->updated_at = user_message.created_at;
        active_project->conversation_items.push_back(user_message);
        chat_controller->record_local_user_reply(
            project_id, user_message, active_project->conversation_items);

        app_state_.chat_draft.clear();
        app_state_.last_error = std::nullopt;
        app_state_.chat_streaming = true;
        app_state_.cancel_chat_stream.store(false, std::memory_order_release);
        app_state_.active_tool_phrase = std::nullopt;
    }

    AppState& state_reference = app_state_;
    const bool dispatched = chat_controller->send_message_async(
        std::move(chat_request),
        [&state_reference, chat_controller, project_id](const ChatStreamEvent& stream_event) {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            for (auto& candidate_project : state_reference.projects) {
                if (candidate_project.id == project_id) {
                    ChatController::apply_stream_event(
                        candidate_project,
                        state_reference.stats_by_project[project_id],
                        stream_event,
                        &state_reference.active_tool_phrase,
                        &state_reference.last_error);
                    chat_controller->sync_conversation_signature(
                        project_id, candidate_project.conversation_items);
                    break;
                }
            }
        },
        [&state_reference, chat_controller, project_id](
            const EmptyResult& stream_result,
            bool cancelled,
            const std::optional<ConversationStats>& refreshed_stats) {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            for (auto& candidate_project : state_reference.projects) {
                if (candidate_project.id == project_id) {
                    if (cancelled) {
                        ChatController::mark_streaming_messages(
                            candidate_project, MessageStatus::Stopped);
                    } else if (!stream_result.ok()) {
                        ChatController::mark_streaming_messages(
                            candidate_project, MessageStatus::Error);
                    } else {
                        ChatController::mark_streaming_messages(
                            candidate_project, MessageStatus::Complete);
                    }
                    chat_controller->sync_conversation_signature(
                        project_id, candidate_project.conversation_items);
                    break;
                }
            }
            if (!cancelled && !stream_result.ok() && stream_result.error.has_value()) {
                state_reference.last_error = stream_result.error->message;
            }
            if (refreshed_stats.has_value()) {
                state_reference.stats_by_project[project_id] = *refreshed_stats;
            }
            state_reference.chat_streaming = false;
            state_reference.active_tool_phrase = std::nullopt;
        });

    if (!dispatched) {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        app_state_.chat_streaming = false;
        return;
    }

    const int next_compose_round =
        ui.state().get_int(kChatLayoutConfig.compose_round_state_key, 0) + 1;
    ui.state().set_int(kChatLayoutConfig.compose_round_state_key, next_compose_round);
    ui.state().set_bool(kChatLayoutConfig.confirm_delete_state_key, false);
    ui.scroll_to_bottom(kChatLayoutConfig.chat_scroll_key);
    arm_chat_poll(ui, chat_controller, app_state_.provider_controller);
    ui.request_repaint();
}

void ChatView::dispatch_stop_streaming(bamboo::Ui& ui) const {
    const auto chat_controller = app_state_.chat_controller;
    if (chat_controller) {
        chat_controller->request_stop();
    }
    app_state_.cancel_chat_stream.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        if (Project* active_project = app_state_.selected_project_mut_locked()) {
            ChatController::mark_streaming_messages(*active_project, MessageStatus::Stopped);
            if (chat_controller) {
                chat_controller->sync_conversation_signature(
                    active_project->id, active_project->conversation_items);
            }
        }
        app_state_.active_tool_phrase = std::nullopt;
    }
    ui.request_repaint();
}

void ChatView::dispatch_clear_conversation(bamboo::Ui& ui, const std::string& project_id) const {
    const auto chat_controller = app_state_.chat_controller;
    if (!chat_controller || project_id.empty()) {
        return;
    }

    ui.state().set_bool(kChatLayoutConfig.confirm_delete_state_key, false);
    AppState& state_reference = app_state_;
    const bool dispatched = chat_controller->clear_conversation_async(
        project_id,
        [&state_reference, project_id](const EmptyResult& clear_result) {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            if (clear_result.ok()) {
                state_reference.last_error = std::nullopt;
                for (auto& candidate_project : state_reference.projects) {
                    if (candidate_project.id == project_id) {
                        candidate_project.conversation_items.clear();
                        break;
                    }
                }
                state_reference.stats_by_project.erase(project_id);
            } else if (clear_result.error.has_value()) {
                state_reference.last_error = clear_result.error->message;
            }
        });
    if (dispatched) {
        arm_chat_poll(ui, chat_controller, app_state_.provider_controller);
    }
    ui.request_repaint();
}

void ChatView::dispatch_refresh_stats(bamboo::Ui& ui, const std::string& project_id) const {
    const auto chat_controller = app_state_.chat_controller;
    if (!chat_controller || project_id.empty()) {
        return;
    }

    AppState& state_reference = app_state_;
    const bool dispatched = chat_controller->refresh_stats_async(
        project_id,
        [&state_reference, project_id](const ApiResult<ConversationStats>& stats_result) {
            if (!stats_result.ok()) {
                return;
            }
            std::lock_guard<std::mutex> lock(state_reference.mu);
            state_reference.stats_by_project[project_id] = *stats_result.value;
        });
    if (dispatched) {
        arm_chat_poll(ui, chat_controller, app_state_.provider_controller);
    }
    ui.request_repaint();
}

bamboo::Element ChatView::render_message_actions(
    bamboo::Ui& ui, const Message& message, const Palette& palette) const {
    using namespace bamboo;
    if (message.content.empty()) {
        return div();
    }

    const std::string timestamp_label = format_message_time(message.created_at);
    const std::string copied_state_key = "cowriter.chat.copied_id";
    const bool is_copied = ui.state().get_string(copied_state_key, "") == message.id;

    Element actions_row = div()
                              .flex()
                              .items_center()
                              .gap(6.0f)
                              .min_h(px(26.0f))
                              .pt(5.0f);

    if (!timestamp_label.empty()) {
        actions_row.child(text(timestamp_label)
                              .text_size(10.0f)
                              .text_color(to_bamboo_color(palette.text_3))
                              .text_selectable(false));
    }

    Element copy_button = div()
                              .size(px(26.0f), px(26.0f))
                              .flex()
                              .items_center()
                              .justify_center()
                              .rounded(8.0f)
                              .cursor(Cursor::Hand)
                              .on_click([&ui, copied_state_key, message_id = message.id]() {
                                  ui.state().set_string(copied_state_key, message_id);
                                  ui.request_repaint();
                              });
    Style copy_hover;
    copy_hover.bg = to_bamboo_color(palette.hover);
    copy_button.hover_style(copy_hover);
    copy_button.child(svg_icon(
        chat_icons::kCopy,
        14.0f,
        to_bamboo_color(is_copied ? palette.accent : palette.text_3)));
    actions_row.child(copy_button);
    return actions_row;
}

bamboo::Element ChatView::render_tool_call_row(
    bamboo::Ui& ui,
    const std::string& fallback_key,
    const ToolCall& tool_call,
    const Palette& palette) const {
    using namespace bamboo;
    const std::string call_key = tool_call.id.empty() ? fallback_key : tool_call.id;
    const std::string expanded_state_key = "cowriter.chat.tool_expanded." + call_key;
    const bool is_expanded = ui.state().get_bool(expanded_state_key, false);

    const char* status_label = "Pending";
    RgbHex status_color = palette.status_pending;
    switch (tool_call.status) {
        case ToolCallStatus::Pending:
            status_label = "Pending";
            status_color = palette.status_pending;
            break;
        case ToolCallStatus::Running:
            status_label = "Running";
            status_color = palette.status_running;
            break;
        case ToolCallStatus::Completed:
            status_label = "Completed";
            status_color = palette.status_completed;
            break;
        case ToolCallStatus::Failed:
            status_label = "Failed";
            status_color = palette.status_failed;
            break;
    }

    const RgbHex border_color = (tool_call.status == ToolCallStatus::Failed)
                                    ? with_alpha(palette.status_failed, 42)
                                    : palette.border_alpha();

    Element container = div()
                            .flex_col()
                            .full_width()
                            .clip()
                            .rounded(14.0f)
                            .border(1.0f, to_bamboo_color(border_color))
                            .bg(to_bamboo_color(with_alpha(palette.elevated, 72)));

    Element header_row = div()
                             .flex()
                             .items_center()
                             .gap(8.0f)
                             .min_h(px(36.0f))
                             .p(7.0f)
                             .cursor(Cursor::Hand)
                             .on_click([&ui, expanded_state_key, is_expanded]() {
                                 ui.state().set_bool(expanded_state_key, !is_expanded);
                                 ui.request_repaint();
                             });
    Style header_hover;
    header_hover.bg = to_bamboo_color(with_alpha(palette.hover, 70));
    header_row.hover_style(header_hover);

    header_row.child(div()
                         .size(px(22.0f), px(22.0f))
                         .flex()
                         .items_center()
                         .justify_center()
                         .rounded(7.0f)
                         .bg(to_bamboo_color(palette.hover))
                         .shrink(0.0f)
                         .child(svg_icon(
                             chat_icons::kTool, 13.0f, to_bamboo_color(palette.text_2))));

    header_row.child(div()
                         .grow(1.0f)
                         .basis(px(0.0f))
                         .child(text(tool_call.tool_name)
                                    .text_size(12.0f)
                                    .font_weight(FontWeight::SemiBold)
                                    .text_color(to_bamboo_color(palette.text))
                                    .ellipsis()
                                    .text_selectable(false)));

    Element status_badge = div().flex().items_center().gap(5.0f).shrink(0.0f);
    if (tool_call.status == ToolCallStatus::Completed) {
        status_badge.child(
            svg_icon(chat_icons::kCheck, 13.0f, to_bamboo_color(status_color)));
    } else if (tool_call.status == ToolCallStatus::Failed) {
        status_badge.child(svg_icon(icons::kClose, 13.0f, to_bamboo_color(status_color)));
    } else {
        status_badge.child(div()
                               .size(px(7.0f), px(7.0f))
                               .rounded_full()
                               .bg(to_bamboo_color(status_color))
                               .shrink(0.0f));
    }
    status_badge.child(text(status_label)
                           .text_size(11.0f)
                           .font_weight(FontWeight::SemiBold)
                           .text_color(to_bamboo_color(status_color))
                           .text_selectable(false));
    header_row.child(status_badge);

    header_row.child(svg_icon(
        is_expanded ? chat_icons::kChevronDown : icons::kChevronRight,
        14.0f,
        to_bamboo_color(palette.text_3)));

    container.child(header_row);

    if (is_expanded) {
        Element details_panel = div().flex_col().gap(10.0f).p(12.0f);
        container.child(div()
                            .full_width()
                            .h(px(1.0f))
                            .bg(to_bamboo_color(palette.border_alpha())));

        auto build_meta_item = [&](const char* label, const std::string& value) {
            return div()
                .flex_col()
                .gap(2.0f)
                .child(text(label)
                           .text_size(10.0f)
                           .font_weight(FontWeight::SemiBold)
                           .text_color(to_bamboo_color(palette.text_3))
                           .text_selectable(false))
                .child(text(value)
                           .text_size(11.0f)
                           .text_color(to_bamboo_color(palette.text_2))
                           .ellipsis());
        };

        Element metadata_row = div().flex().items_start().gap(18.0f).wrap();
        metadata_row.child(build_meta_item("STATUS", status_label));
        if (tool_call.model.has_value() && !tool_call.model->empty()) {
            metadata_row.child(build_meta_item("MODEL", *tool_call.model));
        }
        const std::string called_time = format_message_time(tool_call.called_at);
        if (!called_time.empty()) {
            metadata_row.child(build_meta_item("CALLED", called_time));
        }
        details_panel.child(metadata_row);

        auto build_payload_block = [&](const char* label,
                                       const std::optional<std::string>& content,
                                       const char* empty_hint,
                                       RgbHex text_color) {
            Element block = div().flex_col().gap(4.0f).full_width();
            block.child(text(label)
                            .text_size(10.0f)
                            .font_weight(FontWeight::SemiBold)
                            .text_color(to_bamboo_color(palette.text_3))
                            .text_selectable(false));
            if (content.has_value()) {
                block.child(div()
                                .full_width()
                                .p(10.0f)
                                .rounded(6.0f)
                                .border(1.0f, to_bamboo_color(palette.border_soft))
                                .bg(to_bamboo_color(palette.sidebar))
                                .clip()
                                .child(text(*content)
                                           .text_size(11.0f)
                                           .leading(1.5f)
                                           .text_color(to_bamboo_color(text_color))
                                           .text_wrap(TextWrap::Wrap)
                                           .text_selectable(true)));
            } else {
                block.child(text(empty_hint)
                                .text_size(11.0f)
                                .text_color(to_bamboo_color(palette.text_3))
                                .text_selectable(false));
            }
            return block;
        };

        details_panel.child(build_payload_block(
            "INPUT",
            format_tool_payload_preview(tool_call.input),
            "No input parameters.",
            palette.text_2));
        details_panel.child(build_payload_block(
            "OUTPUT",
            format_tool_payload_preview(tool_call.output),
            "No output available yet.",
            palette.text_2));
        if (tool_call.error.has_value() && !tool_call.error->empty()) {
            details_panel.child(build_payload_block(
                "ERROR", tool_call.error, "", palette.status_failed));
        }

        container.child(details_panel);
    }

    return container;
}

bamboo::Element ChatView::render_sources_strip(
    bamboo::Ui& ui,
    const std::string& message_id,
    const std::vector<conversation::SourceCard>& source_cards,
    const Palette& palette) const {
    using namespace bamboo;
    const std::string expanded_state_key = "cowriter.chat.sources_expanded." + message_id;
    const bool is_expanded = ui.state().get_bool(expanded_state_key, false);

    Element strip_container = div()
                                  .flex_col()
                                  .full_width()
                                  .rounded(14.0f)
                                  .border(1.0f, to_bamboo_color(palette.border_alpha()))
                                  .bg(to_bamboo_color(with_alpha(palette.elevated, 60)));

    const std::string count_label = std::to_string(source_cards.size()) +
                                    (source_cards.size() == 1 ? " source" : " sources");

    std::string files_summary;
    for (std::size_t card_index = 0; card_index < source_cards.size(); ++card_index) {
        if (source_cards[card_index].filename.empty()) {
            continue;
        }
        if (!files_summary.empty()) {
            files_summary += " · ";
        }
        files_summary += source_cards[card_index].filename;
        if (files_summary.size() > 64) {
            files_summary = TextUtils::truncate_utf8(files_summary, 60) + "…";
            break;
        }
    }

    Element header_row = div()
                             .flex()
                             .items_center()
                             .gap(8.0f)
                             .m(4.0f)
                             .min_h(px(34.0f))
                             .pl(6.0f)
                             .pr(10.0f)
                             .py(4.0f)
                             .rounded(10.0f)
                             .cursor(Cursor::Hand)
                             .on_click([&ui, expanded_state_key, is_expanded]() {
                                 ui.state().set_bool(expanded_state_key, !is_expanded);
                                 ui.request_repaint();
                             });
    Style header_hover;
    header_hover.bg = to_bamboo_color(palette.hover);
    header_row.hover_style(header_hover);

    header_row.child(svg_icon(
        is_expanded ? chat_icons::kChevronDown : icons::kChevronRight,
        14.0f,
        to_bamboo_color(palette.text_3)));
    header_row.child(text("Sources")
                         .text_size(12.5f)
                         .font_weight(FontWeight::SemiBold)
                         .text_color(to_bamboo_color(palette.text))
                         .text_selectable(false));
    header_row.child(text(count_label)
                         .text_size(12.5f)
                         .text_color(to_bamboo_color(palette.text_2))
                         .text_selectable(false));
    if (!files_summary.empty()) {
        header_row.child(div()
                             .grow(1.0f)
                             .basis(px(0.0f))
                             .flex()
                             .justify_end()
                             .child(text(files_summary)
                                        .text_size(12.0f)
                                        .text_color(to_bamboo_color(palette.text_3))
                                        .ellipsis()
                                        .text_selectable(false)));
    }
    strip_container.child(header_row);

    if (is_expanded) {
        Element cards_list = div().flex_col().gap(8.0f).px(8.0f).pb(8.0f).pt(2.0f);
        for (const auto& source_card : source_cards) {
            Element card_element = div()
                                       .flex_col()
                                       .rounded(6.0f)
                                       .border(1.0f, to_bamboo_color(palette.border_alpha()))
                                       .bg(to_bamboo_color(palette.bg));

            Element metadata_row =
                div().flex().items_baseline().gap(8.0f).pt(8.0f).px(12.0f).wrap();
            if (!source_card.kind.empty()) {
                metadata_row.child(
                    text(source_card.kind)
                        .text_size(11.5f)
                        .font_weight(FontWeight::Bold)
                        .text_color(to_bamboo_color(
                            source_kind_accent_color(source_card.kind, palette)))
                        .text_selectable(false));
            }
            if (!source_card.filename.empty()) {
                metadata_row.child(text(source_card.filename)
                                       .text_size(11.5f)
                                       .text_color(to_bamboo_color(palette.text_2))
                                       .ellipsis());
            }
            if (!source_card.pages.empty()) {
                metadata_row.child(text(source_card.pages)
                                       .text_size(11.5f)
                                       .text_color(to_bamboo_color(palette.text_3))
                                       .shrink(0.0f)
                                       .text_selectable(false));
            }
            card_element.child(metadata_row);

            if (!source_card.excerpt.empty()) {
                card_element.child(div()
                                       .pt(6.0f)
                                       .px(12.0f)
                                       .pb(12.0f)
                                       .child(text(source_card.excerpt)
                                                  .text_size(13.5f)
                                                  .leading(1.55f)
                                                  .text_color(to_bamboo_color(palette.text_2))
                                                  .text_wrap(TextWrap::Wrap)));
            }
            if (source_card.note.has_value() && !source_card.note->empty()) {
                card_element.child(div()
                                       .px(12.0f)
                                       .pb(10.0f)
                                       .child(text(*source_card.note)
                                                  .text_size(12.0f)
                                                  .text_color(
                                                      to_bamboo_color(palette.status_pending))
                                                  .text_wrap(TextWrap::Wrap)));
            }
            cards_list.child(card_element);
        }
        strip_container.child(cards_list);
    }

    return strip_container;
}

bamboo::Element ChatView::render_floating_toolbar(
    bamboo::Ui& ui, const ViewModel& view_model, bool confirming_delete) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element toolbar = div()
                          .absolute()
                          .top(kChatLayoutConfig.toolbar_top)
                          .right(kChatLayoutConfig.toolbar_right)
                          .index(20)
                          .flex()
                          .items_center()
                          .gap(kChatLayoutConfig.toolbar_gap);

    if (!view_model.model_choices.empty()) {
        const std::size_t active_index = view_model.active_model_index.value_or(0);
        const std::string active_label = view_model.model_choices[active_index].display_label;

        select::SelectProps select_props;
        select_props.name = "cowriter_chat_model_select";
        select_props.value = active_label;
        select_props.placeholder = "Select model";
        select_props.width = kChatLayoutConfig.model_select_width;
        select_props.height = kChatLayoutConfig.model_select_height;
        select_props.radius = 9999.0f;
        select_props.border_width = 1.0f;
        select_props.border_color = TextUtils::format_hex_rgb(palette.border.rgb);
        select_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
        select_props.text_color = TextUtils::format_hex_rgb(palette.text_2.rgb);
        select_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
        select_props.text_size = 12.0f;
        select_props.weight = "medium";
        select_props.padding_x = 12.0f;
        select_props.selected_background = TextUtils::format_hex_rgb(palette.active.rgb);
        select_props.menu.min_width = kChatLayoutConfig.model_select_menu_min_width;
        select_props.menu.background = TextUtils::format_hex_rgb(palette.dialog.rgb);
        select_props.menu.border_color = TextUtils::format_hex_rgb(palette.dialog_border.rgb);
        select_props.menu.item_text_color = TextUtils::format_hex_rgb(palette.text.rgb);
        select_props.menu.item_hover_background = TextUtils::format_hex_rgb(palette.hover.rgb);
        select_props.menu.item_text_size = 12.5f;
        select_props.menu.item_height = kChatLayoutConfig.model_select_menu_item_height;

        const std::size_t max_menu_items = std::min<std::size_t>(
            view_model.model_choices.size(), kChatLayoutConfig.max_model_menu_items);
        for (std::size_t choice_index = 0; choice_index < max_menu_items; ++choice_index) {
            const auto& model_choice = view_model.model_choices[choice_index];
            menu::MenuItem menu_item;
            menu_item.label = model_choice.display_label;
            menu_item.value = model_choice.display_label;
            menu_item.on_select = [&state_reference, &ui,
                                   connection_id = model_choice.connection_id,
                                   model_id = model_choice.model_id]() {
                {
                    std::lock_guard<std::mutex> lock(state_reference.mu);
                    state_reference.selected_connection_id = connection_id;
                    state_reference.selected_model_id = model_id;
                    persist_selected_model_locked(state_reference);
                }
                ui.request_repaint();
            };
            select_props.menu.items.push_back(std::move(menu_item));
        }
        toolbar.child(select::build(ui, select_props));
    }

    const bool has_chat = view_model.has_project && !view_model.grouped_replies.empty();
    if (has_chat) {
        if (confirming_delete && !view_model.chat_streaming) {
            const std::string target_project_id = view_model.project_id;
            Element confirm_pill = div()
                                       .flex()
                                       .items_center()
                                       .gap(8.0f)
                                       .pl(12.0f)
                                       .pr(4.0f)
                                       .py(4.0f)
                                       .rounded_full()
                                       .border(1.0f, to_bamboo_color(palette.border))
                                       .bg(to_bamboo_color(palette.elevated))
                                       .shadow(make_soft_shadow(palette, 6.0f, 18.0f));
            confirm_pill.child(text("Delete this chat and its tool history?")
                                   .text_size(12.5f)
                                   .text_color(to_bamboo_color(palette.text))
                                   .text_selectable(false));

            Element cancel_button =
                build_toolbar_pill("Cancel", palette, false, false, false);
            cancel_button.on_click([&ui]() {
                ui.state().set_bool(kChatLayoutConfig.confirm_delete_state_key, false);
                ui.request_repaint();
            });
            Element confirm_button =
                build_toolbar_pill("Delete", palette, true, false, false);
            confirm_button.on_click([&ui, &state_reference, target_project_id]() {
                ChatView(state_reference).dispatch_clear_conversation(ui, target_project_id);
            });
            confirm_pill.child(cancel_button);
            confirm_pill.child(confirm_button);
            toolbar.child(confirm_pill);
        } else {
            Element delete_button = build_toolbar_pill(
                "Delete chat", palette, false, false, view_model.chat_streaming);
            if (!view_model.chat_streaming) {
                delete_button.on_click([&ui]() {
                    ui.state().set_bool(kChatLayoutConfig.confirm_delete_state_key, true);
                    ui.request_repaint();
                });
            }
            toolbar.child(delete_button);
        }
    }

    Element stats_toggle = div()
                               .size(px(kChatLayoutConfig.pill_height),
                                     px(kChatLayoutConfig.pill_height))
                               .flex()
                               .items_center()
                               .justify_center()
                               .rounded_full()
                               .border(1.0f, to_bamboo_color(palette.border))
                               .bg(to_bamboo_color(
                                   view_model.show_chat_stats ? palette.active : palette.elevated))
                               .shrink(0.0f);
    if (view_model.has_project) {
        stats_toggle.cursor(Cursor::Hand);
        Style toggle_hover;
        toggle_hover.bg = to_bamboo_color(palette.hover);
        stats_toggle.hover_style(toggle_hover);

        const std::string target_project_id = view_model.project_id;
        const bool has_cached_stats = view_model.project_stats.has_value();
        const bool next_show_stats = !view_model.show_chat_stats;
        stats_toggle.on_click(
            [&state_reference, &ui, target_project_id, has_cached_stats, next_show_stats]() {
                if (const auto chat_controller = state_reference.chat_controller) {
                    chat_controller->set_show_stats(next_show_stats);
                }
                {
                    std::lock_guard<std::mutex> lock(state_reference.mu);
                    state_reference.show_chat_stats = next_show_stats;
                }
                if (next_show_stats && !has_cached_stats) {
                    ChatView(state_reference).dispatch_refresh_stats(ui, target_project_id);
                } else {
                    ui.request_repaint();
                }
            });
    } else {
        stats_toggle.opacity(0.55f);
    }
    stats_toggle.child(svg_icon(
        chat_icons::kStats,
        15.0f,
        to_bamboo_color(view_model.show_chat_stats ? palette.text : palette.text_2)));
    toolbar.child(stats_toggle);

    return toolbar;
}

bamboo::Element ChatView::render_error_banner(bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element error_wrapper = div().full_width().px(24.0f).pt(48.0f).shrink(0.0f);
    Element error_banner = div()
                               .flex()
                               .items_center()
                               .justify_between()
                               .gap(12.0f)
                               .full_width()
                               .max_w(px(kChatLayoutConfig.timeline_max_width))
                               .margin_auto_x()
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
    Element dismiss_button = build_toolbar_pill("Dismiss", palette, true, false, false);
    dismiss_button.on_click([&state_reference, &ui]() {
        if (const auto chat_controller = state_reference.chat_controller) {
            chat_controller->clear_error();
        }
        {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            state_reference.last_error = std::nullopt;
        }
        ui.request_repaint();
    });
    error_banner.child(dismiss_button);
    error_wrapper.child(error_banner);
    return error_wrapper;
}

bamboo::Element ChatView::render_timeline(bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;

    ScrollOptions timeline_scroll_options;
    timeline_scroll_options.enabled = true;
    timeline_scroll_options.axis = ScrollAxis::Vertical;
    timeline_scroll_options.mode = ScrollbarMode::Auto;
    timeline_scroll_options.auto_bottom = view_model.chat_streaming;

    Element timeline_viewport = div()
                                    .flex_col()
                                    .grow(1.0f)
                                    .basis(px(0.0f))
                                    .full_width()
                                    .scroll_enabled(true)
                                    .scroll_options(timeline_scroll_options)
                                    .scroll_key(kChatLayoutConfig.chat_scroll_key);

    if (!view_model.has_project) {
        Element empty_state = div()
                                  .flex_col()
                                  .items_center()
                                  .full_width()
                                  .max_w(px(kChatLayoutConfig.empty_state_max_width))
                                  .margin_auto_x()
                                  .pt(kChatLayoutConfig.empty_state_padding_top)
                                  .pb(kChatLayoutConfig.empty_state_padding_bottom)
                                  .px(24.0f)
                                  .gap(8.0f);
        empty_state.child(text("No project selected")
                              .text_size(18.0f)
                              .font_weight(FontWeight::Medium)
                              .text_color(to_bamboo_color(palette.text))
                              .text_selectable(false));
        empty_state.child(
            text("Choose a project from the sidebar or create a new one to begin chatting.")
                .text_size(13.0f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_align(TextAlign::Center)
                .text_wrap(TextWrap::Wrap)
                .text_selectable(false));
        timeline_viewport.child(empty_state);
        return timeline_viewport;
    }

    if (view_model.grouped_replies.empty() && !view_model.chat_streaming) {
        Element empty_state = div()
                                  .flex_col()
                                  .items_center()
                                  .full_width()
                                  .max_w(px(kChatLayoutConfig.empty_state_max_width))
                                  .margin_auto_x()
                                  .pt(kChatLayoutConfig.empty_state_padding_top)
                                  .pb(kChatLayoutConfig.empty_state_padding_bottom)
                                  .px(24.0f)
                                  .gap(8.0f);
        empty_state.child(text("Start this project")
                              .text_size(18.0f)
                              .font_weight(FontWeight::Medium)
                              .text_color(to_bamboo_color(palette.text))
                              .text_selectable(false));
        empty_state.child(
            text("Ask a question, draft a paragraph, or paste notes into the composer below.")
                .text_size(13.0f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_align(TextAlign::Center)
                .text_wrap(TextWrap::Wrap)
                .text_selectable(false));
        timeline_viewport.child(empty_state);
        return timeline_viewport;
    }

    Element timeline_content = div()
                                   .flex_col()
                                   .full_width()
                                   .max_w(px(kChatLayoutConfig.timeline_max_width))
                                   .margin_auto_x()
                                   .px(kChatLayoutConfig.timeline_padding_x)
                                   .pt(kChatLayoutConfig.timeline_padding_top)
                                   .pb(kChatLayoutConfig.timeline_padding_bottom)
                                   .font_family(std::string(metrics::kProseFont));

    const auto& grouped_replies = view_model.grouped_replies;
    bool has_streaming_message = false;

    for (std::size_t reply_index = 0; reply_index < grouped_replies.size(); ++reply_index) {
        const auto& grouped_reply = grouped_replies[reply_index];
        const auto& message = grouped_reply.message;
        const bool has_sources = !grouped_reply.sources.empty();
        const bool has_tool_calls = !grouped_reply.tool_calls.empty();
        const bool has_attachments = has_sources || has_tool_calls;
        const float bottom_spacing = has_attachments ? kChatLayoutConfig.timeline_tight_gap
                                                     : kChatLayoutConfig.timeline_message_gap;

        if (message.role == Role::User) {
            Element user_row = div().flex_col().items_end().full_width().pb(bottom_spacing);
            Element user_bubble = div()
                                      .max_w(px(kChatLayoutConfig.user_bubble_max_width))
                                      .px(16.0f)
                                      .py(10.0f)
                                      .rounded(kChatLayoutConfig.user_bubble_radius)
                                      .bg(to_bamboo_color(palette.active));
            user_bubble.child(text(message.content)
                                  .text_size(16.0f)
                                  .leading(1.55f)
                                  .text_color(to_bamboo_color(palette.text))
                                  .text_wrap(TextWrap::Wrap)
                                  .text_selectable(true));
            user_row.child(user_bubble);
            user_row.child(render_message_actions(ui, message, palette));
            timeline_content.child(user_row);
        } else {
            const bool is_streaming = (message.status == MessageStatus::Streaming);
            if (is_streaming) {
                has_streaming_message = true;
            }

            Element assistant_row = div().flex_col().full_width().pb(bottom_spacing);

            if (!message.content.empty()) {
                markdown::ViewProps markdown_props;
                markdown_props.source = cowriter::math::prepare_math(message.content);
                markdown_props.key = "cowriter_chat_markdown_" +
                                     (message.id.empty() ? std::to_string(reply_index)
                                                         : message.id);
                markdown_props.selectable = true;
                markdown_props.streaming = is_streaming;
                markdown_props.streaming_caret = markdown::StreamingCaretMode::Block;
                markdown_props.streaming_color = to_bamboo_color(palette.text_3);
                markdown_props.scroll = false;
                markdown_props.copy_button = true;
                markdown_props.highlight = true;
                markdown_props.typography.size = 16.0f;
                markdown_props.typography.line_height = 1.68f;
                markdown_props.typography.block_gap = 15.0f;
                markdown_props.typography.heading_scale = {1.4f, 1.2f, 1.05f, 1.0f, 0.96f, 0.92f};
                markdown_props.typography.heading_weight = FontWeight::Bold;
                markdown_props.typography.font_family = std::string(metrics::kProseFont);
                markdown_props.typography.code_scale = 0.86f;
                markdown_props.typography.text = to_bamboo_color(palette.text);
                markdown_props.typography.muted = to_bamboo_color(palette.text_3);
                markdown_props.typography.heading = to_bamboo_color(palette.text);
                markdown_props.typography.link = to_bamboo_color(palette.accent);
                markdown_props.typography.border = to_bamboo_color(palette.border);
                markdown_props.typography.code_bg = to_bamboo_color(palette.sidebar);
                markdown_props.typography.quote_bar = to_bamboo_color(palette.field_border);
                markdown_props.typography.table_header_bg = to_bamboo_color(palette.hover);
                assistant_row.child(markdown::view(ui, markdown_props));
            } else if (is_streaming) {
                assistant_row.child(build_typing_indicator("Drafting", palette));
            }

            if (message.status == MessageStatus::Stopped) {
                assistant_row.child(div()
                                        .pt(8.0f)
                                        .child(text("Response stopped")
                                                   .text_size(11.0f)
                                                   .text_color(to_bamboo_color(palette.text_3))
                                                   .text_selectable(false)));
            } else if (message.status == MessageStatus::Error) {
                assistant_row.child(div()
                                        .pt(8.0f)
                                        .child(text("Response interrupted by an error")
                                                   .text_size(11.0f)
                                                   .text_color(to_bamboo_color(palette.danger))
                                                   .text_selectable(false)));
            }

            if (!is_streaming) {
                assistant_row.child(render_message_actions(ui, message, palette));
            }

            timeline_content.child(assistant_row);

            if (has_tool_calls) {
                const std::string reply_section_id =
                    message.id.empty() ? ("turn_" + std::to_string(reply_index)) : message.id;
                Element tools_container = div()
                                              .flex_col()
                                              .full_width()
                                              .gap(6.0f)
                                              .pb(has_sources
                                                      ? kChatLayoutConfig.timeline_tight_gap
                                                      : kChatLayoutConfig.timeline_message_gap);
                for (std::size_t tool_index = 0; tool_index < grouped_reply.tool_calls.size();
                     ++tool_index) {
                    const std::string fallback_tool_key =
                        reply_section_id + "_tool_" + std::to_string(tool_index);
                    tools_container.child(render_tool_call_row(
                        ui, fallback_tool_key, grouped_reply.tool_calls[tool_index], palette));
                }
                timeline_content.child(tools_container);
            }

            if (has_sources) {
                const std::string source_section_id =
                    message.id.empty() ? ("turn_" + std::to_string(reply_index)) : message.id;
                timeline_content.child(div()
                                           .full_width()
                                           .pb(kChatLayoutConfig.timeline_message_gap)
                                           .child(render_sources_strip(
                                               ui,
                                               source_section_id,
                                               grouped_reply.sources,
                                               palette)));
            }
        }
    }

    if (view_model.chat_streaming) {
        if (view_model.active_tool_phrase.has_value() && !view_model.active_tool_phrase->empty()) {
            Element activity_line =
                div().flex().items_center().gap(9.0f).min_h(px(28.0f)).pb(34.0f);
            activity_line.child(div()
                                    .size(px(7.0f), px(7.0f))
                                    .rounded_full()
                                    .bg(to_bamboo_color(palette.status_running))
                                    .shrink(0.0f));
            activity_line.child(text(*view_model.active_tool_phrase)
                                    .text_size(13.0f)
                                    .text_color(to_bamboo_color(palette.text_3))
                                    .text_selectable(false));
            timeline_content.child(activity_line);
        } else if (!has_streaming_message) {
            timeline_content.child(
                div().pb(34.0f).child(build_typing_indicator("Thinking", palette)));
        }
    }

    timeline_viewport.child(timeline_content);
    return timeline_viewport;
}

bamboo::Element ChatView::render_composer_footer(
    bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element footer = div()
                         .flex_col()
                         .full_width()
                         .px(kChatLayoutConfig.footer_padding_x)
                         .pt(kChatLayoutConfig.footer_padding_top)
                         .pb(kChatLayoutConfig.footer_padding_bottom)
                         .shrink(0.0f);

    Element footer_inner = div()
                               .flex_col()
                               .full_width()
                               .max_w(px(kChatLayoutConfig.timeline_max_width))
                               .margin_auto_x();

    const bool needs_model = view_model.model_choices.empty();
    if (needs_model) {
        Element model_notice =
            div().flex().items_center().justify_center().gap(4.0f).pb(8.0f);
        Element settings_link = text("Choose a chat model in Settings")
                                    .text_size(12.5f)
                                    .text_color(to_bamboo_color(palette.accent))
                                    .cursor(Cursor::Hand)
                                    .on_click([&state_reference, &ui]() {
                                        {
                                            std::lock_guard<std::mutex> lock(state_reference.mu);
                                            state_reference.settings_open = true;
                                        }
                                        ui.request_repaint();
                                    });
        model_notice.child(settings_link);
        model_notice.child(text("to start chatting.")
                               .text_size(12.5f)
                               .text_color(to_bamboo_color(palette.text_3))
                               .text_selectable(false));
        footer_inner.child(model_notice);
    }

    Element composer_card = div()
                                .flex()
                                .items_end()
                                .gap(8.0f)
                                .full_width()
                                .pl(12.0f)
                                .pr(8.0f)
                                .py(8.0f)
                                .rounded(kChatLayoutConfig.composer_radius)
                                .border(1.0f, to_bamboo_color(palette.border))
                                .bg(to_bamboo_color(palette.elevated))
                                .shadow(make_soft_shadow(palette, 14.0f, 42.0f));

    const int compose_round = ui.state().get_int(kChatLayoutConfig.compose_round_state_key, 0);
    multilineinput::MultilineInputProps composer_input_props;
    composer_input_props.name = "cowriter_chat_composer_" + std::to_string(compose_round);
    composer_input_props.value = view_model.chat_draft;
    composer_input_props.placeholder = view_model.has_project
                                           ? "Ask Cowriter anything..."
                                           : "Select a project to start chatting...";
    composer_input_props.size = 14.5f;
    composer_input_props.height = kChatLayoutConfig.composer_height;
    composer_input_props.min_height = kChatLayoutConfig.composer_min_height;
    composer_input_props.padding_x = 4.0f;
    composer_input_props.radius = 0.0f;
    composer_input_props.border = 0.0f;
    composer_input_props.border_width = 0.0f;
    composer_input_props.background = TextUtils::format_hex_rgb(palette.elevated.rgb);
    composer_input_props.text_color = TextUtils::format_hex_rgb(palette.text.rgb);
    composer_input_props.placeholder_color = TextUtils::format_hex_rgb(palette.text_3.rgb);
    composer_input_props.disabled = !view_model.has_project || view_model.chat_streaming;

    Element composer_input = multilineinput::build(composer_input_props);
    composer_input.grow(1.0f).basis(px(0.0f));
    composer_input.on_text_change([&state_reference, &ui](const std::string& draft_text) {
        {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            state_reference.chat_draft = draft_text;
        }
        ui.request_repaint();
    });
    if (view_model.has_project && !view_model.chat_streaming) {
        composer_input.on_enter([&ui, &state_reference]() {
            ChatView(state_reference).dispatch_send_message(ui);
        });
    }
    composer_card.child(composer_input);

    if (view_model.chat_streaming) {
        Element stop_button = div()
                                  .size(px(kChatLayoutConfig.composer_button_size),
                                        px(kChatLayoutConfig.composer_button_size))
                                  .flex()
                                  .items_center()
                                  .justify_center()
                                  .rounded_full()
                                  .bg(to_bamboo_color(palette.text))
                                  .shrink(0.0f)
                                  .cursor(Cursor::Hand)
                                  .on_click([&ui, &state_reference]() {
                                      ChatView(state_reference).dispatch_stop_streaming(ui);
                                  });
        stop_button.child(div()
                              .size(px(9.0f), px(9.0f))
                              .rounded(2.0f)
                              .bg(to_bamboo_color(palette.bg)));
        composer_card.child(stop_button);
    } else {
        const bool can_send = view_model.has_project &&
                              TextUtils::has_non_whitespace(view_model.chat_draft) &&
                              !needs_model;
        Element send_button = div()
                                  .size(px(kChatLayoutConfig.composer_button_size),
                                        px(kChatLayoutConfig.composer_button_size))
                                  .flex()
                                  .items_center()
                                  .justify_center()
                                  .rounded_full()
                                  .bg(to_bamboo_color(can_send ? palette.text : palette.active))
                                  .shrink(0.0f);
        if (can_send) {
            send_button.cursor(Cursor::Hand);
            send_button.on_click([&ui, &state_reference]() {
                ChatView(state_reference).dispatch_send_message(ui);
            });
        }
        send_button.child(svg_icon(
            chat_icons::kSend,
            15.0f,
            to_bamboo_color(can_send ? palette.bg : palette.text_3)));
        composer_card.child(send_button);
    }

    footer_inner.child(composer_card);
    footer.child(footer_inner);
    return footer;
}

bamboo::Element ChatView::render_stats_panel(bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element wrapper = div()
                          .flex()
                          .w(px(kChatLayoutConfig.stats_panel_width))
                          .h(pct(100.0f))
                          .shrink(0.0f);
    wrapper.child(div()
                      .w(px(1.0f))
                      .h(pct(100.0f))
                      .bg(to_bamboo_color(palette.border_alpha()))
                      .shrink(0.0f));

    Element panel = div()
                        .flex_col()
                        .grow(1.0f)
                        .basis(px(0.0f))
                        .h(pct(100.0f))
                        .bg(to_bamboo_color(mix_rgb(palette.sidebar, palette.bg, 0.7f)));

    Element panel_header = div()
                               .flex()
                               .items_center()
                               .justify_between()
                               .h(px(kChatLayoutConfig.stats_header_height))
                               .pl(16.0f)
                               .pr(10.0f)
                               .shrink(0.0f);
    panel_header.child(text("This chat")
                           .text_size(13.0f)
                           .font_weight(FontWeight::SemiBold)
                           .text_color(to_bamboo_color(palette.text))
                           .text_selectable(false));

    Element header_actions = div().flex().items_center().gap(2.0f).shrink(0.0f);
    if (!view_model.project_id.empty()) {
        const std::string target_project_id = view_model.project_id;
        Element refresh_button = div()
                                     .size(px(28.0f), px(28.0f))
                                     .flex()
                                     .items_center()
                                     .justify_center()
                                     .rounded(8.0f)
                                     .cursor(Cursor::Hand)
                                     .on_click([&ui, &state_reference, target_project_id]() {
                                         ChatView(state_reference)
                                             .dispatch_refresh_stats(ui, target_project_id);
                                     });
        Style refresh_hover;
        refresh_hover.bg = to_bamboo_color(palette.hover);
        refresh_button.hover_style(refresh_hover);
        refresh_button.child(
            svg_icon(icons::kRefresh, 14.0f, to_bamboo_color(palette.text_3)));
        header_actions.child(refresh_button);
    }

    Element close_button = div()
                               .size(px(28.0f), px(28.0f))
                               .flex()
                               .items_center()
                               .justify_center()
                               .rounded(8.0f)
                               .cursor(Cursor::Hand)
                               .on_click([&state_reference, &ui]() {
                                   if (const auto chat_controller =
                                           state_reference.chat_controller) {
                                       chat_controller->set_show_stats(false);
                                   }
                                   {
                                       std::lock_guard<std::mutex> lock(state_reference.mu);
                                       state_reference.show_chat_stats = false;
                                   }
                                   ui.request_repaint();
                               });
    Style close_hover;
    close_hover.bg = to_bamboo_color(palette.hover);
    close_button.hover_style(close_hover);
    close_button.child(svg_icon(icons::kClose, 14.0f, to_bamboo_color(palette.text_3)));
    header_actions.child(close_button);
    panel_header.child(header_actions);
    panel.child(panel_header);

    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.axis = ScrollAxis::Vertical;
    scroll_options.mode = ScrollbarMode::Auto;

    Element panel_body = div()
                             .flex_col()
                             .grow(1.0f)
                             .basis(px(0.0f))
                             .full_width()
                             .px(10.0f)
                             .pb(24.0f)
                             .scroll_options(scroll_options)
                             .scroll_key(kChatLayoutConfig.stats_scroll_key);

    // Totals hero card
    Element totals_card = div()
                              .flex_col()
                              .full_width()
                              .p(14.0f)
                              .rounded(14.0f)
                              .border(1.0f, to_bamboo_color(palette.border_alpha()))
                              .bg(to_bamboo_color(palette.elevated));
    totals_card.child(text("TOKENS USED")
                          .text_size(10.0f)
                          .font_weight(FontWeight::SemiBold)
                          .text_color(to_bamboo_color(palette.text_3))
                          .text_selectable(false));

    if (!view_model.project_stats.has_value()) {
        totals_card.child(div()
                              .pt(4.0f)
                              .child(text("…")
                                         .text_size(26.0f)
                                         .text_color(to_bamboo_color(palette.text_3))
                                         .text_selectable(false)));
        panel_body.child(div().full_width().pb(18.0f).child(totals_card));
        panel.child(panel_body);
        wrapper.child(panel);
        return wrapper;
    }

    const ConversationStats& conversation_stats = *view_model.project_stats;
    totals_card.child(div()
                          .pt(4.0f)
                          .pb(2.0f)
                          .child(text(conversation::format_token_count(
                                     conversation_stats.total_tokens))
                                     .text_size(26.0f)
                                     .font_weight(FontWeight::SemiBold)
                                     .text_color(to_bamboo_color(palette.text))));
    totals_card.child(
        text(conversation::format_token_count(conversation_stats.prompt_tokens) + " in · " +
             conversation::format_token_count(conversation_stats.completion_tokens) + " out")
            .text_size(12.5f)
            .text_color(to_bamboo_color(palette.text_3))
            .text_selectable(false));
    if (conversation_stats.untracked_replies > 0) {
        const std::uint64_t untracked = conversation_stats.untracked_replies;
        totals_card.child(div()
                              .pt(10.0f)
                              .child(text("Not counted for " + std::to_string(untracked) +
                                          " earlier " +
                                          (untracked == 1 ? "reply" : "replies") +
                                          ", sent before token use was recorded.")
                                         .text_size(11.5f)
                                         .text_color(to_bamboo_color(palette.text_3))
                                         .text_wrap(TextWrap::Wrap)));
    }
    panel_body.child(div().full_width().pb(18.0f).child(totals_card));

    // By model section
    Element model_section = div().flex_col().full_width().pb(18.0f);
    model_section.child(build_stats_eyebrow("BY MODEL", palette));
    if (conversation_stats.models.empty()) {
        model_section.child(div()
                                .px(6.0f)
                                .py(4.0f)
                                .child(text("No replies yet.")
                                           .text_size(12.5f)
                                           .text_color(to_bamboo_color(palette.text_3))
                                           .text_selectable(false)));
    } else {
        Element model_list = div().flex_col().gap(2.0f);
        for (const auto& model_stat : conversation_stats.models) {
            const std::string model_title = model_stat.model.value_or("Earlier replies");
            const std::string provider_subtitle =
                model_stat.model.has_value() ? model_stat.provider.value_or("")
                                             : "model not recorded";
            const std::string row_key = "cowriter.chat.stats_model." + model_title;
            const bool is_open = ui.state().get_bool(row_key, false);

            Element row_container = div().flex_col();
            Element row_header = div()
                                     .flex()
                                     .items_center()
                                     .gap(6.0f)
                                     .min_h(px(34.0f))
                                     .pl(4.0f)
                                     .pr(8.0f)
                                     .py(6.0f)
                                     .rounded(9.0f)
                                     .cursor(Cursor::Hand)
                                     .on_click([&ui, row_key, is_open]() {
                                         ui.state().set_bool(row_key, !is_open);
                                         ui.request_repaint();
                                     });
            if (is_open) {
                row_header.bg(to_bamboo_color(palette.hover));
            }
            Style row_hover;
            row_hover.bg = to_bamboo_color(palette.hover);
            row_header.hover_style(row_hover);

            row_header.child(svg_icon(
                is_open ? chat_icons::kChevronDown : icons::kChevronRight,
                14.0f,
                to_bamboo_color(palette.text_3)));

            Element label_column = div().flex_col().grow(1.0f).basis(px(0.0f));
            label_column.child(text(model_title)
                                   .text_size(12.5f)
                                   .text_color(to_bamboo_color(palette.text))
                                   .ellipsis());
            if (!provider_subtitle.empty()) {
                label_column.child(text(provider_subtitle)
                                       .text_size(10.5f)
                                       .text_color(to_bamboo_color(palette.text_3))
                                       .ellipsis());
            }
            row_header.child(label_column);

            const std::string token_badge =
                model_stat.calls > 0
                    ? (conversation::format_token_count(model_stat.total_tokens) + " tok")
                    : "—";
            row_header.child(text(token_badge)
                                 .text_size(12.0f)
                                 .text_color(to_bamboo_color(palette.text_3))
                                 .shrink(0.0f));
            row_container.child(row_header);

            if (is_open) {
                Element row_body = div().flex_col().gap(4.0f).pt(4.0f).pr(8.0f).pb(8.0f).pl(24.0f);
                if (model_stat.calls > 0) {
                    row_body.child(
                        text(conversation::format_token_count(model_stat.prompt_tokens) +
                             " in · " +
                             conversation::format_token_count(model_stat.completion_tokens) +
                             " out · " + std::to_string(model_stat.calls) +
                             (model_stat.calls == 1 ? " call" : " calls"))
                            .text_size(11.5f)
                            .text_color(to_bamboo_color(palette.text_3)));
                }
                row_container.child(row_body);
            }
            model_list.child(row_container);
        }
        model_section.child(model_list);
    }
    panel_body.child(model_section);

    // Tools used section
    Element tools_section = div().flex_col().full_width().pb(18.0f);
    tools_section.child(build_stats_eyebrow("TOOLS USED", palette));
    if (conversation_stats.tools.empty()) {
        tools_section.child(div()
                                .px(6.0f)
                                .py(4.0f)
                                .child(text("No tools used yet.")
                                           .text_size(12.5f)
                                           .text_color(to_bamboo_color(palette.text_3))
                                           .text_selectable(false)));
    } else {
        Element tools_list = div().flex_col().gap(2.0f);
        for (const auto& [tool_name, invocation_count] : conversation_stats.tools) {
            Element tool_row = div()
                                   .flex()
                                   .items_center()
                                   .gap(6.0f)
                                   .min_h(px(32.0f))
                                   .px(8.0f)
                                   .py(5.0f)
                                   .rounded(9.0f);
            tool_row.child(
                svg_icon(chat_icons::kTool, 13.0f, to_bamboo_color(palette.text_3)));
            tool_row.child(text(tool_name)
                               .text_size(11.5f)
                               .text_color(to_bamboo_color(palette.text_2))
                               .grow(1.0f)
                               .basis(px(0.0f))
                               .ellipsis());
            tool_row.child(text(std::to_string(invocation_count) + "×")
                               .text_size(12.0f)
                               .text_color(to_bamboo_color(palette.text_3))
                               .shrink(0.0f));
            tools_list.child(tool_row);
        }
        tools_section.child(tools_list);
    }
    panel_body.child(tools_section);

    panel.child(panel_body);
    wrapper.child(panel);
    return wrapper;
}

bamboo::Element ChatView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    const auto chat_controller = app_state_.chat_controller;
    const auto provider_controller = app_state_.provider_controller;

    if (provider_controller && !provider_controller->has_loaded()) {
        bool should_hydrate_models = false;
        {
            std::lock_guard<std::mutex> lock(app_state_.mu);
            should_hydrate_models =
                !app_state_.connections.empty() && app_state_.models_by_connection.empty();
        }
        if (should_hydrate_models) {
            AppState& state_reference = app_state_;
            provider_controller->ensure_loaded_async(
                [&state_reference](bool, const ProviderSnapshot& provider_snapshot) {
                    sync_provider_snapshot_to_app_state(state_reference, provider_snapshot);
                });
        }
    }

    const std::uint64_t combined_revision =
        (chat_controller ? chat_controller->revision() : 0) +
        (provider_controller ? provider_controller->revision() : 0);
    g_last_painted_chat_revision.store(combined_revision, std::memory_order_release);
    arm_chat_poll(ui, chat_controller, provider_controller);

    const ViewModel view_model = build_view_model();
    const Palette& palette = view_model.palette;

    const std::string last_confirmed_project_id =
        ui.state().get_string(kChatLayoutConfig.confirm_project_state_key, "");
    if (last_confirmed_project_id != view_model.project_id) {
        ui.state().set_string(kChatLayoutConfig.confirm_project_state_key, view_model.project_id);
        ui.state().set_bool(kChatLayoutConfig.confirm_delete_state_key, false);
    }
    const bool confirming_delete =
        ui.state().get_bool(kChatLayoutConfig.confirm_delete_state_key, false);

    Element root = div().flex().size_full().bg(to_bamboo_color(palette.bg));
    Element main_column = div().flex_col().grow(1.0f).basis(px(0.0f)).h(pct(100.0f));

    if (view_model.error_message.has_value() && !view_model.error_message->empty()) {
        main_column.child(render_error_banner(ui, view_model));
    }

    main_column.child(render_timeline(ui, view_model));
    main_column.child(render_composer_footer(ui, view_model));
    main_column.child(render_floating_toolbar(ui, view_model, confirming_delete));

    root.child(main_column);

    if (view_model.show_chat_stats && view_model.has_project) {
        root.child(render_stats_panel(ui, view_model));
    }

    return root;
}

bamboo::Element build_chat_view(bamboo::Ui& ui, AppState& state) {
    return ChatView(state).render(ui);
}

}  // namespace cowriter::ui
