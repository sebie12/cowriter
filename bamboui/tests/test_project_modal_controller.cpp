#include <future>
#include <memory>
#include <optional>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "controllers/project_modal_controller.hpp"
#include "core/text_utils.hpp"
#include "fake_api_client.hpp"

namespace {

std::string repeat_utf8(const std::string& unit, std::size_t count) {
    std::string repeated;
    repeated.reserve(unit.size() * count);
    for (std::size_t index = 0; index < count; ++index) {
        repeated += unit;
    }
    return repeated;
}

}  // namespace

TEST_CASE("ProjectModalController opens, closes, and resets form state", "[project_modal][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProjectModalController controller(fake_api);

    REQUIRE_FALSE(controller.is_open());
    const auto initial_snapshot = controller.snapshot();
    REQUIRE(initial_snapshot.title.empty());
    REQUIRE(initial_snapshot.folder_path.empty());
    REQUIRE(initial_snapshot.brief.empty());
    REQUIRE(initial_snapshot.settings == cowriter::default_project_settings());

    controller.open();
    REQUIRE(controller.is_open());

    controller.set_title("Urban Housing Shifts");
    controller.set_folder_path("/home/student/essays/housing");
    controller.set_brief("Sociology term paper");
    controller.set_tone("Analytical");
    controller.set_writing_style("Concise");
    controller.set_academic_level("Doctoral");
    controller.set_language("Spanish");
    controller.set_essay_type("Expository");
    controller.set_additional_instructions("Use APA 7th edition.");

    const auto edited_snapshot = controller.snapshot();
    REQUIRE(edited_snapshot.title == "Urban Housing Shifts");
    REQUIRE(edited_snapshot.folder_path == "/home/student/essays/housing");
    REQUIRE(edited_snapshot.brief == "Sociology term paper");
    REQUIRE(edited_snapshot.settings.tone == "Analytical");
    REQUIRE(edited_snapshot.settings.writing_style == "Concise");
    REQUIRE(edited_snapshot.settings.academic_level == "Doctoral");
    REQUIRE(edited_snapshot.settings.language == "Spanish");
    REQUIRE(edited_snapshot.settings.essay_type == "Expository");
    REQUIRE(edited_snapshot.settings.additional_instructions == "Use APA 7th edition.");

    controller.reset_form();
    const auto reset_snapshot = controller.snapshot();
    REQUIRE(reset_snapshot.is_open);
    REQUIRE(reset_snapshot.title.empty());
    REQUIRE(reset_snapshot.folder_path.empty());
    REQUIRE(reset_snapshot.brief.empty());
    REQUIRE(reset_snapshot.settings == cowriter::default_project_settings());
    REQUIRE_FALSE(reset_snapshot.title_invalid);
    REQUIRE_FALSE(reset_snapshot.note_message.has_value());
    REQUIRE_FALSE(reset_snapshot.error_message.has_value());
    REQUIRE(reset_snapshot.form_revision > edited_snapshot.form_revision);

    controller.set_title("Draft Before Close");
    controller.close();
    const auto closed_snapshot = controller.snapshot();
    REQUIRE_FALSE(closed_snapshot.is_open);
    REQUIRE(closed_snapshot.title.empty());
    REQUIRE(closed_snapshot.settings == cowriter::default_project_settings());
}

TEST_CASE("ProjectModalController validates title and additional instructions limits",
          "[project_modal][controller][validation]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProjectModalController controller(fake_api);
    controller.open();

    SECTION("blank or whitespace-only title is rejected and marks title_invalid") {
        controller.set_title("   \t\n  ");
        const auto validation_error = controller.validate_for_submit();
        REQUIRE(validation_error.has_value());
        REQUIRE(*validation_error == "Enter a title to continue.");
        REQUIRE(controller.snapshot().title_invalid);
    }

    SECTION("title over 200 code points is rejected while 200 multibyte code points pass") {
        controller.set_title(repeat_utf8("\xC3\xA9", 200));  // 200 'é' code points
        REQUIRE_FALSE(controller.validate_for_submit().has_value());
        REQUIRE_FALSE(controller.snapshot().title_invalid);

        controller.set_title(repeat_utf8("\xC3\xA9", 201));
        const auto validation_error = controller.validate_for_submit();
        REQUIRE(validation_error.has_value());
        REQUIRE(*validation_error == "Shorten the title to 200 characters.");
        REQUIRE(controller.snapshot().title_invalid);

        // Editing the title clears title_invalid immediately
        controller.set_title("Valid Title");
        REQUIRE_FALSE(controller.snapshot().title_invalid);
        REQUIRE_FALSE(controller.validate_for_submit().has_value());
    }

    SECTION("additional instructions over 1000 code points are rejected without marking title_invalid") {
        controller.set_title("Valid Essay Title");
        controller.set_additional_instructions(std::string(1000, 'a'));
        REQUIRE_FALSE(controller.validate_for_submit().has_value());

        controller.set_additional_instructions(std::string(1001, 'a'));
        const auto validation_error = controller.validate_for_submit();
        REQUIRE(validation_error.has_value());
        REQUIRE(*validation_error == "Shorten the additional instructions to 1,000 characters.");
        REQUIRE_FALSE(controller.snapshot().title_invalid);
    }
}

TEST_CASE("Character count formatting mirrors desktop thresholds and grouping",
          "[project_modal][controller][limits]") {
    REQUIRE_FALSE(cowriter::format_character_count("short", 200).has_value());

    const auto near_limit = cowriter::format_character_count(std::string(160, 'x'), 200);
    REQUIRE(near_limit.has_value());
    REQUIRE(near_limit->label == "160 / 200");
    REQUIRE_FALSE(near_limit->over_limit);

    const auto one_over = cowriter::format_character_count(std::string(201, 'x'), 200);
    REQUIRE(one_over.has_value());
    REQUIRE(one_over->label == "1 character over the 200 limit");
    REQUIRE(one_over->over_limit);

    const auto many_over = cowriter::format_character_count(std::string(1002, 'x'), 1000);
    REQUIRE(many_over.has_value());
    REQUIRE(many_over->label == "2 characters over the 1,000 limit");
    REQUIRE(many_over->over_limit);
}

TEST_CASE("ProjectModalController fill_with_ai merges suggestions and preserves additional instructions",
          "[project_modal][controller][ai]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProjectModalController controller(fake_api);
    controller.open();

    SECTION("fails cleanly when neither brief nor folder path is provided") {
        bool api_called = false;
        fake_api->on_suggest_project_settings = [&](const cowriter::SuggestSettingsRequest&) {
            api_called = true;
            return cowriter::ApiResult<cowriter::ProjectSettingsSuggestion>::success(
                cowriter::ProjectSettingsSuggestion{});
        };

        REQUIRE_FALSE(controller.fill_with_ai(1, "openai", "gpt-4o"));
        REQUIRE_FALSE(api_called);
        const auto modal_state = controller.snapshot();
        REQUIRE(modal_state.error_message.has_value());
        REQUIRE(*modal_state.error_message == "Pick a project folder or describe the project first.");
        REQUIRE_FALSE(modal_state.note_message.has_value());
    }

    SECTION("fails cleanly when brief exceeds 1000 characters") {
        bool api_called = false;
        fake_api->on_suggest_project_settings = [&](const cowriter::SuggestSettingsRequest&) {
            api_called = true;
            return cowriter::ApiResult<cowriter::ProjectSettingsSuggestion>::success(
                cowriter::ProjectSettingsSuggestion{});
        };

        controller.set_brief(std::string(1001, 'b'));
        REQUIRE_FALSE(controller.fill_with_ai(1, "openai", "gpt-4o"));
        REQUIRE_FALSE(api_called);
        const auto modal_state = controller.snapshot();
        REQUIRE(modal_state.error_message.has_value());
        REQUIRE(*modal_state.error_message == "Shorten the project description to 1,000 characters.");
    }

    SECTION("fills from brief, merges partial settings, truncates overly long title, and preserves additional instructions") {
        cowriter::SuggestSettingsRequest captured_request;
        fake_api->on_suggest_project_settings =
            [&](const cowriter::SuggestSettingsRequest& request) {
                captured_request = request;
                cowriter::ProjectSettingsSuggestion suggestion;
                suggestion.title = repeat_utf8("\xC3\xA9", 215);
                suggestion.settings.tone = "Neutral";
                suggestion.settings.language = "Spanish";
                return cowriter::ApiResult<cowriter::ProjectSettingsSuggestion>::success(suggestion);
            };

        controller.set_brief("  Remote work impact on housing prices  ");
        controller.set_additional_instructions("Keep bibliography in Chicago style.");
        const std::uint64_t revision_before = controller.snapshot().title_revision;

        REQUIRE(controller.fill_with_ai(7, "openai", "gpt-4o-mini"));
        REQUIRE(captured_request.connection_id == 7);
        REQUIRE(captured_request.provider == "openai");
        REQUIRE(captured_request.model == "gpt-4o-mini");
        REQUIRE(captured_request.brief == std::optional<std::string>("Remote work impact on housing prices"));
        REQUIRE_FALSE(captured_request.path.has_value());

        const auto modal_state = controller.snapshot();
        REQUIRE(cowriter::TextUtils::utf8_codepoint_count(modal_state.title) == 200);
        REQUIRE(modal_state.title_revision == revision_before + 1);
        REQUIRE(modal_state.settings.tone == "Neutral");
        REQUIRE(modal_state.settings.language == "Spanish");
        REQUIRE(modal_state.settings.writing_style == "Formal");
        REQUIRE(modal_state.settings.academic_level == "Masters");
        REQUIRE(modal_state.settings.essay_type == "Argumentative");
        REQUIRE(modal_state.settings.additional_instructions == "Keep bibliography in Chicago style.");
        REQUIRE(modal_state.note_message ==
                std::optional<std::string>(
                    "Filled from your description. Review the fields before continuing."));
        REQUIRE_FALSE(modal_state.error_message.has_value());
        REQUIRE_FALSE(modal_state.suggesting);
    }

    SECTION("fills from folder essay file and includes filename in note message") {
        cowriter::SuggestSettingsRequest captured_request;
        fake_api->on_suggest_project_settings =
            [&](const cowriter::SuggestSettingsRequest& request) {
                captured_request = request;
                cowriter::ProjectSettingsSuggestion suggestion;
                suggestion.title = "Housing Markets After Remote Work";
                suggestion.settings.academic_level = "Doctoral";
                suggestion.settings.essay_type = "Analytical";
                suggestion.essay_file = "draft/main.tex";
                return cowriter::ApiResult<cowriter::ProjectSettingsSuggestion>::success(suggestion);
            };

        controller.set_folder_path("  /home/student/thesis  ");
        controller.set_additional_instructions("Preserve LaTeX macros.");

        REQUIRE(controller.fill_with_ai(3, "gemini", "gemini-2.5-pro"));
        REQUIRE_FALSE(captured_request.brief.has_value());
        REQUIRE(captured_request.path == std::optional<std::string>("/home/student/thesis"));

        const auto modal_state = controller.snapshot();
        REQUIRE(modal_state.title == "Housing Markets After Remote Work");
        REQUIRE(modal_state.settings.academic_level == "Doctoral");
        REQUIRE(modal_state.settings.essay_type == "Analytical");
        REQUIRE(modal_state.settings.additional_instructions == "Preserve LaTeX macros.");
        REQUIRE(modal_state.note_message ==
                std::optional<std::string>(
                    "Filled from draft/main.tex. Review the fields before continuing."));
        REQUIRE_FALSE(modal_state.error_message.has_value());
    }

    SECTION("surfaces backend error when suggest_project_settings fails") {
        fake_api->on_suggest_project_settings = [&](const cowriter::SuggestSettingsRequest&) {
            return cowriter::ApiResult<cowriter::ProjectSettingsSuggestion>::failure(
                502, "Model timed out while inspecting the essay.");
        };

        controller.set_brief("Climate adaptation policy");
        REQUIRE_FALSE(controller.fill_with_ai(2, "ollama", "llama3.2"));

        const auto modal_state = controller.snapshot();
        REQUIRE_FALSE(modal_state.suggesting);
        REQUIRE(modal_state.error_message ==
                std::optional<std::string>("Model timed out while inspecting the essay."));
        REQUIRE_FALSE(modal_state.note_message.has_value());
    }

    SECTION("rejects missing model configuration before calling backend") {
        bool api_called = false;
        fake_api->on_suggest_project_settings = [&](const cowriter::SuggestSettingsRequest&) {
            api_called = true;
            return cowriter::ApiResult<cowriter::ProjectSettingsSuggestion>::success(
                cowriter::ProjectSettingsSuggestion{});
        };

        controller.set_brief("Renewable energy transition");
        REQUIRE_FALSE(controller.fill_with_ai(0, "openai", "gpt-4o"));
        REQUIRE_FALSE(controller.fill_with_ai(1, "", "gpt-4o"));
        REQUIRE_FALSE(controller.fill_with_ai(1, "openai", "   "));
        REQUIRE_FALSE(api_called);
        REQUIRE(controller.snapshot().error_message ==
                std::optional<std::string>("Select a model in Settings to fill this in with AI."));
    }

    SECTION("ignores stale AI suggestion if modal closes while request is in flight") {
        fake_api->on_suggest_project_settings = [&](const cowriter::SuggestSettingsRequest&) {
            controller.close();
            cowriter::ProjectSettingsSuggestion suggestion;
            suggestion.title = "Stale Suggested Title";
            suggestion.settings.tone = "Conversational";
            return cowriter::ApiResult<cowriter::ProjectSettingsSuggestion>::success(suggestion);
        };

        controller.set_brief("Quantum computing history");
        REQUIRE_FALSE(controller.fill_with_ai(4, "openai", "gpt-4o"));

        const auto modal_state = controller.snapshot();
        REQUIRE_FALSE(modal_state.is_open);
        REQUIRE(modal_state.title.empty());
        REQUIRE(modal_state.settings == cowriter::default_project_settings());
        REQUIRE_FALSE(modal_state.note_message.has_value());
    }
}

TEST_CASE("ProjectModalController submit_project creates project or surfaces errors",
          "[project_modal][controller][submit]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProjectModalController controller(fake_api);
    controller.open();

    SECTION("rejects invalid form before calling backend") {
        bool create_called = false;
        fake_api->on_create_project = [&](const cowriter::CreateProjectInput&) {
            create_called = true;
            return cowriter::ApiResult<cowriter::Project>::success(cowriter::Project{});
        };

        controller.set_title("   ");
        const auto result = controller.submit_project();
        REQUIRE_FALSE(result.ok());
        REQUIRE_FALSE(create_called);
        REQUIRE(result.error.has_value());
        REQUIRE(result.error->status_code == 400);

        const auto modal_state = controller.snapshot();
        REQUIRE(modal_state.is_open);
        REQUIRE(modal_state.title_invalid);
        REQUIRE(modal_state.error_message ==
                std::optional<std::string>("Enter a title to continue."));
    }

    SECTION("creates project with trimmed title and resets/closes modal on success") {
        cowriter::CreateProjectInput captured_input;
        fake_api->on_create_project = [&](const cowriter::CreateProjectInput& input) {
            captured_input = input;
            cowriter::Project created_project;
            created_project.id = "42";
            created_project.title = input.name;
            created_project.path = input.path;
            created_project.settings = input.settings;
            return cowriter::ApiResult<cowriter::Project>::success(created_project);
        };

        controller.set_title("  Climate Governance  ");
        controller.set_folder_path("  /tmp/climate  ");
        controller.set_tone("Persuasive");
        controller.set_additional_instructions("Cite UN IPCC AR6.");

        const auto result = controller.submit_project();
        REQUIRE(result.ok());
        REQUIRE(result.value.has_value());
        REQUIRE(result.value->id == "42");
        REQUIRE(result.value->title == "Climate Governance");

        REQUIRE(captured_input.name == "Climate Governance");
        REQUIRE(captured_input.path == std::optional<std::string>("/tmp/climate"));
        REQUIRE(captured_input.settings.has_value());
        REQUIRE(captured_input.settings->tone == "Persuasive");
        REQUIRE(captured_input.settings->additional_instructions == "Cite UN IPCC AR6.");

        const auto modal_state = controller.snapshot();
        REQUIRE_FALSE(modal_state.is_open);
        REQUIRE_FALSE(modal_state.submitting);
        REQUIRE(modal_state.title.empty());
        REQUIRE(modal_state.folder_path.empty());
        REQUIRE(modal_state.settings == cowriter::default_project_settings());
        REQUIRE_FALSE(modal_state.error_message.has_value());
    }

    SECTION("cannot be closed while submit_project is in flight") {
        bool stayed_open_during_submit = false;
        fake_api->on_create_project = [&](const cowriter::CreateProjectInput& input) {
            controller.close();
            stayed_open_during_submit = controller.is_open();
            cowriter::Project created_project;
            created_project.id = "99";
            created_project.title = input.name;
            return cowriter::ApiResult<cowriter::Project>::success(created_project);
        };

        controller.set_title("In-Flight Project");
        const auto result = controller.submit_project();
        REQUIRE(result.ok());
        REQUIRE(stayed_open_during_submit);
        REQUIRE_FALSE(controller.is_open());
    }

    SECTION("keeps modal open and surfaces backend 409 duplicate error") {
        fake_api->on_create_project = [&](const cowriter::CreateProjectInput&) {
            return cowriter::ApiResult<cowriter::Project>::failure(
                409, "Another project already uses this title.");
        };

        controller.set_title("Existing Essay");
        controller.set_folder_path("/tmp/existing");

        const auto result = controller.submit_project();
        REQUIRE_FALSE(result.ok());
        REQUIRE(result.error.has_value());
        REQUIRE(result.error->status_code == 409);

        const auto modal_state = controller.snapshot();
        REQUIRE(modal_state.is_open);
        REQUIRE_FALSE(modal_state.submitting);
        REQUIRE(modal_state.title == "Existing Essay");
        REQUIRE(modal_state.folder_path == "/tmp/existing");
        REQUIRE(modal_state.error_message ==
                std::optional<std::string>("Another project already uses this title."));
    }
}

TEST_CASE("ProjectModalController async launchers run on worker threads and notify completion",
          "[project_modal][controller][async]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    auto controller = std::make_shared<cowriter::ProjectModalController>(fake_api);
    controller->open();

    fake_api->on_suggest_project_settings = [](const cowriter::SuggestSettingsRequest&) {
        cowriter::ProjectSettingsSuggestion suggestion;
        suggestion.title = "Async Suggested Essay";
        suggestion.settings.tone = "Analytical";
        return cowriter::ApiResult<cowriter::ProjectSettingsSuggestion>::success(suggestion);
    };
    fake_api->on_create_project = [](const cowriter::CreateProjectInput& input) {
        cowriter::Project created_project;
        created_project.id = "108";
        created_project.title = input.name;
        created_project.settings = input.settings;
        return cowriter::ApiResult<cowriter::Project>::success(created_project);
    };

    controller->set_brief("Async workflow verification");
    std::promise<bool> fill_promise;
    auto fill_future = fill_promise.get_future();
    controller->start_fill_with_ai(
        5, "openai", "gpt-4o", [&](bool filled) { fill_promise.set_value(filled); });
    REQUIRE(fill_future.get());
    REQUIRE(controller->snapshot().title == "Async Suggested Essay");

    std::promise<cowriter::ApiResult<cowriter::Project>> submit_promise;
    auto submit_future = submit_promise.get_future();
    controller->start_submit_project(
        [&](cowriter::ApiResult<cowriter::Project> result) {
            submit_promise.set_value(std::move(result));
        });
    const auto created_result = submit_future.get();
    REQUIRE(created_result.ok());
    REQUIRE(created_result.value->id == "108");
    REQUIRE(created_result.value->title == "Async Suggested Essay");
    REQUIRE_FALSE(controller->is_open());
}
