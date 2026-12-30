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
    std::string key;
    std::optional<std::string> previous;

    explicit EnvGuard(std::string k) : key(std::move(k)) {
        if (const char* v = std::getenv(key.c_str())) {
            previous = std::string(v);
        }
    }
    ~EnvGuard() {
        if (previous.has_value()) {
            setenv(key.c_str(), previous->c_str(), 1);
        } else {
            unsetenv(key.c_str());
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
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) {
            return;
        }
        int opt = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;

        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listen_fd_, 8) != 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
            return;
        }

        socklen_t len = sizeof(addr);
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
            return;
        }
        port_ = ntohs(addr.sin_port);
        running_.store(true);
        worker_ = std::thread([this]() { serve_loop(); });
    }

    ~LoopbackHttpServer() {
        running_.store(false);
        if (listen_fd_ >= 0) {
            ::shutdown(listen_fd_, SHUT_RDWR);
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    bool ready() const { return listen_fd_ >= 0 && port_ != 0; }
    std::string base_url() const { return "http://127.0.0.1:" + std::to_string(port_); }

private:
    static std::size_t parse_content_length(const std::string& headers) {
        const std::string needle = "content-length:";
        std::string lower = headers;
        for (char& ch : lower) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
        const auto pos = lower.find(needle);
        if (pos == std::string::npos) {
            return 0;
        }
        std::size_t i = pos + needle.size();
        while (i < lower.size() && (lower[i] == ' ' || lower[i] == '\t')) {
            ++i;
        }
        std::size_t value = 0;
        while (i < lower.size() && lower[i] >= '0' && lower[i] <= '9') {
            value = value * 10 + static_cast<std::size_t>(lower[i] - '0');
            ++i;
        }
        return value;
    }

    static bool send_all(int fd, std::string_view data) {
        std::size_t sent = 0;
        while (sent < data.size()) {
            const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) {
                return false;
            }
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }

    void serve_loop() {
        while (running_.load()) {
            const int client = ::accept(listen_fd_, nullptr, nullptr);
            if (client < 0) {
                break;
            }

            std::string raw;
            char buf[4096];
            std::size_t header_end = std::string::npos;
            std::size_t content_length = 0;
            while (true) {
                const ssize_t n = ::recv(client, buf, sizeof(buf), 0);
                if (n <= 0) {
                    break;
                }
                raw.append(buf, static_cast<std::size_t>(n));
                if (header_end == std::string::npos) {
                    header_end = raw.find("\r\n\r\n");
                    if (header_end != std::string::npos) {
                        content_length = parse_content_length(raw.substr(0, header_end));
                    }
                }
                if (header_end != std::string::npos &&
                    raw.size() >= header_end + 4 + content_length) {
                    break;
                }
            }

            if (header_end != std::string::npos) {
                CapturedRequest req;
                req.raw_headers = raw.substr(0, header_end);
                req.body = raw.substr(header_end + 4, content_length);
                const auto first_eol = req.raw_headers.find("\r\n");
                const std::string request_line = req.raw_headers.substr(0, first_eol);
                const auto sp1 = request_line.find(' ');
                const auto sp2 = (sp1 != std::string::npos) ? request_line.find(' ', sp1 + 1) : std::string::npos;
                if (sp1 != std::string::npos && sp2 != std::string::npos) {
                    req.method = request_line.substr(0, sp1);
                    req.path = request_line.substr(sp1 + 1, sp2 - sp1 - 1);
                }

                const MockResponse resp = handler_(req);
                if (!resp.streamed_chunks.empty()) {
                    const std::string head =
                        "HTTP/1.1 " + std::to_string(resp.status) + " OK\r\n"
                        "Content-Type: " + resp.content_type + "\r\n"
                        "Connection: close\r\n\r\n";
                    if (send_all(client, head)) {
                        for (const auto& chunk : resp.streamed_chunks) {
                            if (!send_all(client, chunk)) {
                                break;
                            }
                        }
                    }
                } else {
                    const std::string full =
                        "HTTP/1.1 " + std::to_string(resp.status) + " OK\r\n"
                        "Content-Type: " + resp.content_type + "\r\n"
                        "Content-Length: " + std::to_string(resp.body.size()) + "\r\n"
                        "Connection: close\r\n\r\n" +
                        resp.body;
                    send_all(client, full);
                }
            }
            ::close(client);
        }
    }

    Handler handler_;
    int listen_fd_ = -1;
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
    const json raw = {
        {"id", "Google-Gemini"},
        {"name", "Google Gemini"},
        {"description", "Connect with API key or OAuth."},
        {"chat_supported", true},
        {"auth_methods", {"API-Key", "apikey", "OAuth 2.0", "oauth2", "   "}},
    };

    const auto provider = normalize::normalize_supported_provider(raw);
    REQUIRE(provider.id == "google_gemini");
    REQUIRE(provider.name == "Google Gemini");
    REQUIRE(provider.description == "Connect with API key or OAuth.");
    REQUIRE(provider.chat_supported);
    REQUIRE(provider.auth_methods == std::vector<std::string>{"api_key", "oauth"});
}

TEST_CASE("normalize_connection handles all fields and statuses leniently", "[api][normalize]") {
    const json raw = {
        {"id", 4},
        {"provider", "OpenAI"},
        {"auth_method", "API-Key"},
        {"account_label", "OpenAI API key"},
        {"endpoint_url", nullptr},
        {"status", "connected"},
        {"created_at", "2026-08-26T12:00:00Z"},
        {"updated_at", "2026-08-26T12:05:00Z"},
    };

    const auto conn = normalize::normalize_connection(raw);
    REQUIRE(conn.id == 4);
    REQUIRE(conn.provider_id == "openai");
    REQUIRE(conn.auth_type == "api_key");
    REQUIRE(conn.account_label == "OpenAI API key");
    REQUIRE(!conn.endpoint_url.has_value());
    REQUIRE(conn.status == ConnectionStatus::Connected);
    REQUIRE(conn.created_at == "2026-08-26T12:00:00Z");
    REQUIRE(conn.updated_at == "2026-08-26T12:05:00Z");

    const auto fallback = normalize::normalize_connection(json::object());
    REQUIRE(fallback.id == 0);
    REQUIRE(fallback.status == ConnectionStatus::Disconnected);
}

TEST_CASE("normalize_models propagates provider fallback and tool capabilities", "[api][normalize]") {
    const json raw = {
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

    const auto models = normalize::normalize_models(raw);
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
    const json immediate = {
        {"id", 9},
        {"provider", "ollama"},
        {"auth_method", "local"},
        {"account_label", "Local Ollama"},
        {"endpoint_url", "http://127.0.0.1:11434"},
        {"status", "connected"},
    };
    const auto res_conn = normalize::normalize_connect_result(immediate);
    REQUIRE(res_conn.connected.has_value());
    REQUIRE(!res_conn.authorize.has_value());
    REQUIRE(res_conn.connected->id == 9);
    REQUIRE(res_conn.connected->endpoint_url == "http://127.0.0.1:11434");

    const json oauth_start = {
        {"provider", "Google-Gemini"},
        {"status", "connecting"},
        {"attempt_id", "att-123"},
        {"authorization_url", "https://accounts.example.com/auth"},
    };
    const auto res_oauth = normalize::normalize_connect_result(oauth_start);
    REQUIRE(!res_oauth.connected.has_value());
    REQUIRE(res_oauth.authorize.has_value());
    REQUIRE(res_oauth.authorize->provider_id == "google_gemini");
    REQUIRE(res_oauth.authorize->attempt_id == "att-123");
    REQUIRE(res_oauth.authorize->authorization_url == "https://accounts.example.com/auth");
}

TEST_CASE("normalize_oauth_status parses connecting, connected, and error states", "[api][normalize]") {
    const auto pending =
        normalize::normalize_oauth_status({{"provider", "gemini"}, {"status", "connecting"}});
    REQUIRE(pending.provider_id == "gemini");
    REQUIRE(pending.status == OAuthState::Connecting);
    REQUIRE(!pending.error.has_value());

    const auto done =
        normalize::normalize_oauth_status({{"provider", "gemini"}, {"status", "connected"}});
    REQUIRE(done.status == OAuthState::Connected);

    const auto failed = normalize::normalize_oauth_status(
        {{"provider", "gemini"}, {"status", "error"}, {"error", "Authorization denied"}});
    REQUIRE(failed.status == OAuthState::Error);
    REQUIRE(failed.error == "Authorization denied");
}

// ── normalize: project, conversation merging, tool calls, stats ────────────

TEST_CASE("normalize_project merges messages and tool calls stably sorted by timestamp",
          "[api][normalize]") {
    const json raw = {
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

    const auto project = normalize::normalize_project(raw);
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
    const auto& tc = std::get<ToolCall>(project.conversation_items[1]);
    REQUIRE(tc.id == "tool-call-7");
    REQUIRE(tc.provider_call_id == "call_abc");
    REQUIRE(tc.tool_name == "read_file");
    REQUIRE(tc.status == ToolCallStatus::Completed);
    REQUIRE(tc.input["path"] == "main.tex");
    REQUIRE(tc.output["content"] == "Hello");
    REQUIRE(tc.provider == "ollama");
    REQUIRE(tc.model == "qwen3.5:4b");
    REQUIRE(tc.finished_at == "2026-09-19T10:00:02Z");

    REQUIRE(std::holds_alternative<Message>(project.conversation_items[2]));
    REQUIRE(std::get<Message>(project.conversation_items[2]).id == "103");
    REQUIRE(std::get<Message>(project.conversation_items[2]).role == Role::Assistant);
}

TEST_CASE("normalize_project handles missing fields and invalid draft leniently", "[api][normalize]") {
    const json sparse = {
        {"id", 5},
        {"name", "Sparse"},
        {"draft", {{"type", "paragraph"}}},
    };
    const auto project = normalize::normalize_project(sparse);
    REQUIRE(project.id == "5");
    REQUIRE(project.title == "Sparse");
    REQUIRE(!project.path.has_value());
    REQUIRE(!project.settings.has_value());
    REQUIRE(!project.draft.has_value());
    REQUIRE(project.conversation_items.empty());

    const auto non_obj = normalize::normalize_project(json::array());
    REQUIRE(non_obj.id.empty());
}

TEST_CASE("normalize_tool_call covers statuses and id formats", "[api][normalize]") {
    const auto pending = normalize::normalize_tool_call({{"id", "42"}, {"status", "pending"}});
    REQUIRE(pending.id == "tool-call-42");
    REQUIRE(pending.status == ToolCallStatus::Pending);

    const auto prefixed =
        normalize::normalize_tool_call({{"id", "tool-call-9"}, {"status", "failed"}, {"error", "boom"}});
    REQUIRE(prefixed.id == "tool-call-9");
    REQUIRE(prefixed.status == ToolCallStatus::Failed);
    REQUIRE(prefixed.error == "boom");
}

TEST_CASE("normalize_conversation_stats parses totals, models, and tools", "[api][normalize]") {
    const json raw = {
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

    const auto stats = normalize::normalize_conversation_stats(raw);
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
    const json raw_doc = {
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
    const auto doc = normalize::normalize_document(raw_doc);
    REQUIRE(doc.id == 3);
    REQUIRE(doc.filename == "rivers.pdf");
    REQUIRE(doc.index_status == DocumentIndexStatus::Ready);
    REQUIRE(doc.extraction == "layout-ocr");
    REQUIRE(doc.page_count == 12);
    REQUIRE(doc.title == "River Sediment Transport");
    REQUIRE(doc.authors == std::vector<std::string>{"Ada Lovelace", "Alan Turing"});
    REQUIRE(doc.year == 2024);
    REQUIRE(doc.details_source == DetailsSource::File);

    const json raw_mem = {
        {"id", 8},
        {"topic", "Scope"},
        {"content", "Focus on European rivers."},
        {"hidden", true},
        {"created_at", "2026-09-01T11:00:00Z"},
        {"updated_at", nullptr},
    };
    const auto mem = normalize::normalize_memory(raw_mem);
    REQUIRE(mem.id == 8);
    REQUIRE(mem.topic == "Scope");
    REQUIRE(mem.hidden);
    REQUIRE(mem.updated_at == "2026-09-01T11:00:00Z");

    const json raw_cit = {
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
    const auto cit = normalize::normalize_citation(raw_cit);
    REQUIRE(cit.id == 1);
    REQUIRE(cit.document_id == 3);
    REQUIRE(cit.number == 2);
    REQUIRE(cit.page == 4);
    REQUIRE(cit.origin == CitationOrigin::Essay);
    REQUIRE(cit.cite_key == "flores2021");
    REQUIRE(cit.bib_registered);

    const auto bad_page = normalize::normalize_citation({{"page", 0}, {"origin", "draft"}});
    REQUIRE(!bad_page.page.has_value());
    REQUIRE(bad_page.origin == CitationOrigin::Draft);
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
    const std::string wire =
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
    NdjsonStreamParser parser([&events](const ChatStreamEvent& ev) { events.push_back(ev); });

    for (std::size_t i = 0; i < wire.size(); i += 3) {
        parser.feed(std::string_view(wire).substr(i, 3));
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
    NdjsonStreamParser parser([&events](const ChatStreamEvent& ev) { events.push_back(ev); });
    parser.feed("{\"type\":\"error\",\"error\":\"Rate limit exceeded\"}\n");
    parser.finish();

    REQUIRE(events.size() == 1);
    REQUIRE(std::holds_alternative<StreamErrorEvent>(events[0]));
    REQUIRE(std::get<StreamErrorEvent>(events[0]).error == "Rate limit exceeded");

    CowriterApi api("http://127.0.0.1:1");
    ChatRequest req;
    req.project_id = "1";
    req.connection_id = 1;
    req.provider = "openai";
    req.model = "gpt-4.1";
    req.message = "Hello";

    std::atomic<bool> cancel{true};
    const auto res = api.stream_chat(req, [](const ChatStreamEvent&) {}, &cancel);
    REQUIRE(!res.ok());
    REQUIRE(!res.error->is_unreachable());
    REQUIRE(res.error->status_code == 499);
}

TEST_CASE("CowriterApi::upload_document rejects nonexistent file before network call", "[api]") {
    CowriterApi api("http://127.0.0.1:1");
    const auto res = api.upload_document("1", "/nonexistent/cowriter_missing_file_12345.pdf");
    REQUIRE(!res.ok());
    REQUIRE(!res.error->is_unreachable());
    REQUIRE(res.error->status_code == 400);
}

// ── End-to-end libcurl transport tests via loopback mock server ────────────

TEST_CASE("CowriterApi end-to-end HTTP CRUD, streaming, upload, and error handling",
          "[api][http]") {
    CapturedRequest last_req;
    LoopbackHttpServer server([&last_req](const CapturedRequest& req) -> MockResponse {
        last_req = req;
        if (req.method == "GET" && req.path == "/api/projects") {
            return {200, "application/json", R"([{"id":1,"name":"Draft","conversations":[]}])", {}};
        }
        if (req.method == "POST" && req.path == "/api/projects") {
            return {201, "application/json", R"({"id":2,"name":"Created","conversations":[]})", {}};
        }
        if (req.method == "PUT" && req.path == "/api/projects/2") {
            return {200, "application/json", R"({"id":2,"name":"Renamed","conversations":[]})", {}};
        }
        if (req.method == "POST" && req.path == "/api/projects/2/open") {
            return {200, "application/json", R"({"id":2,"name":"Renamed","conversations":[]})", {}};
        }
        if (req.method == "DELETE" && req.path == "/api/projects/2/conversation") {
            return {204, "application/json", "", {}};
        }
        if (req.method == "GET" && req.path == "/api/projects/2/conversation/stats") {
            return {200, "application/json", R"({"total_tokens":50,"prompt_tokens":30,"completion_tokens":20,"models":[],"tools":{},"untracked_replies":0})", {}};
        }
        if (req.method == "POST" && req.path == "/api/chat") {
            const auto body = json::parse(req.body, nullptr, false);
            if (!body.is_discarded() && body.value("model", "") == "bad-model") {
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
        if (req.method == "POST" && req.path == "/api/projects/2/documents") {
            return {201, "application/json", R"({"id":11,"filename":"note.txt","extension":"txt","size_bytes":11,"created_at":"2026-09-19T10:00:00Z","index_status":"pending"})", {}};
        }
        if (req.method == "GET" && req.path == "/api/providers/") {
            return {200, "application/json", R"([{"id":"openai","name":"OpenAI","chat_supported":true,"auth_methods":["api_key"]}])", {}};
        }
        if (req.method == "GET" && req.path == "/api/provider-connections/4/models") {
            return {200, "application/json", R"({"connection_id":4,"provider":"openai","models":[{"id":"gpt-4.1","name":"gpt-4.1"}]})", {}};
        }
        if (req.method == "POST" && req.path == "/api/providers/openai/connect") {
            return {200, "application/json", R"({"id":4,"provider":"openai","auth_method":"api_key","account_label":"OpenAI","status":"connected"})", {}};
        }
        if (req.method == "DELETE" && req.path == "/api/provider-connections/4") {
            return {204, "application/json", "", {}};
        }
        if (req.method == "GET" && req.path == "/api/providers/gemini/oauth/status/att-1") {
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

    CreateProjectInput create_in;
    create_in.name = "Created";
    const auto created = api.create_project(create_in);
    REQUIRE(created.ok());
    REQUIRE(created.value->id == "2");

    ProjectUpdate update_in;
    update_in.title = "Renamed";
    const auto updated = api.update_project("2", update_in);
    REQUIRE(updated.ok());
    REQUIRE(updated.value->title == "Renamed");
    REQUIRE(json::parse(last_req.body) == json{{"name", "Renamed"}});

    REQUIRE(api.mark_project_opened("2").ok());
    REQUIRE(api.delete_conversation("2").ok());

    const auto stats = api.get_conversation_stats("2");
    REQUIRE(stats.ok());
    REQUIRE(stats.value->total_tokens == 50);

    // Chat NDJSON streaming
    ChatRequest chat_req;
    chat_req.project_id = "2";
    chat_req.connection_id = 4;
    chat_req.provider = "openai";
    chat_req.model = "gpt-4.1";
    chat_req.message = "Hi";

    std::vector<ChatStreamEvent> events;
    const auto stream_res = api.stream_chat(
        chat_req, [&events](const ChatStreamEvent& ev) { events.push_back(ev); });
    REQUIRE(stream_res.ok());
    REQUIRE(events.size() == 5);
    REQUIRE(std::get<AssistantDeltaEvent>(events[1]).content == "Hello ");
    REQUIRE(std::get<AssistantDeltaEvent>(events[2]).content == "world");
    REQUIRE(std::holds_alternative<StreamDoneEvent>(events[4]));
    REQUIRE(json::parse(last_req.body)["project_id"] == 2);

    // Pre-stream HTTP 400 error extraction
    chat_req.model = "bad-model";
    const auto bad_stream = api.stream_chat(chat_req, [](const ChatStreamEvent&) {});
    REQUIRE(!bad_stream.ok());
    REQUIRE(bad_stream.error->status_code == 400);
    REQUIRE(bad_stream.error->message == "Unknown model");

    // Mid-stream cancellation via cancel_flag
    chat_req.model = "gpt-4.1";
    std::atomic<bool> cancel{false};
    std::vector<ChatStreamEvent> cancelled_events;
    const auto cancelled_res = api.stream_chat(
        chat_req,
        [&](const ChatStreamEvent& ev) {
            cancelled_events.push_back(ev);
            cancel.store(true, std::memory_order_release);
        },
        &cancel);
    REQUIRE(!cancelled_res.ok());
    REQUIRE(cancelled_res.error->status_code == 499);
    REQUIRE(!cancelled_events.empty());

    // Multipart upload via curl_mime
    const auto tmp_file = std::filesystem::temp_directory_path() / "cowriter_test_upload.txt";
    {
        std::ofstream out(tmp_file);
        out << "hello world";
    }
    const auto uploaded = api.upload_document("2", tmp_file.string());
    std::filesystem::remove(tmp_file);
    REQUIRE(uploaded.ok());
    REQUIRE(uploaded.value->id == 11);
    REQUIRE(uploaded.value->filename == "note.txt");
    REQUIRE(last_req.body.find("name=\"file\"") != std::string::npos);
    REQUIRE(last_req.body.find("hello world") != std::string::npos);

    // Providers, models, connect, disconnect, OAuth
    const auto providers = api.list_supported_providers();
    REQUIRE(providers.ok());
    REQUIRE(providers.value->size() == 1);
    REQUIRE(providers.value->at(0).id == "openai");

    const auto models = api.list_models(4);
    REQUIRE(models.ok());
    REQUIRE(models.value->size() == 1);
    REQUIRE(models.value->at(0).provider_id == "openai");

    ConnectProviderInput conn_in;
    conn_in.provider_id = "openai";
    conn_in.auth_method = ConnectableAuthMethod::ApiKey;
    conn_in.api_key = "sk-test";
    const auto connected = api.connect_provider(conn_in);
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
