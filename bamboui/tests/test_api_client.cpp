#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include "core/api_client.hpp"
#include "core/ndjson.hpp"
#include "core/normalize.hpp"

using namespace cowriter;
using nlohmann::json;

namespace {

struct EnvGuard {
    std::string env_key;
    std::optional<std::string> previous_value;

    explicit EnvGuard(std::string variable_name) : env_key(std::move(variable_name)) {
        if (const char* existing_value = std::getenv(env_key.c_str())) {
            previous_value = std::string(existing_value);
        }
    }
    ~EnvGuard() {
        if (previous_value.has_value()) {
            setenv(env_key.c_str(), previous_value->c_str(), 1);
        } else {
            unsetenv(env_key.c_str());
        }
    }
};

struct CapturedRequest {
    std::string method;
    std::string path;
    std::string raw_headers;
    std::string body;
};

struct MockResponse {
    int status = 200;
    std::string content_type = "application/json";
    std::string body;
    std::vector<std::string> streamed_chunks;
};

// Minimal single-connection-at-a-time loopback HTTP/1.1 mock server for exercising libcurl.
class LoopbackHttpServer {
public:
    using Handler = std::function<MockResponse(const CapturedRequest&)>;

    explicit LoopbackHttpServer(Handler handler) : handler_(std::move(handler)) {
        listen_socket_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_socket_ < 0) {
            return;
        }
        int reuse_address = 1;
        ::setsockopt(listen_socket_, SOL_SOCKET, SO_REUSEADDR, &reuse_address, sizeof(reuse_address));

        sockaddr_in listen_address{};
        listen_address.sin_family = AF_INET;
        listen_address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        listen_address.sin_port = 0;

        if (::bind(
                listen_socket_,
                reinterpret_cast<sockaddr*>(&listen_address),
                sizeof(listen_address)) != 0 ||
            ::listen(listen_socket_, 8) != 0) {
            ::close(listen_socket_);
            listen_socket_ = -1;
            return;
        }

        socklen_t address_length = sizeof(listen_address);
        if (::getsockname(
                listen_socket_,
                reinterpret_cast<sockaddr*>(&listen_address),
                &address_length) != 0) {
            ::close(listen_socket_);
            listen_socket_ = -1;
            return;
        }
        port_ = ntohs(listen_address.sin_port);
        running_.store(true);
        worker_ = std::thread([this]() { serve_loop(); });
    }

    ~LoopbackHttpServer() {
        running_.store(false);
        if (listen_socket_ >= 0) {
            ::shutdown(listen_socket_, SHUT_RDWR);
            ::close(listen_socket_);
            listen_socket_ = -1;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    bool ready() const { return listen_socket_ >= 0 && port_ != 0; }
    std::string base_url() const { return "http://127.0.0.1:" + std::to_string(port_); }

private:
    static std::size_t parse_content_length(const std::string& headers) {
        const std::string needle = "content-length:";
        std::string lowercase_headers = headers;
        for (char& character : lowercase_headers) {
            if (character >= 'A' && character <= 'Z') {
                character = static_cast<char>(character - 'A' + 'a');
            }
        }
        const auto header_position = lowercase_headers.find(needle);
        if (header_position == std::string::npos) {
            return 0;
        }
        std::size_t cursor = header_position + needle.size();
        while (cursor < lowercase_headers.size() &&
               (lowercase_headers[cursor] == ' ' || lowercase_headers[cursor] == '\t')) {
            ++cursor;
        }
        std::size_t content_length = 0;
        while (cursor < lowercase_headers.size() &&
               lowercase_headers[cursor] >= '0' && lowercase_headers[cursor] <= '9') {
            content_length =
                content_length * 10 + static_cast<std::size_t>(lowercase_headers[cursor] - '0');
            ++cursor;
        }
        return content_length;
    }

    static bool send_all(int socket_fd, std::string_view data) {
        std::size_t bytes_sent_total = 0;
        while (bytes_sent_total < data.size()) {
            const ssize_t bytes_sent = ::send(
                socket_fd,
                data.data() + bytes_sent_total,
                data.size() - bytes_sent_total,
                MSG_NOSIGNAL);
            if (bytes_sent <= 0) {
                return false;
            }
            bytes_sent_total += static_cast<std::size_t>(bytes_sent);
        }
        return true;
    }

    void serve_loop() {
        while (running_.load()) {
            const int client_socket = ::accept(listen_socket_, nullptr, nullptr);
            if (client_socket < 0) {
                break;
            }

            std::string raw_request;
            char receive_buffer[4096];
            std::size_t header_end = std::string::npos;
            std::size_t content_length = 0;
            while (true) {
                const ssize_t bytes_received =
                    ::recv(client_socket, receive_buffer, sizeof(receive_buffer), 0);
                if (bytes_received <= 0) {
                    break;
                }
                raw_request.append(receive_buffer, static_cast<std::size_t>(bytes_received));
                if (header_end == std::string::npos) {
                    header_end = raw_request.find("\r\n\r\n");
                    if (header_end != std::string::npos) {
                        content_length = parse_content_length(raw_request.substr(0, header_end));
                    }
                }
                if (header_end != std::string::npos &&
                    raw_request.size() >= header_end + 4 + content_length) {
                    break;
                }
            }

            if (header_end != std::string::npos) {
                CapturedRequest request;
                request.raw_headers = raw_request.substr(0, header_end);
                request.body = raw_request.substr(header_end + 4, content_length);
                const auto first_line_end = request.raw_headers.find("\r\n");
                const std::string request_line = request.raw_headers.substr(0, first_line_end);
                const auto first_space = request_line.find(' ');
                const auto second_space = (first_space != std::string::npos)
                                              ? request_line.find(' ', first_space + 1)
                                              : std::string::npos;
                if (first_space != std::string::npos && second_space != std::string::npos) {
                    request.method = request_line.substr(0, first_space);
                    request.path =
                        request_line.substr(first_space + 1, second_space - first_space - 1);
                }

                const MockResponse response = handler_(request);
                if (!response.streamed_chunks.empty()) {
                    const std::string response_head =
                        "HTTP/1.1 " + std::to_string(response.status) + " OK\r\n"
                        "Content-Type: " + response.content_type + "\r\n"
                        "Connection: close\r\n\r\n";
                    if (send_all(client_socket, response_head)) {
                        for (const auto& chunk : response.streamed_chunks) {
                            if (!send_all(client_socket, chunk)) {
                                break;
                            }
                        }
                    }
                } else {
                    const std::string full_response =
                        "HTTP/1.1 " + std::to_string(response.status) + " OK\r\n"
                        "Content-Type: " + response.content_type + "\r\n"
                        "Content-Length: " + std::to_string(response.body.size()) + "\r\n"
                        "Connection: close\r\n\r\n" +
                        response.body;
                    send_all(client_socket, full_response);
                }
            }
            ::close(client_socket);
        }
    }

    Handler handler_;
    int listen_socket_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::thread worker_;
};

}  // namespace

// ── resolve_api_base_url ───────────────────────────────────────────────────

TEST_CASE("resolve_api_base_url defaults and strips trailing slashes", "[api][config]") {
    EnvGuard guard("COWRITER_API_BASE_URL");

    unsetenv("COWRITER_API_BASE_URL");
    REQUIRE(resolve_api_base_url() == "http://127.0.0.1:5000");

    setenv("COWRITER_API_BASE_URL", "   ", 1);
    REQUIRE(resolve_api_base_url() == "http://127.0.0.1:5000");

    setenv("COWRITER_API_BASE_URL", "http://localhost:8080///", 1);
    REQUIRE(resolve_api_base_url() == "http://localhost:8080");

    setenv("COWRITER_API_BASE_URL", "  https://api.example.com/v1/  ", 1);
    REQUIRE(resolve_api_base_url() == "https://api.example.com/v1");
}

TEST_CASE("CowriterApi trims trailing slashes from explicit base URL", "[api][config]") {
    CowriterApi api("http://127.0.0.1:5050///");
    REQUIRE(api.base_url() == "http://127.0.0.1:5050");

    CowriterApi empty_api("");
    REQUIRE(empty_api.base_url() == "http://127.0.0.1:5000");
}

// ── normalize: providers, connections, models, OAuth ───────────────────────

TEST_CASE("normalize_provider_id and normalize_auth_method match desktop rules", "[api][normalize]") {
    REQUIRE(normalize::normalize_provider_id("  Google-Gemini ") == "google_gemini");
    REQUIRE(normalize::normalize_provider_id("OpenAI") == "openai");

    REQUIRE(normalize::normalize_auth_method("OAuth 2.0") == "oauth");
    REQUIRE(normalize::normalize_auth_method("oauth2") == "oauth");
    REQUIRE(normalize::normalize_auth_method("API-Key") == "api_key");
    REQUIRE(normalize::normalize_auth_method("apikey") == "api_key");
    REQUIRE(normalize::normalize_auth_method("Local") == "local");
}

TEST_CASE("normalize_supported_provider deduplicates auth methods", "[api][normalize]") {
    const json provider_json = {
        {"id", "Google-Gemini"},
        {"name", "Google Gemini"},
        {"description", "Connect with API key or OAuth."},
        {"chat_supported", true},
        {"auth_methods", {"API-Key", "apikey", "OAuth 2.0", "oauth2", "   "}},
    };

    const auto provider = normalize::normalize_supported_provider(provider_json);
    REQUIRE(provider.id == "google_gemini");
    REQUIRE(provider.name == "Google Gemini");
    REQUIRE(provider.description == "Connect with API key or OAuth.");
    REQUIRE(provider.chat_supported);
    REQUIRE(provider.auth_methods == std::vector<std::string>{"api_key", "oauth"});
}

TEST_CASE("normalize_connection handles all fields and statuses leniently", "[api][normalize]") {
    const json connection_json = {
        {"id", 4},
        {"provider", "OpenAI"},
        {"auth_method", "API-Key"},
        {"account_label", "OpenAI API key"},
        {"endpoint_url", nullptr},
        {"status", "connected"},
        {"created_at", "2026-08-26T12:00:00Z"},
        {"updated_at", "2026-08-26T12:05:00Z"},
    };

    const auto connection = normalize::normalize_connection(connection_json);
    REQUIRE(connection.id == 4);
    REQUIRE(connection.provider_id == "openai");
    REQUIRE(connection.auth_type == "api_key");
    REQUIRE(connection.account_label == "OpenAI API key");
    REQUIRE(!connection.endpoint_url.has_value());
    REQUIRE(connection.status == ConnectionStatus::Connected);
    REQUIRE(connection.created_at == "2026-08-26T12:00:00Z");
    REQUIRE(connection.updated_at == "2026-08-26T12:05:00Z");

    const auto fallback_connection = normalize::normalize_connection(json::object());
    REQUIRE(fallback_connection.id == 0);
    REQUIRE(fallback_connection.status == ConnectionStatus::Disconnected);
}

TEST_CASE("normalize_models propagates provider fallback and tool capabilities", "[api][normalize]") {
    const json models_json = {
        {"connection_id", 7},
        {"provider", "Ollama"},
        {"models",
         {
             {
                 {"id", "qwen3.5:4b"},
                 {"name", "Qwen 3.5 4B"},
                 {"capabilities", {"completion", "tools", "vision"}},
                 {"parameter_size", "4.2B"},
             },
             {
                 {"id", "llava:7b"},
                 {"capabilities", {"completion", "vision"}},
             },
             {
                 {"id", "gpt-4.1"},
                 {"provider", "OpenAI"},
                 {"capabilities", nullptr},
             },
             {{"id", "   "}},
         }},
    };

    const auto models = normalize::normalize_models(models_json);
    REQUIRE(models.size() == 3);

    REQUIRE(models[0].id == "qwen3.5:4b");
    REQUIRE(models[0].name == "Qwen 3.5 4B");
    REQUIRE(models[0].provider_id == "ollama");
    REQUIRE(models[0].parameter_size == "4.2B");
    REQUIRE(models[0].can_use_tools());

    REQUIRE(models[1].id == "llava:7b");
    REQUIRE(models[1].provider_id == "ollama");
    REQUIRE(!models[1].can_use_tools());

    REQUIRE(models[2].id == "gpt-4.1");
    REQUIRE(models[2].provider_id == "openai");
    REQUIRE(!models[2].capabilities.has_value());
    REQUIRE(models[2].can_use_tools());
}

TEST_CASE("normalize_connect_result distinguishes immediate connection and OAuth", "[api][normalize]") {
    const json immediate_json = {
        {"id", 9},
        {"provider", "ollama"},
        {"auth_method", "local"},
        {"account_label", "Local Ollama"},
        {"endpoint_url", "http://127.0.0.1:11434"},
        {"status", "connected"},
    };
    const auto connected_result = normalize::normalize_connect_result(immediate_json);
    REQUIRE(connected_result.connected.has_value());
    REQUIRE(!connected_result.authorize.has_value());
    REQUIRE(connected_result.connected->id == 9);
    REQUIRE(connected_result.connected->endpoint_url == "http://127.0.0.1:11434");

    const json oauth_start_json = {
        {"provider", "Google-Gemini"},
        {"status", "connecting"},
        {"attempt_id", "att-123"},
        {"authorization_url", "https://accounts.example.com/auth"},
    };
    const auto oauth_result = normalize::normalize_connect_result(oauth_start_json);
    REQUIRE(!oauth_result.connected.has_value());
    REQUIRE(oauth_result.authorize.has_value());
    REQUIRE(oauth_result.authorize->provider_id == "google_gemini");
    REQUIRE(oauth_result.authorize->attempt_id == "att-123");
    REQUIRE(oauth_result.authorize->authorization_url == "https://accounts.example.com/auth");
}

TEST_CASE("normalize_oauth_status parses connecting, connected, and error states", "[api][normalize]") {
    const auto pending_status =
        normalize::normalize_oauth_status({{"provider", "gemini"}, {"status", "connecting"}});
    REQUIRE(pending_status.provider_id == "gemini");
    REQUIRE(pending_status.status == OAuthState::Connecting);
    REQUIRE(!pending_status.error.has_value());

    const auto connected_status =
        normalize::normalize_oauth_status({{"provider", "gemini"}, {"status", "connected"}});
    REQUIRE(connected_status.status == OAuthState::Connected);

    const auto failed_status = normalize::normalize_oauth_status(
        {{"provider", "gemini"}, {"status", "error"}, {"error", "Authorization denied"}});
    REQUIRE(failed_status.status == OAuthState::Error);
    REQUIRE(failed_status.error == "Authorization denied");
}

// ── normalize: project, conversation merging, tool calls, stats ────────────

TEST_CASE("normalize_project merges messages and tool calls stably sorted by timestamp",
          "[api][normalize]") {
    const json project_json = {
        {"id", 12},
        {"name", "Thesis"},
        {"description", "Use an academic tone."},
        {"path", "/home/user/thesis"},
        {"path_missing", true},
        {"settings",
         {
             {"tone", "Academic"},
             {"writing_style", "Formal"},
             {"academic_level", "Masters"},
             {"language", "English"},
             {"essay_type", "Argumentative"},
             {"additional_instructions", nullptr},
         }},
        {"prompt_overrides", {{"rules", "Be concise."}, {"ignored_num", 42}}},
        {"draft", {{"type", "doc"}, {"content", json::array()}}},
        {"created_at", "2026-09-19T09:00:00Z"},
        {"updated_at", "2026-09-19T10:05:00Z"},
        {"conversations",
         {{
             {"id", 3},
             {"messages",
              {
                  {
                      {"id", 101},
                      {"role", "user"},
                      {"content", "Check chapter 1"},
                      {"created_at", "2026-09-19T10:00:00Z"},
                  },
                  {
                      {"id", 102},
                      {"role", "system"},
                      {"content", "ignored"},
                      {"created_at", "2026-09-19T10:00:01Z"},
                  },
                  {
                      {"id", 103},
                      {"role", "assistant"},
                      {"content", "I read main.tex."},
                      {"created_at", "2026-09-19T10:00:05Z"},
                  },
              }},
             {"tool_calls",
              {
                  {
                      {"id", 7},
                      {"provider_call_id", "call_abc"},
                      {"tool_name", "read_file"},
                      {"input_data", {{"path", "main.tex"}}},
                      {"output_data", {{"content", "Hello"}}},
                      {"status", "completed"},
                      {"error", nullptr},
                      {"provider", "ollama"},
                      {"model", "qwen3.5:4b"},
                      {"created_at", "2026-09-19T10:00:00Z"},
                      {"completed_at", "2026-09-19T10:00:02Z"},
                  },
              }},
         }}},
    };

    const auto project = normalize::normalize_project(project_json);
    REQUIRE(project.id == "12");
    REQUIRE(project.title == "Thesis");
    REQUIRE(project.path == "/home/user/thesis");
    REQUIRE(project.path_missing);
    REQUIRE(project.writing_context == "Use an academic tone.");
    REQUIRE(project.settings.has_value());
    REQUIRE(project.settings->tone == "Academic");
    REQUIRE(project.settings->additional_instructions.empty());
    REQUIRE(project.prompt_overrides.size() == 1);
    REQUIRE(project.prompt_overrides.at("rules") == "Be concise.");
    REQUIRE(project.draft.has_value());

    REQUIRE(project.conversation_items.size() == 3);
    REQUIRE(std::holds_alternative<Message>(project.conversation_items[0]));
    REQUIRE(std::get<Message>(project.conversation_items[0]).id == "101");
    REQUIRE(std::get<Message>(project.conversation_items[0]).role == Role::User);

    REQUIRE(std::holds_alternative<ToolCall>(project.conversation_items[1]));
    const auto& tool_call = std::get<ToolCall>(project.conversation_items[1]);
    REQUIRE(tool_call.id == "tool-call-7");
    REQUIRE(tool_call.provider_call_id == "call_abc");
    REQUIRE(tool_call.tool_name == "read_file");
    REQUIRE(tool_call.status == ToolCallStatus::Completed);
    REQUIRE(tool_call.input["path"] == "main.tex");
    REQUIRE(tool_call.output["content"] == "Hello");
    REQUIRE(tool_call.provider == "ollama");
    REQUIRE(tool_call.model == "qwen3.5:4b");
    REQUIRE(tool_call.finished_at == "2026-09-19T10:00:02Z");

    REQUIRE(std::holds_alternative<Message>(project.conversation_items[2]));
    REQUIRE(std::get<Message>(project.conversation_items[2]).id == "103");
    REQUIRE(std::get<Message>(project.conversation_items[2]).role == Role::Assistant);
}

TEST_CASE("normalize_project handles missing fields and invalid draft leniently", "[api][normalize]") {
    const json sparse_project_json = {
        {"id", 5},
        {"name", "Sparse"},
        {"draft", {{"type", "paragraph"}}},
    };
    const auto project = normalize::normalize_project(sparse_project_json);
    REQUIRE(project.id == "5");
    REQUIRE(project.title == "Sparse");
    REQUIRE(!project.path.has_value());
    REQUIRE(!project.settings.has_value());
    REQUIRE(!project.draft.has_value());
    REQUIRE(project.conversation_items.empty());

    const auto project_from_array = normalize::normalize_project(json::array());
    REQUIRE(project_from_array.id.empty());
}

TEST_CASE("normalize_tool_call covers statuses and id formats", "[api][normalize]") {
    const auto pending_call = normalize::normalize_tool_call({{"id", "42"}, {"status", "pending"}});
    REQUIRE(pending_call.id == "tool-call-42");
    REQUIRE(pending_call.status == ToolCallStatus::Pending);

    const auto failed_call = normalize::normalize_tool_call(
        {{"id", "tool-call-9"}, {"status", "failed"}, {"error", "boom"}});
    REQUIRE(failed_call.id == "tool-call-9");
    REQUIRE(failed_call.status == ToolCallStatus::Failed);
    REQUIRE(failed_call.error == "boom");
}

TEST_CASE("normalize_conversation_stats parses totals, models, and tools", "[api][normalize]") {
    const json stats_json = {
        {"total_tokens", 76287},
        {"prompt_tokens", 74548},
        {"completion_tokens", 1739},
        {"models",
         {
             {
                 {"provider", "ollama"},
                 {"model", "nemotron-3.5-bolt"},
                 {"calls", 6},
                 {"prompt_tokens", 52959},
                 {"completion_tokens", 872},
                 {"total_tokens", 53831},
                 {"tools", {{"find_in_documents", 1}, {"read_document", 2}}},
             },
             {
                 {"provider", nullptr},
                 {"model", nullptr},
                 {"calls", -3},
                 {"tools", {{"legacy_tool", 4}}},
             },
         }},
        {"tools", {{"find_in_documents", 4}, {"read_document", 1}}},
        {"untracked_replies", 2},
    };

    const auto stats = normalize::normalize_conversation_stats(stats_json);
    REQUIRE(stats.total_tokens == 76287);
    REQUIRE(stats.prompt_tokens == 74548);
    REQUIRE(stats.completion_tokens == 1739);
    REQUIRE(stats.untracked_replies == 2);
    REQUIRE(stats.tools.at("find_in_documents") == 4);
    REQUIRE(stats.models.size() == 2);
    REQUIRE(stats.models[0].provider == "ollama");
    REQUIRE(stats.models[0].model == "nemotron-3.5-bolt");
    REQUIRE(stats.models[0].calls == 6);
    REQUIRE(stats.models[0].tools.at("read_document") == 2);
    REQUIRE(!stats.models[1].provider.has_value());
    REQUIRE(!stats.models[1].model.has_value());
    REQUIRE(stats.models[1].calls == 0);
}

// ── normalize: documents, memories, citations ──────────────────────────────

TEST_CASE("normalize_document, normalize_memory, and normalize_citation", "[api][normalize]") {
    const json document_json = {
        {"id", 3},
        {"filename", "rivers.pdf"},
        {"extension", "pdf"},
        {"content_type", "application/pdf"},
        {"size_bytes", 1048576},
        {"created_at", "2026-09-01T10:00:00Z"},
        {"index_status", "ready"},
        {"index_error", nullptr},
        {"extraction", "layout-ocr"},
        {"pages_done", 12},
        {"page_count", 12},
        {"title", "River Sediment Transport"},
        {"authors", {"Ada Lovelace", "  ", "Alan Turing"}},
        {"year", 2024},
        {"language", "en"},
        {"details_source", "file"},
    };
    const auto document = normalize::normalize_document(document_json);
    REQUIRE(document.id == 3);
    REQUIRE(document.filename == "rivers.pdf");
    REQUIRE(document.index_status == DocumentIndexStatus::Ready);
    REQUIRE(document.extraction == "layout-ocr");
    REQUIRE(document.page_count == 12);
    REQUIRE(document.title == "River Sediment Transport");
    REQUIRE(document.authors == std::vector<std::string>{"Ada Lovelace", "Alan Turing"});
    REQUIRE(document.year == 2024);
    REQUIRE(document.details_source == DetailsSource::File);

    const json memory_json = {
        {"id", 8},
        {"topic", "Scope"},
        {"content", "Focus on European rivers."},
        {"hidden", true},
        {"created_at", "2026-09-01T11:00:00Z"},
        {"updated_at", nullptr},
    };
    const auto memory = normalize::normalize_memory(memory_json);
    REQUIRE(memory.id == 8);
    REQUIRE(memory.topic == "Scope");
    REQUIRE(memory.hidden);
    REQUIRE(memory.updated_at == "2026-09-01T11:00:00Z");

    const json citation_json = {
        {"id", 1},
        {"document_id", 3},
        {"number", 2},
        {"claim", "Rivers carry sediment."},
        {"passage", "During floods..."},
        {"page", 4},
        {"origin", "essay"},
        {"cite_key", "flores2021"},
        {"bib_file", "refs.bib"},
        {"bib_registered", true},
    };
    const auto citation = normalize::normalize_citation(citation_json);
    REQUIRE(citation.id == 1);
    REQUIRE(citation.document_id == 3);
    REQUIRE(citation.number == 2);
    REQUIRE(citation.page == 4);
    REQUIRE(citation.origin == CitationOrigin::Essay);
    REQUIRE(citation.cite_key == "flores2021");
    REQUIRE(citation.bib_registered);

    const auto invalid_page_citation =
        normalize::normalize_citation({{"page", 0}, {"origin", "draft"}});
    REQUIRE(!invalid_page_citation.page.has_value());
    REQUIRE(invalid_page_citation.origin == CitationOrigin::Draft);
}

TEST_CASE("normalize_chat_event rejects incomplete events gracefully", "[api][normalize]") {
    REQUIRE(!normalize::normalize_chat_event(json::array()).has_value());
    REQUIRE(!normalize::normalize_chat_event({{"type", "assistant_start"}}).has_value());
    REQUIRE(!normalize::normalize_chat_event({{"type", "assistant_delta"}, {"id", "a-1"}}).has_value());
    REQUIRE(!normalize::normalize_chat_event({{"type", "tool_call"}, {"tool_call", nullptr}}).has_value());
    REQUIRE(!normalize::normalize_chat_event({{"type", "usage"}, {"provider", "openai"}}).has_value());

    const auto empty_delta =
        normalize::normalize_chat_event({{"type", "assistant_delta"}, {"id", "a-1"}, {"content", ""}});
    REQUIRE(empty_delta.has_value());
    REQUIRE(std::get<AssistantDeltaEvent>(*empty_delta).content.empty());
}

// ── NdjsonStreamParser ─────────────────────────────────────────────────────

TEST_CASE("NdjsonStreamParser parses multi-event streams across arbitrary chunk splits",
          "[api][ndjson]") {
    const std::string wire_stream =
        "\r\n"
        "{\"type\":\"assistant_start\",\"id\":\"a-1\",\"created_at\":\"2026-09-19T10:00:00Z\"}\r\n"
        "{\"type\":\"tool_call\",\"tool_call\":{\"id\":7,\"tool_name\":\"read_file\","
        "\"input_data\":{\"path\":\"main.tex\"},\"output_data\":null,\"status\":\"running\","
        "\"created_at\":\"2026-09-19T10:00:00Z\"}}\n"
        "   \n"
        "{malformed json line that should be skipped}\n"
        "{\"type\":\"unknown_future_event\",\"value\":123}\n"
        "{\"type\":\"assistant_delta\",\"id\":\"a-1\",\"content\":\"Olá \"}\n"
        "{\"type\":\"assistant_delta\",\"id\":\"a-1\",\"content\":\"mundo!\"}\n"
        "{\"type\":\"usage\",\"provider\":\"ollama\",\"model\":\"qwen3.5:4b\","
        "\"prompt_tokens\":120,\"completion_tokens\":null}\n"
        "{\"type\":\"assistant_end\",\"id\":\"a-1\",\"finished_at\":\"2026-09-19T10:00:02Z\"}\n"
        "{\"type\":\"done\"}";

    std::vector<ChatStreamEvent> events;
    NdjsonStreamParser parser([&events](const ChatStreamEvent& event) { events.push_back(event); });

    for (std::size_t offset = 0; offset < wire_stream.size(); offset += 3) {
        parser.feed(std::string_view(wire_stream).substr(offset, 3));
    }
    REQUIRE(events.size() == 6);

    parser.finish();
    REQUIRE(events.size() == 7);
    parser.finish();
    REQUIRE(events.size() == 7);

    REQUIRE(std::holds_alternative<AssistantStartEvent>(events[0]));
    REQUIRE(std::get<AssistantStartEvent>(events[0]).message_id == "a-1");

    REQUIRE(std::holds_alternative<ToolCallEvent>(events[1]));
    REQUIRE(std::get<ToolCallEvent>(events[1]).tool_call.id == "tool-call-7");
    REQUIRE(std::get<ToolCallEvent>(events[1]).tool_call.status == ToolCallStatus::Running);

    REQUIRE(std::holds_alternative<AssistantDeltaEvent>(events[2]));
    REQUIRE(std::get<AssistantDeltaEvent>(events[2]).content == "Olá ");

    REQUIRE(std::holds_alternative<AssistantDeltaEvent>(events[3]));
    REQUIRE(std::get<AssistantDeltaEvent>(events[3]).content == "mundo!");

    REQUIRE(std::holds_alternative<UsageEvent>(events[4]));
    const auto& usage = std::get<UsageEvent>(events[4]).usage;
    REQUIRE(usage.provider == "ollama");
    REQUIRE(usage.model == "qwen3.5:4b");
    REQUIRE(usage.prompt_tokens == 120);
    REQUIRE(!usage.completion_tokens.has_value());

    REQUIRE(std::holds_alternative<AssistantEndEvent>(events[5]));
    REQUIRE(std::get<AssistantEndEvent>(events[5]).finished_at == "2026-09-19T10:00:02Z");

    REQUIRE(std::holds_alternative<StreamDoneEvent>(events[6]));
}

TEST_CASE("NdjsonStreamParser emits StreamErrorEvent and handles pre-cancelled stream_chat",
          "[api][ndjson]") {
    std::vector<ChatStreamEvent> events;
    NdjsonStreamParser parser([&events](const ChatStreamEvent& event) { events.push_back(event); });
    parser.feed("{\"type\":\"error\",\"error\":\"Rate limit exceeded\"}\n");
    parser.finish();

    REQUIRE(events.size() == 1);
    REQUIRE(std::holds_alternative<StreamErrorEvent>(events[0]));
    REQUIRE(std::get<StreamErrorEvent>(events[0]).error == "Rate limit exceeded");

    CowriterApi api("http://127.0.0.1:1");
    ChatRequest chat_request;
    chat_request.project_id = "1";
    chat_request.connection_id = 1;
    chat_request.provider = "openai";
    chat_request.model = "gpt-4.1";
    chat_request.message = "Hello";

    std::atomic<bool> cancel_flag{true};
    const auto stream_result =
        api.stream_chat(chat_request, [](const ChatStreamEvent&) {}, &cancel_flag);
    REQUIRE(!stream_result.ok());
    REQUIRE(!stream_result.error->is_unreachable());
    REQUIRE(stream_result.error->status_code == 499);
}

TEST_CASE("CowriterApi::upload_document rejects nonexistent file before network call", "[api]") {
    CowriterApi api("http://127.0.0.1:1");
    const auto upload_result =
        api.upload_document("1", "/nonexistent/cowriter_missing_file_12345.pdf");
    REQUIRE(!upload_result.ok());
    REQUIRE(!upload_result.error->is_unreachable());
    REQUIRE(upload_result.error->status_code == 400);
}

// ── End-to-end libcurl transport tests via loopback mock server ────────────

TEST_CASE("CowriterApi end-to-end HTTP CRUD, streaming, upload, and error handling",
          "[api][http]") {
    CapturedRequest last_request;
    LoopbackHttpServer server([&last_request](const CapturedRequest& request) -> MockResponse {
        last_request = request;
        if (request.method == "GET" && request.path == "/api/projects") {
            return {200, "application/json", R"([{"id":1,"name":"Draft","conversations":[]}])", {}};
        }
        if (request.method == "POST" && request.path == "/api/projects") {
            return {201, "application/json", R"({"id":2,"name":"Created","conversations":[]})", {}};
        }
        if (request.method == "PUT" && request.path == "/api/projects/2") {
            return {200, "application/json", R"({"id":2,"name":"Renamed","conversations":[]})", {}};
        }
        if (request.method == "DELETE" && request.path == "/api/projects/2") {
            return {200, "application/json", R"({"message":"Project deleted successfully."})", {}};
        }
        if (request.method == "POST" && request.path == "/api/projects/2/open") {
            return {200, "application/json", R"({"id":2,"name":"Renamed","conversations":[]})", {}};
        }
        if (request.method == "DELETE" && request.path == "/api/projects/2/conversation") {
            return {204, "application/json", "", {}};
        }
        if (request.method == "GET" && request.path == "/api/projects/2/conversation/stats") {
            return {200, "application/json", R"({"total_tokens":50,"prompt_tokens":30,"completion_tokens":20,"models":[],"tools":{},"untracked_replies":0})", {}};
        }
        if (request.method == "POST" && request.path == "/api/chat") {
            const auto request_json = json::parse(request.body, nullptr, false);
            if (!request_json.is_discarded() && request_json.value("model", "") == "bad-model") {
                return {400, "application/json", R"({"error":"Unknown model"})", {}};
            }
            return {
                200,
                "application/x-ndjson",
                "",
                {
                    "{\"type\":\"assistant_start\",\"id\":\"m-1\",\"created_at\":\"2026-09-19T10:00:00Z\"}\n",
                    "{\"type\":\"assistant_delta\",\"id\":\"m-1\",\"content\":\"Hello \"}",
                    "\n{\"type\":\"assistant_delta\",\"id\":\"m-1\",\"content\":\"world\"}\n",
                    "{\"type\":\"assistant_end\",\"id\":\"m-1\",\"finished_at\":\"2026-09-19T10:00:01Z\"}\n",
                    "{\"type\":\"done\"}\n",
                },
            };
        }
        if (request.method == "POST" && request.path == "/api/projects/2/documents") {
            return {201, "application/json", R"({"id":11,"filename":"note.txt","extension":"txt","size_bytes":11,"created_at":"2026-09-19T10:00:00Z","index_status":"pending"})", {}};
        }
        if (request.method == "PUT" && request.path == "/api/projects/2/documents/11/details") {
            return {200, "application/json", R"({"id":11,"filename":"note.txt","extension":"txt","size_bytes":11,"created_at":"2026-09-19T10:00:00Z","index_status":"ready","title":"Edited Title","authors":["Ada Lovelace"],"year":1843,"language":"en","details_source":"user"})", {}};
        }
        if (request.method == "POST" && request.path == "/api/projects/2/documents/11/open") {
            return {204, "application/json", "", {}};
        }
        if (request.method == "PUT" && request.path == "/api/projects/2/documents/embedding") {
            const auto request_json = json::parse(request.body, nullptr, false);
            if (!request_json.is_discarded() && request_json["connection_id"].is_null()) {
                return {200, "application/json", R"({"state":"off","connection_id":null,"model":null,"embedded":0,"total":0,"error":null})", {}};
            }
            return {200, "application/json", R"({"state":"embedding","connection_id":4,"model":"text-embedding-3-small","embedded":0,"total":5,"error":null})", {}};
        }
        if (request.method == "GET" && request.path == "/api/providers/") {
            return {200, "application/json", R"([{"id":"openai","name":"OpenAI","chat_supported":true,"auth_methods":["api_key"]}])", {}};
        }
        if (request.method == "GET" && request.path == "/api/provider-connections/4/models") {
            return {200, "application/json", R"({"connection_id":4,"provider":"openai","models":[{"id":"gpt-4.1","name":"gpt-4.1"}]})", {}};
        }
        if (request.method == "POST" && request.path == "/api/providers/openai/connect") {
            return {200, "application/json", R"({"id":4,"provider":"openai","auth_method":"api_key","account_label":"OpenAI","status":"connected"})", {}};
        }
        if (request.method == "DELETE" && request.path == "/api/provider-connections/4") {
            return {204, "application/json", "", {}};
        }
        if (request.method == "GET" && request.path == "/api/providers/gemini/oauth/status/att-1") {
            return {200, "application/json", R"({"provider":"gemini","status":"connected"})", {}};
        }
        return {404, "application/json", R"({"error":"Not found"})", {}};
    });

    if (!server.ready()) {
        // Loopback socket bind unavailable in restricted environments.
        return;
    }

    CowriterApi api(server.base_url());

    // Projects CRUD
    const auto projects = api.list_projects();
    REQUIRE(projects.ok());
    REQUIRE(projects.value->size() == 1);
    REQUIRE(projects.value->at(0).title == "Draft");

    CreateProjectInput create_input;
    create_input.name = "Created";
    const auto created = api.create_project(create_input);
    REQUIRE(created.ok());
    REQUIRE(created.value->id == "2");

    ProjectUpdate update_input;
    update_input.title = "Renamed";
    const auto updated = api.update_project("2", update_input);
    REQUIRE(updated.ok());
    REQUIRE(updated.value->title == "Renamed");
    REQUIRE(json::parse(last_request.body) == json{{"name", "Renamed"}});

    REQUIRE(api.mark_project_opened("2").ok());
    REQUIRE(api.delete_project("2").ok());
    REQUIRE(last_request.method == "DELETE");
    REQUIRE(last_request.path == "/api/projects/2");
    REQUIRE(api.delete_conversation("2").ok());

    const auto stats = api.get_conversation_stats("2");
    REQUIRE(stats.ok());
    REQUIRE(stats.value->total_tokens == 50);

    // Chat NDJSON streaming
    ChatRequest chat_request;
    chat_request.project_id = "2";
    chat_request.connection_id = 4;
    chat_request.provider = "openai";
    chat_request.model = "gpt-4.1";
    chat_request.message = "Hi";

    std::vector<ChatStreamEvent> events;
    const auto stream_result = api.stream_chat(
        chat_request, [&events](const ChatStreamEvent& event) { events.push_back(event); });
    REQUIRE(stream_result.ok());
    REQUIRE(events.size() == 5);
    REQUIRE(std::get<AssistantDeltaEvent>(events[1]).content == "Hello ");
    REQUIRE(std::get<AssistantDeltaEvent>(events[2]).content == "world");
    REQUIRE(std::holds_alternative<StreamDoneEvent>(events[4]));
    REQUIRE(json::parse(last_request.body)["project_id"] == 2);

    // Pre-stream HTTP 400 error extraction
    chat_request.model = "bad-model";
    const auto failed_stream = api.stream_chat(chat_request, [](const ChatStreamEvent&) {});
    REQUIRE(!failed_stream.ok());
    REQUIRE(failed_stream.error->status_code == 400);
    REQUIRE(failed_stream.error->message == "Unknown model");

    // Mid-stream cancellation via cancel_flag
    chat_request.model = "gpt-4.1";
    std::atomic<bool> cancel_flag{false};
    std::vector<ChatStreamEvent> cancelled_events;
    const auto cancelled_result = api.stream_chat(
        chat_request,
        [&](const ChatStreamEvent& event) {
            cancelled_events.push_back(event);
            cancel_flag.store(true, std::memory_order_release);
        },
        &cancel_flag);
    REQUIRE(!cancelled_result.ok());
    REQUIRE(cancelled_result.error->status_code == 499);
    REQUIRE(!cancelled_events.empty());

    // Multipart upload via curl_mime
    const auto temp_file_path = std::filesystem::temp_directory_path() / "cowriter_test_upload.txt";
    {
        std::ofstream file_stream(temp_file_path);
        file_stream << "hello world";
    }
    const auto uploaded = api.upload_document("2", temp_file_path.string());
    std::filesystem::remove(temp_file_path);
    REQUIRE(uploaded.ok());
    REQUIRE(uploaded.value->id == 11);
    REQUIRE(uploaded.value->filename == "note.txt");
    REQUIRE(last_request.body.find("name=\"file\"") != std::string::npos);
    REQUIRE(last_request.body.find("hello world") != std::string::npos);

    // Document details update, open, and embedding model selection
    DocumentDetailsInput details_input;
    details_input.title = "Edited Title";
    details_input.authors = std::vector<std::string>{"Ada Lovelace"};
    details_input.year = std::optional<std::int64_t>{std::nullopt};
    details_input.language = std::optional<std::string>{"en"};
    const auto updated_document = api.update_document_details("2", 11, details_input);
    REQUIRE(updated_document.ok());
    REQUIRE(updated_document.value->title == "Edited Title");
    REQUIRE(updated_document.value->authors == std::vector<std::string>{"Ada Lovelace"});
    REQUIRE(updated_document.value->details_source == DetailsSource::User);
    REQUIRE(json::parse(last_request.body) ==
            json{{"title", "Edited Title"},
                 {"authors", json::array({"Ada Lovelace"})},
                 {"year", nullptr},
                 {"language", "en"}});

    REQUIRE(api.open_document("2", 11).ok());
    REQUIRE(last_request.method == "POST");
    REQUIRE(last_request.path == "/api/projects/2/documents/11/open");

    const auto enabled_embedding = api.set_embedding_model("2", 4, "text-embedding-3-small");
    REQUIRE(enabled_embedding.ok());
    REQUIRE(enabled_embedding.value->state == EmbeddingState::Embedding);
    REQUIRE(enabled_embedding.value->connection_id == 4);
    REQUIRE(enabled_embedding.value->model == "text-embedding-3-small");
    REQUIRE(enabled_embedding.value->total == 5);
    REQUIRE(json::parse(last_request.body) ==
            json{{"connection_id", 4}, {"model", "text-embedding-3-small"}});

    const auto disabled_embedding = api.set_embedding_model("2", std::nullopt);
    REQUIRE(disabled_embedding.ok());
    REQUIRE(disabled_embedding.value->state == EmbeddingState::Off);
    REQUIRE(!disabled_embedding.value->connection_id.has_value());
    REQUIRE(json::parse(last_request.body) == json{{"connection_id", nullptr}});

    // Providers, models, connect, disconnect, OAuth
    const auto providers = api.list_supported_providers();
    REQUIRE(providers.ok());
    REQUIRE(providers.value->size() == 1);
    REQUIRE(providers.value->at(0).id == "openai");

    const auto models = api.list_models(4);
    REQUIRE(models.ok());
    REQUIRE(models.value->size() == 1);
    REQUIRE(models.value->at(0).provider_id == "openai");

    ConnectProviderInput connect_input;
    connect_input.provider_id = "openai";
    connect_input.auth_method = ConnectableAuthMethod::ApiKey;
    connect_input.api_key = "sk-test";
    const auto connected = api.connect_provider(connect_input);
    REQUIRE(connected.ok());
    REQUIRE(connected.value->connected.has_value());
    REQUIRE(connected.value->connected->id == 4);

    REQUIRE(api.disconnect_provider(4).ok());

    const auto oauth = api.poll_oauth_status("gemini", "att-1");
    REQUIRE(oauth.ok());
    REQUIRE(oauth.value->status == OAuthState::Connected);

    // 404 error extraction
    const auto missing = api.list_memories("999");
    REQUIRE(!missing.ok());
    REQUIRE(missing.error->status_code == 404);
    REQUIRE(missing.error->message == "Not found");
}
