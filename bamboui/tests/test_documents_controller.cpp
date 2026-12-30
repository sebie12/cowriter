#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "controllers/document_controller.hpp"
#include "fake_api_client.hpp"

TEST_CASE("DocumentController initializes empty snapshot", "[documents][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::DocumentController controller(fake_api);
    const auto view_snapshot = controller.snapshot("project-1");
    REQUIRE(view_snapshot.documents.empty());
    REQUIRE(!controller.has_loaded("project-1"));
}
