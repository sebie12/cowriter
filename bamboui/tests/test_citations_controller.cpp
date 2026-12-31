#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "controllers/citations_controller.hpp"
#include "fake_api_client.hpp"

TEST_CASE("CitationsController initializes empty snapshot", "[citations][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::CitationsController controller(fake_api);
    const auto view_snapshot = controller.snapshot("project-1", {});
    REQUIRE(view_snapshot.citations.empty());
    REQUIRE(!controller.has_loaded("project-1"));
}
