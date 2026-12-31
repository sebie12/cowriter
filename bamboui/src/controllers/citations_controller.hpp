#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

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
    std::optional<CitationImportResult> last_import;
    std::optional<CorroborationResult> last_corroboration;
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

private:
    void bump_revision();

    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::map<std::string, std::vector<Citation>> citations_by_project_;
    std::map<std::string, bool> loaded_projects_;
    std::set<std::string> initial_load_started_;
    std::set<std::string> active_refresh_projects_;
    std::set<std::pair<std::string, std::int64_t>> active_delete_requests_;
    std::map<std::string, CitationImportResult> last_import_by_project_;
    std::map<std::string, CorroborationResult> last_corroboration_by_project_;
    std::map<std::string, std::set<std::string>> saved_finding_ids_by_project_;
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
};

}  // namespace cowriter
