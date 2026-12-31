#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "controllers/chat_controller.hpp"
#include "controllers/provider_controller.hpp"
#include "fake_api_client.hpp"

namespace {

cowriter::ProviderConnection make_connection(
    std::int64_t connection_id,
    const std::string& provider_id,
    const std::string& account_label,
    std::optional<std::string> endpoint_url = std::nullopt) {
    cowriter::ProviderConnection connection;
    connection.id = connection_id;
    connection.provider_id = provider_id;
    connection.auth_type = (provider_id == "ollama") ? "local" : "api_key";
    connection.account_label = account_label;
    connection.endpoint_url = std::move(endpoint_url);
    connection.status = cowriter::ConnectionStatus::Connected;
    return connection;
}

cowriter::ProviderModel make_model(
    const std::string& model_id,
    const std::string& provider_id,
    std::optional<std::vector<std::string>> capabilities = std::nullopt) {
    cowriter::ProviderModel model;
    model.id = model_id;
    model.name = model_id;
    model.provider_id = provider_id;
    model.capabilities = std::move(capabilities);
    return model;
}

cowriter::ChatRequest make_chat_request(
    const std::string& project_id, const std::string& prompt_text) {
    cowriter::ChatRequest chat_request;
    chat_request.project_id = project_id;
    chat_request.connection_id = 1;
    chat_request.provider = "openai";
    chat_request.model = "gpt-4.1";
    chat_request.message = prompt_text;
    return chat_request;
}

struct CompletionLatch {
    std::mutex mutex;
    std::condition_variable condition;
    bool completed = false;

    void notify() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            completed = true;
        }
        condition.notify_all();
    }

    bool wait_for_completion(std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) {
        std::unique_lock<std::mutex> lock(mutex);
        return condition.wait_for(lock, timeout, [this]() { return completed; });
    }
};

}  // namespace

// ── ChatController tests ─────────────────────────────────────────────────────

TEST_CASE("ChatController initializes cleanly and toggles stats visibility",
          "[chat][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ChatController chat_controller(fake_api);

    const auto initial_state = chat_controller.state_snapshot();
    REQUIRE_FALSE(initial_state.streaming);
    REQUIRE_FALSE(initial_state.show_stats);
    REQUIRE_FALSE(initial_state.stats_loading);
    REQUIRE_FALSE(initial_state.clearing);
    REQUIRE_FALSE(initial_state.active_tool_phrase.has_value());
    REQUIRE_FALSE(initial_state.error_message.has_value());

    chat_controller.set_show_stats(true);
    REQUIRE(chat_controller.state_snapshot().show_stats);

    chat_controller.toggle_show_stats();
    REQUIRE_FALSE(chat_controller.state_snapshot().show_stats);
}

TEST_CASE("ChatController streams NDJSON events, tracks tool activity phrase, and updates project",
          "[chat][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ChatController chat_controller(fake_api);

    std::optional<std::string> observed_tool_phrase_during_tool;
    std::optional<std::string> observed_tool_phrase_during_delta;
    bool observed_streaming_during_callback = false;

    cowriter::Project active_project;
    active_project.id = "proj-1";
    active_project.title = "Old Title";
    cowriter::ConversationStats project_stats;

    fake_api->on_stream_chat =
        [](const cowriter::ChatRequest& received_request,
           const std::function<void(const cowriter::ChatStreamEvent&)>& emit_event,
           const std::atomic<bool>* cancel_flag) {
            REQUIRE(received_request.project_id == "proj-1");
            REQUIRE(cancel_flag != nullptr);
            REQUIRE_FALSE(cancel_flag->load());

            cowriter::ToolCall running_search_call;
            running_search_call.id = "tool-1";
            running_search_call.tool_name = "find_in_documents";
            running_search_call.status = cowriter::ToolCallStatus::Running;
            emit_event(cowriter::ToolCallEvent{running_search_call});

            cowriter::ToolCall settings_update_call;
            settings_update_call.id = "tool-2";
            settings_update_call.tool_name = "update_project_settings";
            settings_update_call.status = cowriter::ToolCallStatus::Completed;
            settings_update_call.output =
                nlohmann::json{{"name", "Refined Essay"}, {"description", "Updated brief"}};
            emit_event(cowriter::ToolCallEvent{settings_update_call});

            emit_event(cowriter::AssistantStartEvent{"msg-1", "2026-12-31T10:00:00Z"});
            emit_event(cowriter::AssistantDeltaEvent{"msg-1", "Hello "});
            emit_event(cowriter::AssistantDeltaEvent{"msg-1", "world!"});

            cowriter::ModelUsage usage;
            usage.provider = "openai";
            usage.model = "gpt-4.1";
            usage.prompt_tokens = 120;
            usage.completion_tokens = 45;
            emit_event(cowriter::UsageEvent{usage});

            emit_event(cowriter::AssistantEndEvent{"msg-1", "2026-12-31T10:00:02Z"});
            emit_event(cowriter::StreamDoneEvent{});
            return cowriter::EmptyResult::success();
        };

    const auto stream_result = chat_controller.send_message(
        make_chat_request("proj-1", "Help me refine the intro"),
        [&](const cowriter::ChatStreamEvent& stream_event) {
            const auto snapshot = chat_controller.state_snapshot();
            observed_streaming_during_callback = snapshot.streaming;
            if (const auto* tool_event = std::get_if<cowriter::ToolCallEvent>(&stream_event)) {
                if (tool_event->tool_call.id == "tool-1") {
                    observed_tool_phrase_during_tool = snapshot.active_tool_phrase;
                }
            } else if (std::holds_alternative<cowriter::AssistantDeltaEvent>(stream_event)) {
                observed_tool_phrase_during_delta = snapshot.active_tool_phrase;
            }
            cowriter::ChatController::apply_stream_event(
                active_project, project_stats, stream_event);
        });

    REQUIRE(stream_result.ok());
    REQUIRE(observed_streaming_during_callback);
    REQUIRE(observed_tool_phrase_during_tool == "Looking through your documents\xE2\x80\xA6");
    REQUIRE_FALSE(observed_tool_phrase_during_delta.has_value());

    const auto final_state = chat_controller.state_snapshot();
    REQUIRE_FALSE(final_state.streaming);
    REQUIRE_FALSE(final_state.active_tool_phrase.has_value());
    REQUIRE_FALSE(final_state.error_message.has_value());

    REQUIRE(active_project.title == "Refined Essay");
    REQUIRE(active_project.writing_context == "Updated brief");
    REQUIRE(project_stats.total_tokens == 165);
    REQUIRE(project_stats.prompt_tokens == 120);
    REQUIRE(project_stats.completion_tokens == 45);
    REQUIRE(project_stats.models.size() == 1);

    const auto cached_stats = chat_controller.cached_stats("proj-1");
    REQUIRE(cached_stats.has_value());
    REQUIRE(cached_stats->total_tokens == 165);

    bool found_assistant_message = false;
    for (const auto& conversation_item : active_project.conversation_items) {
        if (std::holds_alternative<cowriter::Message>(conversation_item)) {
            const auto& message = std::get<cowriter::Message>(conversation_item);
            if (message.id == "msg-1") {
                found_assistant_message = true;
                REQUIRE(message.content == "Hello world!");
                REQUIRE(message.status == cowriter::MessageStatus::Complete);
            }
        }
    }
    REQUIRE(found_assistant_message);
}

TEST_CASE("ChatController handles cancellation without recording a spurious error",
          "[chat][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ChatController chat_controller(fake_api);

    bool cancel_flag_observed_true = false;
    fake_api->on_stream_chat =
        [&](const cowriter::ChatRequest&,
            const std::function<void(const cowriter::ChatStreamEvent&)>& emit_event,
            const std::atomic<bool>* cancel_flag) {
            emit_event(cowriter::AssistantStartEvent{"msg-stop", "2026-12-31T10:00:00Z"});
            emit_event(cowriter::AssistantDeltaEvent{"msg-stop", "Partial reply"});
            chat_controller.request_stop();
            cancel_flag_observed_true = (cancel_flag != nullptr && cancel_flag->load());
            return cowriter::EmptyResult::failure(0, "aborted by callback");
        };

    cowriter::Project active_project;
    active_project.id = "proj-cancel";
    cowriter::ConversationStats project_stats;

    (void)chat_controller.send_message(
        make_chat_request("proj-cancel", "Write an essay"),
        [&](const cowriter::ChatStreamEvent& stream_event) {
            cowriter::ChatController::apply_stream_event(
                active_project, project_stats, stream_event);
        });

    REQUIRE(cancel_flag_observed_true);
    REQUIRE(chat_controller.was_cancelled());
    const auto final_state = chat_controller.state_snapshot();
    REQUIRE_FALSE(final_state.streaming);
    REQUIRE_FALSE(final_state.active_tool_phrase.has_value());
    REQUIRE_FALSE(final_state.error_message.has_value());

    cowriter::ChatController::mark_streaming_messages(
        active_project, cowriter::MessageStatus::Stopped);
    REQUIRE(active_project.conversation_items.size() == 1);
    REQUIRE(std::get<cowriter::Message>(active_project.conversation_items.front()).status ==
            cowriter::MessageStatus::Stopped);
}

TEST_CASE("ChatController captures StreamErrorEvent and transport failures",
          "[chat][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ChatController chat_controller(fake_api);

    SECTION("StreamErrorEvent records error message and marks streaming message as Error") {
        cowriter::Project active_project;
        active_project.id = "proj-err";
        cowriter::ConversationStats project_stats;

        fake_api->on_stream_chat =
            [](const cowriter::ChatRequest&,
               const std::function<void(const cowriter::ChatStreamEvent&)>& emit_event,
               const std::atomic<bool>*) {
                emit_event(cowriter::AssistantStartEvent{"msg-err", "2026-12-31T10:00:00Z"});
                emit_event(cowriter::StreamErrorEvent{"Provider rate limit exceeded"});
                return cowriter::EmptyResult::success();
            };

        const auto result = chat_controller.send_message(
            make_chat_request("proj-err", "Hello"),
            [&](const cowriter::ChatStreamEvent& stream_event) {
                cowriter::ChatController::apply_stream_event(
                    active_project, project_stats, stream_event);
            });

        REQUIRE(result.ok());
        REQUIRE(chat_controller.state_snapshot().error_message == "Provider rate limit exceeded");
        REQUIRE(std::get<cowriter::Message>(active_project.conversation_items.front()).status ==
                cowriter::MessageStatus::Error);
    }

    SECTION("Transport failure records HTTP/network error and clears streaming flag") {
        fake_api->on_stream_chat =
            [](const cowriter::ChatRequest&,
               const std::function<void(const cowriter::ChatStreamEvent&)>&,
               const std::atomic<bool>*) {
                return cowriter::EmptyResult::failure(502, "Upstream provider unavailable");
            };

        const auto result = chat_controller.send_message(make_chat_request("proj-err", "Hello"));
        REQUIRE_FALSE(result.ok());
        REQUIRE_FALSE(chat_controller.state_snapshot().streaming);
        REQUIRE(chat_controller.state_snapshot().error_message == "Upstream provider unavailable");

        chat_controller.clear_error();
        REQUIRE_FALSE(chat_controller.state_snapshot().error_message.has_value());
    }

    SECTION("Rejects blank message without calling backend") {
        bool api_called = false;
        fake_api->on_stream_chat =
            [&](const cowriter::ChatRequest&,
                const std::function<void(const cowriter::ChatStreamEvent&)>&,
                const std::atomic<bool>*) {
                api_called = true;
                return cowriter::EmptyResult::success();
            };

        const auto result = chat_controller.send_message(make_chat_request("proj-err", "   \n "));
        REQUIRE_FALSE(result.ok());
        REQUIRE_FALSE(api_called);
    }
}

TEST_CASE("ChatController refreshes stats and clears conversations", "[chat][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ChatController chat_controller(fake_api);

    cowriter::ConversationStats backend_stats;
    backend_stats.total_tokens = 2500;
    backend_stats.prompt_tokens = 1500;
    backend_stats.completion_tokens = 1000;
    backend_stats.tools["search_documents"] = 3;

    fake_api->on_get_conversation_stats = [&](const std::string& project_id) {
        REQUIRE(project_id == "proj-stats");
        return cowriter::ApiResult<cowriter::ConversationStats>::success(backend_stats);
    };

    const auto stats_result = chat_controller.refresh_stats("proj-stats");
    REQUIRE(stats_result.ok());
    REQUIRE(stats_result.value->total_tokens == 2500);
    REQUIRE(chat_controller.cached_stats("proj-stats") == backend_stats);

    std::string deleted_project_id;
    fake_api->on_delete_conversation = [&](const std::string& project_id) {
        deleted_project_id = project_id;
        return cowriter::EmptyResult::success();
    };

    const auto clear_result = chat_controller.clear_conversation("proj-stats");
    REQUIRE(clear_result.ok());
    REQUIRE(deleted_project_id == "proj-stats");
    REQUIRE_FALSE(chat_controller.cached_stats("proj-stats").has_value());

    fake_api->on_delete_conversation = [](const std::string&) {
        return cowriter::EmptyResult::failure(500, "Failed to delete conversation");
    };
    const auto failed_clear = chat_controller.clear_conversation("proj-stats");
    REQUIRE_FALSE(failed_clear.ok());
    REQUIRE(chat_controller.state_snapshot().error_message == "Failed to delete conversation");
}

TEST_CASE("ChatController async streaming refreshes stats and completes cleanly",
          "[chat][controller][async]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ChatController chat_controller(fake_api);

    fake_api->on_stream_chat =
        [](const cowriter::ChatRequest&,
           const std::function<void(const cowriter::ChatStreamEvent&)>& emit_event,
           const std::atomic<bool>*) {
            emit_event(cowriter::AssistantStartEvent{"async-msg", "2026-12-31T10:00:00Z"});
            emit_event(cowriter::AssistantDeltaEvent{"async-msg", "Async response"});
            emit_event(cowriter::StreamDoneEvent{});
            return cowriter::EmptyResult::success();
        };

    cowriter::ConversationStats refreshed_backend_stats;
    refreshed_backend_stats.total_tokens = 420;
    fake_api->on_get_conversation_stats = [&](const std::string&) {
        return cowriter::ApiResult<cowriter::ConversationStats>::success(refreshed_backend_stats);
    };

    CompletionLatch latch;
    bool callback_succeeded = false;
    bool callback_cancelled = true;
    std::optional<cowriter::ConversationStats> callback_stats;
    int events_received = 0;

    const bool dispatched = chat_controller.send_message_async(
        make_chat_request("proj-async", "Ping"),
        [&](const cowriter::ChatStreamEvent&) { ++events_received; },
        [&](const cowriter::EmptyResult& result,
            bool cancelled,
            const std::optional<cowriter::ConversationStats>& stats) {
            callback_succeeded = result.ok();
            callback_cancelled = cancelled;
            callback_stats = stats;
            latch.notify();
        });

    REQUIRE(dispatched);
    REQUIRE(latch.wait_for_completion());
    REQUIRE(callback_succeeded);
    REQUIRE_FALSE(callback_cancelled);
    REQUIRE(events_received == 3);
    REQUIRE(callback_stats.has_value());
    REQUIRE(callback_stats->total_tokens == 420);
    REQUIRE_FALSE(chat_controller.state_snapshot().streaming);
}

TEST_CASE("ChatController maintains incremental history and grouped-reply caches without re-parsing",
          "[chat][controller][cache]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ChatController chat_controller(fake_api);

    cowriter::Project project;
    project.id = "proj-cache";
    project.title = "Quantum Essay";

    cowriter::Message initial_user_message;
    initial_user_message.id = "u1";
    initial_user_message.role = cowriter::Role::User;
    initial_user_message.content = "Outline the introduction.";
    initial_user_message.created_at = "2026-12-31T09:00:00Z";
    project.conversation_items.push_back(initial_user_message);

    cowriter::Message blank_message;
    blank_message.id = "blank-1";
    blank_message.role = cowriter::Role::Assistant;
    blank_message.content = "   \t\n  ";
    blank_message.created_at = "2026-12-31T09:00:01Z";
    project.conversation_items.push_back(blank_message);

    cowriter::Message initial_assistant_message;
    initial_assistant_message.id = "a1";
    initial_assistant_message.role = cowriter::Role::Assistant;
    initial_assistant_message.content = "Here is a three-point outline.";
    initial_assistant_message.created_at = "2026-12-31T09:00:02Z";
    project.conversation_items.push_back(initial_assistant_message);

    // Cold hydration happens once and filters out blank historical messages.
    const auto first_request = chat_controller.build_chat_request(
        project, 1, "openai", "gpt-4.1", "  Expand point one.  ");
    REQUIRE(chat_controller.hydration_count("proj-cache") == 1);
    REQUIRE(first_request.message == "Expand point one.");
    REQUIRE(first_request.history.size() == 2);
    REQUIRE(first_request.history[0].role == cowriter::Role::User);
    REQUIRE(first_request.history[0].content == "Outline the introduction.");
    REQUIRE(first_request.history[1].role == cowriter::Role::Assistant);
    REQUIRE(first_request.history[1].content == "Here is a three-point outline.");

    // Repeated reads and grouped-reply snapshots reuse the cache with zero re-hydration.
    const auto repeated_grouped = chat_controller.grouped_replies_snapshot(project);
    REQUIRE(repeated_grouped.size() == 3);
    REQUIRE(chat_controller.hydration_count("proj-cache") == 1);

    // Record local user message and stream an assistant turn with a source tool call.
    const auto local_user_message =
        cowriter::ChatController::make_local_user_message(first_request.message);
    project.conversation_items.push_back(local_user_message);
    chat_controller.record_local_user_reply(
        project.id, local_user_message, project.conversation_items);

    cowriter::ConversationStats project_stats;
    fake_api->on_stream_chat =
        [](const cowriter::ChatRequest&,
           const std::function<void(const cowriter::ChatStreamEvent&)>& emit_event,
           const std::atomic<bool>*) {
            cowriter::ToolCall source_call;
            source_call.id = "src-1";
            source_call.tool_name = "read_document";
            source_call.status = cowriter::ToolCallStatus::Completed;
            source_call.output = nlohmann::json{
                {"content", "Tunneling probability decays exponentially."},
                {"filename", "quantum.pdf"},
                {"page", 4},
                {"offset", 0},
            };
            emit_event(cowriter::ToolCallEvent{source_call});
            emit_event(cowriter::AssistantStartEvent{"a2", "2026-12-31T09:05:00Z"});
            emit_event(cowriter::AssistantDeltaEvent{"a2", "Point one covers "});
            emit_event(cowriter::AssistantDeltaEvent{"a2", "barrier penetration."});
            emit_event(cowriter::AssistantEndEvent{"a2", "2026-12-31T09:05:02Z"});
            emit_event(cowriter::StreamDoneEvent{});
            return cowriter::EmptyResult::success();
        };

    const auto stream_result = chat_controller.send_message(
        first_request,
        [&](const cowriter::ChatStreamEvent& stream_event) {
            cowriter::ChatController::apply_stream_event(project, project_stats, stream_event);
            chat_controller.sync_conversation_signature(project.id, project.conversation_items);
        });
    REQUIRE(stream_result.ok());

    // Both history and grouped replies updated incrementally without re-hydrating.
    REQUIRE(chat_controller.hydration_count("proj-cache") == 1);
    const auto second_request = chat_controller.build_chat_request(
        project, 1, "openai", "gpt-4.1", "Summarize.");
    REQUIRE(chat_controller.hydration_count("proj-cache") == 1);
    REQUIRE(second_request.history.size() == 4);
    REQUIRE(second_request.history[2].role == cowriter::Role::User);
    REQUIRE(second_request.history[2].content == "Expand point one.");
    REQUIRE(second_request.history[3].role == cowriter::Role::Assistant);
    REQUIRE(second_request.history[3].content == "Point one covers barrier penetration.");

    const auto updated_grouped = chat_controller.grouped_replies_snapshot(project);
    REQUIRE(chat_controller.hydration_count("proj-cache") == 1);
    REQUIRE(updated_grouped.size() == 5);
    REQUIRE(updated_grouped.back().message.id == "a2");
    REQUIRE(updated_grouped.back().message.content == "Point one covers barrier penetration.");
    REQUIRE(updated_grouped.back().message.status == cowriter::MessageStatus::Complete);
    REQUIRE(updated_grouped.back().sources.size() == 1);
    REQUIRE(updated_grouped.back().sources.front().filename == "quantum.pdf");

    // Blank/whitespace-only messages are skipped on explicit append and during streaming.
    REQUIRE_FALSE(chat_controller.append_history_message("proj-cache", cowriter::Role::User, "  \n "));
    REQUIRE(chat_controller.cached_history("proj-cache").size() == 4);

    fake_api->on_stream_chat =
        [](const cowriter::ChatRequest&,
           const std::function<void(const cowriter::ChatStreamEvent&)>& emit_event,
           const std::atomic<bool>*) {
            emit_event(cowriter::AssistantStartEvent{"a3-blank", "2026-12-31T09:06:00Z"});
            emit_event(cowriter::AssistantDeltaEvent{"a3-blank", "   \n\t "});
            emit_event(cowriter::AssistantEndEvent{"a3-blank", "2026-12-31T09:06:01Z"});
            emit_event(cowriter::StreamDoneEvent{});
            return cowriter::EmptyResult::success();
        };
    REQUIRE(chat_controller.send_message(second_request).ok());
    // User prompt "Summarize." appended; blank assistant reply skipped.
    const auto history_after_blank_reply = chat_controller.cached_history("proj-cache");
    REQUIRE(history_after_blank_reply.size() == 5);
    REQUIRE(history_after_blank_reply.back().role == cowriter::Role::User);
    REQUIRE(history_after_blank_reply.back().content == "Summarize.");

    // External backend reload replaces items and triggers a single re-hydration.
    cowriter::Message reloaded_message;
    reloaded_message.id = "server-1";
    reloaded_message.role = cowriter::Role::User;
    reloaded_message.content = "Reloaded from backend.";
    project.conversation_items = {reloaded_message};

    const auto reloaded_request = chat_controller.build_chat_request(
        project, 1, "openai", "gpt-4.1", "Next");
    REQUIRE(chat_controller.hydration_count("proj-cache") == 2);
    REQUIRE(reloaded_request.history.size() == 1);
    REQUIRE(reloaded_request.history.front().content == "Reloaded from backend.");

    // Clearing the conversation invalidates the cached history.
    fake_api->on_delete_conversation = [](const std::string&) {
        return cowriter::EmptyResult::success();
    };
    REQUIRE(chat_controller.clear_conversation("proj-cache").ok());
    REQUIRE(chat_controller.cached_history("proj-cache").empty());
    REQUIRE(chat_controller.hydration_count("proj-cache") == 0);
}

// ── ProviderController tests ─────────────────────────────────────────────────

TEST_CASE("ProviderController refreshes supported providers, connections, and models",
          "[provider][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProviderController provider_controller(fake_api);

    REQUIRE(provider_controller.snapshot().connections.empty());
    REQUIRE_FALSE(provider_controller.has_loaded());

    fake_api->on_list_supported_providers = []() {
        return cowriter::ApiResult<std::vector<cowriter::SupportedProvider>>::success({
            cowriter::SupportedProvider{"openai", "OpenAI", std::nullopt, {"api_key"}, true},
            cowriter::SupportedProvider{"gemini", "Google Gemini", std::nullopt, {"api_key"}, true},
            cowriter::SupportedProvider{"ollama", "Ollama", std::nullopt, {"local"}, true},
        });
    };

    fake_api->on_list_connections = []() {
        return cowriter::ApiResult<std::vector<cowriter::ProviderConnection>>::success({
            make_connection(10, "openai", "Personal OpenAI"),
            make_connection(20, "ollama", "Local Ollama", "http://127.0.0.1:11434"),
        });
    };

    fake_api->on_list_models = [](std::int64_t connection_id) {
        if (connection_id == 10) {
            return cowriter::ApiResult<std::vector<cowriter::ProviderModel>>::success({
                make_model("gpt-4.1", "openai"),
            });
        }
        return cowriter::ApiResult<std::vector<cowriter::ProviderModel>>::success({
            make_model("qwen3:8b", "ollama", std::vector<std::string>{"tools", "completion"}),
        });
    };

    REQUIRE(provider_controller.refresh_all());
    const auto refreshed_snapshot = provider_controller.snapshot();
    REQUIRE(refreshed_snapshot.has_loaded);
    REQUIRE_FALSE(refreshed_snapshot.busy);
    REQUIRE(refreshed_snapshot.supported_providers.size() == 3);
    REQUIRE(refreshed_snapshot.connections.size() == 2);
    REQUIRE(refreshed_snapshot.models_by_connection.at(10).size() == 1);
    REQUIRE(refreshed_snapshot.models_by_connection.at(20).size() == 1);
    REQUIRE(refreshed_snapshot.status_message == "Provider connections refreshed.");
    REQUIRE_FALSE(refreshed_snapshot.error_message.has_value());

    fake_api->on_list_connections = []() {
        return cowriter::ApiResult<std::vector<cowriter::ProviderConnection>>::failure(
            503, "Backend unreachable");
    };
    REQUIRE_FALSE(provider_controller.refresh_all());
    REQUIRE(provider_controller.snapshot().error_message == "Backend unreachable");
}

TEST_CASE("ProviderController validates and connects API key providers", "[provider][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProviderController provider_controller(fake_api);

    bool connect_called = false;
    cowriter::ConnectProviderInput captured_input;
    std::vector<cowriter::ProviderConnection> stored_connections;

    fake_api->on_connect_provider = [&](const cowriter::ConnectProviderInput& input) {
        connect_called = true;
        captured_input = input;
        const auto new_connection = make_connection(101, input.provider_id, "API Key");
        stored_connections = {new_connection};
        cowriter::ConnectResult connect_result;
        connect_result.connected = new_connection;
        return cowriter::ApiResult<cowriter::ConnectResult>::success(connect_result);
    };
    fake_api->on_list_connections = [&]() {
        return cowriter::ApiResult<std::vector<cowriter::ProviderConnection>>::success(
            stored_connections);
    };
    fake_api->on_list_models = [](std::int64_t connection_id) {
        REQUIRE(connection_id == 101);
        return cowriter::ApiResult<std::vector<cowriter::ProviderModel>>::success({
            make_model("gpt-4.1", "openai"),
        });
    };

    // Blank API key rejected before network call
    const auto blank_result = provider_controller.connect_api_key("openai", "   \t  ");
    REQUIRE_FALSE(blank_result.ok());
    REQUIRE_FALSE(connect_called);
    REQUIRE(provider_controller.snapshot().error_message ==
            "Enter an API key for OpenAI first.");

    // Valid API key trimmed and connected
    const auto success_result = provider_controller.connect_api_key("openai", "  sk-test-123  ");
    REQUIRE(success_result.ok());
    REQUIRE(connect_called);
    REQUIRE(captured_input.provider_id == "openai");
    REQUIRE(captured_input.auth_method == cowriter::ConnectableAuthMethod::ApiKey);
    REQUIRE(captured_input.api_key == "sk-test-123");

    const auto connected_snapshot = provider_controller.snapshot();
    REQUIRE(connected_snapshot.connections.size() == 1);
    REQUIRE(connected_snapshot.models_by_connection.at(101).front().id == "gpt-4.1");
    REQUIRE(connected_snapshot.status_message == "OpenAI connected.");
    REQUIRE_FALSE(connected_snapshot.error_message.has_value());

    // Backend rejection surfaces error message
    fake_api->on_connect_provider = [](const cowriter::ConnectProviderInput&) {
        return cowriter::ApiResult<cowriter::ConnectResult>::failure(401, "Invalid API key");
    };
    const auto failed_result = provider_controller.connect_api_key("gemini", "bad-key");
    REQUIRE_FALSE(failed_result.ok());
    REQUIRE(provider_controller.snapshot().error_message == "Invalid API key");
}

TEST_CASE("ProviderController validates, normalizes, and connects Ollama URLs",
          "[provider][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProviderController provider_controller(fake_api);

    bool connect_called = false;
    cowriter::ConnectProviderInput captured_input;
    std::vector<cowriter::ProviderConnection> stored_connections;

    fake_api->on_connect_provider = [&](const cowriter::ConnectProviderInput& input) {
        connect_called = true;
        captured_input = input;
        const auto ollama_connection =
            make_connection(202, "ollama", "Ollama", input.server_url);
        stored_connections = {ollama_connection};
        cowriter::ConnectResult connect_result;
        connect_result.connected = ollama_connection;
        return cowriter::ApiResult<cowriter::ConnectResult>::success(connect_result);
    };
    fake_api->on_list_connections = [&]() {
        return cowriter::ApiResult<std::vector<cowriter::ProviderConnection>>::success(
            stored_connections);
    };
    fake_api->on_list_models = [](std::int64_t) {
        return cowriter::ApiResult<std::vector<cowriter::ProviderModel>>::success({
            make_model("llama3.2", "ollama", std::vector<std::string>{"tools"}),
        });
    };

    // Empty URL fails validation
    REQUIRE_FALSE(provider_controller.connect_ollama("   ").ok());
    REQUIRE_FALSE(connect_called);
    REQUIRE(provider_controller.snapshot().error_message ==
            "Enter an Ollama server URL (e.g. http://127.0.0.1:11434).");

    // Non-loopback host fails validation
    REQUIRE_FALSE(provider_controller.connect_ollama("http://192.168.1.50:11434").ok());
    REQUIRE_FALSE(connect_called);
    REQUIRE(provider_controller.snapshot().error_message ==
            "Use an Ollama server running on this computer.");

    // URL with path fails validation
    REQUIRE_FALSE(provider_controller.connect_ollama("http://127.0.0.1:11434/api/tags").ok());
    REQUIRE_FALSE(connect_called);
    REQUIRE(provider_controller.snapshot().error_message ==
            "Enter only the server address, without a path, query, or fragment.");

    // Valid URL is normalized before sending to backend
    const auto connect_result =
        provider_controller.connect_ollama("  HTTP://Localhost:11434/  ");
    REQUIRE(connect_result.ok());
    REQUIRE(connect_called);
    REQUIRE(captured_input.provider_id == "ollama");
    REQUIRE(captured_input.auth_method == cowriter::ConnectableAuthMethod::Local);
    REQUIRE(captured_input.server_url == "http://localhost:11434");

    const auto snapshot = provider_controller.snapshot();
    REQUIRE(snapshot.connections.size() == 1);
    REQUIRE(snapshot.status_message == "Ollama connected at http://localhost:11434.");
    REQUIRE_FALSE(snapshot.error_message.has_value());
}

TEST_CASE("ProviderController disconnects providers and resolves fallback model selection",
          "[provider][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProviderController provider_controller(fake_api);

    std::vector<cowriter::ProviderConnection> stored_connections = {
        make_connection(1, "openai", "OpenAI Key"),
        make_connection(2, "gemini", "Gemini Key"),
    };

    fake_api->on_list_connections = [&]() {
        return cowriter::ApiResult<std::vector<cowriter::ProviderConnection>>::success(
            stored_connections);
    };
    fake_api->on_list_models = [](std::int64_t connection_id) {
        if (connection_id == 1) {
            return cowriter::ApiResult<std::vector<cowriter::ProviderModel>>::success({
                make_model("gpt-4.1", "openai"),
            });
        }
        return cowriter::ApiResult<std::vector<cowriter::ProviderModel>>::success({
            make_model("vision-only", "gemini", std::vector<std::string>{"vision"}),
            make_model("gemini-2.5-pro", "gemini", std::vector<std::string>{"tools"}),
        });
    };
    fake_api->on_disconnect_provider = [&](std::int64_t connection_id) {
        if (connection_id == 999) {
            return cowriter::EmptyResult::failure(404, "Connection not found");
        }
        stored_connections.erase(
            std::remove_if(
                stored_connections.begin(),
                stored_connections.end(),
                [connection_id](const cowriter::ProviderConnection& connection) {
                    return connection.id == connection_id;
                }),
            stored_connections.end());
        return cowriter::EmptyResult::success();
    };

    REQUIRE(provider_controller.refresh_all());
    REQUIRE(provider_controller.snapshot().connections.size() == 2);

    // Failed disconnect reports error and keeps connections intact
    REQUIRE_FALSE(provider_controller.disconnect(999));
    REQUIRE(provider_controller.snapshot().error_message == "Connection not found");
    REQUIRE(provider_controller.snapshot().connections.size() == 2);

    // Successful disconnect removes OpenAI and reloads remaining Gemini connection
    REQUIRE(provider_controller.disconnect(1));
    const auto snapshot = provider_controller.snapshot();
    REQUIRE(snapshot.connections.size() == 1);
    REQUIRE(snapshot.connections.front().id == 2);
    REQUIRE(snapshot.status_message == "OpenAI disconnected.");
    REQUIRE_FALSE(snapshot.error_message.has_value());

    // Selection resolver switches from removed connection 1 to connection 2's tool-capable model
    std::optional<std::int64_t> selected_connection_id = 1;
    std::optional<std::string> selected_model_id = "gpt-4.1";
    cowriter::ProviderController::resolve_selected_model(
        snapshot.connections,
        snapshot.models_by_connection,
        std::nullopt,
        selected_connection_id,
        selected_model_id);
    REQUIRE(selected_connection_id == 2);
    REQUIRE(selected_model_id == "gemini-2.5-pro");
}

TEST_CASE("ProviderController async actions validate synchronously and deliver snapshots",
          "[provider][controller][async]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProviderController provider_controller(fake_api);

    // Invalid Ollama URL fails synchronously without dispatching a thread
    REQUIRE_FALSE(provider_controller.connect_ollama_async("not-a-url"));
    REQUIRE(provider_controller.snapshot().error_message == "Enter a valid server URL.");

    fake_api->on_connect_provider = [](const cowriter::ConnectProviderInput& input) {
        cowriter::ConnectResult result;
        result.connected = make_connection(55, input.provider_id, "Local", input.server_url);
        return cowriter::ApiResult<cowriter::ConnectResult>::success(result);
    };
    fake_api->on_list_connections = []() {
        return cowriter::ApiResult<std::vector<cowriter::ProviderConnection>>::success({
            make_connection(55, "ollama", "Local", "http://127.0.0.1:11434"),
        });
    };
    fake_api->on_list_models = [](std::int64_t) {
        return cowriter::ApiResult<std::vector<cowriter::ProviderModel>>::success({
            make_model("qwen3:8b", "ollama"),
        });
    };

    CompletionLatch latch;
    std::string normalized_url_reported;
    std::size_t connections_reported = 0;

    const bool dispatched = provider_controller.connect_ollama_async(
        "http://127.0.0.1:11434/",
        [&](const cowriter::ApiResult<cowriter::ConnectResult>& connect_result,
            const cowriter::ProviderSnapshot& snapshot,
            const std::string& normalized_url) {
            REQUIRE(connect_result.ok());
            normalized_url_reported = normalized_url;
            connections_reported = snapshot.connections.size();
            latch.notify();
        });

    REQUIRE(dispatched);
    REQUIRE(latch.wait_for_completion());
    REQUIRE(normalized_url_reported == "http://127.0.0.1:11434");
    REQUIRE(connections_reported == 1);
    REQUIRE_FALSE(provider_controller.snapshot().busy);
}
