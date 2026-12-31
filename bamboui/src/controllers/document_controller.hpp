#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/api_interface.hpp"
#include "core/sources.hpp"
#include "core/types.hpp"

namespace cowriter {

struct PendingDocumentDelete {
    std::string project_id;
    ProjectDocument document;
    std::chrono::steady_clock::time_point deadline;
    std::uint64_t token = 0;
};

struct DocumentStatusCounts {
    std::size_t total = 0;
    std::size_t ready = 0;
    std::size_t reading = 0;
    std::size_t failed = 0;
    std::size_t flattened = 0;
};

struct DocumentWorkspaceSnapshot {
    std::string project_id;
    std::vector<ProjectDocument> documents;
    std::vector<ProjectDocument> visible_documents;
    DocumentStatusCounts status_counts;
    std::map<std::int64_t, std::size_t> queue_positions;
    std::map<std::int64_t, double> indexing_seconds_per_page;
    std::string filter_query;
    sources::SortOrder sort_order = sources::SortOrder::NewestFirst;
    std::optional<std::int64_t> selected_document_id;
    std::vector<DocumentPage> selected_pages;
    std::optional<std::int64_t> loaded_pages_document_id;
    bool loading_pages = false;
    std::optional<std::string> pages_error_message;
    std::string document_search_query;
    std::optional<std::string> last_search_query;
    std::vector<DocumentSearchHit> search_hits;
    std::optional<std::string> search_error_message;
    DocumentEmbeddingStatus embedding_status;
    bool has_embedding_status = false;
    bool loading = false;
    bool uploading = false;
    bool searching_document = false;
    bool updating_embedding = false;
    bool has_active_indexing = false;
    std::set<std::int64_t> busy_document_ids;
    std::optional<PendingDocumentDelete> pending_delete;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class DocumentController : public std::enable_shared_from_this<DocumentController> {
public:
    static constexpr std::chrono::seconds kUndoDeleteDelay{8};

    static std::optional<std::string> format_time_left(
        double pages_left, std::optional<double> seconds_per_page);
    static std::string format_queue_status_label(std::size_t queue_position);

    explicit DocumentController(std::shared_ptr<IApiClient> api_client);

    DocumentWorkspaceSnapshot snapshot(const std::string& project_id) const;

    void set_filter_query(std::string query);
    void set_sort_order(sources::SortOrder sort_order);
    void set_document_search_query(std::string query);
    void select_document(const std::string& project_id, std::optional<std::int64_t> document_id);
    void clear_notifications();

    // Deferred delete with undo window (default 8 seconds)
    std::uint64_t schedule_delete(const std::string& project_id, std::int64_t document_id);
    bool cancel_pending_delete();
    void commit_pending_delete_async(std::uint64_t expected_token = 0);

    // Synchronous operations (callable from background worker threads or unit tests)
    void refresh_documents(const std::string& project_id);
    bool upload_document(const std::string& project_id, const std::string& file_path);
    bool delete_document(const std::string& project_id, std::int64_t document_id);
    bool update_document_details(
        const std::string& project_id,
        std::int64_t document_id,
        const DocumentDetailsInput& details);
    bool open_document(const std::string& project_id, std::int64_t document_id);
    bool reindex_document(const std::string& project_id, std::int64_t document_id);
    bool set_embedding_model(
        const std::string& project_id,
        std::optional<std::int64_t> connection_id,
        const std::optional<std::string>& model_id = std::nullopt);
    void load_document_pages(const std::string& project_id, std::int64_t document_id);
    void search_selected_document(const std::string& project_id, const std::string& query);

    // Asynchronous worker-thread dispatchers for UI actions
    void ensure_loaded_async(const std::string& project_id);
    void refresh_documents_async(const std::string& project_id);
    void upload_document_async(const std::string& project_id, const std::string& file_path);
    void delete_document_async(const std::string& project_id, std::int64_t document_id);
    void update_document_details_async(
        const std::string& project_id,
        std::int64_t document_id,
        DocumentDetailsInput details);
    void open_document_async(const std::string& project_id, std::int64_t document_id);
    void reindex_document_async(const std::string& project_id, std::int64_t document_id);
    void set_embedding_model_async(
        const std::string& project_id,
        std::optional<std::int64_t> connection_id,
        std::optional<std::string> model_id = std::nullopt);
    void load_document_pages_async(const std::string& project_id, std::int64_t document_id);
    void search_selected_document_async(const std::string& project_id, const std::string& query);

    bool has_loaded(const std::string& project_id) const;
    bool has_active_indexing(const std::string& project_id) const;
    std::uint64_t revision() const;
    bool has_inflight_work() const;

private:
    void clear_selection_details_locked();
    void update_indexing_rates_locked(const std::vector<ProjectDocument>& documents);
    void bump_revision();

    struct IndexingProgressSample {
        std::chrono::steady_clock::time_point observed_at;
        std::int64_t pages_done = 0;
    };

    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::map<std::string, std::vector<ProjectDocument>> documents_by_project_;
    std::map<std::int64_t, IndexingProgressSample> indexing_samples_;
    std::map<std::int64_t, double> indexing_seconds_per_page_;
    std::map<std::string, bool> loaded_projects_;
    std::set<std::string> initial_load_started_;
    std::set<std::string> active_refresh_projects_;
    std::set<std::pair<std::string, std::int64_t>> active_page_loads_;
    std::map<std::string, DocumentEmbeddingStatus> embedding_by_project_;
    std::string filter_query_;
    sources::SortOrder sort_order_ = sources::SortOrder::NewestFirst;
    std::string selected_project_id_;
    std::optional<std::int64_t> selected_document_id_;
    std::vector<DocumentPage> selected_pages_;
    std::optional<std::int64_t> loaded_pages_document_id_;
    bool loading_pages_ = false;
    std::optional<std::string> pages_error_message_;
    std::string document_search_query_;
    std::optional<std::string> last_search_query_;
    std::vector<DocumentSearchHit> search_hits_;
    std::optional<std::string> search_error_message_;
    bool loading_ = false;
    bool uploading_ = false;
    bool searching_document_ = false;
    bool updating_embedding_ = false;
    std::set<std::int64_t> busy_document_ids_;
    std::optional<PendingDocumentDelete> pending_delete_;
    std::uint64_t next_delete_token_ = 1;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
    std::atomic<std::uint64_t> revision_{0};
    std::atomic<int> inflight_operations_{0};
};

}  // namespace cowriter
