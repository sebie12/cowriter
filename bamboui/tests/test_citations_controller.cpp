#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "controllers/citations_controller.hpp"
#include "fake_api_client.hpp"

namespace {

cowriter::ProjectDocument make_document(
    std::int64_t document_id,
    std::string filename,
    std::optional<std::string> title = std::nullopt,
    std::vector<std::string> authors = {},
    std::optional<std::int64_t> year = std::nullopt) {
    cowriter::ProjectDocument document;
    document.id = document_id;
    document.filename = std::move(filename);
    document.extension = "pdf";
    document.content_type = "application/pdf";
    document.size_bytes = 4096;
    document.index_status = cowriter::DocumentIndexStatus::Ready;
    document.title = std::move(title);
    document.authors = std::move(authors);
    document.year = year;
    return document;
}

cowriter::Citation make_citation(
    std::int64_t citation_id,
    std::int64_t document_id,
    std::int64_t ieee_number,
    std::string claim,
    cowriter::CitationOrigin origin = cowriter::CitationOrigin::Draft,
    std::optional<std::string> passage = std::nullopt,
    std::optional<std::int64_t> page = std::nullopt,
    std::optional<std::string> cite_key = std::nullopt) {
    cowriter::Citation citation;
    citation.id = citation_id;
    citation.document_id = document_id;
    citation.number = ieee_number;
    citation.claim = std::move(claim);
    citation.origin = origin;
    citation.passage = std::move(passage);
    citation.page = page;
    citation.cite_key = std::move(cite_key);
    return citation;
}

cowriter::ProofreadIssue make_corroboration_finding(
    std::string finding_id,
    cowriter::Verdict verdict,
    std::int64_t document_id,
    std::string quote,
    std::string passage,
    std::optional<std::int64_t> page = std::nullopt) {
    cowriter::ProofreadIssue finding;
    finding.id = std::move(finding_id);
    finding.kind = (verdict == cowriter::Verdict::Supports) ? cowriter::IssueType::Source
                                                            : cowriter::IssueType::Claim;
    finding.quote = std::move(quote);
    finding.explanation = (verdict == cowriter::Verdict::Supports)
                              ? "Directly corroborated by the source."
                              : "Contradicts figures reported in the source.";
    cowriter::IssueSource source_info;
    source_info.verdict = verdict;
    source_info.document_id = document_id;
    source_info.filename = "source-" + std::to_string(document_id) + ".pdf";
    source_info.passage = std::move(passage);
    source_info.page = page;
    finding.source = std::move(source_info);
    return finding;
}

void wait_until_idle(const cowriter::CitationsController& controller) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (controller.has_inflight_work() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(!controller.has_inflight_work());
}

}  // namespace

TEST_CASE("CitationsController initializes empty snapshot", "[citations][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::CitationsController controller(fake_api);

    const auto view_snapshot = controller.snapshot("project-1", {});
    REQUIRE(view_snapshot.project_id == "project-1");
    REQUIRE(view_snapshot.citations.empty());
    REQUIRE(view_snapshot.source_groups.empty());
    REQUIRE(!view_snapshot.last_import.has_value());
    REQUIRE(!view_snapshot.last_corroboration.has_value());
    REQUIRE(!view_snapshot.loading);
    REQUIRE(!view_snapshot.importing);
    REQUIRE(!view_snapshot.checking_sources);
    REQUIRE(!controller.has_loaded("project-1"));
}

TEST_CASE("group_citations_by_source groups by document, sorts by IEEE number, and resolves labels",
          "[citations][grouping]") {
    const std::vector<cowriter::ProjectDocument> documents = {
        make_document(7, "sediment.pdf", "River Sediment Dynamics", {"Jane Smith", "Alan Doe"}, 2022),
        make_document(9, "hydrology.pdf"),
        make_document(12, ""),
    };

    const std::vector<cowriter::Citation> citations = {
        make_citation(101, 7, 2, "First claim for source 7"),
        make_citation(102, 9, 1, "Single claim for source 9"),
        make_citation(103, 7, 2, "Second claim for source 7"),
        make_citation(104, 42, 4, "Claim for missing document"),
        make_citation(105, 12, 3, "Claim for blank heading document"),
    };

    const auto groups = cowriter::CitationsController::group_citations_by_source(citations, documents);
    REQUIRE(groups.size() == 4);

    // Ordered by IEEE number ascending: [1] doc 9, [2] doc 7, [3] doc 12, [4] doc 42
    REQUIRE(groups[0].number == 1);
    REQUIRE(groups[0].document_id == 9);
    REQUIRE(groups[0].source_label == "hydrology.pdf");
    REQUIRE(groups[0].citations.size() == 1);
    REQUIRE(groups[0].citations[0].id == 102);

    REQUIRE(groups[1].number == 2);
    REQUIRE(groups[1].document_id == 7);
    REQUIRE(groups[1].source_label == "River Sediment Dynamics \xE2\x80\x94 Smith & Doe (2022)");
    REQUIRE(groups[1].citations.size() == 2);
    // Preserves citation order within each source group
    REQUIRE(groups[1].citations[0].id == 101);
    REQUIRE(groups[1].citations[1].id == 103);

    REQUIRE(groups[2].number == 3);
    REQUIRE(groups[2].document_id == 12);
    REQUIRE(groups[2].source_label == "Source #12");

    REQUIRE(groups[3].number == 4);
    REQUIRE(groups[3].document_id == 42);
    REQUIRE(groups[3].source_label == "Source #42");
}

TEST_CASE("CitationsController refreshes citations and handles backend errors",
          "[citations][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    bool should_fail = true;
    fake_api->on_list_citations = [&should_fail](const std::string& project_id) {
        if (should_fail) {
            return cowriter::ApiResult<std::vector<cowriter::Citation>>::failure(
                503, "Citations service unavailable");
        }
        if (project_id == "project-1") {
            return cowriter::ApiResult<std::vector<cowriter::Citation>>::success({
                make_citation(10, 5, 2, "Second source claim"),
                make_citation(11, 3, 1, "First source claim"),
            });
        }
        return cowriter::ApiResult<std::vector<cowriter::Citation>>::success({});
    };

    cowriter::CitationsController controller(fake_api);
    controller.refresh_citations("project-1");

    const auto failed_snapshot = controller.snapshot("project-1", {});
    REQUIRE(!controller.has_loaded("project-1"));
    REQUIRE(failed_snapshot.error_message == "Citations service unavailable");
    REQUIRE(!failed_snapshot.loading);

    should_fail = false;
    controller.refresh_citations("project-1");

    const auto loaded_snapshot = controller.snapshot("project-1", {});
    REQUIRE(controller.has_loaded("project-1"));
    REQUIRE(!loaded_snapshot.error_message.has_value());
    REQUIRE(loaded_snapshot.citations.size() == 2);
    REQUIRE(loaded_snapshot.source_groups.size() == 2);
    REQUIRE(loaded_snapshot.source_groups[0].number == 1);
    REQUIRE(loaded_snapshot.source_groups[1].number == 2);
}

TEST_CASE("CitationsController creates and deletes citations with validation",
          "[citations][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    std::int64_t next_citation_id = 10;
    std::int64_t deleted_citation_id = 0;

    fake_api->on_create_citation =
        [&next_citation_id](const std::string&, const cowriter::NewCitationInput& input) {
            cowriter::Citation saved = make_citation(
                next_citation_id++,
                input.document_id,
                1,
                input.claim,
                cowriter::CitationOrigin::Draft,
                input.passage,
                input.page);
            return cowriter::ApiResult<cowriter::Citation>::success(std::move(saved));
        };
    fake_api->on_delete_citation =
        [&deleted_citation_id](const std::string&, std::int64_t citation_id) {
            deleted_citation_id = citation_id;
            return cowriter::EmptyResult::success();
        };

    cowriter::CitationsController controller(fake_api);

    // Invalid input (blank claim) fails locally without calling API
    cowriter::NewCitationInput invalid_input;
    invalid_input.document_id = 7;
    invalid_input.claim = "   ";
    REQUIRE(!controller.create_citation("project-1", invalid_input));
    REQUIRE(controller.snapshot("project-1", {}).error_message.has_value());

    // Valid creation inserts citation and sets status message
    cowriter::NewCitationInput valid_input;
    valid_input.document_id = 7;
    valid_input.claim = "  Rivers transport silt downstream.  ";
    valid_input.passage = "Alluvial rivers carry fine silt during peak discharge.";
    valid_input.page = 14;
    REQUIRE(controller.create_citation("project-1", valid_input));

    const auto after_create = controller.snapshot("project-1", {});
    REQUIRE(after_create.citations.size() == 1);
    REQUIRE(after_create.citations[0].id == 10);
    REQUIRE(after_create.citations[0].claim == "Rivers transport silt downstream.");
    REQUIRE(after_create.citations[0].page == 14);
    REQUIRE(after_create.status_message == "Saved citation [1].");
    REQUIRE(!after_create.error_message.has_value());

    // Delete removes citation from local state
    REQUIRE(controller.delete_citation("project-1", 10));
    REQUIRE(deleted_citation_id == 10);

    const auto after_delete = controller.snapshot("project-1", {});
    REQUIRE(after_delete.citations.empty());
    REQUIRE(after_delete.status_message == "Citation removed.");
    REQUIRE(!after_delete.error_message.has_value());
}

TEST_CASE("CitationsController imports essay citations, refreshes list, and surfaces unmatched keys",
          "[citations][import]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    int list_call_count = 0;

    fake_api->on_import_essay_citations = [](const std::string& project_id) {
        REQUIRE(project_id == "project-1");
        cowriter::CitationImportResult import_result;
        import_result.essay_file = "main.tex";
        import_result.imported = 2;
        import_result.already_imported = 1;
        import_result.unmatched = {
            cowriter::UnmatchedCite{
                .key = "boylan2024",
                .title = "Estuarine Transport",
                .in_bibliography = true,
            },
            cowriter::UnmatchedCite{
                .key = "missingKey",
                .title = std::nullopt,
                .in_bibliography = false,
            },
        };
        return cowriter::ApiResult<cowriter::CitationImportResult>::success(
            std::move(import_result));
    };

    fake_api->on_list_citations = [&list_call_count](const std::string&) {
        ++list_call_count;
        return cowriter::ApiResult<std::vector<cowriter::Citation>>::success({
            make_citation(
                21,
                4,
                1,
                "Imported claim one",
                cowriter::CitationOrigin::Essay,
                std::nullopt,
                std::nullopt,
                "smith2020"),
            make_citation(
                22,
                5,
                2,
                "Imported claim two",
                cowriter::CitationOrigin::Essay,
                std::nullopt,
                std::nullopt,
                "jones2021"),
        });
    };

    cowriter::CitationsController controller(fake_api);
    REQUIRE(controller.import_from_essay("project-1"));
    REQUIRE(list_call_count == 1);

    const auto after_import = controller.snapshot("project-1", {});
    REQUIRE(after_import.last_import.has_value());
    REQUIRE(after_import.last_import->essay_file == "main.tex");
    REQUIRE(after_import.last_import->imported == 2);
    REQUIRE(after_import.last_import->already_imported == 1);
    REQUIRE(after_import.last_import->unmatched.size() == 2);
    REQUIRE(after_import.last_import->unmatched[0].in_bibliography);
    REQUIRE(!after_import.last_import->unmatched[1].in_bibliography);
    REQUIRE(after_import.citations.size() == 2);
    REQUIRE(after_import.status_message.has_value());
    REQUIRE(after_import.status_message->find("Imported 2 citations from main.tex") !=
            std::string::npos);
    REQUIRE(after_import.status_message->find("2 unmatched") != std::string::npos);
    REQUIRE(!after_import.error_message.has_value());

    // Dismissing clears the banner for that project without removing saved citations
    controller.dismiss_last_import("project-1");
    const auto after_dismiss = controller.snapshot("project-1", {});
    REQUIRE(!after_dismiss.last_import.has_value());
    REQUIRE(after_dismiss.citations.size() == 2);
}

TEST_CASE("CitationsController surfaces import_from_essay errors without crashing",
          "[citations][import]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_import_essay_citations = [](const std::string&) {
        return cowriter::ApiResult<cowriter::CitationImportResult>::failure(
            400, "Project has no local folder configured.");
    };

    cowriter::CitationsController controller(fake_api);
    REQUIRE(!controller.import_from_essay("project-1"));

    const auto failed_snapshot = controller.snapshot("project-1", {});
    REQUIRE(!failed_snapshot.importing);
    REQUIRE(!failed_snapshot.last_import.has_value());
    REQUIRE(failed_snapshot.error_message == "Project has no local folder configured.");
}

TEST_CASE("CitationsController runs corroborate_draft and stores findings and status",
          "[citations][corroborate]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProofreadRequest captured_request;

    fake_api->on_corroborate_draft =
        [&captured_request](const cowriter::ProofreadRequest& request) {
            captured_request = request;
            cowriter::CorroborationResult result;
            result.claims_checked = 3;
            result.note = "Keyword fallback was used for 1 document.";
            result.issues = {
                make_corroboration_finding(
                    "finding-1",
                    cowriter::Verdict::Supports,
                    7,
                    "Sediment load doubled after the dam opened.",
                    "Discharge measurements showed a 2x rise in suspended sediment.",
                    5),
                make_corroboration_finding(
                    "finding-2",
                    cowriter::Verdict::Contradicts,
                    9,
                    "Temperature stayed constant throughout winter.",
                    "Winter temperatures dropped by 4.2 C across all stations.",
                    11),
            };
            return cowriter::ApiResult<cowriter::CorroborationResult>::success(std::move(result));
        };

    cowriter::CitationsController controller(fake_api);

    // Blank draft text fails validation cleanly
    cowriter::ProofreadRequest blank_request;
    blank_request.project_id = "project-1";
    blank_request.connection_id = 2;
    blank_request.provider = "openai";
    blank_request.model = "gpt-5";
    blank_request.text = "   \n ";
    REQUIRE(!controller.corroborate_draft(blank_request));
    REQUIRE(controller.snapshot("project-1", {}).error_message.has_value());

    // Valid request runs corroboration and stores findings per project
    cowriter::ProofreadRequest valid_request = blank_request;
    valid_request.text =
        "Sediment load doubled after the dam opened. Temperature stayed constant.";
    REQUIRE(controller.corroborate_draft(valid_request));

    REQUIRE(captured_request.project_id == "project-1");
    REQUIRE(captured_request.connection_id == 2);
    REQUIRE(captured_request.provider == "openai");
    REQUIRE(captured_request.model == "gpt-5");

    const auto after_check = controller.snapshot("project-1", {});
    REQUIRE(after_check.last_corroboration.has_value());
    REQUIRE(after_check.last_corroboration->claims_checked == 3);
    REQUIRE(after_check.last_corroboration->note == "Keyword fallback was used for 1 document.");
    REQUIRE(after_check.last_corroboration->issues.size() == 2);
    REQUIRE(after_check.status_message == "Checked 3 claims: 1 supported, 1 contradicted.");
    REQUIRE(!after_check.error_message.has_value());

    // Another project does not inherit project-1's corroboration findings
    REQUIRE(!controller.snapshot("project-2", {}).last_corroboration.has_value());
}

TEST_CASE("CitationsController async launchers complete work and track saved findings",
          "[citations][async]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    fake_api->on_list_citations = [](const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::Citation>>::success({
            make_citation(50, 3, 1, "Existing cited claim"),
        });
    };
    fake_api->on_create_citation = [](const std::string&, const cowriter::NewCitationInput& input) {
        return cowriter::ApiResult<cowriter::Citation>::success(
            make_citation(51, input.document_id, 2, input.claim));
    };
    fake_api->on_delete_citation = [](const std::string&, std::int64_t) {
        return cowriter::EmptyResult::success();
    };

    auto controller = std::make_shared<cowriter::CitationsController>(fake_api);
    controller->ensure_loaded_async("project-1");
    wait_until_idle(*controller);
    REQUIRE(controller->has_loaded("project-1"));
    REQUIRE(controller->snapshot("project-1", {}).citations.size() == 1);

    cowriter::NewCitationInput new_citation;
    new_citation.document_id = 8;
    new_citation.claim = "Supported finding saved asynchronously.";
    controller->create_async("project-1", new_citation, std::string("finding-async-1"));
    wait_until_idle(*controller);

    const auto after_create = controller->snapshot("project-1", {});
    REQUIRE(after_create.citations.size() == 2);
    REQUIRE(after_create.saved_finding_ids.count("finding-async-1") == 1);

    controller->delete_async("project-1", 50);
    wait_until_idle(*controller);

    const auto after_delete = controller->snapshot("project-1", {});
    REQUIRE(after_delete.citations.size() == 1);
    REQUIRE(after_delete.citations[0].id == 51);
}

TEST_CASE("CitationsController maintains cached source groups, labels, and previews incrementally",
          "[citations][incremental]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    std::int64_t next_citation_id = 100;

    fake_api->on_list_citations = [](const std::string&) {
        return cowriter::ApiResult<std::vector<cowriter::Citation>>::success({
            make_citation(
                10,
                7,
                2,
                "  First   multiline\nclaim  ",
                cowriter::CitationOrigin::Draft,
                "  Passage\t\twith   extra spaces. "),
        });
    };
    fake_api->on_create_citation =
        [&next_citation_id](const std::string&, const cowriter::NewCitationInput& input) {
            const std::int64_t ieee_number = (input.document_id == 9) ? 1 : 2;
            return cowriter::ApiResult<cowriter::Citation>::success(make_citation(
                next_citation_id++,
                input.document_id,
                ieee_number,
                input.claim,
                cowriter::CitationOrigin::Draft,
                input.passage,
                input.page));
        };
    fake_api->on_delete_citation = [](const std::string&, std::int64_t) {
        return cowriter::EmptyResult::success();
    };

    cowriter::CitationsController controller(fake_api);
    controller.refresh_citations("project-1");
    REQUIRE(controller.full_group_rebuild_count() == 1);

    const std::vector<cowriter::ProjectDocument> initial_documents = {
        make_document(7, "sediment.pdf", "River Sediment", {"Jane Smith"}, 2022),
        make_document(9, "hydrology.pdf", "Watershed Survey", {"Alan Doe"}, 2023),
    };
    controller.sync_document_labels("project-1", initial_documents, 4);
    REQUIRE(controller.synced_documents_revision("project-1") == 4);

    // Repeated snapshots reuse cached groups without triggering full rebuilds
    const auto first_snapshot = controller.snapshot("project-1");
    const auto second_snapshot = controller.snapshot("project-1", initial_documents);
    REQUIRE(controller.full_group_rebuild_count() == 1);
    REQUIRE(first_snapshot.source_groups.size() == 1);
    REQUIRE(first_snapshot.source_groups[0].source_label ==
            "River Sediment \xE2\x80\x94 Smith (2022)");
    REQUIRE(second_snapshot.source_groups[0].source_label ==
            "River Sediment \xE2\x80\x94 Smith (2022)");

    // Display previews are normalized once at hydrate time
    REQUIRE(first_snapshot.citation_previews.at(10).claim_preview == "First multiline claim");
    REQUIRE(first_snapshot.citation_previews.at(10).passage_preview ==
            "Passage with extra spaces.");

    // Incremental create: adds to existing source group AND inserts new earlier IEEE group without full rebuild
    cowriter::NewCitationInput same_source_input;
    same_source_input.document_id = 7;
    same_source_input.claim = "Second   claim for source 7";
    REQUIRE(controller.create_citation("project-1", same_source_input));
    REQUIRE(controller.full_group_rebuild_count() == 1);

    cowriter::NewCitationInput earlier_source_input;
    earlier_source_input.document_id = 9;
    earlier_source_input.claim = "Claim for earlier IEEE source";
    REQUIRE(controller.create_citation("project-1", earlier_source_input));
    REQUIRE(controller.full_group_rebuild_count() == 1);

    const auto after_creates = controller.snapshot("project-1");
    REQUIRE(after_creates.source_groups.size() == 2);
    REQUIRE(after_creates.source_groups[0].number == 1);
    REQUIRE(after_creates.source_groups[0].document_id == 9);
    REQUIRE(after_creates.source_groups[0].source_label ==
            "Watershed Survey \xE2\x80\x94 Doe (2023)");
    REQUIRE(after_creates.source_groups[1].number == 2);
    REQUIRE(after_creates.source_groups[1].citations.size() == 2);
    REQUIRE(after_creates.citation_previews.at(100).claim_preview == "Second claim for source 7");

    // Updating document headings patches labels in-place without rebuilding groups
    const std::vector<cowriter::ProjectDocument> renamed_documents = {
        make_document(7, "sediment.pdf", "Updated Sediment Study", {"Jane Smith"}, 2024),
        make_document(9, "hydrology.pdf", "Watershed Survey", {"Alan Doe"}, 2023),
    };
    controller.sync_document_labels("project-1", renamed_documents, 5);
    REQUIRE(controller.full_group_rebuild_count() == 1);
    REQUIRE(controller.snapshot("project-1").source_groups[1].source_label ==
            "Updated Sediment Study \xE2\x80\x94 Smith (2024)");

    // Incremental delete removes citation and drops emptied source group without rebuilding
    REQUIRE(controller.delete_citation("project-1", 101));
    REQUIRE(controller.full_group_rebuild_count() == 1);
    const auto after_delete_group = controller.snapshot("project-1");
    REQUIRE(after_delete_group.source_groups.size() == 1);
    REQUIRE(after_delete_group.source_groups[0].document_id == 7);
    REQUIRE(after_delete_group.citation_previews.count(101) == 0);
}
