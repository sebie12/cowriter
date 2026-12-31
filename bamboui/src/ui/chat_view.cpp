#include "ui/chat_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/markdown/MarkdownApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>
#include <bamboo/components/select/SelectApi.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "core/prefs.hpp"
#include "core/providers.hpp"
#include "ui/shell.hpp"

namespace cowriter::ui {

namespace {

struct ChatLayoutConfig {
    float header_min_height = 50.0f;
    float header_padding_x = 18.0f;
    float header_padding_y = 8.0f;
    float header_gap = 12.0f;
    float compact_button_height = 30.0f;
    float compact_button_padding_x = 12.0f;
    float compact_button_font_size = 13.0f;
    float model_select_width = 220.0f;
    float model_select_height = 30.0f;
    float model_select_menu_min_width = 240.0f;
    float model_select_menu_item_height = 30.0f;
    std::size_t max_model_menu_items = 24;
    float timeline_max_width = 780.0f;
    float timeline_padding = 24.0f;
    float timeline_gap = 18.0f;
    float empty_state_padding_y = 72.0f;
    float user_bubble_max_width = 560.0f;
    float user_bubble_radius = 18.0f;
    float footer_padding_x = 20.0f;
    float footer_padding_y = 12.0f;
    float composer_height = 76.0f;
    float composer_min_height = 56.0f;
    float stats_panel_width = 276.0f;
    float poll_interval_seconds = 0.05f;
    const char* poll_armed_state_key = "cowriter.chat.poll_armed";
    const char* compose_round_state_key = "cowriter.chat.compose_round";
    const char* confirm_clear_state_key = "cowriter.chat.confirm_clear";
    const char* confirm_project_state_key = "cowriter.chat.confirm_project_id";
    const char* chat_scroll_key = "cowriter_chat_scroll";
    const char* stats_scroll_key = "cowriter_chat_stats_scroll";
};

inline constexpr ChatLayoutConfig kChatLayoutConfig{};

std::atomic<std::uint64_t> g_last_painted_chat_revision{0};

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

std::vector<conversation::GroupedReply> build_grouped_replies(
    const std::vector<ConversationItem>& conversation_items) {
    auto grouped_replies = conversation::group_conversation(conversation_items);
    if (!grouped_replies.empty() || conversation_items.empty()) {
        return grouped_replies;
    }
    std::vector<ToolCall> pending_tool_calls;
    for (const auto& conversation_item : conversation_items) {
        if (std::holds_alternative<ToolCall>(conversation_item)) {
            pending_tool_calls.push_back(std::get<ToolCall>(conversation_item));
        } else {
            const auto& message = std::get<Message>(conversation_item);
            conversation::GroupedReply grouped_reply;
            grouped_reply.message = message;
            if (message.role == Role::Assistant && !pending_tool_calls.empty()) {
                grouped_reply.sources = conversation::extract_source_cards(pending_tool_calls);
                grouped_reply.tool_calls = std::move(pending_tool_calls);
                pending_tool_calls.clear();
            }
            grouped_replies.push_back(std::move(grouped_reply));
        }
    }
    return grouped_replies;
}

bamboo::Element build_compact_button(
    const std::string& label,
    const Palette& palette,
    bool primary,
    bool danger,
    bool active,
    bool disabled) {
    using namespace bamboo;
    button::ButtonProps button_props;
    button_props.value = label;
    button_props.size = kChatLayoutConfig.compact_button_font_size;
    button_props.weight = primary ? "semibold" : "medium";
    button_props.fit_content = true;
    button_props.height = kChatLayoutConfig.compact_button_height;
    button_props.padding_x = kChatLayoutConfig.compact_button_padding_x;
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
            view_model.conversation_items = selected_project->conversation_items;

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

    const std::string trimmed_message = trim_whitespace(view_model.chat_draft);
    if (trimmed_message.empty()) {
        return;
    }

    if (!view_model.active_model_index.has_value()) {
        {
            std::lock_guard<std::mutex> lock(app_state_.mu);
            app_state_.last_error =
                "Connect a provider and select a model in Settings before sending a message.";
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

        chat_request = ChatController::build_chat_request(
            *active_project,
            selected_choice.connection_id,
            selected_choice.provider_id,
            selected_choice.model_id,
            trimmed_message);

        Message user_message = ChatController::make_local_user_message(trimmed_message);
        active_project->updated_at = user_message.created_at;
        active_project->conversation_items.push_back(std::move(user_message));

        app_state_.chat_draft.clear();
        app_state_.last_error = std::nullopt;
        app_state_.chat_streaming = true;
        app_state_.cancel_chat_stream.store(false, std::memory_order_release);
        app_state_.active_tool_phrase = std::nullopt;
    }

    AppState& state_reference = app_state_;
    const bool dispatched = chat_controller->send_message_async(
        std::move(chat_request),
        [&state_reference, project_id](const ChatStreamEvent& stream_event) {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            for (auto& candidate_project : state_reference.projects) {
                if (candidate_project.id == project_id) {
                    ChatController::apply_stream_event(
                        candidate_project,
                        state_reference.stats_by_project[project_id],
                        stream_event,
                        &state_reference.active_tool_phrase,
                        &state_reference.last_error);
                    break;
                }
            }
        },
        [&state_reference, project_id](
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
    ui.state().set_bool(kChatLayoutConfig.confirm_clear_state_key, false);
    ui.scroll_to_bottom(kChatLayoutConfig.chat_scroll_key);
    arm_chat_poll(ui, chat_controller, app_state_.provider_controller);
    ui.request_repaint();
}

void ChatView::dispatch_stop_streaming(bamboo::Ui& ui) const {
    if (const auto chat_controller = app_state_.chat_controller) {
        chat_controller->request_stop();
    }
    app_state_.cancel_chat_stream.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        if (Project* active_project = app_state_.selected_project_mut_locked()) {
            ChatController::mark_streaming_messages(*active_project, MessageStatus::Stopped);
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

    ui.state().set_bool(kChatLayoutConfig.confirm_clear_state_key, false);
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

bamboo::Element ChatView::render_source_cards_section(
    bamboo::Ui& ui,
    const std::string& message_id,
    const std::vector<conversation::SourceCard>& source_cards,
    const Palette& palette) const {
    using namespace bamboo;
    const std::string collapsed_state_key = "cowriter.chat.sources_collapsed." + message_id;
    const bool is_collapsed = ui.state().get_bool(collapsed_state_key, false);

    Element section_container = div()
                                    .flex_col()
                                    .full_width()
                                    .my(2.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .border(1.0f, to_bamboo_color(palette.border_soft))
                                    .bg(to_bamboo_color(palette.elevated));

    const std::string count_label = std::to_string(source_cards.size()) +
                                    (source_cards.size() == 1 ? " source" : " sources");

    Element section_header = div()
                                 .flex()
                                 .items_center()
                                 .justify_between()
                                 .px(12.0f)
                                 .py(8.0f)
                                 .cursor(Cursor::Hand)
                                 .on_click([&ui, collapsed_state_key, is_collapsed]() {
                                     ui.state().set_bool(collapsed_state_key, !is_collapsed);
                                     ui.request_repaint();
                                 });

    Element header_summary = div().flex().items_center().gap(8.0f);
    header_summary.child(text(is_collapsed ? ">" : "v")
                             .text_size(11.0f)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_selectable(false));
    header_summary.child(text("Sources")
                             .text_size(12.5f)
                             .font_weight(FontWeight::SemiBold)
                             .text_color(to_bamboo_color(palette.text))
                             .text_selectable(false));
    header_summary.child(text(count_label)
                             .text_size(12.0f)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_selectable(false));
    section_header.child(header_summary);

    section_header.child(text(is_collapsed ? "Show" : "Hide")
                             .text_size(11.5f)
                             .text_color(to_bamboo_color(palette.accent))
                             .text_selectable(false));
    section_container.child(section_header);

    if (!is_collapsed) {
        Element cards_list = div().flex_col().gap(8.0f).px(10.0f).pb(10.0f);
        for (const auto& source_card : source_cards) {
            Element source_card_element = div()
                                              .flex_col()
                                              .gap(4.0f)
                                              .p(10.0f)
                                              .rounded(metrics::kRadiusSm)
                                              .border(1.0f, to_bamboo_color(palette.border_soft))
                                              .bg(to_bamboo_color(palette.bg));

            Element metadata_row = div().flex().items_center().gap(8.0f).wrap();
            if (!source_card.kind.empty()) {
                metadata_row.child(text(source_card.kind)
                                       .text_size(11.0f)
                                       .font_weight(FontWeight::SemiBold)
                                       .text_color(to_bamboo_color(palette.accent))
                                       .text_selectable(false));
            }
            if (!source_card.filename.empty()) {
                metadata_row.child(text(source_card.filename)
                                       .text_size(12.0f)
                                       .font_weight(FontWeight::Medium)
                                       .text_color(to_bamboo_color(palette.text))
                                       .ellipsis());
            }
            if (!source_card.pages.empty()) {
                metadata_row.child(text(source_card.pages)
                                       .text_size(11.5f)
                                       .text_color(to_bamboo_color(palette.text_3))
                                       .text_selectable(false));
            }
            source_card_element.child(metadata_row);

            if (!source_card.excerpt.empty()) {
                source_card_element.child(text(source_card.excerpt)
                                              .text_size(13.0f)
                                              .leading(1.45f)
                                              .text_color(to_bamboo_color(palette.text_2))
                                              .text_wrap(TextWrap::Wrap));
            }
            if (source_card.note.has_value() && !source_card.note->empty()) {
                source_card_element.child(text(*source_card.note)
                                              .text_size(12.0f)
                                              .text_color(to_bamboo_color(palette.text_3))
                                              .text_wrap(TextWrap::Wrap));
            }
            cards_list.child(source_card_element);
        }
        section_container.child(cards_list);
    }

    return section_container;
}

bamboo::Element ChatView::render_stats_panel(bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;

    Element panel = div()
                        .flex_col()
                        .w(px(kChatLayoutConfig.stats_panel_width))
                        .h(pct(100.0f))
                        .shrink(0.0f)
                        .bg(to_bamboo_color(palette.sidebar))
                        .border(1.0f, to_bamboo_color(palette.border_soft));

    Element panel_header = div()
                               .flex()
                               .items_center()
                               .justify_between()
                               .px(14.0f)
                               .py(12.0f)
                               .shrink(0.0f);
    panel_header.child(text("Chat Statistics")
                           .text_size(14.0f)
                           .font_weight(FontWeight::SemiBold)
                           .text_color(to_bamboo_color(palette.text))
                           .text_selectable(false));

    Element refresh_button = build_compact_button(
        "Refresh", palette, false, false, false, view_model.project_id.empty());
    if (!view_model.project_id.empty()) {
        AppState& state_reference = app_state_;
        const std::string target_project_id = view_model.project_id;
        refresh_button.on_click([&ui, &state_reference, target_project_id]() {
            ChatView(state_reference).dispatch_refresh_stats(ui, target_project_id);
        });
    }
    panel_header.child(refresh_button);
    panel.child(panel_header);
    panel.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    ScrollOptions scroll_options;
    scroll_options.enabled = true;
    scroll_options.axis = ScrollAxis::Vertical;
    scroll_options.mode = ScrollbarMode::Auto;

    Element panel_body = div()
                             .flex_col()
                             .grow(1.0f)
                             .basis(px(0.0f))
                             .full_width()
                             .p(14.0f)
                             .gap(12.0f)
                             .scroll_options(scroll_options)
                             .scroll_key(kChatLayoutConfig.stats_scroll_key);

    if (!view_model.project_stats.has_value()) {
        panel_body.child(text("No usage statistics loaded for this project yet.")
                             .text_size(12.5f)
                             .leading(1.45f)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_wrap(TextWrap::Wrap));
        panel.child(panel_body);
        return panel;
    }

    const ConversationStats& conversation_stats = *view_model.project_stats;
    auto build_stat_row = [&palette](
                              const std::string& label,
                              const std::string& formatted_value,
                              bool emphasize) {
        Element stat_row_element = div().flex().items_center().justify_between().full_width();
        stat_row_element.child(
            text(label)
                .text_size(12.5f)
                .text_color(to_bamboo_color(emphasize ? palette.text : palette.text_2))
                .font_weight(emphasize ? FontWeight::SemiBold : FontWeight::Regular)
                .text_selectable(false));
        stat_row_element.child(
            text(formatted_value)
                .text_size(emphasize ? 14.0f : 12.5f)
                .font_weight(emphasize ? FontWeight::SemiBold : FontWeight::Medium)
                .text_color(to_bamboo_color(emphasize ? palette.accent : palette.text)));
        return stat_row_element;
    };

    Element totals_card = div()
                              .flex_col()
                              .gap(8.0f)
                              .p(12.0f)
                              .rounded(metrics::kRadiusMd)
                              .border(1.0f, to_bamboo_color(palette.border_soft))
                              .bg(to_bamboo_color(palette.elevated));
    totals_card.child(build_stat_row(
        "Total tokens", conversation::format_token_count(conversation_stats.total_tokens), true));
    totals_card.child(div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)));
    totals_card.child(build_stat_row(
        "Prompt", conversation::format_token_count(conversation_stats.prompt_tokens), false));
    totals_card.child(build_stat_row(
        "Completion",
        conversation::format_token_count(conversation_stats.completion_tokens),
        false));
    if (conversation_stats.untracked_replies > 0) {
        totals_card.child(build_stat_row(
            "Untracked replies", std::to_string(conversation_stats.untracked_replies), false));
    }
    panel_body.child(totals_card);

    panel_body.child(text("By model")
                         .text_size(12.0f)
                         .font_weight(FontWeight::SemiBold)
                         .text_color(to_bamboo_color(palette.text_3))
                         .text_selectable(false));

    if (conversation_stats.models.empty()) {
        panel_body.child(text("No model calls recorded.")
                             .text_size(12.5f)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_selectable(false));
    } else {
        for (const auto& model_stat : conversation_stats.models) {
            Element model_card = div()
                                     .flex_col()
                                     .gap(6.0f)
                                     .p(10.0f)
                                     .rounded(metrics::kRadiusMd)
                                     .border(1.0f, to_bamboo_color(palette.border_soft))
                                     .bg(to_bamboo_color(palette.elevated));

            const std::string model_title = model_stat.model.value_or("Unknown model");
            const std::string provider_subtitle = model_stat.provider.value_or("");
            model_card.child(text(model_title)
                                 .text_size(13.0f)
                                 .font_weight(FontWeight::SemiBold)
                                 .text_color(to_bamboo_color(palette.text))
                                 .ellipsis());
            if (!provider_subtitle.empty()) {
                model_card.child(
                    text(provider_subtitle + " · " + std::to_string(model_stat.calls) +
                         (model_stat.calls == 1 ? " call" : " calls"))
                        .text_size(11.5f)
                        .text_color(to_bamboo_color(palette.text_3))
                        .text_selectable(false));
            }
            model_card.child(build_stat_row(
                "Total", conversation::format_token_count(model_stat.total_tokens), false));
            model_card.child(build_stat_row(
                "In / Out",
                conversation::format_token_count(model_stat.prompt_tokens) + " / " +
                    conversation::format_token_count(model_stat.completion_tokens),
                false));
            panel_body.child(model_card);
        }
    }

    if (!conversation_stats.tools.empty()) {
        panel_body.child(text("Tool usage")
                             .text_size(12.0f)
                             .font_weight(FontWeight::SemiBold)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_selectable(false));
        Element tools_card = div()
                                 .flex_col()
                                 .gap(6.0f)
                                 .p(10.0f)
                                 .rounded(metrics::kRadiusMd)
                                 .border(1.0f, to_bamboo_color(palette.border_soft))
                                 .bg(to_bamboo_color(palette.elevated));
        for (const auto& [tool_name, invocation_count] : conversation_stats.tools) {
            tools_card.child(build_stat_row(tool_name, std::to_string(invocation_count), false));
        }
        panel_body.child(tools_card);
    }

    panel.child(panel_body);
    return panel;
}

bamboo::Element ChatView::render_header_strip(
    bamboo::Ui& ui, const ViewModel& view_model, bool confirming_clear) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .min_h(px(kChatLayoutConfig.header_min_height))
                         .px(kChatLayoutConfig.header_padding_x)
                         .py(kChatLayoutConfig.header_padding_y)
                         .gap(kChatLayoutConfig.header_gap)
                         .shrink(0.0f)
                         .bg(to_bamboo_color(palette.elevated));

    Element title_group = div().flex().items_center().gap(10.0f).grow(1.0f).basis(px(0.0f));
    title_group.child(text(view_model.has_project ? view_model.project_title : "Chat")
                          .text_size(15.0f)
                          .font_weight(FontWeight::SemiBold)
                          .text_color(to_bamboo_color(palette.text))
                          .ellipsis()
                          .text_selectable(false));
    if (view_model.chat_streaming) {
        Element replying_badge = div()
                                     .flex()
                                     .items_center()
                                     .gap(5.0f)
                                     .px(8.0f)
                                     .py(2.0f)
                                     .rounded_full()
                                     .bg(to_bamboo_color(palette.active))
                                     .shrink(0.0f);
        replying_badge.child(div()
                                 .size(px(6.0f), px(6.0f))
                                 .rounded_full()
                                 .bg(to_bamboo_color(palette.status_running)));
        replying_badge.child(text("Replying")
                                 .text_size(11.0f)
                                 .font_weight(FontWeight::Medium)
                                 .text_color(to_bamboo_color(palette.status_running))
                                 .text_selectable(false));
        title_group.child(replying_badge);
    }
    header.child(title_group);

    Element header_controls = div().flex().items_center().gap(8.0f).shrink(0.0f);

    if (!view_model.model_choices.empty()) {
        const std::size_t active_index = view_model.active_model_index.value_or(0);
        const std::string active_label = view_model.model_choices[active_index].display_label;

        select::SelectProps select_props;
        select_props.name = "cowriter_chat_model_select";
        select_props.value = active_label;
        select_props.placeholder = "Select model";
        select_props.width = kChatLayoutConfig.model_select_width;
        select_props.height = kChatLayoutConfig.model_select_height;
        select_props.radius = metrics::kRadiusControl;
        select_props.border_width = 1.0f;
        select_props.border_color = format_hex_color(palette.border);
        select_props.background = format_hex_color(palette.bg);
        select_props.text_color = format_hex_color(palette.text);
        select_props.placeholder_color = format_hex_color(palette.text_3);
        select_props.text_size = 12.5f;
        select_props.weight = "medium";
        select_props.padding_x = 10.0f;
        select_props.selected_background = format_hex_color(palette.active);
        select_props.menu.min_width = kChatLayoutConfig.model_select_menu_min_width;
        select_props.menu.background = format_hex_color(palette.dialog);
        select_props.menu.border_color = format_hex_color(palette.dialog_border);
        select_props.menu.item_text_color = format_hex_color(palette.text);
        select_props.menu.item_hover_background = format_hex_color(palette.hover);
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
        header_controls.child(select::build(ui, select_props));

        if (view_model.model_choices.size() > 1) {
            const std::size_t next_model_index =
                (active_index + 1) % view_model.model_choices.size();
            const auto& next_model_choice = view_model.model_choices[next_model_index];
            Element cycle_model_button = build_compact_button(
                "Next", palette, false, false, false, view_model.chat_streaming);
            if (!view_model.chat_streaming) {
                cycle_model_button.on_click(
                    [&state_reference, &ui, connection_id = next_model_choice.connection_id,
                     model_id = next_model_choice.model_id]() {
                        {
                            std::lock_guard<std::mutex> lock(state_reference.mu);
                            state_reference.selected_connection_id = connection_id;
                            state_reference.selected_model_id = model_id;
                            persist_selected_model_locked(state_reference);
                        }
                        ui.request_repaint();
                    });
            }
            header_controls.child(cycle_model_button);
        }
    } else {
        Element connect_model_button =
            build_compact_button("Connect Model", palette, false, false, false, false);
        connect_model_button.on_click([&state_reference, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state_reference.mu);
                state_reference.settings_open = true;
            }
            ui.request_repaint();
        });
        header_controls.child(connect_model_button);
    }

    Element stats_toggle_button = build_compact_button(
        "Stats", palette, false, false, view_model.show_chat_stats, !view_model.has_project);
    if (view_model.has_project) {
        const std::string target_project_id = view_model.project_id;
        const bool has_cached_stats = view_model.project_stats.has_value();
        const bool next_show_stats = !view_model.show_chat_stats;
        stats_toggle_button.on_click(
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
    }
    header_controls.child(stats_toggle_button);

    const bool can_clear_chat = view_model.has_project && !view_model.chat_streaming &&
                                !view_model.conversation_items.empty();
    if (confirming_clear && can_clear_chat) {
        const std::string target_project_id = view_model.project_id;
        Element confirm_clear_button =
            build_compact_button("Confirm Clear", palette, false, true, false, false);
        confirm_clear_button.on_click([&ui, &state_reference, target_project_id]() {
            ChatView(state_reference).dispatch_clear_conversation(ui, target_project_id);
        });
        Element cancel_clear_button =
            build_compact_button("Cancel", palette, false, false, false, false);
        cancel_clear_button.on_click([&ui]() {
            ui.state().set_bool(kChatLayoutConfig.confirm_clear_state_key, false);
            ui.request_repaint();
        });
        header_controls.child(confirm_clear_button);
        header_controls.child(cancel_clear_button);
    } else {
        Element clear_chat_button =
            build_compact_button("Clear Chat", palette, false, false, false, !can_clear_chat);
        if (can_clear_chat) {
            clear_chat_button.on_click([&ui]() {
                ui.state().set_bool(kChatLayoutConfig.confirm_clear_state_key, true);
                ui.request_repaint();
            });
        }
        header_controls.child(clear_chat_button);
    }

    header.child(header_controls);
    return header;
}

bamboo::Element ChatView::render_error_banner(bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

    Element error_banner = div()
                               .flex()
                               .items_center()
                               .justify_between()
                               .gap(12.0f)
                               .full_width()
                               .px(18.0f)
                               .py(10.0f)
                               .shrink(0.0f)
                               .bg(to_bamboo_color(palette.danger_surface))
                               .border(1.0f, to_bamboo_color(palette.danger_border));
    error_banner.child(text(*view_model.error_message)
                           .text_size(13.0f)
                           .text_color(to_bamboo_color(palette.danger))
                           .text_wrap(TextWrap::Wrap)
                           .grow(1.0f));
    Element dismiss_button = build_compact_button("Dismiss", palette, false, true, false, false);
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
    return error_banner;
}

bamboo::Element ChatView::render_timeline(bamboo::Ui& ui, const ViewModel& view_model) const {
    using namespace bamboo;
    const Palette& palette = view_model.palette;
    AppState& state_reference = app_state_;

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

    Element timeline_content = div()
                                   .flex_col()
                                   .full_width()
                                   .max_w(px(kChatLayoutConfig.timeline_max_width))
                                   .margin_auto_x()
                                   .px(kChatLayoutConfig.timeline_padding)
                                   .py(kChatLayoutConfig.timeline_padding)
                                   .gap(kChatLayoutConfig.timeline_gap);

    if (!view_model.has_project) {
        Element empty_state = div()
                                  .flex_col()
                                  .items_center()
                                  .justify_center()
                                  .full_width()
                                  .py(kChatLayoutConfig.empty_state_padding_y)
                                  .gap(10.0f);
        empty_state.child(text("No project selected")
                              .text_size(18.0f)
                              .font_weight(FontWeight::SemiBold)
                              .text_color(to_bamboo_color(palette.text))
                              .text_selectable(false));
        empty_state.child(
            text("Choose a project from the sidebar or create a new one to begin chatting.")
                .text_size(13.5f)
                .text_color(to_bamboo_color(palette.text_3))
                .text_align(TextAlign::Center)
                .text_wrap(TextWrap::Wrap)
                .text_selectable(false));
        timeline_content.child(empty_state);
    } else if (view_model.conversation_items.empty() && !view_model.chat_streaming) {
        Element empty_state = div()
                                  .flex_col()
                                  .items_center()
                                  .justify_center()
                                  .full_width()
                                  .py(kChatLayoutConfig.empty_state_padding_y)
                                  .gap(10.0f);
        empty_state.child(text("Start a conversation")
                              .text_size(18.0f)
                              .font_weight(FontWeight::SemiBold)
                              .text_color(to_bamboo_color(palette.text))
                              .text_selectable(false));
        empty_state.child(text("Ask a question, draft a paragraph, or discuss your sources below.")
                              .text_size(13.5f)
                              .text_color(to_bamboo_color(palette.text_3))
                              .text_align(TextAlign::Center)
                              .text_wrap(TextWrap::Wrap)
                              .text_selectable(false));
        if (view_model.model_choices.empty()) {
            Element open_settings_button =
                build_compact_button("Open Provider Settings", palette, true, false, false, false);
            open_settings_button.on_click([&state_reference, &ui]() {
                {
                    std::lock_guard<std::mutex> lock(state_reference.mu);
                    state_reference.settings_open = true;
                }
                ui.request_repaint();
            });
            empty_state.child(div().pt(8.0f).child(open_settings_button));
        }
        timeline_content.child(empty_state);
    } else {
        const auto grouped_replies = build_grouped_replies(view_model.conversation_items);
        bool has_streaming_message = false;

        for (std::size_t reply_index = 0; reply_index < grouped_replies.size(); ++reply_index) {
            const auto& grouped_reply = grouped_replies[reply_index];
            const auto& message = grouped_reply.message;

            if (message.role == Role::User) {
                Element message_row = div().flex().justify_end().full_width();
                Element user_bubble = div()
                                          .max_w(px(kChatLayoutConfig.user_bubble_max_width))
                                          .px(16.0f)
                                          .py(10.0f)
                                          .rounded(kChatLayoutConfig.user_bubble_radius)
                                          .bg(to_bamboo_color(palette.active))
                                          .border(1.0f, to_bamboo_color(palette.border_soft));
                user_bubble.child(text(message.content)
                                      .text_size(14.5f)
                                      .leading(1.5f)
                                      .text_color(to_bamboo_color(palette.text))
                                      .text_wrap(TextWrap::Wrap)
                                      .text_selectable(true));
                message_row.child(user_bubble);
                timeline_content.child(message_row);
            } else {
                const bool is_streaming = (message.status == MessageStatus::Streaming);
                if (is_streaming) {
                    has_streaming_message = true;
                }

                Element assistant_turn = div().flex_col().full_width().gap(8.0f);

                if (!message.content.empty()) {
                    markdown::ViewProps markdown_props;
                    markdown_props.source = message.content;
                    markdown_props.key = "cowriter_chat_markdown_" +
                                         (message.id.empty() ? std::to_string(reply_index)
                                                             : message.id);
                    markdown_props.selectable = true;
                    markdown_props.streaming = is_streaming;
                    markdown_props.streaming_caret = markdown::StreamingCaretMode::Block;
                    markdown_props.streaming_color = to_bamboo_color(palette.accent);
                    markdown_props.scroll = false;
                    markdown_props.copy_button = true;
                    markdown_props.highlight = true;
                    markdown_props.typography.size = 15.0f;
                    markdown_props.typography.line_height = 1.62f;
                    markdown_props.typography.text = to_bamboo_color(palette.text);
                    markdown_props.typography.muted = to_bamboo_color(palette.text_3);
                    markdown_props.typography.heading = to_bamboo_color(palette.text);
                    markdown_props.typography.link = to_bamboo_color(palette.accent);
                    markdown_props.typography.border = to_bamboo_color(palette.border);
                    markdown_props.typography.code_bg = to_bamboo_color(palette.elevated);
                    markdown_props.typography.quote_bar = to_bamboo_color(palette.accent);
                    markdown_props.typography.table_header_bg = to_bamboo_color(palette.elevated);
                    assistant_turn.child(markdown::view(ui, markdown_props));
                } else if (is_streaming) {
                    assistant_turn.child(text("Drafting...")
                                             .text_size(13.5f)
                                             .text_color(to_bamboo_color(palette.text_3))
                                             .text_selectable(false));
                }

                if (message.status == MessageStatus::Stopped) {
                    assistant_turn.child(text("Response stopped")
                                             .text_size(12.0f)
                                             .text_color(to_bamboo_color(palette.text_3))
                                             .text_selectable(false));
                } else if (message.status == MessageStatus::Error) {
                    assistant_turn.child(text("Response interrupted by an error")
                                             .text_size(12.0f)
                                             .text_color(to_bamboo_color(palette.danger))
                                             .text_selectable(false));
                }

                if (!grouped_reply.sources.empty()) {
                    const std::string source_section_id =
                        message.id.empty() ? ("turn_" + std::to_string(reply_index)) : message.id;
                    assistant_turn.child(render_source_cards_section(
                        ui, source_section_id, grouped_reply.sources, palette));
                }

                timeline_content.child(assistant_turn);
            }
        }

        if (view_model.chat_streaming) {
            std::string status_phrase;
            if (view_model.active_tool_phrase.has_value() &&
                !view_model.active_tool_phrase->empty()) {
                status_phrase = *view_model.active_tool_phrase;
            } else if (!has_streaming_message) {
                status_phrase = "Thinking...";
            } else {
                status_phrase = "Streaming response...";
            }

            Element streaming_indicator = div()
                                              .flex()
                                              .items_center()
                                              .gap(8.0f)
                                              .px(12.0f)
                                              .py(8.0f)
                                              .rounded(metrics::kRadiusMd)
                                              .bg(to_bamboo_color(palette.elevated))
                                              .border(1.0f, to_bamboo_color(palette.border_soft));
            streaming_indicator.child(div()
                                          .size(px(8.0f), px(8.0f))
                                          .rounded_full()
                                          .bg(to_bamboo_color(palette.status_running)));
            streaming_indicator.child(text(status_phrase)
                                          .text_size(13.0f)
                                          .text_color(to_bamboo_color(palette.text_2))
                                          .text_selectable(false));
            timeline_content.child(streaming_indicator);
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
                         .py(kChatLayoutConfig.footer_padding_y)
                         .shrink(0.0f)
                         .bg(to_bamboo_color(palette.bg));

    Element composer_card = div()
                                .flex_col()
                                .full_width()
                                .max_w(px(kChatLayoutConfig.timeline_max_width))
                                .margin_auto_x()
                                .p(10.0f)
                                .gap(10.0f)
                                .rounded(metrics::kRadiusLg)
                                .border(1.0f, to_bamboo_color(palette.border))
                                .bg(to_bamboo_color(palette.elevated));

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
    composer_input_props.padding_x = 10.0f;
    composer_input_props.radius = metrics::kRadiusMd;
    composer_input_props.border_width = 1.0f;
    composer_input_props.border_color = format_hex_color(palette.border_soft);
    composer_input_props.background = format_hex_color(palette.field_bg);
    composer_input_props.text_color = format_hex_color(palette.text);
    composer_input_props.placeholder_color = format_hex_color(palette.text_3);
    composer_input_props.disabled = !view_model.has_project || view_model.chat_streaming;

    Element composer_input = multilineinput::build(composer_input_props);
    composer_input.full_width();
    composer_input.on_text_change([&state_reference, &ui](const std::string& draft_text) {
        {
            std::lock_guard<std::mutex> lock(state_reference.mu);
            state_reference.chat_draft = draft_text;
        }
        ui.request_repaint();
    });
    composer_card.child(composer_input);

    Element action_row = div().flex().items_center().justify_between().full_width().gap(10.0f);
    if (view_model.model_choices.empty()) {
        action_row.child(text("No AI provider connected — configure one in Settings.")
                             .text_size(12.0f)
                             .text_color(to_bamboo_color(palette.text_3))
                             .text_selectable(false));
    } else {
        const std::size_t active_index = view_model.active_model_index.value_or(0);
        action_row.child(text("Using " + view_model.model_choices[active_index].display_label)
                             .text_size(12.0f)
                             .text_color(to_bamboo_color(palette.text_3))
                             .ellipsis()
                             .text_selectable(false));
    }

    if (view_model.chat_streaming) {
        Element stop_button = build_compact_button("Stop", palette, false, true, false, false);
        stop_button.on_click(
            [&ui, &state_reference]() { ChatView(state_reference).dispatch_stop_streaming(ui); });
        action_row.child(stop_button);
    } else {
        const bool can_send = view_model.has_project &&
                              !trim_whitespace(view_model.chat_draft).empty() &&
                              !view_model.model_choices.empty();
        Element send_button = build_compact_button("Send", palette, true, false, false, !can_send);
        if (can_send) {
            send_button.on_click(
                [&ui, &state_reference]() { ChatView(state_reference).dispatch_send_message(ui); });
        }
        action_row.child(send_button);
    }

    composer_card.child(action_row);
    footer.child(composer_card);
    return footer;
}

bamboo::Element ChatView::render(bamboo::Ui& ui) {
    using namespace bamboo;

    const auto chat_controller = app_state_.chat_controller;
    const auto provider_controller = app_state_.provider_controller;

    // If connections exist in AppState (e.g. loaded by shell.cpp) but models haven't been loaded
    // yet, trigger a one-time background provider refresh through ProviderController.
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
        ui.state().set_bool(kChatLayoutConfig.confirm_clear_state_key, false);
    }
    const bool confirming_clear =
        ui.state().get_bool(kChatLayoutConfig.confirm_clear_state_key, false);

    Element root = div().flex().size_full().bg(to_bamboo_color(palette.bg));
    Element main_column = div().flex_col().grow(1.0f).basis(px(0.0f)).h(pct(100.0f));

    main_column.child(render_header_strip(ui, view_model, confirming_clear));
    main_column.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));

    if (view_model.error_message.has_value() && !view_model.error_message->empty()) {
        main_column.child(render_error_banner(ui, view_model));
    }

    main_column.child(render_timeline(ui, view_model));
    main_column.child(
        div().full_width().h(px(1.0f)).bg(to_bamboo_color(palette.border_soft)).shrink(0.0f));
    main_column.child(render_composer_footer(ui, view_model));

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
