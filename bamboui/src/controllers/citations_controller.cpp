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

constexpr std::uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

void hash_mix_bytes(std::uint64_t& hash_state, std::string_view bytes) {
    for (unsigned char byte : bytes) {
        hash_state ^= static_cast<std::uint64_t>(byte);
        hash_state *= kFnvPrime;
    }
    hash_state ^= 0xFFULL;
    hash_state *= kFnvPrime;
}

void hash_mix_int64(std::uint64_t& hash_state, std::int64_t value) {
    std::uint64_t unsigned_value = static_cast<std::uint64_t>(value);
    for (int byte_index = 0; byte_index < 8; ++byte_index) {
        hash_state ^= (unsigned_value & 0xFFULL);
        hash_state *= kFnvPrime;
        unsigned_value >>= 8;
    }
}

std::uint64_t compute_documents_fingerprint(const std::vector<ProjectDocument>& documents) {
    std::uint64_t hash_state = kFnvOffsetBasis;
    hash_mix_int64(hash_state, static_cast<std::int64_t>(documents.size()));
    for (const auto& document : documents) {
        hash_mix_int64(hash_state, document.id);
        hash_mix_bytes(hash_state, document.filename);
        if (document.title.has_value()) {
            hash_mix_bytes(hash_state, *document.title);
        }
        hash_mix_int64(hash_state, static_cast<std::int64_t>(document.authors.size()));
        for (const auto& author : document.authors) {
            hash_mix_bytes(hash_state, author);
        }
        if (document.year.has_value()) {
            hash_mix_int64(hash_state, *document.year);
        }
    }
    return hash_state;
}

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

std::string collapse_and_truncate_preview(std::string_view raw_text, std::size_t max_codepoints) {
    std::string single_line;
    single_line.reserve(raw_text.size());
    bool previous_was_whitespace = true;
    for (unsigned char byte : raw_text) {
        if (std::isspace(byte) != 0) {
            if (!previous_was_whitespace) {
                single_line.push_back(' ');
                previous_was_whitespace = true;
            }
        } else {
            single_line.push_back(static_cast<char>(byte));
            previous_was_whitespace = false;
        }
    }
    if (!single_line.empty() && single_line.back() == ' ') {
        single_line.pop_back();
    }

    std::size_t codepoint_count = 0;
    std::size_t cut_byte_offset = single_line.size();
    for (std::size_t byte_index = 0; byte_index < single_line.size();) {
        const unsigned char leading_byte = static_cast<unsigned char>(single_line[byte_index]);
        std::size_t sequence_length = 1;
        if ((leading_byte & 0x80u) == 0x00u) {
            sequence_length = 1;
        } else if ((leading_byte & 0xE0u) == 0xC0u) {
            sequence_length = 2;
        } else if ((leading_byte & 0xF0u) == 0xE0u) {
            sequence_length = 3;
        } else if ((leading_byte & 0xF8u) == 0xF0u) {
            sequence_length = 4;
        }
        ++codepoint_count;
        if (codepoint_count == max_codepoints &&
            byte_index + sequence_length < single_line.size()) {
            cut_byte_offset = byte_index;
            break;
        }
        byte_index = std::min(single_line.size(), byte_index + sequence_length);
    }

    if (cut_byte_offset < single_line.size()) {
        return single_line.substr(0, cut_byte_offset) + "...";
    }
    return single_line;
}

CitationDisplayPreview build_citation_preview(const Citation& citation) {
    CitationDisplayPreview preview;
    preview.claim_preview =
        collapse_and_truncate_preview(citation.claim, kCitationsPreviewConfig.max_claim_chars);
    if (citation.passage.has_value() && !citation.passage->empty()) {
        preview.passage_preview = collapse_and_truncate_preview(
            *citation.passage, kCitationsPreviewConfig.max_passage_chars);
    }
    return preview;
}

std::string resolve_error_message(
    const std::optional<ApiError>& api_error, const char* fallback_message) {
    if (api_error.has_value() && !api_error->message.empty()) {
        return api_error->message;
    }
    return std::string(fallback_message);
}

std::string resolve_source_label_from_documents(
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

std::string resolve_source_label_from_cache(
    std::int64_t document_id,
    const std::unordered_map<std::int64_t, std::string>& cached_labels,
    std::string_view fallback_filename = {}) {
    const auto label_entry = cached_labels.find(document_id);
    if (label_entry != cached_labels.end() && !label_entry->second.empty()) {
        return label_entry->second;
    }
    if (!fallback_filename.empty()) {
        return std::string(fallback_filename);
    }
    return "Source #" + std::to_string(document_id);
}

void upsert_citation_in_flat_list(std::vector<Citation>& citations, const Citation& saved_citation) {
    const auto existing_entry = std::find_if(
        citations.begin(),
        citations.end(),
        [&saved_citation](const Citation& candidate) {
            return candidate.id == saved_citation.id;
        });
    if (existing_entry != citations.end()) {
        *existing_entry = saved_citation;
    } else {
        const auto insert_position = std::upper_bound(
            citations.begin(),
            citations.end(),
            saved_citation,
            [](const Citation& left_citation, const Citation& right_citation) {
                if (left_citation.number != right_citation.number) {
                    return left_citation.number < right_citation.number;
                }
                return left_citation.id < right_citation.id;
            });
        citations.insert(insert_position, saved_citation);
    }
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

std::string format_corroboration_status_message(
    const CorroborationResult& corroboration_result,
    std::size_t supported_count,
    std::size_t contradicted_count) {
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
                resolve_source_label_from_documents(citation.document_id, documents_by_id);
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

void CitationsController::sync_document_labels(
    const std::string& project_id,
    const std::vector<ProjectDocument>& documents,
    std::uint64_t documents_revision) {
    if (project_id.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ProjectCitationsCache& project_cache = projects_[project_id];
    sync_document_labels_locked(project_cache, documents, documents_revision, documents_revision > 0);
}

std::uint64_t CitationsController::synced_documents_revision(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto project_entry = projects_.find(project_id);
    if (project_entry == projects_.end()) {
        return 0;
    }
    return project_entry->second.synced_documents_revision;
}

CitationsSnapshot CitationsController::snapshot(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto project_entry = projects_.find(project_id);
    const ProjectCitationsCache* project_cache =
        (project_entry != projects_.end()) ? &project_entry->second : nullptr;
    return build_snapshot_locked(project_id, project_cache);
}

CitationsSnapshot CitationsController::snapshot(
    const std::string& project_id, const std::vector<ProjectDocument>& documents) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto project_entry = projects_.find(project_id);
    if (project_entry == projects_.end()) {
        return build_snapshot_locked(project_id, nullptr);
    }
    ProjectCitationsCache& project_cache = project_entry->second;
    sync_document_labels_locked(project_cache, documents, 0, false);
    return build_snapshot_locked(project_id, &project_cache);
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
            ProjectCitationsCache& project_cache = projects_[project_id];
            hydrate_project_citations_locked(project_cache, *citations_result.value);
            project_cache.loaded = true;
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
            ProjectCitationsCache& project_cache = projects_[project_id];
            upsert_citation_incrementally_locked(project_cache, saved_citation);
            project_cache.loaded = true;
            error_message_.reset();
            status_message_ =
                saved_citation.number > 0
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
            const auto project_entry = projects_.find(project_id);
            if (project_entry != projects_.end()) {
                remove_citation_incrementally_locked(project_entry->second, citation_id);
            }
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
    std::vector<std::optional<std::string>> unmatched_previews;
    unmatched_previews.reserve(imported_summary.unmatched.size());
    for (const auto& unmatched_cite : imported_summary.unmatched) {
        if (unmatched_cite.title.has_value() && !unmatched_cite.title->empty()) {
            unmatched_previews.push_back(collapse_and_truncate_preview(
                *unmatched_cite.title, kCitationsPreviewConfig.max_unmatched_title_chars));
        } else {
            unmatched_previews.push_back(std::nullopt);
        }
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        ProjectCitationsCache& project_cache = projects_[project_id];
        project_cache.last_import = imported_summary;
        project_cache.unmatched_title_previews = std::move(unmatched_previews);
        status_message_ = import_status;
        error_message_.reset();
    }
    bump_revision();

    const auto refreshed_citations = client->list_citations(project_id);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        importing_ = false;
        if (refreshed_citations.ok()) {
            ProjectCitationsCache& project_cache = projects_[project_id];
            hydrate_project_citations_locked(project_cache, *refreshed_citations.value);
            project_cache.loaded = true;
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
            ProjectCitationsCache& project_cache = projects_[request.project_id];

            std::size_t supported_count = 0;
            std::size_t contradicted_count = 0;
            std::vector<CorroborationFindingPreview> finding_previews;
            finding_previews.reserve(result_value.issues.size());

            for (const auto& finding : result_value.issues) {
                CorroborationFindingPreview preview;
                if (!finding.quote.empty()) {
                    preview.quote_preview = collapse_and_truncate_preview(
                        finding.quote, kCitationsPreviewConfig.max_claim_chars);
                }
                if (finding.source.has_value()) {
                    if (finding.source->verdict == Verdict::Supports) {
                        ++supported_count;
                    } else {
                        ++contradicted_count;
                    }
                    if (!finding.source->passage.empty()) {
                        preview.passage_preview = collapse_and_truncate_preview(
                            finding.source->passage, kCitationsPreviewConfig.max_passage_chars);
                    }
                    preview.source_label = resolve_source_label_from_cache(
                        finding.source->document_id,
                        project_cache.document_labels,
                        finding.source->filename);
                }
                finding_previews.push_back(std::move(preview));
            }

            project_cache.last_corroboration = result_value;
            project_cache.corroboration_finding_previews = std::move(finding_previews);
            project_cache.supported_findings_count = supported_count;
            project_cache.contradicted_findings_count = contradicted_count;
            project_cache.saved_finding_ids.clear();
            error_message_.reset();
            status_message_ = format_corroboration_status_message(
                result_value, supported_count, contradicted_count);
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
        const auto project_entry = projects_.find(project_id);
        if ((project_entry != projects_.end() && project_entry->second.loaded) ||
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
            projects_[project_id].saved_finding_ids.insert(*finding_id);
        }
        return;
    }

    if (finding_id.has_value() && !finding_id->empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto project_entry = projects_.find(project_id);
        if (project_entry != projects_.end() &&
            project_entry->second.saved_finding_ids.count(*finding_id) > 0) {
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
                self->projects_[project_id].saved_finding_ids.insert(*tracked_finding_id);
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
        const auto project_entry = projects_.find(project_id);
        if (project_entry != projects_.end()) {
            project_entry->second.last_import.reset();
            project_entry->second.unmatched_title_previews.clear();
        }
    }
    bump_revision();
}

void CitationsController::dismiss_last_corroboration(const std::string& project_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto project_entry = projects_.find(project_id);
        if (project_entry != projects_.end()) {
            project_entry->second.last_corroboration.reset();
            project_entry->second.corroboration_finding_previews.clear();
            project_entry->second.supported_findings_count = 0;
            project_entry->second.contradicted_findings_count = 0;
            project_entry->second.saved_finding_ids.clear();
        }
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
    const auto project_entry = projects_.find(project_id);
    return project_entry != projects_.end() && project_entry->second.loaded;
}

std::uint64_t CitationsController::revision() const {
    return revision_.load(std::memory_order_acquire);
}

bool CitationsController::has_inflight_work() const {
    return inflight_operations_.load(std::memory_order_acquire) > 0;
}

std::uint64_t CitationsController::full_group_rebuild_count() const {
    return full_group_rebuilds_.load(std::memory_order_acquire);
}

void CitationsController::hydrate_project_citations_locked(
    ProjectCitationsCache& project_cache, std::vector<Citation> fetched_citations) {
    project_cache.citations = std::move(fetched_citations);
    project_cache.citation_previews.clear();
    project_cache.citation_previews.reserve(project_cache.citations.size());

    std::vector<CitationSourceGroup> rebuilt_groups;
    std::unordered_map<std::int64_t, std::size_t> group_index_by_document_id;

    for (const auto& citation : project_cache.citations) {
        project_cache.citation_previews.emplace(citation.id, build_citation_preview(citation));

        const auto group_entry = group_index_by_document_id.find(citation.document_id);
        if (group_entry != group_index_by_document_id.end()) {
            rebuilt_groups[group_entry->second].citations.push_back(citation);
        } else {
            CitationSourceGroup source_group;
            source_group.document_id = citation.document_id;
            source_group.number = citation.number;
            source_group.source_label = resolve_source_label_from_cache(
                citation.document_id, project_cache.document_labels);
            source_group.citations.push_back(citation);
            group_index_by_document_id.emplace(citation.document_id, rebuilt_groups.size());
            rebuilt_groups.push_back(std::move(source_group));
        }
    }

    std::stable_sort(
        rebuilt_groups.begin(),
        rebuilt_groups.end(),
        [](const CitationSourceGroup& left_group, const CitationSourceGroup& right_group) {
            return left_group.number < right_group.number;
        });

    project_cache.source_groups = std::move(rebuilt_groups);
    full_group_rebuilds_.fetch_add(1, std::memory_order_release);
}

void CitationsController::upsert_citation_incrementally_locked(
    ProjectCitationsCache& project_cache, Citation saved_citation) {
    upsert_citation_in_flat_list(project_cache.citations, saved_citation);
    project_cache.citation_previews[saved_citation.id] = build_citation_preview(saved_citation);

    const auto existing_group = std::find_if(
        project_cache.source_groups.begin(),
        project_cache.source_groups.end(),
        [&saved_citation](const CitationSourceGroup& group) {
            return group.document_id == saved_citation.document_id;
        });

    if (existing_group != project_cache.source_groups.end()) {
        const auto existing_citation = std::find_if(
            existing_group->citations.begin(),
            existing_group->citations.end(),
            [&saved_citation](const Citation& candidate) {
                return candidate.id == saved_citation.id;
            });
        if (existing_citation != existing_group->citations.end()) {
            *existing_citation = std::move(saved_citation);
        } else {
            existing_group->citations.push_back(std::move(saved_citation));
        }
        return;
    }

    CitationSourceGroup new_group;
    new_group.document_id = saved_citation.document_id;
    new_group.number = saved_citation.number;
    new_group.source_label = resolve_source_label_from_cache(
        saved_citation.document_id, project_cache.document_labels);
    new_group.citations.push_back(std::move(saved_citation));

    const auto insert_position = std::upper_bound(
        project_cache.source_groups.begin(),
        project_cache.source_groups.end(),
        new_group.number,
        [](std::int64_t target_number, const CitationSourceGroup& candidate_group) {
            return target_number < candidate_group.number;
        });
    project_cache.source_groups.insert(insert_position, std::move(new_group));
}

void CitationsController::remove_citation_incrementally_locked(
    ProjectCitationsCache& project_cache, std::int64_t citation_id) {
    project_cache.citations.erase(
        std::remove_if(
            project_cache.citations.begin(),
            project_cache.citations.end(),
            [citation_id](const Citation& citation) { return citation.id == citation_id; }),
        project_cache.citations.end());
    project_cache.citation_previews.erase(citation_id);

    for (auto group_cursor = project_cache.source_groups.begin();
         group_cursor != project_cache.source_groups.end();
         ++group_cursor) {
        auto& group_citations = group_cursor->citations;
        const auto removed_begin = std::remove_if(
            group_citations.begin(),
            group_citations.end(),
            [citation_id](const Citation& citation) { return citation.id == citation_id; });
        if (removed_begin != group_citations.end()) {
            group_citations.erase(removed_begin, group_citations.end());
            if (group_citations.empty()) {
                project_cache.source_groups.erase(group_cursor);
            }
            break;
        }
    }
}

void CitationsController::sync_document_labels_locked(
    ProjectCitationsCache& project_cache,
    const std::vector<ProjectDocument>& documents,
    std::uint64_t documents_revision,
    bool check_revision) const {
    if (check_revision && documents_revision > 0 &&
        project_cache.synced_documents_revision == documents_revision) {
        return;
    }

    const std::uint64_t fingerprint = compute_documents_fingerprint(documents);
    if (project_cache.has_documents_fingerprint &&
        project_cache.documents_fingerprint == fingerprint) {
        if (documents_revision > 0) {
            project_cache.synced_documents_revision = documents_revision;
        }
        return;
    }

    project_cache.document_labels.clear();
    project_cache.document_labels.reserve(documents.size());
    for (const auto& document : documents) {
        const std::string heading = sources::document_heading(document);
        if (!heading.empty()) {
            project_cache.document_labels.emplace(document.id, heading);
        }
    }
    project_cache.documents_fingerprint = fingerprint;
    project_cache.has_documents_fingerprint = true;
    if (documents_revision > 0) {
        project_cache.synced_documents_revision = documents_revision;
    }

    patch_cached_labels_locked(project_cache);
}

void CitationsController::patch_cached_labels_locked(ProjectCitationsCache& project_cache) const {
    for (auto& source_group : project_cache.source_groups) {
        source_group.source_label = resolve_source_label_from_cache(
            source_group.document_id, project_cache.document_labels);
    }

    if (project_cache.last_corroboration.has_value()) {
        const auto& issues = project_cache.last_corroboration->issues;
        const std::size_t preview_count =
            std::min(issues.size(), project_cache.corroboration_finding_previews.size());
        for (std::size_t finding_index = 0; finding_index < preview_count; ++finding_index) {
            const auto& finding = issues[finding_index];
            if (finding.source.has_value()) {
                project_cache.corroboration_finding_previews[finding_index].source_label =
                    resolve_source_label_from_cache(
                        finding.source->document_id,
                        project_cache.document_labels,
                        finding.source->filename);
            }
        }
    }
}

CitationsSnapshot CitationsController::build_snapshot_locked(
    const std::string& project_id, const ProjectCitationsCache* project_cache) const {
    CitationsSnapshot view_snapshot;
    view_snapshot.project_id = project_id;

    if (project_cache != nullptr) {
        view_snapshot.citations = project_cache->citations;
        view_snapshot.source_groups = project_cache->source_groups;
        view_snapshot.citation_previews = project_cache->citation_previews;
        view_snapshot.last_import = project_cache->last_import;
        view_snapshot.unmatched_title_previews = project_cache->unmatched_title_previews;
        view_snapshot.last_corroboration = project_cache->last_corroboration;
        view_snapshot.corroboration_finding_previews =
            project_cache->corroboration_finding_previews;
        view_snapshot.supported_findings_count = project_cache->supported_findings_count;
        view_snapshot.contradicted_findings_count = project_cache->contradicted_findings_count;
        view_snapshot.saved_finding_ids = project_cache->saved_finding_ids;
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

void CitationsController::bump_revision() {
    revision_.fetch_add(1, std::memory_order_release);
}

}  // namespace cowriter
