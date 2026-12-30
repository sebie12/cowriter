#include "controllers/instructions_controller.hpp"

#include <utility>

namespace cowriter {

InstructionsController::InstructionsController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

InstructionsSnapshot InstructionsController::snapshot(const Project& project) const {
    std::lock_guard<std::mutex> lock(mutex_);
    InstructionsSnapshot view_snapshot;
    view_snapshot.project_id = project.id;
    const auto draft_entry = drafts_by_project_.find(project.id);
    if (draft_entry != drafts_by_project_.end() && draft_entry->second.initialized) {
        view_snapshot.settings = draft_entry->second.settings;
        view_snapshot.prompt_overrides = draft_entry->second.prompt_overrides;
    } else {
        view_snapshot.settings = project.settings.value_or(ProjectSettings{});
        view_snapshot.prompt_overrides = project.prompt_overrides;
    }
    view_snapshot.prompt_sections = prompt_sections_;
    const auto memory_entry = memories_by_project_.find(project.id);
    if (memory_entry != memories_by_project_.end()) {
        view_snapshot.memories = memory_entry->second;
    }
    view_snapshot.new_memory_topic = new_memory_topic_;
    view_snapshot.new_memory_content = new_memory_content_;
    view_snapshot.saving = saving_;
    view_snapshot.loading = loading_;
    view_snapshot.status_message = status_message_;
    view_snapshot.error_message = error_message_;
    return view_snapshot;
}

void InstructionsController::initialize_draft_if_needed(const Project&) {}
void InstructionsController::set_tone(const Project&, std::string) {}
void InstructionsController::set_writing_style(const Project&, std::string) {}
void InstructionsController::set_academic_level(const Project&, std::string) {}
void InstructionsController::set_language(const Project&, std::string) {}
void InstructionsController::set_essay_type(const Project&, std::string) {}
void InstructionsController::set_additional_instructions(const Project&, std::string) {}
void InstructionsController::set_prompt_override(const Project&, const std::string&, std::string) {}
void InstructionsController::discard_draft(const std::string&) {}
void InstructionsController::set_new_memory_topic(std::string topic) {
    std::lock_guard<std::mutex> lock(mutex_);
    new_memory_topic_ = std::move(topic);
}
void InstructionsController::set_new_memory_content(std::string content) {
    std::lock_guard<std::mutex> lock(mutex_);
    new_memory_content_ = std::move(content);
}
bool InstructionsController::has_unsaved_changes(const Project&) const { return false; }
std::optional<std::string> InstructionsController::validate_draft(const Project&) const {
    return std::nullopt;
}
std::vector<std::string> InstructionsController::missing_prompt_tools(
    const PromptSection&, const std::string&) const {
    return {};
}
void InstructionsController::load_prompt_sections() {}
void InstructionsController::refresh_memories(const std::string&) {}
ApiResult<Project> InstructionsController::save_instructions(const Project&) {
    return ApiResult<Project>::failure(0, "not implemented");
}
bool InstructionsController::create_memory(const std::string&) { return false; }
bool InstructionsController::toggle_memory_hidden(const std::string&, std::int64_t) { return false; }
bool InstructionsController::delete_memory(const std::string&, std::int64_t) { return false; }
bool InstructionsController::has_loaded_memories(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = loaded_memories_.find(project_id);
    return entry != loaded_memories_.end() && entry->second;
}
bool InstructionsController::has_loaded_prompt_sections() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return loaded_prompt_sections_;
}

}  // namespace cowriter
