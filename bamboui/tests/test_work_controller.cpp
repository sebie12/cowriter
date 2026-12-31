#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "controllers/work_controller.hpp"
#include "fake_api_client.hpp"

using cowriter::ApiResult;
using cowriter::DraftInlineFormat;
using cowriter::DraftLineFormat;
using cowriter::IssueType;
using cowriter::Project;
using cowriter::ProofreadIssue;
using cowriter::ProofreadRequest;
using cowriter::ProofreadResult;
using cowriter::ProofreadTopic;
using cowriter::WorkController;
using cowriter::testing::FakeApiClient;

namespace {

Project make_project(const std::string& project_id, std::optional<nlohmann::json> draft = std::nullopt) {
    Project project;
    project.id = project_id;
    project.title = "Test Manuscript";
    project.draft = std::move(draft);
    return project;
}

ProofreadIssue make_issue(
    const std::string& issue_id,
    IssueType issue_type,
    std::size_t start_offset,
    std::size_t end_offset,
    const std::string& quote,
    const std::string& explanation,
    std::optional<std::string> suggestion = std::nullopt) {
    ProofreadIssue issue;
    issue.id = issue_id;
    issue.kind = issue_type;
    issue.start = start_offset;
    issue.end = end_offset;
    issue.quote = quote;
    issue.explanation = explanation;
    issue.suggestion = std::move(suggestion);
    return issue;
}

}  // namespace

TEST_CASE("WorkController initializes snapshot for project", "[work][controller]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    WorkController controller(fake_api);
    const Project project = make_project("project-1");

    const auto view_snapshot = controller.snapshot(project);
    REQUIRE(view_snapshot.project_id == "project-1");
    REQUIRE(view_snapshot.plain_text.empty());
    REQUIRE(!view_snapshot.dirty);
    REQUIRE(!view_snapshot.can_undo);
    REQUIRE(!view_snapshot.can_redo);
    REQUIRE(view_snapshot.word_count == 0);
}

TEST_CASE("ProseMirror JSON to plain text extraction handles rich documents", "[work][prosemirror]") {
    SECTION("Empty and null documents produce empty string") {
        REQUIRE(WorkController::extract_plain_text(std::nullopt).empty());

        const std::optional<nlohmann::json> null_document(std::in_place, nullptr);
        REQUIRE(WorkController::extract_plain_text(null_document).empty());

        const std::optional<nlohmann::json> empty_document(
            std::in_place,
            nlohmann::json{{"type", "doc"}, {"content", nlohmann::json::array()}});
        REQUIRE(WorkController::extract_plain_text(empty_document).empty());
    }

    SECTION("Multi-paragraph, heading, blockquote, hardBreak, and nested lists extract cleanly") {
        const nlohmann::json rich_document = {
            {"type", "doc"},
            {"content",
             {
                 {
                     {"type", "heading"},
                     {"attrs", {{"level", 1}}},
                     {"content", {{{"type", "text"}, {"text", "Introduction"}}}},
                 },
                 {
                     {"type", "paragraph"},
                     {"content",
                      {
                          {{"type", "text"}, {"text", "First "}},
                          {{"type", "text"}, {"text", "sentence"}, {"marks", {{{"type", "bold"}}}}},
                          {{"type", "hardBreak"}},
                          {{"type", "text"}, {"text", "Second line."}},
                      }},
                 },
                 {
                     {"type", "blockquote"},
                     {"content",
                      {
                          {
                              {"type", "paragraph"},
                              {"content", {{{"type", "text"}, {"text", "A notable quotation."}}}},
                          },
                      }},
                 },
                 {
                     {"type", "horizontalRule"},
                 },
                 {
                     {"type", "bulletList"},
                     {"content",
                      {
                          {
                              {"type", "listItem"},
                              {"content",
                               {
                                   {
                                       {"type", "paragraph"},
                                       {"content", {{{"type", "text"}, {"text", "Bullet one"}}}},
                                   },
                               }},
                          },
                          {
                              {"type", "listItem"},
                              {"content",
                               {
                                   {
                                       {"type", "paragraph"},
                                       {"content", {{{"type", "text"}, {"text", "Bullet two"}}}},
                                   },
                               }},
                          },
                      }},
                 },
                 {
                     {"type", "orderedList"},
                     {"content",
                      {
                          {
                              {"type", "listItem"},
                              {"content",
                               {
                                   {
                                       {"type", "paragraph"},
                                       {"content", {{{"type", "text"}, {"text", "Ordered item"}}}},
                                   },
                               }},
                          },
                      }},
                 },
             }},
        };

        const std::optional<nlohmann::json> optional_document(std::in_place, rich_document);
        const std::string extracted_text = WorkController::extract_plain_text(optional_document);
        REQUIRE(
            extracted_text ==
            "# Introduction\n\nFirst sentence\nSecond line.\n\n> A notable quotation.\n\n- Bullet one\n- Bullet two\n\n1. Ordered item");
    }
}

TEST_CASE("Plain text to ProseMirror JSON round-trips cleanly", "[work][prosemirror]") {
    SECTION("Empty text builds valid empty ProseMirror doc") {
        const nlohmann::json built_document = WorkController::build_prosemirror_doc("");
        REQUIRE(built_document["type"] == "doc");
        REQUIRE(built_document["content"].is_array());
        REQUIRE(built_document["content"].empty());

        const std::optional<nlohmann::json> optional_document(std::in_place, built_document);
        REQUIRE(WorkController::extract_plain_text(optional_document).empty());
    }

    SECTION("Multi-paragraph text with soft line breaks round-trips losslessly") {
        const std::string original_text =
            "First paragraph.\n\nSecond paragraph line 1\nSecond paragraph line 2\n\nThird paragraph.";
        const nlohmann::json built_document = WorkController::build_prosemirror_doc(original_text);

        REQUIRE(built_document["type"] == "doc");
        REQUIRE(built_document["content"].size() == 3);
        REQUIRE(built_document["content"][0]["type"] == "paragraph");
        REQUIRE(built_document["content"][0]["content"][0]["text"] == "First paragraph.");
        REQUIRE(built_document["content"][1]["content"].size() == 3);
        REQUIRE(built_document["content"][1]["content"][1]["type"] == "hardBreak");

        const std::optional<nlohmann::json> optional_document(std::in_place, built_document);
        REQUIRE(WorkController::extract_plain_text(optional_document) == original_text);
    }

    SECTION("CRLF line endings normalize cleanly") {
        const nlohmann::json built_document =
            WorkController::build_prosemirror_doc("Para A\r\n\r\nPara B");
        REQUIRE(built_document["content"].size() == 2);
        const std::optional<nlohmann::json> optional_document(std::in_place, built_document);
        REQUIRE(WorkController::extract_plain_text(optional_document) == "Para A\n\nPara B");
    }
}

TEST_CASE("Word counter counts whitespace-separated words accurately", "[work][words]") {
    REQUIRE(WorkController::count_words("") == 0);
    REQUIRE(WorkController::count_words("   \t\n\r  ") == 0);
    REQUIRE(WorkController::count_words("Hello") == 1);
    REQUIRE(WorkController::count_words("  Hello   world\n\nfrom\tCowriter!  ") == 4);
    REQUIRE(WorkController::count_words("well-known don't 42") == 3);
}

TEST_CASE("Undo and redo stacks track edits and clear redo on new edits", "[work][undo]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    WorkController controller(fake_api);
    const std::optional<nlohmann::json> initial_draft(
        std::in_place, WorkController::build_prosemirror_doc("Initial text"));
    const Project project = make_project("project-undo", initial_draft);

    controller.load_project_draft_if_needed(project);
    auto current_snapshot = controller.snapshot(project);
    REQUIRE(current_snapshot.plain_text == "Initial text");
    REQUIRE(!current_snapshot.dirty);
    REQUIRE(!current_snapshot.can_undo);
    REQUIRE(!current_snapshot.can_redo);

    // No-op edit should not dirty or push undo
    controller.set_draft_text(project, "Initial text");
    REQUIRE(!controller.snapshot(project).dirty);
    REQUIRE(!controller.snapshot(project).can_undo);

    controller.set_draft_text(project, "Second version");
    controller.set_draft_text(project, "Third version");
    current_snapshot = controller.snapshot(project);
    REQUIRE(current_snapshot.plain_text == "Third version");
    REQUIRE(current_snapshot.dirty);
    REQUIRE(current_snapshot.can_undo);
    REQUIRE(!current_snapshot.can_redo);
    REQUIRE(current_snapshot.word_count == 2);

    REQUIRE(controller.undo(project.id));
    current_snapshot = controller.snapshot(project);
    REQUIRE(current_snapshot.plain_text == "Second version");
    REQUIRE(current_snapshot.can_undo);
    REQUIRE(current_snapshot.can_redo);

    REQUIRE(controller.undo(project.id));
    current_snapshot = controller.snapshot(project);
    REQUIRE(current_snapshot.plain_text == "Initial text");
    REQUIRE(!current_snapshot.can_undo);
    REQUIRE(current_snapshot.can_redo);
    REQUIRE(!controller.undo(project.id));

    REQUIRE(controller.redo(project.id));
    REQUIRE(controller.snapshot(project).plain_text == "Second version");

    // Branching with a new edit clears the redo stack
    controller.set_draft_text(project, "Branched version");
    current_snapshot = controller.snapshot(project);
    REQUIRE(current_snapshot.plain_text == "Branched version");
    REQUIRE(current_snapshot.can_undo);
    REQUIRE(!current_snapshot.can_redo);
    REQUIRE(!controller.redo(project.id));
}

TEST_CASE("Applying issue suggestions updates draft, pushes undo, and remaps remaining issues",
          "[work][issues]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    fake_api->on_proofread_draft = [](const ProofreadRequest&) {
        ProofreadResult review_result;
        review_result.issues = {
            make_issue("issue-1", IssueType::Spelling, 4, 7, "teh", "Typo in 'the'.", "the"),
            make_issue("issue-2", IssueType::Grammar, 16, 20, "were", "Subject-verb agreement.", "was"),
            make_issue("issue-3", IssueType::Style, 0, 3, "The", "Consider stronger opening.", std::nullopt),
        };
        return ApiResult<ProofreadResult>::success(std::move(review_result));
    };

    WorkController controller(fake_api);
    const std::optional<nlohmann::json> initial_draft(
        std::in_place, WorkController::build_prosemirror_doc("The teh project were ready."));
    const Project project = make_project("project-issues", initial_draft);

    controller.load_project_draft_if_needed(project);
    REQUIRE(controller.run_proofread(project, 1, "openai", "gpt-5"));
    REQUIRE(controller.snapshot(project).issues.size() == 3);

    // Issue without suggestion cannot be applied
    REQUIRE(!controller.apply_issue_suggestion(project, "issue-3"));

    // Apply first suggestion
    REQUIRE(controller.apply_issue_suggestion(project, "issue-1"));
    auto after_first = controller.snapshot(project);
    REQUIRE(after_first.plain_text == "The the project were ready.");
    REQUIRE(after_first.dirty);
    REQUIRE(after_first.can_undo);
    REQUIRE(after_first.issues.size() == 2);

    // Apply second suggestion (still matches cleanly after first edit)
    REQUIRE(controller.apply_issue_suggestion(project, "issue-2"));
    auto after_second = controller.snapshot(project);
    REQUIRE(after_second.plain_text == "The the project was ready.");
    REQUIRE(after_second.issues.size() == 1);
    REQUIRE(after_second.issues[0].id == "issue-3");

    // Dismiss remaining issue
    controller.select_issue(project.id, "issue-3");
    REQUIRE(controller.snapshot(project).selected_issue_id == "issue-3");
    controller.dismiss_issue(project.id, "issue-3");
    auto after_dismiss = controller.snapshot(project);
    REQUIRE(after_dismiss.issues.empty());
    REQUIRE(!after_dismiss.selected_issue_id.has_value());

    // Undo reverts the applied suggestion
    REQUIRE(controller.undo(project.id));
    REQUIRE(controller.snapshot(project).plain_text == "The the project were ready.");
}

TEST_CASE("Editing draft invalidates issues whose quoted text changed", "[work][issues]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    fake_api->on_proofread_draft = [](const ProofreadRequest&) {
        ProofreadResult review_result;
        review_result.issues = {
            make_issue("issue-typo", IssueType::Spelling, 4, 7, "teh", "Misspelled word.", "the"),
            make_issue("issue-end", IssueType::Style, 12, 16, "good", "Use a stronger adjective.", "strong"),
        };
        return ApiResult<ProofreadResult>::success(std::move(review_result));
    };

    WorkController controller(fake_api);
    const std::optional<nlohmann::json> initial_draft(
        std::in_place, WorkController::build_prosemirror_doc("See teh very good draft."));
    const Project project = make_project("project-invalidate", initial_draft);

    controller.load_project_draft_if_needed(project);
    REQUIRE(controller.run_proofread(project, 1, "openai", "gpt-5"));
    REQUIRE(controller.snapshot(project).issues.size() == 2);

    // Fix "teh" manually -> issue-typo should be invalidated while issue-end remains
    controller.set_draft_text(project, "See the very good draft.");
    const auto after_edit = controller.snapshot(project);
    REQUIRE(after_edit.issues.size() == 1);
    REQUIRE(after_edit.issues[0].id == "issue-end");
}

TEST_CASE("save_draft sends ProseMirror JSON and updates dirty flag and timestamp", "[work][save]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    std::string captured_project_id;
    std::optional<nlohmann::json> captured_draft;
    fake_api->on_save_draft = [&](const std::string& project_id,
                                  const std::optional<nlohmann::json>& draft) {
        captured_project_id = project_id;
        captured_draft = draft;
        return ApiResult<std::string>::success("2026-12-30T21:15:00Z");
    };

    WorkController controller(fake_api);
    const Project project = make_project("project-save");
    controller.load_project_draft_if_needed(project);
    controller.set_draft_text(project, "Paragraph one.\n\nParagraph two.");
    REQUIRE(controller.snapshot(project).dirty);

    REQUIRE(controller.save_draft(project));
    REQUIRE(captured_project_id == "project-save");
    REQUIRE(captured_draft.has_value());
    REQUIRE((*captured_draft)["type"] == "doc");
    REQUIRE((*captured_draft)["content"].size() == 2);

    const auto after_save = controller.snapshot(project);
    REQUIRE(!after_save.dirty);
    REQUIRE(!after_save.saving);
    REQUIRE(after_save.last_saved_at == "2026-12-30T21:15:00Z");
    REQUIRE(!after_save.error_message.has_value());

    // Failure preserves dirty flag and records error message
    controller.set_draft_text(project, "Unsaved update.");
    fake_api->on_save_draft = [](const std::string&, const std::optional<nlohmann::json>&) {
        return ApiResult<std::string>::failure(503, "Backend unavailable");
    };
    REQUIRE(!controller.save_draft(project));
    const auto after_failed_save = controller.snapshot(project);
    REQUIRE(after_failed_save.dirty);
    REQUIRE(!after_failed_save.saving);
    REQUIRE(after_failed_save.error_message == "Backend unavailable");
}

TEST_CASE("run_proofread handles success, off-topic warnings, and API errors", "[work][proofread]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    ProofreadRequest captured_request;
    fake_api->on_proofread_draft = [&](const ProofreadRequest& request) {
        captured_request = request;
        ProofreadResult review_result;
        review_result.topic = ProofreadTopic{
            .on_topic = false,
            .explanation = "This paragraph discusses cooking instead of climate policy.",
        };
        review_result.essay_file = "main.tex";
        review_result.issues = {
            make_issue("issue-claim", IssueType::Claim, 0, 14, "Water boils at", "Check conditions.", std::nullopt),
        };
        return ApiResult<ProofreadResult>::success(std::move(review_result));
    };

    WorkController controller(fake_api);
    const Project project = make_project("project-proofread");
    controller.load_project_draft_if_needed(project);

    // Rejects empty draft cleanly
    REQUIRE(!controller.run_proofread(project, 7, "gemini", "gemini-2.5-pro"));
    REQUIRE(controller.snapshot(project).error_message.has_value());

    controller.set_draft_text(project, "Water boils at 100 degrees.");
    REQUIRE(controller.run_proofread(project, 7, "gemini", "gemini-2.5-pro"));
    REQUIRE(captured_request.project_id == "project-proofread");
    REQUIRE(captured_request.connection_id == 7);
    REQUIRE(captured_request.provider == "gemini");
    REQUIRE(captured_request.model == "gemini-2.5-pro");
    REQUIRE(captured_request.text == "Water boils at 100 degrees.");

    const auto after_review = controller.snapshot(project);
    REQUIRE(!after_review.reviewing);
    REQUIRE(after_review.has_reviewed);
    REQUIRE(after_review.issues.size() == 1);
    REQUIRE(after_review.topic.has_value());
    REQUIRE(!after_review.topic->on_topic);
    REQUIRE(after_review.essay_file == "main.tex");
    REQUIRE(!after_review.error_message.has_value());

    // Failure case sets error_message and clears reviewing flag
    fake_api->on_proofread_draft = [](const ProofreadRequest&) {
        return ApiResult<ProofreadResult>::failure(500, "Provider quota exceeded");
    };
    REQUIRE(!controller.run_proofread(project, 7, "gemini", "gemini-2.5-pro"));
    const auto after_error = controller.snapshot(project);
    REQUIRE(!after_error.reviewing);
    REQUIRE(after_error.error_message == "Provider quota exceeded");

    controller.clear_messages();
    REQUIRE(!controller.snapshot(project).error_message.has_value());
    REQUIRE(!controller.snapshot(project).status_message.has_value());
}

TEST_CASE("Applying suggestions handles UTF-8 codepoint offsets from backend", "[work][utf8]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    fake_api->on_proofread_draft = [](const ProofreadRequest&) {
        ProofreadResult review_result;
        // "Café teh latte": codepoint indices 5..8 ("teh"), byte offsets 6..9.
        review_result.issues = {
            make_issue("issue-utf8", IssueType::Spelling, 5, 8, "teh", "Typo.", "the"),
        };
        return ApiResult<ProofreadResult>::success(std::move(review_result));
    };

    WorkController controller(fake_api);
    const std::optional<nlohmann::json> initial_draft(
        std::in_place, WorkController::build_prosemirror_doc("Caf\xC3\xA9 teh latte"));
    const Project project = make_project("project-utf8", initial_draft);

    controller.load_project_draft_if_needed(project);
    REQUIRE(controller.run_proofread(project, 1, "openai", "gpt-5"));
    REQUIRE(controller.apply_issue_suggestion(project, "issue-utf8"));
    REQUIRE(controller.snapshot(project).plain_text == "Caf\xC3\xA9 the latte");
}

TEST_CASE("Issue filters and selection guard against unknown issue ids", "[work][issues]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    fake_api->on_proofread_draft = [](const ProofreadRequest&) {
        ProofreadResult review_result;
        review_result.issues = {
            make_issue("issue-1", IssueType::Spelling, 0, 3, "teh", "Typo.", "the"),
        };
        return ApiResult<ProofreadResult>::success(std::move(review_result));
    };

    WorkController controller(fake_api);
    const std::optional<nlohmann::json> initial_draft(
        std::in_place, WorkController::build_prosemirror_doc("teh draft"));
    const Project project = make_project("project-filter", initial_draft);

    controller.load_project_draft_if_needed(project);
    REQUIRE(controller.run_proofread(project, 1, "openai", "gpt-5"));

    controller.set_issue_filter(project.id, IssueType::Spelling);
    REQUIRE(controller.snapshot(project).issue_filter == IssueType::Spelling);

    controller.select_issue(project.id, "nonexistent");
    REQUIRE(!controller.snapshot(project).selected_issue_id.has_value());

    controller.select_issue(project.id, "issue-1");
    REQUIRE(controller.snapshot(project).selected_issue_id == "issue-1");
}

TEST_CASE("Auto-save debounces edits for 800 ms and flush_autosave saves immediately",
          "[work][autosave]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    int save_call_count = 0;
    std::string last_saved_text;
    fake_api->on_save_draft = [&](const std::string&,
                                  const std::optional<nlohmann::json>& draft) {
        ++save_call_count;
        last_saved_text = WorkController::extract_plain_text(draft);
        return ApiResult<std::string>::success("2026-12-31T16:55:00Z");
    };

    WorkController controller(fake_api);
    const Project project = make_project("project-autosave");
    controller.load_project_draft_if_needed(project);

    REQUIRE(!controller.has_pending_autosave(project.id));
    REQUIRE(!controller.tick_autosave(project, 1000));
    REQUIRE(save_call_count == 0);

    // Edit at t=1000 ms should not save at t=1799 ms.
    controller.set_draft_text_at(project, "First draft sentence.", 1000);
    REQUIRE(controller.has_pending_autosave(project.id));
    REQUIRE(controller.snapshot(project).autosave_pending);
    REQUIRE(!controller.tick_autosave(project, 1799));
    REQUIRE(save_call_count == 0);

    // Another edit at t=1500 ms resets the 800 ms debounce window.
    controller.set_draft_text_at(project, "Updated draft sentence.", 1500);
    REQUIRE(!controller.tick_autosave(project, 2299));
    REQUIRE(save_call_count == 0);

    // At t=2300 ms (exact 800 ms after last edit), auto-save triggers.
    REQUIRE(controller.tick_autosave(project, 2300));
    REQUIRE(save_call_count == 1);
    REQUIRE(last_saved_text == "Updated draft sentence.");
    REQUIRE(!controller.snapshot(project).dirty);
    REQUIRE(!controller.has_pending_autosave(project.id));

    // Subsequent ticks are no-ops once clean.
    REQUIRE(!controller.tick_autosave(project, 5000));
    REQUIRE(save_call_count == 1);

    // flush_autosave saves immediately before 800 ms elapses.
    controller.set_draft_text_at(project, "Flushed immediately.", 6000);
    REQUIRE(controller.has_pending_autosave(project.id));
    REQUIRE(controller.flush_autosave(project));
    REQUIRE(save_call_count == 2);
    REQUIRE(last_saved_text == "Flushed immediately.");
    REQUIRE(!controller.snapshot(project).dirty);
    REQUIRE(!controller.has_pending_autosave(project.id));

    // Flushing a clean draft is a no-op returning true.
    REQUIRE(controller.flush_autosave(project));
    REQUIRE(save_call_count == 2);
}

TEST_CASE("export_plain_text writes draft to project folder or explicit directory",
          "[work][export]") {
    namespace fs = std::filesystem;

    auto fake_api = std::make_shared<FakeApiClient>();
    WorkController controller(fake_api);

    Project titled_project = make_project("project-export");
    titled_project.title = "My Final Essay: 2026!";
    REQUIRE(WorkController::build_export_filename(titled_project) ==
            "my-final-essay-2026-draft.txt");

    Project empty_title_project = make_project("project-export-empty");
    empty_title_project.title = "   ---   ";
    REQUIRE(WorkController::build_export_filename(empty_title_project) == "draft-draft.txt");

    // Empty draft is rejected cleanly.
    controller.load_project_draft_if_needed(titled_project);
    REQUIRE(!controller.export_plain_text(titled_project));
    REQUIRE(controller.snapshot(titled_project).error_message.has_value());

    const fs::path temp_root =
        fs::temp_directory_path() / "cowriter_test_work_export";
    std::error_code cleanup_error;
    fs::remove_all(temp_root, cleanup_error);

    const std::string draft_body = "First paragraph.\n\nSecond paragraph.";
    controller.set_draft_text(titled_project, draft_body);

    // Export to explicit directory.
    const fs::path explicit_dir = temp_root / "custom";
    REQUIRE(controller.export_plain_text(titled_project, explicit_dir.string()));
    const fs::path expected_explicit_file = explicit_dir / "my-final-essay-2026-draft.txt";
    REQUIRE(fs::exists(expected_explicit_file));
    {
        std::ifstream input(expected_explicit_file, std::ios::binary);
        std::ostringstream buffer;
        buffer << input.rdbuf();
        REQUIRE(buffer.str() == draft_body);
    }
    const auto after_explicit = controller.snapshot(titled_project);
    REQUIRE(!after_explicit.error_message.has_value());
    REQUIRE(after_explicit.status_message.has_value());
    REQUIRE(after_explicit.status_message->find(expected_explicit_file.string()) !=
            std::string::npos);

    // Export defaults to project.path when set.
    titled_project.path = (temp_root / "project_folder").string();
    REQUIRE(controller.export_plain_text(titled_project));
    const fs::path expected_project_file =
        fs::path(*titled_project.path) / "my-final-essay-2026-draft.txt";
    REQUIRE(fs::exists(expected_project_file));

    fs::remove_all(temp_root, cleanup_error);
}

TEST_CASE("Inline formatting helpers wrap, unwrap, and insert placeholders cleanly",
          "[work][formatting]") {
    SECTION("Bold, italic, and strike wrap selected text") {
        REQUIRE(WorkController::wrap_inline_format("hello world", 6, 11, DraftInlineFormat::Bold) ==
                "hello **world**");
        REQUIRE(WorkController::wrap_inline_format("hello world", 0, 5, DraftInlineFormat::Italic) ==
                "*hello* world");
        REQUIRE(WorkController::wrap_inline_format("hello world", 6, 11, DraftInlineFormat::Strike) ==
                "hello ~~world~~");
    }

    SECTION("Re-applying inline format unwraps selection or surrounding markers") {
        REQUIRE(WorkController::wrap_inline_format("hello **world**", 6, 15, DraftInlineFormat::Bold) ==
                "hello world");
        REQUIRE(WorkController::wrap_inline_format("hello **world**", 8, 13, DraftInlineFormat::Bold) ==
                "hello world");
        REQUIRE(WorkController::wrap_inline_format("hello *world*", 6, 13, DraftInlineFormat::Italic) ==
                "hello world");
        REQUIRE(WorkController::wrap_inline_format("hello ~~world~~", 8, 13, DraftInlineFormat::Strike) ==
                "hello world");
    }

    SECTION("Italic does not strip bold markers") {
        REQUIRE(WorkController::wrap_inline_format("hello **world**", 6, 15, DraftInlineFormat::Italic) ==
                "hello ***world***");
    }

    SECTION("Empty selection inserts placeholder wrapped in markers") {
        REQUIRE(WorkController::wrap_inline_format("", 0, 0, DraftInlineFormat::Bold) == "**bold**");
        REQUIRE(WorkController::wrap_inline_format("See ", 4, 4, DraftInlineFormat::Italic) ==
                "See *italic*");
        REQUIRE(WorkController::wrap_inline_format("old", 3, 3, DraftInlineFormat::Strike) ==
                "old~~strikethrough~~");
    }
}

TEST_CASE("Line prefix formatting toggles headings, lists, and blockquotes",
          "[work][formatting]") {
    SECTION("Headings 1 through 3 toggle on, switch level, and toggle off") {
        const std::string heading_one =
            WorkController::toggle_line_prefix_in_text("Title", 0, 0, DraftLineFormat::Heading1);
        REQUIRE(heading_one == "# Title");

        const std::string heading_two =
            WorkController::toggle_line_prefix_in_text(heading_one, 0, 0, DraftLineFormat::Heading2);
        REQUIRE(heading_two == "## Title");

        const std::string heading_three =
            WorkController::toggle_line_prefix_in_text(heading_two, 0, 0, DraftLineFormat::Heading3);
        REQUIRE(heading_three == "### Title");

        const std::string unwrapped =
            WorkController::toggle_line_prefix_in_text(heading_three, 0, 0, DraftLineFormat::Heading3);
        REQUIRE(unwrapped == "Title");
    }

    SECTION("Bullet list, ordered list, and blockquote handle single and multi-line selections") {
        const std::string bullet_single =
            WorkController::toggle_line_prefix_in_text("First item", 5, 5, DraftLineFormat::BulletList);
        REQUIRE(bullet_single == "- First item");
        REQUIRE(WorkController::toggle_line_prefix_in_text(
                    bullet_single, 5, 5, DraftLineFormat::BulletList) == "First item");

        const std::string lines = "Alpha\nBeta\nGamma";
        const std::string ordered =
            WorkController::toggle_line_prefix_in_text(lines, 0, lines.size(), DraftLineFormat::OrderedList);
        REQUIRE(ordered == "1. Alpha\n2. Beta\n3. Gamma");
        REQUIRE(WorkController::toggle_line_prefix_in_text(
                    ordered, 0, ordered.size(), DraftLineFormat::OrderedList) == lines);

        const std::string quoted =
            WorkController::toggle_line_prefix_in_text(ordered, 0, ordered.size(), DraftLineFormat::Blockquote);
        REQUIRE(quoted == "> Alpha\n> Beta\n> Gamma");
        REQUIRE(WorkController::toggle_line_prefix_in_text(
                    quoted, 0, quoted.size(), DraftLineFormat::Blockquote) == lines);
    }

    SECTION("Empty draft receives target line prefix") {
        REQUIRE(WorkController::toggle_line_prefix_in_text("", 0, 0, DraftLineFormat::BulletList) == "- ");
        REQUIRE(WorkController::toggle_line_prefix_in_text("", 0, 0, DraftLineFormat::OrderedList) == "1. ");
        REQUIRE(WorkController::toggle_line_prefix_in_text("", 0, 0, DraftLineFormat::Blockquote) == "> ");
    }
}

TEST_CASE("WorkController formatting actions arm autosave, bump revision, and support undo/redo",
          "[work][formatting][undo]") {
    auto fake_api = std::make_shared<FakeApiClient>();
    WorkController controller(fake_api);
    const Project project = make_project("project-format");

    controller.load_project_draft_if_needed(project);
    controller.set_draft_text(project, "Opening line");
    const std::uint64_t initial_revision = controller.snapshot(project).editor_revision;

    REQUIRE(controller.toggle_line_prefix(project, DraftLineFormat::Heading1));
    auto after_heading = controller.snapshot(project);
    REQUIRE(after_heading.plain_text == "# Opening line");
    REQUIRE(after_heading.dirty);
    REQUIRE(after_heading.autosave_pending);
    REQUIRE(after_heading.can_undo);
    REQUIRE(after_heading.editor_revision == initial_revision + 1);

    REQUIRE(controller.insert_or_wrap_format(project, DraftInlineFormat::Bold, 2, 9));
    auto after_bold = controller.snapshot(project);
    REQUIRE(after_bold.plain_text == "# **Opening** line");
    REQUIRE(after_bold.editor_revision == initial_revision + 2);

    // Toolbar invocation with no selection appends cleanly with a separating space
    REQUIRE(controller.insert_or_wrap_format(project, DraftInlineFormat::Italic));
    auto after_italic = controller.snapshot(project);
    REQUIRE(after_italic.plain_text == "# **Opening** line *italic*");

    REQUIRE(controller.undo(project.id));
    REQUIRE(controller.snapshot(project).plain_text == "# **Opening** line");
    REQUIRE(controller.undo(project.id));
    REQUIRE(controller.snapshot(project).plain_text == "# Opening line");
    REQUIRE(controller.undo(project.id));
    REQUIRE(controller.snapshot(project).plain_text == "Opening line");

    REQUIRE(controller.redo(project.id));
    REQUIRE(controller.snapshot(project).plain_text == "# Opening line");
}

TEST_CASE("ProseMirror round-trips headings, lists, and blockquotes structurally",
          "[work][prosemirror][formatting]") {
    const std::string structured_text =
        "# Title\n\n## Subtitle\n\n- Item one\n- Item two\n\n1. First\n2. Second\n\n> Quoted line\n\nPlain paragraph.";

    const nlohmann::json built_document = WorkController::build_prosemirror_doc(structured_text);
    REQUIRE(built_document["type"] == "doc");
    REQUIRE(built_document["content"].size() == 6);
    REQUIRE(built_document["content"][0]["type"] == "heading");
    REQUIRE(built_document["content"][0]["attrs"]["level"] == 1);
    REQUIRE(built_document["content"][1]["type"] == "heading");
    REQUIRE(built_document["content"][1]["attrs"]["level"] == 2);
    REQUIRE(built_document["content"][2]["type"] == "bulletList");
    REQUIRE(built_document["content"][2]["content"].size() == 2);
    REQUIRE(built_document["content"][3]["type"] == "orderedList");
    REQUIRE(built_document["content"][3]["content"].size() == 2);
    REQUIRE(built_document["content"][4]["type"] == "blockquote");
    REQUIRE(built_document["content"][5]["type"] == "paragraph");

    const std::optional<nlohmann::json> optional_document(std::in_place, built_document);
    REQUIRE(WorkController::extract_plain_text(optional_document) == structured_text);
}
