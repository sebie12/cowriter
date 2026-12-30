#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/api_interface.hpp"
#include "core/sources.hpp"
#include "core/types.hpp"

namespace cowriter {

struct DocumentWorkspaceSnapshot {
    std::string project_id;
    std::vector<ProjectDocument> documents;
    std::vector<ProjectDocument> visible_documents;
    std::string filter_query;
    sources::SortOrder sort_order = sources::SortOrder::NewestFirst;
    std::optional<std::int64_t> selected_document_id;
    std::vector<DocumentPage> selected_pages;
    std::string document_search_query;
    std::vector<DocumentSearchHit> search_hits;
    DocumentEmbeddingStatus embedding_status;
    bool loading = false;
    bool uploading = false;
    bool searching_document = false;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class DocumentController {
public:
    explicit DocumentController(std::shared_ptr<IApiClient> api_client);

    DocumentWorkspaceSnapshot snapshot(const std::string& project_id) const;

    void set_filter_query(std::string query);
    void set_sort_order(sources::SortOrder sort_order);
    void set_document_search_query(std::string query);
    void select_document(const std::string& project_id, std::optional<std::int64_t> document_id);

    // Synchronous operations (callable from background worker threads or unit tests)
    void refresh_documents(const std::string& project_id);
    bool upload_document(const std::string& project_id, const std::string& file_path);
    bool delete_document(const std::string& project_id, std::int64_t document_id);
    bool reindex_document(const std::string& project_id, std::int64_t document_id);
    void load_document_pages(const std::string& project_id, std::int64_t document_id);
    void search_selected_document(const std::string& project_id, const std::string& query);

    bool has_loaded(const std::string& project_id) const;
    bool has_active_indexing(const std::string& project_id) const;

private:
    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::map<std::string, std::vector<ProjectDocument>> documents_by_project_;
    std::map<std::string, bool> loaded_projects_;
    std::map<std::string, DocumentEmbeddingStatus> embedding_by_project_;
    std::string filter_query_;
    sources::SortOrder sort_order_ = sources::SortOrder::NewestFirst;
    std::optional<std::int64_t> selected_document_id_;
    std::vector<DocumentPage> selected_pages_;
    std::string document_search_query_;
    std::vector<DocumentSearchHit> search_hits_;
    bool loading_ = false;
    bool uploading_ = false;
    bool searching_document_ = false;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
};

}  // namespace cowriter
