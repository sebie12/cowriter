#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

struct ProjectModalLimits {
    std::size_t max_title_length = 200;
    std::size_t max_brief_length = 1000;
    std::size_t max_additional_instructions_length = 1000;
    double character_count_threshold = 0.8;
};

inline constexpr ProjectModalLimits kProjectModalLimits{};

struct WritingSettingChoice {
    const char* value = "";
    const char* label = "";
    const char* hint = "";
};

inline constexpr std::array<WritingSettingChoice, 5> kToneChoices{{
    {"Academic", "Academic", "Sounds scholarly: careful claims, hedged where the evidence is."},
    {"Neutral", "Neutral", "Sounds impartial: no opinion, no emphasis."},
    {"Persuasive", "Persuasive", "Sounds convinced: argues for a position and wants the reader to agree."},
    {"Analytical", "Analytical", "Sounds probing: weighs causes, evidence and implications."},
    {"Conversational", "Conversational", "Sounds relaxed and direct, as if talking to the reader."},
}};

inline constexpr std::array<WritingSettingChoice, 5> kWritingStyleChoices{{
    {"Formal", "Formal", "Full sentences, no contractions or slang, precise terms."},
    {"Clear", "Clear", "Plain words and simple sentences, easy for anyone to follow."},
    {"Concise", "Concise", "As short as possible: every sentence earns its place."},
    {"Descriptive", "Descriptive", "Rich detail and examples that help the reader picture things."},
    {"Creative", "Creative", "Freer sentences, imagery and varied rhythm."},
}};

inline constexpr std::array<WritingSettingChoice, 4> kAcademicLevelChoices{{
    {"Undergraduate", "Undergraduate", "Bachelor's coursework and final projects."},
    {"Masters", "Master's", "Master's coursework and dissertations."},
    {"Doctoral", "Doctoral", "PhD theses, papers and research proposals."},
    {"Other", "Other", "School, professional or personal writing: no level is set."},
}};

inline constexpr std::array<WritingSettingChoice, 3> kLanguageChoices{{
    {"English", "English", "The chat and the proofreader write in English."},
    {"Portuguese", "Portuguese", "The chat and the proofreader write in Portuguese."},
    {"Spanish", "Spanish", "The chat and the proofreader write in Spanish."},
}};

inline constexpr std::array<WritingSettingChoice, 5> kEssayTypeChoices{{
    {"Argumentative", "Argumentative", "Takes a position and defends it with evidence."},
    {"Expository", "Expository", "Explains a topic as it is, without taking sides."},
    {"Descriptive", "Descriptive", "Portrays a subject, place or process in detail."},
    {"Narrative", "Narrative", "Tells a story or an experience in order."},
    {"Analytical", "Analytical", "Breaks a text, idea or result into parts and examines them."},
}};

struct CharacterCountDisplay {
    std::string label;
    bool over_limit = false;
};

ProjectSettings default_project_settings();
std::size_t utf8_codepoint_count(std::string_view text);
std::string truncate_utf8_codepoints(std::string_view text, std::size_t max_codepoints);
std::optional<CharacterCountDisplay> format_character_count(
    std::string_view text, std::size_t max_length);

struct ProjectModalSnapshot {
    bool is_open = false;
    std::string title;
    std::string folder_path;
    std::string brief;
    ProjectSettings settings;
    bool suggesting = false;
    bool submitting = false;
    bool title_invalid = false;
    std::optional<std::string> note_message;
    std::optional<std::string> error_message;
    std::uint64_t form_revision = 0;
    std::uint64_t title_revision = 0;
};

class ProjectModalController : public std::enable_shared_from_this<ProjectModalController> {
public:
    explicit ProjectModalController(std::shared_ptr<IApiClient> api_client);

    ProjectModalSnapshot snapshot() const;
    bool is_open() const;

    void open();
    void close();
    void reset_form();

    void set_title(std::string title);
    void set_folder_path(std::string folder_path);
    void set_brief(std::string brief);
    void set_tone(std::string tone);
    void set_writing_style(std::string writing_style);
    void set_academic_level(std::string academic_level);
    void set_language(std::string language);
    void set_essay_type(std::string essay_type);
    void set_additional_instructions(std::string additional_instructions);

    std::optional<std::string> validate_for_submit() const;

    // Synchronous backend operations (call from worker threads or unit tests)
    bool fill_with_ai(
        std::int64_t connection_id, const std::string& provider, const std::string& model);
    ApiResult<Project> submit_project();

    // Asynchronous launchers owned by the controller so views never spawn threads directly
    void start_fill_with_ai(
        std::int64_t connection_id,
        std::string provider,
        std::string model,
        std::function<void(bool)> on_complete = {});
    void start_submit_project(std::function<void(ApiResult<Project>)> on_complete = {});

private:
    void reset_form_locked();
    std::optional<std::string> validate_for_submit_locked() const;

    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    bool is_open_ = false;
    std::string title_;
    std::string folder_path_;
    std::string brief_;
    ProjectSettings settings_;
    bool suggesting_ = false;
    bool submitting_ = false;
    mutable bool title_invalid_ = false;
    std::optional<std::string> note_message_;
    std::optional<std::string> error_message_;
    std::uint64_t form_revision_ = 0;
    std::uint64_t title_revision_ = 0;
    std::uint64_t session_token_ = 0;
};

}  // namespace cowriter
