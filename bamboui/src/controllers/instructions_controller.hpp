#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

struct InstructionsDraft {
    ProjectSettings settings;
    std::map<std::string, std::string> prompt_overrides;
    bool initialized = false;
};

struct InstructionsSnapshot {
    std::string project_id;
    ProjectSettings settings;
    std::map<std::string, std::string> prompt_overrides;
    std::vector<PromptSection> prompt_sections;
    std::vector<Memory> memories;
    std::string new_memory_topic;
    std::string new_memory_content;
    bool has_unsaved_changes = false;
    bool saving = false;
    bool loading = false;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class InstructionsController {
public:
    explicit InstructionsController(std::shared_ptr<IApiClient> api_client);

    InstructionsSnapshot snapshot(const Project& project) const;

    // Draft mutations (unsaved edits persist per project across tab switches)
    void initialize_draft_if_needed(const Project& project);
    void set_tone(const Project& project, std::string tone);
    void set_writing_style(const Project& project, std::string writing_style);
    void set_academic_level(const Project& project, std::string academic_level);
    void set_language(const Project& project, std::string language);
    void set_essay_type(const Project& project, std::string essay_type);
    void set_additional_instructions(const Project& project, std::string additional_instructions);
    void set_prompt_override(
        const Project& project, const std::string& section_key, std::string override_text);
    void discard_draft(const std::string& project_id);

    // Memory form inputs
    void set_new_memory_topic(std::string topic);
    void set_new_memory_content(std::string content);

    // Validation & diff helpers
    bool has_unsaved_changes(const Project& project) const;
    std::optional<std::string> validate_draft(const Project& project) const;
    std::vector<std::string> missing_prompt_tools(
        const PromptSection& section, const std::string& override_text) const;

    // Backend operations (synchronous; call from worker threads or tests)
    void load_prompt_sections();
    void refresh_memories(const std::string& project_id);
    ApiResult<Project> save_instructions(const Project& project);
    bool create_memory(const std::string& project_id);
    bool toggle_memory_hidden(const std::string& project_id, std::int64_t memory_id);
    bool delete_memory(const std::string& project_id, std::int64_t memory_id);

    bool has_loaded_memories(const std::string& project_id) const;
    bool has_loaded_prompt_sections() const;

private:
    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::map<std::string, InstructionsDraft> drafts_by_project_;
    std::map<std::string, std::vector<Memory>> memories_by_project_;
    std::map<std::string, bool> loaded_memories_;
    std::vector<PromptSection> prompt_sections_;
    bool loaded_prompt_sections_ = false;
    std::string new_memory_topic_;
    std::string new_memory_content_;
    bool saving_ = false;
    bool loading_ = false;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
};

}  // namespace cowriter
