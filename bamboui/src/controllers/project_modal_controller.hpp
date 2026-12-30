#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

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
};

class ProjectModalController {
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

    // Backend operations (synchronous; call from worker threads or tests)
    bool fill_with_ai(
        std::int64_t connection_id, const std::string& provider, const std::string& model);
    ApiResult<Project> submit_project();

private:
    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    bool is_open_ = false;
    std::string title_;
    std::string folder_path_;
    std::string brief_;
    ProjectSettings settings_;
    bool suggesting_ = false;
    bool submitting_ = false;
    bool title_invalid_ = false;
    std::optional<std::string> note_message_;
    std::optional<std::string> error_message_;
};

}  // namespace cowriter
