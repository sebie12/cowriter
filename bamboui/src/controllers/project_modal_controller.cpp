#include "controllers/project_modal_controller.hpp"

#include <utility>

namespace cowriter {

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
    };
}

bool ProjectModalController::is_open() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return is_open_;
}

void ProjectModalController::open() {
    std::lock_guard<std::mutex> lock(mutex_);
    is_open_ = true;
}

void ProjectModalController::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    is_open_ = false;
}

void ProjectModalController::reset_form() {
    std::lock_guard<std::mutex> lock(mutex_);
    title_.clear();
    folder_path_.clear();
    brief_.clear();
    settings_ = ProjectSettings{
        .tone = "Academic",
        .writing_style = "Formal",
        .academic_level = "Masters",
        .language = "English",
        .essay_type = "Argumentative",
        .additional_instructions = "",
    };
    suggesting_ = false;
    submitting_ = false;
    title_invalid_ = false;
    note_message_.reset();
    error_message_.reset();
}

void ProjectModalController::set_title(std::string title) {
    std::lock_guard<std::mutex> lock(mutex_);
    title_ = std::move(title);
}
void ProjectModalController::set_folder_path(std::string folder_path) {
    std::lock_guard<std::mutex> lock(mutex_);
    folder_path_ = std::move(folder_path);
}
void ProjectModalController::set_brief(std::string brief) {
    std::lock_guard<std::mutex> lock(mutex_);
    brief_ = std::move(brief);
}
void ProjectModalController::set_tone(std::string tone) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.tone = std::move(tone);
}
void ProjectModalController::set_writing_style(std::string writing_style) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.writing_style = std::move(writing_style);
}
void ProjectModalController::set_academic_level(std::string academic_level) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.academic_level = std::move(academic_level);
}
void ProjectModalController::set_language(std::string language) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.language = std::move(language);
}
void ProjectModalController::set_essay_type(std::string essay_type) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.essay_type = std::move(essay_type);
}
void ProjectModalController::set_additional_instructions(std::string additional_instructions) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_.additional_instructions = std::move(additional_instructions);
}

std::optional<std::string> ProjectModalController::validate_for_submit() const {
    return std::nullopt;
}
bool ProjectModalController::fill_with_ai(std::int64_t, const std::string&, const std::string&) {
    return false;
}
ApiResult<Project> ProjectModalController::submit_project() {
    return ApiResult<Project>::failure(0, "not implemented");
}

}  // namespace cowriter
