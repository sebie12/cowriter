#include "controllers/work_controller.hpp"

#include <utility>

namespace cowriter {

WorkController::WorkController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

std::string WorkController::extract_plain_text(const std::optional<nlohmann::json>&) { return {}; }

nlohmann::json WorkController::build_prosemirror_doc(const std::string&) {
    return nlohmann::json{{"type", "doc"}, {"content", nlohmann::json::array()}};
}

std::size_t WorkController::count_words(const std::string&) { return 0; }

WorkDraftSnapshot WorkController::snapshot(const Project& project) const {
    std::lock_guard<std::mutex> lock(mutex_);
    WorkDraftSnapshot view_snapshot;
    view_snapshot.project_id = project.id;
    const auto entry = drafts_by_project_.find(project.id);
    if (entry != drafts_by_project_.end() && entry->second.initialized) {
        view_snapshot.plain_text = entry->second.text;
        view_snapshot.dirty = entry->second.dirty;
        view_snapshot.can_undo = !entry->second.undo_stack.empty();
        view_snapshot.can_redo = !entry->second.redo_stack.empty();
        view_snapshot.word_count = count_words(entry->second.text);
        view_snapshot.issues = entry->second.issues;
        view_snapshot.topic = entry->second.topic;
        view_snapshot.selected_issue_id = entry->second.selected_issue_id;
        view_snapshot.last_saved_at = entry->second.last_saved_at;
    }
    view_snapshot.saving = saving_;
    view_snapshot.reviewing = reviewing_;
    view_snapshot.status_message = status_message_;
    view_snapshot.error_message = error_message_;
    return view_snapshot;
}

void WorkController::load_project_draft_if_needed(const Project&) {}
void WorkController::set_draft_text(const Project&, std::string) {}
bool WorkController::undo(const std::string&) { return false; }
bool WorkController::redo(const std::string&) { return false; }
void WorkController::select_issue(const std::string&, std::optional<std::string>) {}
bool WorkController::apply_issue_suggestion(const Project&, const std::string&) { return false; }
void WorkController::dismiss_issue(const std::string&, const std::string&) {}
bool WorkController::save_draft(const Project&) { return false; }
bool WorkController::run_proofread(
    const Project&, std::int64_t, const std::string&, const std::string&) {
    return false;
}

}  // namespace cowriter
