#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/api_interface.hpp"
#include "core/conversation.hpp"
#include "core/types.hpp"

namespace cowriter {

struct ChatControllerState {
    bool streaming = false;
    bool show_stats = false;
    bool stats_loading = false;
    bool clearing = false;
    std::optional<std::string> active_tool_phrase;
    std::optional<std::string> error_message;
};

class ChatController {
public:
    using StreamEventCallback = std::function<void(const ChatStreamEvent&)>;
    using SendCompleteCallback = std::function<void(
        const EmptyResult& stream_result,
        bool cancelled,
        const std::optional<ConversationStats>& refreshed_stats)>;
    using ClearCompleteCallback = std::function<void(const EmptyResult& clear_result)>;
    using StatsCompleteCallback =
        std::function<void(const ApiResult<ConversationStats>& stats_result)>;

    explicit ChatController(std::shared_ptr<IApiClient> api_client);
    ~ChatController();

    ChatController(const ChatController&) = delete;
    ChatController& operator=(const ChatController&) = delete;
    ChatController(ChatController&&) = delete;
    ChatController& operator=(ChatController&&) = delete;

    // Pure domain helpers for applying streamed chat events and usage updates.
    static void apply_usage(ConversationStats& stats, const ModelUsage& usage);
    static void mark_streaming_messages(Project& project, MessageStatus target_status);
    static void apply_stream_event(
        Project& project,
        ConversationStats& project_stats,
        const ChatStreamEvent& stream_event,
        std::optional<std::string>* active_tool_phrase_out = nullptr,
        std::optional<std::string>* error_message_out = nullptr);
    static Message make_local_user_message(std::string content);

    // Incremental per-project conversation history & grouped-reply cache API.
    void sync_project_history(const Project& project);
    void sync_conversation_signature(
        const std::string& project_id, const std::vector<ConversationItem>& conversation_items);
    bool append_history_message(
        const std::string& project_id, Role role, const std::string& content);
    void record_local_user_reply(
        const std::string& project_id,
        const Message& user_message,
        const std::vector<ConversationItem>& updated_conversation_items);
    void invalidate_project_cache(const std::string& project_id);

    ChatRequest build_chat_request(
        const Project& project,
        std::int64_t connection_id,
        const std::string& provider_id,
        const std::string& model_id,
        const std::string& raw_message);

    std::vector<HistoryMessage> cached_history(const std::string& project_id) const;
    std::vector<conversation::GroupedReply> grouped_replies_snapshot(const Project& project);
    std::size_t hydration_count(const std::string& project_id) const;

    ChatControllerState state_snapshot() const;
    std::optional<ConversationStats> cached_stats(const std::string& project_id) const;
    void set_show_stats(bool visible);
    void toggle_show_stats();
    void clear_error();
    void request_stop();
    bool was_cancelled() const;
    bool has_inflight_work() const;
    std::uint64_t revision() const;

    // Synchronous operations (callable directly in unit tests or worker threads).
    EmptyResult send_message(
        const ChatRequest& request, const StreamEventCallback& on_event = {});
    EmptyResult clear_conversation(const std::string& project_id);
    ApiResult<ConversationStats> refresh_stats(const std::string& project_id);

    // Controller-owned asynchronous dispatchers for UI views.
    bool send_message_async(
        ChatRequest request,
        StreamEventCallback on_event = {},
        SendCompleteCallback on_complete = {});
    bool clear_conversation_async(
        std::string project_id, ClearCompleteCallback on_complete = {});
    bool refresh_stats_async(
        std::string project_id, StatsCompleteCallback on_complete = {});

private:
    struct ConversationSignature {
        std::size_t item_count = 0;
        std::string first_item_id;
        std::string last_item_id;
        std::size_t last_message_length = 0;
        MessageStatus last_message_status = MessageStatus::Complete;

        bool operator==(const ConversationSignature&) const = default;
    };

    struct CachedProjectConversation {
        bool hydrated = false;
        std::size_t hydration_count = 0;
        ConversationSignature signature;
        std::vector<HistoryMessage> history;
        std::vector<conversation::GroupedReply> grouped_replies;
        std::vector<ToolCall> pending_tool_calls;
        std::optional<std::size_t> last_assistant_reply_index;
        bool has_synthetic_pending_reply = false;
    };

    static ConversationSignature compute_conversation_signature(
        const std::vector<ConversationItem>& conversation_items);
    static void hydrate_project_cache_locked(
        CachedProjectConversation& cache, const Project& project);
    static void apply_stream_event_to_grouped_replies_locked(
        CachedProjectConversation& cache, const ChatStreamEvent& stream_event);
    static void mark_grouped_streaming_replies_locked(
        CachedProjectConversation& cache, MessageStatus target_status);

    CachedProjectConversation& ensure_project_cache_synced_locked(const Project& project);

    EmptyResult send_message_impl(
        const ChatRequest& request,
        const StreamEventCallback& on_event,
        bool already_marked_streaming);
    EmptyResult clear_conversation_impl(
        const std::string& project_id, bool already_marked_clearing);
    ApiResult<ConversationStats> refresh_stats_impl(
        const std::string& project_id, bool already_marked_loading, bool record_error);
    void bump_revision();

    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::atomic<bool> cancel_flag_{false};
    bool streaming_ = false;
    bool show_stats_ = false;
    bool stats_loading_ = false;
    bool clearing_ = false;
    std::string active_streaming_project_id_;
    std::optional<std::string> active_tool_phrase_;
    std::optional<std::string> error_message_;
    std::map<std::string, ConversationStats> stats_by_project_;
    std::map<std::string, CachedProjectConversation> history_by_project_;
    std::atomic<std::uint64_t> revision_{0};
    std::atomic<int> inflight_operations_{0};

    std::mutex worker_lifecycle_mutex_;
    std::thread stream_worker_;
    std::thread clear_worker_;
    std::thread stats_worker_;
};

}  // namespace cowriter
