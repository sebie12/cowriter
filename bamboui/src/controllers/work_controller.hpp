#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

struct WorkDraftSnapshot {
    std::string project_id;
    std::string plain_text;
    bool dirty = false;
    bool saving = false;
    bool reviewing = false;
    bool can_undo = false;
    bool can_redo = false;
    std::size_t word_count = 0;
    std::vector<ProofreadIssue> issues;
    std::optional<ProofreadTopic> topic;
    std::optional<std::string> selected_issue_id;
    std::optional<std::string> last_saved_at;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class WorkController {
public:
    explicit WorkController(std::shared_ptr<IApiClient> api_client);

    // ProseMirror JSON <-> plain text conversion helpers (unit-tested)
    static std::string extract_plain_text(const std::optional<nlohmann::json>& prosemirror_doc);
    static nlohmann::json build_prosemirror_doc(const std::string& plain_text);
    static std::size_t count_words(const std::string& plain_text);

    WorkDraftSnapshot snapshot(const Project& project) const;

    void load_project_draft_if_needed(const Project& project);
    void set_draft_text(const Project& project, std::string new_text);
    bool undo(const std::string& project_id);
    bool redo(const std::string& project_id);
    void select_issue(const std::string& project_id, std::optional<std::string> issue_id);
    bool apply_issue_suggestion(const Project& project, const std::string& issue_id);
    void dismiss_issue(const std::string& project_id, const std::string& issue_id);

    // Backend operations (synchronous; call from worker threads or tests)
    bool save_draft(const Project& project);
    bool run_proofread(
        const Project& project,
        std::int64_t connection_id,
        const std::string& provider,
        const std::string& model);

private:
    struct ProjectDraftState {
        bool initialized = false;
        std::string text;
        std::vector<std::string> undo_stack;
        std::vector<std::string> redo_stack;
        bool dirty = false;
        std::vector<ProofreadIssue> issues;
        std::optional<ProofreadTopic> topic;
        std::optional<std::string> selected_issue_id;
        std::optional<std::string> last_saved_at;
    };

    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::map<std::string, ProjectDraftState> drafts_by_project_;
    bool saving_ = false;
    bool reviewing_ = false;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
};

}  // namespace cowriter
