#include "controllers/instructions_controller.hpp"

#include <algorithm>
#include <cctype>
#include <thread>
#include <utility>

#include "core/text_utils.hpp"

namespace cowriter {

namespace {

bool is_word_character(char character) {
    const auto unsigned_byte = static_cast<unsigned char>(character);
    return std::isalnum(unsigned_byte) != 0 || character == '_';
}

bool mentions_whole_word(std::string_view text, std::string_view word) {
    if (word.empty()) {
        return true;
    }
    std::size_t search_offset = 0;
    while (search_offset <= text.size()) {
        const std::size_t match_offset = text.find(word, search_offset);
        if (match_offset == std::string_view::npos) {
            return false;
        }
        const std::size_t match_end = match_offset + word.size();
        const bool boundary_before =
            (match_offset == 0) || !is_word_character(text[match_offset - 1]);
        const bool boundary_after =
            (match_end == text.size()) || !is_word_character(text[match_end]);
        if (boundary_before && boundary_after) {
            return true;
        }
        search_offset = match_offset + 1;
    }
    return false;
}

bool same_project_settings(const ProjectSettings& first, const ProjectSettings& second) {
    return first.tone == second.tone && first.writing_style == second.writing_style &&
           first.academic_level == second.academic_level && first.language == second.language &&
           first.essay_type == second.essay_type &&
           TextUtils::trim(first.additional_instructions) ==
               TextUtils::trim(second.additional_instructions);
}

ProjectSettings baseline_settings_for(const Project& project) {
    return project.settings.value_or(default_project_settings());
}

}  // namespace

ProjectSettings default_project_settings() {
    ProjectSettings defaults;
    defaults.tone = "Academic";
    defaults.writing_style = "Formal";
    defaults.academic_level = "Masters";
    defaults.language = "English";
    defaults.essay_type = "Argumentative";
    defaults.additional_instructions = "";
    return defaults;
}

std::string_view prompt_tool_phrase(std::string_view tool_name) {
    if (tool_name == "find_in_documents") return "search your sources for exact words";
    if (tool_name == "search_documents") return "search your sources by meaning";
    if (tool_name == "read_document") return "read a source";
    if (tool_name == "list_documents") return "list your sources";
    if (tool_name == "read_file") return "read the files in the project folder";
    if (tool_name == "list_files") return "list the files in the project folder";
    if (tool_name == "save_memory") return "save memories";
    if (tool_name == "update_project_settings") return "change the title and writing settings";
    return tool_name;
}

InstructionsController::InstructionsController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

InstructionsDraft& InstructionsController::ensure_draft_locked(const Project& project) {
    auto& draft = drafts_by_project_[project.id];
    if (!draft.initialized) {
        draft.settings = baseline_settings_for(project);
        draft.prompt_overrides = project.prompt_overrides;
        draft.initialized = true;
    }
    return draft;
}

ProjectSettings InstructionsController::effective_settings_locked(const Project& project) const {
    const auto draft_entry = drafts_by_project_.find(project.id);
    if (draft_entry != drafts_by_project_.end() && draft_entry->second.initialized) {
        return draft_entry->second.settings;
    }
    return baseline_settings_for(project);
}

std::map<std::string, std::string> InstructionsController::effective_overrides_locked(
    const Project& project) const {
    const auto draft_entry = drafts_by_project_.find(project.id);
    if (draft_entry != drafts_by_project_.end() && draft_entry->second.initialized) {
        return draft_entry->second.prompt_overrides;
    }
    return project.prompt_overrides;
}

std::map<std::string, std::string> InstructionsController::normalize_overrides_locked(
    const std::map<std::string, std::string>& raw_overrides) const {
    std::map<std::string, std::string> normalized;
    for (const auto& [section_key, override_text] : raw_overrides) {
        const std::string trimmed_override = TextUtils::trim(override_text);
        if (trimmed_override.empty()) {
            continue;
        }
        bool matches_default = false;
        for (const auto& prompt_section : prompt_sections_) {
            if (prompt_section.key == section_key) {
                if (trimmed_override == TextUtils::trim(prompt_section.default_text)) {
                    matches_default = true;
                }
                break;
            }
        }
        if (!matches_default) {
            normalized[section_key] = trimmed_override;
        }
    }
    return normalized;
}

bool InstructionsController::has_unsaved_changes_locked(const Project& project) const {
    const auto draft_entry = drafts_by_project_.find(project.id);
    if (draft_entry == drafts_by_project_.end() || !draft_entry->second.initialized) {
        return false;
    }
    const InstructionsDraft& draft = draft_entry->second;
    if (!same_project_settings(draft.settings, baseline_settings_for(project))) {
        return true;
    }
    const auto normalized_saved = normalize_overrides_locked(project.prompt_overrides);
    const auto normalized_draft = normalize_overrides_locked(draft.prompt_overrides);
    return normalized_saved != normalized_draft;
}

std::optional<std::string> InstructionsController::validate_draft_locked(
    const Project& project) const {
    const ProjectSettings active_settings = effective_settings_locked(project);
    const std::size_t additional_length =
        TextUtils::utf8_codepoint_count(active_settings.additional_instructions);
    if (additional_length > kInstructionsLimits.max_additional_instructions_length) {
        return "Additional instructions must be " +
               std::to_string(kInstructionsLimits.max_additional_instructions_length) +
               " characters or fewer.";
    }

    const auto active_overrides = effective_overrides_locked(project);
    for (const auto& [section_key, override_text] : active_overrides) {
        const std::size_t section_length = TextUtils::utf8_codepoint_count(override_text);
        if (section_length > kInstructionsLimits.max_section_length) {
            std::string section_label = section_key;
            for (const auto& prompt_section : prompt_sections_) {
                if (prompt_section.key == section_key && !prompt_section.label.empty()) {
                    section_label = prompt_section.label;
                    break;
                }
            }
            return "Prompt section \"" + section_label + "\" must be " +
                   std::to_string(kInstructionsLimits.max_section_length) +
                   " characters or fewer.";
        }
    }

    return std::nullopt;
}

InstructionsSnapshot InstructionsController::snapshot(const Project& project) const {
    std::lock_guard<std::mutex> lock(mutex_);
    InstructionsSnapshot view_snapshot;
    view_snapshot.project_id = project.id;
    view_snapshot.settings = effective_settings_locked(project);
    view_snapshot.prompt_overrides = effective_overrides_locked(project);
    view_snapshot.prompt_sections = prompt_sections_;
    const auto memory_entry = memories_by_project_.find(project.id);
    if (memory_entry != memories_by_project_.end()) {
        view_snapshot.memories = memory_entry->second;
    }
    view_snapshot.new_memory_topic = new_memory_topic_;
    view_snapshot.new_memory_content = new_memory_content_;
    view_snapshot.has_unsaved_changes = has_unsaved_changes_locked(project);
    view_snapshot.saving = saving_;
    view_snapshot.loading = loading_;
    view_snapshot.draft_revision = draft_revision_;
    view_snapshot.memory_form_revision = memory_form_revision_;
    view_snapshot.status_message = status_message_;
    view_snapshot.error_message = error_message_;
    return view_snapshot;
}

void InstructionsController::initialize_draft_if_needed(const Project& project) {
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_draft_locked(project);
}

void InstructionsController::set_tone(const Project& project, std::string tone) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& draft = ensure_draft_locked(project);
    draft.settings.tone = std::move(tone);
    status_message_.reset();
    error_message_.reset();
}

void InstructionsController::set_writing_style(
    const Project& project, std::string writing_style) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& draft = ensure_draft_locked(project);
    draft.settings.writing_style = std::move(writing_style);
    status_message_.reset();
    error_message_.reset();
}

void InstructionsController::set_academic_level(
    const Project& project, std::string academic_level) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& draft = ensure_draft_locked(project);
    draft.settings.academic_level = std::move(academic_level);
    status_message_.reset();
    error_message_.reset();
}

void InstructionsController::set_language(const Project& project, std::string language) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& draft = ensure_draft_locked(project);
    draft.settings.language = std::move(language);
    status_message_.reset();
    error_message_.reset();
}

void InstructionsController::set_essay_type(const Project& project, std::string essay_type) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& draft = ensure_draft_locked(project);
    draft.settings.essay_type = std::move(essay_type);
    status_message_.reset();
    error_message_.reset();
}

void InstructionsController::set_additional_instructions(
    const Project& project, std::string additional_instructions) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& draft = ensure_draft_locked(project);
    draft.settings.additional_instructions = std::move(additional_instructions);
    status_message_.reset();
    error_message_.reset();
}

void InstructionsController::set_prompt_override(
    const Project& project, const std::string& section_key, std::string override_text) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& draft = ensure_draft_locked(project);
    draft.prompt_overrides[section_key] = std::move(override_text);
    status_message_.reset();
    error_message_.reset();
}

void InstructionsController::reset_prompt_override(
    const Project& project, const std::string& section_key) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& draft = ensure_draft_locked(project);
    std::string default_section_text;
    for (const auto& prompt_section : prompt_sections_) {
        if (prompt_section.key == section_key) {
            default_section_text = prompt_section.default_text;
            break;
        }
    }
    draft.prompt_overrides[section_key] = std::move(default_section_text);
    ++draft_revision_;
    status_message_.reset();
    error_message_.reset();
}

void InstructionsController::discard_draft(const std::string& project_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    drafts_by_project_.erase(project_id);
    ++draft_revision_;
    status_message_.reset();
    error_message_.reset();
}

void InstructionsController::set_new_memory_topic(std::string topic) {
    std::lock_guard<std::mutex> lock(mutex_);
    new_memory_topic_ = std::move(topic);
    error_message_.reset();
}

void InstructionsController::set_new_memory_content(std::string content) {
    std::lock_guard<std::mutex> lock(mutex_);
    new_memory_content_ = std::move(content);
    error_message_.reset();
}

void InstructionsController::clear_feedback() {
    std::lock_guard<std::mutex> lock(mutex_);
    status_message_.reset();
    error_message_.reset();
}

bool InstructionsController::has_unsaved_changes(const Project& project) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return has_unsaved_changes_locked(project);
}

std::optional<std::string> InstructionsController::validate_draft(const Project& project) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return validate_draft_locked(project);
}

std::vector<std::string> InstructionsController::missing_prompt_tools(
    const PromptSection& section, const std::string& override_text) const {
    if (TextUtils::trim(override_text).empty()) {
        return {};
    }
    std::vector<std::string> missing_tools;
    for (const auto& tool_name : section.tools) {
        if (!mentions_whole_word(override_text, tool_name)) {
            missing_tools.push_back(tool_name);
        }
    }
    return missing_tools;
}

void InstructionsController::load_prompt_sections() {
    std::shared_ptr<IApiClient> api_client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        attempted_prompt_sections_ = true;
        if (!api_client_) {
            error_message_ = "API client is not configured.";
            return;
        }
        loading_ = true;
        error_message_.reset();
        api_client = api_client_;
    }

    auto sections_result = api_client->list_prompt_sections();

    std::lock_guard<std::mutex> lock(mutex_);
    loading_ = false;
    if (sections_result.ok()) {
        prompt_sections_ = std::move(*sections_result.value);
        loaded_prompt_sections_ = true;
        error_message_.reset();
    } else {
        error_message_ = sections_result.error.has_value() && !sections_result.error->message.empty()
                             ? sections_result.error->message
                             : "Failed to load prompt sections.";
    }
}

void InstructionsController::refresh_memories(const std::string& project_id) {
    std::shared_ptr<IApiClient> api_client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        attempted_memories_[project_id] = true;
        if (!api_client_) {
            error_message_ = "API client is not configured.";
            return;
        }
        loading_ = true;
        error_message_.reset();
        api_client = api_client_;
    }

    auto memories_result = api_client->list_memories(project_id);

    std::lock_guard<std::mutex> lock(mutex_);
    loading_ = false;
    if (memories_result.ok()) {
        memories_by_project_[project_id] = std::move(*memories_result.value);
        loaded_memories_[project_id] = true;
        error_message_.reset();
    } else {
        error_message_ = memories_result.error.has_value() && !memories_result.error->message.empty()
                             ? memories_result.error->message
                             : "Failed to load memories.";
    }
}

ApiResult<Project> InstructionsController::save_instructions(const Project& project) {
    std::shared_ptr<IApiClient> api_client;
    ProjectUpdate project_update;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (const auto validation_error = validate_draft_locked(project);
            validation_error.has_value()) {
            status_message_.reset();
            error_message_ = *validation_error;
            return ApiResult<Project>::failure(400, *validation_error);
        }
        if (!api_client_) {
            status_message_.reset();
            error_message_ = "API client is not configured.";
            return ApiResult<Project>::failure(0, "API client is not configured.");
        }

        project_update.settings = effective_settings_locked(project);
        project_update.prompt_overrides =
            normalize_overrides_locked(effective_overrides_locked(project));
        saving_ = true;
        status_message_.reset();
        error_message_.reset();
        api_client = api_client_;
    }

    auto update_result = api_client->update_project(project.id, project_update);

    std::lock_guard<std::mutex> lock(mutex_);
    saving_ = false;
    if (update_result.ok()) {
        drafts_by_project_.erase(project.id);
        ++draft_revision_;
        status_message_ = "Instructions saved.";
        error_message_.reset();
    } else {
        status_message_.reset();
        error_message_ = update_result.error.has_value() && !update_result.error->message.empty()
                             ? update_result.error->message
                             : "Failed to save instructions.";
    }
    return update_result;
}

bool InstructionsController::create_memory(const std::string& project_id) {
    std::shared_ptr<IApiClient> api_client;
    std::string trimmed_topic;
    std::string trimmed_content;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        trimmed_topic = TextUtils::trim(new_memory_topic_);
        trimmed_content = TextUtils::trim(new_memory_content_);
        if (trimmed_topic.empty()) {
            status_message_.reset();
            error_message_ = "Memory topic is required.";
            return false;
        }
        if (TextUtils::utf8_codepoint_count(trimmed_topic) > kInstructionsLimits.max_topic_length) {
            status_message_.reset();
            error_message_ = "Memory topic must be " +
                             std::to_string(kInstructionsLimits.max_topic_length) +
                             " characters or fewer.";
            return false;
        }
        if (trimmed_content.empty()) {
            status_message_.reset();
            error_message_ = "Memory content is required.";
            return false;
        }
        if (TextUtils::utf8_codepoint_count(trimmed_content) > kInstructionsLimits.max_memory_length) {
            status_message_.reset();
            error_message_ = "Memory content must be " +
                             std::to_string(kInstructionsLimits.max_memory_length) +
                             " characters or fewer.";
            return false;
        }
        if (!api_client_) {
            status_message_.reset();
            error_message_ = "API client is not configured.";
            return false;
        }
        saving_ = true;
        status_message_.reset();
        error_message_.reset();
        api_client = api_client_;
    }

    auto create_result = api_client->create_memory(project_id, trimmed_topic, trimmed_content, false);

    std::lock_guard<std::mutex> lock(mutex_);
    saving_ = false;
    if (!create_result.ok()) {
        status_message_.reset();
        error_message_ = create_result.error.has_value() && !create_result.error->message.empty()
                             ? create_result.error->message
                             : "Failed to create memory.";
        return false;
    }

    auto& project_memories = memories_by_project_[project_id];
    const auto existing_entry = std::find_if(
        project_memories.begin(),
        project_memories.end(),
        [&](const Memory& candidate) { return candidate.id == create_result.value->id; });
    if (existing_entry != project_memories.end()) {
        *existing_entry = *create_result.value;
    } else {
        project_memories.push_back(*create_result.value);
    }
    loaded_memories_[project_id] = true;
    attempted_memories_[project_id] = true;
    new_memory_topic_.clear();
    new_memory_content_.clear();
    ++memory_form_revision_;
    status_message_ = "Memory added.";
    error_message_.reset();
    return true;
}

bool InstructionsController::update_memory(
    const std::string& project_id,
    std::int64_t memory_id,
    std::string topic,
    std::string content) {
    const std::string trimmed_topic = TextUtils::trim(topic);
    const std::string trimmed_content = TextUtils::trim(content);
    std::shared_ptr<IApiClient> api_client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (trimmed_topic.empty()) {
            status_message_.reset();
            error_message_ = "Memory topic is required.";
            return false;
        }
        if (TextUtils::utf8_codepoint_count(trimmed_topic) > kInstructionsLimits.max_topic_length) {
            status_message_.reset();
            error_message_ = "Memory topic must be " +
                             std::to_string(kInstructionsLimits.max_topic_length) +
                             " characters or fewer.";
            return false;
        }
        if (trimmed_content.empty()) {
            status_message_.reset();
            error_message_ = "Memory content is required.";
            return false;
        }
        if (TextUtils::utf8_codepoint_count(trimmed_content) >
            kInstructionsLimits.max_memory_length) {
            status_message_.reset();
            error_message_ = "Memory content must be " +
                             std::to_string(kInstructionsLimits.max_memory_length) +
                             " characters or fewer.";
            return false;
        }
        if (!api_client_) {
            status_message_.reset();
            error_message_ = "API client is not configured.";
            return false;
        }
        saving_ = true;
        status_message_.reset();
        error_message_.reset();
        api_client = api_client_;
    }

    MemoryChanges memory_changes;
    memory_changes.topic = trimmed_topic;
    memory_changes.content = trimmed_content;
    auto update_result = api_client->update_memory(project_id, memory_id, memory_changes);

    std::lock_guard<std::mutex> lock(mutex_);
    saving_ = false;
    if (!update_result.ok()) {
        status_message_.reset();
        error_message_ = update_result.error.has_value() && !update_result.error->message.empty()
                             ? update_result.error->message
                             : "Failed to update memory.";
        return false;
    }

    auto& project_memories = memories_by_project_[project_id];
    const auto existing_entry = std::find_if(
        project_memories.begin(),
        project_memories.end(),
        [&](const Memory& candidate) { return candidate.id == update_result.value->id; });
    if (existing_entry != project_memories.end()) {
        *existing_entry = *update_result.value;
    } else {
        project_memories.push_back(*update_result.value);
    }
    status_message_ = "Memory updated.";
    error_message_.reset();
    return true;
}

bool InstructionsController::toggle_memory_hidden(
    const std::string& project_id, std::int64_t memory_id) {
    std::shared_ptr<IApiClient> api_client;
    bool next_hidden_state = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!api_client_) {
            status_message_.reset();
            error_message_ = "API client is not configured.";
            return false;
        }
        const auto list_entry = memories_by_project_.find(project_id);
        if (list_entry == memories_by_project_.end()) {
            status_message_.reset();
            error_message_ = "Memory not found.";
            return false;
        }
        const auto memory_entry = std::find_if(
            list_entry->second.begin(),
            list_entry->second.end(),
            [memory_id](const Memory& candidate) { return candidate.id == memory_id; });
        if (memory_entry == list_entry->second.end()) {
            status_message_.reset();
            error_message_ = "Memory not found.";
            return false;
        }
        next_hidden_state = !memory_entry->hidden;
        saving_ = true;
        status_message_.reset();
        error_message_.reset();
        api_client = api_client_;
    }

    MemoryChanges memory_changes;
    memory_changes.hidden = next_hidden_state;
    auto update_result = api_client->update_memory(project_id, memory_id, memory_changes);

    std::lock_guard<std::mutex> lock(mutex_);
    saving_ = false;
    if (!update_result.ok()) {
        status_message_.reset();
        error_message_ = update_result.error.has_value() && !update_result.error->message.empty()
                             ? update_result.error->message
                             : "Failed to update memory.";
        return false;
    }

    auto& project_memories = memories_by_project_[project_id];
    const auto existing_entry = std::find_if(
        project_memories.begin(),
        project_memories.end(),
        [&](const Memory& candidate) { return candidate.id == update_result.value->id; });
    if (existing_entry != project_memories.end()) {
        *existing_entry = *update_result.value;
    } else {
        project_memories.push_back(*update_result.value);
    }
    status_message_ =
        update_result.value->hidden ? "Memory hidden from model." : "Memory visible to model.";
    error_message_.reset();
    return true;
}

bool InstructionsController::delete_memory(const std::string& project_id, std::int64_t memory_id) {
    std::shared_ptr<IApiClient> api_client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!api_client_) {
            status_message_.reset();
            error_message_ = "API client is not configured.";
            return false;
        }
        saving_ = true;
        status_message_.reset();
        error_message_.reset();
        api_client = api_client_;
    }

    const EmptyResult delete_result = api_client->delete_memory(project_id, memory_id);

    std::lock_guard<std::mutex> lock(mutex_);
    saving_ = false;
    if (!delete_result.ok()) {
        status_message_.reset();
        error_message_ = delete_result.error.has_value() && !delete_result.error->message.empty()
                             ? delete_result.error->message
                             : "Failed to delete memory.";
        return false;
    }

    if (const auto list_entry = memories_by_project_.find(project_id);
        list_entry != memories_by_project_.end()) {
        auto& project_memories = list_entry->second;
        project_memories.erase(
            std::remove_if(
                project_memories.begin(),
                project_memories.end(),
                [memory_id](const Memory& candidate) { return candidate.id == memory_id; }),
            project_memories.end());
    }
    status_message_ = "Memory deleted.";
    error_message_.reset();
    return true;
}

void InstructionsController::launch_background_task(
    std::function<void(std::shared_ptr<InstructionsController>)> task) {
    std::shared_ptr<InstructionsController> self_handle = weak_from_this().lock();
    if (!self_handle) {
        return;
    }
    active_jobs_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([controller = std::move(self_handle), task = std::move(task)]() mutable {
        task(controller);
        controller->state_version_.fetch_add(1, std::memory_order_acq_rel);
        controller->active_jobs_.fetch_sub(1, std::memory_order_acq_rel);
    }).detach();
}

void InstructionsController::load_prompt_sections_async() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        attempted_prompt_sections_ = true;
    }
    launch_background_task([](std::shared_ptr<InstructionsController> controller) {
        controller->load_prompt_sections();
    });
}

void InstructionsController::refresh_memories_async(std::string project_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        attempted_memories_[project_id] = true;
    }
    launch_background_task(
        [project_id = std::move(project_id)](std::shared_ptr<InstructionsController> controller) {
            controller->refresh_memories(project_id);
        });
}

void InstructionsController::save_instructions_async(
    Project project, std::function<void(const ApiResult<Project>&)> on_complete) {
    launch_background_task(
        [project = std::move(project), on_complete = std::move(on_complete)](
            std::shared_ptr<InstructionsController> controller) {
            const auto save_result = controller->save_instructions(project);
            if (on_complete) {
                on_complete(save_result);
            }
        });
}

void InstructionsController::create_memory_async(std::string project_id) {
    launch_background_task(
        [project_id = std::move(project_id)](std::shared_ptr<InstructionsController> controller) {
            (void)controller->create_memory(project_id);
        });
}

void InstructionsController::update_memory_async(
    std::string project_id,
    std::int64_t memory_id,
    std::string topic,
    std::string content) {
    launch_background_task([project_id = std::move(project_id),
                            memory_id,
                            topic = std::move(topic),
                            content = std::move(content)](
                               std::shared_ptr<InstructionsController> controller) mutable {
        (void)controller->update_memory(
            project_id, memory_id, std::move(topic), std::move(content));
    });
}

void InstructionsController::toggle_memory_hidden_async(
    std::string project_id, std::int64_t memory_id) {
    launch_background_task([project_id = std::move(project_id), memory_id](
                               std::shared_ptr<InstructionsController> controller) {
        (void)controller->toggle_memory_hidden(project_id, memory_id);
    });
}

void InstructionsController::delete_memory_async(
    std::string project_id, std::int64_t memory_id) {
    launch_background_task([project_id = std::move(project_id), memory_id](
                               std::shared_ptr<InstructionsController> controller) {
        (void)controller->delete_memory(project_id, memory_id);
    });
}

bool InstructionsController::has_loaded_memories(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = loaded_memories_.find(project_id);
    return entry != loaded_memories_.end() && entry->second;
}

bool InstructionsController::has_attempted_memories(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = attempted_memories_.find(project_id);
    return entry != attempted_memories_.end() && entry->second;
}

bool InstructionsController::has_loaded_prompt_sections() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return loaded_prompt_sections_;
}

bool InstructionsController::has_attempted_prompt_sections() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return attempted_prompt_sections_;
}

bool InstructionsController::has_active_jobs() const {
    return active_jobs_.load(std::memory_order_acquire) > 0;
}

std::uint64_t InstructionsController::state_version() const {
    return state_version_.load(std::memory_order_acquire);
}

}  // namespace cowriter
