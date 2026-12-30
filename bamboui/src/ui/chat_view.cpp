#include "ui/chat_view.hpp"

#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/markdown/MarkdownApi.hpp>
#include <bamboo/components/multilineinput/MultiLineInputApi.hpp>
#include <bamboo/components/select/SelectApi.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "core/conversation.hpp"
#include "core/prefs.hpp"
#include "core/providers.hpp"

namespace cowriter::ui {

namespace {

std::atomic<bool> g_chat_background_task_busy{false};
std::atomic<std::uint64_t> g_local_message_counter{0};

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

std::string current_iso_utc_timestamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t current_time = std::chrono::system_clock::to_time_t(now);
    std::tm utc_calendar_time{};
    gmtime_r(&current_time, &utc_calendar_time);
    std::ostringstream timestamp_stream;
    timestamp_stream << std::put_time(&utc_calendar_time, "%Y-%m-%dT%H:%M:%SZ");
    return timestamp_stream.str();
}

std::string friendly_provider_name(const std::string& provider_id,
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

struct ModelChoice {
    std::int64_t connection_id = 0;
    std::string provider_id;
    std::string model_id;
    std::string display_label;
};

std::vector<ModelChoice> collect_model_choices(
    const std::vector<ProviderConnection>& connections,
    const std::map<std::int64_t, std::vector<ProviderModel>>& models_by_connection,
    const std::vector<SupportedProvider>& supported_providers) {
    std::vector<ModelChoice> model_choices;
    for (const auto& connection : connections) {
        const auto models_entry = models_by_connection.find(connection.id);
        if (models_entry == models_by_connection.end()) continue;
        std::vector<ProviderModel> available_models =
            providers::filter_chat_models(models_entry->second);
        if (available_models.empty()) {
            available_models = models_entry->second;
        }
        const std::string provider_name =
            friendly_provider_name(connection.provider_id, supported_providers);
        for (const auto& model : available_models) {
            const std::string model_label = providers::format_model_label(model);
            model_choices.push_back(ModelChoice{
                .connection_id = connection.id,
                .provider_id = connection.provider_id,
                .model_id = model.id,
                .display_label = provider_name + " · " + (model_label.empty() ? model.id : model_label),
            });
        }
    }
    return model_choices;
}

std::optional<std::size_t> find_active_choice(
    const std::vector<ModelChoice>& model_choices,
    const std::optional<std::int64_t>& selected_connection_id,
    const std::optional<std::string>& selected_model_id) {
    if (model_choices.empty()) return std::nullopt;
    if (selected_connection_id.has_value() && selected_model_id.has_value()) {
        for (std::size_t choice_index = 0; choice_index < model_choices.size(); ++choice_index) {
            if (model_choices[choice_index].connection_id == *selected_connection_id &&
                model_choices[choice_index].model_id == *selected_model_id) {
                return choice_index;
            }
        }
    }
    if (selected_connection_id.has_value()) {
        for (std::size_t choice_index = 0; choice_index < model_choices.size(); ++choice_index) {
            if (model_choices[choice_index].connection_id == *selected_connection_id) {
                return choice_index;
            }
        }
    }
    return 0;
}

void persist_selected_model(const AppState& state_locked) {
    DesktopPrefs preferences = load_prefs();
    preferences.appearance = state_locked.dark_mode ? "dark" : "light";
    preferences.sidebar_collapsed = state_locked.sidebar_collapsed;
    preferences.last_project_id = state_locked.selected_project_id;
    preferences.last_connection_id = state_locked.selected_connection_id;
    preferences.last_model_id = state_locked.selected_model_id;
    save_prefs(preferences);
}

void arm_chat_poll(bamboo::Ui& ui) {
    constexpr const char* kPollArmedKey = "cowriter.chat.poll_armed";
    if (ui.state().get_bool(kPollArmedKey, false)) {
        return;
    }
    ui.state().set_bool(kPollArmedKey, true);
    ui.schedule_after(0.05f, [&ui]() {
        ui.state().set_bool("cowriter.chat.poll_armed", false);
        ui.request_repaint();
    });
}

void spawn_fetch_stats(AppState& state, std::string project_id) {
    std::shared_ptr<CowriterApi> api_client;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        api_client = state.api;
    }
    if (!api_client || project_id.empty()) return;

    g_chat_background_task_busy.store(true);
    std::thread([&state, api_client = std::move(api_client),
                 project_id = std::move(project_id)]() {
        const auto stats_result = api_client->get_conversation_stats(project_id);
        {
            std::lock_guard<std::mutex> lock(state.mu);
            if (stats_result.ok()) {
                state.stats_by_project[project_id] = *stats_result.value;
            }
        }
        g_chat_background_task_busy.store(false);
    }).detach();
}

void apply_usage_locked(ConversationStats& stats, const ModelUsage& usage) {
    const std::uint64_t prompt_tokens = usage.prompt_tokens.value_or(0);
    const std::uint64_t completion_tokens = usage.completion_tokens.value_or(0);
    const std::uint64_t total_tokens = prompt_tokens + completion_tokens;
    stats.prompt_tokens += prompt_tokens;
    stats.completion_tokens += completion_tokens;
    stats.total_tokens += total_tokens;

    for (auto& model_stat : stats.models) {
        if (model_stat.provider == usage.provider && model_stat.model == usage.model) {
            model_stat.calls += 1;
            model_stat.prompt_tokens += prompt_tokens;
            model_stat.completion_tokens += completion_tokens;
            model_stat.total_tokens += total_tokens;
            return;
        }
    }
    ModelStats new_model_stat;
    new_model_stat.provider = usage.provider;
    new_model_stat.model = usage.model;
    new_model_stat.calls = 1;
    new_model_stat.prompt_tokens = prompt_tokens;
    new_model_stat.completion_tokens = completion_tokens;
    new_model_stat.total_tokens = total_tokens;
    stats.models.push_back(std::move(new_model_stat));
}

Message* find_mutable_message(std::vector<ConversationItem>& conversation_items,
                              const std::string& message_id) {
    for (auto& conversation_item : conversation_items) {
        if (std::holds_alternative<Message>(conversation_item)) {
            auto& message = std::get<Message>(conversation_item);
            if (message.id == message_id) return &message;
        }
    }
    return nullptr;
}

void mark_streaming_messages_locked(Project* project, MessageStatus target_status) {
    if (!project) return;
    for (auto& conversation_item : project->conversation_items) {
        if (std::holds_alternative<Message>(conversation_item)) {
            auto& message = std::get<Message>(conversation_item);
            if (message.status == MessageStatus::Streaming) {
                message.status = target_status;
            }
        }
    }
}

void apply_stream_event_locked(AppState& state,
                               const std::string& project_id,
                               const ChatStreamEvent& stream_event) {
    Project* target_project = nullptr;
    for (auto& candidate_project : state.projects) {
        if (candidate_project.id == project_id) {
            target_project = &candidate_project;
            break;
        }
    }

    if (const auto* start_event = std::get_if<AssistantStartEvent>(&stream_event)) {
        state.active_tool_phrase = std::nullopt;
        if (target_project &&
            !find_mutable_message(target_project->conversation_items, start_event->message_id)) {
            Message assistant_message;
            assistant_message.id = start_event->message_id;
            assistant_message.role = Role::Assistant;
            assistant_message.content.clear();
            assistant_message.created_at = start_event->created_at.empty()
                                               ? current_iso_utc_timestamp()
                                               : start_event->created_at;
            assistant_message.status = MessageStatus::Streaming;
            target_project->conversation_items.push_back(std::move(assistant_message));
            target_project->updated_at = current_iso_utc_timestamp();
        }
    } else if (const auto* delta_event = std::get_if<AssistantDeltaEvent>(&stream_event)) {
        state.active_tool_phrase = std::nullopt;
        if (target_project) {
            Message* existing_message =
                find_mutable_message(target_project->conversation_items, delta_event->message_id);
            if (!existing_message) {
                Message assistant_message;
                assistant_message.id = delta_event->message_id;
                assistant_message.role = Role::Assistant;
                assistant_message.content = delta_event->content;
                assistant_message.created_at = current_iso_utc_timestamp();
                assistant_message.status = MessageStatus::Streaming;
                target_project->conversation_items.push_back(std::move(assistant_message));
            } else {
                existing_message->content += delta_event->content;
            }
            target_project->updated_at = current_iso_utc_timestamp();
        }
    } else if (const auto* end_event = std::get_if<AssistantEndEvent>(&stream_event)) {
        if (target_project) {
            if (Message* existing_message =
                    find_mutable_message(target_project->conversation_items, end_event->message_id)) {
                existing_message->status = MessageStatus::Complete;
            }
            target_project->updated_at = current_iso_utc_timestamp();
        }
    } else if (const auto* tool_event = std::get_if<ToolCallEvent>(&stream_event)) {
        const ToolCall& tool_call = tool_event->tool_call;
        if (tool_call.status == ToolCallStatus::Pending ||
            tool_call.status == ToolCallStatus::Running) {
            const std::string activity_phrase = conversation::tool_activity_phrase(tool_call);
            state.active_tool_phrase =
                activity_phrase.empty() ? tool_call.tool_name : activity_phrase;
        }
        if (target_project) {
            bool replaced_existing = false;
            for (auto& conversation_item : target_project->conversation_items) {
                if (std::holds_alternative<ToolCall>(conversation_item) &&
                    std::get<ToolCall>(conversation_item).id == tool_call.id) {
                    conversation_item = tool_call;
                    replaced_existing = true;
                    break;
                }
            }
            if (!replaced_existing) {
                target_project->conversation_items.push_back(tool_call);
            }
            if (tool_call.tool_name == "update_project_settings" &&
                tool_call.status == ToolCallStatus::Completed && tool_call.output.is_object()) {
                if (tool_call.output.contains("name") && tool_call.output["name"].is_string()) {
                    target_project->title = tool_call.output["name"].get<std::string>();
                }
                if (tool_call.output.contains("description") &&
                    tool_call.output["description"].is_string()) {
                    target_project->writing_context =
                        tool_call.output["description"].get<std::string>();
                }
            }
            target_project->updated_at = current_iso_utc_timestamp();
        }
    } else if (const auto* usage_event = std::get_if<UsageEvent>(&stream_event)) {
        apply_usage_locked(state.stats_by_project[project_id], usage_event->usage);
    } else if (const auto* error_event = std::get_if<StreamErrorEvent>(&stream_event)) {
        state.last_error = error_event->error;
        mark_streaming_messages_locked(target_project, MessageStatus::Error);
    } else if (std::holds_alternative<StreamDoneEvent>(stream_event)) {
        mark_streaming_messages_locked(target_project, MessageStatus::Complete);
        state.active_tool_phrase = std::nullopt;
    }
}

void start_send_message(bamboo::Ui& ui, AppState& state) {
    ChatRequest chat_request;
    std::shared_ptr<CowriterApi> api_client;
    std::string project_id;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.chat_streaming) return;
        const std::string trimmed_message = trim_whitespace(state.chat_draft);
        if (trimmed_message.empty()) return;

        Project* active_project = state.selected_project_mut_locked();
        if (!active_project) return;

        const auto model_choices = collect_model_choices(
            state.connections, state.models_by_connection, state.supported_providers);
        const auto active_choice_index =
            find_active_choice(model_choices, state.selected_connection_id, state.selected_model_id);
        if (!active_choice_index.has_value()) {
            state.last_error =
                "Connect a provider and select a model in Settings before sending a message.";
            ui.request_repaint();
            return;
        }
        const ModelChoice& selected_choice = model_choices[*active_choice_index];
        state.selected_connection_id = selected_choice.connection_id;
        state.selected_model_id = selected_choice.model_id;

        project_id = active_project->id;
        chat_request.project_id = active_project->id;
        chat_request.connection_id = selected_choice.connection_id;
        chat_request.provider = selected_choice.provider_id;
        chat_request.model = selected_choice.model_id;
        chat_request.message = trimmed_message;
        chat_request.project_title = active_project->title;
        chat_request.project_description = active_project->writing_context;
        for (const auto& conversation_item : active_project->conversation_items) {
            if (std::holds_alternative<Message>(conversation_item)) {
                const auto& history_message = std::get<Message>(conversation_item);
                if (!trim_whitespace(history_message.content).empty()) {
                    chat_request.history.push_back(
                        HistoryMessage{.role = history_message.role,
                                       .content = history_message.content});
                }
            }
        }

        const std::uint64_t local_message_number = ++g_local_message_counter;
        Message user_message;
        user_message.id = "message-local-" + std::to_string(local_message_number);
        user_message.role = Role::User;
        user_message.content = trimmed_message;
        user_message.created_at = current_iso_utc_timestamp();
        user_message.status = MessageStatus::Complete;
        active_project->conversation_items.push_back(std::move(user_message));
        active_project->updated_at = current_iso_utc_timestamp();

        state.chat_draft.clear();
        state.last_error = std::nullopt;
        state.chat_streaming = true;
        state.cancel_chat_stream.store(false);
        state.active_tool_phrase = std::nullopt;
        api_client = state.api;
    }

    const int next_compose_round = ui.state().get_int("cowriter.chat.compose_round", 0) + 1;
    ui.state().set_int("cowriter.chat.compose_round", next_compose_round);
    ui.state().set_bool("cowriter.chat.confirm_clear", false);
    ui.scroll_to_bottom("cowriter_chat_scroll");
    arm_chat_poll(ui);
    ui.request_repaint();

    if (!api_client) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.chat_streaming = false;
        state.last_error = "API client is not configured.";
        return;
    }

    std::thread([&state, api_client = std::move(api_client), chat_request = std::move(chat_request),
                 project_id = std::move(project_id)]() {
        const EmptyResult stream_result = api_client->stream_chat(
            chat_request,
            [&state, &project_id](const ChatStreamEvent& stream_event) {
                std::lock_guard<std::mutex> lock(state.mu);
                apply_stream_event_locked(state, project_id, stream_event);
            },
            &state.cancel_chat_stream);

        {
            std::lock_guard<std::mutex> lock(state.mu);
            Project* target_project = nullptr;
            for (auto& candidate_project : state.projects) {
                if (candidate_project.id == project_id) {
                    target_project = &candidate_project;
                    break;
                }
            }
            if (state.cancel_chat_stream.load()) {
                mark_streaming_messages_locked(target_project, MessageStatus::Stopped);
            } else if (!stream_result.ok()) {
                mark_streaming_messages_locked(target_project, MessageStatus::Error);
                if (stream_result.error.has_value()) {
                    state.last_error = stream_result.error->message;
                }
            } else {
                mark_streaming_messages_locked(target_project, MessageStatus::Complete);
            }
            state.chat_streaming = false;
            state.active_tool_phrase = std::nullopt;
            g_chat_background_task_busy.store(true);
        }

        const auto stats_result = api_client->get_conversation_stats(project_id);
        if (stats_result.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.stats_by_project[project_id] = *stats_result.value;
        }
        g_chat_background_task_busy.store(false);
    }).detach();
}

void start_clear_conversation(bamboo::Ui& ui, AppState& state, std::string project_id) {
    std::shared_ptr<CowriterApi> api_client;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.chat_streaming) return;
        api_client = state.api;
    }
    if (!api_client || project_id.empty()) return;

    ui.state().set_bool("cowriter.chat.confirm_clear", false);
    g_chat_background_task_busy.store(true);
    arm_chat_poll(ui);
    ui.request_repaint();

    std::thread([&state, api_client = std::move(api_client),
                 project_id = std::move(project_id)]() {
        const EmptyResult delete_result = api_client->delete_conversation(project_id);
        {
            std::lock_guard<std::mutex> lock(state.mu);
            if (delete_result.ok()) {
                state.last_error = std::nullopt;
                for (auto& candidate_project : state.projects) {
                    if (candidate_project.id == project_id) {
                        candidate_project.conversation_items.clear();
                        break;
                    }
                }
                state.stats_by_project.erase(project_id);
            } else if (delete_result.error.has_value()) {
                state.last_error = delete_result.error->message;
            }
        }
        g_chat_background_task_busy.store(false);
    }).detach();
}

std::vector<conversation::GroupedReply> build_grouped_replies(
    const std::vector<ConversationItem>& conversation_items) {
    auto grouped_replies = conversation::group_conversation(conversation_items);
    if (!grouped_replies.empty() || conversation_items.empty()) {
        return grouped_replies;
    }
    // Defensive fallback if core domain stub returns empty while messages exist.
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

bamboo::Element build_compact_button(const std::string& label,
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
    button_props.height = 30.0f;
    button_props.padding_x = 12.0f;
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

bamboo::Element build_source_cards_section(bamboo::Ui& ui,
                                           const std::string& message_id,
                                           const std::vector<conversation::SourceCard>& source_cards,
                                           const Palette& palette) {
    using namespace bamboo;
    const std::string collapsed_state_key = "cowriter.chat.sources_collapsed." + message_id;
    const bool is_collapsed = ui.state().get_bool(collapsed_state_key, false);

    Element section_container = div()
                                    .flex_col()
                                    .full_width()
                                    .my(2.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .border(1.0f, to_color(palette.border_soft))
                                    .bg(to_color(palette.elevated));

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
                             .text_color(to_color(palette.text_3))
                             .text_selectable(false));
    header_summary.child(text("Sources")
                             .text_size(12.5f)
                             .font_weight(FontWeight::SemiBold)
                             .text_color(to_color(palette.text))
                             .text_selectable(false));
    header_summary.child(text(count_label)
                             .text_size(12.0f)
                             .text_color(to_color(palette.text_3))
                             .text_selectable(false));
    section_header.child(header_summary);

    section_header.child(text(is_collapsed ? "Show" : "Hide")
                             .text_size(11.5f)
                             .text_color(to_color(palette.accent))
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
                                              .border(1.0f, to_color(palette.border_soft))
                                              .bg(to_color(palette.bg));

            Element metadata_row = div().flex().items_center().gap(8.0f).wrap();
            if (!source_card.kind.empty()) {
                metadata_row.child(text(source_card.kind)
                                       .text_size(11.0f)
                                       .font_weight(FontWeight::SemiBold)
                                       .text_color(to_color(palette.accent))
                                       .text_selectable(false));
            }
            if (!source_card.filename.empty()) {
                metadata_row.child(text(source_card.filename)
                                       .text_size(12.0f)
                                       .font_weight(FontWeight::Medium)
                                       .text_color(to_color(palette.text))
                                       .ellipsis());
            }
            if (!source_card.pages.empty()) {
                metadata_row.child(text(source_card.pages)
                                       .text_size(11.5f)
                                       .text_color(to_color(palette.text_3))
                                       .text_selectable(false));
            }
            source_card_element.child(metadata_row);

            if (!source_card.excerpt.empty()) {
                source_card_element.child(text(source_card.excerpt)
                                              .text_size(13.0f)
                                              .leading(1.45f)
                                              .text_color(to_color(palette.text_2))
                                              .text_wrap(TextWrap::Wrap));
            }
            if (source_card.note.has_value() && !source_card.note->empty()) {
                source_card_element.child(text(*source_card.note)
                                              .text_size(12.0f)
                                              .text_color(to_color(palette.text_3))
                                              .text_wrap(TextWrap::Wrap));
            }
            cards_list.child(source_card_element);
        }
        section_container.child(cards_list);
    }

    return section_container;
}

bamboo::Element build_stats_panel(bamboo::Ui& ui,
                                  AppState& state,
                                  const std::string& project_id,
                                  const std::optional<ConversationStats>& conversation_stats,
                                  const Palette& palette) {
    using namespace bamboo;

    Element panel = div()
                        .flex_col()
                        .w(px(276.0f))
                        .h(pct(100.0f))
                        .shrink(0.0f)
                        .bg(to_color(palette.sidebar))
                        .border(1.0f, to_color(palette.border_soft));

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
                           .text_color(to_color(palette.text))
                           .text_selectable(false));

    Element refresh_button =
        build_compact_button("Refresh", palette, false, false, false, project_id.empty());
    if (!project_id.empty()) {
        refresh_button.on_click([&ui, &state, project_id]() {
            spawn_fetch_stats(state, project_id);
            arm_chat_poll(ui);
            ui.request_repaint();
        });
    }
    panel_header.child(refresh_button);
    panel.child(panel_header);
    panel.child(div().full_width().h(px(1.0f)).bg(to_color(palette.border_soft)).shrink(0.0f));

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
                             .scroll_key("cowriter_chat_stats_scroll");

    if (!conversation_stats.has_value()) {
        panel_body.child(text("No usage statistics loaded for this project yet.")
                             .text_size(12.5f)
                             .leading(1.45f)
                             .text_color(to_color(palette.text_3))
                             .text_wrap(TextWrap::Wrap));
        panel.child(panel_body);
        return panel;
    }

    auto build_stat_row = [&palette](const std::string& label,
                                     const std::string& formatted_value,
                                     bool emphasize) {
        Element stat_row_element = div().flex().items_center().justify_between().full_width();
        stat_row_element.child(text(label)
                                   .text_size(12.5f)
                                   .text_color(to_color(emphasize ? palette.text : palette.text_2))
                                   .font_weight(emphasize ? FontWeight::SemiBold : FontWeight::Regular)
                                   .text_selectable(false));
        stat_row_element.child(text(formatted_value)
                                   .text_size(emphasize ? 14.0f : 12.5f)
                                   .font_weight(emphasize ? FontWeight::SemiBold : FontWeight::Medium)
                                   .text_color(to_color(emphasize ? palette.accent : palette.text)));
        return stat_row_element;
    };

    Element totals_card = div()
                              .flex_col()
                              .gap(8.0f)
                              .p(12.0f)
                              .rounded(metrics::kRadiusMd)
                              .border(1.0f, to_color(palette.border_soft))
                              .bg(to_color(palette.elevated));
    totals_card.child(build_stat_row(
        "Total tokens", conversation::format_token_count(conversation_stats->total_tokens), true));
    totals_card.child(div().full_width().h(px(1.0f)).bg(to_color(palette.border_soft)));
    totals_card.child(build_stat_row(
        "Prompt", conversation::format_token_count(conversation_stats->prompt_tokens), false));
    totals_card.child(build_stat_row(
        "Completion", conversation::format_token_count(conversation_stats->completion_tokens), false));
    if (conversation_stats->untracked_replies > 0) {
        totals_card.child(build_stat_row(
            "Untracked replies", std::to_string(conversation_stats->untracked_replies), false));
    }
    panel_body.child(totals_card);

    panel_body.child(text("By model")
                         .text_size(12.0f)
                         .font_weight(FontWeight::SemiBold)
                         .text_color(to_color(palette.text_3))
                         .text_selectable(false));

    if (conversation_stats->models.empty()) {
        panel_body.child(text("No model calls recorded.")
                             .text_size(12.5f)
                             .text_color(to_color(palette.text_3))
                             .text_selectable(false));
    } else {
        for (const auto& model_stat : conversation_stats->models) {
            Element model_card = div()
                                     .flex_col()
                                     .gap(6.0f)
                                     .p(10.0f)
                                     .rounded(metrics::kRadiusMd)
                                     .border(1.0f, to_color(palette.border_soft))
                                     .bg(to_color(palette.elevated));

            const std::string model_title = model_stat.model.value_or("Unknown model");
            const std::string provider_subtitle = model_stat.provider.value_or("");
            model_card.child(text(model_title)
                                 .text_size(13.0f)
                                 .font_weight(FontWeight::SemiBold)
                                 .text_color(to_color(palette.text))
                                 .ellipsis());
            if (!provider_subtitle.empty()) {
                model_card.child(text(provider_subtitle + " · " + std::to_string(model_stat.calls) +
                                      (model_stat.calls == 1 ? " call" : " calls"))
                                     .text_size(11.5f)
                                     .text_color(to_color(palette.text_3))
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

    if (!conversation_stats->tools.empty()) {
        panel_body.child(text("Tool usage")
                             .text_size(12.0f)
                             .font_weight(FontWeight::SemiBold)
                             .text_color(to_color(palette.text_3))
                             .text_selectable(false));
        Element tools_card = div()
                                 .flex_col()
                                 .gap(6.0f)
                                 .p(10.0f)
                                 .rounded(metrics::kRadiusMd)
                                 .border(1.0f, to_color(palette.border_soft))
                                 .bg(to_color(palette.elevated));
        for (const auto& [tool_name, invocation_count] : conversation_stats->tools) {
            tools_card.child(build_stat_row(tool_name, std::to_string(invocation_count), false));
        }
        panel_body.child(tools_card);
    }

    panel.child(panel_body);
    return panel;
}

}  // namespace

bamboo::Element build_chat_view(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    Palette palette;
    bool has_project = false;
    std::string project_id;
    std::string project_title;
    std::vector<ConversationItem> conversation_items;
    std::optional<ConversationStats> project_stats;
    std::vector<ModelChoice> model_choices;
    std::optional<std::size_t> active_model_index;
    std::string chat_draft;
    bool chat_streaming = false;
    bool show_chat_stats = false;
    std::optional<std::string> active_tool_phrase;
    std::optional<std::string> last_error;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        palette = state.palette();
        chat_draft = state.chat_draft;
        chat_streaming = state.chat_streaming;
        show_chat_stats = state.show_chat_stats;
        active_tool_phrase = state.active_tool_phrase;
        last_error = state.last_error;

        if (const Project* selected_project = state.selected_project_locked()) {
            has_project = true;
            project_id = selected_project->id;
            project_title =
                selected_project->title.empty() ? "Untitled project" : selected_project->title;
            conversation_items = selected_project->conversation_items;
            const auto stats_entry = state.stats_by_project.find(selected_project->id);
            if (stats_entry != state.stats_by_project.end()) {
                project_stats = stats_entry->second;
            }
        }
        model_choices = collect_model_choices(
            state.connections, state.models_by_connection, state.supported_providers);
        active_model_index = find_active_choice(
            model_choices, state.selected_connection_id, state.selected_model_id);
    }

    if (chat_streaming || g_chat_background_task_busy.load()) {
        arm_chat_poll(ui);
    }

    const std::string last_confirmed_project_id =
        ui.state().get_string("cowriter.chat.confirm_project_id", "");
    if (last_confirmed_project_id != project_id) {
        ui.state().set_string("cowriter.chat.confirm_project_id", project_id);
        ui.state().set_bool("cowriter.chat.confirm_clear", false);
    }
    const bool confirming_clear = ui.state().get_bool("cowriter.chat.confirm_clear", false);

    Element root = div().flex().size_full().bg(to_color(palette.bg));
    Element main_column = div().flex_col().grow(1.0f).basis(px(0.0f)).h(pct(100.0f));

    // ── Header strip ────────────────────────────────────────────────────────
    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .full_width()
                         .min_h(px(50.0f))
                         .px(18.0f)
                         .py(8.0f)
                         .gap(12.0f)
                         .shrink(0.0f)
                         .bg(to_color(palette.elevated));

    Element title_group = div().flex().items_center().gap(10.0f).grow(1.0f).basis(px(0.0f));
    title_group.child(text(has_project ? project_title : "Chat")
                          .text_size(15.0f)
                          .font_weight(FontWeight::SemiBold)
                          .text_color(to_color(palette.text))
                          .ellipsis()
                          .text_selectable(false));
    if (chat_streaming) {
        Element replying_badge = div()
                                     .flex()
                                     .items_center()
                                     .gap(5.0f)
                                     .px(8.0f)
                                     .py(2.0f)
                                     .rounded_full()
                                     .bg(to_color(palette.active))
                                     .shrink(0.0f);
        replying_badge.child(
            div().size(px(6.0f), px(6.0f)).rounded_full().bg(to_color(palette.status_running)));
        replying_badge.child(text("Replying")
                                 .text_size(11.0f)
                                 .font_weight(FontWeight::Medium)
                                 .text_color(to_color(palette.status_running))
                                 .text_selectable(false));
        title_group.child(replying_badge);
    }
    header.child(title_group);

    Element header_controls = div().flex().items_center().gap(8.0f).shrink(0.0f);

    if (!model_choices.empty()) {
        const std::size_t active_index = active_model_index.value_or(0);
        const std::string active_label = model_choices[active_index].display_label;

        select::SelectProps select_props;
        select_props.name = "cowriter_chat_model_select";
        select_props.value = active_label;
        select_props.placeholder = "Select model";
        select_props.width = 220.0f;
        select_props.height = 30.0f;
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
        select_props.menu.min_width = 240.0f;
        select_props.menu.background = format_hex_color(palette.dialog);
        select_props.menu.border_color = format_hex_color(palette.dialog_border);
        select_props.menu.item_text_color = format_hex_color(palette.text);
        select_props.menu.item_hover_background = format_hex_color(palette.hover);
        select_props.menu.item_text_size = 12.5f;
        select_props.menu.item_height = 30.0f;

        const std::size_t max_menu_items = std::min<std::size_t>(model_choices.size(), 24);
        for (std::size_t choice_index = 0; choice_index < max_menu_items; ++choice_index) {
            const auto& model_choice = model_choices[choice_index];
            menu::MenuItem menu_item;
            menu_item.label = model_choice.display_label;
            menu_item.value = model_choice.display_label;
            menu_item.on_select = [&state, &ui, connection_id = model_choice.connection_id,
                                   model_id = model_choice.model_id]() {
                {
                    std::lock_guard<std::mutex> lock(state.mu);
                    state.selected_connection_id = connection_id;
                    state.selected_model_id = model_id;
                    persist_selected_model(state);
                }
                ui.request_repaint();
            };
            select_props.menu.items.push_back(std::move(menu_item));
        }
        header_controls.child(select::build(ui, select_props));

        if (model_choices.size() > 1) {
            const std::size_t next_model_index = (active_index + 1) % model_choices.size();
            const auto& next_model_choice = model_choices[next_model_index];
            Element cycle_model_button =
                build_compact_button("Next", palette, false, false, false, chat_streaming);
            if (!chat_streaming) {
                cycle_model_button.on_click([&state, &ui,
                                             connection_id = next_model_choice.connection_id,
                                             model_id = next_model_choice.model_id]() {
                    {
                        std::lock_guard<std::mutex> lock(state.mu);
                        state.selected_connection_id = connection_id;
                        state.selected_model_id = model_id;
                        persist_selected_model(state);
                    }
                    ui.request_repaint();
                });
            }
            header_controls.child(cycle_model_button);
        }
    } else {
        Element connect_model_button =
            build_compact_button("Connect Model", palette, false, false, false, false);
        connect_model_button.on_click([&state, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.settings_open = true;
            }
            ui.request_repaint();
        });
        header_controls.child(connect_model_button);
    }

    Element stats_toggle_button =
        build_compact_button("Stats", palette, false, false, show_chat_stats, !has_project);
    if (has_project) {
        stats_toggle_button.on_click(
            [&state, &ui, project_id, has_cached_stats = project_stats.has_value()]() {
                bool stats_opened = false;
                {
                    std::lock_guard<std::mutex> lock(state.mu);
                    state.show_chat_stats = !state.show_chat_stats;
                    stats_opened = state.show_chat_stats;
                }
                if (stats_opened && !has_cached_stats) {
                    spawn_fetch_stats(state, project_id);
                    arm_chat_poll(ui);
                }
                ui.request_repaint();
            });
    }
    header_controls.child(stats_toggle_button);

    const bool can_clear_chat = has_project && !chat_streaming && !conversation_items.empty();
    if (confirming_clear && can_clear_chat) {
        Element confirm_clear_button =
            build_compact_button("Confirm Clear", palette, false, true, false, false);
        confirm_clear_button.on_click(
            [&ui, &state, project_id]() { start_clear_conversation(ui, state, project_id); });
        Element cancel_clear_button =
            build_compact_button("Cancel", palette, false, false, false, false);
        cancel_clear_button.on_click([&ui]() {
            ui.state().set_bool("cowriter.chat.confirm_clear", false);
            ui.request_repaint();
        });
        header_controls.child(confirm_clear_button);
        header_controls.child(cancel_clear_button);
    } else {
        Element clear_chat_button =
            build_compact_button("Clear Chat", palette, false, false, false, !can_clear_chat);
        if (can_clear_chat) {
            clear_chat_button.on_click([&ui]() {
                ui.state().set_bool("cowriter.chat.confirm_clear", true);
                ui.request_repaint();
            });
        }
        header_controls.child(clear_chat_button);
    }

    header.child(header_controls);
    main_column.child(header);
    main_column.child(div().full_width().h(px(1.0f)).bg(to_color(palette.border_soft)).shrink(0.0f));

    // ── Error banner ────────────────────────────────────────────────────────
    if (last_error.has_value() && !last_error->empty()) {
        Element error_banner = div()
                                   .flex()
                                   .items_center()
                                   .justify_between()
                                   .gap(12.0f)
                                   .full_width()
                                   .px(18.0f)
                                   .py(10.0f)
                                   .shrink(0.0f)
                                   .bg(to_color(palette.danger_surface))
                                   .border(1.0f, to_color(palette.danger_border));
        error_banner.child(text(*last_error)
                               .text_size(13.0f)
                               .text_color(to_color(palette.danger))
                               .text_wrap(TextWrap::Wrap)
                               .grow(1.0f));
        Element dismiss_button =
            build_compact_button("Dismiss", palette, false, true, false, false);
        dismiss_button.on_click([&state, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.last_error = std::nullopt;
            }
            ui.request_repaint();
        });
        error_banner.child(dismiss_button);
        main_column.child(error_banner);
    }

    // ── Scrollable conversation timeline ────────────────────────────────────
    ScrollOptions timeline_scroll_options;
    timeline_scroll_options.enabled = true;
    timeline_scroll_options.axis = ScrollAxis::Vertical;
    timeline_scroll_options.mode = ScrollbarMode::Auto;
    timeline_scroll_options.auto_bottom = chat_streaming;

    Element timeline_viewport = div()
                                    .flex_col()
                                    .grow(1.0f)
                                    .basis(px(0.0f))
                                    .full_width()
                                    .scroll_enabled(true)
                                    .scroll_options(timeline_scroll_options)
                                    .scroll_key("cowriter_chat_scroll");

    Element timeline_content = div()
                                   .flex_col()
                                   .full_width()
                                   .max_w(px(780.0f))
                                   .margin_auto_x()
                                   .px(24.0f)
                                   .py(24.0f)
                                   .gap(18.0f);

    if (!has_project) {
        Element empty_state = div()
                                  .flex_col()
                                  .items_center()
                                  .justify_center()
                                  .full_width()
                                  .py(72.0f)
                                  .gap(10.0f);
        empty_state.child(text("No project selected")
                              .text_size(18.0f)
                              .font_weight(FontWeight::SemiBold)
                              .text_color(to_color(palette.text))
                              .text_selectable(false));
        empty_state.child(
            text("Choose a project from the sidebar or create a new one to begin chatting.")
                .text_size(13.5f)
                .text_color(to_color(palette.text_3))
                .text_align(TextAlign::Center)
                .text_wrap(TextWrap::Wrap)
                .text_selectable(false));
        timeline_content.child(empty_state);
    } else if (conversation_items.empty() && !chat_streaming) {
        Element empty_state = div()
                                  .flex_col()
                                  .items_center()
                                  .justify_center()
                                  .full_width()
                                  .py(72.0f)
                                  .gap(10.0f);
        empty_state.child(text("Start a conversation")
                              .text_size(18.0f)
                              .font_weight(FontWeight::SemiBold)
                              .text_color(to_color(palette.text))
                              .text_selectable(false));
        empty_state.child(text("Ask a question, draft a paragraph, or discuss your sources below.")
                              .text_size(13.5f)
                              .text_color(to_color(palette.text_3))
                              .text_align(TextAlign::Center)
                              .text_wrap(TextWrap::Wrap)
                              .text_selectable(false));
        if (model_choices.empty()) {
            Element open_settings_button =
                build_compact_button("Open Provider Settings", palette, true, false, false, false);
            open_settings_button.on_click([&state, &ui]() {
                {
                    std::lock_guard<std::mutex> lock(state.mu);
                    state.settings_open = true;
                }
                ui.request_repaint();
            });
            empty_state.child(div().pt(8.0f).child(open_settings_button));
        }
        timeline_content.child(empty_state);
    } else {
        const auto grouped_replies = build_grouped_replies(conversation_items);
        bool has_streaming_message = false;

        for (std::size_t reply_index = 0; reply_index < grouped_replies.size(); ++reply_index) {
            const auto& grouped_reply = grouped_replies[reply_index];
            const auto& message = grouped_reply.message;

            if (message.role == Role::User) {
                Element message_row = div().flex().justify_end().full_width();
                Element user_bubble = div()
                                          .max_w(px(560.0f))
                                          .px(16.0f)
                                          .py(10.0f)
                                          .rounded(18.0f)
                                          .bg(to_color(palette.active))
                                          .border(1.0f, to_color(palette.border_soft));
                user_bubble.child(text(message.content)
                                      .text_size(14.5f)
                                      .leading(1.5f)
                                      .text_color(to_color(palette.text))
                                      .text_wrap(TextWrap::Wrap)
                                      .text_selectable(true));
                message_row.child(user_bubble);
                timeline_content.child(message_row);
            } else {
                const bool is_streaming = (message.status == MessageStatus::Streaming);
                if (is_streaming) has_streaming_message = true;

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
                    markdown_props.streaming_color = to_color(palette.accent);
                    markdown_props.scroll = false;
                    markdown_props.copy_button = true;
                    markdown_props.highlight = true;
                    markdown_props.typography.size = 15.0f;
                    markdown_props.typography.line_height = 1.62f;
                    markdown_props.typography.text = to_color(palette.text);
                    markdown_props.typography.muted = to_color(palette.text_3);
                    markdown_props.typography.heading = to_color(palette.text);
                    markdown_props.typography.link = to_color(palette.accent);
                    markdown_props.typography.border = to_color(palette.border);
                    markdown_props.typography.code_bg = to_color(palette.elevated);
                    markdown_props.typography.quote_bar = to_color(palette.accent);
                    markdown_props.typography.table_header_bg = to_color(palette.elevated);
                    assistant_turn.child(markdown::view(ui, markdown_props));
                } else if (is_streaming) {
                    assistant_turn.child(text("Drafting...")
                                             .text_size(13.5f)
                                             .text_color(to_color(palette.text_3))
                                             .text_selectable(false));
                }

                if (message.status == MessageStatus::Stopped) {
                    assistant_turn.child(text("Response stopped")
                                             .text_size(12.0f)
                                             .text_color(to_color(palette.text_3))
                                             .text_selectable(false));
                } else if (message.status == MessageStatus::Error) {
                    assistant_turn.child(text("Response interrupted by an error")
                                             .text_size(12.0f)
                                             .text_color(to_color(palette.danger))
                                             .text_selectable(false));
                }

                if (!grouped_reply.sources.empty()) {
                    const std::string source_section_id =
                        message.id.empty() ? ("turn_" + std::to_string(reply_index)) : message.id;
                    assistant_turn.child(build_source_cards_section(
                        ui, source_section_id, grouped_reply.sources, palette));
                }

                timeline_content.child(assistant_turn);
            }
        }

        if (chat_streaming) {
            std::string status_phrase;
            if (active_tool_phrase.has_value() && !active_tool_phrase->empty()) {
                status_phrase = *active_tool_phrase;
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
                                              .bg(to_color(palette.elevated))
                                              .border(1.0f, to_color(palette.border_soft));
            streaming_indicator.child(
                div().size(px(8.0f), px(8.0f)).rounded_full().bg(to_color(palette.status_running)));
            streaming_indicator.child(text(status_phrase)
                                          .text_size(13.0f)
                                          .text_color(to_color(palette.text_2))
                                          .text_selectable(false));
            timeline_content.child(streaming_indicator);
        }
    }

    timeline_viewport.child(timeline_content);
    main_column.child(timeline_viewport);

    // ── Composer footer ─────────────────────────────────────────────────────
    main_column.child(div().full_width().h(px(1.0f)).bg(to_color(palette.border_soft)).shrink(0.0f));

    Element footer = div()
                         .flex_col()
                         .full_width()
                         .px(20.0f)
                         .py(12.0f)
                         .shrink(0.0f)
                         .bg(to_color(palette.bg));

    Element composer_card = div()
                                .flex_col()
                                .full_width()
                                .max_w(px(780.0f))
                                .margin_auto_x()
                                .p(10.0f)
                                .gap(10.0f)
                                .rounded(metrics::kRadiusLg)
                                .border(1.0f, to_color(palette.border))
                                .bg(to_color(palette.elevated));

    const int compose_round = ui.state().get_int("cowriter.chat.compose_round", 0);
    multilineinput::MultilineInputProps composer_input_props;
    composer_input_props.name = "cowriter_chat_composer_" + std::to_string(compose_round);
    composer_input_props.value = chat_draft;
    composer_input_props.placeholder =
        has_project ? "Ask Cowriter anything..." : "Select a project to start chatting...";
    composer_input_props.size = 14.5f;
    composer_input_props.height = 76.0f;
    composer_input_props.min_height = 56.0f;
    composer_input_props.padding_x = 10.0f;
    composer_input_props.radius = metrics::kRadiusMd;
    composer_input_props.border_width = 1.0f;
    composer_input_props.border_color = format_hex_color(palette.border_soft);
    composer_input_props.background = format_hex_color(palette.field_bg);
    composer_input_props.text_color = format_hex_color(palette.text);
    composer_input_props.placeholder_color = format_hex_color(palette.text_3);
    composer_input_props.disabled = !has_project || chat_streaming;

    Element composer_input = multilineinput::build(composer_input_props);
    composer_input.full_width();
    composer_input.on_text_change([&state, &ui](const std::string& draft_text) {
        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.chat_draft = draft_text;
        }
        ui.request_repaint();
    });
    composer_card.child(composer_input);

    Element action_row = div().flex().items_center().justify_between().full_width().gap(10.0f);
    if (model_choices.empty()) {
        action_row.child(text("No AI provider connected — configure one in Settings.")
                             .text_size(12.0f)
                             .text_color(to_color(palette.text_3))
                             .text_selectable(false));
    } else {
        const std::size_t active_index = active_model_index.value_or(0);
        action_row.child(text("Using " + model_choices[active_index].display_label)
                             .text_size(12.0f)
                             .text_color(to_color(palette.text_3))
                             .ellipsis()
                             .text_selectable(false));
    }

    if (chat_streaming) {
        Element stop_button = build_compact_button("Stop", palette, false, true, false, false);
        stop_button.on_click([&state, &ui]() {
            state.cancel_chat_stream.store(true);
            {
                std::lock_guard<std::mutex> lock(state.mu);
                mark_streaming_messages_locked(state.selected_project_mut_locked(),
                                               MessageStatus::Stopped);
                state.active_tool_phrase = std::nullopt;
            }
            ui.request_repaint();
        });
        action_row.child(stop_button);
    } else {
        const bool can_send =
            has_project && !trim_whitespace(chat_draft).empty() && !model_choices.empty();
        Element send_button = build_compact_button("Send", palette, true, false, false, !can_send);
        if (can_send) {
            send_button.on_click([&ui, &state]() { start_send_message(ui, state); });
        }
        action_row.child(send_button);
    }

    composer_card.child(action_row);
    footer.child(composer_card);
    main_column.child(footer);

    root.child(main_column);

    if (show_chat_stats && has_project) {
        root.child(build_stats_panel(ui, state, project_id, project_stats, palette));
    }

    return root;
}

}  // namespace cowriter::ui
