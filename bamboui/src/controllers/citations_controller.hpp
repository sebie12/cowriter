#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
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
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class CitationsController {
public:
    explicit CitationsController(std::shared_ptr<IApiClient> api_client);

    static std::vector<CitationSourceGroup> group_citations_by_source(
        const std::vector<Citation>& citations,
        const std::vector<ProjectDocument>& documents);

    CitationsSnapshot snapshot(
        const std::string& project_id, const std::vector<ProjectDocument>& documents) const;

    void refresh_citations(const std::string& project_id);
    bool create_citation(const std::string& project_id, const NewCitationInput& input);
    bool delete_citation(const std::string& project_id, std::int64_t citation_id);
    bool import_from_essay(const std::string& project_id);
    bool corroborate_draft(const ProofreadRequest& request);

    bool has_loaded(const std::string& project_id) const;

private:
    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::map<std::string, std::vector<Citation>> citations_by_project_;
    std::map<std::string, bool> loaded_projects_;
    std::optional<CitationImportResult> last_import_;
    std::optional<CorroborationResult> last_corroboration_;
    bool loading_ = false;
    bool importing_ = false;
    bool checking_sources_ = false;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
};

}  // namespace cowriter
