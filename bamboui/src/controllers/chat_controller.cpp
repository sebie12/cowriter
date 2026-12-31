#include "controllers/chat_controller.hpp"

#include <utility>

namespace cowriter {

ChatController::ChatController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

ChatControllerState ChatController::state_snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ChatControllerState{
        .streaming = streaming_,
        .show_stats = show_stats_,
        .active_tool_phrase = active_tool_phrase_,
        .error_message = error_message_,
    };
}

void ChatController::set_show_stats(bool visible) {
    std::lock_guard<std::mutex> lock(mutex_);
    show_stats_ = visible;
}

void ChatController::request_stop() { cancel_flag_.store(true); }

EmptyResult ChatController::send_message(
    const ChatRequest&, const std::function<void(const ChatStreamEvent&)>&) {
    return EmptyResult::failure(0, "not implemented");
}

EmptyResult ChatController::clear_conversation(const std::string&) {
    return EmptyResult::failure(0, "not implemented");
}

ApiResult<ConversationStats> ChatController::refresh_stats(const std::string&) {
    return ApiResult<ConversationStats>::failure(0, "not implemented");
}

}  // namespace cowriter
