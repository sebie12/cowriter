#include "controllers/project_modal_controller.hpp"

#include <cctype>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace cowriter {

namespace {

std::string trim_whitespace(std::string_view text) {
    std::size_t start_offset = 0;
    while (start_offset < text.size() &&
           std::isspace(static_cast<unsigned char>(text[start_offset])) != 0) {
        ++start_offset;
    }
    std::size_t end_offset = text.size();
    while (end_offset > start_offset &&
           std::isspace(static_cast<unsigned char>(text[end_offset - 1])) != 0) {
        --end_offset;
    }
    return std::string(text.substr(start_offset, end_offset - start_offset));
}

std::string format_grouped_number(std::size_t number) {
    const std::string raw_digits = std::to_string(number);
    if (raw_digits.size() <= 3) {
        return raw_digits;
    }
    std::string grouped_digits;
    grouped_digits.reserve(raw_digits.size() + raw_digits.size() / 3);
    const std::size_t leading_group_size = raw_digits.size() % 3;
    for (std::size_t digit_index = 0; digit_index < raw_digits.size(); ++digit_index) {
        if (digit_index > 0 &&
            (digit_index == leading_group_size ||
             (digit_index > leading_group_size &&
              (digit_index - leading_group_size) % 3 == 0))) {
            grouped_digits.push_back(',');
        }
        grouped_digits.push_back(raw_digits[digit_index]);
    }
    return grouped_digits;
}

void merge_optional_setting(
    std::string& target_field, const std::optional<std::string>& suggested_value) {
    if (!suggested_value.has_value()) {
        return;
    }
    const std::string trimmed_value = trim_whitespace(*suggested_value);
    if (!trimmed_value.empty()) {
        target_field = trimmed_value;
    }
}

std::string build_suggestion_note(const ProjectSettingsSuggestion& suggestion) {
    if (suggestion.essay_file.has_value()) {
        const std::string essay_filename = trim_whitespace(*suggestion.essay_file);
        if (!essay_filename.empty()) {
            return "Filled from " + essay_filename + ". Review the fields before continuing.";
        }
    }
    return "Filled from your description. Review the fields before continuing.";
}

}  // namespace

ProjectSettings default_project_settings() {
    return ProjectSettings{
        .tone = "Academic",
        .writing_style = "Formal",
        .academic_level = "Masters",
        .language = "English",
        .essay_type = "Argumentative",
        .additional_instructions = "",
    };
}

std::size_t utf8_codepoint_count(std::string_view text) {
    std::size_t codepoint_count = 0;
    for (unsigned char byte : text) {
        if ((byte & 0xC0u) != 0x80u) {
            ++codepoint_count;
        }
    }
    return codepoint_count;
}

std::string truncate_utf8_codepoints(std::string_view text, std::size_t max_codepoints) {
    if (max_codepoints == 0 || text.empty()) {
        return {};
    }
    std::size_t seen_codepoints = 0;
    std::size_t byte_index = 0;
    while (byte_index < text.size()) {
        const auto byte = static_cast<unsigned char>(text[byte_index]);
        if ((byte & 0xC0u) != 0x80u) {
            if (seen_codepoints == max_codepoints) {
                break;
            }
            ++seen_codepoints;
        }
        ++byte_index;
    }
    return std::string(text.substr(0, byte_index));
}

std::optional<CharacterCountDisplay> format_character_count(
    std::string_view text, std::size_t max_length) {
    const std::size_t current_length = utf8_codepoint_count(text);
    const double minimum_visible_length =
        static_cast<double>(max_length) * kProjectModalLimits.character_count_threshold;
    if (static_cast<double>(current_length) < minimum_visible_length) {
        return std::nullopt;
    }
    if (current_length > max_length) {
        const std::size_t excess_characters = current_length - max_length;
        const char* unit_label = (excess_characters == 1) ? " character" : " characters";
        return CharacterCountDisplay{
            .label = format_grouped_number(excess_characters) + unit_label + " over the " +
                     format_grouped_number(max_length) + " limit",
            .over_limit = true,
        };
    }
    return CharacterCountDisplay{
        .label = format_grouped_number(current_length) + " / " + format_grouped_number(max_length),
        .over_limit = false,
    };
}

ProjectModalController::ProjectModalController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {
    reset_form();
}

ProjectModalSnapshot ProjectModalController::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ProjectModalSnapshot{
        .is_open = is_open_,
        .title = title_,
        .folder_path = folder_path_,
        .brief = brief_,
        .settings = settings_,
        .suggesting = suggesting_,
        .submitting = submitting_,
        .title_invalid = title_invalid_,
        .note_message = note_message_,
        .error_message = error_message_,
        .form_revision = form_revision_,
        .title_revision = title_revision_,
    };
}

bool ProjectModalController::is_open() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return is_open_;
}

void ProjectModalController::open() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_open_) {
        return;
    }
    is_open_ = true;
    title_invalid_ = false;
    note_message_.reset();
    error_message_.reset();
}

void ProjectModalController::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (submitting_) {
        return;
    }
    is_open_ = false;
    reset_form_locked();
}

void ProjectModalController::reset_form() {
    std::lock_guard<std::mutex> lock(mutex_);
    reset_form_locked();
}

void ProjectModalController::reset_form_locked() {
    title_.clear();
    folder_path_.clear();
    brief_.clear();
    settings_ = default_project_settings();
    suggesting_ = false;
    submitting_ = false;
    title_invalid_ = false;
    note_message_.reset();
    error_message_.reset();
    ++form_revision_;
    ++title_revision_;
    ++session_token_;
}

void ProjectModalController::set_title(std::string title) {
    std::lock_guard<std::mutex> lock(mutex_);
    title_ = std::move(title);
    title_invalid_ = false;
    error_message_.reset();
}

void ProjectModalController::set_folder_path(std::string folder_path) {
    std::lock_guard<std::mutex> lock(mutex_);
    folder_path_ = std::move(folder_path);
    error_message_.reset();
}

void ProjectModalController::set_brief(std::string brief) {
    std::lock_guard<std::mutex> lock(mutex_);
    brief_ = std::move(brief);
    error_message_.reset();
}

void ProjectModalController::set_tone(std::string tone) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.tone = std::move(tone);
    error_message_.reset();
}

void ProjectModalController::set_writing_style(std::string writing_style) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.writing_style = std::move(writing_style);
    error_message_.reset();
}

void ProjectModalController::set_academic_level(std::string academic_level) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.academic_level = std::move(academic_level);
    error_message_.reset();
}

void ProjectModalController::set_language(std::string language) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.language = std::move(language);
    error_message_.reset();
}

void ProjectModalController::set_essay_type(std::string essay_type) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.essay_type = std::move(essay_type);
    error_message_.reset();
}

void ProjectModalController::set_additional_instructions(std::string additional_instructions) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.additional_instructions = std::move(additional_instructions);
    error_message_.reset();
}

std::optional<std::string> ProjectModalController::validate_for_submit() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return validate_for_submit_locked();
}

std::optional<std::string> ProjectModalController::validate_for_submit_locked() const {
    const std::string trimmed_title = trim_whitespace(title_);
    if (trimmed_title.empty()) {
        title_invalid_ = true;
        return std::string("Enter a title to continue.");
    }
    if (utf8_codepoint_count(trimmed_title) > kProjectModalLimits.max_title_length) {
        title_invalid_ = true;
        return "Shorten the title to " +
               format_grouped_number(kProjectModalLimits.max_title_length) + " characters.";
    }
    title_invalid_ = false;

    if (utf8_codepoint_count(settings_.additional_instructions) >
        kProjectModalLimits.max_additional_instructions_length) {
        return "Shorten the additional instructions to " +
               format_grouped_number(kProjectModalLimits.max_additional_instructions_length) +
               " characters.";
    }
    return std::nullopt;
}

bool ProjectModalController::fill_with_ai(
    std::int64_t connection_id, const std::string& provider, const std::string& model) {
    SuggestSettingsRequest suggestion_request;
    std::shared_ptr<IApiClient> client;
    std::uint64_t active_session_token = 0;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (submitting_ || suggesting_) {
            return false;
        }
        if (!api_client_) {
            error_message_ = "API client is not configured.";
            note_message_.reset();
            return false;
        }

        const std::string trimmed_provider = trim_whitespace(provider);
        const std::string trimmed_model = trim_whitespace(model);
        if (connection_id <= 0 || trimmed_provider.empty() || trimmed_model.empty()) {
            error_message_ = "Select a model in Settings to fill this in with AI.";
            note_message_.reset();
            return false;
        }

        const std::string trimmed_brief = trim_whitespace(brief_);
        const std::string trimmed_folder = trim_whitespace(folder_path_);
        if (trimmed_brief.empty() && trimmed_folder.empty()) {
            error_message_ = "Pick a project folder or describe the project first.";
            note_message_.reset();
            return false;
        }

        if (utf8_codepoint_count(brief_) > kProjectModalLimits.max_brief_length) {
            error_message_ = "Shorten the project description to " +
                             format_grouped_number(kProjectModalLimits.max_brief_length) +
                             " characters.";
            note_message_.reset();
            return false;
        }

        suggestion_request.connection_id = connection_id;
        suggestion_request.provider = trimmed_provider;
        suggestion_request.model = trimmed_model;
        if (!trimmed_brief.empty()) {
            suggestion_request.brief = trimmed_brief;
        }
        if (!trimmed_folder.empty()) {
            suggestion_request.path = trimmed_folder;
        }

        suggesting_ = true;
        error_message_.reset();
        note_message_.reset();
        active_session_token = session_token_;
        client = api_client_;
    }

    const ApiResult<ProjectSettingsSuggestion> suggestion_result =
        client->suggest_project_settings(suggestion_request);

    std::lock_guard<std::mutex> lock(mutex_);
    if (session_token_ != active_session_token) {
        return false;
    }

    suggesting_ = false;
    if (!suggestion_result.ok() || !suggestion_result.value.has_value()) {
        std::string failure_message = "Could not fill in the project.";
        if (suggestion_result.error.has_value() && !suggestion_result.error->message.empty()) {
            failure_message = suggestion_result.error->message;
        }
        error_message_ = std::move(failure_message);
        return false;
    }

    const ProjectSettingsSuggestion& suggestion = *suggestion_result.value;
    if (suggestion.title.has_value()) {
        const std::string suggested_title = trim_whitespace(*suggestion.title);
        if (!suggested_title.empty()) {
            title_ = truncate_utf8_codepoints(
                suggested_title, kProjectModalLimits.max_title_length);
            title_invalid_ = false;
            ++title_revision_;
        }
    }

    merge_optional_setting(settings_.tone, suggestion.settings.tone);
    merge_optional_setting(settings_.writing_style, suggestion.settings.writing_style);
    merge_optional_setting(settings_.academic_level, suggestion.settings.academic_level);
    merge_optional_setting(settings_.language, suggestion.settings.language);
    merge_optional_setting(settings_.essay_type, suggestion.settings.essay_type);

    note_message_ = build_suggestion_note(suggestion);
    error_message_.reset();
    return true;
}

ApiResult<Project> ProjectModalController::submit_project() {
    CreateProjectInput create_input;
    std::shared_ptr<IApiClient> client;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (submitting_ || suggesting_) {
            return ApiResult<Project>::failure(
                409, "Another project operation is already in progress.");
        }

        const std::optional<std::string> validation_error = validate_for_submit_locked();
        if (validation_error.has_value()) {
            error_message_ = *validation_error;
            return ApiResult<Project>::failure(400, *validation_error);
        }

        if (!api_client_) {
            error_message_ = "API client is not configured.";
            return ApiResult<Project>::failure(0, *error_message_);
        }

        create_input.name = trim_whitespace(title_);
        create_input.settings = settings_;
        const std::string trimmed_folder = trim_whitespace(folder_path_);
        if (!trimmed_folder.empty()) {
            create_input.path = trimmed_folder;
        }

        submitting_ = true;
        error_message_.reset();
        client = api_client_;
    }

    ApiResult<Project> create_result = client->create_project(create_input);

    std::lock_guard<std::mutex> lock(mutex_);
    if (create_result.ok() && create_result.value.has_value()) {
        reset_form_locked();
        is_open_ = false;
        return create_result;
    }

    submitting_ = false;
    std::string failure_message = "Could not create the project.";
    if (create_result.error.has_value() && !create_result.error->message.empty()) {
        failure_message = create_result.error->message;
    }
    error_message_ = failure_message;
    return create_result;
}

void ProjectModalController::start_fill_with_ai(
    std::int64_t connection_id,
    std::string provider,
    std::string model,
    std::function<void(bool)> on_complete) {
    auto controller_owner = weak_from_this().lock();
    if (!controller_owner) {
        const bool filled = fill_with_ai(connection_id, provider, model);
        if (on_complete) {
            on_complete(filled);
        }
        return;
    }

    std::thread([controller = std::move(controller_owner),
                 connection_id,
                 provider = std::move(provider),
                 model = std::move(model),
                 on_complete = std::move(on_complete)]() {
        const bool filled = controller->fill_with_ai(connection_id, provider, model);
        if (on_complete) {
            on_complete(filled);
        }
    }).detach();
}

void ProjectModalController::start_submit_project(
    std::function<void(ApiResult<Project>)> on_complete) {
    auto controller_owner = weak_from_this().lock();
    if (!controller_owner) {
        ApiResult<Project> result = submit_project();
        if (on_complete) {
            on_complete(std::move(result));
        }
        return;
    }

    std::thread([controller = std::move(controller_owner),
                 on_complete = std::move(on_complete)]() {
        ApiResult<Project> result = controller->submit_project();
        if (on_complete) {
            on_complete(std::move(result));
        }
    }).detach();
}

}  // namespace cowriter
