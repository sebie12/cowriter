#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/conversation.hpp"
#include "core/prefs.hpp"
#include "core/providers.hpp"
#include "core/sources.hpp"

namespace {

struct TempDir {
    std::filesystem::path path;

    explicit TempDir(const std::string& tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("cowriter-domain-test-" + tag + "-" + std::to_string(stamp));
        std::filesystem::create_directories(path);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

cowriter::Message make_message(const std::string& id, cowriter::Role role,
                               const std::string& content = "hello") {
    cowriter::Message m;
    m.id = id;
    m.role = role;
    m.content = content;
    m.created_at = "2026-12-13T10:00:00";
    m.status = cowriter::MessageStatus::Complete;
    return m;
}

cowriter::ToolCall make_tool_call(const std::string& id, const std::string& tool,
                                  nlohmann::json output,
                                  cowriter::ToolCallStatus status = cowriter::ToolCallStatus::Completed) {
    cowriter::ToolCall c;
    c.id = id;
    c.tool_name = tool;
    c.input = nlohmann::json{{"text", "energy"}};
    c.output = std::move(output);
    c.status = status;
    c.called_at = "2026-12-13T10:00:00";
    c.finished_at = "2026-12-13T10:00:01";
    return c;
}

cowriter::ProjectDocument make_doc(std::int64_t id) {
    cowriter::ProjectDocument d;
    d.id = id;
    d.filename = "paper-" + std::to_string(id) + ".pdf";
    d.extension = "pdf";
    d.content_type = "application/pdf";
    d.size_bytes = 2048;
    d.created_at = "2026-12-0" + std::to_string(id) + "T10:00:00";
    d.index_status = cowriter::DocumentIndexStatus::Ready;
    d.extraction = "layout-ocr";
    d.page_count = 10;
    return d;
}

}  // namespace

// ── Prefs ────────────────────────────────────────────────────────────────────

TEST_CASE("prefs returns defaults when file is missing or corrupt", "[domain][prefs]") {
    TempDir tmp("missing");
    const auto missing = tmp.path / "does-not-exist" / "prefs.json";
    REQUIRE(cowriter::load_prefs(missing) == cowriter::DesktopPrefs{});

    const auto corrupt = tmp.path / "corrupt.json";
    {
        std::ofstream out(corrupt);
        out << "{ not valid json";
    }
    REQUIRE(cowriter::load_prefs(corrupt) == cowriter::DesktopPrefs{});

    const auto array_json = tmp.path / "array.json";
    {
        std::ofstream out(array_json);
        out << "[1, 2, 3]";
    }
    REQUIRE(cowriter::load_prefs(array_json) == cowriter::DesktopPrefs{});
}

TEST_CASE("prefs saves creates parent dirs and round-trips cleanly", "[domain][prefs]") {
    TempDir tmp("roundtrip");
    const auto nested = tmp.path / "a" / "b" / "desktop-prefs.json";

    cowriter::DesktopPrefs prefs;
    prefs.last_project_id = "proj-42";
    prefs.last_connection_id = 7;
    prefs.last_model_id = "gpt-4.1";
    prefs.appearance = "light";
    prefs.sidebar_collapsed = true;
    prefs.sidebar_ratio = 0.28f;

    REQUIRE(cowriter::save_prefs(prefs, nested));
    REQUIRE(std::filesystem::exists(nested));

    const auto loaded = cowriter::load_prefs(nested);
    REQUIRE(loaded == prefs);
}

TEST_CASE("prefs sanitizes invalid values on load and fails safely on directory target",
          "[domain][prefs]") {
    TempDir tmp("sanitize");
    const auto path = tmp.path / "prefs.json";
    {
        std::ofstream out(path);
        out << R"({
            "last_project_id": "",
            "last_connection_id": -5,
            "last_model_id": "",
            "appearance": "neon",
            "sidebar_collapsed": true,
            "sidebar_ratio": 2.5
        })";
    }

    const auto loaded = cowriter::load_prefs(path);
    REQUIRE(!loaded.last_project_id.has_value());
    REQUIRE(!loaded.last_connection_id.has_value());
    REQUIRE(!loaded.last_model_id.has_value());
    REQUIRE(loaded.appearance == "dark");
    REQUIRE(loaded.sidebar_collapsed);
    REQUIRE(loaded.sidebar_ratio == 0.21f);

    REQUIRE(!cowriter::save_prefs(loaded, tmp.path));
}

// ── Conversation ─────────────────────────────────────────────────────────────

TEST_CASE("tool_activity_phrase maps known tools and fallback", "[domain][conversation]") {
    using cowriter::conversation::tool_activity_phrase;

    REQUIRE(tool_activity_phrase(make_tool_call("1", "read_file", nullptr)) ==
            "Reading your project files\xE2\x80\xA6");
    REQUIRE(tool_activity_phrase(make_tool_call("2", "list_files", nullptr)) ==
            "Looking at your project's folder\xE2\x80\xA6");
    REQUIRE(tool_activity_phrase(make_tool_call("3", "find_in_documents", nullptr)) ==
            "Looking through your documents\xE2\x80\xA6");
    REQUIRE(tool_activity_phrase(make_tool_call("4", "search_documents", nullptr)) ==
            "Searching your sources for related ideas\xE2\x80\xA6");
    REQUIRE(tool_activity_phrase(make_tool_call("5", "read_document", nullptr)) ==
            "Reading the source\xE2\x80\xA6");
    REQUIRE(tool_activity_phrase(make_tool_call("6", "save_memory", nullptr)) ==
            "Saving this to the project's memories\xE2\x80\xA6");
    REQUIRE(tool_activity_phrase(make_tool_call("7", "update_project_settings", nullptr)) ==
            "Updating the project settings\xE2\x80\xA6");
    REQUIRE(tool_activity_phrase(make_tool_call("8", "unknown_tool", nullptr)) ==
            "Working on it\xE2\x80\xA6");
}

TEST_CASE("extract_source_cards parses, classifies, and deduplicates document outputs",
          "[domain][conversation]") {
    const nlohmann::json hit_passage = {
        {"text", "Energy conservation holds in closed systems."},
        {"filename", "physics.pdf"},
        {"document_id", 4},
        {"offset", 1},
        {"pages", "3-4"},
    };
    const nlohmann::json hit_formula = {
        {"text", "$$E = mc^2$$ (2)"},
        {"filename", "physics.pdf"},
        {"document_id", 4},
        {"offset", 2},
        {"pages", "5"},
    };
    const nlohmann::json hit_table = {
        {"text", "| col1 | col2 |"},
        {"filename", "physics.pdf"},
        {"document_id", 4},
        {"offset", 3},
        {"pages", "6"},
        {"kind", "table"},
    };

    const auto find_call = make_tool_call(
        "t1", "find_in_documents",
        nlohmann::json{{"results", nlohmann::json::array({hit_passage, hit_formula, hit_table})},
                       {"note", "Top matches"}});

    // Duplicate hit encoded as a JSON string output (as returned by some backends)
    const auto dup_search = make_tool_call(
        "t2", "search_documents",
        nlohmann::json{{"results", nlohmann::json::array({hit_passage})}}.dump());

    const auto read_call = make_tool_call(
        "t3", "read_document",
        nlohmann::json{{"content", "Full page excerpt"},
                       {"filename", "notes.pdf"},
                       {"page", 7},
                       {"offset", 100}});

    const auto running_call = make_tool_call(
        "t4", "read_document",
        nlohmann::json{{"content", "Still running"}, {"filename", "draft.pdf"}, {"page", 1}},
        cowriter::ToolCallStatus::Running);

    const auto non_source = make_tool_call("t5", "list_files", nlohmann::json{{"files", {"a.md"}}});

    const auto cards = cowriter::conversation::extract_source_cards(
        {find_call, dup_search, read_call, running_call, non_source});

    REQUIRE(cards.size() == 4);

    REQUIRE(cards[0].filename == "physics.pdf");
    REQUIRE(cards[0].pages == "pp. 3\xE2\x80\x93" "4");
    REQUIRE(cards[0].kind == "Passage");
    REQUIRE(cards[0].excerpt == "Energy conservation holds in closed systems.");
    REQUIRE(cards[0].note == std::optional<std::string>("Top matches"));

    REQUIRE(cards[1].kind == "Formula");
    REQUIRE(cards[1].pages == "p. 5");

    REQUIRE(cards[2].kind == "Table");
    REQUIRE(cards[2].pages == "p. 6");

    REQUIRE(cards[3].filename == "notes.pdf");
    REQUIRE(cards[3].pages == "p. 7");
    REQUIRE(cards[3].kind == "Reading");
    REQUIRE(cards[3].excerpt == "Full page excerpt");
}

TEST_CASE("group_conversation folds tool calls and sources under assistant replies",
          "[domain][conversation]") {
    const auto find_call = make_tool_call(
        "t1", "find_in_documents",
        nlohmann::json{{"results",
                        nlohmann::json::array({{{"text", "Passage one"},
                                                {"filename", "a.pdf"},
                                                {"document_id", 1},
                                                {"offset", 10},
                                                {"pages", "2"}}})}});
    const auto list_call = make_tool_call("t2", "list_files", nlohmann::json::object());

    std::vector<cowriter::ConversationItem> items = {
        make_message("u1", cowriter::Role::User, "Find evidence"),
        find_call,
        list_call,
        make_message("a1", cowriter::Role::Assistant, "Here is what I found."),
    };

    const auto grouped = cowriter::conversation::group_conversation(items);
    REQUIRE(grouped.size() == 2);
    REQUIRE(grouped[0].message.id == "u1");
    REQUIRE(grouped[0].tool_calls.empty());
    REQUIRE(grouped[0].sources.empty());

    REQUIRE(grouped[1].message.id == "a1");
    REQUIRE(grouped[1].tool_calls.size() == 2);
    REQUIRE(grouped[1].sources.size() == 1);
    REQUIRE(grouped[1].sources[0].filename == "a.pdf");

    // Trailing tool calls after an assistant reply settle onto that reply
    const auto read_call = make_tool_call(
        "t3", "read_document",
        nlohmann::json{{"content", "Follow-up"}, {"filename", "b.pdf"}, {"page", 9}});
    items.push_back(read_call);
    const auto grouped_trailing = cowriter::conversation::group_conversation(items);
    REQUIRE(grouped_trailing.size() == 2);
    REQUIRE(grouped_trailing[1].tool_calls.size() == 3);
    REQUIRE(grouped_trailing[1].sources.size() == 2);

    // Tool calls without any assistant message yet stay visible in a synthetic assistant block
    const std::vector<cowriter::ConversationItem> pending_turn = {
        make_message("u2", cowriter::Role::User, "Search"),
        find_call,
    };
    const auto grouped_pending = cowriter::conversation::group_conversation(pending_turn);
    REQUIRE(grouped_pending.size() == 2);
    REQUIRE(grouped_pending[1].message.role == cowriter::Role::Assistant);
    REQUIRE(grouped_pending[1].tool_calls.size() == 1);
    REQUIRE(grouped_pending[1].sources.size() == 1);
}

TEST_CASE("format_token_count formats compact numbers", "[domain][conversation]") {
    using cowriter::conversation::format_token_count;

    REQUIRE(format_token_count(0) == "0");
    REQUIRE(format_token_count(999) == "999");
    REQUIRE(format_token_count(1000) == "1K");
    REQUIRE(format_token_count(1200) == "1.2K");
    REQUIRE(format_token_count(12345) == "12.3K");
    REQUIRE(format_token_count(150000) == "150K");
    REQUIRE(format_token_count(999950) == "1M");
    REQUIRE(format_token_count(2000000) == "2M");
    REQUIRE(format_token_count(3400000) == "3.4M");
    REQUIRE(format_token_count(1500000000) == "1.5B");

    using cowriter::conversation::title_from_message;
    REQUIRE(title_from_message("   ") == "Untitled project");
    REQUIRE(title_from_message("  What   is energy? ") == "What is energy?");
    REQUIRE(title_from_message(std::string(50, 'a')) == std::string(42, 'a') + "...");
}

// ── Sources ──────────────────────────────────────────────────────────────────

TEST_CASE("document_heading formats title, authors, year, and filename fallback",
          "[domain][sources]") {
    using cowriter::sources::document_heading;

    auto d = make_doc(1);
    REQUIRE(document_heading(d) == "paper-1.pdf");

    d.title = "   ";
    REQUIRE(document_heading(d) == "paper-1.pdf");

    d.title = "Remote teaching";
    REQUIRE(document_heading(d) == "Remote teaching");

    d.year = 2021;
    REQUIRE(document_heading(d) == "Remote teaching (2021)");

    d.authors = {"Maria Assun\xC3\xA7\xC3\xA3o Flores", "Sim\xC3\xA3o, Ana"};
    REQUIRE(document_heading(d) ==
            "Remote teaching \xE2\x80\x94 Flores & Sim\xC3\xA3o (2021)");

    d.authors.push_back("C. Pereira");
    REQUIRE(document_heading(d) ==
            "Remote teaching \xE2\x80\x94 Flores et al. (2021)");

    d.title = std::nullopt;
    REQUIRE(document_heading(d) == "Flores et al. (2021)");
}

TEST_CASE("document_status_label and format_file_size handle all states", "[domain][sources]") {
    using cowriter::sources::document_status_label;
    using cowriter::sources::format_file_size;

    auto d = make_doc(1);
    d.index_status = cowriter::DocumentIndexStatus::Pending;
    REQUIRE(document_status_label(d) == "Queued");

    d.index_status = cowriter::DocumentIndexStatus::Extracting;
    d.pages_done = 4;
    d.page_count = 10;
    REQUIRE(document_status_label(d) == "Reading p. 5 of 10");

    d.page_count = std::nullopt;
    REQUIRE(document_status_label(d) == "Reading\xE2\x80\xA6");

    d.index_status = cowriter::DocumentIndexStatus::Ready;
    d.extraction = "layout-ocr";
    REQUIRE(document_status_label(d) == "Ready");

    d.extraction = "text-layer";
    REQUIRE(document_status_label(d) == "Ready, tables flattened");

    d.index_status = cowriter::DocumentIndexStatus::Failed;
    REQUIRE(document_status_label(d) == "Couldn't be read");

    REQUIRE(format_file_size(-5) == "0 B");
    REQUIRE(format_file_size(0) == "0 B");
    REQUIRE(format_file_size(512) == "512 B");
    REQUIRE(format_file_size(2048) == "2.0 KB");
    REQUIRE(format_file_size(30LL * 1024 * 1024) == "30 MB");
    REQUIRE(format_file_size(2LL * 1024 * 1024 * 1024) == "2.0 GB");
}

TEST_CASE("filter_and_sort filters case-insensitively and sorts by each SortOrder",
          "[domain][sources]") {
    using cowriter::sources::filter_and_sort;
    using cowriter::sources::SortOrder;

    auto d1 = make_doc(1);
    d1.title = "Zebra Ecology";
    d1.authors = {"Ada Lovelace"};
    d1.year = 2020;
    d1.index_status = cowriter::DocumentIndexStatus::Ready;

    auto d2 = make_doc(2);
    d2.title = "Alpha Physics";
    d2.authors = {"Grace Hopper"};
    d2.year = 2024;
    d2.index_status = cowriter::DocumentIndexStatus::Failed;

    auto d3 = make_doc(3);
    d3.filename = "midterm_notes.pdf";
    d3.index_status = cowriter::DocumentIndexStatus::Extracting;

    auto d4 = make_doc(4);
    d4.title = "Beta Chemistry";
    d4.index_status = cowriter::DocumentIndexStatus::Pending;

    const std::vector<cowriter::ProjectDocument> docs = {d1, d2, d3, d4};

    const auto newest = filter_and_sort(docs, "", SortOrder::NewestFirst);
    REQUIRE(newest.size() == 4);
    REQUIRE(newest[0].id == 4);
    REQUIRE(newest[1].id == 3);
    REQUIRE(newest[2].id == 2);
    REQUIRE(newest[3].id == 1);

    const auto by_name = filter_and_sort(docs, "   ", SortOrder::NameAsc);
    REQUIRE(by_name[0].id == 2);  // Alpha Physics
    REQUIRE(by_name[1].id == 4);  // Beta Chemistry
    REQUIRE(by_name[2].id == 3);  // midterm_notes.pdf
    REQUIRE(by_name[3].id == 1);  // Zebra Ecology

    const auto by_status = filter_and_sort(docs, "", SortOrder::Status);
    REQUIRE(by_status[0].id == 2);  // Failed
    REQUIRE(by_status[1].id == 3);  // Extracting
    REQUIRE(by_status[2].id == 4);  // Pending
    REQUIRE(by_status[3].id == 1);  // Ready

    // Case-insensitive query across title, author, year, filename
    REQUIRE(filter_and_sort(docs, "ALPHA", SortOrder::NewestFirst).size() == 1);
    REQUIRE(filter_and_sort(docs, "lovelace", SortOrder::NewestFirst)[0].id == 1);
    REQUIRE(filter_and_sort(docs, "2024", SortOrder::NewestFirst)[0].id == 2);
    REQUIRE(filter_and_sort(docs, "MIDTERM", SortOrder::NewestFirst)[0].id == 3);
    REQUIRE(filter_and_sort(docs, "nonexistent", SortOrder::NewestFirst).empty());

    using cowriter::sources::has_accepted_extension;
    REQUIRE(has_accepted_extension("paper.PDF"));
    REQUIRE(has_accepted_extension("notes.md"));
    REQUIRE(!has_accepted_extension("image.png"));
}

// ── Providers ────────────────────────────────────────────────────────────────

TEST_CASE("provider_display_name maps supported providers", "[domain][providers]") {
    using cowriter::providers::provider_display_name;

    REQUIRE(provider_display_name("openai") == "OpenAI");
    REQUIRE(provider_display_name("OpenAI") == "OpenAI");
    REQUIRE(provider_display_name("gemini") == "Google Gemini");
    REQUIRE(provider_display_name("google") == "Google Gemini");
    REQUIRE(provider_display_name("ollama") == "Ollama");
    REQUIRE(provider_display_name("custom_provider") == "custom_provider");
}

TEST_CASE("validate_ollama_url and normalize_ollama_url enforce loopback HTTP(S)",
          "[domain][providers]") {
    using cowriter::providers::normalize_ollama_url;
    using cowriter::providers::validate_ollama_url;

    REQUIRE(!validate_ollama_url("http://127.0.0.1:11434").has_value());
    REQUIRE(!validate_ollama_url("http://localhost:11434/").has_value());
    REQUIRE(!validate_ollama_url("HTTPS://[::1]:8080").has_value());
    REQUIRE(!validate_ollama_url("http://127.1.2.3").has_value());

    REQUIRE(validate_ollama_url("ftp://127.0.0.1") == "Use an HTTP or HTTPS URL.");
    REQUIRE(validate_ollama_url("http://u:p@127.0.0.1") ==
            "Do not include credentials in the server URL.");
    REQUIRE(validate_ollama_url("http://192.168.1.4:11434") ==
            "Use an Ollama server running on this computer.");
    REQUIRE(validate_ollama_url("http://127.0.0.256") ==
            "Use an Ollama server running on this computer.");
    REQUIRE(validate_ollama_url("http://127.0.0.1:11434/api") ==
            "Enter only the server address, without a path, query, or fragment.");
    REQUIRE(validate_ollama_url("127.0.0.1:11434") == "Enter a valid server URL.");
    REQUIRE(validate_ollama_url("http://127.0.0.1:99999") == "Enter a valid server URL.");
    REQUIRE(validate_ollama_url("") == "Enter a valid server URL.");

    REQUIRE(normalize_ollama_url("") == "http://127.0.0.1:11434");
    REQUIRE(normalize_ollama_url("   ") == "http://127.0.0.1:11434");
    REQUIRE(normalize_ollama_url("  HTTP://Localhost:11434/// ") == "http://localhost:11434");
    REQUIRE(normalize_ollama_url("127.0.0.1:11434/") == "http://127.0.0.1:11434");
    REQUIRE(normalize_ollama_url("HTTPS://[::1]:8080/") == "https://[::1]:8080");
}

TEST_CASE("filter_chat_models and format_model_label filter by tools and format sizes",
          "[domain][providers]") {
    using cowriter::providers::filter_chat_models;
    using cowriter::providers::format_model_label;

    cowriter::ProviderModel gpt;
    gpt.id = "gpt-4.1";
    gpt.name = "GPT-4.1";
    gpt.provider_id = "openai";

    cowriter::ProviderModel qwen;
    qwen.id = "qwen3:8b";
    qwen.name = "Qwen 3";
    qwen.provider_id = "ollama";
    qwen.capabilities = std::vector<std::string>{"tools", "completion"};
    qwen.parameter_size = "8B";

    cowriter::ProviderModel ocr;
    ocr.id = "hf.co/PaddlePaddle/PaddleOCR-VL:q4";
    ocr.provider_id = "ollama";
    ocr.capabilities = std::vector<std::string>{"vision"};
    ocr.parameter_size = "0.9B";

    const auto chat = filter_chat_models({gpt, qwen, ocr});
    REQUIRE(chat.size() == 2);
    REQUIRE(chat[0].id == "gpt-4.1");
    REQUIRE(chat[1].id == "qwen3:8b");

    REQUIRE(format_model_label(gpt) == "GPT-4.1");
    REQUIRE(format_model_label(qwen) == "Qwen 3 (8B)");
    REQUIRE(format_model_label(ocr) == "PaddleOCR-VL:q4 (0.9B)");
}
