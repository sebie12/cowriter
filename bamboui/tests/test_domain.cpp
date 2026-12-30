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

struct TemporaryDirectory {
    std::filesystem::path path;

    explicit TemporaryDirectory(const std::string& directory_tag) {
        const auto timestamp_ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("cowriter-domain-test-" + directory_tag + "-" + std::to_string(timestamp_ticks));
        std::filesystem::create_directories(path);
    }

    ~TemporaryDirectory() {
        std::error_code filesystem_error;
        std::filesystem::remove_all(path, filesystem_error);
    }
};

cowriter::Message make_message(const std::string& message_id, cowriter::Role role,
                               const std::string& content = "hello") {
    cowriter::Message message;
    message.id = message_id;
    message.role = role;
    message.content = content;
    message.created_at = "2026-12-13T10:00:00";
    message.status = cowriter::MessageStatus::Complete;
    return message;
}

cowriter::ToolCall make_tool_call(
    const std::string& call_id, const std::string& tool_name, nlohmann::json output,
    cowriter::ToolCallStatus status = cowriter::ToolCallStatus::Completed) {
    cowriter::ToolCall tool_call;
    tool_call.id = call_id;
    tool_call.tool_name = tool_name;
    tool_call.input = nlohmann::json{{"text", "energy"}};
    tool_call.output = std::move(output);
    tool_call.status = status;
    tool_call.called_at = "2026-12-13T10:00:00";
    tool_call.finished_at = "2026-12-13T10:00:01";
    return tool_call;
}

cowriter::ProjectDocument make_document(std::int64_t document_id) {
    cowriter::ProjectDocument document;
    document.id = document_id;
    document.filename = "paper-" + std::to_string(document_id) + ".pdf";
    document.extension = "pdf";
    document.content_type = "application/pdf";
    document.size_bytes = 2048;
    document.created_at = "2026-12-0" + std::to_string(document_id) + "T10:00:00";
    document.index_status = cowriter::DocumentIndexStatus::Ready;
    document.extraction = "layout-ocr";
    document.page_count = 10;
    return document;
}

}  // namespace

// ── Prefs ────────────────────────────────────────────────────────────────────

TEST_CASE("prefs returns defaults when file is missing or corrupt", "[domain][prefs]") {
    TemporaryDirectory temp_directory("missing");
    const auto missing_file = temp_directory.path / "does-not-exist" / "prefs.json";
    REQUIRE(cowriter::load_prefs(missing_file) == cowriter::DesktopPrefs{});

    const auto corrupt_file = temp_directory.path / "corrupt.json";
    {
        std::ofstream output_stream(corrupt_file);
        output_stream << "{ not valid json";
    }
    REQUIRE(cowriter::load_prefs(corrupt_file) == cowriter::DesktopPrefs{});

    const auto array_json_file = temp_directory.path / "array.json";
    {
        std::ofstream output_stream(array_json_file);
        output_stream << "[1, 2, 3]";
    }
    REQUIRE(cowriter::load_prefs(array_json_file) == cowriter::DesktopPrefs{});
}

TEST_CASE("prefs saves creates parent dirs and round-trips cleanly", "[domain][prefs]") {
    TemporaryDirectory temp_directory("roundtrip");
    const auto nested_file = temp_directory.path / "nested" / "config" / "desktop-prefs.json";

    cowriter::DesktopPrefs preferences;
    preferences.last_project_id = "proj-42";
    preferences.last_connection_id = 7;
    preferences.last_model_id = "gpt-4.1";
    preferences.appearance = "light";
    preferences.sidebar_collapsed = true;
    preferences.sidebar_ratio = 0.28f;

    REQUIRE(cowriter::save_prefs(preferences, nested_file));
    REQUIRE(std::filesystem::exists(nested_file));

    const auto loaded_preferences = cowriter::load_prefs(nested_file);
    REQUIRE(loaded_preferences == preferences);
}

TEST_CASE("prefs sanitizes invalid values on load and fails safely on directory target",
          "[domain][prefs]") {
    TemporaryDirectory temp_directory("sanitize");
    const auto preferences_file = temp_directory.path / "prefs.json";
    {
        std::ofstream output_stream(preferences_file);
        output_stream << R"({
            "last_project_id": "",
            "last_connection_id": -5,
            "last_model_id": "",
            "appearance": "neon",
            "sidebar_collapsed": true,
            "sidebar_ratio": 2.5
        })";
    }

    const auto loaded_preferences = cowriter::load_prefs(preferences_file);
    REQUIRE(!loaded_preferences.last_project_id.has_value());
    REQUIRE(!loaded_preferences.last_connection_id.has_value());
    REQUIRE(!loaded_preferences.last_model_id.has_value());
    REQUIRE(loaded_preferences.appearance == "dark");
    REQUIRE(loaded_preferences.sidebar_collapsed);
    REQUIRE(loaded_preferences.sidebar_ratio == 0.21f);

    REQUIRE(!cowriter::save_prefs(loaded_preferences, temp_directory.path));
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
    const nlohmann::json passage_hit = {
        {"text", "Energy conservation holds in closed systems."},
        {"filename", "physics.pdf"},
        {"document_id", 4},
        {"offset", 1},
        {"pages", "3-4"},
    };
    const nlohmann::json formula_hit = {
        {"text", "$$E = mc^2$$ (2)"},
        {"filename", "physics.pdf"},
        {"document_id", 4},
        {"offset", 2},
        {"pages", "5"},
    };
    const nlohmann::json table_hit = {
        {"text", "| col1 | col2 |"},
        {"filename", "physics.pdf"},
        {"document_id", 4},
        {"offset", 3},
        {"pages", "6"},
        {"kind", "table"},
    };

    const auto find_call = make_tool_call(
        "t1", "find_in_documents",
        nlohmann::json{{"results", nlohmann::json::array({passage_hit, formula_hit, table_hit})},
                       {"note", "Top matches"}});

    // Duplicate hit encoded as a JSON string output (as returned by some backends)
    const auto duplicate_search_call = make_tool_call(
        "t2", "search_documents",
        nlohmann::json{{"results", nlohmann::json::array({passage_hit})}}.dump());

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

    const auto non_source_call =
        make_tool_call("t5", "list_files", nlohmann::json{{"files", {"a.md"}}});

    const auto source_cards = cowriter::conversation::extract_source_cards(
        {find_call, duplicate_search_call, read_call, running_call, non_source_call});

    REQUIRE(source_cards.size() == 4);

    REQUIRE(source_cards[0].filename == "physics.pdf");
    REQUIRE(source_cards[0].pages == "pp. 3\xE2\x80\x93" "4");
    REQUIRE(source_cards[0].kind == "Passage");
    REQUIRE(source_cards[0].excerpt == "Energy conservation holds in closed systems.");
    REQUIRE(source_cards[0].note == std::optional<std::string>("Top matches"));

    REQUIRE(source_cards[1].kind == "Formula");
    REQUIRE(source_cards[1].pages == "p. 5");

    REQUIRE(source_cards[2].kind == "Table");
    REQUIRE(source_cards[2].pages == "p. 6");

    REQUIRE(source_cards[3].filename == "notes.pdf");
    REQUIRE(source_cards[3].pages == "p. 7");
    REQUIRE(source_cards[3].kind == "Reading");
    REQUIRE(source_cards[3].excerpt == "Full page excerpt");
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

    std::vector<cowriter::ConversationItem> conversation_items = {
        make_message("u1", cowriter::Role::User, "Find evidence"),
        find_call,
        list_call,
        make_message("a1", cowriter::Role::Assistant, "Here is what I found."),
    };

    const auto grouped_replies = cowriter::conversation::group_conversation(conversation_items);
    REQUIRE(grouped_replies.size() == 2);
    REQUIRE(grouped_replies[0].message.id == "u1");
    REQUIRE(grouped_replies[0].tool_calls.empty());
    REQUIRE(grouped_replies[0].sources.empty());

    REQUIRE(grouped_replies[1].message.id == "a1");
    REQUIRE(grouped_replies[1].tool_calls.size() == 2);
    REQUIRE(grouped_replies[1].sources.size() == 1);
    REQUIRE(grouped_replies[1].sources[0].filename == "a.pdf");

    // Trailing tool calls after an assistant reply settle onto that reply
    const auto read_call = make_tool_call(
        "t3", "read_document",
        nlohmann::json{{"content", "Follow-up"}, {"filename", "b.pdf"}, {"page", 9}});
    conversation_items.push_back(read_call);
    const auto grouped_with_trailing =
        cowriter::conversation::group_conversation(conversation_items);
    REQUIRE(grouped_with_trailing.size() == 2);
    REQUIRE(grouped_with_trailing[1].tool_calls.size() == 3);
    REQUIRE(grouped_with_trailing[1].sources.size() == 2);

    // Tool calls without any assistant message yet stay visible in a synthetic assistant block
    const std::vector<cowriter::ConversationItem> pending_turn_items = {
        make_message("u2", cowriter::Role::User, "Search"),
        find_call,
    };
    const auto grouped_pending = cowriter::conversation::group_conversation(pending_turn_items);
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

    auto document = make_document(1);
    REQUIRE(document_heading(document) == "paper-1.pdf");

    document.title = "   ";
    REQUIRE(document_heading(document) == "paper-1.pdf");

    document.title = "Remote teaching";
    REQUIRE(document_heading(document) == "Remote teaching");

    document.year = 2021;
    REQUIRE(document_heading(document) == "Remote teaching (2021)");

    document.authors = {"Maria Assun\xC3\xA7\xC3\xA3o Flores", "Sim\xC3\xA3o, Ana"};
    REQUIRE(document_heading(document) ==
            "Remote teaching \xE2\x80\x94 Flores & Sim\xC3\xA3o (2021)");

    document.authors.push_back("C. Pereira");
    REQUIRE(document_heading(document) ==
            "Remote teaching \xE2\x80\x94 Flores et al. (2021)");

    document.title = std::nullopt;
    REQUIRE(document_heading(document) == "Flores et al. (2021)");
}

TEST_CASE("document_status_label and format_file_size handle all states", "[domain][sources]") {
    using cowriter::sources::document_status_label;
    using cowriter::sources::format_file_size;

    auto document = make_document(1);
    document.index_status = cowriter::DocumentIndexStatus::Pending;
    REQUIRE(document_status_label(document) == "Queued");

    document.index_status = cowriter::DocumentIndexStatus::Extracting;
    document.pages_done = 4;
    document.page_count = 10;
    REQUIRE(document_status_label(document) == "Reading p. 5 of 10");

    document.page_count = std::nullopt;
    REQUIRE(document_status_label(document) == "Reading\xE2\x80\xA6");

    document.index_status = cowriter::DocumentIndexStatus::Ready;
    document.extraction = "layout-ocr";
    REQUIRE(document_status_label(document) == "Ready");

    document.extraction = "text-layer";
    REQUIRE(document_status_label(document) == "Ready, tables flattened");

    document.index_status = cowriter::DocumentIndexStatus::Failed;
    REQUIRE(document_status_label(document) == "Couldn't be read");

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

    auto ecology_document = make_document(1);
    ecology_document.title = "Zebra Ecology";
    ecology_document.authors = {"Ada Lovelace"};
    ecology_document.year = 2020;
    ecology_document.index_status = cowriter::DocumentIndexStatus::Ready;

    auto physics_document = make_document(2);
    physics_document.title = "Alpha Physics";
    physics_document.authors = {"Grace Hopper"};
    physics_document.year = 2024;
    physics_document.index_status = cowriter::DocumentIndexStatus::Failed;

    auto notes_document = make_document(3);
    notes_document.filename = "midterm_notes.pdf";
    notes_document.index_status = cowriter::DocumentIndexStatus::Extracting;

    auto chemistry_document = make_document(4);
    chemistry_document.title = "Beta Chemistry";
    chemistry_document.index_status = cowriter::DocumentIndexStatus::Pending;

    const std::vector<cowriter::ProjectDocument> documents = {
        ecology_document, physics_document, notes_document, chemistry_document};

    const auto sorted_newest = filter_and_sort(documents, "", SortOrder::NewestFirst);
    REQUIRE(sorted_newest.size() == 4);
    REQUIRE(sorted_newest[0].id == 4);
    REQUIRE(sorted_newest[1].id == 3);
    REQUIRE(sorted_newest[2].id == 2);
    REQUIRE(sorted_newest[3].id == 1);

    const auto sorted_by_name = filter_and_sort(documents, "   ", SortOrder::NameAsc);
    REQUIRE(sorted_by_name[0].id == 2);  // Alpha Physics
    REQUIRE(sorted_by_name[1].id == 4);  // Beta Chemistry
    REQUIRE(sorted_by_name[2].id == 3);  // midterm_notes.pdf
    REQUIRE(sorted_by_name[3].id == 1);  // Zebra Ecology

    const auto sorted_by_status = filter_and_sort(documents, "", SortOrder::Status);
    REQUIRE(sorted_by_status[0].id == 2);  // Failed
    REQUIRE(sorted_by_status[1].id == 3);  // Extracting
    REQUIRE(sorted_by_status[2].id == 4);  // Pending
    REQUIRE(sorted_by_status[3].id == 1);  // Ready

    // Case-insensitive query across title, author, year, filename
    REQUIRE(filter_and_sort(documents, "ALPHA", SortOrder::NewestFirst).size() == 1);
    REQUIRE(filter_and_sort(documents, "lovelace", SortOrder::NewestFirst)[0].id == 1);
    REQUIRE(filter_and_sort(documents, "2024", SortOrder::NewestFirst)[0].id == 2);
    REQUIRE(filter_and_sort(documents, "MIDTERM", SortOrder::NewestFirst)[0].id == 3);
    REQUIRE(filter_and_sort(documents, "nonexistent", SortOrder::NewestFirst).empty());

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

    cowriter::ProviderModel openai_model;
    openai_model.id = "gpt-4.1";
    openai_model.name = "GPT-4.1";
    openai_model.provider_id = "openai";

    cowriter::ProviderModel ollama_chat_model;
    ollama_chat_model.id = "qwen3:8b";
    ollama_chat_model.name = "Qwen 3";
    ollama_chat_model.provider_id = "ollama";
    ollama_chat_model.capabilities = std::vector<std::string>{"tools", "completion"};
    ollama_chat_model.parameter_size = "8B";

    cowriter::ProviderModel ollama_vision_model;
    ollama_vision_model.id = "hf.co/PaddlePaddle/PaddleOCR-VL:q4";
    ollama_vision_model.provider_id = "ollama";
    ollama_vision_model.capabilities = std::vector<std::string>{"vision"};
    ollama_vision_model.parameter_size = "0.9B";

    const auto chat_models =
        filter_chat_models({openai_model, ollama_chat_model, ollama_vision_model});
    REQUIRE(chat_models.size() == 2);
    REQUIRE(chat_models[0].id == "gpt-4.1");
    REQUIRE(chat_models[1].id == "qwen3:8b");

    REQUIRE(format_model_label(openai_model) == "GPT-4.1");
    REQUIRE(format_model_label(ollama_chat_model) == "Qwen 3 (8B)");
    REQUIRE(format_model_label(ollama_vision_model) == "PaddleOCR-VL:q4 (0.9B)");
}
