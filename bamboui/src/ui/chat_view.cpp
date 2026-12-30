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
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "core/conversation.hpp"
#include "core/prefs.hpp"
#include "core/providers.hpp"

namespace cowriter::ui {

namespace {

std::atomic<bool> g_chat_aux_busy{false};
std::atomic<std::uint64_t> g_local_message_seq{0};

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

std::string now_iso_utc() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_utc{};
    gmtime_r(&t, &tm_utc);
    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

std::string friendly_provider_name(const std::string& provider_id,
                                   const std::vector<SupportedProvider>& supported) {
    for (const auto& sp : supported) {
        if (sp.id == provider_id && !sp.name.empty()) {
            return sp.name;
        }
    }
    const std::string via_domain = providers::provider_display_name(provider_id);
    if (!via_domain.empty() && via_domain != provider_id) {
        return via_domain;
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
    std::string label;
};

std::vector<ModelChoice> collect_model_choices(
    const std::vector<ProviderConnection>& connections,
    const std::map<std::int64_t, std::vector<ProviderModel>>& models_by_connection,
    const std::vector<SupportedProvider>& supported) {
    std::vector<ModelChoice> out;
    for (const auto& conn : connections) {
        const auto it = models_by_connection.find(conn.id);
        if (it == models_by_connection.end()) continue;
        std::vector<ProviderModel> models = providers::filter_chat_models(it->second);
        if (models.empty()) {
            models = it->second;
        }
        const std::string pname = friendly_provider_name(conn.provider_id, supported);
        for (const auto& m : models) {
            const std::string mlabel = providers::format_model_label(m);
            out.push_back(ModelChoice{
                .connection_id = conn.id,
                .provider_id = conn.provider_id,
                .model_id = m.id,
                .label = pname + " · " + (mlabel.empty() ? m.id : mlabel),
            });
        }
    }
    return out;
}

std::optional<std::size_t> find_active_choice(
    const std::vector<ModelChoice>& choices,
    const std::optional<std::int64_t>& selected_connection_id,
    const std::optional<std::string>& selected_model_id) {
    if (choices.empty()) return std::nullopt;
    if (selected_connection_id.has_value() && selected_model_id.has_value()) {
        for (std::size_t i = 0; i < choices.size(); ++i) {
            if (choices[i].connection_id == *selected_connection_id &&
                choices[i].model_id == *selected_model_id) {
                return i;
            }
        }
    }
    if (selected_connection_id.has_value()) {
        for (std::size_t i = 0; i < choices.size(); ++i) {
            if (choices[i].connection_id == *selected_connection_id) {
                return i;
            }
        }
    }
    return 0;
}

void persist_selected_model(const AppState& state_locked) {
    DesktopPrefs prefs = load_prefs();
    prefs.appearance = state_locked.dark_mode ? "dark" : "light";
    prefs.sidebar_collapsed = state_locked.sidebar_collapsed;
    prefs.last_project_id = state_locked.selected_project_id;
    prefs.last_connection_id = state_locked.selected_connection_id;
    prefs.last_model_id = state_locked.selected_model_id;
    save_prefs(prefs);
}

void arm_chat_poll(bamboo::Ui& ui) {
    constexpr const char* kPollKey = "cowriter.chat.poll_armed";
    if (ui.state().get_bool(kPollKey, false)) {
        return;
    }
    ui.state().set_bool(kPollKey, true);
    ui.schedule_after(0.05f, [&ui]() {
        ui.state().set_bool("cowriter.chat.poll_armed", false);
        ui.request_repaint();
    });
}

void spawn_fetch_stats(AppState& state, std::string project_id) {
    std::shared_ptr<CowriterApi> api;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        api = state.api;
    }
    if (!api || project_id.empty()) return;

    g_chat_aux_busy.store(true);
    std::thread([&state, api = std::move(api), project_id = std::move(project_id)]() {
        const auto res = api->get_conversation_stats(project_id);
        {
            std::lock_guard<std::mutex> lock(state.mu);
            if (res.ok()) {
                state.stats_by_project[project_id] = *res.value;
            }
        }
        g_chat_aux_busy.store(false);
    }).detach();
}

void apply_usage_locked(ConversationStats& stats, const ModelUsage& usage) {
    const std::uint64_t prompt = usage.prompt_tokens.value_or(0);
    const std::uint64_t completion = usage.completion_tokens.value_or(0);
    const std::uint64_t total = prompt + completion;
    stats.prompt_tokens += prompt;
    stats.completion_tokens += completion;
    stats.total_tokens += total;

    for (auto& m : stats.models) {
        if (m.provider == usage.provider && m.model == usage.model) {
            m.calls += 1;
            m.prompt_tokens += prompt;
            m.completion_tokens += completion;
            m.total_tokens += total;
            return;
        }
    }
    ModelStats entry;
    entry.provider = usage.provider;
    entry.model = usage.model;
    entry.calls = 1;
    entry.prompt_tokens = prompt;
    entry.completion_tokens = completion;
    entry.total_tokens = total;
    stats.models.push_back(std::move(entry));
}

Message* find_message_mut(std::vector<ConversationItem>& items, const std::string& id) {
    for (auto& item : items) {
        if (std::holds_alternative<Message>(item)) {
            auto& msg = std::get<Message>(item);
            if (msg.id == id) return &msg;
        }
    }
    return nullptr;
}

void mark_streaming_messages_locked(Project* project, MessageStatus target_status) {
    if (!project) return;
    for (auto& item : project->conversation_items) {
        if (std::holds_alternative<Message>(item)) {
            auto& msg = std::get<Message>(item);
            if (msg.status == MessageStatus::Streaming) {
                msg.status = target_status;
            }
        }
    }
}

void apply_stream_event_locked(AppState& state,
                               const std::string& project_id,
                               const ChatStreamEvent& event) {
    Project* project = nullptr;
    for (auto& p : state.projects) {
        if (p.id == project_id) {
            project = &p;
            break;
        }
    }

    if (const auto* ev = std::get_if<AssistantStartEvent>(&event)) {
        state.active_tool_phrase = std::nullopt;
        if (project && !find_message_mut(project->conversation_items, ev->message_id)) {
            Message msg;
            msg.id = ev->message_id;
            msg.role = Role::Assistant;
            msg.content.clear();
            msg.created_at = ev->created_at.empty() ? now_iso_utc() : ev->created_at;
            msg.status = MessageStatus::Streaming;
            project->conversation_items.push_back(std::move(msg));
            project->updated_at = now_iso_utc();
        }
    } else if (const auto* ev = std::get_if<AssistantDeltaEvent>(&event)) {
        state.active_tool_phrase = std::nullopt;
        if (project) {
            Message* existing = find_message_mut(project->conversation_items, ev->message_id);
            if (!existing) {
                Message msg;
                msg.id = ev->message_id;
                msg.role = Role::Assistant;
                msg.content = ev->content;
                msg.created_at = now_iso_utc();
                msg.status = MessageStatus::Streaming;
                project->conversation_items.push_back(std::move(msg));
            } else {
                existing->content += ev->content;
            }
            project->updated_at = now_iso_utc();
        }
    } else if (const auto* ev = std::get_if<AssistantEndEvent>(&event)) {
        if (project) {
            if (Message* existing = find_message_mut(project->conversation_items, ev->message_id)) {
                existing->status = MessageStatus::Complete;
            }
            project->updated_at = now_iso_utc();
        }
    } else if (const auto* ev = std::get_if<ToolCallEvent>(&event)) {
        const ToolCall& call = ev->tool_call;
        if (call.status == ToolCallStatus::Pending || call.status == ToolCallStatus::Running) {
            const std::string phrase = conversation::tool_activity_phrase(call);
            state.active_tool_phrase = phrase.empty() ? call.tool_name : phrase;
        }
        if (project) {
            bool updated = false;
            for (auto& item : project->conversation_items) {
                if (std::holds_alternative<ToolCall>(item) &&
                    std::get<ToolCall>(item).id == call.id) {
                    item = call;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                project->conversation_items.push_back(call);
            }
            if (call.tool_name == "update_project_settings" &&
                call.status == ToolCallStatus::Completed && call.output.is_object()) {
                if (call.output.contains("name") && call.output["name"].is_string()) {
                    project->title = call.output["name"].get<std::string>();
                }
                if (call.output.contains("description") && call.output["description"].is_string()) {
                    project->writing_context = call.output["description"].get<std::string>();
                }
            }
            project->updated_at = now_iso_utc();
        }
    } else if (const auto* ev = std::get_if<UsageEvent>(&event)) {
        apply_usage_locked(state.stats_by_project[project_id], ev->usage);
    } else if (const auto* ev = std::get_if<StreamErrorEvent>(&event)) {
        state.last_error = ev->error;
        mark_streaming_messages_locked(project, MessageStatus::Error);
    } else if (std::holds_alternative<StreamDoneEvent>(event)) {
        mark_streaming_messages_locked(project, MessageStatus::Complete);
        state.active_tool_phrase = std::nullopt;
    }
}

void start_send_message(bamboo::Ui& ui, AppState& state) {
    ChatRequest request;
    std::shared_ptr<CowriterApi> api;
    std::string project_id;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.chat_streaming) return;
        const std::string trimmed = trim_copy(state.chat_draft);
        if (trimmed.empty()) return;

        Project* project = state.selected_project_mut_locked();
        if (!project) return;

        const auto choices = collect_model_choices(
            state.connections, state.models_by_connection, state.supported_providers);
        const auto active_idx =
            find_active_choice(choices, state.selected_connection_id, state.selected_model_id);
        if (!active_idx.has_value()) {
            state.last_error =
                "Connect a provider and select a model in Settings before sending a message.";
            ui.request_repaint();
            return;
        }
        const ModelChoice& choice = choices[*active_idx];
        state.selected_connection_id = choice.connection_id;
        state.selected_model_id = choice.model_id;

        project_id = project->id;
        request.project_id = project->id;
        request.connection_id = choice.connection_id;
        request.provider = choice.provider_id;
        request.model = choice.model_id;
        request.message = trimmed;
        request.project_title = project->title;
        request.project_description = project->writing_context;
        for (const auto& item : project->conversation_items) {
            if (std::holds_alternative<Message>(item)) {
                const auto& m = std::get<Message>(item);
                if (!trim_copy(m.content).empty()) {
                    request.history.push_back(HistoryMessage{.role = m.role, .content = m.content});
                }
            }
        }

        const std::uint64_t seq = ++g_local_message_seq;
        Message user_msg;
        user_msg.id = "message-local-" + std::to_string(seq);
        user_msg.role = Role::User;
        user_msg.content = trimmed;
        user_msg.created_at = now_iso_utc();
        user_msg.status = MessageStatus::Complete;
        project->conversation_items.push_back(std::move(user_msg));
        project->updated_at = now_iso_utc();

        state.chat_draft.clear();
        state.last_error = std::nullopt;
        state.chat_streaming = true;
        state.cancel_chat_stream.store(false);
        state.active_tool_phrase = std::nullopt;
        api = state.api;
    }

    const int next_round = ui.state().get_int("cowriter.chat.compose_round", 0) + 1;
    ui.state().set_int("cowriter.chat.compose_round", next_round);
    ui.state().set_bool("cowriter.chat.confirm_clear", false);
    ui.scroll_to_bottom("cowriter_chat_scroll");
    arm_chat_poll(ui);
    ui.request_repaint();

    if (!api) {
        std::lock_guard<std::mutex> lock(state.mu);
        state.chat_streaming = false;
        state.last_error = "API client is not configured.";
        return;
    }

    std::thread([&state, api = std::move(api), request = std::move(request),
                 project_id = std::move(project_id)]() {
        const EmptyResult res = api->stream_chat(
            request,
            [&state, &project_id](const ChatStreamEvent& event) {
                std::lock_guard<std::mutex> lock(state.mu);
                apply_stream_event_locked(state, project_id, event);
            },
            &state.cancel_chat_stream);

        {
            std::lock_guard<std::mutex> lock(state.mu);
            Project* project = nullptr;
            for (auto& p : state.projects) {
                if (p.id == project_id) {
                    project = &p;
                    break;
                }
            }
            if (state.cancel_chat_stream.load()) {
                mark_streaming_messages_locked(project, MessageStatus::Stopped);
            } else if (!res.ok()) {
                mark_streaming_messages_locked(project, MessageStatus::Error);
                if (res.error.has_value()) {
                    state.last_error = res.error->message;
                }
            } else {
                mark_streaming_messages_locked(project, MessageStatus::Complete);
            }
            state.chat_streaming = false;
            state.active_tool_phrase = std::nullopt;
            g_chat_aux_busy.store(true);
        }

        const auto stats_res = api->get_conversation_stats(project_id);
        if (stats_res.ok()) {
            std::lock_guard<std::mutex> lock(state.mu);
            state.stats_by_project[project_id] = *stats_res.value;
        }
        g_chat_aux_busy.store(false);
    }).detach();
}

void start_clear_conversation(bamboo::Ui& ui, AppState& state, std::string project_id) {
    std::shared_ptr<CowriterApi> api;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        if (state.chat_streaming) return;
        api = state.api;
    }
    if (!api || project_id.empty()) return;

    ui.state().set_bool("cowriter.chat.confirm_clear", false);
    g_chat_aux_busy.store(true);
    arm_chat_poll(ui);
    ui.request_repaint();

    std::thread([&state, api = std::move(api), project_id = std::move(project_id)]() {
        const EmptyResult res = api->delete_conversation(project_id);
        {
            std::lock_guard<std::mutex> lock(state.mu);
            if (res.ok()) {
                state.last_error = std::nullopt;
                for (auto& p : state.projects) {
                    if (p.id == project_id) {
                        p.conversation_items.clear();
                        break;
                    }
                }
                state.stats_by_project.erase(project_id);
            } else if (res.error.has_value()) {
                state.last_error = res.error->message;
            }
        }
        g_chat_aux_busy.store(false);
    }).detach();
}

std::vector<conversation::GroupedReply> build_grouped_replies(
    const std::vector<ConversationItem>& items) {
    auto replies = conversation::group_conversation(items);
    if (!replies.empty() || items.empty()) {
        return replies;
    }
    // Defensive fallback if core domain stub returns empty while messages exist.
    std::vector<ToolCall> pending_calls;
    for (const auto& item : items) {
        if (std::holds_alternative<ToolCall>(item)) {
            pending_calls.push_back(std::get<ToolCall>(item));
        } else {
            const auto& msg = std::get<Message>(item);
            conversation::GroupedReply reply;
            reply.message = msg;
            if (msg.role == Role::Assistant && !pending_calls.empty()) {
                reply.sources = conversation::extract_source_cards(pending_calls);
                reply.tool_calls = std::move(pending_calls);
                pending_calls.clear();
            }
            replies.push_back(std::move(reply));
        }
    }
    return replies;
}

bamboo::Element build_compact_button(const std::string& label,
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
    bp.height = 30.0f;
    bp.padding_x = 12.0f;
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

bamboo::Element build_source_cards_section(bamboo::Ui& ui,
                                           const std::string& message_id,
                                           const std::vector<conversation::SourceCard>& sources,
                                           const Palette& pal) {
    using namespace bamboo;
    const std::string fold_key = "cowriter.chat.src_collapsed." + message_id;
    const bool collapsed = ui.state().get_bool(fold_key, false);

    Element box = div()
                      .flex_col()
                      .full_width()
                      .my(2.0f)
                      .rounded(metrics::kRadiusMd)
                      .border(1.0f, to_color(pal.border_soft))
                      .bg(to_color(pal.elevated));

    const std::string count_label =
        std::to_string(sources.size()) + (sources.size() == 1 ? " source" : " sources");

    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .px(12.0f)
                         .py(8.0f)
                         .cursor(Cursor::Hand)
                         .on_click([&ui, fold_key, collapsed]() {
                             ui.state().set_bool(fold_key, !collapsed);
                             ui.request_repaint();
                         });

    Element left = div().flex().items_center().gap(8.0f);
    left.child(text(collapsed ? ">" : "v")
                   .text_size(11.0f)
                   .text_color(to_color(pal.text_3))
                   .text_selectable(false));
    left.child(text("Sources")
                   .text_size(12.5f)
                   .font_weight(FontWeight::SemiBold)
                   .text_color(to_color(pal.text))
                   .text_selectable(false));
    left.child(text(count_label)
                   .text_size(12.0f)
                   .text_color(to_color(pal.text_3))
                   .text_selectable(false));
    header.child(left);

    header.child(text(collapsed ? "Show" : "Hide")
                     .text_size(11.5f)
                     .text_color(to_color(pal.accent))
                     .text_selectable(false));
    box.child(header);

    if (!collapsed) {
        Element list = div().flex_col().gap(8.0f).px(10.0f).pb(10.0f);
        for (const auto& card : sources) {
            Element card_el = div()
                                  .flex_col()
                                  .gap(4.0f)
                                  .p(10.0f)
                                  .rounded(metrics::kRadiusSm)
                                  .border(1.0f, to_color(pal.border_soft))
                                  .bg(to_color(pal.bg));

            Element meta = div().flex().items_center().gap(8.0f).wrap();
            if (!card.kind.empty()) {
                meta.child(text(card.kind)
                               .text_size(11.0f)
                               .font_weight(FontWeight::SemiBold)
                               .text_color(to_color(pal.accent))
                               .text_selectable(false));
            }
            if (!card.filename.empty()) {
                meta.child(text(card.filename)
                               .text_size(12.0f)
                               .font_weight(FontWeight::Medium)
                               .text_color(to_color(pal.text))
                               .ellipsis());
            }
            if (!card.pages.empty()) {
                meta.child(text(card.pages)
                               .text_size(11.5f)
                               .text_color(to_color(pal.text_3))
                               .text_selectable(false));
            }
            card_el.child(meta);

            if (!card.excerpt.empty()) {
                card_el.child(text(card.excerpt)
                                  .text_size(13.0f)
                                  .leading(1.45f)
                                  .text_color(to_color(pal.text_2))
                                  .text_wrap(TextWrap::Wrap));
            }
            if (card.note.has_value() && !card.note->empty()) {
                card_el.child(text(*card.note)
                                  .text_size(12.0f)
                                  .text_color(to_color(pal.text_3))
                                  .text_wrap(TextWrap::Wrap));
            }
            list.child(card_el);
        }
        box.child(list);
    }

    return box;
}

bamboo::Element build_stats_panel(bamboo::Ui& ui,
                                  AppState& state,
                                  const std::string& project_id,
                                  const std::optional<ConversationStats>& stats,
                                  const Palette& pal) {
    using namespace bamboo;

    Element panel = div()
                        .flex_col()
                        .w(px(276.0f))
                        .h(pct(100.0f))
                        .shrink(0.0f)
                        .bg(to_color(pal.sidebar))
                        .border(1.0f, to_color(pal.border_soft));

    // Panel header
    Element header = div()
                         .flex()
                         .items_center()
                         .justify_between()
                         .px(14.0f)
                         .py(12.0f)
                         .shrink(0.0f);
    header.child(text("Chat Statistics")
                     .text_size(14.0f)
                     .font_weight(FontWeight::SemiBold)
                     .text_color(to_color(pal.text))
                     .text_selectable(false));

    Element refresh_btn =
        build_compact_button("Refresh", pal, false, false, false, project_id.empty());
    if (!project_id.empty()) {
        refresh_btn.on_click([&ui, &state, project_id]() {
            spawn_fetch_stats(state, project_id);
            arm_chat_poll(ui);
            ui.request_repaint();
        });
    }
    header.child(refresh_btn);
    panel.child(header);
    panel.child(div().full_width().h(px(1.0f)).bg(to_color(pal.border_soft)).shrink(0.0f));

    ScrollOptions scroll_opts;
    scroll_opts.enabled = true;
    scroll_opts.axis = ScrollAxis::Vertical;
    scroll_opts.mode = ScrollbarMode::Auto;

    Element body = div()
                       .flex_col()
                       .grow(1.0f)
                       .basis(px(0.0f))
                       .full_width()
                       .p(14.0f)
                       .gap(12.0f)
                       .scroll_options(scroll_opts)
                       .scroll_key("cowriter_chat_stats_scroll");

    if (!stats.has_value()) {
        body.child(text("No usage statistics loaded for this project yet.")
                       .text_size(12.5f)
                       .leading(1.45f)
                       .text_color(to_color(pal.text_3))
                       .text_wrap(TextWrap::Wrap));
        panel.child(body);
        return panel;
    }

    auto stat_row = [&pal](const std::string& label, const std::string& value, bool emphasize) {
        Element row_el = div().flex().items_center().justify_between().full_width();
        row_el.child(text(label)
                         .text_size(12.5f)
                         .text_color(to_color(emphasize ? pal.text : pal.text_2))
                         .font_weight(emphasize ? FontWeight::SemiBold : FontWeight::Regular)
                         .text_selectable(false));
        row_el.child(text(value)
                         .text_size(emphasize ? 14.0f : 12.5f)
                         .font_weight(emphasize ? FontWeight::SemiBold : FontWeight::Medium)
                         .text_color(to_color(emphasize ? pal.accent : pal.text)));
        return row_el;
    };

    // Totals summary card
    Element totals = div()
                         .flex_col()
                         .gap(8.0f)
                         .p(12.0f)
                         .rounded(metrics::kRadiusMd)
                         .border(1.0f, to_color(pal.border_soft))
                         .bg(to_color(pal.elevated));
    totals.child(
        stat_row("Total tokens", conversation::format_token_count(stats->total_tokens), true));
    totals.child(div().full_width().h(px(1.0f)).bg(to_color(pal.border_soft)));
    totals.child(
        stat_row("Prompt", conversation::format_token_count(stats->prompt_tokens), false));
    totals.child(
        stat_row("Completion", conversation::format_token_count(stats->completion_tokens), false));
    if (stats->untracked_replies > 0) {
        totals.child(
            stat_row("Untracked replies", std::to_string(stats->untracked_replies), false));
    }
    body.child(totals);

    // Per-model breakdown
    body.child(text("By model")
                   .text_size(12.0f)
                   .font_weight(FontWeight::SemiBold)
                   .text_color(to_color(pal.text_3))
                   .text_selectable(false));

    if (stats->models.empty()) {
        body.child(text("No model calls recorded.")
                       .text_size(12.5f)
                       .text_color(to_color(pal.text_3))
                       .text_selectable(false));
    } else {
        for (const auto& m : stats->models) {
            Element card = div()
                               .flex_col()
                               .gap(6.0f)
                               .p(10.0f)
                               .rounded(metrics::kRadiusMd)
                               .border(1.0f, to_color(pal.border_soft))
                               .bg(to_color(pal.elevated));

            const std::string model_title = m.model.value_or("Unknown model");
            const std::string provider_sub = m.provider.value_or("");
            card.child(text(model_title)
                           .text_size(13.0f)
                           .font_weight(FontWeight::SemiBold)
                           .text_color(to_color(pal.text))
                           .ellipsis());
            if (!provider_sub.empty()) {
                card.child(text(provider_sub + " · " + std::to_string(m.calls) +
                                (m.calls == 1 ? " call" : " calls"))
                               .text_size(11.5f)
                               .text_color(to_color(pal.text_3))
                               .text_selectable(false));
            }
            card.child(
                stat_row("Total", conversation::format_token_count(m.total_tokens), false));
            card.child(stat_row("In / Out",
                                conversation::format_token_count(m.prompt_tokens) + " / " +
                                    conversation::format_token_count(m.completion_tokens),
                                false));
            body.child(card);
        }
    }

    if (!stats->tools.empty()) {
        body.child(text("Tool usage")
                       .text_size(12.0f)
                       .font_weight(FontWeight::SemiBold)
                       .text_color(to_color(pal.text_3))
                       .text_selectable(false));
        Element tools_card = div()
                                 .flex_col()
                                 .gap(6.0f)
                                 .p(10.0f)
                                 .rounded(metrics::kRadiusMd)
                                 .border(1.0f, to_color(pal.border_soft))
                                 .bg(to_color(pal.elevated));
        for (const auto& [tool_name, count] : stats->tools) {
            tools_card.child(stat_row(tool_name, std::to_string(count), false));
        }
        body.child(tools_card);
    }

    panel.child(body);
    return panel;
}

}  // namespace

bamboo::Element build_chat_view(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;

    // Snapshot state under mutex
    Palette pal;
    bool has_project = false;
    std::string project_id;
    std::string project_title;
    std::vector<ConversationItem> items;
    std::optional<ConversationStats> project_stats;
    std::vector<ModelChoice> model_choices;
    std::optional<std::size_t> active_model_idx;
    std::string chat_draft;
    bool chat_streaming = false;
    bool show_chat_stats = false;
    std::optional<std::string> active_tool_phrase;
    std::optional<std::string> last_error;

    {
        std::lock_guard<std::mutex> lock(state.mu);
        pal = state.palette();
        chat_draft = state.chat_draft;
        chat_streaming = state.chat_streaming;
        show_chat_stats = state.show_chat_stats;
        active_tool_phrase = state.active_tool_phrase;
        last_error = state.last_error;

        if (const Project* proj = state.selected_project_locked()) {
            has_project = true;
            project_id = proj->id;
            project_title = proj->title.empty() ? "Untitled project" : proj->title;
            items = proj->conversation_items;
            const auto st_it = state.stats_by_project.find(proj->id);
            if (st_it != state.stats_by_project.end()) {
                project_stats = st_it->second;
            }
        }
        model_choices = collect_model_choices(
            state.connections, state.models_by_connection, state.supported_providers);
        active_model_idx = find_active_choice(
            model_choices, state.selected_connection_id, state.selected_model_id);
    }

    // Keep UI smoothly refreshed while streaming or background actions run
    if (chat_streaming || g_chat_aux_busy.load()) {
        arm_chat_poll(ui);
    }

    // Reset clear-confirmation if project changed
    const std::string last_confirm_proj = ui.state().get_string("cowriter.chat.confirm_proj", "");
    if (last_confirm_proj != project_id) {
        ui.state().set_string("cowriter.chat.confirm_proj", project_id);
        ui.state().set_bool("cowriter.chat.confirm_clear", false);
    }
    const bool confirming_clear = ui.state().get_bool("cowriter.chat.confirm_clear", false);

    // Root container: horizontal split when stats panel is open
    Element root = div().flex().size_full().bg(to_color(pal.bg));
    Element main_col = div().flex_col().grow(1.0f).basis(px(0.0f)).h(pct(100.0f));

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
                         .bg(to_color(pal.elevated));

    Element title_group = div().flex().items_center().gap(10.0f).grow(1.0f).basis(px(0.0f));
    title_group.child(text(has_project ? project_title : "Chat")
                          .text_size(15.0f)
                          .font_weight(FontWeight::SemiBold)
                          .text_color(to_color(pal.text))
                          .ellipsis()
                          .text_selectable(false));
    if (chat_streaming) {
        Element live_badge = div()
                                 .flex()
                                 .items_center()
                                 .gap(5.0f)
                                 .px(8.0f)
                                 .py(2.0f)
                                 .rounded_full()
                                 .bg(to_color(pal.active))
                                 .shrink(0.0f);
        live_badge.child(
            div().size(px(6.0f), px(6.0f)).rounded_full().bg(to_color(pal.status_running)));
        live_badge.child(text("Replying")
                             .text_size(11.0f)
                             .font_weight(FontWeight::Medium)
                             .text_color(to_color(pal.status_running))
                             .text_selectable(false));
        title_group.child(live_badge);
    }
    header.child(title_group);

    Element controls = div().flex().items_center().gap(8.0f).shrink(0.0f);

    // Model selector + quick cycle
    if (!model_choices.empty()) {
        const std::size_t idx = active_model_idx.value_or(0);
        const std::string active_label = model_choices[idx].label;

        select::SelectProps sp;
        sp.name = "cowriter_chat_model_select";
        sp.value = active_label;
        sp.placeholder = "Select model";
        sp.width = 220.0f;
        sp.height = 30.0f;
        sp.radius = metrics::kRadiusControl;
        sp.border_width = 1.0f;
        sp.border_color = hex_string(pal.border);
        sp.background = hex_string(pal.bg);
        sp.text_color = hex_string(pal.text);
        sp.placeholder_color = hex_string(pal.text_3);
        sp.text_size = 12.5f;
        sp.weight = "medium";
        sp.padding_x = 10.0f;
        sp.selected_background = hex_string(pal.active);
        sp.menu.min_width = 240.0f;
        sp.menu.background = hex_string(pal.dialog);
        sp.menu.border_color = hex_string(pal.dialog_border);
        sp.menu.item_text_color = hex_string(pal.text);
        sp.menu.item_hover_background = hex_string(pal.hover);
        sp.menu.item_text_size = 12.5f;
        sp.menu.item_height = 30.0f;

        const std::size_t max_menu_items = std::min<std::size_t>(model_choices.size(), 24);
        for (std::size_t i = 0; i < max_menu_items; ++i) {
            const auto& mc = model_choices[i];
            menu::MenuItem mi;
            mi.label = mc.label;
            mi.value = mc.label;
            mi.on_select = [&state, &ui, conn_id = mc.connection_id, model_id = mc.model_id]() {
                {
                    std::lock_guard<std::mutex> lock(state.mu);
                    state.selected_connection_id = conn_id;
                    state.selected_model_id = model_id;
                    persist_selected_model(state);
                }
                ui.request_repaint();
            };
            sp.menu.items.push_back(std::move(mi));
        }
        controls.child(select::build(ui, sp));

        if (model_choices.size() > 1) {
            const std::size_t next_idx = (idx + 1) % model_choices.size();
            const auto& next_mc = model_choices[next_idx];
            Element cycle_btn =
                build_compact_button("Next", pal, false, false, false, chat_streaming);
            if (!chat_streaming) {
                cycle_btn.on_click([&state, &ui, conn_id = next_mc.connection_id,
                                    model_id = next_mc.model_id]() {
                    {
                        std::lock_guard<std::mutex> lock(state.mu);
                        state.selected_connection_id = conn_id;
                        state.selected_model_id = model_id;
                        persist_selected_model(state);
                    }
                    ui.request_repaint();
                });
            }
            controls.child(cycle_btn);
        }
    } else {
        Element connect_btn =
            build_compact_button("Connect Model", pal, false, false, false, false);
        connect_btn.on_click([&state, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.settings_open = true;
            }
            ui.request_repaint();
        });
        controls.child(connect_btn);
    }

    // Stats toggle button
    Element stats_btn = build_compact_button("Stats", pal, false, false, show_chat_stats,
                                             !has_project);
    if (has_project) {
        stats_btn.on_click([&state, &ui, project_id, has_cached = project_stats.has_value()]() {
            bool opened = false;
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.show_chat_stats = !state.show_chat_stats;
                opened = state.show_chat_stats;
            }
            if (opened && !has_cached) {
                spawn_fetch_stats(state, project_id);
                arm_chat_poll(ui);
            }
            ui.request_repaint();
        });
    }
    controls.child(stats_btn);

    // Clear Chat button (with inline confirmation)
    const bool can_clear = has_project && !chat_streaming && !items.empty();
    if (confirming_clear && can_clear) {
        Element confirm_btn = build_compact_button("Confirm Clear", pal, false, true, false, false);
        confirm_btn.on_click([&ui, &state, project_id]() {
            start_clear_conversation(ui, state, project_id);
        });
        Element cancel_btn = build_compact_button("Cancel", pal, false, false, false, false);
        cancel_btn.on_click([&ui]() {
            ui.state().set_bool("cowriter.chat.confirm_clear", false);
            ui.request_repaint();
        });
        controls.child(confirm_btn);
        controls.child(cancel_btn);
    } else {
        Element clear_btn = build_compact_button("Clear Chat", pal, false, false, false, !can_clear);
        if (can_clear) {
            clear_btn.on_click([&ui]() {
                ui.state().set_bool("cowriter.chat.confirm_clear", true);
                ui.request_repaint();
            });
        }
        controls.child(clear_btn);
    }

    header.child(controls);
    main_col.child(header);
    main_col.child(div().full_width().h(px(1.0f)).bg(to_color(pal.border_soft)).shrink(0.0f));

    // ── Error banner ────────────────────────────────────────────────────────
    if (last_error.has_value() && !last_error->empty()) {
        Element err_bar = div()
                              .flex()
                              .items_center()
                              .justify_between()
                              .gap(12.0f)
                              .full_width()
                              .px(18.0f)
                              .py(10.0f)
                              .shrink(0.0f)
                              .bg(to_color(pal.danger_surface))
                              .border(1.0f, to_color(pal.danger_border));
        err_bar.child(text(*last_error)
                          .text_size(13.0f)
                          .text_color(to_color(pal.danger))
                          .text_wrap(TextWrap::Wrap)
                          .grow(1.0f));
        Element dismiss = build_compact_button("Dismiss", pal, false, true, false, false);
        dismiss.on_click([&state, &ui]() {
            {
                std::lock_guard<std::mutex> lock(state.mu);
                state.last_error = std::nullopt;
            }
            ui.request_repaint();
        });
        err_bar.child(dismiss);
        main_col.child(err_bar);
    }

    // ── Scrollable conversation timeline ────────────────────────────────────
    ScrollOptions timeline_scroll;
    timeline_scroll.enabled = true;
    timeline_scroll.axis = ScrollAxis::Vertical;
    timeline_scroll.mode = ScrollbarMode::Auto;
    timeline_scroll.auto_bottom = chat_streaming;

    Element timeline = div()
                           .flex_col()
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .full_width()
                           .scroll_enabled(true)
                           .scroll_options(timeline_scroll)
                           .scroll_key("cowriter_chat_scroll");

    Element inner = div()
                        .flex_col()
                        .full_width()
                        .max_w(px(780.0f))
                        .margin_auto_x()
                        .px(24.0f)
                        .py(24.0f)
                        .gap(18.0f);

    if (!has_project) {
        Element empty = div()
                            .flex_col()
                            .items_center()
                            .justify_center()
                            .full_width()
                            .py(72.0f)
                            .gap(10.0f);
        empty.child(text("No project selected")
                        .text_size(18.0f)
                        .font_weight(FontWeight::SemiBold)
                        .text_color(to_color(pal.text))
                        .text_selectable(false));
        empty.child(text("Choose a project from the sidebar or create a new one to begin chatting.")
                        .text_size(13.5f)
                        .text_color(to_color(pal.text_3))
                        .text_align(TextAlign::Center)
                        .text_wrap(TextWrap::Wrap)
                        .text_selectable(false));
        inner.child(empty);
    } else if (items.empty() && !chat_streaming) {
        Element empty = div()
                            .flex_col()
                            .items_center()
                            .justify_center()
                            .full_width()
                            .py(72.0f)
                            .gap(10.0f);
        empty.child(text("Start a conversation")
                        .text_size(18.0f)
                        .font_weight(FontWeight::SemiBold)
                        .text_color(to_color(pal.text))
                        .text_selectable(false));
        empty.child(text("Ask a question, draft a paragraph, or discuss your sources below.")
                        .text_size(13.5f)
                        .text_color(to_color(pal.text_3))
                        .text_align(TextAlign::Center)
                        .text_wrap(TextWrap::Wrap)
                        .text_selectable(false));
        if (model_choices.empty()) {
            Element setup_btn =
                build_compact_button("Open Provider Settings", pal, true, false, false, false);
            setup_btn.on_click([&state, &ui]() {
                {
                    std::lock_guard<std::mutex> lock(state.mu);
                    state.settings_open = true;
                }
                ui.request_repaint();
            });
            empty.child(div().pt(8.0f).child(setup_btn));
        }
        inner.child(empty);
    } else {
        const auto replies = build_grouped_replies(items);
        bool any_streaming_msg = false;

        for (std::size_t i = 0; i < replies.size(); ++i) {
            const auto& reply = replies[i];
            const auto& msg = reply.message;

            if (msg.role == Role::User) {
                Element row_wrap = div().flex().justify_end().full_width();
                Element bubble = div()
                                     .max_w(px(560.0f))
                                     .px(16.0f)
                                     .py(10.0f)
                                     .rounded(18.0f)
                                     .bg(to_color(pal.active))
                                     .border(1.0f, to_color(pal.border_soft));
                bubble.child(text(msg.content)
                                 .text_size(14.5f)
                                 .leading(1.5f)
                                 .text_color(to_color(pal.text))
                                 .text_wrap(TextWrap::Wrap)
                                 .text_selectable(true));
                row_wrap.child(bubble);
                inner.child(row_wrap);
            } else {
                const bool is_streaming = (msg.status == MessageStatus::Streaming);
                if (is_streaming) any_streaming_msg = true;

                Element turn = div().flex_col().full_width().gap(8.0f);

                if (!msg.content.empty()) {
                    markdown::ViewProps md;
                    md.source = msg.content;
                    md.key = "cowriter_chat_md_" +
                             (msg.id.empty() ? std::to_string(i) : msg.id);
                    md.selectable = true;
                    md.streaming = is_streaming;
                    md.streaming_caret = markdown::StreamingCaretMode::Block;
                    md.streaming_color = to_color(pal.accent);
                    md.scroll = false;
                    md.copy_button = true;
                    md.highlight = true;
                    md.typography.size = 15.0f;
                    md.typography.line_height = 1.62f;
                    md.typography.text = to_color(pal.text);
                    md.typography.muted = to_color(pal.text_3);
                    md.typography.heading = to_color(pal.text);
                    md.typography.link = to_color(pal.accent);
                    md.typography.border = to_color(pal.border);
                    md.typography.code_bg = to_color(pal.elevated);
                    md.typography.quote_bar = to_color(pal.accent);
                    md.typography.table_header_bg = to_color(pal.elevated);
                    turn.child(markdown::view(ui, md));
                } else if (is_streaming) {
                    turn.child(text("Drafting...")
                                   .text_size(13.5f)
                                   .text_color(to_color(pal.text_3))
                                   .text_selectable(false));
                }

                if (msg.status == MessageStatus::Stopped) {
                    turn.child(text("Response stopped")
                                   .text_size(12.0f)
                                   .text_color(to_color(pal.text_3))
                                   .text_selectable(false));
                } else if (msg.status == MessageStatus::Error) {
                    turn.child(text("Response interrupted by an error")
                                   .text_size(12.0f)
                                   .text_color(to_color(pal.danger))
                                   .text_selectable(false));
                }

                if (!reply.sources.empty()) {
                    const std::string src_id =
                        msg.id.empty() ? ("turn_" + std::to_string(i)) : msg.id;
                    turn.child(build_source_cards_section(ui, src_id, reply.sources, pal));
                }

                inner.child(turn);
            }
        }

        // Inline streaming / active tool indicator
        if (chat_streaming) {
            std::string status_phrase;
            if (active_tool_phrase.has_value() && !active_tool_phrase->empty()) {
                status_phrase = *active_tool_phrase;
            } else if (!any_streaming_msg) {
                status_phrase = "Thinking...";
            } else {
                status_phrase = "Streaming response...";
            }

            Element indicator = div()
                                    .flex()
                                    .items_center()
                                    .gap(8.0f)
                                    .px(12.0f)
                                    .py(8.0f)
                                    .rounded(metrics::kRadiusMd)
                                    .bg(to_color(pal.elevated))
                                    .border(1.0f, to_color(pal.border_soft));
            indicator.child(
                div().size(px(8.0f), px(8.0f)).rounded_full().bg(to_color(pal.status_running)));
            indicator.child(text(status_phrase)
                                .text_size(13.0f)
                                .text_color(to_color(pal.text_2))
                                .text_selectable(false));
            inner.child(indicator);
        }
    }

    timeline.child(inner);
    main_col.child(timeline);

    // ── Composer footer ─────────────────────────────────────────────────────
    main_col.child(div().full_width().h(px(1.0f)).bg(to_color(pal.border_soft)).shrink(0.0f));

    Element footer = div()
                         .flex_col()
                         .full_width()
                         .px(20.0f)
                         .py(12.0f)
                         .shrink(0.0f)
                         .bg(to_color(pal.bg));

    Element composer_card = div()
                                .flex_col()
                                .full_width()
                                .max_w(px(780.0f))
                                .margin_auto_x()
                                .p(10.0f)
                                .gap(10.0f)
                                .rounded(metrics::kRadiusLg)
                                .border(1.0f, to_color(pal.border))
                                .bg(to_color(pal.elevated));

    const int compose_round = ui.state().get_int("cowriter.chat.compose_round", 0);
    multilineinput::MultilineInputProps mp;
    mp.name = "cowriter_chat_composer_" + std::to_string(compose_round);
    mp.value = chat_draft;
    mp.placeholder = has_project ? "Ask Cowriter anything..." : "Select a project to start chatting...";
    mp.size = 14.5f;
    mp.height = 76.0f;
    mp.min_height = 56.0f;
    mp.padding_x = 10.0f;
    mp.radius = metrics::kRadiusMd;
    mp.border_width = 1.0f;
    mp.border_color = hex_string(pal.border_soft);
    mp.background = hex_string(pal.field_bg);
    mp.text_color = hex_string(pal.text);
    mp.placeholder_color = hex_string(pal.text_3);
    mp.disabled = !has_project || chat_streaming;

    Element input_el = multilineinput::build(mp);
    input_el.full_width();
    input_el.on_text_change([&state, &ui](const std::string& val) {
        {
            std::lock_guard<std::mutex> lock(state.mu);
            state.chat_draft = val;
        }
        ui.request_repaint();
    });
    composer_card.child(input_el);

    Element action_row = div().flex().items_center().justify_between().full_width().gap(10.0f);
    if (model_choices.empty()) {
        action_row.child(text("No AI provider connected — configure one in Settings.")
                             .text_size(12.0f)
                             .text_color(to_color(pal.text_3))
                             .text_selectable(false));
    } else {
        const std::size_t idx = active_model_idx.value_or(0);
        action_row.child(text("Using " + model_choices[idx].label)
                             .text_size(12.0f)
                             .text_color(to_color(pal.text_3))
                             .ellipsis()
                             .text_selectable(false));
    }

    if (chat_streaming) {
        Element stop_btn = build_compact_button("Stop", pal, false, true, false, false);
        stop_btn.on_click([&state, &ui]() {
            state.cancel_chat_stream.store(true);
            {
                std::lock_guard<std::mutex> lock(state.mu);
                mark_streaming_messages_locked(state.selected_project_mut_locked(),
                                               MessageStatus::Stopped);
                state.active_tool_phrase = std::nullopt;
            }
            ui.request_repaint();
        });
        action_row.child(stop_btn);
    } else {
        const bool can_send =
            has_project && !trim_copy(chat_draft).empty() && !model_choices.empty();
        Element send_btn = build_compact_button("Send", pal, true, false, false, !can_send);
        if (can_send) {
            send_btn.on_click([&ui, &state]() { start_send_message(ui, state); });
        }
        action_row.child(send_btn);
    }

    composer_card.child(action_row);
    footer.child(composer_card);
    main_col.child(footer);

    root.child(main_col);

    if (show_chat_stats && has_project) {
        root.child(build_stats_panel(ui, state, project_id, project_stats, pal));
    }

    return root;
}

}  // namespace cowriter::ui
