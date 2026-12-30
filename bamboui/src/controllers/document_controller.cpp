#include "controllers/document_controller.hpp"

#include <utility>

namespace cowriter {

DocumentController::DocumentController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

DocumentWorkspaceSnapshot DocumentController::snapshot(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    DocumentWorkspaceSnapshot view_snapshot;
    view_snapshot.project_id = project_id;
    const auto entry = documents_by_project_.find(project_id);
    if (entry != documents_by_project_.end()) {
        view_snapshot.documents = entry->second;
        view_snapshot.visible_documents =
            sources::filter_and_sort(entry->second, filter_query_, sort_order_);
    }
    const auto embedding_entry = embedding_by_project_.find(project_id);
    if (embedding_entry != embedding_by_project_.end()) {
        view_snapshot.embedding_status = embedding_entry->second;
    }
    view_snapshot.filter_query = filter_query_;
    view_snapshot.sort_order = sort_order_;
    view_snapshot.selected_document_id = selected_document_id_;
    view_snapshot.selected_pages = selected_pages_;
    view_snapshot.document_search_query = document_search_query_;
    view_snapshot.search_hits = search_hits_;
    view_snapshot.loading = loading_;
    view_snapshot.uploading = uploading_;
    view_snapshot.searching_document = searching_document_;
    view_snapshot.status_message = status_message_;
    view_snapshot.error_message = error_message_;
    return view_snapshot;
}

void DocumentController::set_filter_query(std::string query) {
    std::lock_guard<std::mutex> lock(mutex_);
    filter_query_ = std::move(query);
}

void DocumentController::set_sort_order(sources::SortOrder sort_order) {
    std::lock_guard<std::mutex> lock(mutex_);
    sort_order_ = sort_order;
}

void DocumentController::set_document_search_query(std::string query) {
    std::lock_guard<std::mutex> lock(mutex_);
    document_search_query_ = std::move(query);
}

void DocumentController::select_document(
    const std::string&, std::optional<std::int64_t> document_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    selected_document_id_ = document_id;
    selected_pages_.clear();
    search_hits_.clear();
}

void DocumentController::refresh_documents(const std::string&) {}
bool DocumentController::upload_document(const std::string&, const std::string&) { return false; }
bool DocumentController::delete_document(const std::string&, std::int64_t) { return false; }
bool DocumentController::reindex_document(const std::string&, std::int64_t) { return false; }
void DocumentController::load_document_pages(const std::string&, std::int64_t) {}
void DocumentController::search_selected_document(const std::string&, const std::string&) {}

bool DocumentController::has_loaded(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = loaded_projects_.find(project_id);
    return entry != loaded_projects_.end() && entry->second;
}

bool DocumentController::has_active_indexing(const std::string&) const { return false; }

}  // namespace cowriter
