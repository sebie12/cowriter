#pragma once

#include <atomic>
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
    static ChatRequest build_chat_request(
        const Project& project,
        std::int64_t connection_id,
        const std::string& provider_id,
        const std::string& model_id,
        const std::string& trimmed_message);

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
    std::optional<std::string> active_tool_phrase_;
    std::optional<std::string> error_message_;
    std::map<std::string, ConversationStats> stats_by_project_;
    std::atomic<std::uint64_t> revision_{0};
    std::atomic<int> inflight_operations_{0};

    std::mutex worker_lifecycle_mutex_;
    std::thread stream_worker_;
    std::thread clear_worker_;
    std::thread stats_worker_;
};

}  // namespace cowriter
