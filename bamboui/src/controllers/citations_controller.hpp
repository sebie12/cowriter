#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

struct CitationsPreviewConfig {
    std::size_t max_claim_chars = 420;
    std::size_t max_passage_chars = 340;
    std::size_t max_unmatched_title_chars = 100;
};

inline constexpr CitationsPreviewConfig kCitationsPreviewConfig{};

struct CitationDisplayPreview {
    std::string claim_preview;
    std::optional<std::string> passage_preview;
};

struct CorroborationFindingPreview {
    std::string quote_preview;
    std::string passage_preview;
    std::string source_label;
};

struct CitationSourceGroup {
    std::int64_t document_id = 0;
    std::int64_t number = 0;
    std::string source_label;
    std::vector<Citation> citations;
};

struct CitationsSnapshot {
    std::string project_id;
    std::vector<Citation> citations;
    std::vector<CitationSourceGroup> source_groups;
    std::unordered_map<std::int64_t, CitationDisplayPreview> citation_previews;
    std::optional<CitationImportResult> last_import;
    std::vector<std::optional<std::string>> unmatched_title_previews;
    std::optional<CorroborationResult> last_corroboration;
    std::vector<CorroborationFindingPreview> corroboration_finding_previews;
    std::size_t supported_findings_count = 0;
    std::size_t contradicted_findings_count = 0;
    bool loading = false;
    bool importing = false;
    bool checking_sources = false;
    bool creating = false;
    std::set<std::int64_t> deleting_citation_ids;
    std::set<std::string> saving_finding_ids;
    std::set<std::string> saved_finding_ids;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class CitationsController : public std::enable_shared_from_this<CitationsController> {
public:
    explicit CitationsController(std::shared_ptr<IApiClient> api_client);

    static std::vector<CitationSourceGroup> group_citations_by_source(
        const std::vector<Citation>& citations,
        const std::vector<ProjectDocument>& documents);

    // Syncs cached document headings for a project only when revision/fingerprint changes.
    void sync_document_labels(
        const std::string& project_id,
        const std::vector<ProjectDocument>& documents,
        std::uint64_t documents_revision = 0);
    std::uint64_t synced_documents_revision(const std::string& project_id) const;

    // Zero-regrouping snapshot using incrementally maintained cached source groups & previews.
    CitationsSnapshot snapshot(const std::string& project_id) const;
    CitationsSnapshot snapshot(
        const std::string& project_id, const std::vector<ProjectDocument>& documents) const;

    // Synchronous operations (callable from background worker threads or unit tests)
    void refresh_citations(const std::string& project_id);
    bool create_citation(const std::string& project_id, const NewCitationInput& input);
    bool delete_citation(const std::string& project_id, std::int64_t citation_id);
    bool import_from_essay(const std::string& project_id);
    bool corroborate_draft(const ProofreadRequest& request);

    // Controller-owned asynchronous worker-thread launchers for UI views
    void ensure_loaded_async(const std::string& project_id);
    void refresh_async(const std::string& project_id);
    void create_async(
        const std::string& project_id,
        NewCitationInput input,
        std::optional<std::string> finding_id = std::nullopt);
    void delete_async(const std::string& project_id, std::int64_t citation_id);
    void import_from_essay_async(const std::string& project_id);
    void corroborate_async(ProofreadRequest request);

    // Notification and banner state helpers
    void dismiss_last_import(const std::string& project_id);
    void dismiss_last_corroboration(const std::string& project_id);
    void clear_notifications();
    void report_error(std::string message);

    bool has_loaded(const std::string& project_id) const;
    std::uint64_t revision() const;
    bool has_inflight_work() const;
    std::uint64_t full_group_rebuild_count() const;

private:
    struct ProjectCitationsCache {
        std::vector<Citation> citations;
        std::vector<CitationSourceGroup> source_groups;
        std::unordered_map<std::int64_t, CitationDisplayPreview> citation_previews;
        std::unordered_map<std::int64_t, std::string> document_labels;
        std::uint64_t synced_documents_revision = 0;
        std::uint64_t documents_fingerprint = 0;
        bool has_documents_fingerprint = false;
        bool loaded = false;
        std::optional<CitationImportResult> last_import;
        std::vector<std::optional<std::string>> unmatched_title_previews;
        std::optional<CorroborationResult> last_corroboration;
        std::vector<CorroborationFindingPreview> corroboration_finding_previews;
        std::size_t supported_findings_count = 0;
        std::size_t contradicted_findings_count = 0;
        std::set<std::string> saved_finding_ids;
    };

    void hydrate_project_citations_locked(
        ProjectCitationsCache& project_cache, std::vector<Citation> fetched_citations);
    void upsert_citation_incrementally_locked(
        ProjectCitationsCache& project_cache, Citation saved_citation);
    void remove_citation_incrementally_locked(
        ProjectCitationsCache& project_cache, std::int64_t citation_id);
    void sync_document_labels_locked(
        ProjectCitationsCache& project_cache,
        const std::vector<ProjectDocument>& documents,
        std::uint64_t documents_revision,
        bool check_revision) const;
    void patch_cached_labels_locked(ProjectCitationsCache& project_cache) const;
    CitationsSnapshot build_snapshot_locked(
        const std::string& project_id, const ProjectCitationsCache* project_cache) const;
    void bump_revision();

    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    mutable std::map<std::string, ProjectCitationsCache> projects_;
    std::set<std::string> initial_load_started_;
    std::set<std::string> active_refresh_projects_;
    std::set<std::pair<std::string, std::int64_t>> active_delete_requests_;
    std::set<std::int64_t> deleting_citation_ids_;
    std::set<std::string> saving_finding_ids_;
    bool loading_ = false;
    bool importing_ = false;
    bool checking_sources_ = false;
    bool creating_ = false;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
    std::atomic<std::uint64_t> revision_{0};
    std::atomic<int> inflight_operations_{0};
    mutable std::atomic<std::uint64_t> full_group_rebuilds_{0};
};

}  // namespace cowriter
