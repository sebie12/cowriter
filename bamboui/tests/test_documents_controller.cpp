#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "controllers/document_controller.hpp"
#include "fake_api_client.hpp"

namespace {

cowriter::ProjectDocument make_document(
    std::int64_t document_id,
    std::string filename,
    cowriter::DocumentIndexStatus index_status,
    std::string created_at,
    std::optional<std::string> title = std::nullopt,
    std::vector<std::string> authors = {},
    std::optional<std::int64_t> year = std::nullopt) {
    cowriter::ProjectDocument document;
    document.id = document_id;
    document.filename = std::move(filename);
    document.extension = "pdf";
    document.content_type = "application/pdf";
    document.size_bytes = 2048;
    document.created_at = std::move(created_at);
    document.index_status = index_status;
    document.title = std::move(title);
    document.authors = std::move(authors);
    document.year = year;
    return document;
}

}  // namespace

TEST_CASE("DocumentController initializes empty snapshot", "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::DocumentController controller(fake_api);
    const auto view_snapshot = controller.snapshot("project-1");

    REQUIRE(view_snapshot.project_id == "project-1");
    REQUIRE(view_snapshot.documents.empty());
    REQUIRE(view_snapshot.visible_documents.empty());
    REQUIRE(!view_snapshot.selected_document_id.has_value());
    REQUIRE(!view_snapshot.has_embedding_status);
    REQUIRE(!view_snapshot.has_active_indexing);
    REQUIRE(!controller.has_loaded("project-1"));
    REQUIRE(!controller.has_active_indexing("project-1"));
}

TEST_CASE("DocumentController refreshes documents and embedding status per project",
          "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_documents = [](const std::string& project_id) {
        if (project_id == "project-1") {
            return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success({
                make_document(1, "alpha.pdf", cowriter::DocumentIndexStatus::Ready,
                              "2026-12-01T10:00:00Z", "Alpha Paper", {"Ada Lovelace"}, 2024),
                make_document(2, "beta.pdf", cowriter::DocumentIndexStatus::Extracting,
                              "2026-12-02T10:00:00Z", "Beta Study", {"Alan Turing"}, 2025),
            });
        }
        return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success({
            make_document(9, "gamma.pdf", cowriter::DocumentIndexStatus::Ready,
                          "2026-12-03T10:00:00Z"),
        });
    };
    fake_api->on_get_document_embedding_status = [](const std::string& project_id) {
        cowriter::DocumentEmbeddingStatus status;
        if (project_id == "project-1") {
            status.state = cowriter::EmbeddingState::Ready;
            status.model = "nomic-embed-text";
            status.embedded = 14;
            status.total = 14;
        } else {
            status.state = cowriter::EmbeddingState::Off;
        }
        return cowriter::ApiResult<cowriter::DocumentEmbeddingStatus>::success(status);
    };

    cowriter::DocumentController controller(fake_api);
    controller.refresh_documents("project-1");
    controller.refresh_documents("project-2");

    REQUIRE(controller.has_loaded("project-1"));
    REQUIRE(controller.has_loaded("project-2"));

    const auto first_snapshot = controller.snapshot("project-1");
    REQUIRE(first_snapshot.documents.size() == 2);
    REQUIRE(first_snapshot.visible_documents.size() == 2);
    REQUIRE(first_snapshot.has_embedding_status);
    REQUIRE(first_snapshot.embedding_status.state == cowriter::EmbeddingState::Ready);
    REQUIRE(first_snapshot.embedding_status.embedded == 14);
    REQUIRE(first_snapshot.embedding_status.total == 14);
    REQUIRE(!first_snapshot.loading);
    REQUIRE(!first_snapshot.error_message.has_value());

    const auto second_snapshot = controller.snapshot("project-2");
    REQUIRE(second_snapshot.documents.size() == 1);
    REQUIRE(second_snapshot.documents.front().id == 9);
    REQUIRE(second_snapshot.embedding_status.state == cowriter::EmbeddingState::Off);
}

TEST_CASE("DocumentController records and clears refresh errors", "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    bool should_fail = true;
    fake_api->on_list_documents = [&should_fail](const std::string&) {
        if (should_fail) {
            return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::failure(
                503, "Backend unavailable");
        }
        return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success({
            make_document(4, "recovered.pdf", cowriter::DocumentIndexStatus::Ready,
                          "2026-12-04T10:00:00Z"),
        });
    };

    cowriter::DocumentController controller(fake_api);
    controller.refresh_documents("project-1");

    const auto failed_snapshot = controller.snapshot("project-1");
    REQUIRE(!controller.has_loaded("project-1"));
    REQUIRE(failed_snapshot.error_message == "Backend unavailable");
    REQUIRE(!failed_snapshot.loading);

    should_fail = false;
    controller.refresh_documents("project-1");

    const auto recovered_snapshot = controller.snapshot("project-1");
    REQUIRE(controller.has_loaded("project-1"));
    REQUIRE(!recovered_snapshot.error_message.has_value());
    REQUIRE(recovered_snapshot.documents.size() == 1);
}

TEST_CASE("DocumentController filters and sorts visible documents", "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_documents = [](const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success({
            make_document(1, "zeta.pdf", cowriter::DocumentIndexStatus::Ready,
                          "2026-12-01T10:00:00Z", "Zeta Notes", {"Grace Hopper"}, 2021),
            make_document(2, "alpha.pdf", cowriter::DocumentIndexStatus::Failed,
                          "2026-12-03T10:00:00Z", "Alpha Paper", {"Ada Lovelace"}, 2024),
            make_document(3, "mid.pdf", cowriter::DocumentIndexStatus::Pending,
                          "2026-12-02T10:00:00Z", "Middle Survey", {"Alan Turing"}, 2023),
        });
    };

    cowriter::DocumentController controller(fake_api);
    controller.refresh_documents("project-1");

    SECTION("NewestFirst is default") {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.visible_documents.size() == 3);
        REQUIRE(view_snapshot.visible_documents[0].id == 2);
        REQUIRE(view_snapshot.visible_documents[1].id == 3);
        REQUIRE(view_snapshot.visible_documents[2].id == 1);
    }

    SECTION("NameAsc sorts alphabetically by title or filename") {
        controller.set_sort_order(cowriter::sources::SortOrder::NameAsc);
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.visible_documents[0].id == 2);
        REQUIRE(view_snapshot.visible_documents[1].id == 3);
        REQUIRE(view_snapshot.visible_documents[2].id == 1);
    }

    SECTION("Status surfaces Failed then Pending then Ready") {
        controller.set_sort_order(cowriter::sources::SortOrder::Status);
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.visible_documents[0].id == 2);
        REQUIRE(view_snapshot.visible_documents[1].id == 3);
        REQUIRE(view_snapshot.visible_documents[2].id == 1);
    }

    SECTION("Filter query narrows visible_documents without mutating documents") {
        controller.set_filter_query("hopper");
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.documents.size() == 3);
        REQUIRE(view_snapshot.visible_documents.size() == 1);
        REQUIRE(view_snapshot.visible_documents.front().id == 1);
    }
}

TEST_CASE("DocumentController handles upload success, upsert, and failure",
          "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    int upload_calls = 0;
    fake_api->on_upload_document = [&upload_calls](const std::string& project_id,
                                                   const std::string& file_path) {
        ++upload_calls;
        REQUIRE(project_id == "project-1");
        if (file_path == "/tmp/bad.pdf") {
            return cowriter::ApiResult<cowriter::ProjectDocument>::failure(400, "Unsupported file");
        }
        const auto status = upload_calls == 1 ? cowriter::DocumentIndexStatus::Pending
                                              : cowriter::DocumentIndexStatus::Ready;
        return cowriter::ApiResult<cowriter::ProjectDocument>::success(
            make_document(10, "paper.pdf", status, "2026-12-10T10:00:00Z", "Great Paper"));
    };

    cowriter::DocumentController controller(fake_api);

    REQUIRE(controller.upload_document("project-1", "/tmp/paper.pdf"));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.documents.size() == 1);
        REQUIRE(view_snapshot.documents.front().id == 10);
        REQUIRE(view_snapshot.documents.front().index_status ==
                cowriter::DocumentIndexStatus::Pending);
        REQUIRE(view_snapshot.status_message.has_value());
        REQUIRE(!view_snapshot.error_message.has_value());
    }

    // Uploading same ID updates existing record in place without duplicates.
    REQUIRE(controller.upload_document("project-1", "/tmp/paper.pdf"));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.documents.size() == 1);
        REQUIRE(view_snapshot.documents.front().index_status ==
                cowriter::DocumentIndexStatus::Ready);
    }

    // Upload failure sets error_message and leaves document list intact.
    REQUIRE(!controller.upload_document("project-1", "/tmp/bad.pdf"));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.documents.size() == 1);
        REQUIRE(!view_snapshot.status_message.has_value());
        REQUIRE(view_snapshot.error_message == "Unsupported file");
    }

    // Blank file path fails gracefully without invoking the API.
    const int calls_before_blank = upload_calls;
    REQUIRE(!controller.upload_document("project-1", "   "));
    REQUIRE(upload_calls == calls_before_blank);
}

TEST_CASE("DocumentController deletes documents and clears selection when selected",
          "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_documents = [](const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success({
            make_document(1, "first.pdf", cowriter::DocumentIndexStatus::Ready,
                          "2026-12-01T10:00:00Z"),
            make_document(2, "second.pdf", cowriter::DocumentIndexStatus::Ready,
                          "2026-12-02T10:00:00Z"),
        });
    };
    fake_api->on_list_document_pages = [](const std::string&, std::int64_t) {
        return cowriter::ApiResult<std::vector<cowriter::DocumentPage>>::success({
            cowriter::DocumentPage{1, "First page text"},
        });
    };
    fake_api->on_search_document = [](const std::string&, std::int64_t, const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::DocumentSearchHit>>::success({
            cowriter::DocumentSearchHit{"passage", "1", 1, "Matched snippet", 0},
        });
    };
    fake_api->on_delete_document = [](const std::string&, std::int64_t document_id) {
        if (document_id == 99) {
            return cowriter::EmptyResult::failure(404, "Document not found");
        }
        return cowriter::EmptyResult::success();
    };

    cowriter::DocumentController controller(fake_api);
    controller.refresh_documents("project-1");
    controller.select_document("project-1", 1);
    controller.load_document_pages("project-1", 1);
    controller.search_selected_document("project-1", "snippet");

    // Deleting a non-selected document keeps current selection intact.
    REQUIRE(controller.delete_document("project-1", 2));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.documents.size() == 1);
        REQUIRE(view_snapshot.selected_document_id == 1);
        REQUIRE(view_snapshot.selected_pages.size() == 1);
        REQUIRE(view_snapshot.search_hits.size() == 1);
    }

    // Deleting the selected document removes it and clears selection + preview data.
    REQUIRE(controller.delete_document("project-1", 1));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.documents.empty());
        REQUIRE(!view_snapshot.selected_document_id.has_value());
        REQUIRE(view_snapshot.selected_pages.empty());
        REQUIRE(view_snapshot.search_hits.empty());
        REQUIRE(view_snapshot.status_message.has_value());
    }

    // Failed deletion sets error_message and returns false.
    REQUIRE(!controller.delete_document("project-1", 99));
    REQUIRE(controller.snapshot("project-1").error_message == "Document not found");
}

TEST_CASE("DocumentController reindexes documents and refreshes matching record",
          "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_documents = [](const std::string&) {
        auto failed_document = make_document(
            7, "broken.pdf", cowriter::DocumentIndexStatus::Failed, "2026-12-05T10:00:00Z");
        failed_document.index_error = "Corrupted font table";
        return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success(
            {failed_document});
    };
    fake_api->on_reindex_document = [](const std::string&, std::int64_t document_id) {
        if (document_id == 7) {
            return cowriter::ApiResult<cowriter::ProjectDocument>::success(
                make_document(7, "broken.pdf", cowriter::DocumentIndexStatus::Pending,
                              "2026-12-05T10:00:00Z"));
        }
        return cowriter::ApiResult<cowriter::ProjectDocument>::failure(500, "Queue full");
    };

    cowriter::DocumentController controller(fake_api);
    controller.refresh_documents("project-1");
    REQUIRE(!controller.has_active_indexing("project-1"));

    REQUIRE(controller.reindex_document("project-1", 7));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.documents.size() == 1);
        REQUIRE(view_snapshot.documents.front().index_status ==
                cowriter::DocumentIndexStatus::Pending);
        REQUIRE(!view_snapshot.documents.front().index_error.has_value());
        REQUIRE(view_snapshot.status_message.has_value());
        REQUIRE(controller.has_active_indexing("project-1"));
    }

    REQUIRE(!controller.reindex_document("project-1", 8));
    REQUIRE(controller.snapshot("project-1").error_message == "Queue full");
}

TEST_CASE("DocumentController loads pages and searches selected document",
          "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    int search_calls = 0;
    fake_api->on_list_document_pages = [](const std::string&, std::int64_t document_id) {
        if (document_id == 5) {
            return cowriter::ApiResult<std::vector<cowriter::DocumentPage>>::success({
                cowriter::DocumentPage{1, "Introduction to methodology"},
                cowriter::DocumentPage{2, "Experimental results and tables"},
            });
        }
        return cowriter::ApiResult<std::vector<cowriter::DocumentPage>>::failure(
            500, "Pages unavailable");
    };
    fake_api->on_search_document = [&search_calls](const std::string& project_id,
                                                   std::int64_t document_id,
                                                   const std::string& query) {
        ++search_calls;
        REQUIRE(project_id == "project-1");
        REQUIRE(document_id == 5);
        if (query == "boom") {
            return cowriter::ApiResult<std::vector<cowriter::DocumentSearchHit>>::failure(
                502, "Search service error");
        }
        return cowriter::ApiResult<std::vector<cowriter::DocumentSearchHit>>::success({
            cowriter::DocumentSearchHit{"paragraph", "2", 2, "Experimental results", 12},
        });
    };

    cowriter::DocumentController controller(fake_api);

    // Search without a selected document does not invoke API.
    controller.search_selected_document("project-1", "methodology");
    REQUIRE(search_calls == 0);

    controller.select_document("project-1", 5);
    controller.load_document_pages("project-1", 5);
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.selected_pages.size() == 2);
        REQUIRE(view_snapshot.selected_pages[0].number == 1);
        REQUIRE(view_snapshot.selected_pages[1].text == "Experimental results and tables");
        REQUIRE(view_snapshot.loaded_pages_document_id == 5);
        REQUIRE(!view_snapshot.pages_error_message.has_value());
    }

    controller.search_selected_document("project-1", "  results  ");
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(search_calls == 1);
        REQUIRE(view_snapshot.search_hits.size() == 1);
        REQUIRE(view_snapshot.search_hits.front().first_page == 2);
        REQUIRE(view_snapshot.last_search_query == "results");
        REQUIRE(!view_snapshot.search_error_message.has_value());
    }

    // Blank query clears search hits without calling backend.
    controller.search_selected_document("project-1", "   ");
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(search_calls == 1);
        REQUIRE(view_snapshot.search_hits.empty());
        REQUIRE(!view_snapshot.last_search_query.has_value());
    }

    // Search error clears hits and records error message.
    controller.search_selected_document("project-1", "boom");
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.search_hits.empty());
        REQUIRE(view_snapshot.search_error_message == "Search service error");
    }

    // Switching selection clears pages and search hits; pages error is recorded cleanly.
    controller.select_document("project-1", 6);
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.selected_pages.empty());
        REQUIRE(view_snapshot.search_hits.empty());
    }
    controller.load_document_pages("project-1", 6);
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.selected_pages.empty());
        REQUIRE(view_snapshot.pages_error_message == "Pages unavailable");
    }

    controller.clear_notifications();
    REQUIRE(!controller.snapshot("project-1").error_message.has_value());
}

TEST_CASE("DocumentController detects active indexing for Pending and Extracting states",
          "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    std::vector<cowriter::ProjectDocument> current_documents;
    fake_api->on_list_documents = [&current_documents](const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success(
            current_documents);
    };

    cowriter::DocumentController controller(fake_api);

    current_documents = {
        make_document(1, "ready.pdf", cowriter::DocumentIndexStatus::Ready,
                      "2026-12-01T10:00:00Z"),
        make_document(2, "failed.pdf", cowriter::DocumentIndexStatus::Failed,
                      "2026-12-02T10:00:00Z"),
    };
    controller.refresh_documents("project-1");
    REQUIRE(!controller.has_active_indexing("project-1"));
    REQUIRE(!controller.snapshot("project-1").has_active_indexing);

    current_documents.push_back(make_document(
        3, "queued.pdf", cowriter::DocumentIndexStatus::Pending, "2026-12-03T10:00:00Z"));
    controller.refresh_documents("project-1");
    REQUIRE(controller.has_active_indexing("project-1"));
    REQUIRE(controller.snapshot("project-1").has_active_indexing);

    current_documents.back().index_status = cowriter::DocumentIndexStatus::Extracting;
    controller.refresh_documents("project-1");
    REQUIRE(controller.has_active_indexing("project-1"));
    REQUIRE(controller.snapshot("project-1").has_active_indexing);

    current_documents.back().index_status = cowriter::DocumentIndexStatus::Ready;
    controller.refresh_documents("project-1");
    REQUIRE(!controller.has_active_indexing("project-1"));
}

TEST_CASE("DocumentController isolates selection across projects and prunes stale selection",
          "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    bool include_selected_document = true;
    fake_api->on_list_documents = [&include_selected_document](const std::string&) {
        if (include_selected_document) {
            return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success({
                make_document(42, "selected.pdf", cowriter::DocumentIndexStatus::Ready,
                              "2026-12-01T10:00:00Z"),
            });
        }
        return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success({});
    };

    cowriter::DocumentController controller(fake_api);
    controller.refresh_documents("project-1");
    controller.select_document("project-1", 42);

    REQUIRE(controller.snapshot("project-1").selected_document_id == 42);
    REQUIRE(!controller.snapshot("project-2").selected_document_id.has_value());

    include_selected_document = false;
    controller.refresh_documents("project-1");
    REQUIRE(!controller.snapshot("project-1").selected_document_id.has_value());
}

TEST_CASE("DocumentController formats queue status labels and ETA strings",
          "[documents][controller]") {
    REQUIRE(cowriter::DocumentController::format_queue_status_label(1) == "Queued");
    REQUIRE(cowriter::DocumentController::format_queue_status_label(2) == "Queued, 2nd in line");
    REQUIRE(cowriter::DocumentController::format_queue_status_label(3) == "Queued, 3rd in line");
    REQUIRE(cowriter::DocumentController::format_queue_status_label(4) == "Queued, 4th in line");
    REQUIRE(cowriter::DocumentController::format_queue_status_label(11) == "Queued, 11th in line");
    REQUIRE(cowriter::DocumentController::format_queue_status_label(12) == "Queued, 12th in line");
    REQUIRE(cowriter::DocumentController::format_queue_status_label(13) == "Queued, 13th in line");
    REQUIRE(cowriter::DocumentController::format_queue_status_label(21) == "Queued, 21st in line");

    REQUIRE(!cowriter::DocumentController::format_time_left(0.0, 2.0).has_value());
    REQUIRE(!cowriter::DocumentController::format_time_left(5.0, std::nullopt).has_value());
    REQUIRE(!cowriter::DocumentController::format_time_left(5.0, 0.0).has_value());
    REQUIRE(cowriter::DocumentController::format_time_left(10.0, 3.0) ==
            "less than a minute left");
    REQUIRE(cowriter::DocumentController::format_time_left(20.0, 9.0) == "about 3 min left");
    REQUIRE(cowriter::DocumentController::format_time_left(100.0, 60.0) == "about 2 h left");
}

TEST_CASE("DocumentController computes status counts, queue positions, and indexing rates",
          "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    std::vector<cowriter::ProjectDocument> current_documents;
    fake_api->on_list_documents = [&current_documents](const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success(
            current_documents);
    };

    auto flattened_document = make_document(
        1, "flattened.pdf", cowriter::DocumentIndexStatus::Ready, "2026-12-01T10:00:00Z");
    flattened_document.extraction = "text-layer";

    auto extracting_document = make_document(
        2, "reading.pdf", cowriter::DocumentIndexStatus::Extracting, "2026-12-02T10:00:00Z");
    extracting_document.pages_done = 1;
    extracting_document.page_count = 10;

    auto first_queued = make_document(
        3, "first-queued.pdf", cowriter::DocumentIndexStatus::Pending, "2026-12-03T10:00:00Z");
    auto second_queued = make_document(
        4, "second-queued.pdf", cowriter::DocumentIndexStatus::Pending, "2026-12-04T10:00:00Z");
    auto failed_document = make_document(
        5, "failed.pdf", cowriter::DocumentIndexStatus::Failed, "2026-12-05T10:00:00Z");

    current_documents = {
        flattened_document,
        extracting_document,
        second_queued,
        first_queued,
        failed_document,
    };

    cowriter::DocumentController controller(fake_api);
    controller.refresh_documents("project-1");

    {
        const auto first_snapshot = controller.snapshot("project-1");
        REQUIRE(first_snapshot.status_counts.total == 5);
        REQUIRE(first_snapshot.status_counts.ready == 1);
        REQUIRE(first_snapshot.status_counts.flattened == 1);
        REQUIRE(first_snapshot.status_counts.reading == 3);
        REQUIRE(first_snapshot.status_counts.failed == 1);
        REQUIRE(first_snapshot.queue_positions.at(3) == 1);
        REQUIRE(first_snapshot.queue_positions.at(4) == 2);
        REQUIRE(first_snapshot.indexing_seconds_per_page.find(2) ==
                first_snapshot.indexing_seconds_per_page.end());
    }

    // Advancing pages_done by 2 records a rate estimate.
    current_documents[1].pages_done = 3;
    controller.refresh_documents("project-1");
    {
        const auto second_snapshot = controller.snapshot("project-1");
        REQUIRE(second_snapshot.indexing_seconds_per_page.count(2) == 1);
        REQUIRE(second_snapshot.indexing_seconds_per_page.at(2) > 0.0);
    }

    // Leaving Extracting clears the rate estimate.
    current_documents[1].index_status = cowriter::DocumentIndexStatus::Ready;
    controller.refresh_documents("project-1");
    {
        const auto third_snapshot = controller.snapshot("project-1");
        REQUIRE(third_snapshot.indexing_seconds_per_page.find(2) ==
                third_snapshot.indexing_seconds_per_page.end());
        REQUIRE(third_snapshot.status_counts.ready == 2);
        REQUIRE(third_snapshot.status_counts.reading == 2);
    }
}

TEST_CASE("DocumentController updates document details and handles errors",
          "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_documents = [](const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::ProjectDocument>>::success({
            make_document(11, "paper.pdf", cowriter::DocumentIndexStatus::Ready,
                          "2026-12-01T10:00:00Z", "Original Title", {"Author One"}, 2020),
        });
    };
    fake_api->on_update_document_details = [](const std::string& project_id,
                                              std::int64_t document_id,
                                              const cowriter::DocumentDetailsInput& details) {
        REQUIRE(project_id == "project-1");
        if (document_id == 99) {
            return cowriter::ApiResult<cowriter::ProjectDocument>::failure(
                404, "Document not found");
        }
        auto updated_document = make_document(
            document_id,
            "paper.pdf",
            cowriter::DocumentIndexStatus::Ready,
            "2026-12-01T10:00:00Z",
            details.title,
            details.authors.value_or(std::vector<std::string>{}),
            details.year.has_value() ? *details.year : std::nullopt);
        if (details.language.has_value()) {
            updated_document.language = *details.language;
        }
        updated_document.details_source = cowriter::DetailsSource::User;
        return cowriter::ApiResult<cowriter::ProjectDocument>::success(updated_document);
    };

    cowriter::DocumentController controller(fake_api);
    controller.refresh_documents("project-1");

    cowriter::DocumentDetailsInput input;
    input.title = "Edited Title";
    input.authors = std::vector<std::string>{"Ada Lovelace", "Grace Hopper"};
    input.year = std::optional<std::int64_t>(2025);
    input.language = std::optional<std::string>("en");

    REQUIRE(controller.update_document_details("project-1", 11, input));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.documents.size() == 1);
        const auto& document = view_snapshot.documents.front();
        REQUIRE(document.title == "Edited Title");
        REQUIRE(document.authors.size() == 2);
        REQUIRE(document.authors[0] == "Ada Lovelace");
        REQUIRE(document.year == 2025);
        REQUIRE(document.language == "en");
        REQUIRE(document.details_source == cowriter::DetailsSource::User);
        REQUIRE(view_snapshot.status_message.has_value());
        REQUIRE(!view_snapshot.error_message.has_value());
        REQUIRE(view_snapshot.busy_document_ids.empty());
    }

    REQUIRE(!controller.update_document_details("project-1", 99, input));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.error_message == "Document not found");
        REQUIRE(!view_snapshot.status_message.has_value());
        REQUIRE(view_snapshot.busy_document_ids.empty());
    }

    // Blank project ID fails without calling the API.
    REQUIRE(!controller.update_document_details("", 11, input));
}

TEST_CASE("DocumentController sets and disables embedding model", "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_set_embedding_model = [](const std::string& project_id,
                                          std::optional<std::int64_t> connection_id,
                                          const std::optional<std::string>& model_id) {
        REQUIRE(project_id == "project-1");
        if (connection_id == 99) {
            return cowriter::ApiResult<cowriter::DocumentEmbeddingStatus>::failure(
                400, "Model does not support embeddings");
        }
        cowriter::DocumentEmbeddingStatus status;
        if (!connection_id.has_value()) {
            status.state = cowriter::EmbeddingState::Off;
        } else {
            status.state = cowriter::EmbeddingState::Embedding;
            status.connection_id = connection_id;
            status.model = model_id;
            status.embedded = 0;
            status.total = 42;
        }
        return cowriter::ApiResult<cowriter::DocumentEmbeddingStatus>::success(status);
    };

    cowriter::DocumentController controller(fake_api);

    REQUIRE(controller.set_embedding_model("project-1", 4, "nomic-embed-text"));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.has_embedding_status);
        REQUIRE(view_snapshot.embedding_status.state == cowriter::EmbeddingState::Embedding);
        REQUIRE(view_snapshot.embedding_status.connection_id == 4);
        REQUIRE(view_snapshot.embedding_status.model == "nomic-embed-text");
        REQUIRE(view_snapshot.embedding_status.total == 42);
        REQUIRE(!view_snapshot.updating_embedding);
        REQUIRE(view_snapshot.status_message.has_value());
        REQUIRE(!view_snapshot.error_message.has_value());
    }

    REQUIRE(controller.set_embedding_model("project-1", std::nullopt, std::nullopt));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.has_embedding_status);
        REQUIRE(view_snapshot.embedding_status.state == cowriter::EmbeddingState::Off);
        REQUIRE(!view_snapshot.embedding_status.connection_id.has_value());
        REQUIRE(view_snapshot.status_message == "Search by meaning turned off.");
        REQUIRE(!view_snapshot.updating_embedding);
    }

    REQUIRE(!controller.set_embedding_model("project-1", 99, "bad-model"));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.error_message == "Model does not support embeddings");
        REQUIRE(!view_snapshot.status_message.has_value());
        REQUIRE(!view_snapshot.updating_embedding);
    }

    REQUIRE(!controller.set_embedding_model("", 4, "nomic-embed-text"));
}

TEST_CASE("DocumentController opens document and reports API errors", "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    std::int64_t opened_document_id = -1;
    fake_api->on_open_document = [&opened_document_id](const std::string& project_id,
                                                       std::int64_t document_id) {
        REQUIRE(project_id == "project-1");
        if (document_id == 404) {
            return cowriter::EmptyResult::failure(404, "File missing on disk");
        }
        opened_document_id = document_id;
        return cowriter::EmptyResult::success();
    };

    cowriter::DocumentController controller(fake_api);

    REQUIRE(controller.open_document("project-1", 12));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(opened_document_id == 12);
        REQUIRE(!view_snapshot.error_message.has_value());
        REQUIRE(view_snapshot.busy_document_ids.empty());
    }

    REQUIRE(!controller.open_document("project-1", 404));
    {
        const auto view_snapshot = controller.snapshot("project-1");
        REQUIRE(view_snapshot.error_message == "File missing on disk");
        REQUIRE(view_snapshot.busy_document_ids.empty());
    }

    REQUIRE(!controller.open_document("", 12));
}
