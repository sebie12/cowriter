#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

enum class DraftInlineFormat {
    Bold,
    Italic,
    Strike,
};

enum class DraftLineFormat {
    Heading1,
    Heading2,
    Heading3,
    BulletList,
    OrderedList,
    Blockquote,
};

struct WorkDraftConfig {
    const char* block_separator = "\n\n";
    std::size_t max_undo_history = 100;
    std::int64_t autosave_delay_ms = 800;
};

inline constexpr WorkDraftConfig kWorkDraftConfig{};

struct WorkDraftSnapshot {
    std::string project_id;
    std::string plain_text;
    std::uint64_t editor_revision = 0;
    bool dirty = false;
    bool autosave_pending = false;
    std::int64_t autosave_remaining_ms = 0;
    bool saving = false;
    bool reviewing = false;
    bool has_reviewed = false;
    bool can_undo = false;
    bool can_redo = false;
    std::size_t word_count = 0;
    std::vector<ProofreadIssue> issues;
    std::optional<ProofreadTopic> topic;
    std::optional<std::string> essay_file;
    bool essay_truncated = false;
    std::optional<IssueType> issue_filter;
    std::optional<std::string> selected_issue_id;
    std::optional<std::string> last_saved_at;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class WorkController {
public:
    using SaveDraftCallback = std::function<void(
        bool saved,
        const nlohmann::json& saved_prosemirror_document,
        const std::string& updated_at)>;
    using ProofreadCallback = std::function<void(bool succeeded)>;

    explicit WorkController(std::shared_ptr<IApiClient> api_client);
    ~WorkController();

    WorkController(const WorkController&) = delete;
    WorkController& operator=(const WorkController&) = delete;
    WorkController(WorkController&&) = delete;
    WorkController& operator=(WorkController&&) = delete;

    // ProseMirror JSON <-> plain text conversion helpers (unit-tested)
    static std::string extract_plain_text(const std::optional<nlohmann::json>& prosemirror_doc);
    static nlohmann::json build_prosemirror_doc(const std::string& plain_text);
    static std::size_t count_words(const std::string& plain_text);
    static std::string build_export_filename(const Project& project);
    static std::int64_t current_monotonic_ms();

    // Rich formatting pure helpers (unit-tested)
    static std::string wrap_inline_format(
        const std::string& draft_text,
        std::size_t selection_start,
        std::size_t selection_end,
        DraftInlineFormat format);
    static std::string toggle_line_prefix_in_text(
        const std::string& draft_text,
        std::size_t selection_start,
        std::size_t selection_end,
        DraftLineFormat format);

    WorkDraftSnapshot snapshot(const Project& project) const;

    void load_project_draft_if_needed(const Project& project);
    void set_draft_text(const Project& project, std::string new_text);
    void set_draft_text_at(const Project& project, std::string new_text, std::int64_t now_ms);
    bool insert_or_wrap_format(
        const Project& project,
        DraftInlineFormat format,
        std::optional<std::size_t> selection_start = std::nullopt,
        std::optional<std::size_t> selection_end = std::nullopt);
    bool toggle_line_prefix(
        const Project& project,
        DraftLineFormat format,
        std::optional<std::size_t> selection_start = std::nullopt,
        std::optional<std::size_t> selection_end = std::nullopt);
    bool undo(const std::string& project_id);
    bool redo(const std::string& project_id);
    void select_issue(const std::string& project_id, std::optional<std::string> issue_id);
    void set_issue_filter(const std::string& project_id, std::optional<IssueType> issue_filter);
    bool apply_issue_suggestion(const Project& project, const std::string& issue_id);
    void dismiss_issue(const std::string& project_id, const std::string& issue_id);
    void clear_messages();

    // Auto-save debounce helpers (800 ms inactivity delay by default)
    bool has_pending_autosave(const std::string& project_id) const;
    bool tick_autosave(const Project& project, std::int64_t now_ms = current_monotonic_ms());
    bool tick_autosave_async(
        const Project& project,
        std::int64_t now_ms = current_monotonic_ms(),
        SaveDraftCallback on_complete = {});
    bool flush_autosave(const Project& project);

    // Lightweight plain-text export to project folder, Downloads, or explicit directory
    bool export_plain_text(
        const Project& project,
        const std::optional<std::string>& explicit_directory = std::nullopt);

    // Backend operations (synchronous; call from worker threads or tests)
    bool save_draft(const Project& project);
    bool run_proofread(
        const Project& project,
        std::int64_t connection_id,
        const std::string& provider,
        const std::string& model);

    // Asynchronous wrappers owning their worker thread lifecycle for UI views
    void save_draft_async(const Project& project, SaveDraftCallback on_complete = {});
    void run_proofread_async(
        const Project& project,
        std::int64_t connection_id,
        std::string provider,
        std::string model,
        ProofreadCallback on_complete = {});

private:
    struct ProjectDraftState {
        bool initialized = false;
        std::string text;
        std::uint64_t editor_revision = 0;
        std::vector<std::string> undo_stack;
        std::vector<std::string> redo_stack;
        bool dirty = false;
        bool autosave_pending = false;
        std::int64_t last_edit_ms = 0;
        bool has_reviewed = false;
        std::vector<ProofreadIssue> issues;
        std::optional<ProofreadTopic> topic;
        std::optional<std::string> essay_file;
        bool essay_truncated = false;
        std::optional<IssueType> issue_filter;
        std::optional<std::string> selected_issue_id;
        std::optional<std::string> last_saved_at;
    };

    ProjectDraftState& ensure_initialized_locked(const Project& project);
    bool save_draft_impl(
        const Project& project,
        bool already_marked_saving,
        nlohmann::json* saved_document_out,
        std::string* updated_at_out);
    bool run_proofread_impl(
        const Project& project,
        std::int64_t connection_id,
        const std::string& provider,
        const std::string& model,
        bool already_marked_reviewing);

    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::map<std::string, ProjectDraftState> drafts_by_project_;
    bool saving_ = false;
    bool reviewing_ = false;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
    std::mutex worker_lifecycle_mutex_;
    std::thread save_worker_;
    std::thread proofread_worker_;
};

}  // namespace cowriter
