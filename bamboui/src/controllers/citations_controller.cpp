#include "controllers/citations_controller.hpp"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

#include "core/sources.hpp"

namespace cowriter {

namespace {

std::string trim_whitespace(std::string_view text) {
    std::size_t start_offset = 0;
    while (start_offset < text.size() &&
           std::isspace(static_cast<unsigned char>(text[start_offset])) != 0) {
        ++start_offset;
    }
    std::size_t end_offset = text.size();
    while (end_offset > start_offset &&
           std::isspace(static_cast<unsigned char>(text[end_offset - 1])) != 0) {
        --end_offset;
    }
    return std::string(text.substr(start_offset, end_offset - start_offset));
}

std::string resolve_error_message(
    const std::optional<ApiError>& api_error, const char* fallback_message) {
    if (api_error.has_value() && !api_error->message.empty()) {
        return api_error->message;
    }
    return std::string(fallback_message);
}

std::string resolve_source_label(
    std::int64_t document_id,
    const std::unordered_map<std::int64_t, const ProjectDocument*>& documents_by_id) {
    const auto document_entry = documents_by_id.find(document_id);
    if (document_entry != documents_by_id.end() && document_entry->second != nullptr) {
        const std::string heading = sources::document_heading(*document_entry->second);
        if (!heading.empty()) {
            return heading;
        }
    }
    return "Source #" + std::to_string(document_id);
}

void upsert_citation(std::vector<Citation>& citations, Citation saved_citation) {
    const auto existing_entry = std::find_if(
        citations.begin(),
        citations.end(),
        [&saved_citation](const Citation& candidate) {
            return candidate.id == saved_citation.id;
        });
    if (existing_entry != citations.end()) {
        *existing_entry = std::move(saved_citation);
    } else {
        citations.push_back(std::move(saved_citation));
    }
    std::stable_sort(
        citations.begin(),
        citations.end(),
        [](const Citation& left_citation, const Citation& right_citation) {
            if (left_citation.number != right_citation.number) {
                return left_citation.number < right_citation.number;
            }
            return left_citation.id < right_citation.id;
        });
}

std::string format_import_status_message(const CitationImportResult& import_result) {
    const std::string essay_label =
        import_result.essay_file.empty() ? "essay" : import_result.essay_file;
    const std::size_t imported_count = import_result.imported;
    const std::size_t already_count = import_result.already_imported;
    const std::size_t unmatched_count = import_result.unmatched.size();

    if (imported_count == 0 && already_count == 0 && unmatched_count == 0) {
        return "No citations found in " + essay_label + ".";
    }
    if (imported_count == 0 && unmatched_count == 0) {
        if (already_count == 1) {
            return "1 citation from " + essay_label + " is already imported.";
        }
        return "All " + std::to_string(already_count) + " citations from " + essay_label +
               " are already imported.";
    }

    std::string summary = "Imported " + std::to_string(imported_count) +
                          (imported_count == 1 ? " citation" : " citations") + " from " +
                          essay_label;
    if (already_count > 0) {
        summary += ", " + std::to_string(already_count) + " already imported";
    }
    if (unmatched_count > 0) {
        summary += ", " + std::to_string(unmatched_count) + " unmatched";
    }
    summary += ".";
    return summary;
}

std::string format_corroboration_status_message(const CorroborationResult& corroboration_result) {
    std::size_t supported_count = 0;
    std::size_t contradicted_count = 0;
    for (const auto& finding : corroboration_result.issues) {
        if (!finding.source.has_value()) {
            continue;
        }
        if (finding.source->verdict == Verdict::Supports) {
            ++supported_count;
        } else {
            ++contradicted_count;
        }
    }

    const std::size_t claims_checked = corroboration_result.claims_checked;
    if (corroboration_result.issues.empty()) {
        if (claims_checked > 0) {
            return "Checked " + std::to_string(claims_checked) +
                   (claims_checked == 1 ? " claim" : " claims") +
                   "; no source matches found.";
        }
        if (corroboration_result.note.has_value() && !corroboration_result.note->empty()) {
            return *corroboration_result.note;
        }
        return "Source check completed with no findings.";
    }

    return "Checked " + std::to_string(claims_checked) +
           (claims_checked == 1 ? " claim" : " claims") + ": " +
           std::to_string(supported_count) + " supported, " +
           std::to_string(contradicted_count) + " contradicted.";
}

}  // namespace

CitationsController::CitationsController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

std::vector<CitationSourceGroup> CitationsController::group_citations_by_source(
    const std::vector<Citation>& citations, const std::vector<ProjectDocument>& documents) {
    std::unordered_map<std::int64_t, const ProjectDocument*> documents_by_id;
    documents_by_id.reserve(documents.size());
    for (const auto& document : documents) {
        documents_by_id.emplace(document.id, &document);
    }

    std::vector<CitationSourceGroup> grouped_sources;
    std::unordered_map<std::int64_t, std::size_t> group_index_by_document_id;

    for (const auto& citation : citations) {
        const auto group_entry = group_index_by_document_id.find(citation.document_id);
        if (group_entry != group_index_by_document_id.end()) {
            grouped_sources[group_entry->second].citations.push_back(citation);
        } else {
            CitationSourceGroup source_group;
            source_group.document_id = citation.document_id;
            source_group.number = citation.number;
            source_group.source_label =
                resolve_source_label(citation.document_id, documents_by_id);
            source_group.citations.push_back(citation);
            group_index_by_document_id.emplace(citation.document_id, grouped_sources.size());
            grouped_sources.push_back(std::move(source_group));
        }
    }

    std::stable_sort(
        grouped_sources.begin(),
        grouped_sources.end(),
        [](const CitationSourceGroup& left_group, const CitationSourceGroup& right_group) {
            return left_group.number < right_group.number;
        });

    return grouped_sources;
}

CitationsSnapshot CitationsController::snapshot(
    const std::string& project_id, const std::vector<ProjectDocument>& documents) const {
    std::lock_guard<std::mutex> lock(mutex_);
    CitationsSnapshot view_snapshot;
    view_snapshot.project_id = project_id;

    const auto citations_entry = citations_by_project_.find(project_id);
    if (citations_entry != citations_by_project_.end()) {
        view_snapshot.citations = citations_entry->second;
        view_snapshot.source_groups = group_citations_by_source(citations_entry->second, documents);
    }

    const auto import_entry = last_import_by_project_.find(project_id);
    if (import_entry != last_import_by_project_.end()) {
        view_snapshot.last_import = import_entry->second;
    }

    const auto corroboration_entry = last_corroboration_by_project_.find(project_id);
    if (corroboration_entry != last_corroboration_by_project_.end()) {
        view_snapshot.last_corroboration = corroboration_entry->second;
    }

    const auto saved_findings_entry = saved_finding_ids_by_project_.find(project_id);
    if (saved_findings_entry != saved_finding_ids_by_project_.end()) {
        view_snapshot.saved_finding_ids = saved_findings_entry->second;
    }

    view_snapshot.loading = loading_;
    view_snapshot.importing = importing_;
    view_snapshot.checking_sources = checking_sources_;
    view_snapshot.creating = creating_;
    view_snapshot.deleting_citation_ids = deleting_citation_ids_;
    view_snapshot.saving_finding_ids = saving_finding_ids_;
    view_snapshot.status_message = status_message_;
    view_snapshot.error_message = error_message_;
    return view_snapshot;
}

void CitationsController::refresh_citations(const std::string& project_id) {
    if (project_id.empty()) {
        return;
    }

    std::shared_ptr<IApiClient> client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!api_client_) {
            error_message_ = "API client is not configured.";
            return;
        }
        client = api_client_;
        loading_ = true;
        error_message_.reset();
    }
    bump_revision();

    const auto citations_result = client->list_citations(project_id);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        loading_ = false;
        if (citations_result.ok()) {
            citations_by_project_[project_id] = *citations_result.value;
            loaded_projects_[project_id] = true;
            error_message_.reset();
        } else {
            error_message_ =
                resolve_error_message(citations_result.error, "Could not load citations.");
        }
    }
    bump_revision();
}

bool CitationsController::create_citation(
    const std::string& project_id, const NewCitationInput& input) {
    const std::string trimmed_claim = trim_whitespace(input.claim);
    if (project_id.empty() || input.document_id <= 0 || trimmed_claim.empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_message_.reset();
            error_message_ = "A source document and claim are required to save a citation.";
        }
        bump_revision();
        return false;
    }

    NewCitationInput sanitized_input = input;
    sanitized_input.claim = trimmed_claim;

    std::shared_ptr<IApiClient> client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!api_client_) {
            status_message_.reset();
            error_message_ = "API client is not configured.";
            return false;
        }
        client = api_client_;
        creating_ = true;
        status_message_.reset();
        error_message_.reset();
    }
    bump_revision();

    const auto create_result = client->create_citation(project_id, sanitized_input);

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        creating_ = false;
        if (create_result.ok()) {
            const Citation saved_citation = *create_result.value;
            upsert_citation(citations_by_project_[project_id], saved_citation);
            loaded_projects_[project_id] = true;
            error_message_.reset();
            status_message_ = saved_citation.number > 0
                                  ? ("Saved citation [" + std::to_string(saved_citation.number) + "].")
                                  : std::string("Saved citation.");
            succeeded = true;
        } else {
            status_message_.reset();
            error_message_ =
                resolve_error_message(create_result.error, "Could not save citation.");
        }
    }
    bump_revision();
    return succeeded;
}

bool CitationsController::delete_citation(
    const std::string& project_id, std::int64_t citation_id) {
    if (project_id.empty() || citation_id <= 0) {
        return false;
    }

    std::shared_ptr<IApiClient> client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!api_client_) {
            status_message_.reset();
            error_message_ = "API client is not configured.";
            return false;
        }
        client = api_client_;
        deleting_citation_ids_.insert(citation_id);
        status_message_.reset();
        error_message_.reset();
    }
    bump_revision();

    const auto delete_result = client->delete_citation(project_id, citation_id);

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        deleting_citation_ids_.erase(citation_id);
        if (delete_result.ok()) {
            auto& project_citations = citations_by_project_[project_id];
            project_citations.erase(
                std::remove_if(
                    project_citations.begin(),
                    project_citations.end(),
                    [citation_id](const Citation& citation) { return citation.id == citation_id; }),
                project_citations.end());
            error_message_.reset();
            status_message_ = "Citation removed.";
            succeeded = true;
        } else {
            status_message_.reset();
            error_message_ =
                resolve_error_message(delete_result.error, "Could not remove the citation.");
        }
    }
    bump_revision();
    return succeeded;
}

bool CitationsController::import_from_essay(const std::string& project_id) {
    if (project_id.empty()) {
        return false;
    }

    std::shared_ptr<IApiClient> client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!api_client_) {
            status_message_.reset();
            error_message_ = "API client is not configured.";
            return false;
        }
        if (importing_) {
            return false;
        }
        client = api_client_;
        importing_ = true;
        status_message_.reset();
        error_message_.reset();
    }
    bump_revision();

    const auto import_result = client->import_essay_citations(project_id);
    if (!import_result.ok()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            importing_ = false;
            status_message_.reset();
            error_message_ = resolve_error_message(
                import_result.error, "Could not import the essay's citations.");
        }
        bump_revision();
        return false;
    }

    const CitationImportResult imported_summary = *import_result.value;
    const std::string import_status = format_import_status_message(imported_summary);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_import_by_project_[project_id] = imported_summary;
        status_message_ = import_status;
        error_message_.reset();
    }
    bump_revision();

    const auto refreshed_citations = client->list_citations(project_id);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        importing_ = false;
        if (refreshed_citations.ok()) {
            citations_by_project_[project_id] = *refreshed_citations.value;
            loaded_projects_[project_id] = true;
            error_message_.reset();
        } else {
            error_message_ = resolve_error_message(
                refreshed_citations.error, "Imported essay citations, but could not refresh list.");
        }
    }
    bump_revision();
    return true;
}

bool CitationsController::corroborate_draft(const ProofreadRequest& request) {
    if (request.project_id.empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_message_.reset();
            error_message_ = "Select a project before checking sources.";
        }
        bump_revision();
        return false;
    }

    if (trim_whitespace(request.model).empty() || trim_whitespace(request.provider).empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_message_.reset();
            error_message_ = "Select a connected provider and model before checking sources.";
        }
        bump_revision();
        return false;
    }

    if (trim_whitespace(request.text).empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_message_.reset();
            error_message_ = "Write draft text in the Work tab before checking sources.";
        }
        bump_revision();
        return false;
    }

    std::shared_ptr<IApiClient> client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!api_client_) {
            status_message_.reset();
            error_message_ = "API client is not configured.";
            return false;
        }
        if (checking_sources_) {
            return false;
        }
        client = api_client_;
        checking_sources_ = true;
        status_message_.reset();
        error_message_.reset();
    }
    bump_revision();

    const auto corroboration_result = client->corroborate_draft(request);

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        checking_sources_ = false;
        if (corroboration_result.ok()) {
            const CorroborationResult result_value = *corroboration_result.value;
            last_corroboration_by_project_[request.project_id] = result_value;
            saved_finding_ids_by_project_[request.project_id].clear();
            error_message_.reset();
            status_message_ = format_corroboration_status_message(result_value);
            succeeded = true;
        } else {
            status_message_.reset();
            error_message_ = resolve_error_message(
                corroboration_result.error, "Could not check sources against the draft.");
        }
    }
    bump_revision();
    return succeeded;
}

void CitationsController::ensure_loaded_async(const std::string& project_id) {
    if (project_id.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto loaded_entry = loaded_projects_.find(project_id);
        if ((loaded_entry != loaded_projects_.end() && loaded_entry->second) ||
            !initial_load_started_.insert(project_id).second) {
            return;
        }
    }
    refresh_async(project_id);
}

void CitationsController::refresh_async(const std::string& project_id) {
    if (project_id.empty()) {
        return;
    }
    auto self = weak_from_this().lock();
    if (!self) {
        refresh_citations(project_id);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_refresh_projects_.insert(project_id).second) {
            return;
        }
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), project_id]() {
        self->refresh_citations(project_id);
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->active_refresh_projects_.erase(project_id);
        }
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void CitationsController::create_async(
    const std::string& project_id,
    NewCitationInput input,
    std::optional<std::string> finding_id) {
    if (project_id.empty()) {
        return;
    }
    auto self = weak_from_this().lock();
    if (!self) {
        const bool saved = create_citation(project_id, input);
        if (saved && finding_id.has_value() && !finding_id->empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            saved_finding_ids_by_project_[project_id].insert(*finding_id);
        }
        return;
    }

    if (finding_id.has_value() && !finding_id->empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto saved_entry = saved_finding_ids_by_project_.find(project_id);
        if (saved_entry != saved_finding_ids_by_project_.end() &&
            saved_entry->second.count(*finding_id) > 0) {
            return;
        }
        if (!saving_finding_ids_.insert(*finding_id).second) {
            return;
        }
    }
    bump_revision();

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self),
                 project_id,
                 citation_input = std::move(input),
                 tracked_finding_id = std::move(finding_id)]() {
        const bool saved = self->create_citation(project_id, citation_input);
        if (tracked_finding_id.has_value() && !tracked_finding_id->empty()) {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->saving_finding_ids_.erase(*tracked_finding_id);
            if (saved) {
                self->saved_finding_ids_by_project_[project_id].insert(*tracked_finding_id);
            }
        }
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void CitationsController::delete_async(const std::string& project_id, std::int64_t citation_id) {
    if (project_id.empty() || citation_id <= 0) {
        return;
    }
    auto self = weak_from_this().lock();
    if (!self) {
        (void)delete_citation(project_id, citation_id);
        return;
    }
    const std::pair<std::string, std::int64_t> request_key{project_id, citation_id};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_delete_requests_.insert(request_key).second) {
            return;
        }
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), project_id, citation_id, request_key]() {
        (void)self->delete_citation(project_id, citation_id);
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->active_delete_requests_.erase(request_key);
        }
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void CitationsController::import_from_essay_async(const std::string& project_id) {
    if (project_id.empty()) {
        return;
    }
    auto self = weak_from_this().lock();
    if (!self) {
        (void)import_from_essay(project_id);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (importing_) {
            return;
        }
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), project_id]() {
        (void)self->import_from_essay(project_id);
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void CitationsController::corroborate_async(ProofreadRequest request) {
    auto self = weak_from_this().lock();
    if (!self) {
        (void)corroborate_draft(request);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (checking_sources_) {
            return;
        }
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), corroboration_request = std::move(request)]() {
        (void)self->corroborate_draft(corroboration_request);
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void CitationsController::dismiss_last_import(const std::string& project_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_import_by_project_.erase(project_id);
    }
    bump_revision();
}

void CitationsController::dismiss_last_corroboration(const std::string& project_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_corroboration_by_project_.erase(project_id);
        saved_finding_ids_by_project_.erase(project_id);
    }
    bump_revision();
}

void CitationsController::clear_notifications() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_message_.reset();
        error_message_.reset();
    }
    bump_revision();
}

void CitationsController::report_error(std::string message) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_message_.reset();
        error_message_ = std::move(message);
    }
    bump_revision();
}

bool CitationsController::has_loaded(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = loaded_projects_.find(project_id);
    return entry != loaded_projects_.end() && entry->second;
}

std::uint64_t CitationsController::revision() const {
    return revision_.load(std::memory_order_acquire);
}

bool CitationsController::has_inflight_work() const {
    return inflight_operations_.load(std::memory_order_acquire) > 0;
}

void CitationsController::bump_revision() {
    revision_.fetch_add(1, std::memory_order_release);
}

}  // namespace cowriter
