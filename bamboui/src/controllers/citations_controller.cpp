#include "controllers/citations_controller.hpp"

#include <utility>

namespace cowriter {

CitationsController::CitationsController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

std::vector<CitationSourceGroup> CitationsController::group_citations_by_source(
    const std::vector<Citation>&, const std::vector<ProjectDocument>&) {
    return {};
}

CitationsSnapshot CitationsController::snapshot(
    const std::string& project_id, const std::vector<ProjectDocument>& documents) const {
    std::lock_guard<std::mutex> lock(mutex_);
    CitationsSnapshot view_snapshot;
    view_snapshot.project_id = project_id;
    const auto entry = citations_by_project_.find(project_id);
    if (entry != citations_by_project_.end()) {
        view_snapshot.citations = entry->second;
        view_snapshot.source_groups = group_citations_by_source(entry->second, documents);
    }
    view_snapshot.last_import = last_import_;
    view_snapshot.last_corroboration = last_corroboration_;
    view_snapshot.loading = loading_;
    view_snapshot.importing = importing_;
    view_snapshot.checking_sources = checking_sources_;
    view_snapshot.status_message = status_message_;
    view_snapshot.error_message = error_message_;
    return view_snapshot;
}

void CitationsController::refresh_citations(const std::string&) {}
bool CitationsController::create_citation(const std::string&, const NewCitationInput&) {
    return false;
}
bool CitationsController::delete_citation(const std::string&, std::int64_t) { return false; }
bool CitationsController::import_from_essay(const std::string&) { return false; }
bool CitationsController::corroborate_draft(const ProofreadRequest&) { return false; }

bool CitationsController::has_loaded(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = loaded_projects_.find(project_id);
    return entry != loaded_projects_.end() && entry->second;
}

}  // namespace cowriter
