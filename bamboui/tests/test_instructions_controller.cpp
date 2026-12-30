#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "controllers/instructions_controller.hpp"
#include "fake_api_client.hpp"

namespace {

cowriter::Project make_sample_project(const std::string& project_id = "project-1") {
    cowriter::Project project;
    project.id = project_id;
    project.title = "Climate Policy Thesis";
    project.settings = cowriter::default_project_settings();
    project.prompt_overrides = {{"assistant", "Be brief and direct."}};
    return project;
}

cowriter::PromptSection make_prompt_section(
    const std::string& key,
    const std::string& label,
    const std::string& default_text,
    std::vector<std::string> tools = {}) {
    cowriter::PromptSection section;
    section.key = key;
    section.label = label;
    section.description = "Controls " + key + " behavior.";
    section.default_text = default_text;
    section.tools = std::move(tools);
    return section;
}

std::string repeat_utf8(const std::string& unit, std::size_t count) {
    std::string output;
    output.reserve(unit.size() * count);
    for (std::size_t index = 0; index < count; ++index) {
        output += unit;
    }
    return output;
}

}  // namespace

TEST_CASE("InstructionsController initializes snapshot and tracks per-project dirty state",
          "[instructions][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::InstructionsController controller(fake_api);

    const cowriter::Project first_project = make_sample_project("project-1");
    const cowriter::Project second_project = make_sample_project("project-2");

    const auto initial_snapshot = controller.snapshot(first_project);
    REQUIRE(initial_snapshot.project_id == "project-1");
    REQUIRE(initial_snapshot.settings.tone == "Academic");
    REQUIRE(!initial_snapshot.has_unsaved_changes);
    REQUIRE(!controller.has_unsaved_changes(first_project));
    REQUIRE(!controller.has_loaded_memories("project-1"));
    REQUIRE(!controller.has_loaded_prompt_sections());

    controller.initialize_draft_if_needed(first_project);
    REQUIRE(!controller.has_unsaved_changes(first_project));

    controller.set_tone(first_project, "Persuasive");
    controller.set_writing_style(first_project, "Concise");
    controller.set_academic_level(first_project, "Doctoral");
    controller.set_language(first_project, "Spanish");
    controller.set_essay_type(first_project, "Analytical");
    controller.set_additional_instructions(first_project, "Use Chicago footnotes.");

    REQUIRE(controller.has_unsaved_changes(first_project));
    REQUIRE(!controller.has_unsaved_changes(second_project));

    const auto edited_snapshot = controller.snapshot(first_project);
    REQUIRE(edited_snapshot.has_unsaved_changes);
    REQUIRE(edited_snapshot.settings.tone == "Persuasive");
    REQUIRE(edited_snapshot.settings.writing_style == "Concise");
    REQUIRE(edited_snapshot.settings.academic_level == "Doctoral");
    REQUIRE(edited_snapshot.settings.language == "Spanish");
    REQUIRE(edited_snapshot.settings.essay_type == "Analytical");
    REQUIRE(edited_snapshot.settings.additional_instructions == "Use Chicago footnotes.");

    // Initializing again must not clobber existing unsaved edits.
    controller.initialize_draft_if_needed(first_project);
    REQUIRE(controller.snapshot(first_project).settings.tone == "Persuasive");

    // Independent draft for second project survives discarding first project.
    controller.set_tone(second_project, "Neutral");
    REQUIRE(controller.has_unsaved_changes(second_project));

    controller.discard_draft(first_project.id);
    REQUIRE(!controller.has_unsaved_changes(first_project));
    REQUIRE(controller.snapshot(first_project).settings.tone == "Academic");
    REQUIRE(controller.has_unsaved_changes(second_project));
    REQUIRE(controller.snapshot(second_project).settings.tone == "Neutral");
}

TEST_CASE("InstructionsController ignores whitespace-only differences for dirty tracking",
          "[instructions][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_prompt_sections = []() {
        return cowriter::ApiResult<std::vector<cowriter::PromptSection>>::success({
            make_prompt_section("rules", "Rules", "Be kind and accurate."),
        });
    };

    cowriter::InstructionsController controller(fake_api);
    controller.load_prompt_sections();
    REQUIRE(controller.has_loaded_prompt_sections());

    cowriter::Project project = make_sample_project("project-ws");
    project.prompt_overrides.clear();

    controller.set_additional_instructions(project, "   \n\t  ");
    REQUIRE(!controller.has_unsaved_changes(project));

    controller.set_prompt_override(project, "rules", "  Be kind and accurate.\n");
    REQUIRE(!controller.has_unsaved_changes(project));

    controller.set_prompt_override(project, "rules", "   ");
    REQUIRE(!controller.has_unsaved_changes(project));

    controller.set_prompt_override(project, "rules", "Cite every claim.");
    REQUIRE(controller.has_unsaved_changes(project));

    controller.reset_prompt_override(project, "rules");
    REQUIRE(!controller.has_unsaved_changes(project));
}

TEST_CASE("InstructionsController validates character limits using UTF-8 codepoints",
          "[instructions][validation]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_prompt_sections = []() {
        return cowriter::ApiResult<std::vector<cowriter::PromptSection>>::success({
            make_prompt_section("sources", "Sources", "Default sources guidance."),
        });
    };

    cowriter::InstructionsController controller(fake_api);
    controller.load_prompt_sections();
    const cowriter::Project project = make_sample_project("project-limits");

    // Exactly at additional instructions limit (multi-byte UTF-8 counts by codepoint).
    controller.set_additional_instructions(
        project, repeat_utf8("é", cowriter::kInstructionsLimits.max_additional_instructions_length));
    REQUIRE(!controller.validate_draft(project).has_value());

    // One character over additional instructions limit.
    controller.set_additional_instructions(
        project,
        repeat_utf8("a", cowriter::kInstructionsLimits.max_additional_instructions_length + 1));
    const auto additional_error = controller.validate_draft(project);
    REQUIRE(additional_error.has_value());
    REQUIRE(additional_error->find("1000") != std::string::npos);

    // Fix additional instructions, exceed section limit.
    controller.set_additional_instructions(project, "Short note.");
    controller.set_prompt_override(
        project, "sources", repeat_utf8("x", cowriter::kInstructionsLimits.max_section_length));
    REQUIRE(!controller.validate_draft(project).has_value());

    controller.set_prompt_override(
        project, "sources", repeat_utf8("x", cowriter::kInstructionsLimits.max_section_length + 1));
    const auto section_error = controller.validate_draft(project);
    REQUIRE(section_error.has_value());
    REQUIRE(section_error->find("Sources") != std::string::npos);
    REQUIRE(section_error->find("8000") != std::string::npos);
}

TEST_CASE("InstructionsController detects missing chat tools with whole-word matching",
          "[instructions][tools]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::InstructionsController controller(fake_api);

    const auto section = make_prompt_section(
        "project",
        "Project",
        "Use read_file and list_files before calling save_memory.",
        {"read_file", "list_files", "save_memory"});

    // Blank override falls back to default, so no tools are considered missing.
    REQUIRE(controller.missing_prompt_tools(section, "   \n").empty());

    // All tools named as whole words.
    REQUIRE(controller
                .missing_prompt_tools(
                    section, "Always call read_file, list_files, and save_memory.")
                .empty());

    // Substring matches inside larger identifiers must not satisfy whole-word detection.
    const auto partial_missing = controller.missing_prompt_tools(
        section, "Use read_files and my_list_files before save_memory.");
    REQUIRE(partial_missing == std::vector<std::string>{"read_file", "list_files"});

    // Later whole-word match still succeeds even if an earlier substring failed boundary check.
    const auto second_match_missing = controller.missing_prompt_tools(
        section, "Avoid read_files; call read_file, list_files, and save_memory.");
    REQUIRE(second_match_missing.empty());
}

TEST_CASE("InstructionsController save_instructions drops blank and default overrides",
          "[instructions][save]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_prompt_sections = []() {
        return cowriter::ApiResult<std::vector<cowriter::PromptSection>>::success({
            make_prompt_section("assistant", "Assistant", "Default assistant prompt."),
            make_prompt_section("sources", "Sources", "Default sources prompt."),
            make_prompt_section("rules", "Rules", "Default rules prompt."),
        });
    };

    std::optional<cowriter::ProjectUpdate> captured_update;
    std::string captured_project_id;
    fake_api->on_update_project = [&](const std::string& project_id,
                                      const cowriter::ProjectUpdate& update) {
        captured_project_id = project_id;
        captured_update = update;
        cowriter::Project updated_project = make_sample_project(project_id);
        updated_project.settings = update.settings;
        updated_project.prompt_overrides = update.prompt_overrides.value_or(
            std::map<std::string, std::string>{});
        return cowriter::ApiResult<cowriter::Project>::success(updated_project);
    };

    cowriter::InstructionsController controller(fake_api);
    controller.load_prompt_sections();
    const cowriter::Project project = make_sample_project("project-save");

    controller.set_tone(project, "Analytical");
    controller.set_prompt_override(project, "assistant", "   ");
    controller.set_prompt_override(project, "sources", "  Default sources prompt.  ");
    controller.set_prompt_override(project, "rules", "  Always double-check quotes.  ");

    const auto save_result = controller.save_instructions(project);
    REQUIRE(save_result.ok());
    REQUIRE(captured_project_id == "project-save");
    REQUIRE(captured_update.has_value());
    REQUIRE(captured_update->settings.has_value());
    REQUIRE(captured_update->settings->tone == "Analytical");
    REQUIRE(captured_update->prompt_overrides.has_value());
    REQUIRE(captured_update->prompt_overrides->size() == 1);
    REQUIRE(captured_update->prompt_overrides->at("rules") == "Always double-check quotes.");
    REQUIRE(captured_update->prompt_overrides->count("assistant") == 0);
    REQUIRE(captured_update->prompt_overrides->count("sources") == 0);

    // Draft is cleared after successful save and status message is populated.
    REQUIRE(!controller.has_unsaved_changes(*save_result.value));
    const auto post_save_snapshot = controller.snapshot(*save_result.value);
    REQUIRE(post_save_snapshot.status_message.has_value());
    REQUIRE(!post_save_snapshot.error_message.has_value());
}

TEST_CASE("InstructionsController save_instructions blocks invalid drafts and surfaces API errors",
          "[instructions][save]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    bool update_called = false;
    fake_api->on_update_project = [&](const std::string&, const cowriter::ProjectUpdate&) {
        update_called = true;
        return cowriter::ApiResult<cowriter::Project>::failure(500, "Server rejected update");
    };

    cowriter::InstructionsController controller(fake_api);
    const cowriter::Project project = make_sample_project("project-err");

    // Validation failure should short-circuit before calling the API.
    controller.set_additional_instructions(
        project,
        repeat_utf8("z", cowriter::kInstructionsLimits.max_additional_instructions_length + 1));
    const auto invalid_result = controller.save_instructions(project);
    REQUIRE(!invalid_result.ok());
    REQUIRE(!update_called);
    REQUIRE(controller.snapshot(project).error_message.has_value());

    // Valid draft with backend failure keeps draft intact and stores error message.
    controller.set_additional_instructions(project, "Keep paragraphs focused.");
    const auto failed_result = controller.save_instructions(project);
    REQUIRE(!failed_result.ok());
    REQUIRE(update_called);
    REQUIRE(controller.has_unsaved_changes(project));
    const auto failed_snapshot = controller.snapshot(project);
    REQUIRE(failed_snapshot.error_message.has_value());
    REQUIRE(*failed_snapshot.error_message == "Server rejected update");
}

TEST_CASE("InstructionsController manages memories CRUD, limits, hide/show toggle, and delete",
          "[instructions][memories]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();

    std::vector<cowriter::Memory> server_memories = {
        cowriter::Memory{
            .id = 1,
            .topic = "Essay file",
            .content = "The main manuscript is paper.tex.",
            .hidden = false,
            .created_at = "2026-12-01T10:00:00Z",
            .updated_at = "2026-12-01T10:00:00Z",
        },
    };
    std::int64_t next_memory_id = 2;

    fake_api->on_list_memories = [&](const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::Memory>>::success(server_memories);
    };
    fake_api->on_create_memory = [&](const std::string&,
                                     const std::string& topic,
                                     const std::string& content,
                                     bool hidden) {
        cowriter::Memory created;
        created.id = next_memory_id++;
        created.topic = topic;
        created.content = content;
        created.hidden = hidden;
        created.created_at = "2026-12-02T12:00:00Z";
        created.updated_at = "2026-12-02T12:00:00Z";
        server_memories.push_back(created);
        return cowriter::ApiResult<cowriter::Memory>::success(created);
    };
    fake_api->on_update_memory = [&](const std::string&,
                                     std::int64_t memory_id,
                                     const cowriter::MemoryChanges& changes) {
        for (auto& existing : server_memories) {
            if (existing.id == memory_id) {
                if (changes.hidden.has_value()) {
                    existing.hidden = *changes.hidden;
                }
                existing.updated_at = "2026-12-03T12:00:00Z";
                return cowriter::ApiResult<cowriter::Memory>::success(existing);
            }
        }
        return cowriter::ApiResult<cowriter::Memory>::failure(404, "Memory not found");
    };
    fake_api->on_delete_memory = [&](const std::string&, std::int64_t memory_id) {
        for (auto entry = server_memories.begin(); entry != server_memories.end(); ++entry) {
            if (entry->id == memory_id) {
                server_memories.erase(entry);
                return cowriter::EmptyResult::success();
            }
        }
        return cowriter::EmptyResult::failure(404, "Memory not found");
    };

    cowriter::InstructionsController controller(fake_api);
    const cowriter::Project project = make_sample_project("project-mem");

    controller.refresh_memories(project.id);
    REQUIRE(controller.has_loaded_memories(project.id));
    REQUIRE(controller.snapshot(project).memories.size() == 1);

    // Reject empty topic/content and over-limit inputs.
    controller.set_new_memory_topic("   ");
    controller.set_new_memory_content("Valid content");
    REQUIRE(!controller.create_memory(project.id));
    REQUIRE(controller.snapshot(project).error_message.has_value());

    controller.set_new_memory_topic(
        repeat_utf8("t", cowriter::kInstructionsLimits.max_topic_length + 1));
    controller.set_new_memory_content("Valid content");
    REQUIRE(!controller.create_memory(project.id));
    REQUIRE(controller.snapshot(project).error_message->find("100") != std::string::npos);

    controller.set_new_memory_topic("Citation format");
    controller.set_new_memory_content(
        repeat_utf8("c", cowriter::kInstructionsLimits.max_memory_length + 1));
    REQUIRE(!controller.create_memory(project.id));
    REQUIRE(controller.snapshot(project).error_message->find("1000") != std::string::npos);

    // Create valid memory; form fields clear on success.
    controller.set_new_memory_topic("  Citation format  ");
    controller.set_new_memory_content("  Use IEEE numeric brackets.  ");
    REQUIRE(controller.create_memory(project.id));
    const auto after_create = controller.snapshot(project);
    REQUIRE(after_create.memories.size() == 2);
    REQUIRE(after_create.memories[1].topic == "Citation format");
    REQUIRE(after_create.memories[1].content == "Use IEEE numeric brackets.");
    REQUIRE(after_create.new_memory_topic.empty());
    REQUIRE(after_create.new_memory_content.empty());
    REQUIRE(!after_create.error_message.has_value());

    // Toggle hidden -> true, then back -> false.
    REQUIRE(controller.toggle_memory_hidden(project.id, 2));
    REQUIRE(controller.snapshot(project).memories[1].hidden);
    REQUIRE(controller.toggle_memory_hidden(project.id, 2));
    REQUIRE(!controller.snapshot(project).memories[1].hidden);

    // Delete memory.
    REQUIRE(controller.delete_memory(project.id, 1));
    const auto after_delete = controller.snapshot(project);
    REQUIRE(after_delete.memories.size() == 1);
    REQUIRE(after_delete.memories[0].id == 2);

    // Clearing a saved prompt override marks the draft dirty so saving clears it.
    cowriter::Project project_with_override = make_sample_project("project-clear-override");
    REQUIRE(project_with_override.prompt_overrides.count("assistant") == 1);
    REQUIRE(!controller.has_unsaved_changes(project_with_override));
    controller.set_prompt_override(project_with_override, "assistant", "");
    REQUIRE(controller.has_unsaved_changes(project_with_override));
}

TEST_CASE("InstructionsController handles backend errors on prompt sections and memories",
          "[instructions][errors]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_prompt_sections = []() {
        return cowriter::ApiResult<std::vector<cowriter::PromptSection>>::failure(
            503, "Prompt sections unavailable");
    };
    fake_api->on_list_memories = [](const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::Memory>>::failure(
            500, "Memories database error");
    };
    fake_api->on_create_memory =
        [](const std::string&, const std::string&, const std::string&, bool) {
            return cowriter::ApiResult<cowriter::Memory>::failure(
                409, "A memory with this topic already exists.");
        };
    fake_api->on_delete_memory = [](const std::string&, std::int64_t) {
        return cowriter::EmptyResult::failure(404, "Memory not found");
    };

    cowriter::InstructionsController controller(fake_api);
    cowriter::Project project;
    project.id = "project-null-settings";
    project.title = "Untitled";

    // Default settings are synthesized when project.settings is nullopt.
    const auto default_snapshot = controller.snapshot(project);
    REQUIRE(default_snapshot.settings == cowriter::default_project_settings());
    REQUIRE(!controller.has_unsaved_changes(project));

    controller.load_prompt_sections();
    REQUIRE(controller.has_attempted_prompt_sections());
    REQUIRE(!controller.has_loaded_prompt_sections());
    REQUIRE(controller.snapshot(project).error_message == "Prompt sections unavailable");

    controller.refresh_memories(project.id);
    REQUIRE(controller.has_attempted_memories(project.id));
    REQUIRE(!controller.has_loaded_memories(project.id));
    REQUIRE(controller.snapshot(project).error_message == "Memories database error");

    controller.set_new_memory_topic("Essay file");
    controller.set_new_memory_content("main.tex");
    REQUIRE(!controller.create_memory(project.id));
    REQUIRE(controller.snapshot(project).error_message ==
            "A memory with this topic already exists.");

    REQUIRE(!controller.toggle_memory_hidden(project.id, 999));
    REQUIRE(controller.snapshot(project).error_message == "Memory not found.");

    REQUIRE(!controller.delete_memory(project.id, 999));
    REQUIRE(controller.snapshot(project).error_message == "Memory not found");

    controller.clear_feedback();
    REQUIRE(!controller.snapshot(project).error_message.has_value());
}
