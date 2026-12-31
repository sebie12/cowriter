#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

struct InstructionsLimits {
    std::size_t max_additional_instructions_length = 1000;
    std::size_t max_section_length = 8000;
    std::size_t max_topic_length = 100;
    std::size_t max_memory_length = 1000;
};

inline constexpr InstructionsLimits kInstructionsLimits{};

struct WritingOption {
    const char* value = "";
    const char* label = "";
    const char* hint = "";
};

struct WritingOptionCatalog {
    std::array<WritingOption, 5> tones = {{
        {"Academic", "Academic",
         "Sounds scholarly: careful claims, hedged where the evidence is."},
        {"Neutral", "Neutral", "Sounds impartial: no opinion, no emphasis."},
        {"Persuasive", "Persuasive",
         "Sounds convinced: argues for a position and wants the reader to agree."},
        {"Analytical", "Analytical",
         "Sounds probing: weighs causes, evidence and implications."},
        {"Conversational", "Conversational",
         "Sounds relaxed and direct, as if talking to the reader."},
    }};

    std::array<WritingOption, 5> writing_styles = {{
        {"Formal", "Formal", "Full sentences, no contractions or slang, precise terms."},
        {"Clear", "Clear", "Plain words and simple sentences, easy for anyone to follow."},
        {"Concise", "Concise", "As short as possible: every sentence earns its place."},
        {"Descriptive", "Descriptive",
         "Rich detail and examples that help the reader picture things."},
        {"Creative", "Creative", "Freer sentences, imagery and varied rhythm."},
    }};

    std::array<WritingOption, 4> academic_levels = {{
        {"Undergraduate", "Undergraduate", "Bachelor's coursework and final projects."},
        {"Masters", "Master's", "Master's coursework and dissertations."},
        {"Doctoral", "Doctoral", "PhD theses, papers and research proposals."},
        {"Other", "Other", "School, professional or personal writing: no level is set."},
    }};

    std::array<WritingOption, 3> languages = {{
        {"English", "English", "The chat and the proofreader write in English."},
        {"Portuguese", "Portuguese", "The chat and the proofreader write in Portuguese."},
        {"Spanish", "Spanish", "The chat and the proofreader write in Spanish."},
    }};

    std::array<WritingOption, 5> essay_types = {{
        {"Argumentative", "Argumentative", "Takes a position and defends it with evidence."},
        {"Expository", "Expository", "Explains a topic as it is, without taking sides."},
        {"Descriptive", "Descriptive", "Portrays a subject, place or process in detail."},
        {"Narrative", "Narrative", "Tells a story or an experience in order."},
        {"Analytical", "Analytical",
         "Breaks a text, idea or result into parts and examines them."},
    }};
};

inline constexpr WritingOptionCatalog kWritingOptionCatalog{};

ProjectSettings default_project_settings();
std::string_view prompt_tool_phrase(std::string_view tool_name);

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
    std::uint64_t draft_revision = 0;
    std::uint64_t memory_form_revision = 0;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class InstructionsController : public std::enable_shared_from_this<InstructionsController> {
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
    void reset_prompt_override(const Project& project, const std::string& section_key);
    void discard_draft(const std::string& project_id);

    // Memory form inputs
    void set_new_memory_topic(std::string topic);
    void set_new_memory_content(std::string content);
    void clear_feedback();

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
    bool update_memory(
        const std::string& project_id,
        std::int64_t memory_id,
        std::string topic,
        std::string content);
    bool toggle_memory_hidden(const std::string& project_id, std::int64_t memory_id);
    bool delete_memory(const std::string& project_id, std::int64_t memory_id);

    // Asynchronous backend operations for UI views (encapsulates worker threads)
    void load_prompt_sections_async();
    void refresh_memories_async(std::string project_id);
    void save_instructions_async(
        Project project, std::function<void(const ApiResult<Project>&)> on_complete = nullptr);
    void create_memory_async(std::string project_id);
    void update_memory_async(
        std::string project_id,
        std::int64_t memory_id,
        std::string topic,
        std::string content);
    void toggle_memory_hidden_async(std::string project_id, std::int64_t memory_id);
    void delete_memory_async(std::string project_id, std::int64_t memory_id);

    bool has_loaded_memories(const std::string& project_id) const;
    bool has_attempted_memories(const std::string& project_id) const;
    bool has_loaded_prompt_sections() const;
    bool has_attempted_prompt_sections() const;
    bool has_active_jobs() const;
    std::uint64_t state_version() const;

private:
    InstructionsDraft& ensure_draft_locked(const Project& project);
    ProjectSettings effective_settings_locked(const Project& project) const;
    std::map<std::string, std::string> effective_overrides_locked(const Project& project) const;
    std::map<std::string, std::string> normalize_overrides_locked(
        const std::map<std::string, std::string>& raw_overrides) const;
    bool has_unsaved_changes_locked(const Project& project) const;
    std::optional<std::string> validate_draft_locked(const Project& project) const;
    void launch_background_task(std::function<void(std::shared_ptr<InstructionsController>)> task);

    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::map<std::string, InstructionsDraft> drafts_by_project_;
    std::map<std::string, std::vector<Memory>> memories_by_project_;
    std::map<std::string, bool> loaded_memories_;
    std::map<std::string, bool> attempted_memories_;
    std::vector<PromptSection> prompt_sections_;
    bool loaded_prompt_sections_ = false;
    bool attempted_prompt_sections_ = false;
    std::string new_memory_topic_;
    std::string new_memory_content_;
    bool saving_ = false;
    bool loading_ = false;
    std::uint64_t draft_revision_ = 0;
    std::uint64_t memory_form_revision_ = 0;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
    std::atomic<int> active_jobs_{0};
    std::atomic<std::uint64_t> state_version_{0};
};

}  // namespace cowriter
