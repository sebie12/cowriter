#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

struct ChatControllerState {
    bool streaming = false;
    bool show_stats = false;
    std::optional<std::string> active_tool_phrase;
    std::optional<std::string> error_message;
};

class ChatController {
public:
    explicit ChatController(std::shared_ptr<IApiClient> api_client);

    ChatControllerState state_snapshot() const;
    void set_show_stats(bool visible);
    void request_stop();

    EmptyResult send_message(
        const ChatRequest& request,
        const std::function<void(const ChatStreamEvent&)>& on_event);
    EmptyResult clear_conversation(const std::string& project_id);
    ApiResult<ConversationStats> refresh_stats(const std::string& project_id);

private:
    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::atomic<bool> cancel_flag_{false};
    bool streaming_ = false;
    bool show_stats_ = false;
    std::optional<std::string> active_tool_phrase_;
    std::optional<std::string> error_message_;
};

}  // namespace cowriter
