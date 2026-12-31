#include "controllers/chat_controller.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <utility>
#include <variant>

#include "core/conversation.hpp"

namespace cowriter {

namespace {

std::atomic<std::uint64_t> g_local_message_sequence{0};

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
    const auto current_instant = std::chrono::system_clock::now();
    const std::time_t current_epoch = std::chrono::system_clock::to_time_t(current_instant);
    std::tm utc_calendar_time{};
    gmtime_r(&current_epoch, &utc_calendar_time);
    std::ostringstream timestamp_stream;
    timestamp_stream << std::put_time(&utc_calendar_time, "%Y-%m-%dT%H:%M:%SZ");
    return timestamp_stream.str();
}

Message* find_mutable_message(
    std::vector<ConversationItem>& conversation_items, const std::string& message_id) {
    for (auto& conversation_item : conversation_items) {
        if (std::holds_alternative<Message>(conversation_item)) {
            auto& message = std::get<Message>(conversation_item);
            if (message.id == message_id) {
                return &message;
            }
        }
    }
    return nullptr;
}

std::string resolve_tool_activity_phrase(const ToolCall& tool_call) {
    const std::string activity_phrase = conversation::tool_activity_phrase(tool_call);
    return activity_phrase.empty() ? tool_call.tool_name : activity_phrase;
}

}  // namespace

ChatController::ChatController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

ChatController::~ChatController() {
    cancel_flag_.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (stream_worker_.joinable()) {
        stream_worker_.join();
    }
    if (clear_worker_.joinable()) {
        clear_worker_.join();
    }
    if (stats_worker_.joinable()) {
        stats_worker_.join();
    }
}

void ChatController::apply_usage(ConversationStats& stats, const ModelUsage& usage) {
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

void ChatController::mark_streaming_messages(Project& project, MessageStatus target_status) {
    for (auto& conversation_item : project.conversation_items) {
        if (std::holds_alternative<Message>(conversation_item)) {
            auto& message = std::get<Message>(conversation_item);
            if (message.status == MessageStatus::Streaming) {
                message.status = target_status;
            }
        }
    }
}

void ChatController::apply_stream_event(
    Project& project,
    ConversationStats& project_stats,
    const ChatStreamEvent& stream_event,
    std::optional<std::string>* active_tool_phrase_out,
    std::optional<std::string>* error_message_out) {
    if (const auto* start_event = std::get_if<AssistantStartEvent>(&stream_event)) {
        if (active_tool_phrase_out) {
            *active_tool_phrase_out = std::nullopt;
        }
        if (!find_mutable_message(project.conversation_items, start_event->message_id)) {
            Message assistant_message;
            assistant_message.id = start_event->message_id;
            assistant_message.role = Role::Assistant;
            assistant_message.content.clear();
            assistant_message.created_at = start_event->created_at.empty()
                                               ? current_iso_utc_timestamp()
                                               : start_event->created_at;
            assistant_message.status = MessageStatus::Streaming;
            project.conversation_items.push_back(std::move(assistant_message));
            project.updated_at = current_iso_utc_timestamp();
        }
    } else if (const auto* delta_event = std::get_if<AssistantDeltaEvent>(&stream_event)) {
        if (active_tool_phrase_out) {
            *active_tool_phrase_out = std::nullopt;
        }
        Message* existing_message =
            find_mutable_message(project.conversation_items, delta_event->message_id);
        if (!existing_message) {
            Message assistant_message;
            assistant_message.id = delta_event->message_id;
            assistant_message.role = Role::Assistant;
            assistant_message.content = delta_event->content;
            assistant_message.created_at = current_iso_utc_timestamp();
            assistant_message.status = MessageStatus::Streaming;
            project.conversation_items.push_back(std::move(assistant_message));
        } else {
            existing_message->content += delta_event->content;
        }
        project.updated_at = current_iso_utc_timestamp();
    } else if (const auto* end_event = std::get_if<AssistantEndEvent>(&stream_event)) {
        if (Message* existing_message =
                find_mutable_message(project.conversation_items, end_event->message_id)) {
            existing_message->status = MessageStatus::Complete;
        }
        project.updated_at = current_iso_utc_timestamp();
    } else if (const auto* tool_event = std::get_if<ToolCallEvent>(&stream_event)) {
        const ToolCall& tool_call = tool_event->tool_call;
        if (active_tool_phrase_out &&
            (tool_call.status == ToolCallStatus::Pending ||
             tool_call.status == ToolCallStatus::Running)) {
            *active_tool_phrase_out = resolve_tool_activity_phrase(tool_call);
        }

        bool replaced_existing = false;
        for (auto& conversation_item : project.conversation_items) {
            if (std::holds_alternative<ToolCall>(conversation_item) &&
                std::get<ToolCall>(conversation_item).id == tool_call.id) {
                conversation_item = tool_call;
                replaced_existing = true;
                break;
            }
        }
        if (!replaced_existing) {
            project.conversation_items.push_back(tool_call);
        }

        if (tool_call.tool_name == "update_project_settings" &&
            tool_call.status == ToolCallStatus::Completed && tool_call.output.is_object()) {
            if (tool_call.output.contains("name") && tool_call.output["name"].is_string()) {
                project.title = tool_call.output["name"].get<std::string>();
            }
            if (tool_call.output.contains("description") &&
                tool_call.output["description"].is_string()) {
                project.writing_context = tool_call.output["description"].get<std::string>();
            }
        }
        project.updated_at = current_iso_utc_timestamp();
    } else if (const auto* usage_event = std::get_if<UsageEvent>(&stream_event)) {
        apply_usage(project_stats, usage_event->usage);
    } else if (const auto* error_event = std::get_if<StreamErrorEvent>(&stream_event)) {
        if (error_message_out) {
            *error_message_out = error_event->error;
        }
        if (active_tool_phrase_out) {
            *active_tool_phrase_out = std::nullopt;
        }
        mark_streaming_messages(project, MessageStatus::Error);
    } else if (std::holds_alternative<StreamDoneEvent>(stream_event)) {
        mark_streaming_messages(project, MessageStatus::Complete);
        if (active_tool_phrase_out) {
            *active_tool_phrase_out = std::nullopt;
        }
    }
}

Message ChatController::make_local_user_message(std::string content) {
    const std::uint64_t message_sequence =
        g_local_message_sequence.fetch_add(1, std::memory_order_relaxed) + 1;
    Message user_message;
    user_message.id = "message-local-" + std::to_string(message_sequence);
    user_message.role = Role::User;
    user_message.content = std::move(content);
    user_message.created_at = current_iso_utc_timestamp();
    user_message.status = MessageStatus::Complete;
    return user_message;
}

ChatRequest ChatController::build_chat_request(
    const Project& project,
    std::int64_t connection_id,
    const std::string& provider_id,
    const std::string& model_id,
    const std::string& trimmed_message) {
    ChatRequest chat_request;
    chat_request.project_id = project.id;
    chat_request.connection_id = connection_id;
    chat_request.provider = provider_id;
    chat_request.model = model_id;
    chat_request.message = trimmed_message;
    chat_request.project_title = project.title;
    chat_request.project_description = project.writing_context;

    for (const auto& conversation_item : project.conversation_items) {
        if (std::holds_alternative<Message>(conversation_item)) {
            const auto& history_message = std::get<Message>(conversation_item);
            if (!trim_whitespace(history_message.content).empty()) {
                chat_request.history.push_back(HistoryMessage{
                    .role = history_message.role,
                    .content = history_message.content,
                });
            }
        }
    }
    return chat_request;
}

ChatControllerState ChatController::state_snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ChatControllerState{
        .streaming = streaming_,
        .show_stats = show_stats_,
        .stats_loading = stats_loading_,
        .clearing = clearing_,
        .active_tool_phrase = active_tool_phrase_,
        .error_message = error_message_,
    };
}

std::optional<ConversationStats> ChatController::cached_stats(
    const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto stats_entry = stats_by_project_.find(project_id);
    if (stats_entry == stats_by_project_.end()) {
        return std::nullopt;
    }
    return stats_entry->second;
}

void ChatController::set_show_stats(bool visible) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        show_stats_ = visible;
    }
    bump_revision();
}

void ChatController::toggle_show_stats() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        show_stats_ = !show_stats_;
    }
    bump_revision();
}

void ChatController::clear_error() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = std::nullopt;
    }
    bump_revision();
}

void ChatController::request_stop() {
    cancel_flag_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        active_tool_phrase_ = std::nullopt;
    }
    bump_revision();
}

bool ChatController::was_cancelled() const {
    return cancel_flag_.load(std::memory_order_acquire);
}

bool ChatController::has_inflight_work() const {
    return inflight_operations_.load(std::memory_order_acquire) > 0;
}

std::uint64_t ChatController::revision() const {
    return revision_.load(std::memory_order_acquire);
}

void ChatController::bump_revision() {
    revision_.fetch_add(1, std::memory_order_acq_rel);
}

EmptyResult ChatController::send_message_impl(
    const ChatRequest& request,
    const StreamEventCallback& on_event,
    bool already_marked_streaming) {
    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_streaming) {
                streaming_ = false;
            }
            active_tool_phrase_ = std::nullopt;
            error_message_ = "API client is not configured.";
        }
        if (already_marked_streaming) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return EmptyResult::failure(0, "API client is not configured.");
    }

    if (trim_whitespace(request.message).empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_streaming) {
                streaming_ = false;
            }
            error_message_ = "Enter a message before sending.";
        }
        if (already_marked_streaming) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return EmptyResult::failure(400, "Enter a message before sending.");
    }

    if (!already_marked_streaming) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (streaming_) {
            return EmptyResult::failure(409, "A chat response is already streaming.");
        }
        streaming_ = true;
        cancel_flag_.store(false, std::memory_order_release);
        active_tool_phrase_ = std::nullopt;
        error_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    const EmptyResult stream_result = api_client_->stream_chat(
        request,
        [this, &request, &on_event](const ChatStreamEvent& stream_event) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (std::holds_alternative<AssistantStartEvent>(stream_event) ||
                    std::holds_alternative<AssistantDeltaEvent>(stream_event) ||
                    std::holds_alternative<StreamDoneEvent>(stream_event)) {
                    active_tool_phrase_ = std::nullopt;
                } else if (const auto* tool_event = std::get_if<ToolCallEvent>(&stream_event)) {
                    const ToolCall& tool_call = tool_event->tool_call;
                    if (tool_call.status == ToolCallStatus::Pending ||
                        tool_call.status == ToolCallStatus::Running) {
                        active_tool_phrase_ = resolve_tool_activity_phrase(tool_call);
                    }
                } else if (const auto* usage_event = std::get_if<UsageEvent>(&stream_event)) {
                    apply_usage(stats_by_project_[request.project_id], usage_event->usage);
                } else if (const auto* error_event = std::get_if<StreamErrorEvent>(&stream_event)) {
                    error_message_ = error_event->error;
                    active_tool_phrase_ = std::nullopt;
                }
            }
            bump_revision();
            if (on_event) {
                on_event(stream_event);
            }
        },
        &cancel_flag_);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool cancelled = cancel_flag_.load(std::memory_order_acquire);
        if (!cancelled && !stream_result.ok()) {
            if (stream_result.error.has_value() && !stream_result.error->message.empty()) {
                error_message_ = stream_result.error->message;
            } else if (!error_message_.has_value()) {
                error_message_ = "Chat streaming request failed.";
            }
        }
        streaming_ = false;
        active_tool_phrase_ = std::nullopt;
    }

    inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
    bump_revision();
    return stream_result;
}

EmptyResult ChatController::send_message(
    const ChatRequest& request, const StreamEventCallback& on_event) {
    return send_message_impl(request, on_event, false);
}

EmptyResult ChatController::clear_conversation_impl(
    const std::string& project_id, bool already_marked_clearing) {
    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_clearing) {
                clearing_ = false;
            }
            error_message_ = "API client is not configured.";
        }
        if (already_marked_clearing) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return EmptyResult::failure(0, "API client is not configured.");
    }

    if (project_id.empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_clearing) {
                clearing_ = false;
            }
            error_message_ = "No project selected.";
        }
        if (already_marked_clearing) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return EmptyResult::failure(400, "No project selected.");
    }

    if (!already_marked_clearing) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (streaming_) {
            return EmptyResult::failure(409, "Cannot clear conversation while streaming.");
        }
        clearing_ = true;
        error_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    const EmptyResult delete_result = api_client_->delete_conversation(project_id);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        clearing_ = false;
        if (delete_result.ok()) {
            stats_by_project_.erase(project_id);
            error_message_ = std::nullopt;
        } else {
            error_message_ = delete_result.error.has_value()
                                 ? delete_result.error->message
                                 : "Failed to clear conversation.";
        }
    }

    inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
    bump_revision();
    return delete_result;
}

EmptyResult ChatController::clear_conversation(const std::string& project_id) {
    return clear_conversation_impl(project_id, false);
}

ApiResult<ConversationStats> ChatController::refresh_stats_impl(
    const std::string& project_id, bool already_marked_loading, bool record_error) {
    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_loading) {
                stats_loading_ = false;
            }
            if (record_error) {
                error_message_ = "API client is not configured.";
            }
        }
        if (already_marked_loading) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return ApiResult<ConversationStats>::failure(0, "API client is not configured.");
    }

    if (project_id.empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_loading) {
                stats_loading_ = false;
            }
            if (record_error) {
                error_message_ = "No project selected.";
            }
        }
        if (already_marked_loading) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return ApiResult<ConversationStats>::failure(400, "No project selected.");
    }

    if (!already_marked_loading) {
        std::lock_guard<std::mutex> lock(mutex_);
        stats_loading_ = true;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    const ApiResult<ConversationStats> stats_result =
        api_client_->get_conversation_stats(project_id);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        stats_loading_ = false;
        if (stats_result.ok()) {
            stats_by_project_[project_id] = *stats_result.value;
        } else if (record_error) {
            error_message_ = stats_result.error.has_value()
                                 ? stats_result.error->message
                                 : "Failed to load conversation statistics.";
        }
    }

    inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
    bump_revision();
    return stats_result;
}

ApiResult<ConversationStats> ChatController::refresh_stats(const std::string& project_id) {
    return refresh_stats_impl(project_id, false, true);
}

bool ChatController::send_message_async(
    ChatRequest request,
    StreamEventCallback on_event,
    SendCompleteCallback on_complete) {
    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = "API client is not configured.";
        }
        bump_revision();
        return false;
    }

    if (trim_whitespace(request.message).empty()) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (streaming_) {
            return false;
        }
        streaming_ = true;
        cancel_flag_.store(false, std::memory_order_release);
        active_tool_phrase_ = std::nullopt;
        error_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (stream_worker_.joinable()) {
        stream_worker_.join();
    }

    stream_worker_ = std::thread(
        [this,
         chat_request = std::move(request),
         event_callback = std::move(on_event),
         complete_callback = std::move(on_complete)]() {
            const EmptyResult stream_result =
                send_message_impl(chat_request, event_callback, true);
            const bool cancelled = cancel_flag_.load(std::memory_order_acquire);

            std::optional<ConversationStats> refreshed_stats;
            if (!chat_request.project_id.empty()) {
                const auto stats_result =
                    refresh_stats_impl(chat_request.project_id, false, false);
                if (stats_result.ok()) {
                    refreshed_stats = *stats_result.value;
                }
            }

            if (complete_callback) {
                complete_callback(stream_result, cancelled, refreshed_stats);
            }
        });
    return true;
}

bool ChatController::clear_conversation_async(
    std::string project_id, ClearCompleteCallback on_complete) {
    if (!api_client_ || project_id.empty()) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (streaming_ || clearing_) {
            return false;
        }
        clearing_ = true;
        error_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (clear_worker_.joinable()) {
        clear_worker_.join();
    }

    clear_worker_ = std::thread(
        [this, target_project_id = std::move(project_id),
         complete_callback = std::move(on_complete)]() {
            const EmptyResult clear_result = clear_conversation_impl(target_project_id, true);
            if (complete_callback) {
                complete_callback(clear_result);
            }
        });
    return true;
}

bool ChatController::refresh_stats_async(
    std::string project_id, StatsCompleteCallback on_complete) {
    if (!api_client_ || project_id.empty()) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stats_loading_) {
            return false;
        }
        stats_loading_ = true;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (stats_worker_.joinable()) {
        stats_worker_.join();
    }

    stats_worker_ = std::thread(
        [this, target_project_id = std::move(project_id),
         complete_callback = std::move(on_complete)]() {
            const ApiResult<ConversationStats> stats_result =
                refresh_stats_impl(target_project_id, true, false);
            if (complete_callback) {
                complete_callback(stats_result);
            }
        });
    return true;
}

}  // namespace cowriter
