#include "controllers/document_controller.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string_view>
#include <thread>
#include <utility>

#include "core/text_utils.hpp"

namespace cowriter {

namespace {

std::string resolve_error_message(
    const std::optional<ApiError>& api_error, const char* fallback_message) {
    if (api_error.has_value() && !api_error->message.empty()) {
        return api_error->message;
    }
    return std::string(fallback_message);
}

void upsert_document(
    std::vector<ProjectDocument>& documents, ProjectDocument updated_document) {
    const auto existing_entry = std::find_if(
        documents.begin(),
        documents.end(),
        [&updated_document](const ProjectDocument& candidate_document) {
            return candidate_document.id == updated_document.id;
        });
    if (existing_entry != documents.end()) {
        *existing_entry = std::move(updated_document);
    } else {
        documents.push_back(std::move(updated_document));
    }
}

bool contains_active_indexing(const std::vector<ProjectDocument>& documents) {
    return std::any_of(
        documents.begin(),
        documents.end(),
        [](const ProjectDocument& document) { return sources::is_indexing(document); });
}

std::string document_display_name(const ProjectDocument& document) {
    const std::string heading = sources::document_heading(document);
    if (!heading.empty()) {
        return heading;
    }
    return document.filename;
}

std::string format_ordinal(std::size_t position) {
    const std::size_t remainder_hundred = position % 100;
    const std::size_t remainder_ten = position % 10;
    const char* suffix = "th";
    if (remainder_hundred < 11 || remainder_hundred > 13) {
        if (remainder_ten == 1) {
            suffix = "st";
        } else if (remainder_ten == 2) {
            suffix = "nd";
        } else if (remainder_ten == 3) {
            suffix = "rd";
        }
    }
    return std::to_string(position) + suffix;
}

DocumentStatusCounts compute_status_counts(const std::vector<ProjectDocument>& documents) {
    DocumentStatusCounts counts;
    counts.total = documents.size();
    for (const auto& document : documents) {
        if (document.index_status == DocumentIndexStatus::Ready) {
            ++counts.ready;
            if (sources::is_flattened(document)) {
                ++counts.flattened;
            }
        } else if (sources::is_indexing(document)) {
            ++counts.reading;
        } else if (document.index_status == DocumentIndexStatus::Failed) {
            ++counts.failed;
        }
    }
    return counts;
}

std::map<std::int64_t, std::size_t> compute_queue_positions(
    const std::vector<ProjectDocument>& documents) {
    std::vector<const ProjectDocument*> pending_documents;
    for (const auto& document : documents) {
        if (document.index_status == DocumentIndexStatus::Pending) {
            pending_documents.push_back(&document);
        }
    }
    std::sort(
        pending_documents.begin(),
        pending_documents.end(),
        [](const ProjectDocument* left_document, const ProjectDocument* right_document) {
            if (left_document->created_at != right_document->created_at) {
                return left_document->created_at < right_document->created_at;
            }
            return left_document->id < right_document->id;
        });

    std::map<std::int64_t, std::size_t> positions;
    for (std::size_t index = 0; index < pending_documents.size(); ++index) {
        positions[pending_documents[index]->id] = index + 1;
    }
    return positions;
}

}  // namespace

std::optional<std::string> DocumentController::format_time_left(
    double pages_left, std::optional<double> seconds_per_page) {
    if (!seconds_per_page.has_value() || *seconds_per_page <= 0.0 || pages_left <= 0.0) {
        return std::nullopt;
    }
    const double seconds_remaining = pages_left * *seconds_per_page;
    if (seconds_remaining < 60.0) {
        return "less than a minute left";
    }
    const double minutes_remaining = std::round(seconds_remaining / 60.0);
    if (minutes_remaining < 90.0) {
        return "about " + std::to_string(static_cast<std::int64_t>(minutes_remaining)) +
               " min left";
    }
    const double hours_remaining = std::round(minutes_remaining / 60.0);
    return "about " + std::to_string(static_cast<std::int64_t>(hours_remaining)) + " h left";
}

std::string DocumentController::format_queue_status_label(std::size_t queue_position) {
    if (queue_position > 1) {
        return "Queued, " + format_ordinal(queue_position) + " in line";
    }
    return "Queued";
}

DocumentController::DocumentController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

DocumentWorkspaceSnapshot DocumentController::snapshot(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    DocumentWorkspaceSnapshot view_snapshot;
    view_snapshot.project_id = project_id;

    const auto documents_entry = documents_by_project_.find(project_id);
    if (documents_entry != documents_by_project_.end()) {
        view_snapshot.documents = documents_entry->second;
        view_snapshot.visible_documents =
            sources::filter_and_sort(documents_entry->second, filter_query_, sort_order_);
        if (pending_delete_.has_value() && pending_delete_->project_id == project_id) {
            const std::int64_t pending_document_id = pending_delete_->document.id;
            view_snapshot.visible_documents.erase(
                std::remove_if(
                    view_snapshot.visible_documents.begin(),
                    view_snapshot.visible_documents.end(),
                    [pending_document_id](const ProjectDocument& candidate_document) {
                        return candidate_document.id == pending_document_id;
                    }),
                view_snapshot.visible_documents.end());
            view_snapshot.pending_delete = pending_delete_;
        }
        view_snapshot.status_counts = compute_status_counts(documents_entry->second);
        view_snapshot.queue_positions = compute_queue_positions(documents_entry->second);
        for (const auto& document : documents_entry->second) {
            const auto rate_entry = indexing_seconds_per_page_.find(document.id);
            if (rate_entry != indexing_seconds_per_page_.end()) {
                view_snapshot.indexing_seconds_per_page[document.id] = rate_entry->second;
            }
        }
        view_snapshot.has_active_indexing = contains_active_indexing(documents_entry->second);
    }

    const auto embedding_entry = embedding_by_project_.find(project_id);
    if (embedding_entry != embedding_by_project_.end()) {
        view_snapshot.embedding_status = embedding_entry->second;
        view_snapshot.has_embedding_status = true;
    }

    view_snapshot.filter_query = filter_query_;
    view_snapshot.sort_order = sort_order_;

    if (selected_project_id_ == project_id) {
        view_snapshot.selected_document_id = selected_document_id_;
        view_snapshot.selected_pages = selected_pages_;
        view_snapshot.loaded_pages_document_id = loaded_pages_document_id_;
        view_snapshot.loading_pages = loading_pages_;
        view_snapshot.pages_error_message = pages_error_message_;
        view_snapshot.document_search_query = document_search_query_;
        view_snapshot.last_search_query = last_search_query_;
        view_snapshot.search_hits = search_hits_;
        view_snapshot.search_error_message = search_error_message_;
    }

    view_snapshot.loading = loading_;
    view_snapshot.uploading = uploading_;
    view_snapshot.searching_document = searching_document_;
    view_snapshot.updating_embedding = updating_embedding_;
    view_snapshot.busy_document_ids = busy_document_ids_;
    view_snapshot.status_message = status_message_;
    view_snapshot.error_message = error_message_;
    return view_snapshot;
}

void DocumentController::set_filter_query(std::string query) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        filter_query_ = std::move(query);
    }
    bump_revision();
}

void DocumentController::set_sort_order(sources::SortOrder sort_order) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sort_order_ = sort_order;
    }
    bump_revision();
}

void DocumentController::set_document_search_query(std::string query) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        document_search_query_ = std::move(query);
    }
    bump_revision();
}

void DocumentController::select_document(
    const std::string& project_id, std::optional<std::int64_t> document_id) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (selected_project_id_ == project_id && selected_document_id_ == document_id) {
            return;
        }
        selected_project_id_ = project_id;
        selected_document_id_ = document_id;
        clear_selection_details_locked();
    }
    bump_revision();
}

void DocumentController::clear_notifications() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_message_.reset();
        error_message_.reset();
    }
    bump_revision();
}

std::uint64_t DocumentController::schedule_delete(
    const std::string& project_id, std::int64_t document_id) {
    if (project_id.empty()) {
        return 0;
    }

    std::optional<PendingDocumentDelete> previous_pending;
    std::uint64_t assigned_token = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto project_entry = documents_by_project_.find(project_id);
        if (project_entry == documents_by_project_.end()) {
            return 0;
        }
        const auto document_entry = std::find_if(
            project_entry->second.begin(),
            project_entry->second.end(),
            [document_id](const ProjectDocument& candidate_document) {
                return candidate_document.id == document_id;
            });
        if (document_entry == project_entry->second.end()) {
            return 0;
        }

        if (pending_delete_.has_value()) {
            previous_pending = std::move(pending_delete_);
            pending_delete_.reset();
        }

        assigned_token = next_delete_token_++;
        PendingDocumentDelete scheduled_delete;
        scheduled_delete.project_id = project_id;
        scheduled_delete.document = *document_entry;
        scheduled_delete.deadline = std::chrono::steady_clock::now() + kUndoDeleteDelay;
        scheduled_delete.token = assigned_token;
        pending_delete_ = std::move(scheduled_delete);

        if (selected_project_id_ == project_id && selected_document_id_ == document_id) {
            selected_document_id_.reset();
            clear_selection_details_locked();
        }
        error_message_.reset();
        status_message_.reset();
    }

    bump_revision();

    if (previous_pending.has_value()) {
        delete_document_async(previous_pending->project_id, previous_pending->document.id);
    }

    return assigned_token;
}

bool DocumentController::cancel_pending_delete() {
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_delete_.has_value()) {
            pending_delete_.reset();
            cancelled = true;
        }
    }
    if (cancelled) {
        bump_revision();
    }
    return cancelled;
}

void DocumentController::commit_pending_delete_async(std::uint64_t expected_token) {
    std::optional<PendingDocumentDelete> delete_to_commit;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pending_delete_.has_value()) {
            return;
        }
        if (expected_token != 0 && pending_delete_->token != expected_token) {
            return;
        }
        delete_to_commit = std::move(pending_delete_);
        pending_delete_.reset();
    }
    bump_revision();
    delete_document_async(delete_to_commit->project_id, delete_to_commit->document.id);
}

void DocumentController::refresh_documents(const std::string& project_id) {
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

    const auto documents_result = client->list_documents(project_id);
    const auto embedding_result = client->get_document_embedding_status(project_id);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        loading_ = false;

        if (documents_result.ok()) {
            documents_by_project_[project_id] = *documents_result.value;
            update_indexing_rates_locked(documents_by_project_[project_id]);
            loaded_projects_[project_id] = true;
            error_message_.reset();

            if (selected_project_id_ == project_id && selected_document_id_.has_value()) {
                const auto& current_documents = documents_by_project_[project_id];
                const bool selection_exists = std::any_of(
                    current_documents.begin(),
                    current_documents.end(),
                    [this](const ProjectDocument& document) {
                        return document.id == *selected_document_id_;
                    });
                if (!selection_exists) {
                    selected_document_id_.reset();
                    clear_selection_details_locked();
                }
            }
        } else {
            error_message_ =
                resolve_error_message(documents_result.error, "Could not load documents.");
        }

        if (embedding_result.ok()) {
            embedding_by_project_[project_id] = *embedding_result.value;
        }
    }
    bump_revision();
}

bool DocumentController::upload_document(
    const std::string& project_id, const std::string& file_path) {
    const std::string trimmed_path = TextUtils::trim(file_path);
    if (project_id.empty() || trimmed_path.empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_message_.reset();
            error_message_ = "Choose a document file to upload.";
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
        client = api_client_;
        uploading_ = true;
        error_message_.reset();
        status_message_.reset();
    }
    bump_revision();

    const auto upload_result = client->upload_document(project_id, trimmed_path);

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        uploading_ = false;
        if (upload_result.ok()) {
            const std::string uploaded_name = document_display_name(*upload_result.value);
            upsert_document(documents_by_project_[project_id], *upload_result.value);
            loaded_projects_[project_id] = true;
            error_message_.reset();
            status_message_ =
                uploaded_name.empty() ? "Document uploaded." : ("Uploaded " + uploaded_name + ".");
            succeeded = true;
        } else {
            status_message_.reset();
            error_message_ = resolve_error_message(upload_result.error, "Could not upload document.");
        }
    }
    bump_revision();
    return succeeded;
}

bool DocumentController::delete_document(
    const std::string& project_id, std::int64_t document_id) {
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
        client = api_client_;
        busy_document_ids_.insert(document_id);
        error_message_.reset();
        status_message_.reset();
    }
    bump_revision();

    const EmptyResult delete_result = client->delete_document(project_id, document_id);

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        busy_document_ids_.erase(document_id);
        if (delete_result.ok()) {
            std::string deleted_name;
            if (const auto project_entry = documents_by_project_.find(project_id);
                project_entry != documents_by_project_.end()) {
                auto& project_documents = project_entry->second;
                for (const auto& candidate_document : project_documents) {
                    if (candidate_document.id == document_id) {
                        deleted_name = document_display_name(candidate_document);
                        break;
                    }
                }
                project_documents.erase(
                    std::remove_if(
                        project_documents.begin(),
                        project_documents.end(),
                        [document_id](const ProjectDocument& candidate_document) {
                            return candidate_document.id == document_id;
                        }),
                    project_documents.end());
            }
            indexing_samples_.erase(document_id);
            indexing_seconds_per_page_.erase(document_id);

            if (selected_project_id_ == project_id && selected_document_id_ == document_id) {
                selected_document_id_.reset();
                clear_selection_details_locked();
            }

            error_message_.reset();
            status_message_ =
                deleted_name.empty() ? "Document deleted." : ("Deleted " + deleted_name + ".");
            succeeded = true;
        } else {
            status_message_.reset();
            error_message_ = resolve_error_message(delete_result.error, "Could not delete document.");
        }
    }
    bump_revision();
    return succeeded;
}

bool DocumentController::update_document_details(
    const std::string& project_id,
    std::int64_t document_id,
    const DocumentDetailsInput& details) {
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
        client = api_client_;
        busy_document_ids_.insert(document_id);
        error_message_.reset();
        status_message_.reset();
    }
    bump_revision();

    const auto update_result = client->update_document_details(project_id, document_id, details);

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        busy_document_ids_.erase(document_id);
        if (update_result.ok()) {
            const std::string updated_name = document_display_name(*update_result.value);
            upsert_document(documents_by_project_[project_id], *update_result.value);
            error_message_.reset();
            status_message_ = updated_name.empty()
                                  ? "Document details saved."
                                  : ("Saved details for " + updated_name + ".");
            succeeded = true;
        } else {
            status_message_.reset();
            error_message_ = resolve_error_message(
                update_result.error, "Could not update document details.");
        }
    }
    bump_revision();
    return succeeded;
}

bool DocumentController::open_document(
    const std::string& project_id, std::int64_t document_id) {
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
        client = api_client_;
        busy_document_ids_.insert(document_id);
        error_message_.reset();
        status_message_.reset();
    }
    bump_revision();

    const EmptyResult open_result = client->open_document(project_id, document_id);

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        busy_document_ids_.erase(document_id);
        if (open_result.ok()) {
            error_message_.reset();
            succeeded = true;
        } else {
            status_message_.reset();
            error_message_ =
                resolve_error_message(open_result.error, "Could not open document.");
        }
    }
    bump_revision();
    return succeeded;
}

bool DocumentController::reindex_document(
    const std::string& project_id, std::int64_t document_id) {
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
        client = api_client_;
        busy_document_ids_.insert(document_id);
        error_message_.reset();
        status_message_.reset();
    }
    bump_revision();

    const auto reindex_result = client->reindex_document(project_id, document_id);

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        busy_document_ids_.erase(document_id);
        if (reindex_result.ok()) {
            const std::string reindexed_name = document_display_name(*reindex_result.value);
            upsert_document(documents_by_project_[project_id], *reindex_result.value);
            indexing_samples_.erase(document_id);
            indexing_seconds_per_page_.erase(document_id);
            if (selected_project_id_ == project_id && selected_document_id_ == document_id) {
                selected_pages_.clear();
                loaded_pages_document_id_.reset();
                pages_error_message_.reset();
            }
            error_message_.reset();
            status_message_ = reindexed_name.empty()
                                  ? "Re-indexing document."
                                  : ("Re-indexing " + reindexed_name + ".");
            succeeded = true;
        } else {
            status_message_.reset();
            error_message_ =
                resolve_error_message(reindex_result.error, "Could not restart document indexing.");
        }
    }
    bump_revision();
    return succeeded;
}

bool DocumentController::set_embedding_model(
    const std::string& project_id,
    std::optional<std::int64_t> connection_id,
    const std::optional<std::string>& model_id) {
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
        client = api_client_;
        updating_embedding_ = true;
        error_message_.reset();
        status_message_.reset();
    }
    bump_revision();

    const auto embedding_result =
        client->set_embedding_model(project_id, connection_id, model_id);

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        updating_embedding_ = false;
        if (embedding_result.ok()) {
            embedding_by_project_[project_id] = *embedding_result.value;
            error_message_.reset();
            if (!connection_id.has_value()) {
                status_message_ = "Search by meaning turned off.";
            } else if (model_id.has_value() && TextUtils::has_non_whitespace(*model_id)) {
                status_message_ =
                    "Search by meaning updated to " + TextUtils::trim(*model_id) + ".";
            } else {
                status_message_ = "Search by meaning updated.";
            }
            succeeded = true;
        } else {
            status_message_.reset();
            error_message_ = resolve_error_message(
                embedding_result.error, "Could not update embedding model.");
        }
    }
    bump_revision();
    return succeeded;
}

void DocumentController::load_document_pages(
    const std::string& project_id, std::int64_t document_id) {
    if (project_id.empty()) {
        return;
    }

    std::shared_ptr<IApiClient> client;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!api_client_) {
            pages_error_message_ = "API client is not configured.";
            error_message_ = pages_error_message_;
            return;
        }
        client = api_client_;
        loading_pages_ = true;
        pages_error_message_.reset();
    }
    bump_revision();

    const auto pages_result = client->list_document_pages(project_id, document_id);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        loading_pages_ = false;

        const bool selection_matches =
            (!selected_document_id_.has_value() &&
             (selected_project_id_.empty() || selected_project_id_ == project_id)) ||
            (selected_project_id_ == project_id && selected_document_id_ == document_id);

        if (selection_matches) {
            selected_project_id_ = project_id;
            loaded_pages_document_id_ = document_id;
            if (pages_result.ok()) {
                selected_pages_ = *pages_result.value;
                pages_error_message_.reset();
            } else {
                selected_pages_.clear();
                pages_error_message_ =
                    resolve_error_message(pages_result.error, "Could not load document pages.");
                error_message_ = pages_error_message_;
            }
        }
    }
    bump_revision();
}

void DocumentController::search_selected_document(
    const std::string& project_id, const std::string& query) {
    const std::string trimmed_query = TextUtils::trim(query);

    std::shared_ptr<IApiClient> client;
    std::int64_t target_document_id = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        document_search_query_ = query;

        if (project_id.empty() || !selected_document_id_.has_value() ||
            selected_project_id_ != project_id) {
            search_hits_.clear();
            last_search_query_.reset();
            search_error_message_.reset();
            searching_document_ = false;
            return;
        }

        if (trimmed_query.empty()) {
            search_hits_.clear();
            last_search_query_.reset();
            search_error_message_.reset();
            searching_document_ = false;
            return;
        }

        if (!api_client_) {
            search_hits_.clear();
            search_error_message_ = "API client is not configured.";
            error_message_ = search_error_message_;
            return;
        }

        client = api_client_;
        target_document_id = *selected_document_id_;
        searching_document_ = true;
        search_error_message_.reset();
    }
    bump_revision();

    const auto search_result =
        client->search_document(project_id, target_document_id, trimmed_query);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        searching_document_ = false;
        if (selected_project_id_ == project_id && selected_document_id_ == target_document_id) {
            last_search_query_ = trimmed_query;
            if (search_result.ok()) {
                search_hits_ = *search_result.value;
                search_error_message_.reset();
            } else {
                search_hits_.clear();
                search_error_message_ =
                    resolve_error_message(search_result.error, "Document search failed.");
                error_message_ = search_error_message_;
            }
        }
    }
    bump_revision();
}

void DocumentController::ensure_loaded_async(const std::string& project_id) {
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
    refresh_documents_async(project_id);
}

void DocumentController::refresh_documents_async(const std::string& project_id) {
    if (project_id.empty()) {
        return;
    }
    auto self = weak_from_this().lock();
    if (!self) {
        refresh_documents(project_id);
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
        self->refresh_documents(project_id);
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->active_refresh_projects_.erase(project_id);
        }
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void DocumentController::upload_document_async(
    const std::string& project_id, const std::string& file_path) {
    auto self = weak_from_this().lock();
    if (!self) {
        (void)upload_document(project_id, file_path);
        return;
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), project_id, file_path]() {
        (void)self->upload_document(project_id, file_path);
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void DocumentController::delete_document_async(
    const std::string& project_id, std::int64_t document_id) {
    auto self = weak_from_this().lock();
    if (!self) {
        (void)delete_document(project_id, document_id);
        return;
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), project_id, document_id]() {
        (void)self->delete_document(project_id, document_id);
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void DocumentController::update_document_details_async(
    const std::string& project_id,
    std::int64_t document_id,
    DocumentDetailsInput details) {
    auto self = weak_from_this().lock();
    if (!self) {
        (void)update_document_details(project_id, document_id, details);
        return;
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self),
                 project_id,
                 document_id,
                 details = std::move(details)]() {
        (void)self->update_document_details(project_id, document_id, details);
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void DocumentController::open_document_async(
    const std::string& project_id, std::int64_t document_id) {
    auto self = weak_from_this().lock();
    if (!self) {
        (void)open_document(project_id, document_id);
        return;
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), project_id, document_id]() {
        (void)self->open_document(project_id, document_id);
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void DocumentController::reindex_document_async(
    const std::string& project_id, std::int64_t document_id) {
    auto self = weak_from_this().lock();
    if (!self) {
        (void)reindex_document(project_id, document_id);
        return;
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), project_id, document_id]() {
        (void)self->reindex_document(project_id, document_id);
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void DocumentController::set_embedding_model_async(
    const std::string& project_id,
    std::optional<std::int64_t> connection_id,
    std::optional<std::string> model_id) {
    auto self = weak_from_this().lock();
    if (!self) {
        (void)set_embedding_model(project_id, connection_id, model_id);
        return;
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self),
                 project_id,
                 connection_id,
                 model_id = std::move(model_id)]() {
        (void)self->set_embedding_model(project_id, connection_id, model_id);
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void DocumentController::load_document_pages_async(
    const std::string& project_id, std::int64_t document_id) {
    if (project_id.empty()) {
        return;
    }
    auto self = weak_from_this().lock();
    if (!self) {
        load_document_pages(project_id, document_id);
        return;
    }
    const std::pair<std::string, std::int64_t> request_key{project_id, document_id};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_page_loads_.insert(request_key).second) {
            return;
        }
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), project_id, document_id, request_key]() {
        self->load_document_pages(project_id, document_id);
        {
            std::lock_guard<std::mutex> lock(self->mutex_);
            self->active_page_loads_.erase(request_key);
        }
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

void DocumentController::search_selected_document_async(
    const std::string& project_id, const std::string& query) {
    auto self = weak_from_this().lock();
    if (!self) {
        search_selected_document(project_id, query);
        return;
    }

    inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([self = std::move(self), project_id, query]() {
        self->search_selected_document(project_id, query);
        self->inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        self->bump_revision();
    }).detach();
}

bool DocumentController::has_loaded(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = loaded_projects_.find(project_id);
    return entry != loaded_projects_.end() && entry->second;
}

bool DocumentController::has_active_indexing(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = documents_by_project_.find(project_id);
    if (entry == documents_by_project_.end()) {
        return false;
    }
    return contains_active_indexing(entry->second);
}

std::uint64_t DocumentController::revision() const {
    return revision_.load(std::memory_order_acquire);
}

bool DocumentController::has_inflight_work() const {
    return inflight_operations_.load(std::memory_order_acquire) > 0;
}

void DocumentController::clear_selection_details_locked() {
    selected_pages_.clear();
    loaded_pages_document_id_.reset();
    loading_pages_ = false;
    pages_error_message_.reset();
    search_hits_.clear();
    last_search_query_.reset();
    search_error_message_.reset();
    searching_document_ = false;
}

void DocumentController::update_indexing_rates_locked(
    const std::vector<ProjectDocument>& documents) {
    const auto observed_at = std::chrono::steady_clock::now();
    std::set<std::int64_t> active_extracting_ids;

    for (const auto& document : documents) {
        if (document.index_status != DocumentIndexStatus::Extracting) {
            indexing_samples_.erase(document.id);
            indexing_seconds_per_page_.erase(document.id);
            continue;
        }
        active_extracting_ids.insert(document.id);

        const auto sample_entry = indexing_samples_.find(document.id);
        if (sample_entry != indexing_samples_.end() &&
            document.pages_done >= sample_entry->second.pages_done) {
            const std::int64_t pages_read = document.pages_done - sample_entry->second.pages_done;
            if (pages_read >= 2) {
                const double elapsed_seconds =
                    std::chrono::duration<double>(observed_at - sample_entry->second.observed_at)
                        .count();
                if (elapsed_seconds > 0.0) {
                    indexing_seconds_per_page_[document.id] =
                        elapsed_seconds / static_cast<double>(pages_read);
                }
            }
        } else {
            indexing_samples_[document.id] = IndexingProgressSample{
                observed_at,
                document.pages_done,
            };
            indexing_seconds_per_page_.erase(document.id);
        }
    }

    for (auto entry = indexing_samples_.begin(); entry != indexing_samples_.end();) {
        if (active_extracting_ids.find(entry->first) == active_extracting_ids.end()) {
            indexing_seconds_per_page_.erase(entry->first);
            entry = indexing_samples_.erase(entry);
        } else {
            ++entry;
        }
    }
}

void DocumentController::bump_revision() {
    revision_.fetch_add(1, std::memory_order_release);
}

}  // namespace cowriter
